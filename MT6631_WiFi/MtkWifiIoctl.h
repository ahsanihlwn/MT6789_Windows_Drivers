/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Shared user/kernel IOCTL contract for MtkWifi6631.sys (ACPI\SANI0007).
 */
#ifndef MTK_WIFI6631_IOCTL_H_
#define MTK_WIFI6631_IOCTL_H_

#include <stdint.h>

#define MTK_WIFI6631_NT_DEVICE_NAME     L"\\Device\\MtkWifi6631"
#define MTK_WIFI6631_DOS_LINK_NAME      L"\\DosDevices\\MtkWifi6631"
#define MTK_WIFI6631_USER_DEVICE_PATH   "\\\\.\\MtkWifi6631"

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
  (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#define FILE_DEVICE_UNKNOWN 0x00000022u
#define METHOD_BUFFERED     0u
#define FILE_ANY_ACCESS     0u
#endif

#define IOCTL_MTK_WIFI6631_GET_TELEMETRY \
  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x910u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_WIFI6631_GET_BSS_LIST \
  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x911u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_WIFI6631_TRIGGER_SCAN \
  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x912u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_WIFI6631_SET_TX_MODE \
  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x913u, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define MTK_WIFI6631_MAX_BSS_SUMMARY 32u

typedef struct {
  uint32_t StructVersion;
  uint32_t Running;
  uint32_t MappedMmioCount;
  uint32_t HasIrq;
  uint32_t FwFileLoaded;
  uint32_t FwFileBytes;
  uint32_t FwDownloadOk;
  uint32_t NicCapsOk;
  uint32_t LastErrorStage;
  uint32_t WpdmaGloCfg;
  uint32_t WpdmaIntSta;
  uint32_t HwVersion;
  uint32_t FwVersion;
  uint32_t TxCmdCount;
  uint32_t RxEvtCount;
  uint32_t RxDataCount;
  uint32_t WdiCmdCount;
  uint32_t WdiScanCount;
  uint32_t WdiIndicationsSent;
  uint32_t WdiLastMsgId;
  uint32_t RadioHwOn;
  uint32_t RadioSwOn;
  uint32_t PortCreated;
  uint32_t BssCount;
  uint32_t DiagStage;
  uint32_t LastNtStatus;
  uint8_t  MacAddr[6];
  uint8_t  Reserved[2];
  char     FwBuild[20];
  /* Extended STA Connect & DataPath telemetry (StructVersion >= 2) */
  uint32_t StaConnected;
  uint32_t ConnectFailStage;
  uint32_t ConnectAuthStatus;
  uint32_t ConnectAssocStatus;
  uint32_t StaAid;
  uint32_t KeysInstalledMask; /* BIT0=PTK, BIT1=GTK */
  uint32_t TxDataCount;
  uint32_t TxEapolCount;
  uint32_t RxEthCount;
  uint32_t RxEapolCount;
  uint8_t  StaBssid[6];
  uint8_t  StaChannel;
  uint8_t  Reserved2;
  /* Extended Interrupt & Latency telemetry (StructVersion >= 3) */
  uint32_t IsrCount;
  uint32_t DpcCount;
  uint32_t PollTimerHits;
  uint32_t WpdmaIntMsk;
  /* Extended RX Block Ack Reordering telemetry (StructVersion >= 4) */
  uint32_t RxBaAddCount;
  uint32_t RxBaReorderCount;
  uint32_t RxBaDupDropCount;
  uint32_t RxBaTimeoutCount;
  uint32_t RxBaBarCount;
  uint32_t RxBaNoSnCount;
} MTK_WIFI6631_TELEMETRY;

typedef struct {
  uint8_t  Bssid[6];
  uint8_t  Channel;
  int8_t   RssiDbm;
  uint8_t  SsidLen;
  uint8_t  HasRsn;
  uint8_t  HasWpa;
  uint8_t  Privacy;
  char     Ssid[36];
} MTK_WIFI6631_BSS_SUMMARY;

typedef struct {
  uint32_t            Count;
  MTK_WIFI6631_BSS_SUMMARY Entries[MTK_WIFI6631_MAX_BSS_SUMMARY];
} MTK_WIFI6631_BSS_LIST_RESP;

#endif /* MTK_WIFI6631_IOCTL_H_ */
