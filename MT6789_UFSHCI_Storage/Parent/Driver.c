/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * EXPERIMENTAL, NOT VALIDATED OR DEPLOYABLE: userdata-bounded UFS provider.
 * A private child interface accepts only relative userdata reads and writes.
 * No raw-command, query, security, RPMB, UIC, reset or SMC API exists.
 * Firmware UFSWAKE must first leave the link initialized and idle.
 */
#ifndef MTK_UFSHCI_EXPERIMENTAL_BOUNDED_USERDATA_WRITE
#error "Explicit experimental build flag required; do not deploy without validation"
#endif
#include <ntddk.h>
/* Keep WDF's const context metadata out of clang's writable .data section. */
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkctx"
#include <wdf.h>
#include <wdmsec.h>
#include <aux_klib.h>
#include "ReadWire.h"
#include "UserWriteWire.h"
#include "../Shared/Interface.h"
#include "BusInterface.h"
#include "WindowPolicy.h"
#include "RoPartPolicy.h"
#include "MtkUfsRoIoctl.h"
#include "Lifecycle.h"
#include "PollPrefix.h"
#define ARENA_BYTES (34*4096U)
typedef struct {
  PUCHAR Registers,Arena,Command,Data;
  PDMA_ADAPTER Dma;
  PHYSICAL_ADDRESS Bus;
  MTK_UFSHCI_RO_LIFE Life;
  MTK_UFSHCI_USER_WRITE_GUARD WriteGuard;
  BOOLEAN Ready,Powered;
  UCHAR Tag;
  WDFDEVICE Device;EX_PUSH_LOCK Gate;EX_RUNDOWN_REF Calls;BOOLEAN WindowReady,Removing;
  MTK_UFSHCI_WINDOW_VIEW View;PUCHAR Guard;ULONGLONG Generation;
  MTK_UFSHCI_RO_PART_TABLE RoParts;
  MTK_UFSHCI_RO_INFO Info;
  MTK_UFSHCI_POLL_STATS Poll;ULONGLONG PollFrequency;
} MTK_UFSHCI_BUS_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_UFSHCI_BUS_DEVICE,Context)
DRIVER_INITIALIZE DriverEntry;
static PVOID volatile RelocationAnchor=DriverEntry;
/* WDM common buffers have explicit ownership, independent of WDF Dispose.
 * A failed hardware abort quarantines this one allocation + adapter until
 * reboot. Never free it or re-prepare this driver after uncertain DMA. */
static LONG Quarantined;
/* A failed write/sync must not be cleared by an ordinary PnP stop/restart. */
static volatile LONG WriteFault;
static PDMA_ADAPTER volatile QuarantineAdapter;
static PVOID volatile QuarantineArena;
static KSPIN_LOCK gRoBusLock;
static MTK_UFSHCI_BUS_DEVICE *gRoActiveBus;
static WDFDEVICE gRoControlDevice;
EVT_WDF_DRIVER_DEVICE_ADD Add;
EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE Release;
EVT_WDF_DEVICE_D0_ENTRY D0Entry;
EVT_WDF_DEVICE_D0_EXIT D0Exit;
EVT_WDF_DEVICE_QUERY_STOP QueryStop;
EVT_WDF_DEVICE_QUERY_REMOVE QueryRemove;
EVT_WDF_CHILD_LIST_CREATE_DEVICE CreateChild;
EVT_WDF_CHILD_LIST_SCAN_FOR_CHILDREN Scan;
EVT_WDF_OBJECT_CONTEXT_CLEANUP Cleanup;
static ULONG R(MTK_UFSHCI_BUS_DEVICE *D,ULONG Offset) {return READ_REGISTER_ULONG((PULONG)(D->Registers+Offset));}
static VOID W(MTK_UFSHCI_BUS_DEVICE *D,ULONG Offset,ULONG Value) {WRITE_REGISTER_ULONG((PULONG)(D->Registers+Offset),Value);KeMemoryBarrier();}
static BOOLEAN WriteIsFaulted(VOID) {return InterlockedCompareExchange(&WriteFault,0,0)!=0;}
static VOID LatchWriteFault(PVOID Context) {
  UNREFERENCED_PARAMETER(Context);
  InterlockedExchange(&WriteFault,1);
}
static ULONG Be32(const UCHAR *P) {return ((ULONG)P[0]<<24)|((ULONG)P[1]<<16)|((ULONG)P[2]<<8)|P[3];}
static NTSTATUS Record(MTK_UFSHCI_BUS_DEVICE *D,NTSTATUS Status) { D->Info.LastStatus=(ULONG)Status;return Status; }
static BOOLEAN Board(VOID) {
  UCHAR B[512],Sum=0;ULONG N=0,I;
  if(!NT_SUCCESS(AuxKlibInitialize()) ||
     !NT_SUCCESS(AuxKlibGetSystemFirmwareTable(0x41435049,0x50434146,B,sizeof(B),&N)) ||
     N<36 || N>sizeof(B) || RtlCompareMemory(B,"FACP",4)!=4 ||
     RtlCompareMemory(B+10,"EDK2  ",6)!=6 || RtlCompareMemory(B+16,"BOCHS ",6)==6 || RtlCompareMemory(B+16,"BXPC  ",6)==6) return FALSE;
  for(I=0;I<N;++I) Sum=(UCHAR)(Sum+B[I]);return Sum==0;
}
typedef struct {MTK_UFSHCI_BUS_DEVICE *D;ULONG Offset,Mask,Value;} MTK_UFSHCI_POLL_CONTEXT;
static int PollDone(void *Context) {
  MTK_UFSHCI_POLL_CONTEXT *C=Context;return (R(C->D,C->Offset)&C->Mask)==C->Value;
}
static MTK_UFSHCI_POLL_U64 PollNow(void *Context) {UNREFERENCED_PARAMETER(Context);return (MTK_UFSHCI_POLL_U64)KeQueryPerformanceCounter(NULL).QuadPart;}
static void PollStall(void *Context,unsigned Us) {UNREFERENCED_PARAMETER(Context);KeStallExecutionProcessor(Us);}
static BOOLEAN Wait(MTK_UFSHCI_BUS_DEVICE *D,ULONG Offset,ULONG Mask,ULONG Value,ULONG Ms) {
  ULONGLONG End=KeQueryInterruptTime()+(ULONGLONG)Ms*10000;LARGE_INTEGER Delay;
  if(Offset==0x58 && Mask==1 && Value==0) {
    LARGE_INTEGER Frequency;MTK_UFSHCI_POLL_CONTEXT C={D,Offset,Mask,Value};MTK_UFSHCI_POLL_IO Io={&C,PollDone,PollNow,PollStall};
    (VOID)KeQueryPerformanceCounter(&Frequency);D->PollFrequency=(ULONGLONG)Frequency.QuadPart;
    if(MtkUfshciPollPrefix(&Io,D->PollFrequency,&D->Poll)) return TRUE;
  }
  Delay.QuadPart=-10000;
  do {
    if((R(D,Offset)&Mask)==Value) return TRUE;
    KeDelayExecutionThread(KernelMode,FALSE,&Delay);
  } while(KeQueryInterruptTime()<End);
  return FALSE;
}
static unsigned IoRead(void *D,unsigned O) {return R(D,O);}
static void IoWrite(void *D,unsigned O,unsigned V) {W(D,O,V);}
static int IoWait(void *D,unsigned O,unsigned M,unsigned V,unsigned Ms) {return Wait(D,O,M,V,Ms);}
static BOOLEAN Stop(MTK_UFSHCI_BUS_DEVICE *D) {
  MTK_UFSHCI_RO_MMIO Io;
  D->Ready=FALSE;D->Info.Ready=0;
  if(!D->Registers || !D->Life.Swapped) return !D->Life.Unsafe;
  Io.Context=D;Io.Read=IoRead;Io.Write=IoWrite;Io.Wait=IoWait;
  return MtkUfshciRoQuiesce(&D->Life,&Io)?TRUE:FALSE;
}
static NTSTATUS Submit(MTK_UFSHCI_BUS_DEVICE *D,UCHAR Tag) {
  PUCHAR Response=D->Command+MTK_UFSHCI_RESPONSE_OFFSET;
  NTSTATUS Status=STATUS_IO_DEVICE_ERROR;
  if(!D->Life.Swapped || D->Life.Terminal || R(D,0x58)) {
    D->Info.LastStatus=STATUS_INVALID_DEVICE_STATE;return STATUS_INVALID_DEVICE_STATE;
  }
  KeMemoryBarrier();++D->Info.Commands;W(D,0x58,1);
  if(!Wait(D,0x58,1,0,2000)) {Stop(D);Status=STATUS_IO_TIMEOUT;goto Done;}
  KeMemoryBarrier();W(D,0x20,1);
  D->Info.LastOcs=D->Arena[8]&15;D->Info.LastScsi=Response[7];
  {UCHAR Sense;int Valid=MtkUfshciReadResponse(D->Arena,Response,Tag,&Sense);
   D->Info.LastSense=Sense;if(Valid==1) Status=STATUS_SUCCESS;}
Done:
  /* This is the serialized boot-volume path. Registry persistence here can
   * recurse into this same disk through SYSTEM-hive I/O or a registry fault.
   * Poll counters stay in RAM; never publish them synchronously from Submit. */
  D->Info.LastStatus=(ULONG)Status;return Status;
}
static NTSTATUS Command(MTK_UFSHCI_BUS_DEVICE *D,const UCHAR Cdb[16],ULONG Bytes) {
  UCHAR Tag=D->Tag++;
  if(!D->Life.Swapped || D->Life.Terminal || R(D,0x58) ||
     !MtkUfshciReadCommand(D->Arena,D->Command,Cdb,Tag,D->Bus.QuadPart+4096,D->Bus.QuadPart+8192,Bytes)) {
    D->Info.LastStatus=STATUS_INVALID_DEVICE_REQUEST;return STATUS_INVALID_DEVICE_REQUEST;
  }
  RtlZeroMemory(D->Data,131072);return Submit(D,Tag);
}
static int SubmitUser(void *Context,MTK_U8 Tag) {return NT_SUCCESS(Submit((MTK_UFSHCI_BUS_DEVICE *)Context,Tag));}
static NTSTATUS Bootstrap(MTK_UFSHCI_BUS_DEVICE *D) {
  UCHAR Cdb[16]={0};NTSTATUS Status;
  if(D->Life.Terminal || R(D,8)!=0x200 || !(R(D,0x34)&1) || (R(D,0x30)&15)!=15 || R(D,0x58) || R(D,0x78))
    return STATUS_DEVICE_NOT_READY;
  W(D,0x24,0);W(D,0x60,0);
  if(!Wait(D,0x60,1,0,1000)) return STATUS_IO_TIMEOUT;
  RtlZeroMemory(D->Arena,ARENA_BYTES);W(D,0x50,D->Bus.LowPart);W(D,0x54,D->Bus.HighPart);
  D->Life.Swapped=TRUE;W(D,0x60,1);D->Info.Stage=4;
  if(!Wait(D,0x60,1,1,1000)) return STATUS_IO_TIMEOUT;
  /* TUR can consume a single unit-attention after the firmware device reset. */
  Status=Command(D,Cdb,0);
  if(!NT_SUCCESS(Status) && D->Life.Swapped && !D->Life.Terminal && D->Info.LastSense==6) Status=Command(D,Cdb,0);
  if(!NT_SUCCESS(Status)) return Status;
  Cdb[0]=0x12;Cdb[4]=36;Status=Command(D,Cdb,36);if(!NT_SUCCESS(Status)) return Status;
  RtlCopyMemory(D->Info.Inquiry,D->Data,36);
  RtlZeroMemory(Cdb,sizeof(Cdb));Cdb[0]=0x25;Status=Command(D,Cdb,8);if(!NT_SUCCESS(Status)) return Status;
  D->Info.LastLba=Be32(D->Data);D->Info.BlockBytes=Be32(D->Data+4);
  /* Admit only the geometry independently read and backed up on this tablet. */
  if(D->Info.BlockBytes!=4096 || D->Info.LastLba!=62507007) return STATUS_NOT_SUPPORTED;
  D->Ready=TRUE;D->Info.Ready=1;D->Info.Stage=5;return STATUS_SUCCESS;
}
NTSTATUS Prepare(WDFDEVICE Device,WDFCMRESLIST Raw,WDFCMRESLIST Translated) {
  MTK_UFSHCI_BUS_DEVICE *D=Context(Device);ULONG I,Memory=0,Irq=0,Maps=0;PHYSICAL_ADDRESS Address;
  DEVICE_DESCRIPTION Description;
  if(Quarantined || WriteIsFaulted() || D->Dma || D->Arena) return Record(D,STATUS_DEVICE_HARDWARE_ERROR);
  RtlZeroMemory(&D->Life,sizeof(D->Life));
  D->Info.Version=1;D->Info.Bytes=sizeof(D->Info);D->Info.Stage=1;
  for(I=0;I<WdfCmResourceListGetCount(Translated);++I) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR P=WdfCmResourceListGetDescriptor(Translated,I);
    if(P->Type==CmResourceTypeMemory) {
      if(P->u.Memory.Start.QuadPart!=0x11270000 || P->u.Memory.Length!=0x2300) return Record(D,STATUS_DEVICE_CONFIGURATION_ERROR);
      ++Memory;
    } else if(P->Type==CmResourceTypeInterrupt) {
      if(P->Flags&(CM_RESOURCE_INTERRUPT_LATCHED|CM_RESOURCE_INTERRUPT_MESSAGE)) return Record(D,STATUS_DEVICE_CONFIGURATION_ERROR);
      ++Irq;
    }
  }
  if(Memory!=1 || Irq!=1) return Record(D,STATUS_DEVICE_CONFIGURATION_ERROR);
  Irq=0;
  for(I=0;I<WdfCmResourceListGetCount(Raw);++I) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR P=WdfCmResourceListGetDescriptor(Raw,I);
    if(P->Type==CmResourceTypeInterrupt) {
      if(P->Flags&(CM_RESOURCE_INTERRUPT_LATCHED|CM_RESOURCE_INTERRUPT_MESSAGE) || P->u.Interrupt.Vector!=169)
        return Record(D,STATUS_DEVICE_CONFIGURATION_ERROR);
      ++Irq;
    }
  }
  if(Irq!=1) return Record(D,STATUS_DEVICE_CONFIGURATION_ERROR);
  Address.QuadPart=0x11270000;D->Registers=MmMapIoSpace(Address,0x2300,MmNonCached);
  if(!D->Registers) return Record(D,STATUS_INSUFFICIENT_RESOURCES);
  D->Info.Stage=2;
  D->Guard=ExAllocatePool2(POOL_FLAG_NON_PAGED,49152,'gUFM');if(!D->Guard) return Record(D,STATUS_INSUFFICIENT_RESOURCES);
  RtlZeroMemory(&Description,sizeof(Description));Description.Version=DEVICE_DESCRIPTION_VERSION3;
  Description.Master=TRUE;Description.ScatterGather=TRUE;Description.DmaAddressWidth=32;
  Description.InterfaceType=InterfaceTypeUndefined;Description.MaximumLength=ARENA_BYTES;
  D->Dma=IoGetDmaAdapter(WdfDeviceWdmGetPhysicalDevice(Device),&Description,&Maps);
  if(!D->Dma) return Record(D,STATUS_INSUFFICIENT_RESOURCES);
  D->Arena=D->Dma->DmaOperations->AllocateCommonBuffer(D->Dma,ARENA_BYTES,&D->Bus,FALSE);
  if(!D->Arena || (D->Bus.QuadPart&4095) || D->Bus.QuadPart>0xffffffffULL-ARENA_BYTES)
    return Record(D,STATUS_NOT_SUPPORTED);
  D->Command=D->Arena+4096;D->Data=D->Arena+8192;D->Info.CommonBus=D->Bus.QuadPart;D->Info.Stage=3;
  return Record(D,STATUS_SUCCESS);
}
static NTSTATUS ReadBlocks(MTK_UFSHCI_BUS_DEVICE *D,ULONG Lba,ULONG Count,PUCHAR Output) {
  UCHAR Cdb[16]={0};NTSTATUS S;
  if(!Count || Count>32 || Lba>D->Info.LastLba || Count-1>D->Info.LastLba-Lba) return STATUS_INVALID_PARAMETER;
  Cdb[0]=0x28;Cdb[2]=(UCHAR)(Lba>>24);Cdb[3]=(UCHAR)(Lba>>16);Cdb[4]=(UCHAR)(Lba>>8);Cdb[5]=(UCHAR)Lba;Cdb[8]=(UCHAR)Count;
  S=Command(D,Cdb,Count*4096);if(NT_SUCCESS(S)) RtlCopyMemory(Output,D->Data,Count*4096);return S;
}
NTSTATUS D0Entry(WDFDEVICE Device,WDF_POWER_DEVICE_STATE Previous) {
  NTSTATUS S;MTK_UFSHCI_BUS_DEVICE *D=Context(Device);UNREFERENCED_PARAMETER(Previous);
  KeEnterCriticalRegion();ExAcquirePushLockExclusiveEx(&D->Gate,0);D->Powered=TRUE;D->WindowReady=FALSE;
  S=WriteIsFaulted() || D->WriteGuard.State==MTK_UFSHCI_WRITE_POISONED ? STATUS_DEVICE_HARDWARE_ERROR : Bootstrap(D);
  if(NT_SUCCESS(S)) S=ReadBlocks(D,0,4,D->Guard);
  if(NT_SUCCESS(S)) S=ReadBlocks(D,62507000,8,D->Guard+16384);
  if(NT_SUCCESS(S) && !MtkUfshciWindowDecode(D->Guard,16384,D->Guard+16384,32768,&D->View)) S=STATUS_DEVICE_DATA_ERROR;
  if(NT_SUCCESS(S)) (VOID)MtkUfshciRoPartDecode(D->Guard+4096,D->Guard+8192,8192,MTK_UFSHCI_PHYSICAL_BLOCKS,&D->RoParts);
  if(NT_SUCCESS(S) && !MtkUfshciUserWriteEnable(&D->WriteGuard)) S=STATUS_DEVICE_HARDWARE_ERROR;
  if(NT_SUCCESS(S)) {D->WindowReady=TRUE;++D->Generation;}else Stop(D);
  Record(D,S);ExReleasePushLockExclusiveEx(&D->Gate,0);KeLeaveCriticalRegion();return S;
}
NTSTATUS D0Exit(WDFDEVICE Device,WDF_POWER_DEVICE_STATE Target) {
  MTK_UFSHCI_BUS_DEVICE *D=Context(Device);BOOLEAN Safe;UNREFERENCED_PARAMETER(Target);
  KeEnterCriticalRegion();ExAcquirePushLockExclusiveEx(&D->Gate,0);
  D->WindowReady=FALSE;Safe=MtkUfshciUserWriteDisable(&D->WriteGuard)?TRUE:FALSE;
  if(!Stop(D)) Safe=FALSE;
  if(!Safe) InterlockedExchange(&WriteFault,1);
  D->Powered=FALSE;
  ExReleasePushLockExclusiveEx(&D->Gate,0);KeLeaveCriticalRegion();return Safe?STATUS_SUCCESS:STATUS_DEVICE_HARDWARE_ERROR;
}
NTSTATUS QueryStop(WDFDEVICE Device) {
  UNREFERENCED_PARAMETER(Device);return WriteIsFaulted()?STATUS_DEVICE_BUSY:STATUS_SUCCESS;
}
NTSTATUS QueryRemove(WDFDEVICE Device) {
  UNREFERENCED_PARAMETER(Device);return WriteIsFaulted()?STATUS_DEVICE_BUSY:STATUS_SUCCESS;
}
NTSTATUS Release(WDFDEVICE Device,WDFCMRESLIST Translated) {
  MTK_UFSHCI_BUS_DEVICE *D=Context(Device);UNREFERENCED_PARAMETER(Translated);
  /* ReleaseHardware can run after power-off: never retry MMIO here. */
  if(!MtkUfshciRoMayFree(&D->Life)) {
    QuarantineAdapter=D->Dma;QuarantineArena=D->Arena;InterlockedExchange(&Quarantined,1);
    D->Dma=NULL;D->Arena=NULL;
  } else if(D->Dma) {
    if(D->Arena) D->Dma->DmaOperations->FreeCommonBuffer(D->Dma,ARENA_BYTES,D->Bus,D->Arena,FALSE);
    D->Dma->DmaOperations->PutDmaAdapter(D->Dma);D->Dma=NULL;
  }
  if(D->Guard) {ExFreePoolWithTag(D->Guard,'gUFM');D->Guard=NULL;}
  if(D->Registers) {MmUnmapIoSpace(D->Registers,0x2300);D->Registers=NULL;}
  D->Arena=D->Command=D->Data=NULL;return Quarantined?STATUS_DEVICE_HARDWARE_ERROR:STATUS_SUCCESS;
}
typedef struct {WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Header;ULONG Slot;} CHILD_ID;
static NTSTATUS Enter(MTK_UFSHCI_BUS_DEVICE *D) {
  NTSTATUS S;
  if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !ExAcquireRundownProtection(&D->Calls)) return STATUS_DELETE_PENDING;
  S=WdfDeviceStopIdle(D->Device,TRUE);if(!NT_SUCCESS(S)) {ExReleaseRundownProtection(&D->Calls);return S;}
  KeEnterCriticalRegion();ExAcquirePushLockExclusiveEx(&D->Gate,0);
  if(D->Removing || !D->Powered || !D->WindowReady || !D->Ready || WriteIsFaulted()) {
    ExReleasePushLockExclusiveEx(&D->Gate,0);KeLeaveCriticalRegion();WdfDeviceResumeIdle(D->Device);ExReleaseRundownProtection(&D->Calls);return STATUS_DEVICE_NOT_READY;
  }
  return STATUS_SUCCESS;
}
static VOID Leave(MTK_UFSHCI_BUS_DEVICE *D) {ExReleasePushLockExclusiveEx(&D->Gate,0);KeLeaveCriticalRegion();WdfDeviceResumeIdle(D->Device);ExReleaseRundownProtection(&D->Calls);}
static VOID Ref(PVOID Ctx) {WdfObjectReference((WDFDEVICE)Ctx);}
static VOID Unref(PVOID Ctx) {WdfObjectDereference((WDFDEVICE)Ctx);}
static NTSTATUS Info(PVOID Ctx,MTK_UFSHCI_WINDOW_INFO *I) {
  MTK_UFSHCI_BUS_DEVICE *D=Context((WDFDEVICE)Ctx);NTSTATUS S;if(!I) return STATUS_INVALID_PARAMETER;
  S=Enter(D);if(!NT_SUCCESS(S)) return S;RtlZeroMemory(I,sizeof(*I));I->Size=sizeof(*I);I->Version=MTK_UFSHCI_INTERFACE_VERSION;I->Flags=MTK_UFSHCI_INFO_NATIVE_USERDATA_RW;
  I->Ready=1;I->Generation=D->Generation;I->Blocks=D->View.Blocks;I->BlockBytes=4096;I->MaximumBlocks=32;Leave(D);return STATUS_SUCCESS;
}
static NTSTATUS Relative(PVOID Ctx,ULONGLONG Lba,ULONG Count,PVOID Buffer,ULONG Bytes) {
  MTK_UFSHCI_BUS_DEVICE *D=Context((WDFDEVICE)Ctx);MTK_U32 Physical,N;NTSTATUS S;
  if(!Buffer || !Count || Count>32 || Bytes!=Count*4096 || Lba>=MTK_UFSHCI_USERDATA_BLOCKS) return STATUS_INVALID_PARAMETER;
  S=Enter(D);if(!NT_SUCCESS(S)) return S;
  S=MtkUfshciWindowRange(&D->View,Lba*4096,Bytes,&Physical,&N)?ReadBlocks(D,Physical,N,Buffer):STATUS_INVALID_PARAMETER;
  Leave(D);return S;
}
static NTSTATUS WriteRelative(PVOID Ctx,ULONGLONG Lba,ULONG Count,const VOID *Buffer,ULONG Bytes) {
  MTK_UFSHCI_BUS_DEVICE *D=Context((WDFDEVICE)Ctx);MTK_U32 Physical,N;NTSTATUS S;UCHAR Tag;
  if(!Buffer || !Count || Count>32 || Bytes!=Count*4096 || Lba>=MTK_UFSHCI_USERDATA_BLOCKS) return STATUS_INVALID_PARAMETER;
  S=Enter(D);if(!NT_SUCCESS(S)) return S;
  if(WriteIsFaulted() || !MtkUfshciWindowRange(&D->View,Lba*4096,Bytes,&Physical,&N) || N!=Count) {
    Leave(D);return STATUS_INVALID_PARAMETER;
  }
  UNREFERENCED_PARAMETER(Physical); /* Wire builder independently translates/checks range. */
  RtlZeroMemory(D->Data,131072);RtlCopyMemory(D->Data,Buffer,Bytes);
  Tag=D->Tag;D->Tag=(UCHAR)(D->Tag+2);D->Info.LastStatus=STATUS_SUCCESS;
  if(MtkUfshciUserCommit(&D->WriteGuard,D->Arena,D->Command,Tag,D->Bus.QuadPart+4096,
                   D->Bus.QuadPart+8192,Lba,Count,SubmitUser,D)) S=STATUS_SUCCESS;
  else {
    S=NT_SUCCESS((NTSTATUS)D->Info.LastStatus)?STATUS_IO_DEVICE_ERROR:(NTSTATUS)D->Info.LastStatus;
    if(D->WriteGuard.State==MTK_UFSHCI_WRITE_POISONED) {
      InterlockedExchange(&WriteFault,1);D->WindowReady=FALSE;
      if(!Stop(D)) S=STATUS_DEVICE_HARDWARE_ERROR;
    }
  }
  /* Reset can latch an uncertain in-flight write while this call is in the
   * provider. Even if both UFS commands then report success, do not expose
   * the medium or allow a second write after the reset race. */
  if(WriteIsFaulted()) {
    D->WindowReady=FALSE;
    if(D->WriteGuard.State==MTK_UFSHCI_WRITE_READY) D->WriteGuard.State=MTK_UFSHCI_WRITE_POISONED;
    if(!Stop(D)) S=STATUS_DEVICE_HARDWARE_ERROR;
    else S=STATUS_IO_DEVICE_ERROR;
  }
  Leave(D);return S;
}
VOID Cleanup(WDFOBJECT Object) {
  MTK_UFSHCI_BUS_DEVICE *D=Context((WDFDEVICE)Object);KIRQL Irql;
  KeAcquireSpinLock(&gRoBusLock,&Irql);
  if(gRoActiveBus==D) gRoActiveBus=NULL;
  KeReleaseSpinLock(&gRoBusLock,Irql);
  KeEnterCriticalRegion();ExAcquirePushLockExclusiveEx(&D->Gate,0);D->Removing=TRUE;D->WindowReady=FALSE;
  ExReleasePushLockExclusiveEx(&D->Gate,0);KeLeaveCriticalRegion();ExWaitForRundownProtectionRelease(&D->Calls);
}
static MTK_UFSHCI_BUS_DEVICE *AcquireRoBus(VOID) {
  KIRQL Irql;MTK_UFSHCI_BUS_DEVICE *D;
  KeAcquireSpinLock(&gRoBusLock,&Irql);
  D=gRoActiveBus;
  if(D && !ExAcquireRundownProtection(&D->Calls)) D=NULL;
  KeReleaseSpinLock(&gRoBusLock,Irql);
  return D;
}
static VOID RoPartIoDeviceControl(WDFQUEUE Queue,WDFREQUEST Request,size_t OutputBufferLength,size_t InputBufferLength,ULONG IoControlCode) {
  MTK_UFSHCI_BUS_DEVICE *D;NTSTATUS S=STATUS_INVALID_DEVICE_REQUEST;size_t InfoBytes=0;
  UNREFERENCED_PARAMETER(Queue);
  if(KeGetCurrentIrql()!=PASSIVE_LEVEL) {WdfRequestComplete(Request,STATUS_INVALID_DEVICE_STATE);return;}
  D=AcquireRoBus();
  if(!D) {WdfRequestComplete(Request,STATUS_DEVICE_NOT_READY);return;}
  S=WdfDeviceStopIdle(D->Device,TRUE);
  if(!NT_SUCCESS(S)) {ExReleaseRundownProtection(&D->Calls);WdfRequestComplete(Request,S);return;}
  KeEnterCriticalRegion();ExAcquirePushLockExclusiveEx(&D->Gate,0);
  if(D->Removing || !D->Powered || !D->WindowReady || !D->Ready || WriteIsFaulted() || !D->RoParts.Valid) {
    S=STATUS_DEVICE_NOT_READY;
  } else if(IoControlCode==IOCTL_MTK_UFS_RO_QUERY_PART) {
    MTK_UFS_RO_QUERY_REQ *Req=NULL;MTK_UFS_RO_PART_INFO *Out=NULL;
    if(InputBufferLength<sizeof(*Req) || OutputBufferLength<sizeof(*Out)) {
      S=STATUS_BUFFER_TOO_SMALL;
    } else if(NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request,sizeof(*Req),(PVOID *)&Req,NULL)) &&
              NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request,sizeof(*Out),(PVOID *)&Out,NULL))) {
      MTK_UFSHCI_RO_PART_ENTRY Ent;const char *Name=NULL;ULONG I;
      ULONG ReqPartId=Req->PartId; /* Copy before zeroing aliased METHOD_BUFFERED SystemBuffer! */
      RtlZeroMemory(&Ent,sizeof(Ent));RtlZeroMemory(Out,sizeof(*Out));
      Out->Version=MTK_UFS_RO_ABI_VERSION;Out->PartId=ReqPartId;Out->BlockBytes=MTK_UFS_RO_BLOCK_BYTES;
      if(MtkUfshciRoPartQuery(&D->RoParts,ReqPartId,&Ent,&Name)) {
        Out->Present=1U;Out->FirstLba=Ent.FirstLba;Out->BlockCount=Ent.Blocks;
        Out->PartitionBytes=Ent.Blocks*(ULONGLONG)MTK_UFS_RO_BLOCK_BYTES;
        if(Name) {for(I=0;I<sizeof(Out->Name)-1U && Name[I];++I) Out->Name[I]=Name[I];}
        S=STATUS_SUCCESS;InfoBytes=sizeof(*Out);
      } else {
        S=STATUS_OBJECT_NAME_NOT_FOUND;
      }
    } else {
      S=STATUS_INVALID_PARAMETER;
    }
  } else if(IoControlCode==IOCTL_MTK_UFS_RO_READ_BLOCKS) {
    MTK_UFS_RO_READ_REQ *Req=NULL;MTK_UFS_RO_READ_REQ LocalReq;PVOID OutBuf=NULL;
    if(InputBufferLength<sizeof(*Req)) {
      S=STATUS_BUFFER_TOO_SMALL;
    } else if(!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request,sizeof(*Req),(PVOID *)&Req,NULL))) {
      S=STATUS_INVALID_PARAMETER;
    } else {
      LocalReq=*Req; /* Copy before writing aliased METHOD_BUFFERED SystemBuffer! */
      if(!LocalReq.BlockCount || LocalReq.BlockCount>MTK_UFS_RO_MAX_READ_BLOCKS) {
        S=STATUS_INVALID_PARAMETER;
      } else {
        ULONG Bytes=LocalReq.BlockCount*MTK_UFS_RO_BLOCK_BYTES;MTK_U32 PhysLba=0;
        if(OutputBufferLength<Bytes) {
          S=STATUS_BUFFER_TOO_SMALL;
        } else if(!MtkUfshciRoPartTranslate(&D->RoParts,LocalReq.PartId,LocalReq.RelLba,LocalReq.BlockCount,&PhysLba)) {
          S=STATUS_ACCESS_DENIED;
        } else if(!NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request,Bytes,&OutBuf,NULL))) {
          S=STATUS_INVALID_PARAMETER;
        } else {
          /* Strictly read-only SCSI READ(10) through ReadBlocks(); zero write path. */
          S=ReadBlocks(D,PhysLba,LocalReq.BlockCount,(PUCHAR)OutBuf);
          if(NT_SUCCESS(S)) InfoBytes=Bytes;
        }
      }
    }
  } else {
    S=STATUS_INVALID_DEVICE_REQUEST;
  }
  ExReleasePushLockExclusiveEx(&D->Gate,0);KeLeaveCriticalRegion();
  WdfDeviceResumeIdle(D->Device);ExReleaseRundownProtection(&D->Calls);
  WdfRequestCompleteWithInformation(Request,S,InfoBytes);
}
static VOID CreateRoControlDevice(WDFDRIVER Driver) {
  PWDFDEVICE_INIT CtrlInit=NULL;WDFDEVICE CtrlDev=NULL;WDF_OBJECT_ATTRIBUTES Attr;
  WDF_IO_QUEUE_CONFIG QCfg;UNICODE_STRING NtName,DosName;NTSTATUS S;
  if(gRoControlDevice) return;
  CtrlInit=WdfControlDeviceInitAllocate(Driver,&SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
  if(!CtrlInit) return;
  WdfDeviceInitSetDeviceType(CtrlInit,FILE_DEVICE_MTK_UFS_RO);
  WdfDeviceInitSetIoType(CtrlInit,WdfDeviceIoBuffered);
  RtlInitUnicodeString(&NtName,MTK_UFS_RO_NT_DEVICE_NAME);
  S=WdfDeviceInitAssignName(CtrlInit,&NtName);
  if(!NT_SUCCESS(S)) {WdfDeviceInitFree(CtrlInit);return;}
  WDF_OBJECT_ATTRIBUTES_INIT(&Attr);Attr.ExecutionLevel=WdfExecutionLevelPassive;
  S=WdfDeviceCreate(&CtrlInit,&Attr,&CtrlDev);
  if(!NT_SUCCESS(S)) {if(CtrlInit) WdfDeviceInitFree(CtrlInit);return;}
  RtlInitUnicodeString(&DosName,MTK_UFS_RO_DOS_DEVICE_NAME);
  S=WdfDeviceCreateSymbolicLink(CtrlDev,&DosName);
  if(!NT_SUCCESS(S)) {WdfObjectDelete(CtrlDev);return;}
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QCfg,WdfIoQueueDispatchSequential);
  QCfg.EvtIoDeviceControl=RoPartIoDeviceControl;
  S=WdfIoQueueCreate(CtrlDev,&QCfg,WDF_NO_OBJECT_ATTRIBUTES,NULL);
  if(!NT_SUCCESS(S)) {WdfObjectDelete(CtrlDev);return;}
  WdfControlFinishInitializing(CtrlDev);
  gRoControlDevice=CtrlDev;
}
VOID Scan(WDFCHILDLIST List) {
  MTK_UFSHCI_BUS_DEVICE *D=Context(WdfChildListGetDevice(List));CHILD_ID Id;BOOLEAN Ready;
  KeEnterCriticalRegion();ExAcquirePushLockSharedEx(&D->Gate,0);Ready=D->WindowReady && !D->Removing;ExReleasePushLockSharedEx(&D->Gate,0);KeLeaveCriticalRegion();
  if(!Ready) return;WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER_INIT(&Id.Header,sizeof(Id));Id.Slot=0;
  WdfChildListAddOrUpdateChildDescriptionAsPresent(List,&Id.Header,NULL);
}
NTSTATUS CreateChild(WDFCHILDLIST List,PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Id,PWDFDEVICE_INIT Init) {
  WDFDEVICE Parent=WdfChildListGetDevice(List),Child;UNICODE_STRING Text;WDF_OBJECT_ATTRIBUTES A;WDF_QUERY_INTERFACE_CONFIG Q;MTK_UFSHCI_WINDOW_INTERFACE Api;NTSTATUS S;
  UNREFERENCED_PARAMETER(Id);RtlInitUnicodeString(&Text,L"MTKUFSHCI\\USERDATAWRITABLE");S=WdfPdoInitAssignDeviceID(Init,&Text);if(!NT_SUCCESS(S)) return S;
  S=WdfPdoInitAddHardwareID(Init,&Text);if(!NT_SUCCESS(S)) return S;
  RtlInitUnicodeString(&Text,L"0000");S=WdfPdoInitAssignInstanceID(Init,&Text);if(!NT_SUCCESS(S)) return S;
  WdfDeviceInitSetPowerNotPageable(Init);
  WDF_OBJECT_ATTRIBUTES_INIT(&A);A.ExecutionLevel=WdfExecutionLevelPassive;S=WdfDeviceCreate(&Init,&A,&Child);if(!NT_SUCCESS(S)) return S;
  WdfDeviceSetSpecialFileSupport(Child,WdfSpecialFileBoot,TRUE);
  WdfDeviceSetSpecialFileSupport(Child,WdfSpecialFilePaging,TRUE);
  RtlZeroMemory(&Api,sizeof(Api));Api.Header.Size=sizeof(Api);Api.Header.Version=MTK_UFSHCI_INTERFACE_VERSION;Api.Header.Context=Parent;Api.Header.InterfaceReference=Ref;Api.Header.InterfaceDereference=Unref;
  Api.GetWindowInfo=Info;Api.ReadRelativeBlocks=Relative;Api.WriteRelativeBlocks=WriteRelative;Api.LatchWriteFault=LatchWriteFault;WDF_QUERY_INTERFACE_CONFIG_INIT(&Q,(PINTERFACE)&Api,&MtkUfshciWindowInterfaceGuid,NULL);return WdfDeviceAddQueryInterface(Child,&Q);
}
NTSTATUS Add(WDFDRIVER Driver,PWDFDEVICE_INIT Init) {
  WDFDEVICE Device;MTK_UFSHCI_BUS_DEVICE *D;WDF_OBJECT_ATTRIBUTES A;WDF_PNPPOWER_EVENT_CALLBACKS P;WDF_CHILD_LIST_CONFIG C;NTSTATUS S;
  UNREFERENCED_PARAMETER(Driver);if(!Board()) return STATUS_NOT_SUPPORTED;
  WDF_CHILD_LIST_CONFIG_INIT(&C,sizeof(CHILD_ID),CreateChild);C.EvtChildListScanForChildren=Scan;WdfFdoInitSetDefaultChildListConfig(Init,&C,WDF_NO_OBJECT_ATTRIBUTES);
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&P);P.EvtDevicePrepareHardware=Prepare;P.EvtDeviceReleaseHardware=Release;P.EvtDeviceD0Entry=D0Entry;P.EvtDeviceD0Exit=D0Exit;P.EvtDeviceQueryStop=QueryStop;P.EvtDeviceQueryRemove=QueryRemove;WdfDeviceInitSetPnpPowerEventCallbacks(Init,&P);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&A,MTK_UFSHCI_BUS_DEVICE);A.ExecutionLevel=WdfExecutionLevelPassive;A.SynchronizationScope=WdfSynchronizationScopeNone;A.EvtCleanupCallback=Cleanup;
  WdfDeviceInitSetPowerNotPageable(Init);
  S=WdfDeviceCreate(&Init,&A,&Device);if(!NT_SUCCESS(S)) return S;D=Context(Device);D->Device=Device;WdfDeviceSetSpecialFileSupport(Device,WdfSpecialFileBoot,TRUE);WdfDeviceSetSpecialFileSupport(Device,WdfSpecialFilePaging,TRUE);ExInitializePushLock(&D->Gate);ExInitializeRundownProtection(&D->Calls);
  {KIRQL Irql;KeAcquireSpinLock(&gRoBusLock,&Irql);gRoActiveBus=D;KeReleaseSpinLock(&gRoBusLock,Irql);}
  /* Optional non-fatal read-only allowlisted partition interface; never blocks boot. */
  CreateRoControlDevice(Driver);
  return STATUS_SUCCESS;
}
NTSTATUS DriverEntry(PDRIVER_OBJECT Object,PUNICODE_STRING Path) {
  WDF_DRIVER_CONFIG Config;
  if(RelocationAnchor!=(PVOID)DriverEntry) return STATUS_IMAGE_CHECKSUM_MISMATCH;
  if(!Path || !Path->Buffer) return STATUS_INVALID_PARAMETER;
  if(!Board()) return STATUS_NOT_SUPPORTED; /* BEFORE WDF device, MMIO or DMA. */
  KeInitializeSpinLock(&gRoBusLock);
  WDF_DRIVER_CONFIG_INIT(&Config,Add);return WdfDriverCreate(Object,Path,WDF_NO_OBJECT_ATTRIBUTES,&Config,WDF_NO_HANDLE);
}
