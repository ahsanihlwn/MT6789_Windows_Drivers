/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Shared user/kernel diagnostic & charger-policy IOCTL contract for Mtk6366Sc89890hBat.sys.
 */
#ifndef MTK_MUSB20_BATTERY_IOCTL_H_
#define MTK_MUSB20_BATTERY_IOCTL_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif
#include <stdint.h>

#define MTK_BAT_DEVICE_PATH_WIN32   L"\\\\.\\Mtk6366Battery"
#define MTK_BAT_DOS_DEVICE_NAME     L"\\DosDevices\\Mtk6366Battery"
#define MTK_BAT_NT_DEVICE_NAME      L"\\Device\\Mtk6366Battery0"

#define FILE_DEVICE_MTK_BAT         0x8051U

#define IOCTL_MTK_BAT_GET_TELEMETRY \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_BAT_SET_CHARGER_POLICY \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_BAT_REANCHOR_OCV \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_BAT_SET_PROFILE_ID \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_BAT_AUDIO_PWRAP_RW \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x804, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_BAT_USB_OTG_CTRL \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* Strictly read-only PMIC TOPSTATUS (0x0028) key snapshot for MtkDispPwr/Buttons.
 * Bit 1 = Power key (active-low: 0=pressed), Bit 3 = Volume Down (active-low: 0=pressed).
 * Performs zero PMIC writes and never touches reset/charger/LDO registers. */
#define IOCTL_MTK_BAT_READ_PMIC_KEYS \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_BAT_GET_POLL_DIAG \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x808, METHOD_BUFFERED, FILE_READ_ACCESS)
#define MTK_BAT_POLL_DIAG_VERSION 1U
typedef struct _MTK_BAT_POLL_DIAG {
  uint32_t Version;
  uint32_t Size;
  uint32_t Ticks;
  uint32_t Runs;
  uint32_t Updates;
  uint32_t NotifyBegin;
  uint32_t NotifyEnd;
  uint32_t Pending;
} MTK_BAT_POLL_DIAG;

/* Read only the two MT6366 GPU regulators through the PWRAP owner. */
#define IOCTL_MTK_BAT_READ_GPU_RAILS \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x807, METHOD_BUFFERED, FILE_READ_ACCESS)
#define MTK_BAT_GPU_RAILS_VERSION 1U

/* Explicit opt-in bounded GPU rail voltage ramp (850..900 mV, 6.25 mV steps). */
#define IOCTL_MTK_BAT_SET_GPU_RAILS \
  CTL_CODE(FILE_DEVICE_MTK_BAT, 0x809, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define MTK_BAT_SET_GPU_RAILS_MAGIC 0x5241494CU /* 'RAIL' */

typedef struct _MTK_BAT_SET_GPU_RAILS_REQ {
  uint32_t Magic;
  uint32_t TargetUv;
} MTK_BAT_SET_GPU_RAILS_REQ;

#define MTK_BAT_OTG_OP_STATUS      0U
#define MTK_BAT_OTG_OP_ENABLE_5V   1U
#define MTK_BAT_OTG_OP_DISABLE_5V  2U

#define MTK_BAT_OTG_ALLOW            0U
#define MTK_BAT_OTG_DENY_LOW_SOC     1U
#define MTK_BAT_OTG_DENY_LOW_VBAT    2U
#define MTK_BAT_OTG_DENY_EXT_VBUS    3U
#define MTK_BAT_OTG_DENY_JEITA_FAULT 4U
#define MTK_BAT_OTG_DENY_CHG_FAULT   5U
#define MTK_BAT_OTG_DENY_QUARANTINED 6U
#define MTK_BAT_OTG_DENY_BAD_CHIP    7U

#define MTK_BAT_TELEMETRY_VERSION   2U

typedef struct _MTK_BAT_TELEMETRY {
  uint32_t Version;
  uint32_t Size;
  uint32_t SampleCount;
  uint32_t Running;
  uint32_t PwrapFault;
  uint32_t I2c5Fault;
  uint32_t ChargerQuarantined;
  uint32_t ProfileId;
  uint32_t AnchorSource;
  uint32_t CarResyncCount;

  /* Battery Windows-reported values */
  uint32_t PowerState;
  uint32_t SocPermille;
  uint32_t SocPercent;
  uint32_t OcvSocPermille;
  uint32_t OcvMvX10;
  uint32_t FullChargedMwh;
  uint32_t RemainingMwh;
  uint32_t VoltageMv;
  int32_t  RateMw;
  uint32_t EstimatedSec;

  /* Raw PMIC / Fuel Gauge / NTC readings */
  uint32_t BatAdcMv;
  uint16_t BatAdcRaw;
  uint16_t BatTempRaw;
  uint32_t BatTempMv;
  int32_t  BatTempDeciC;
  int32_t  IbatMaX10;
  int32_t  CarUnits;
  uint8_t  VbatValid;
  uint8_t  GaugeValid;
  uint8_t  TempValid;
  uint8_t  RtcSocPct;
  uint8_t  Con0SocPct;
  uint8_t  PersistLoaded;
  uint8_t  PersistSaved;
  uint8_t  Reserved0;

  /* SC89890H Charger telemetry & active policy */
  uint32_t ChargerPolicyMode;
  uint32_t JeitaZone;
  uint8_t  ChargerValid;
  uint8_t  ChipPn;
  uint8_t  ChipRev;
  uint8_t  VbusGd;
  uint8_t  PgStat;
  uint8_t  VbusStat;
  uint8_t  ChrgStat;
  uint8_t  FaultReg;
  uint8_t  EnHiz;
  uint8_t  EnIlim;
  uint8_t  ChgConfig;
  uint8_t  OtgConfig;
  uint8_t  VdpmStat;
  uint8_t  IdpmStat;
  uint8_t  ConvRate;
  uint8_t  WatchdogBits;
  uint32_t VbusMv;
  uint32_t ChgVbatMv;
  uint32_t ChgVsysMv;
  uint32_t ChgIchgrMa;
  uint32_t IinlimMa;
  uint32_t IchgMa;
  uint32_t VregMv;
  uint32_t VindpmMv;
  uint32_t AdaptiveIinlimMa;
  uint32_t AdaptiveCeilingMa;
  uint32_t ChargerWriteCount;
  uint32_t ChargerErrorCount;
  uint32_t PwrapTxCount;
  uint32_t I2c5TxCount;
  uint8_t  ChargerRawRegs[0x15];
  uint8_t  Reserved1[3];

  /* AW35615 Type-C CC Rp & USB-PD Sink telemetry (v2) */
  uint8_t  AwDetected;
  uint8_t  AwDeviceId;
  uint8_t  AwCc1Bc;
  uint8_t  AwCc2Bc;
  uint8_t  AwActiveCc;
  uint8_t  AwVbusOk;
  uint16_t AwRpMa;
  uint8_t  PdAttempted;
  uint8_t  PdContractOk;
  uint8_t  PdPdoCount;
  uint8_t  PdSelectedIdx;
  uint16_t PdMv;
  uint16_t PdMa;
  uint32_t PdSrcPdos[7];
} MTK_BAT_TELEMETRY;

typedef struct _MTK_BAT_POLICY_REQUEST {
  uint32_t PolicyMode; /* MTK_MUSB20_CHARGER_POLICY_MODE */
} MTK_BAT_POLICY_REQUEST;

typedef struct _MTK_BAT_PROFILE_REQUEST {
  uint32_t ProfileId;  /* 0 = battery0, 1 = battery1 */
} MTK_BAT_PROFILE_REQUEST;

typedef struct _MTK_BAT_AUDIO_PWRAP_REQ {
  uint16_t Reg;
  uint16_t Value;
  uint8_t  IsWrite;
  uint8_t  Reserved[3];
} MTK_BAT_AUDIO_PWRAP_REQ;

typedef struct _MTK_BAT_AUDIO_PWRAP_RESP {
  uint16_t Value;
  uint16_t StatusOk;
} MTK_BAT_AUDIO_PWRAP_RESP;

typedef struct _MTK_BAT_USB_OTG_REQ {
  uint32_t Op;         /* MTK_BAT_OTG_OP_* */
  uint32_t Reserved;
} MTK_BAT_USB_OTG_REQ;

typedef struct _MTK_BAT_USB_OTG_RESP {
  uint32_t StatusOk;
  uint32_t DenyReason; /* MTK_BAT_OTG_ALLOW or MTK_BAT_OTG_DENY_* */
  uint32_t OtgActive;
  uint32_t VbusGd;
  uint32_t VbusMv;
  uint32_t SocPercent;
  uint32_t VbatMv;
  uint8_t  ChipPn;
  uint8_t  Reg03;
  uint8_t  Reg0A;
  uint8_t  AwDetected;
} MTK_BAT_USB_OTG_RESP;

typedef struct _MTK_BAT_PMIC_KEYS_RESP {
  uint16_t TopStatus;  /* MT6366/MT6358 TOPSTATUS (0x0028) raw 16-bit value */
  uint16_t StatusOk;   /* 1 = valid live read, 0 = unavailable/fault */
  uint32_t SampleSeq;  /* Monotonic read counter inside Mtk6366Battery */
} MTK_BAT_PMIC_KEYS_RESP;

typedef struct _MTK_BAT_GPU_RAILS_RESP {
  uint32_t Version;
  uint32_t Size;
  uint64_t SampleQpc;
  uint16_t VgpuEnable;
  uint16_t VgpuSelector;
  uint16_t VgpuStatus;
  uint16_t VsramEnable;
  uint16_t VsramSelector;
  uint16_t VsramActiveSelector;
  uint16_t VsramStatus;
  uint16_t Reserved;
} MTK_BAT_GPU_RAILS_RESP;

#endif /* MTK_MUSB20_BATTERY_IOCTL_H_ */
