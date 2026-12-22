/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Shared user/kernel IOCTL contract for MtkMusb20Host.sys (ACPI\SANI000A, \_SB.USB0).
 */
#ifndef MTK_MUSB20_HOST_IOCTL_H_
#define MTK_MUSB20_HOST_IOCTL_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif
#include <stdint.h>

#define MTK_MUSB20_USER_DEVICE_PATH  "\\\\.\\MtkMusb20Host"
#define MTK_MUSB20_DOS_DEVICE_NAME   L"\\DosDevices\\MtkMusb20Host"
#define MTK_MUSB20_NT_DEVICE_NAME    L"\\Device\\MtkMusb20Host"

#define FILE_DEVICE_MTK_USBHOST   0x805AU

#define IOCTL_MTK_MUSB20_GET_STATUS \
  CTL_CODE(FILE_DEVICE_MTK_USBHOST, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_MUSB20_HOST_ENABLE \
  CTL_CODE(FILE_DEVICE_MTK_USBHOST, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_MUSB20_HOST_DISABLE \
  CTL_CODE(FILE_DEVICE_MTK_USBHOST, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_MUSB20_PROBE_MSC \
  CTL_CODE(FILE_DEVICE_MTK_USBHOST, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_MUSB20_GET_DIAG \
  CTL_CODE(FILE_DEVICE_MTK_USBHOST, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_MUSB20_SET_AUTO_OTG \
  CTL_CODE(FILE_DEVICE_MTK_USBHOST, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

typedef struct _MTK_MUSB20_AUTO_OTG_REQ {
  uint32_t Enable;   /* 1 = automatic AW35615 DRP plug-and-play OTG, 0 = manual-only Sink idle */
  uint32_t Reserved;
} MTK_MUSB20_AUTO_OTG_REQ;

typedef struct _MTK_MUSB20_SLOT_DIAG {
  uint8_t  InUse;
  uint8_t  HostEp;
  uint8_t  DevAddr;
  uint8_t  EpAddr;
  uint8_t  Interval;
  uint8_t  Toggle;
  uint8_t  Armed;
  uint8_t  Purging;
  uint16_t MaxPkt;
  uint16_t HwRxCsr;
  uint8_t  HwRxType;
  uint8_t  HwRxInt;
  uint16_t HwRxMaxp;
  uint16_t HwRxCount;
  uint16_t HwRxFunc;
  uint32_t QReqs;
  uint32_t Pkts;
  uint32_t Errs;
  uint32_t LastPktLen;
  uint8_t  LastPkt[8];
} MTK_MUSB20_SLOT_DIAG;

typedef struct _MTK_MUSB20_URB_TRACE {
  uint16_t Func;
  uint8_t  DevAddr;
  uint8_t  EpAddr;
  uint32_t Len;
  uint32_t UsbdStatus;
  uint8_t  Setup[8];
} MTK_MUSB20_URB_TRACE;

typedef struct _MTK_MUSB20_EVT_TRACE {
  uint8_t  Intrusb;
  uint8_t  Devctl;
  uint8_t  Power;
  uint8_t  Flags;
} MTK_MUSB20_EVT_TRACE;

#define MTK_MUSB20_DIAG_SLOTS 10U

typedef struct _MTK_MUSB20_DIAG {
  uint16_t Frame1;
  uint16_t Frame2;
  uint16_t IntrTx;
  uint16_t IntrRx;
  uint32_t L1Ints;
  uint32_t L1Intm;
  uint16_t TestMode74;
  uint16_t MusbPowerDevctl;
  uint32_t TphyAcr0;
  uint32_t TphyAcr1;
  uint32_t TphyAcr5;
  uint32_t TphyAcr6;
  uint32_t TphyAcr4;
  uint32_t TphyDtm0;
  uint32_t TphyDtm1;
  uint32_t EvtCount;
  uint32_t TraceCount;
  MTK_MUSB20_SLOT_DIAG Slots[MTK_MUSB20_DIAG_SLOTS];
  MTK_MUSB20_URB_TRACE Trace[12];
  MTK_MUSB20_EVT_TRACE Evts[16];
} MTK_MUSB20_DIAG;

#define MTK_MUSB20_STATUS_VERSION    3U

typedef struct _MTK_MUSB20_HOST_ENABLE_REQ {
  uint32_t RequestVbus5v; /* 1 = request safety-gated 5V OTG boost via Mtk6366Battery; 0 = self-powered hub */
  uint32_t Reserved;
} MTK_MUSB20_HOST_ENABLE_REQ;

typedef struct _MTK_MUSB20_STATUS {
  uint32_t StructVersion;
  uint32_t StructSize;
  uint32_t Running;
  uint32_t MappedMmioCount;
  uint32_t ConnectedIrqCount;
  uint32_t UcxReady;
  uint32_t DiagStage;
  uint32_t LastNtStatus;

  uint32_t HostActive;
  uint32_t Otg5vActive;
  uint32_t OtgDenyReason;
  uint32_t BatterySocPct;
  uint32_t BatteryVbatMv;
  uint32_t ChargerVbusMv;

  uint32_t PortConnected;
  uint32_t PortEnabled;
  uint32_t PortSpeed;
  uint32_t VbusError;

  uint32_t MusbHwvers;
  uint32_t MusbPower;
  uint32_t MusbDevctl;
  uint32_t MusbIntrusb;
  uint32_t TphyDtm0;
  uint32_t TphyDtm1;

  uint32_t IrqCount;
  uint32_t UcxUrbCount;
  uint32_t CtrlXferCount;
  uint32_t BulkTxBytes;
  uint32_t BulkRxBytes;
  uint32_t ErrorCount;

  /* Optional last direct BOT/SCSI probe result */
  uint32_t MscReady;
  uint32_t MscVidPid;
  uint32_t MscBlockCount;
  uint32_t MscBlockSize;
  uint32_t MscMbrSig;
  char     MscVendor[12];
  char     MscProduct[20];

  /* v2 telemetry: Interrupt IN packets, active slots, enumerated devices, last URB status */
  uint32_t IntInPktCount;
  uint32_t ActiveIntSlots;
  uint32_t DevCount;
  uint32_t LastUrbStatus;

  /* v3 telemetry: AW35615 Type-C CC/DRP automatic OTG state via Audio I2C6 proxy */
  uint32_t AutoOtgEnabled;
  uint32_t ManualHostMode;
  uint32_t AudioProxyReady;
  uint8_t  AwDetected;
  uint8_t  AwDeviceId;
  uint8_t  AwRole;          /* 0=Unk, 1=DRP_TOGGLE, 2=SINK, 3=SOURCE, 4=MANUAL_SRC */
  uint8_t  AwActiveCc;      /* 0=None, 1=CC1, 2=CC2 */
  uint8_t  AwCc1State;
  uint8_t  AwCc2State;
  uint8_t  AwVbusOk;
  uint8_t  AwLastTogss;
  uint8_t  AwLastStatus0;
  uint8_t  AwLastControl2;
  uint8_t  AwLastSwitches0;
  uint8_t  DrvbusFlags;     /* bit0=BtProxyReady, bit1=Gpio86Dout, bit2=Gpio86Din */
  uint32_t AwIoErrCount;
  uint32_t AutoAttachCount;
  uint32_t AutoDetachCount;
} MTK_MUSB20_STATUS;

#endif /* MTK_MUSB20_HOST_IOCTL_H_ */
