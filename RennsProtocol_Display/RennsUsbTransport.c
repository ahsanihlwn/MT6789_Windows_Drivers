/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Zero-App Plug-and-Play WinUSB Transport for RennsProtocol v1.
 * Automatically discovers and attaches to ANY RennsProtocol USB 2.0 HDMI bridge
 * plugged behind ANY USB 2.0 Hub via CM_Register_Notification + WinUSB.
 */
#include "RennsUsbTransport.h"
#include "RennsProtocol.h"
#include <string.h>

static const GUID kRennsUsbInterfaceGuid = RENNS_USB_GUID_INIT;

static void CloseActiveLocked(RENNS_USB_TRANSPORT *Tr) {
  if (Tr->WinUsbHandle) {
    WinUsb_Free(Tr->WinUsbHandle);
    Tr->WinUsbHandle = NULL;
  }
  if (Tr->FileHandle && Tr->FileHandle != INVALID_HANDLE_VALUE) {
    CloseHandle(Tr->FileHandle);
    Tr->FileHandle = INVALID_HANDLE_VALUE;
  }
  Tr->BulkOutPipeId = 0u;
  Tr->BulkInPipeId = 0u;
  Tr->Connected = false;
  Tr->ActivePath[0] = L'\0';
}

static bool TryOpenPathLocked(RENNS_USB_TRANSPORT *Tr, const WCHAR *DevPath) {
  if (!DevPath || DevPath[0] == L'\0') return false;
  HANDLE h = CreateFileW(DevPath, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
  if (h == INVALID_HANDLE_VALUE) return false;

  WINUSB_INTERFACE_HANDLE wh = NULL;
  if (!WinUsb_Initialize(h, &wh)) {
    CloseHandle(h);
    return false;
  }

  USB_INTERFACE_DESCRIPTOR ifDesc;
  UCHAR bulkOut = 0u, bulkIn = 0u;
  if (WinUsb_QueryInterfaceSettings(wh, 0, &ifDesc)) {
    for (UCHAR i = 0; i < ifDesc.bNumEndpoints; ++i) {
      WINUSB_PIPE_INFORMATION pipe;
      if (WinUsb_QueryPipe(wh, 0, i, &pipe) && pipe.PipeType == UsbdPipeTypeBulk) {
        if ((pipe.PipeId & 0x80u) == 0u && bulkOut == 0u) bulkOut = pipe.PipeId;
        if ((pipe.PipeId & 0x80u) != 0u && bulkIn == 0u) bulkIn = pipe.PipeId;
      }
    }
  }
  if (bulkOut == 0u) {
    WinUsb_Free(wh);
    CloseHandle(h);
    return false;
  }

  ULONG timeoutMs = 120u; /* Never block display thread longer than 120 ms */
  WinUsb_SetPipePolicy(wh, bulkOut, PIPE_TRANSFER_TIMEOUT, sizeof(timeoutMs), &timeoutMs);

  CloseActiveLocked(Tr);
  Tr->FileHandle = h;
  Tr->WinUsbHandle = wh;
  Tr->BulkOutPipeId = bulkOut;
  Tr->BulkInPipeId = bulkIn;
  Tr->Connected = true;
  wcsncpy_s(Tr->ActivePath, 512, DevPath, _TRUNCATE);
  return true;
}

static void ScanExistingBridges(RENNS_USB_TRANSPORT *Tr) {
  ULONG listLen = 0u;
  if (CM_Get_Device_Interface_List_SizeW(&listLen, (LPGUID)&kRennsUsbInterfaceGuid,
                                         NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS ||
      listLen <= 1u) {
    return;
  }
  WCHAR *buf = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, listLen * sizeof(WCHAR));
  if (!buf) return;
  if (CM_Get_Device_Interface_ListW((LPGUID)&kRennsUsbInterfaceGuid, NULL, buf, listLen,
                                    CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS) {
    bool notify = false;
    EnterCriticalSection(&Tr->Lock);
    for (const WCHAR *p = buf; *p != L'\0'; p += wcslen(p) + 1) {
      if (TryOpenPathLocked(Tr, p)) {
        notify = true;
        break;
      }
    }
    LeaveCriticalSection(&Tr->Lock);
    if (notify && Tr->LinkCallback) {
      Tr->LinkCallback(Tr->CallbackCtx, true);
    }
  }
  HeapFree(GetProcessHeap(), 0, buf);
}

static DWORD CALLBACK OnPnpNotify(HCMNOTIFICATION hNotify, PVOID Context,
                                  CM_NOTIFY_ACTION Action,
                                  PCM_NOTIFY_EVENT_DATA EventData, DWORD EventDataSize) {
  RENNS_USB_TRANSPORT *tr = (RENNS_USB_TRANSPORT *)Context;
  (void)hNotify;
  (void)EventDataSize;
  if (!tr || !EventData) return ERROR_SUCCESS;

  if (Action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL) {
    bool opened = false;
    EnterCriticalSection(&tr->Lock);
    if (!tr->Connected) {
      opened = TryOpenPathLocked(tr, EventData->u.DeviceInterface.SymbolicLink);
    }
    LeaveCriticalSection(&tr->Lock);
    if (opened && tr->LinkCallback) {
      tr->LinkCallback(tr->CallbackCtx, true);
    }
  } else if (Action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL) {
    bool dropped = false;
    EnterCriticalSection(&tr->Lock);
    if (tr->Connected &&
        _wcsicmp(tr->ActivePath, EventData->u.DeviceInterface.SymbolicLink) == 0) {
      CloseActiveLocked(tr);
      dropped = true;
    }
    LeaveCriticalSection(&tr->Lock);
    if (dropped && tr->LinkCallback) {
      tr->LinkCallback(tr->CallbackCtx, false);
    }
  }
  return ERROR_SUCCESS;
}

bool RennsUsbInit(RENNS_USB_TRANSPORT *Tr, PFN_RENNS_USB_LINK_CB Cb, void *Ctx) {
  if (!Tr) return false;
  memset(Tr, 0, sizeof(*Tr));
  InitializeCriticalSection(&Tr->Lock);
  Tr->FileHandle = INVALID_HANDLE_VALUE;
  Tr->LinkCallback = Cb;
  Tr->CallbackCtx = Ctx;

  CM_NOTIFY_FILTER filter;
  memset(&filter, 0, sizeof(filter));
  filter.cbSize = sizeof(filter);
  filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
  filter.u.DeviceInterface.ClassGuid = kRennsUsbInterfaceGuid;
  (void)CM_Register_Notification(&filter, Tr, OnPnpNotify, &Tr->PnpNotify);

  /* Immediately attach if a RennsProtocol USB 2.0 HDMI bridge is already plugged in */
  ScanExistingBridges(Tr);
  return true;
}

void RennsUsbShutdown(RENNS_USB_TRANSPORT *Tr) {
  if (!Tr) return;
  if (Tr->PnpNotify) {
    CM_Unregister_Notification(Tr->PnpNotify);
    Tr->PnpNotify = NULL;
  }
  EnterCriticalSection(&Tr->Lock);
  CloseActiveLocked(Tr);
  LeaveCriticalSection(&Tr->Lock);
  DeleteCriticalSection(&Tr->Lock);
}

bool RennsUsbIsConnected(RENNS_USB_TRANSPORT *Tr) {
  if (!Tr) return false;
  EnterCriticalSection(&Tr->Lock);
  bool c = Tr->Connected;
  LeaveCriticalSection(&Tr->Lock);
  return c;
}

bool RennsUsbSendPacket(RENNS_USB_TRANSPORT *Tr, const void *Header, uint32_t HeaderLen,
                        const void *Payload, uint32_t PayloadLen, uint32_t *OutLatencyMs) {
  if (OutLatencyMs) *OutLatencyMs = 0u;
  if (!Tr || !Header || HeaderLen == 0u) return false;

  ULONGLONG t0 = GetTickCount64();
  bool ok = false;
  bool dropped = false;

  EnterCriticalSection(&Tr->Lock);
  if (Tr->Connected && Tr->WinUsbHandle && Tr->BulkOutPipeId != 0u) {
    ULONG sent = 0u;
    ok = WinUsb_WritePipe(Tr->WinUsbHandle, Tr->BulkOutPipeId,
                          (PUCHAR)Header, HeaderLen, &sent, NULL) != FALSE && sent == HeaderLen;
    if (ok && Payload && PayloadLen > 0u) {
      /* Transmit in <= 16 KiB slices matching MT6789 MUSB20 QoS quantum */
      uint32_t off = 0u;
      const uint8_t *p = (const uint8_t *)Payload;
      while (off < PayloadLen) {
        uint32_t chunk = PayloadLen - off;
        if (chunk > 16384u) chunk = 16384u;
        sent = 0u;
        if (!WinUsb_WritePipe(Tr->WinUsbHandle, Tr->BulkOutPipeId,
                              (PUCHAR)(p + off), chunk, &sent, NULL) || sent != chunk) {
          ok = false;
          break;
        }
        off += chunk;
      }
    }
    if (!ok) {
      DWORD err = GetLastError();
      if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_GEN_FAILURE || err == ERROR_BAD_COMMAND) {
        CloseActiveLocked(Tr);
        dropped = true;
      }
    }
  }
  LeaveCriticalSection(&Tr->Lock);

  if (OutLatencyMs) {
    ULONGLONG dt = GetTickCount64() - t0;
    *OutLatencyMs = (uint32_t)((dt > 0xFFFFFFFFULL) ? 0xFFFFFFFFULL : dt);
  }
  if (dropped && Tr->LinkCallback) {
    Tr->LinkCallback(Tr->CallbackCtx, false);
  }
  return ok;
}
