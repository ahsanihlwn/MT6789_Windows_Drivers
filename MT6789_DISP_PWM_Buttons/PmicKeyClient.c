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

BOOLEAN Mt6366PmicKeyClientReadTopStatus(MT6366_PMIC_KEY_CLIENT *Client, uint16_t *OutTopStatus) {
  MTK_BAT_PMIC_KEYS_RESP resp;
  PFILE_OBJECT file = NULL;
  PDEVICE_OBJECT dev = NULL;
  KEVENT ev;
  IO_STATUS_BLOCK iosb;
  PIRP irp;
  NTSTATUS st;

  if (!Client || !Client->Initialized || !OutTopStatus) return FALSE;
  *OutTopStatus = 0xFFFFU;

  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;
  if (!AcquireBatRef(Client, &file, &dev)) return FALSE;

  RtlZeroMemory(&resp, sizeof(resp));
  KeInitializeEvent(&ev, NotificationEvent, FALSE);

  irp = IoBuildDeviceIoControlRequest(IOCTL_MTK_BAT_READ_PMIC_KEYS,
                                      dev,
                                      NULL, 0UL,
                                      &resp, sizeof(resp),
                                      FALSE,
                                      &ev,
                                      &iosb);
  if (!irp) {
    ObDereferenceObject(file);
    return FALSE;
  }

  st = IoCallDriver(dev, irp);
  if (st == STATUS_PENDING) {
    KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
    st = iosb.Status;
  }
  ObDereferenceObject(file);

  if (!NT_SUCCESS(st) || resp.StatusOk == 0U) {
    if (st == STATUS_DEVICE_REMOVED ||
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
