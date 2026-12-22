/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * EXPERIMENTAL, NOT VALIDATED OR DEPLOYABLE: bounded userdata write child.
 * Single fixed slot and joined PASSIVE thread retain R47 reset ownership.
 */
#ifndef MTK_UFSHCI_EXPERIMENTAL_BOUNDED_USERDATA_WRITE
#error "Explicit experimental build flag required; do not deploy without validation"
#endif
#include <ntifs.h>
#include <storport.h>
#include <aux_klib.h>
#include "WindowPolicy.h"
#include "UserScsi.h"
#include "../Parent/BusInterface.h"

static WCHAR ServiceBuffer[512];static UNICODE_STRING ServicePath;
static BOOLEAN Board(VOID) {
  UCHAR B[512],Sum=0;ULONG N=0,I;
  if(!NT_SUCCESS(AuxKlibInitialize()) ||
     !NT_SUCCESS(AuxKlibGetSystemFirmwareTable(0x41435049,0x50434146,B,sizeof(B),&N)) ||
     N<36 || N>sizeof(B) || RtlCompareMemory(B,"FACP",4)!=4 ||
     RtlCompareMemory(B+10,"EDK2  ",6)!=6 || RtlCompareMemory(B+16,"BOCHS ",6)==6 || RtlCompareMemory(B+16,"BXPC  ",6)==6) return FALSE;
  for(I=0;I<N;++I) Sum=(UCHAR)(Sum+B[I]);return Sum==0;
}
DRIVER_INITIALIZE DriverEntry;
static PVOID volatile RelocationAnchor=DriverEntry;

typedef struct {
  PSCSI_REQUEST_BLOCK Srb;
  UCHAR Cdb[16],Length;
  BOOLEAN Write,Fence;
  ULONG Available;
  PUCHAR Destination;
  UCHAR Data[131072];
} MTK_UFSHCI_WORK;
typedef struct {
  MTK_UFSHCI_USER_MEDIUM Medium;
  MTK_UFSHCI_WINDOW_VIEW View;
  MTK_UFSHCI_WINDOW_INTERFACE Api;
  BOOLEAN InterfaceHeld;
  KSPIN_LOCK Lock;
  EX_RUNDOWN_REF Rundown;
  MTK_UFSHCI_WORK *Active,*Slot;
  KEVENT Wake;
  HANDLE Thread;
  BOOLEAN Initialized,Stopped,Quit;
  volatile LONG WriteFailed;
  ULONG Profile;
} MTK_UFSHCI_DISK_ADAPTER;
static VOID ThreadMain(PVOID Extension);
static VOID Stage(MTK_UFSHCI_DISK_ADAPTER *E,ULONG Value) {UNREFERENCED_PARAMETER(E);UNREFERENCED_PARAMETER(Value);}
static BOOLEAN WriteIsFaulted(MTK_UFSHCI_DISK_ADAPTER *E) {return InterlockedCompareExchange(&E->WriteFailed,0,0)!=0;}
typedef struct {KEVENT Event;NTSTATUS Status;} MTK_UFSHCI_QUERY_WAIT;
static NTSTATUS QueryDone(PDEVICE_OBJECT Device,PIRP Irp,PVOID Context) {
  MTK_UFSHCI_QUERY_WAIT *Wait=Context;UNREFERENCED_PARAMETER(Device);
  Wait->Status=Irp->IoStatus.Status;KeSetEvent(&Wait->Event,IO_NO_INCREMENT,FALSE);
  return STATUS_MORE_PROCESSING_REQUIRED;
}
static NTSTATUS QueryProvider(PDEVICE_OBJECT Pdo,MTK_UFSHCI_WINDOW_INTERFACE *Api) {
  MTK_UFSHCI_QUERY_WAIT Wait;PIRP Irp;PIO_STACK_LOCATION Stack;NTSTATUS Status;
  if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !Pdo) return STATUS_INVALID_DEVICE_STATE;
  RtlZeroMemory(Api,sizeof(*Api));KeInitializeEvent(&Wait.Event,NotificationEvent,FALSE);
  Wait.Status=STATUS_NOT_SUPPORTED;Irp=IoAllocateIrp(Pdo->StackSize,FALSE);
  if(!Irp) return STATUS_INSUFFICIENT_RESOURCES;
  Irp->RequestorMode=KernelMode;Irp->IoStatus.Status=STATUS_NOT_SUPPORTED;
  Stack=IoGetNextIrpStackLocation(Irp);Stack->MajorFunction=IRP_MJ_PNP;Stack->MinorFunction=IRP_MN_QUERY_INTERFACE;
  Stack->Parameters.QueryInterface.InterfaceType=(LPGUID)&MtkUfshciWindowInterfaceGuid;
  Stack->Parameters.QueryInterface.Size=sizeof(*Api);Stack->Parameters.QueryInterface.Version=MTK_UFSHCI_INTERFACE_VERSION;
  Stack->Parameters.QueryInterface.Interface=(PINTERFACE)Api;Stack->Parameters.QueryInterface.InterfaceSpecificData=NULL;
  IoSetCompletionRoutine(Irp,QueryDone,&Wait,TRUE,TRUE,TRUE);IoCallDriver(Pdo,Irp);
  KeWaitForSingleObject(&Wait.Event,Executive,KernelMode,FALSE,NULL);
  Status=Wait.Status;IoFreeIrp(Irp);return Status;
}
static VOID ReleaseProvider(MTK_UFSHCI_DISK_ADAPTER *E) {
  PVOID Context;PINTERFACE_DEREFERENCE Dereference;
  if(!E->InterfaceHeld) return;
  Context=E->Api.Header.Context;Dereference=E->Api.Header.InterfaceDereference;
  E->InterfaceHeld=FALSE;RtlZeroMemory(&E->Api,sizeof(E->Api));Dereference(Context);
}
static int Read(void *Context,MTK_U64 Offset,void *Buffer,MTK_U32 Bytes) {
  MTK_UFSHCI_DISK_ADAPTER *E=Context;MTK_U32 Physical,Blocks;
  if(!E->InterfaceHeld || !MtkUfshciWindowRange(&E->View,Offset,Bytes,&Physical,&Blocks)) return 0;
  UNREFERENCED_PARAMETER(Physical);
  return NT_SUCCESS(E->Api.ReadRelativeBlocks(E->Api.Header.Context,Offset/4096,Blocks,Buffer,Bytes));
}
static int Write(void *Context,MTK_U64 Offset,const void *Buffer,MTK_U32 Bytes) {
  MTK_UFSHCI_DISK_ADAPTER *E=Context;MTK_U32 Physical,Blocks;NTSTATUS Status;
  if(!E->InterfaceHeld || !MtkUfshciWindowRange(&E->View,Offset,Bytes,&Physical,&Blocks)) goto Failed;
  UNREFERENCED_PARAMETER(Physical);
  if(WriteIsFaulted(E)) goto Failed;
  Status=E->Api.WriteRelativeBlocks(E->Api.Header.Context,Offset/4096,Blocks,Buffer,Bytes);
  if(!NT_SUCCESS(Status)) goto Failed;
  return 1;
Failed:
  /* One private worker serializes all calls; stop advertising writable media
   * and fail subsequent flushes once any lower write has uncertain status. */
  InterlockedExchange(&E->WriteFailed,1);E->Medium.Write=NULL;return 0;
}
static VOID Patch(PUCHAR Data,ULONG Size,ULONG Offset,const char *Text,ULONG Count) {
  ULONG I;for(I=0;I<Count && Offset+I<Size;++I) Data[Offset+I]=(UCHAR)Text[I];
}
static MTK_UFSHCI_RAM_RESULT ChildScsi(MTK_UFSHCI_DISK_ADAPTER *E,const UCHAR *C,ULONG Length,PVOID Data,ULONG Bytes) {
  MTK_UFSHCI_RAM_RESULT R;
  if(WriteIsFaulted(E) && Length && (C[0]==0x00 || C[0]==0x35 || C[0]==0x91)) {
    MTK_UFSHCI_RAM_RESULT Failed={0,2,4,0x44,0};return Failed;
  }
  R=MtkUfshciUserScsi(&E->Medium,C,Length,Data,Bytes);
  if(!R.Status && C[0]==0x12 && Length>=6 && Data) {
    if(!(C[1]&1)) {Patch(Data,R.Transferred,8,"        ",8);Patch(Data,R.Transferred,16,"UFS             ",16);Patch(Data,R.Transferred,32,"0051",4);}
    else if(C[2]==0x80) Patch(Data,R.Transferred,4,"MtkUfshciNATIVEUD00050",16);
    else if(C[2]==0x83) Patch(Data,R.Transferred,8,"MtkUfshciPORT MtkUfshciNATIVEUD00050",24);
  }
  return R;
}
static ULONG Find(PVOID Extension,PVOID Context,PVOID Bus,PVOID LowerBus,
                  PCHAR Arguments,PPORT_CONFIGURATION_INFORMATION Config,PBOOLEAN Again) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;MTK_UFSHCI_WINDOW_INFO Info;PVOID Fdo,Pdo,LowerDevice;NTSTATUS Status;
  UNREFERENCED_PARAMETER(Context);UNREFERENCED_PARAMETER(Bus);
  UNREFERENCED_PARAMETER(LowerBus);UNREFERENCED_PARAMETER(Arguments);*Again=FALSE;
  KeInitializeSpinLock(&E->Lock);ExInitializeRundownProtection(&E->Rundown);
  KeInitializeEvent(&E->Wake,SynchronizationEvent,FALSE);E->Initialized=TRUE;E->Profile=0;
  if(!Board() || KeGetCurrentIrql()!=PASSIVE_LEVEL) return SP_RETURN_NOT_FOUND;
  if(StorPortGetDeviceObjects(E,&Fdo,&Pdo,&LowerDevice)!=STOR_STATUS_SUCCESS) return SP_RETURN_ERROR;
  UNREFERENCED_PARAMETER(Fdo);UNREFERENCED_PARAMETER(LowerDevice);
  Status=QueryProvider((PDEVICE_OBJECT)Pdo,&E->Api);
  if(!NT_SUCCESS(Status)) {Stage(E,12);return SP_RETURN_NOT_FOUND;}
  if(E->Api.Header.Size!=sizeof(E->Api) || E->Api.Header.Version!=MTK_UFSHCI_INTERFACE_VERSION ||
     !E->Api.Header.Context || !E->Api.Header.InterfaceReference || !E->Api.Header.InterfaceDereference ||
     !E->Api.GetWindowInfo || !E->Api.ReadRelativeBlocks || !E->Api.WriteRelativeBlocks ||
     !E->Api.LatchWriteFault) {
    if(E->Api.Header.InterfaceDereference) E->Api.Header.InterfaceDereference(E->Api.Header.Context);
    RtlZeroMemory(&E->Api,sizeof(E->Api));Stage(E,13);return SP_RETURN_BAD_CONFIG;
  }
  E->InterfaceHeld=TRUE;RtlZeroMemory(&Info,sizeof(Info));
  Status=E->Api.GetWindowInfo(E->Api.Header.Context,&Info);
  if(!NT_SUCCESS(Status) || Info.Size!=sizeof(Info) || Info.Version!=MTK_UFSHCI_INTERFACE_VERSION ||
     Info.Flags!=MTK_UFSHCI_INFO_NATIVE_USERDATA_RW || !Info.Ready || !Info.Generation ||
     Info.BlockBytes!=4096 || Info.Blocks!=MTK_UFSHCI_USERDATA_BLOCKS || Info.MaximumBlocks!=32) {
    ReleaseProvider(E);Stage(E,14);return SP_RETURN_BAD_CONFIG;
  }
  E->View.First=MTK_UFSHCI_WINDOW_FIRST;E->View.Blocks=MTK_UFSHCI_WINDOW_BLOCKS;E->View.Bytes=Info.Blocks*4096ULL;
  E->Medium.Base.Bytes=E->View.Bytes;E->Medium.Base.Sector=4096;
  Stage(E,10);
  E->Slot=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*E->Slot),'wSFU');
  if(!E->Slot) {ReleaseProvider(E);return SP_RETURN_ERROR;}
  {
    OBJECT_ATTRIBUTES A;NTSTATUS Status;
    InitializeObjectAttributes(&A,NULL,OBJ_KERNEL_HANDLE,NULL,NULL);
    Status=PsCreateSystemThread(&E->Thread,THREAD_ALL_ACCESS,&A,NULL,NULL,ThreadMain,E);
    if(!NT_SUCCESS(Status)) {E->Thread=NULL;ExFreePoolWithTag(E->Slot,'wSFU');E->Slot=NULL;ReleaseProvider(E);Stage(E,11);return SP_RETURN_ERROR;}
  }
  Stage(E,20);E->Medium.Base.Read=Read;E->Medium.Base.Context=E;E->Medium.Write=Write;
  Config->VirtualDevice=TRUE;Config->AdapterInterfaceType=Internal;
  Config->NumberOfBuses=1;Config->MaximumNumberOfTargets=1;Config->MaximumNumberOfLogicalUnits=1;
  Config->MaximumTransferLength=131072;Config->NumberOfPhysicalBreaks=33;
  Config->TaggedQueuing=TRUE;Config->MultipleRequestPerLu=TRUE;Config->AutoRequestSense=TRUE;
  Config->MaxNumberOfIO=1;Config->MaxIOsPerLun=1;Config->InitialLunQueueDepth=1;
  if(E->Profile) Config->BusResetHoldTime=1000; /* fast software-only VM reset test */
  Config->MapBuffers=STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
  Config->SynchronizationModel=StorSynchronizeFullDuplex;return SP_RETURN_FOUND;
}
static BOOLEAN Initialize(PVOID Extension) {((MTK_UFSHCI_DISK_ADAPTER *)Extension)->Stopped=FALSE;return TRUE;}
static VOID Complete(MTK_UFSHCI_DISK_ADAPTER *E,PSCSI_REQUEST_BLOCK Srb,UCHAR Status) {
  Srb->SrbStatus=Status;Srb->ScsiStatus=SCSISTAT_GOOD;
  if(Status!=SRB_STATUS_BUSY) Srb->DataTransferLength=0;
  StorPortNotification(RequestComplete,E,Srb);
}
static VOID Worker(PVOID Extension,PVOID Context) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;MTK_UFSHCI_WORK *Work=Context;PSCSI_REQUEST_BLOCK Srb;KIRQL Old;STOR_LOCK_HANDLE PortLock;
  MTK_UFSHCI_RAM_RESULT R={0,0,0,0,0};Stage(E,100);
  if(Work->Fence && E->WriteFailed) {R.Status=2;R.Key=4;R.Asc=0x44;}
  else if(!Work->Fence) R=ChildScsi(E,Work->Cdb,Work->Length,Work->Data,Work->Available);
  Stage(E,140);
  StorPortAcquireSpinLock(E,StartIoLock,NULL,&PortLock);
  KeAcquireSpinLock(&E->Lock,&Old);Srb=Work->Srb;Work->Srb=NULL;E->Active=NULL;
  if(Srb) {
    Srb->ScsiStatus=R.Status;Srb->DataTransferLength=R.Transferred;
    Srb->SrbStatus=R.Status?SRB_STATUS_ERROR:SRB_STATUS_SUCCESS;
    if(R.Transferred && !Work->Write) RtlCopyMemory(Work->Destination,Work->Data,R.Transferred);
    if(R.Status && Srb->SenseInfoBuffer && Srb->SenseInfoBufferLength>=18) {
      PUCHAR Sense=Srb->SenseInfoBuffer;RtlZeroMemory(Sense,Srb->SenseInfoBufferLength);
      Sense[0]=0x70;Sense[2]=R.Key;Sense[7]=10;Sense[12]=R.Asc;Sense[13]=R.Ascq;
      Srb->SrbStatus|=SRB_STATUS_AUTOSENSE_VALID;
    }
  }
  KeReleaseSpinLock(&E->Lock,Old);
  if(Srb) StorPortNotification(RequestComplete,E,Srb);
  StorPortReleaseSpinLock(E,&PortLock);
  Stage(E,180);
  ExReleaseRundownProtection(&E->Rundown); /* final adapter access */
}
static VOID ThreadMain(PVOID Extension) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;MTK_UFSHCI_WORK *Work;BOOLEAN Quit;KIRQL Old;
  for(;;) {
    KeWaitForSingleObject(&E->Wake,Executive,KernelMode,FALSE,NULL);
    KeAcquireSpinLock(&E->Lock,&Old);Work=E->Active;Quit=E->Quit;KeReleaseSpinLock(&E->Lock,Old);
    if(Work) Worker(E,Work);
    if(Quit) break;
  }
  PsTerminateSystemThread(STATUS_SUCCESS);
}
/* Caller owns StartIoLock and rundown. TRUE transfers reference to thread. */
static BOOLEAN Reset(PVOID Extension,ULONG Path);
static BOOLEAN StartLocked(PVOID Extension,PSCSI_REQUEST_BLOCK Srb) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;MTK_UFSHCI_WORK *Work;KIRQL Old;BOOLEAN Fence,IsWrite;
  if(Srb->Function==SRB_FUNCTION_RESET_BUS || Srb->Function==SRB_FUNCTION_RESET_DEVICE) {
    Reset(E,Srb->PathId);Complete(E,Srb,SRB_STATUS_SUCCESS);return FALSE;
  }
  Fence=Srb->Function==SRB_FUNCTION_FLUSH || Srb->Function==SRB_FUNCTION_SHUTDOWN;
  if(!Fence && Srb->Function!=SRB_FUNCTION_EXECUTE_SCSI) {Complete(E,Srb,SRB_STATUS_INVALID_REQUEST);return FALSE;}
  if(Srb->PathId || Srb->TargetId || Srb->Lun ||
     (!Fence && (Srb->CdbLength>16 || !Srb->CdbLength)) ||
     Srb->DataTransferLength>131072 || (Srb->DataTransferLength && !Srb->DataBuffer) ||
     (Fence && Srb->DataTransferLength)) {
    Complete(E,Srb,SRB_STATUS_INVALID_REQUEST);return FALSE;
  }
  IsWrite=!Fence && MtkUfshciUserIsWrite(Srb->Cdb[0]);
  if(IsWrite && WriteIsFaulted(E)) {Complete(E,Srb,SRB_STATUS_ERROR);return FALSE;}
  if(Srb->DataTransferLength &&
     (Srb->SrbFlags&(SRB_FLAGS_DATA_IN|SRB_FLAGS_DATA_OUT))!=(IsWrite?SRB_FLAGS_DATA_OUT:SRB_FLAGS_DATA_IN)) {
    Complete(E,Srb,SRB_STATUS_INVALID_REQUEST);return FALSE;
  }
  KeAcquireSpinLock(&E->Lock,&Old);
  if(E->Stopped || E->Active || !E->Slot) {
    UCHAR Error=E->Stopped || !E->Slot?SRB_STATUS_NO_DEVICE:SRB_STATUS_BUSY;
    KeReleaseSpinLock(&E->Lock,Old);Complete(E,Srb,Error);return FALSE;
  }
  Work=E->Slot;Work->Srb=Srb;Work->Length=Fence?0:Srb->CdbLength;Work->Write=IsWrite;Work->Fence=Fence;
  Work->Available=Srb->DataTransferLength;Work->Destination=Srb->DataBuffer;
  RtlZeroMemory(Work->Cdb,sizeof(Work->Cdb));
  if(!Fence) RtlCopyMemory(Work->Cdb,Srb->Cdb,Srb->CdbLength);
  if(IsWrite && Work->Available) RtlCopyMemory(Work->Data,Srb->DataBuffer,Work->Available);
  E->Active=Work;
  KeReleaseSpinLock(&E->Lock,Old);KeSetEvent(&E->Wake,IO_NO_INCREMENT,FALSE);return TRUE;
}
static BOOLEAN Start(PVOID Extension,PSCSI_REQUEST_BLOCK Srb) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;STOR_LOCK_HANDLE PortLock;BOOLEAN Queued;
  if(!ExAcquireRundownProtection(&E->Rundown)) {Complete(E,Srb,SRB_STATUS_NO_DEVICE);return TRUE;}
  StorPortAcquireSpinLock(E,StartIoLock,NULL,&PortLock);
  Queued=StartLocked(E,Srb);StorPortReleaseSpinLock(E,&PortLock);
  if(!Queued) ExReleaseRundownProtection(&E->Rundown);
  return TRUE;
}
static BOOLEAN Reset(PVOID Extension,ULONG Path) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;PSCSI_REQUEST_BLOCK Srb=NULL;KIRQL Old;BOOLEAN Latch=FALSE;UNREFERENCED_PARAMETER(Path);
  KeAcquireSpinLock(&E->Lock,&Old);
  if(E->Active) {
    if(E->Active->Write) {InterlockedExchange(&E->WriteFailed,1);Latch=TRUE;}
    Srb=E->Active->Srb;E->Active->Srb=NULL;
  }
  KeReleaseSpinLock(&E->Lock,Old);
  if(Latch && E->InterfaceHeld && E->Api.LatchWriteFault)
    E->Api.LatchWriteFault(E->Api.Header.Context);
  if(Srb) Complete(E,Srb,SRB_STATUS_BUS_RESET);
  return TRUE; /* uncertain writes latch both layers before the SRB is detached */
}
static VOID Free(PVOID Extension) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;KIRQL Old;STOR_LOCK_HANDLE PortLock;if(!E->Initialized) return;
  if(!E->Thread) {if(E->Slot) {ExFreePoolWithTag(E->Slot,'wSFU');E->Slot=NULL;}ReleaseProvider(E);return;}
  StorPortAcquireSpinLock(E,StartIoLock,NULL,&PortLock);
  KeAcquireSpinLock(&E->Lock,&Old);E->Stopped=TRUE;E->Quit=TRUE;KeReleaseSpinLock(&E->Lock,Old);
  Reset(E,0);StorPortReleaseSpinLock(E,&PortLock);
  KeSetEvent(&E->Wake,IO_NO_INCREMENT,FALSE);
  ExWaitForRundownProtectionRelease(&E->Rundown);
  if(E->Thread) {
    PETHREAD Thread;NTSTATUS Status;
    Status=ObReferenceObjectByHandle(E->Thread,SYNCHRONIZE,*PsThreadType,KernelMode,(PVOID *)&Thread,NULL);
    if(!NT_SUCCESS(Status)) KeBugCheckEx(DRIVER_UNLOADED_WITHOUT_CANCELLING_PENDING_OPERATIONS,0x55465357,(ULONG)Status,0,0);
    do {Status=KeWaitForSingleObject(Thread,Executive,KernelMode,FALSE,NULL);}
    while(Status==STATUS_ALERTED || Status==STATUS_USER_APC);
    if(Status!=STATUS_SUCCESS) KeBugCheckEx(DRIVER_UNLOADED_WITHOUT_CANCELLING_PENDING_OPERATIONS,0x55465357,(ULONG)Status,1,0);
    ObDereferenceObject(Thread);ZwClose(E->Thread);E->Thread=NULL;
  }
  if(E->Slot) {ExFreePoolWithTag(E->Slot,'wSFU');E->Slot=NULL;}
  ReleaseProvider(E);Stage(E,200);
}
static SCSI_ADAPTER_CONTROL_STATUS Control(PVOID Extension,SCSI_ADAPTER_CONTROL_TYPE Type,PVOID Parameters) {
  MTK_UFSHCI_DISK_ADAPTER *E=Extension;KIRQL Old;STOR_LOCK_HANDLE PortLock;
  if(Type==ScsiQuerySupportedControlTypes) {
    PSCSI_SUPPORTED_CONTROL_TYPE_LIST List=Parameters;ULONG I;
    for(I=0;I<List->MaxControlType;++I) List->SupportedTypeList[I]=(I==ScsiQuerySupportedControlTypes || I==ScsiStopAdapter || I==ScsiRestartAdapter);
    return ScsiAdapterControlSuccess;
  }
  if(Type==ScsiStopAdapter || Type==ScsiRestartAdapter) {
    if(KeGetCurrentIrql()>DISPATCH_LEVEL) return ScsiAdapterControlUnsuccessful;
    StorPortAcquireSpinLock(E,StartIoLock,NULL,&PortLock);
    KeAcquireSpinLock(&E->Lock,&Old);E->Stopped=(Type==ScsiStopAdapter);KeReleaseSpinLock(&E->Lock,Old);
    if(Type==ScsiStopAdapter) Reset(E,0);
    StorPortReleaseSpinLock(E,&PortLock);return ScsiAdapterControlSuccess;
  }
  return ScsiAdapterControlUnsuccessful;
}
NTSTATUS DriverEntry(PDRIVER_OBJECT Object,PUNICODE_STRING Path) {
  HW_INITIALIZATION_DATA Init;
  if(RelocationAnchor!=(PVOID)DriverEntry) return STATUS_IMAGE_CHECKSUM_MISMATCH;
  if(!Path || !Path->Buffer || (Path->Length&1) || Path->Length>=sizeof(ServiceBuffer)) return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(ServiceBuffer,sizeof(ServiceBuffer));RtlCopyMemory(ServiceBuffer,Path->Buffer,Path->Length);
  RtlInitUnicodeString(&ServicePath,ServiceBuffer);
  if(!Board()) return STATUS_NOT_SUPPORTED; /* BEFORE any Storport object or registry mutation. */
  RtlZeroMemory(&Init,sizeof(Init));Init.HwInitializationDataSize=sizeof(Init);
  Init.AdapterInterfaceType=Internal;Init.HwFindAdapter=(PVOID)Find;Init.HwInitialize=Initialize;
  Init.HwStartIo=Start;Init.HwResetBus=Reset;Init.HwAdapterControl=Control;Init.HwFreeAdapterResources=Free;
  Init.DeviceExtensionSize=sizeof(MTK_UFSHCI_DISK_ADAPTER);Init.MapBuffers=STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
  Init.TaggedQueuing=TRUE;Init.AutoRequestSense=TRUE;Init.MultipleRequestPerLu=TRUE;
  Init.FeatureSupport=STOR_FEATURE_VIRTUAL_MINIPORT;Init.SrbTypeFlags=SRB_TYPE_FLAG_SCSI_REQUEST_BLOCK;
  Init.AddressTypeFlags=ADDRESS_TYPE_FLAG_BTL8;return StorPortInitialize(Object,Path,&Init,NULL);
}
