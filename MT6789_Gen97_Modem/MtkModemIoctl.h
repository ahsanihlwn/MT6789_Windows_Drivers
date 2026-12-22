/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Shared user/kernel IOCTL contract for MtkGen97Modem.sys (ACPI\SANI0009).
 */
#ifndef MTK_GEN97MD_IOCTL_H_
#define MTK_GEN97MD_IOCTL_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif
#include <stdint.h>

#define MTK_GEN97MD_USER_DEVICE_PATH   "\\\\.\\MtkGen97Modem"
#define MTK_GEN97MD_DOS_DEVICE_NAME    L"\\DosDevices\\MtkGen97Modem"
#define MTK_GEN97MD_NT_DEVICE_NAME     L"\\Device\\MtkGen97Modem"

#define FILE_DEVICE_MTK_MODEM     0x8059U

#define IOCTL_MTK_GEN97MD_GET_TELEMETRY \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_GEN97MD_RELEASE_MODEM \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_GEN97MD_SEND_AT \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_GEN97MD_POLL_FS_REQ \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_GEN97MD_SEND_FS_RESP \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x804, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_GEN97MD_DUMP_TAGS \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_GEN97MD_DUMP_MEM \
  CTL_CODE(FILE_DEVICE_MTK_MODEM, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS)

#define MTK_GEN97MD_TELEMETRY_VERSION  4U
#define MTK_GEN97MD_FS_MAX_PKT_BYTES   4096U
#define MTK_GEN97MD_AT_MAX_BYTES       512U
#define MTK_GEN97MD_MAX_DUMP_TAGS      32U
#define MTK_GEN97MD_MAX_DUMP_SMEM      24U

typedef struct _MTK_GEN97MD_TELEMETRY {
  uint32_t StructVersion;
  uint32_t StructSize;
  uint32_t Running;
  uint32_t MappedMmioCount;
  uint32_t ConnectedIrqCount;
  uint32_t DiagStage;
  uint32_t LastNtStatus;

  /* LK handoff & hardware status */
  uint32_t TagPa;
  uint32_t TagVersion;
  uint32_t TagCount;
  uint32_t MkimgMagic;
  uint32_t MkimgDsize;
  char     MkimgName[36];
  uint32_t ApCcifRchnum;
  uint32_t ApCcifBusy;
  uint32_t Md1Cfg300;
  uint32_t SmcCheckDone;
  uint32_t SmcBootStatus;
  uint32_t SmcBootSta0;
  uint32_t SmcBootSta1;
  uint32_t SmcBootSlave;
  uint32_t SmcLetGoRet;
  uint32_t SmcCheckFlags[3];
  uint32_t NbtrMdPa;
  uint32_t NbtrSize;
  uint32_t NbtrWord0;
  uint32_t NbtrWord1;
  uint32_t RuntimeApPa;
  uint32_t RuntimeMdPa;
  uint32_t RuntimeMapped;
  uint32_t GpioMapped;
  uint32_t Sim1GpioPin;
  uint32_t Sim2GpioPin;
  uint32_t CcismApPa;
  uint32_t CcismMdPa;
  uint32_t CcismSize;
  uint32_t RingsReady;

  /* CCCI / MbbCx FSM & counters */
  uint32_t FsmState;
  uint32_t MdReleased;
  uint32_t Hs1Received;
  uint32_t Hs2Received;
  uint32_t Hs1RtBytes;
  uint32_t Hs1FeatCount;
  uint32_t LastRchSeen;
  uint32_t CtlRxCount;
  uint32_t LastCtlData0;
  uint32_t LastCtlData1;
  uint32_t LastCtlCh;
  uint32_t LastCtlRes;
  uint32_t LastRpcOp;
  uint32_t LastRpcUnhandled;
  uint32_t LastFsOp;
  uint32_t MdRtWord0;
  uint32_t MdRtWord1;
  uint32_t QReadable[9];
  uint32_t IrqCount;
  uint32_t RpcRxCount;
  uint32_t RpcTxCount;
  uint32_t FsRxCount;
  uint32_t FsTxCount;
  uint32_t AtTxCount;
  uint32_t AtRxCount;
  uint32_t MbimCmdCount;
  uint32_t MbimOpen;
  uint32_t AdapterCreated;
  uint32_t LastError;
  uint8_t  Hs1MdFeatures[64];

  /* Real SIM & Cellular state (never fabricated) */
  uint32_t SimReadyState;
  uint32_t PinType;
  uint32_t PinState;
  uint32_t HwRadioOn;
  uint32_t SwRadioOn;
  uint32_t RegState;
  uint32_t DataClass;
  uint32_t PacketState;
  uint32_t Rssi;
  uint32_t ErrorRate;
  char     Imei[20];
  char     Imsi[20];
  char     Iccid[24];
  char     ProviderId[12];
  char     ProviderName[32];

  /* DPMAIF v1 data-plane & active PDN IP/DNS telemetry (v4) */
  uint32_t DpmaifReady;
  uint32_t DpmaifErr;
  uint32_t DpmaifIrqCount;
  uint32_t DpmaifTxPkts;
  uint32_t DpmaifTxBytes;
  uint32_t DpmaifTxDrops;
  uint32_t DpmaifRxPkts;
  uint32_t DpmaifRxBytes;
  uint32_t DpmaifRxDrops;
  uint32_t DpmaifPitWrIdx;
  uint32_t DpmaifPitRdIdx;
  uint32_t DpmaifUlWidx;
  uint32_t DpmaifUlRidx;
  uint32_t SessionActive;
  uint32_t PdnTransIntfId;
  uint32_t PdnNetifId;
  uint32_t PdnIpv4Valid;
  uint32_t PdnMtu;
  uint8_t  PdnIpv4[4];
  uint8_t  PdnDns1[4];
  uint8_t  PdnDns2[4];
  uint8_t  ActiveSlot;
  uint8_t  SlotSwitchPending;
  uint8_t  PdnPad[2];
} MTK_GEN97MD_TELEMETRY;

typedef struct _MTK_GEN97MD_AT_XFER {
  uint32_t Len;
  char     Data[MTK_GEN97MD_AT_MAX_BYTES];
} MTK_GEN97MD_AT_XFER;

typedef struct _MTK_GEN97MD_FS_PKT {
  uint32_t Len;
  uint8_t  Data[MTK_GEN97MD_FS_MAX_PKT_BYTES];
} MTK_GEN97MD_FS_PKT;

typedef struct _MTK_GEN97MD_TAG_DUMP_ENTRY {
  char     Name[64];
  uint32_t DataOffset;
  uint32_t DataSize;
  uint32_t NextOffset;
  uint32_t Val0;
  uint32_t Val1;
} MTK_GEN97MD_TAG_DUMP_ENTRY;

typedef struct _MTK_GEN97MD_SMEM_DUMP_ENTRY {
  uint64_t ApPhy;
  uint32_t Id;
  uint32_t Offset;
  uint32_t Size;
  uint32_t MdPhy;
} MTK_GEN97MD_SMEM_DUMP_ENTRY;

typedef struct _MTK_GEN97MD_TAG_DUMP {
  uint32_t              TagPa;
  uint32_t              TagVersion;
  uint32_t              TagCount;
  uint32_t              SmemCount;
  MTK_GEN97MD_TAG_DUMP_ENTRY  Tags[MTK_GEN97MD_MAX_DUMP_TAGS];
  MTK_GEN97MD_SMEM_DUMP_ENTRY Smem[MTK_GEN97MD_MAX_DUMP_SMEM];
} MTK_GEN97MD_TAG_DUMP;

typedef struct _MTK_GEN97MD_MEM_DUMP {
  uint32_t ExSmemApPa;
  uint32_t ExSmemMdPa;
  uint32_t ExSmemSize;
  uint32_t ApRtLen;
  uint32_t ErrTraceLen;
  uint32_t Smem16Size;
  uint32_t Smem18Size;
  uint32_t Reserved0;
  uint8_t  ApCcifSram[512];
  uint8_t  MdCcifSram[512];
  uint8_t  ExSmem[2048];
  uint8_t  MdssDbg[176];
  uint8_t  Nbtr[4096];
  uint8_t  ApRt[1024];
  uint8_t  MdRt[512];
  uint8_t  ErrTrace[2048];
  uint8_t  Smem16[4096];
  uint8_t  Smem18[4096];
  uint32_t DpmaifState[12];
} MTK_GEN97MD_MEM_DUMP;

#endif /* MTK_GEN97MD_IOCTL_H_ */
