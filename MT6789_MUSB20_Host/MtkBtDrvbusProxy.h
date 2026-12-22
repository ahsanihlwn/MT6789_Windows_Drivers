/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * KernelMode-only USB OTG DRVBUS (GPIO 86, sc,drvbus-gpio) proxy IOCTL contract
 * provided by MtkBt6631.sys (\Device\MtkBt6631) for MtkMusb20Host.sys.
 */
#ifndef MTK_BT_DRVBUS_PROXY_H_
#define MTK_BT_DRVBUS_PROXY_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif
#include <stdint.h>

#define MTK_BT6631_NT_DEVICE_NAME   L"\\Device\\MtkBt6631"
#define MTK_BT6631_DOS_DEVICE_NAME  L"\\DosDevices\\MtkBt6631"

#ifndef FILE_DEVICE_BLUETOOTH
#define FILE_DEVICE_BLUETOOTH 0x00000041u
#endif

#define IOCTL_MTK_BT6631_USB_DRVBUS_CTRL \
  CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x904u, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define MTK_BT6631_DRVBUS_OP_QUERY  0u
#define MTK_BT6631_DRVBUS_OP_LOW    1u
#define MTK_BT6631_DRVBUS_OP_HIGH   2u

typedef struct _MTK_BT6631_USB_DRVBUS_REQ {
  uint32_t Op;
} MTK_BT6631_USB_DRVBUS_REQ;

typedef struct _MTK_BT6631_USB_DRVBUS_RESP {
  uint32_t Ok;
  uint32_t ModeVal;
  uint32_t DirVal;
  uint32_t DoutVal;
  uint32_t DinVal;
} MTK_BT6631_USB_DRVBUS_RESP;

#endif /* MTK_BT_DRVBUS_PROXY_H_ */
