/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_BT6631_IOCTL_H_
#define MTK_BT6631_IOCTL_H_

#include <stdint.h>

#define MTK_BT6631_NT_DEVICE_NAME   L"\\Device\\MtkBt6631"
#define MTK_BT6631_DOS_DEVICE_NAME  L"\\DosDevices\\MtkBt6631"
#define MTK_BT6631_USER_DEVICE_PATH "\\\\.\\MtkBt6631"

#ifndef FILE_DEVICE_BLUETOOTH
#define FILE_DEVICE_BLUETOOTH 0x00000041u
#endif

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
  (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0u
#endif
#ifndef METHOD_NEITHER
#define METHOD_NEITHER  3u
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0u
#endif

/* Custom MT6789 diagnostic telemetry IOCTLs (METHOD_BUFFERED) */
#define IOCTL_MTK_BT6631_GET_TELEMETRY \
  CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x900u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_BT6631_RUN_WMT_CHECK \
  CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x901u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Kernel-internal display power observation. Bits come from the MT6789
 * scpsys status registers. This interface supplies no power-state changes. */
#define IOCTL_MTK_BT6631_GET_DISPLAY_POWER \
  CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x902u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define MTK_BT6631_DISPLAY_POWER_VERSION 2u
#define MTK_BT6631_DISPLAY_POWER_V1_SIZE 16u
#define MTK_BT6631_DISPLAY_POWER_DISP (1u << 21)
#define MTK_BT6631_DISPLAY_GCE_GATES ((1u << 8) | (1u << 27))
#define MTK_BT6631_DISPLAY_POWER_OTHER_MM \
  ((1u << 13) | (1u << 15) | (1u << 16) | (1u << 18) | (1u << 23) | (1u << 24) | (1u << 25))

typedef struct _MTK_BT6631_DISPLAY_POWER_STATUS {
  uint32_t StructSize;
  uint32_t Version;
  uint32_t Status;
  uint32_t Status2nd;
  uint32_t GceGates;
} MTK_BT6631_DISPLAY_POWER_STATUS;

/* Kernel-internal strictly allowlisted Camera GPIO/Power proxy (KernelMode only).
 * Permits ONLY verified camera pins: 16,17,19,20,126,128,156,157,158,159. */
#define IOCTL_MTK_BT6631_CAM_GPIO_CTRL \
  CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x903u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define MTK_BT6631_CAM_OP_SET_OUTPUT    1u  /* Pin -> Mode 0, OUT, Value=0/1 */
#define MTK_BT6631_CAM_OP_SET_MODE      2u  /* MCLK Pin (126/128) -> Mode Value (0 or 1) */
#define MTK_BT6631_CAM_OP_QUERY_CAM_PWR 3u  /* Read SCPSYS CAM_PWR_CON; Value=1 ensures ON */

typedef struct _MTK_BT6631_CAM_GPIO_REQ {
  uint32_t Op;
  uint32_t Pin;
  uint32_t Value;
} MTK_BT6631_CAM_GPIO_REQ;

typedef struct _MTK_BT6631_CAM_GPIO_RESP {
  uint32_t Ok;
  uint32_t PwrStatus;
  uint32_t CamPwrCon;
  uint32_t PinReadback;
} MTK_BT6631_CAM_GPIO_RESP;

/* Kernel-internal strictly allowlisted USB OTG DRVBUS (GPIO 86, sc,drvbus-gpio)
 * control proxy (KernelMode only). Touches ONLY GPIO 86 (0x10005000). */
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

/* User-mode mirror of WDK bthxddi.h constants/structures for mtkbtvm.exe */
#ifndef _KERNEL_MODE
#define BTHX_DDI_VERSION_1 0x00000001u
#define IOCTL_BTHX_GET_VERSION        CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x100u, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_BTHX_SET_VERSION        CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x101u, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_BTHX_QUERY_CAPABILITIES CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x102u, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_BTHX_WRITE_HCI          CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x103u, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_BTHX_READ_HCI           CTL_CODE(FILE_DEVICE_BLUETOOTH, 0x104u, METHOD_NEITHER, FILE_ANY_ACCESS)

typedef struct _MTK_BT6631_BTHX_VERSION {
  uint32_t Version;
} MTK_BT6631_BTHX_VERSION;

typedef struct _MTK_BT6631_BTHX_CAPABILITIES {
  uint32_t MaxAclTransferInSize;
  uint32_t ScoSupport;
  uint32_t MaxScoChannels;
  uint8_t  IsDeviceIdleCapable;
  uint8_t  IsDeviceWakeCapable;
  uint8_t  Reserved[2];
} MTK_BT6631_BTHX_CAPABILITIES;

#pragma pack(push, 1)
typedef struct _MTK_BT6631_BTHX_HCI_RW_CTX {
  uint32_t DataLen;
  uint8_t  Type;
  uint8_t  Data[1];
} MTK_BT6631_BTHX_HCI_RW_CTX;
#pragma pack(pop)
#endif

typedef struct _MTK_BT6631_TELEMETRY {
  uint32_t StructSize;
  uint32_t Running;
  uint32_t VmMode;
  uint32_t BthxVersionSet;
  uint32_t WmtReady;
  uint32_t BtFuncOn;
  uint32_t MappedMmioCount;
  uint32_t ChipId;
  uint32_t HwVer;
  uint32_t AdieChipId;
  uint32_t StpTxFrames;
  uint32_t StpRxFrames;
  uint32_t StpCrcErrors;
  uint32_t StpHeaderErrors;
  uint32_t WmtCmdCount;
  uint32_t WmtEvtCount;
  uint32_t BthxGetVerCount;
  uint32_t BthxSetVerCount;
  uint32_t BthxQueryCapsCount;
  uint32_t BthxWriteHciCount;
  uint32_t BthxReadHciCount;
  uint32_t HciCmdCount;
  uint32_t HciEvtCount;
  uint32_t HciAclTxCount;
  uint32_t HciAclRxCount;
  uint32_t LastHciOpcode;
  uint32_t RxQueueDepth;
  uint32_t RxDrops;
} MTK_BT6631_TELEMETRY;

#endif /* MTK_BT6631_IOCTL_H_ */
