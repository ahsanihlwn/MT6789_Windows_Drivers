/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Serialized read-only kernel-mode client to Mtk6366Sc89890hBat.sys (\DosDevices\Mtk6366Battery)
 * with live PnP QueryRemove support so Mtk6366Battery can restart without reboot.
 */
#include <ntddk.h>
#include <initguid.h>
#include <wdmguid.h>
#include "PmicKeyClient.h"
#include "MtkBatteryIoctl.h"

/* Retry connecting every 50 * 10ms = 500ms if Mtk6366Battery is not ready/restarting. */
#define MT6366_PMIC_RECONNECT_BACKOFF_TICKS 50UL

static VOID DisconnectInternal(MT6366_PMIC_KEY_CLIENT *Client, BOOLEAN FromCallback) {
  PFILE_OBJECT file = NULL;
  PVOID notifyHandle = NULL;

  ExAcquireFastMutex(&Client->Lock);
  file = Client->BatFile;
  Client->BatFile = NULL;
  Client->BatDev = NULL;
  notifyHandle = Client->TargetNotifyHandle;
  Client->TargetNotifyHandle = NULL;
  Client->Connected = FALSE;
  Client->BackoffTicks = MT6366_PMIC_RECONNECT_BACKOFF_TICKS;
  ExReleaseFastMutex(&Client->Lock);

  if (notifyHandle != NULL) {
    if (FromCallback) {
      /* Must use non-waiting unregister inside the PnP notification callback itself. */
      (VOID)IoUnregisterPlugPlayNotification(notifyHandle);
    } else {
      (VOID)IoUnregisterPlugPlayNotificationEx(notifyHandle);
    }
  }
  if (file != NULL) {
    ObDereferenceObject(file);
  }
}

static NTSTATUS NTAPI BatTargetNotify(PVOID NotificationStructure, PVOID Context) {
  PTARGET_DEVICE_REMOVAL_NOTIFICATION note = (PTARGET_DEVICE_REMOVAL_NOTIFICATION)NotificationStructure;
  MT6366_PMIC_KEY_CLIENT *client = (MT6366_PMIC_KEY_CLIENT *)Context;
  if (!note || !client) return STATUS_SUCCESS;

  if (RtlEqualMemory(&note->Event, &GUID_TARGET_DEVICE_QUERY_REMOVE, sizeof(GUID)) ||
      RtlEqualMemory(&note->Event, &GUID_TARGET_DEVICE_REMOVE_COMPLETE, sizeof(GUID))) {
    DisconnectInternal(client, TRUE);
  }
  return STATUS_SUCCESS;
}

VOID Mt6366PmicKeyClientInit(MT6366_PMIC_KEY_CLIENT *Client, PDRIVER_OBJECT DriverObject) {
  if (!Client) return;
  RtlZeroMemory(Client, sizeof(*Client));
  Client->DriverObject = DriverObject;
  ExInitializeFastMutex(&Client->Lock);
  Client->Initialized = TRUE;
}

VOID Mt6366PmicKeyClientClose(MT6366_PMIC_KEY_CLIENT *Client) {
  if (!Client || !Client->Initialized) return;
  DisconnectInternal(Client, FALSE);
  Client->BackoffTicks = 0UL;
}

static BOOLEAN AcquireBatRef(MT6366_PMIC_KEY_CLIENT *Client,
                             PFILE_OBJECT *OutFile,
                             PDEVICE_OBJECT *OutDev) {
  UNICODE_STRING devName;
  PFILE_OBJECT file = NULL;
  PDEVICE_OBJECT dev = NULL;
  PVOID notifyHandle = NULL;
  NTSTATUS st;

  *OutFile = NULL;
  *OutDev = NULL;

  ExAcquireFastMutex(&Client->Lock);
  if (Client->BatFile != NULL && Client->BatDev != NULL) {
    ObReferenceObject(Client->BatFile);
    *OutFile = Client->BatFile;
    *OutDev = Client->BatDev;
    ExReleaseFastMutex(&Client->Lock);
    return TRUE;
  }
  if (Client->BackoffTicks > 0UL) {
    Client->BackoffTicks--;
    ExReleaseFastMutex(&Client->Lock);
    return FALSE;
  }
  ExReleaseFastMutex(&Client->Lock);

  if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
    return FALSE;
  }

  RtlInitUnicodeString(&devName, MTK_BAT_DOS_DEVICE_NAME);
  st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA, &file, &dev);
  if (!NT_SUCCESS(st)) {
    ExAcquireFastMutex(&Client->Lock);
    Client->Connected = FALSE;
    Client->BackoffTicks = MT6366_PMIC_RECONNECT_BACKOFF_TICKS;
    ExReleaseFastMutex(&Client->Lock);
    return FALSE;
  }

  if (Client->DriverObject != NULL) {
    st = IoRegisterPlugPlayNotification(EventCategoryTargetDeviceChange,
                                        0UL,
                                        file,
                                        Client->DriverObject,
                                        BatTargetNotify,
                                        Client,
                                        &notifyHandle);
    if (!NT_SUCCESS(st)) {
      notifyHandle = NULL;
    }
  }

  ExAcquireFastMutex(&Client->Lock);
  if (Client->BatFile == NULL) {
    Client->BatFile = file;
    Client->BatDev = dev;
    Client->TargetNotifyHandle = notifyHandle;
    Client->Connected = TRUE;
    ObReferenceObject(file);
    *OutFile = file;
    *OutDev = dev;
    ExReleaseFastMutex(&Client->Lock);
    return TRUE;
  }
  ExReleaseFastMutex(&Client->Lock);

  if (notifyHandle != NULL) {
    (VOID)IoUnregisterPlugPlayNotificationEx(notifyHandle);
  }
  ObDereferenceObject(file);
  return FALSE;
}

#define MT6366_PMIC_KEY_POOL_TAG   'K36P'
#define MT6366_PMIC_KEY_TIMEOUT_MS 150UL

static NTSTATUS NTAPI PmicKeyBoundedIoctlComplete(
  PDEVICE_OBJECT DeviceObject,
  PIRP Irp,
  PVOID Context)
{
  UNREFERENCED_PARAMETER(DeviceObject);
  UNREFERENCED_PARAMETER(Irp);
  KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
  return STATUS_MORE_PROCESSING_REQUIRED;
}

BOOLEAN Mt6366PmicKeyClientReadTopStatus(MT6366_PMIC_KEY_CLIENT *Client, uint16_t *OutTopStatus) {
  MTK_BAT_PMIC_KEYS_RESP resp;
  PFILE_OBJECT file = NULL;
  PDEVICE_OBJECT dev = NULL;
  KEVENT ev;
  PIRP irp;
  PIO_STACK_LOCATION sp;
  PVOID sysBuf;
  LARGE_INTEGER timeout;
  NTSTATUS st;

  if (!Client || !Client->Initialized || !OutTopStatus) return FALSE;
  *OutTopStatus = 0xFFFFU;

  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;
  if (!AcquireBatRef(Client, &file, &dev)) return FALSE;
  if (!dev || dev->StackSize <= 0) {
    ObDereferenceObject(file);
    return FALSE;
  }

  irp = IoAllocateIrp(dev->StackSize, FALSE);
  if (!irp) {
    ObDereferenceObject(file);
    return FALSE;
  }

  sysBuf = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(resp), MT6366_PMIC_KEY_POOL_TAG);
  if (!sysBuf) {
    IoFreeIrp(irp);
    ObDereferenceObject(file);
    return FALSE;
  }

  RtlZeroMemory(&resp, sizeof(resp));
  KeInitializeEvent(&ev, NotificationEvent, FALSE);

  irp->AssociatedIrp.SystemBuffer = sysBuf;
  irp->RequestorMode = KernelMode;
  irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
  irp->IoStatus.Information = 0;

  sp = IoGetNextIrpStackLocation(irp);
  sp->MajorFunction = IRP_MJ_DEVICE_CONTROL;
  sp->MinorFunction = 0;
  sp->FileObject = file;
  sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_MTK_BAT_READ_PMIC_KEYS;
  sp->Parameters.DeviceIoControl.InputBufferLength = 0UL;
  sp->Parameters.DeviceIoControl.OutputBufferLength = sizeof(resp);
  sp->Parameters.DeviceIoControl.Type3InputBuffer = NULL;

  IoSetCompletionRoutine(irp, PmicKeyBoundedIoctlComplete, &ev, TRUE, TRUE, TRUE);

  st = IoCallDriver(dev, irp);
  if (st == STATUS_PENDING) {
    timeout.QuadPart = -(LONGLONG)MT6366_PMIC_KEY_TIMEOUT_MS * 10000LL;
    st = KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, &timeout);
    if (st == STATUS_TIMEOUT) {
      /* Battery device may have entered D3Final with its power-managed queue stopped.
       * Cancel cleanly and wait for completion before freeing IRP/buffer. */
      (VOID)IoCancelIrp(irp);
      (VOID)KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
      st = NT_SUCCESS(irp->IoStatus.Status) ? irp->IoStatus.Status : STATUS_IO_TIMEOUT;
    } else {
      st = irp->IoStatus.Status;
    }
  } else {
    st = irp->IoStatus.Status;
  }

  if (NT_SUCCESS(st)) {
    ULONG copyLen = (irp->IoStatus.Information > 0 && irp->IoStatus.Information < sizeof(resp))
                      ? (ULONG)irp->IoStatus.Information
                      : (ULONG)sizeof(resp);
    RtlCopyMemory(&resp, sysBuf, copyLen);
  }

  IoFreeIrp(irp);
  ExFreePoolWithTag(sysBuf, MT6366_PMIC_KEY_POOL_TAG);
  ObDereferenceObject(file);

  if (!NT_SUCCESS(st) || resp.StatusOk == 0U) {
    if (st == STATUS_IO_TIMEOUT) {
      ExAcquireFastMutex(&Client->Lock);
      Client->BackoffTicks = MT6366_PMIC_RECONNECT_BACKOFF_TICKS;
      ExReleaseFastMutex(&Client->Lock);
    } else if (st == STATUS_DEVICE_REMOVED ||
               st == STATUS_NO_SUCH_DEVICE ||
               st == STATUS_INVALID_DEVICE_REQUEST ||
               st == STATUS_FILE_CLOSED) {
      DisconnectInternal(Client, FALSE);
    }
    return FALSE;
  }

  *OutTopStatus = resp.TopStatus;
  return TRUE;
}
