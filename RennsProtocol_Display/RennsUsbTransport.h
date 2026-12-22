/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Zero-App Plug-and-Play WinUSB Transport & PnP Device Interface Watcher
 * for RennsProtocol v1 USB 2.0 External Display Bridge.
 */
#ifndef RENNS_USB_TRANSPORT_H_
#define RENNS_USB_TRANSPORT_H_

#include <windows.h>
#include <winusb.h>
#include <cfgmgr32.h>
#include <stdint.h>
#include <stdbool.h>

typedef void (*PFN_RENNS_USB_LINK_CB)(void *Ctx, bool Connected);

typedef struct _RENNS_USB_TRANSPORT {
  CRITICAL_SECTION Lock;
  HCMNOTIFICATION  PnpNotify;
  HANDLE           FileHandle;
  WINUSB_INTERFACE_HANDLE WinUsbHandle;
  UCHAR            BulkOutPipeId;
  UCHAR            BulkInPipeId;
  bool             Connected;
  WCHAR            ActivePath[512];
  PFN_RENNS_USB_LINK_CB LinkCallback;
  void            *CallbackCtx;
} RENNS_USB_TRANSPORT;

bool RennsUsbInit(RENNS_USB_TRANSPORT *Tr, PFN_RENNS_USB_LINK_CB Cb, void *Ctx);
void RennsUsbShutdown(RENNS_USB_TRANSPORT *Tr);
bool RennsUsbIsConnected(RENNS_USB_TRANSPORT *Tr);
bool RennsUsbSendPacket(RENNS_USB_TRANSPORT *Tr, const void *Header, uint32_t HeaderLen,
                        const void *Payload, uint32_t PayloadLen, uint32_t *OutLatencyMs);

#endif /* RENNS_USB_TRANSPORT_H_ */
