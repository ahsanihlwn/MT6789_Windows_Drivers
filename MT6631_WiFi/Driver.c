/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Windows 11 ARM64 KMDF 1.33 + NetAdapterCx 2.3 + WiFiCx 1.0 driver
 * for MediaTek MT6789 Platform (MediaTek MT6789 + MT6631) Wi-Fi Gen4m AXI HIF
 * (ACPI\SANI0007, \_SB.WIF0).
 *
 * Strictly disjoint from SAN I 033 ACPI\SANI0006 (\_SB.WCN0) and ACPI\SANI0005 (\_SB.BAT0):
 *   Mem0: 0x18004000 (len 0x3000)   -> WPDMA + DMASHDL
 *   Mem1: 0x7E2F0000 (len 0x210000) -> Wi-Fi EMI FW Regions 3 & 4 (+0x000000..+0x0CFFFF)
 *                                      + WPDMA DMA rings (+0x0D0000..+0x20FFFF = PA 0x7E3C0000..0x7E500000
 *                                      inside LK EMI-MPU Region 27)
 *   Int0: IRQ 441 (GIC SPI 0x199 + 32)
 */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <net/virtualaddress.h>
#include <net/wifi/exemptionaction.h>
#include <wificx.h>
#include <wdmsec.h>

#include "MtkConnSysRegs.h"
#include "MtkWifiGen4m.h"
#include "MtkWifiIoctl.h"
#include "MtkWifiWdiTlv.h"
#ifdef MTK_WIFI6631_VM_TEST
#include "MtkWifi6631Sim.h"
#endif

#define MTK_WIFI6631_POOL_TAG          'fW66'
#define MTK_WIFI6631_FW_PATH           L"\\SystemRoot\\System32\\drivers\\MtkWifi6631Fw.bin"
#define MTK_WIFI6631_FW_PATH_ALT  L"\\SystemRoot\\System32\\drivers\\MtkWifi6631.bin"
#define MTK_WIFI6631_PARAM_REG_PATH    L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\MtkWifi6631\\Parameters"
#define MTK_WIFI6631_WDI_BUF_MAX       16384u
#define MTK_WIFI6631_SW_RX_SLOTS       512u

typedef struct _MTK_WIFI6631_SW_RX_SLOT {
  UINT32 Len;
  UINT32 Pad;
  UINT8  Data[MTK_WIFI6631_MAX_ETH_FRAME];
} MTK_WIFI6631_SW_RX_SLOT;

typedef struct _MTK_WIFI6631_SW_RX_RING {
  UINT32              Head;
  UINT32              Tail;
  MTK_WIFI6631_SW_RX_SLOT Slots[MTK_WIFI6631_SW_RX_SLOTS];
} MTK_WIFI6631_SW_RX_RING;

typedef struct _MTK_WIFI6631_DEVICE_CTX {
  WDFDEVICE          Device;
  NETADAPTER         Adapter;
  WDFINTERRUPT       Interrupt;
  WDFWAITLOCK        HwLock;
  WDFSPINLOCK        StateLock;
  WDFSPINLOCK        TxLock;
  WDFSPINLOCK        RxLock;
  WDFWORKITEM        ScanWorkItem;
  WDFWORKITEM        ConnectWorkItem;
  WDFWORKITEM        DisconnectWorkItem;
  WDFWORKITEM        ResetWorkItem;
  WDFWORKITEM        KeyWorkItem;
  WDFWORKITEM        PowerSaveWorkItem;
  WDFTIMER           RxPollTimer;
  WDFTIMER           RxIdleTimer;
  PVOID              ConsoleCallback;
  volatile LONG      DisplayOff;
  UINT8              ActivePsProfile;

  volatile UCHAR    *WpdmaVa;
  ULONG              WpdmaLen;
  volatile UCHAR    *EmiVa;
  PHYSICAL_ADDRESS   EmiPa;
  ULONG              EmiLen;
  ULONG              MappedMmioCount;
  BOOLEAN            HasIrq;
  BOOLEAN            IrqArmed;
  ULONG              WpdmaIntMsk;

#ifdef MTK_WIFI6631_VM_TEST
  MTK_WIFI6631_SIM_HW   *SimHw;
  PUCHAR             VmRingMem[5];
#endif

  MTK_WIFI6631_DEV       WifiDev;
  MTK_WIFI6631_NIC_CAPS  NicCaps;
  MTK_WIFI6631_SCAN_BSS  BssCache[MTK_WIFI6631_MAX_SCAN_BSS];
  UINT32             BssCount;
  MTK_WIFI6631_SW_RX_RING  *RxSwRing;
  MTK_WIFI6631_RX_BA_STATE *RxBaState;

  UINT32             FwFileLoaded;
  UINT32             FwFileBytes;
  UINT32             FwDownloadOk;
  UINT32             NicCapsOk;
  UINT32             Running;
  UINT32             DiagStage;
  NTSTATUS           LastNtStatus;

  UINT32             WdiCmdCount;
  UINT32             WdiScanCount;
  UINT32             WdiIndicationsSent;
  UINT32             WdiLastMsgId;
  BOOLEAN            RadioHwOn;
  BOOLEAN            RadioSwOn;
  BOOLEAN            PortCreated;
  WDI_PORT_ID        PortId;

  /* Hardware control serialization (set > 0 during Scan/Connect/Disconnect/SetKey) */
  volatile LONG      HwControlBusy;

  /* Pending async WDI_TASK_SCAN parameters */
  LONG               ScanInProgress;
  WDI_PORT_ID        PendingScanPortId;
  UINT32             PendingScanTxId;
  BOOLEAN            PendingScanFromWdi;
  BOOLEAN            PendingScanForceLive;
  UINT32             LastScanTrigger;

  /* Pending async WDI_TASK_CONNECT parameters */
  LONG               ConnectInProgress;
  WDI_PORT_ID        PendingConnectPortId;
  UINT32             PendingConnectTxId;
  PUCHAR             PendingConnectTlv;
  UINT32             PendingConnectTlvLen;

  /* Pending async WDI_TASK_DISCONNECT parameters */
  LONG               DisconnectInProgress;
  WDI_PORT_ID        PendingDisconnectPortId;
  UINT32             PendingDisconnectTxId;
  BOOLEAN            PendingDisconnectFromWdi;

  /* Pending async WDI_TASK_DOT11_RESET parameters */
  LONG               ResetInProgress;
  WDI_PORT_ID        PendingResetPortId;
  UINT32             PendingResetTxId;

  /* Pending async WDI_SET_ADD/DELETE_CIPHER_KEYS parameters (defer WaitLock to PASSIVE_LEVEL) */
  LONG               KeyInProgress;
  WIFIREQUEST        PendingKeyRequest;
  PUCHAR             PendingKeyTlv;
  UINT32             PendingKeyTlvLen;
  BOOLEAN            PendingKeyIsDelete;

  /* Live STA link & crypto state */
  BOOLEAN            PairwiseKeyInstalled;
  BOOLEAN            GroupKeyInstalled;
  UINT32             ConnectFailStage;
  UINT32             ConnectAuthStatus;
  UINT32             ConnectAssocStatus;
  UINT32             ActiveAuthAlgo;
  UINT32             ActiveUnicastCipher;
  UINT32             ActiveMulticastCipher;
  UINT8              ActiveMac[6];

  /* Datapath & EAPOL diagnostics */
  volatile LONG      TxQueuesCreated;
  volatile LONG      RxQueuesCreated;
  volatile LONG      RxAdvCalls;
  volatile LONG      RxIndicated;
  volatile LONG      RxDropped;
  volatile LONG      TxAdvCalls;
  volatile LONG      TxPktsSeen;
  volatile LONG      TxSendFail;
  volatile LONG      IsrCount;
  volatile LONG      DpcCount;
  volatile LONG      PollTimerHits;
  UINT32             RxMaxBurst;
  UINT32             RxEapolLen;
  UINT32             RxEapolDw0;
  UINT32             RxEapolDw1;
  UINT32             RxEapolDw2;
  UINT32             RxEapolKeyInfo;
  UINT32             RxFragOff;
  UINT32             RxFragCap;
  UINT32             RxPktBegin;
  UINT32             RxPktEnd;
  UINT32             RxFragBegin;
  UINT32             RxFragEnd;
  UINT32             DisconnCalls;
  UINT32             DisconnOk;
  UINT16             RxDot11Seq;
  UINT32             TxFirstLen;
  UINT32             TxFirstDw0;
  UINT32             TxFirstEthType;
  UINT32             TxFirstExemp;
  UINT32             TxFirstProt;
  UINT32             TxDataMode;
  UINT32             TxDataRawLen;
  UINT32             TxDataRawDw0;
  UINT32             TxDataRawDw1;
  UINT32             TxDataRawDw6;
  UINT32             TxDataRawDw7;
  UINT32             TxDataRawDw8;
  UINT32             TxDataEthLen;
  UINT32             TxDataEthDw0;
  UINT32             TxDataEthDw3;
  UINT32             TxDataDot11Ok;
  UINT32             TxDataProt;
  UINT32             TxDataExemp;
  volatile LONG      TxDataFallbackCount;
  UINT32             ConnectSuccessCount;
  UINT32             ConnectFailCount;
  UINT32             LastFailStage;
  UINT32             LastFailChannel;
  UINT32             LastFailAuthSt;
  UINT32             LastFailAssocSt;
  UINT32             LastFailSsid0;
  UINT32             RoamTaskCount;
  UINT32             RadioOffCount;
  UINT32             RadioOnCount;
  UINT32             LastUnknownWdiMsg;
  UINT32             ScanCachedSkipCount;
  ULONGLONG          LastLiveScanMs;
} MTK_WIFI6631_DEVICE_CTX, *PMTK_WIFI6631_DEVICE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_WIFI6631_DEVICE_CTX, GetWifiDevCtx)

typedef struct _MTK_WIFI6631_ADAPTER_CTX {
  WDFDEVICE          Device;
  NETPACKETQUEUE     TxQueue;
  NETPACKETQUEUE     RxQueue;
  BOOLEAN            TxQueueStarted;
  BOOLEAN            TxNotifyEnabled;
  BOOLEAN            RxQueueStarted;
  BOOLEAN            RxNotifyEnabled;
} MTK_WIFI6631_ADAPTER_CTX, *PMTK_WIFI6631_ADAPTER_CTX;

#define MTK_WIFI6631_WPDMA_INT_RX_BOTH (MTK_WIFI6631_WPDMA_INT_RX_DONE0 | MTK_WIFI6631_WPDMA_INT_RX_DONE1)

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_WIFI6631_ADAPTER_CTX, GetWifiAdapterCtx)

typedef struct _MTK_WIFI6631_QUEUE_CTX {
  NETADAPTER                 Adapter;
  const NET_RING_COLLECTION *Rings;
  NET_EXTENSION              VaExt;
  NET_EXTENSION              ExemptionExt;
  UINT8                      TxScratch[MTK_WIFI6631_MAX_DOT11_FRAME];
  UINT8                      TxEthBuf[MTK_WIFI6631_MAX_ETH_FRAME];
} MTK_WIFI6631_QUEUE_CTX, *PMTK_WIFI6631_QUEUE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_WIFI6631_QUEUE_CTX, GetWifiQueueCtx)

static WDFDEVICE gControlDevice = NULL;
static PMTK_WIFI6631_DEVICE_CTX gActiveWifiCtx = NULL;
static BOOLEAN gN9FwBooted = FALSE;
static volatile LONG gPnpDeviceCount = 0;

/* ==================== Registry Diagnostics Helper ==================== */

static VOID WriteDiagDword(PCWSTR Name, ULONG Value) {
  OBJECT_ATTRIBUTES oa;
  UNICODE_STRING keyPath, valName;
  HANDLE hKey = NULL;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  RtlInitUnicodeString(&keyPath, MTK_WIFI6631_PARAM_REG_PATH);
  InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
    RtlInitUnicodeString(&valName, Name);
    (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
    ZwClose(hKey);
  }
}

/* ==================== Hardware Callbacks for MtkWifi6631 Core ==================== */

static uint32_t WinWifiReadWpdma32(void *Ctx, uint32_t OffFrom4000) {
  PMTK_WIFI6631_DEVICE_CTX d = (PMTK_WIFI6631_DEVICE_CTX)Ctx;
  if (!d || !d->WpdmaVa || OffFrom4000 + 4u > d->WpdmaLen) return 0u;
  return READ_REGISTER_ULONG((volatile ULONG *)(d->WpdmaVa + OffFrom4000));
}

static void WinWifiWriteWpdma32(void *Ctx, uint32_t OffFrom4000, uint32_t Val) {
  PMTK_WIFI6631_DEVICE_CTX d = (PMTK_WIFI6631_DEVICE_CTX)Ctx;
  if (!d || !d->WpdmaVa || OffFrom4000 + 4u > d->WpdmaLen) return;
  WRITE_REGISTER_ULONG((volatile ULONG *)(d->WpdmaVa + OffFrom4000), Val);
  KeMemoryBarrier();
}

static bool WinWifiWriteEmi(void *Ctx, uint32_t EmiOffset, const uint8_t *Data, uint32_t Len) {
  PMTK_WIFI6631_DEVICE_CTX d = (PMTK_WIFI6631_DEVICE_CTX)Ctx;
  uint32_t rel;
  uint32_t i;
  if (!d || !d->EmiVa || !Data || Len == 0u) return false;
  /* Mem1 is mapped starting at 0x7E2F0000 (EMI offset 0x2F0000) */
  if (EmiOffset < 0x2F0000u) return false;
  rel = EmiOffset - 0x2F0000u;
  if (rel > d->EmiLen || Len > d->EmiLen - rel) return false;

  /* Copy 32-bit aligned words where possible, then trailing bytes, to Device/NC EMI */
  i = 0u;
  while (i + 4u <= Len) {
    ULONG word = (ULONG)Data[i] | ((ULONG)Data[i + 1u] << 8) |
                 ((ULONG)Data[i + 2u] << 16) | ((ULONG)Data[i + 3u] << 24);
    WRITE_REGISTER_ULONG((volatile ULONG *)(d->EmiVa + rel + i), word);
    i += 4u;
  }
  while (i < Len) {
    WRITE_REGISTER_UCHAR((volatile UCHAR *)(d->EmiVa + rel + i), Data[i]);
    ++i;
  }
  KeMemoryBarrier();
  return true;
}

static void WinWifiBarrier(void *Ctx, void *Va, size_t Len) {
  UNREFERENCED_PARAMETER(Ctx);
  UNREFERENCED_PARAMETER(Va);
  UNREFERENCED_PARAMETER(Len);
  KeMemoryBarrier();
#if defined(_M_ARM64)
  __dsb(_ARM64_BARRIER_SY);
#endif
}

static void WinWifiDelayUs(void *Ctx, uint32_t Us) {
  UNREFERENCED_PARAMETER(Ctx);
  if (Us == 0u) return;
  if (KeGetCurrentIrql() == PASSIVE_LEVEL && Us >= 1000u) {
    LARGE_INTEGER li;
    li.QuadPart = -((LONGLONG)Us * 10LL);
    KeDelayExecutionThread(KernelMode, FALSE, &li);
  } else {
    KeStallExecutionProcessor(Us);
  }
}

/* ==================== DMA Ring Carving (EMI Region 27) & Firmware File Loading ==================== */

#ifndef MTK_WIFI6631_VM_TEST
static BOOLEAN CarveEmiRing(
  volatile UCHAR *EmiVa,
  UINT64 EmiPa,
  ULONG EmiLen,
  ULONG *CursorOff,
  uint32_t Count,
  uint32_t BufStride,
  MTK_WIFI6631_DMA_RING *OutRing
) {
  ULONG descBytes = (ULONG)(((SIZE_T)Count * sizeof(MTK_WIFI6631_WPDMA_DESC) + 4095u) & ~(SIZE_T)4095u);
  ULONG bufBytes  = (ULONG)(((SIZE_T)Count * (SIZE_T)BufStride + 4095u) & ~(SIZE_T)4095u);
  ULONG off       = (*CursorOff + 4095u) & ~4095u;
  ULONG total     = descBytes + bufBytes;
  ULONG i;

  if (!EmiVa || !OutRing || off > EmiLen || total > EmiLen - off) return FALSE;

  for (i = 0u; i + 4u <= total; i += 4u) {
    WRITE_REGISTER_ULONG((volatile ULONG *)(EmiVa + off + i), 0u);
  }
  KeMemoryBarrier();

  OutRing->DescVa    = (MTK_WIFI6631_WPDMA_DESC *)(EmiVa + off);
  OutRing->DescPa    = EmiPa + (uint64_t)off;
  OutRing->BufVa     = (uint8_t *)(EmiVa + off + descBytes);
  OutRing->BufPa     = EmiPa + (uint64_t)off + (uint64_t)descBytes;
  OutRing->Count     = Count;
  OutRing->BufStride = BufStride;
  OutRing->Cidx      = 0u;
  OutRing->Didx      = 0u;
  *CursorOff         = off + total;
  return TRUE;
}
#endif

static NTSTATUS LoadWifiFwFile(PUCHAR *OutBuf, ULONG *OutSize) {
  UNICODE_STRING path;
  OBJECT_ATTRIBUTES oa;
  IO_STATUS_BLOCK iosb;
  HANDLE hFile = NULL;
  FILE_STANDARD_INFORMATION fsi;
  PUCHAR buf;
  NTSTATUS st;

  *OutBuf = NULL;
  *OutSize = 0u;

  RtlInitUnicodeString(&path, MTK_WIFI6631_FW_PATH);
  InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

  st = ZwCreateFile(&hFile, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
                    FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                    FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
  if (!NT_SUCCESS(st)) {
    RtlInitUnicodeString(&path, MTK_WIFI6631_FW_PATH_ALT);
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&hFile, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
  }
  if (!NT_SUCCESS(st)) return st;

  RtlZeroMemory(&fsi, sizeof(fsi));
  st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
  if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart < 256LL || fsi.EndOfFile.QuadPart > 0x200000LL) {
    ZwClose(hFile);
    return NT_SUCCESS(st) ? STATUS_INVALID_IMAGE_FORMAT : st;
  }

  buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)fsi.EndOfFile.LowPart, MTK_WIFI6631_POOL_TAG);
  if (!buf) {
    ZwClose(hFile);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, fsi.EndOfFile.LowPart, NULL, NULL);
  ZwClose(hFile);
  if (!NT_SUCCESS(st) || iosb.Information != fsi.EndOfFile.LowPart) {
    ExFreePoolWithTag(buf, MTK_WIFI6631_POOL_TAG);
    return NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
  }

  *OutBuf = buf;
  *OutSize = fsi.EndOfFile.LowPart;
  return STATUS_SUCCESS;
}

/* ==================== WiFiCx Indication Helpers ==================== */

static VOID SendWdiIndication(
  PMTK_WIFI6631_DEVICE_CTX Ctx,
  UINT16 MsgId,
  WDI_PORT_ID PortId,
  UINT32 TransactionId,
  NDIS_STATUS WdiStatus,
  const uint8_t *TlvBytes,
  uint32_t TlvLen
) {
  WDFMEMORY mem = NULL;
  PVOID raw = NULL;
  SIZE_T totalLen = sizeof(WDI_MESSAGE_HEADER) + (SIZE_T)TlvLen;
  WDI_MESSAGE_HEADER *hdr;

  if (!Ctx || !Ctx->Device || !Ctx->Running) return;
  if (!NT_SUCCESS(WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, MTK_WIFI6631_POOL_TAG,
                                  totalLen, &mem, &raw))) {
    return;
  }

  RtlZeroMemory(raw, totalLen);
  hdr = (WDI_MESSAGE_HEADER *)raw;
  hdr->PortId        = PortId;
  hdr->Status        = WdiStatus;
  hdr->TransactionId = TransactionId;

  if (TlvBytes && TlvLen > 0u) {
    RtlCopyMemory((PUCHAR)raw + sizeof(WDI_MESSAGE_HEADER), TlvBytes, TlvLen);
  }

  InterlockedIncrement((volatile LONG *)&Ctx->WdiIndicationsSent);
  WifiDeviceReceiveIndication(Ctx->Device, MsgId, mem);
  WdfObjectDelete(mem);
}

/* WiFiCx owns NetAdapterSetLinkState; client drivers report link state via
 * WDI_INDICATION_ASSOCIATION_RESULT / WDI_INDICATION_LINK_STATE_CHANGE / DISASSOCIATION. */

/* ==================== Datapath IRQ & Lock Helpers ==================== */

static VOID UpdateWpdmaRxIrqMask(PMTK_WIFI6631_DEVICE_CTX Ctx, BOOLEAN Enable) {
  ULONG mask = 0u;
  if (!Ctx || !Ctx->WpdmaVa) return;
  if (Enable && Ctx->HasIrq && Ctx->IrqArmed && Ctx->Running &&
      Ctx->WifiDev.StaConnected && Ctx->HwControlBusy == 0) {
    /* Unmask both RX0_DONE (data/EAPOL) and RX1_DONE (TX_FREE_DONE/ADDBA/DELBA) so heavy
     * uploads drain TX_FREE_DONE immediately and release Cut-Through TX0 slots without stalling. */
    mask = MTK_WIFI6631_WPDMA_INT_RX_BOTH;
  }
  if (Ctx->HasIrq && Ctx->Interrupt && Ctx->IrqArmed) {
    WdfInterruptAcquireLock(Ctx->Interrupt);
    if (!Ctx->IrqArmed || !Ctx->Running) mask = 0u;
    Ctx->WpdmaIntMsk = mask;
    WinWifiWriteWpdma32(Ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, mask);
    WdfInterruptReleaseLock(Ctx->Interrupt);
  } else {
    Ctx->WpdmaIntMsk = 0u;
    WinWifiWriteWpdma32(Ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, 0u);
  }
}

static VOID BeginHwControlSection(PMTK_WIFI6631_DEVICE_CTX Ctx) {
  InterlockedIncrement(&Ctx->HwControlBusy);
  UpdateWpdmaRxIrqMask(Ctx, FALSE);
  WdfWaitLockAcquire(Ctx->HwLock, NULL);
  /* Wait for any in-flight DISPATCH_LEVEL TX/RX callback that saw HwControlBusy == 0 */
  WdfSpinLockAcquire(Ctx->TxLock);
  WdfSpinLockRelease(Ctx->TxLock);
  WdfSpinLockAcquire(Ctx->RxLock);
  WdfSpinLockRelease(Ctx->RxLock);
}

static VOID EndHwControlSection(PMTK_WIFI6631_DEVICE_CTX Ctx, BOOLEAN RestoreRxIrq) {
  WdfWaitLockRelease(Ctx->HwLock);
  if (InterlockedDecrement(&Ctx->HwControlBusy) == 0 && RestoreRxIrq) {
    UpdateWpdmaRxIrqMask(Ctx, TRUE);
  }
}

static VOID ClearSwRxRing(PMTK_WIFI6631_DEVICE_CTX Ctx) {
  if (!Ctx || !Ctx->RxSwRing) return;
  WdfSpinLockAcquire(Ctx->RxLock);
  Ctx->RxSwRing->Head = 0u;
  Ctx->RxSwRing->Tail = 0u;
  MtkWifi6631RxBaReset(&Ctx->WifiDev);
  WdfSpinLockRelease(Ctx->RxLock);
}

static VOID MergeScanResultsIntoCache(PMTK_WIFI6631_DEVICE_CTX Ctx,
                                      const MTK_WIFI6631_SCAN_BSS *NewList,
                                      uint32_t NewCount) {
  uint32_t i, j;
  if (!Ctx || !NewList || NewCount == 0u) return;

  WdfSpinLockAcquire(Ctx->StateLock);
  for (i = 0u; i < NewCount && i < MTK_WIFI6631_MAX_SCAN_BSS; ++i) {
    const MTK_WIFI6631_SCAN_BSS *src = &NewList[i];
    BOOLEAN updated = FALSE;
    for (j = 0u; j < Ctx->BssCount && j < MTK_WIFI6631_MAX_SCAN_BSS; ++j) {
      MTK_WIFI6631_SCAN_BSS *dst = &Ctx->BssCache[j];
      if (RtlCompareMemory(dst->Bssid, src->Bssid, 6u) == 6u) {
        dst->RssiDbm = src->RssiDbm;
        if (src->Channel > 0u) dst->Channel = src->Channel;
        dst->Privacy = src->Privacy;
        if (src->HasRsn) dst->HasRsn = 1u;
        if (src->HasWpa) dst->HasWpa = 1u;
        if (src->SsidLen > 0u) {
          RtlCopyMemory(dst->Ssid, src->Ssid, sizeof(dst->Ssid));
          dst->SsidLen = src->SsidLen;
        }
        if (src->BodyLen >= 12u && (dst->BodyLen < 12u || src->SsidLen > 0u || src->IsProbeRsp)) {
          RtlCopyMemory(dst->Body, src->Body, sizeof(dst->Body));
          dst->BodyLen    = src->BodyLen;
          dst->IsProbeRsp = src->IsProbeRsp;
        }
        updated = TRUE;
        break;
      }
    }
    if (!updated) {
      if (Ctx->BssCount < MTK_WIFI6631_MAX_SCAN_BSS) {
        RtlCopyMemory(&Ctx->BssCache[Ctx->BssCount], src, sizeof(*src));
        Ctx->BssCount++;
      } else {
        /* Evict weakest-RSSI entry that is not the currently connected AP */
        UINT32 victim = 0u;
        int8_t minRssi = 127;
        for (j = 0u; j < MTK_WIFI6631_MAX_SCAN_BSS; ++j) {
          if (Ctx->WifiDev.StaConnected &&
              RtlCompareMemory(Ctx->BssCache[j].Bssid, Ctx->WifiDev.StaBssid, 6u) == 6u) {
            continue;
          }
          if (Ctx->BssCache[j].RssiDbm < minRssi) {
            minRssi = Ctx->BssCache[j].RssiDbm;
            victim  = j;
          }
        }
        RtlCopyMemory(&Ctx->BssCache[victim], src, sizeof(*src));
      }
    }
  }
  WdfSpinLockRelease(Ctx->StateLock);
}

static VOID ExecuteLiveScan(PMTK_WIFI6631_DEVICE_CTX Ctx, BOOLEAN ForceLive) {
  MTK_WIFI6631_SCAN_BSS *localList;
  SIZE_T listBytes = sizeof(MTK_WIFI6631_SCAN_BSS) * MTK_WIFI6631_MAX_SCAN_BSS;
  uint32_t count = 0u;
  BOOLEAN ok = FALSE;
  ULONGLONG nowMs = (ULONGLONG)KeQueryInterruptTime() / 10000ULL;

  /* Never stall an active connected STA data plane for 2.2s on periodic wlansvc
   * background scans once BssCache is populated. Disconnected scans, cache-miss
   * connects (EvtConnectWorkItem), and explicit IOCTL_MTK_WIFI6631_TRIGGER_SCAN pass
   * ForceLive=TRUE and always run a fresh hardware scan. */
  if (!ForceLive && Ctx->WifiDev.StaConnected && Ctx->BssCount > 0u) {
    Ctx->ScanCachedSkipCount++;
    return;
  }

  localList = (MTK_WIFI6631_SCAN_BSS *)ExAllocatePool2(POOL_FLAG_NON_PAGED, listBytes, MTK_WIFI6631_POOL_TAG);
  if (!localList) return;
  RtlZeroMemory(localList, listBytes);

  BeginHwControlSection(Ctx);
  if (Ctx->FwDownloadOk && Ctx->RadioSwOn && Ctx->RadioHwOn) {
    if (Ctx->WifiDev.StaConnected && Ctx->ActivePsProfile != 0u) {
      if (MtkWifi6631SetPowerSaveProfile(&Ctx->WifiDev, 0u)) {
        Ctx->ActivePsProfile = 0u;
        WriteDiagDword(L"ActivePsProfile", 0u);
      }
    }
    ok = MtkWifi6631ScanNetworks(&Ctx->WifiDev, true, localList,
                                  MTK_WIFI6631_MAX_SCAN_BSS, &count,
                                  Ctx->WifiDev.StaConnected ? 3200u : 4500u) ? TRUE : FALSE;
  }
  EndHwControlSection(Ctx, TRUE);

  if (Ctx->Running && Ctx->WifiDev.StaConnected && Ctx->PowerSaveWorkItem &&
      InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0) != 0) {
    WdfWorkItemEnqueue(Ctx->PowerSaveWorkItem);
  }

  if (count > 0u) {
    Ctx->LastLiveScanMs = nowMs;
    MergeScanResultsIntoCache(Ctx, localList, count);
  }
  UNREFERENCED_PARAMETER(ok);
  ExFreePoolWithTag(localList, MTK_WIFI6631_POOL_TAG);
}

static uint8_t MapWdiCipherToGen4m(uint32_t WdiCipher) {
  switch (WdiCipher) {
    case MTK_WIFI6631_WDI_CIPHER_ALGO_WEP40:  return MTK_WIFI6631_CIPHER_WEP40;
    case MTK_WIFI6631_WDI_CIPHER_ALGO_TKIP:   return MTK_WIFI6631_CIPHER_TKIP;
    case MTK_WIFI6631_WDI_CIPHER_ALGO_CCMP:   return MTK_WIFI6631_CIPHER_CCMP;
    case MTK_WIFI6631_WDI_CIPHER_ALGO_WEP104: return MTK_WIFI6631_CIPHER_WEP104;
    default:                         return MTK_WIFI6631_CIPHER_NONE;
  }
}

static BOOLEAN HasIeTag(const uint8_t *Ies, uint16_t Len, uint8_t Tag) {
  uint32_t pos = 0u;
  while (Ies && pos + 2u <= Len) {
    uint8_t t = Ies[pos];
    uint8_t l = Ies[pos + 1u];
    if (pos + 2u + (uint32_t)l > Len) break;
    if (t == Tag) return TRUE;
    pos += 2u + (uint32_t)l;
  }
  return FALSE;
}

static BOOLEAN HasWpa1VendorIe(const uint8_t *Ies, uint16_t Len) {
  uint32_t pos = 0u;
  while (Ies && pos + 2u <= Len) {
    uint8_t t = Ies[pos];
    uint8_t l = Ies[pos + 1u];
    if (pos + 2u + (uint32_t)l > Len) break;
    if (t == 221u && l >= 4u &&
        Ies[pos + 2u] == 0x00u && Ies[pos + 3u] == 0x50u &&
        Ies[pos + 4u] == 0xF2u && Ies[pos + 5u] == 0x01u) {
      return TRUE;
    }
    pos += 2u + (uint32_t)l;
  }
  return FALSE;
}

static uint32_t MapSuiteTypeToWdiCipher(uint8_t SuiteType) {
  switch (SuiteType) {
    case 1u: return MTK_WIFI6631_WDI_CIPHER_ALGO_WEP40;
    case 2u: return MTK_WIFI6631_WDI_CIPHER_ALGO_TKIP;
    case 4u: return MTK_WIFI6631_WDI_CIPHER_ALGO_CCMP;
    case 5u: return MTK_WIFI6631_WDI_CIPHER_ALGO_WEP104;
    default: return MTK_WIFI6631_WDI_CIPHER_ALGO_NONE;
  }
}

/* Extract the 4-byte Group Cipher Suite & up to 16 raw bytes from Beacon RSN IE (tag 48) */
static BOOLEAN ExtractBeaconRsnGroupSuite(const uint8_t *BeaconBody, uint16_t BodyLen,
                                          uint8_t OutSuite[4], uint8_t OutRaw16[16]) {
  uint32_t pos = 12u;
  OutSuite[0] = 0x00u; OutSuite[1] = 0x0Fu; OutSuite[2] = 0xACu; OutSuite[3] = 0x04u;
  if (OutRaw16) RtlZeroMemory(OutRaw16, 16u);
  if (!BeaconBody || BodyLen <= 14u) return FALSE;
  while (pos + 2u <= BodyLen) {
    uint8_t t = BeaconBody[pos];
    uint8_t l = BeaconBody[pos + 1u];
    if (pos + 2u + (uint32_t)l > BodyLen) break;
    if (t == 48u && l >= 6u) {
      /* RSN IE body: [0..1]=Version(1), [2..5]=GroupDataCipherSuite */
      RtlCopyMemory(OutSuite, BeaconBody + pos + 4u, 4u);
      if (OutRaw16) {
        uint32_t cl = ((uint32_t)l + 2u < 16u) ? ((uint32_t)l + 2u) : 16u;
        RtlCopyMemory(OutRaw16, BeaconBody + pos, cl);
      }
      return TRUE;
    }
    pos += 2u + (uint32_t)l;
  }
  return FALSE;
}

/* Extract the 4-byte Group Cipher Suite from Beacon WPA1 Vendor IE (0xDD 00-50-F2-01) */
static BOOLEAN ExtractBeaconWpaGroupSuite(const uint8_t *BeaconBody, uint16_t BodyLen,
                                          uint8_t OutSuite[4]) {
  uint32_t pos = 12u;
  OutSuite[0] = 0x00u; OutSuite[1] = 0x50u; OutSuite[2] = 0xF2u; OutSuite[3] = 0x02u;
  if (!BeaconBody || BodyLen <= 14u) return FALSE;
  while (pos + 2u <= BodyLen) {
    uint8_t t = BeaconBody[pos];
    uint8_t l = BeaconBody[pos + 1u];
    if (pos + 2u + (uint32_t)l > BodyLen) break;
    if (t == 221u && l >= 10u &&
        BeaconBody[pos + 2u] == 0x00u && BeaconBody[pos + 3u] == 0x50u &&
        BeaconBody[pos + 4u] == 0xF2u && BeaconBody[pos + 5u] == 0x01u) {
      /* WPA1 IE: +2..+5=OUI+Type, +6..+7=Ver(1), +8..+11=GroupCipherSuite */
      RtlCopyMemory(OutSuite, BeaconBody + pos + 8u, 4u);
      return TRUE;
    }
    pos += 2u + (uint32_t)l;
  }
  return FALSE;
}

static BOOLEAN CipherListContains(const uint32_t *List, uint8_t Count, uint32_t Cipher) {
  uint8_t i;
  for (i = 0u; i < Count; ++i) {
    if (List[i] == Cipher) return TRUE;
  }
  return FALSE;
}

static BOOLEAN LookupBestCachedBss(PMTK_WIFI6631_DEVICE_CTX Ctx,
                                   const MTK_WIFI6631_WDI_PARSED_CONNECT *Parsed,
                                   MTK_WIFI6631_SCAN_BSS *OutMatch) {
  BOOLEAN found = FALSE;
  UINT32 i, c;
  if (!Ctx || !Parsed || !OutMatch) return FALSE;

  WdfSpinLockAcquire(Ctx->StateLock);
  /* Pass 1: match any explicit WDI_TLV_CONNECT_BSS_ENTRY candidate (strongest RSSI wins) */
  if (Parsed->CandidateCount > 0u) {
    for (c = 0u; c < Parsed->CandidateCount && c < MTK_WIFI6631_WDI_MAX_CONNECT_CANDIDATES; ++c) {
      if (!Parsed->Candidates[c].HasBssid) continue;
      for (i = 0u; i < Ctx->BssCount && i < MTK_WIFI6631_MAX_SCAN_BSS; ++i) {
        const MTK_WIFI6631_SCAN_BSS *b = &Ctx->BssCache[i];
        if (RtlCompareMemory(b->Bssid, Parsed->Candidates[c].Bssid, 6u) == 6u) {
          if (!found || b->RssiDbm > OutMatch->RssiDbm) {
            RtlCopyMemory(OutMatch, b, sizeof(*OutMatch));
            found = TRUE;
          }
          break;
        }
      }
    }
  } else if (Parsed->HasBssid) {
    for (i = 0u; i < Ctx->BssCount && i < MTK_WIFI6631_MAX_SCAN_BSS; ++i) {
      const MTK_WIFI6631_SCAN_BSS *b = &Ctx->BssCache[i];
      if (RtlCompareMemory(b->Bssid, Parsed->Bssid, 6u) == 6u) {
        RtlCopyMemory(OutMatch, b, sizeof(*OutMatch));
        found = TRUE;
        break;
      }
    }
  }
  /* Pass 2: if no candidate BSSID matched, match by SSID (strongest RSSI wins) */
  if (!found && Parsed->SsidLen > 0u) {
    for (i = 0u; i < Ctx->BssCount && i < MTK_WIFI6631_MAX_SCAN_BSS; ++i) {
      const MTK_WIFI6631_SCAN_BSS *b = &Ctx->BssCache[i];
      if (b->SsidLen == Parsed->SsidLen &&
          RtlCompareMemory(b->Ssid, Parsed->Ssid, Parsed->SsidLen) == Parsed->SsidLen) {
        if (!found || b->RssiDbm > OutMatch->RssiDbm) {
          RtlCopyMemory(OutMatch, b, sizeof(*OutMatch));
          found = TRUE;
        }
      }
    }
  }
  WdfSpinLockRelease(Ctx->StateLock);
  return found;
}

static ULONG PackSsid4(const uint8_t *Ssid, uint8_t Len) {
  ULONG v = 0u;
  if (!Ssid) return 0u;
  if (Len > 0u) v |= (ULONG)Ssid[0];
  if (Len > 1u) v |= ((ULONG)Ssid[1] << 8);
  if (Len > 2u) v |= ((ULONG)Ssid[2] << 16);
  if (Len > 3u) v |= ((ULONG)Ssid[3] << 24);
  return v;
}

static VOID EvtConnectWorkItem(WDFWORKITEM WorkItem) {
  WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  WDI_PORT_ID portId = ctx->PendingConnectPortId;
  UINT32 txId = ctx->PendingConnectTxId;
  PUCHAR tlvIn = ctx->PendingConnectTlv;
  UINT32 tlvInLen = ctx->PendingConnectTlvLen;
  MTK_WIFI6631_WDI_PARSED_CONNECT *parsed = NULL;
  MTK_WIFI6631_CONNECT_RESULT *res = NULL;
  MTK_WIFI6631_SCAN_BSS *cachedMatch = NULL;
  PUCHAR indBuf = NULL;
  MTK_WIFI6631_CONNECT_REQ req;
  uint8_t mergedIes[300];
  uint16_t mergedIesLen = 0u;
  int8_t bssRssi = -60;
  BOOLEAN ok = FALSE;
  BOOLEAN foundMatch = FALSE;

  ctx->PendingConnectTlv = NULL;
  ctx->PendingConnectTlvLen = 0u;

  parsed      = (MTK_WIFI6631_WDI_PARSED_CONNECT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*parsed), MTK_WIFI6631_POOL_TAG);
  res         = (MTK_WIFI6631_CONNECT_RESULT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*res), MTK_WIFI6631_POOL_TAG);
  cachedMatch = (MTK_WIFI6631_SCAN_BSS *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*cachedMatch), MTK_WIFI6631_POOL_TAG);
  indBuf      = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 4096u, MTK_WIFI6631_POOL_TAG);

  if (!parsed || !res || !cachedMatch || !indBuf || !tlvIn || tlvInLen == 0u ||
      !MtkWifi6631WdiParseConnectTask(tlvIn, tlvInLen, parsed)) {
    SendWdiIndication(ctx, WDI_INDICATION_CONNECT_COMPLETE, portId, txId, NDIS_STATUS_FAILURE, NULL, 0u);
    goto Done;
  }

  /* Look up best candidate across BssCache; if missing or channel unknown, run one live scan first */
  foundMatch = LookupBestCachedBss(ctx, parsed, cachedMatch);
  if (!foundMatch || (cachedMatch->Channel == 0u && parsed->Channel == 0u)) {
    ExecuteLiveScan(ctx, TRUE);
    foundMatch = LookupBestCachedBss(ctx, parsed, cachedMatch);
  }
  if (foundMatch) {
    RtlCopyMemory(parsed->Bssid, cachedMatch->Bssid, 6u);
    parsed->HasBssid = 1u;
    if (cachedMatch->Channel > 0u) {
      parsed->Channel = cachedMatch->Channel;
      parsed->BandId  = (cachedMatch->Channel > 14u) ? MTK_WIFI6631_WDI_BAND_5000 : MTK_WIFI6631_WDI_BAND_2400;
    }
    if (parsed->SsidLen == 0u && cachedMatch->SsidLen > 0u) {
      RtlCopyMemory(parsed->Ssid, cachedMatch->Ssid, cachedMatch->SsidLen);
      parsed->SsidLen = cachedMatch->SsidLen;
    }
    if (cachedMatch->BodyLen > 0u) {
      uint16_t cl = (cachedMatch->BodyLen <= MTK_WIFI6631_MAX_BEACON_BODY) ? cachedMatch->BodyLen : MTK_WIFI6631_MAX_BEACON_BODY;
      RtlCopyMemory(parsed->BeaconBody, cachedMatch->Body, cl);
      parsed->BeaconBodyLen = cl;
    }
    bssRssi = cachedMatch->RssiDbm;
  }

  if (!parsed->HasBssid) {
    ctx->ConnectFailStage = 90u;
    ctx->ConnectFailCount++;
    ctx->LastFailStage   = 90u;
    ctx->LastFailChannel = 0u;
    ctx->LastFailSsid0   = PackSsid4(parsed->Ssid, parsed->SsidLen);
    WriteDiagDword(L"ConnectFailStage", ctx->ConnectFailStage);
    WriteDiagDword(L"ConnectFailCount", ctx->ConnectFailCount);
    WriteDiagDword(L"LastFailStage", ctx->LastFailStage);
    WriteDiagDword(L"LastFailSsid0", ctx->LastFailSsid0);
    SendWdiIndication(ctx, WDI_INDICATION_CONNECT_COMPLETE, portId, txId, NDIS_STATUS_FAILURE, NULL, 0u);
    goto Done;
  }

  if (parsed->AuthAlgo == 0u) parsed->AuthAlgo = MTK_WIFI6631_WDI_AUTH_ALGO_OPEN;
  if (parsed->Channel == 0u)  parsed->Channel = 1u;
  if (parsed->BandId == 0u)   parsed->BandId = (parsed->Channel > 14u) ? MTK_WIFI6631_WDI_BAND_5000 : MTK_WIFI6631_WDI_BAND_2400;

  RtlZeroMemory(&req, sizeof(req));
  RtlCopyMemory(req.Bssid, parsed->Bssid, 6u);
  RtlCopyMemory(req.OwnMac, ctx->ActiveMac, 6u);
  if (parsed->SsidLen > 0u) {
    RtlCopyMemory(req.Ssid, parsed->Ssid, parsed->SsidLen);
    req.SsidLen = parsed->SsidLen;
  }
  req.Channel  = parsed->Channel;
  req.Is5G     = (parsed->Channel > 14u || parsed->BandId == MTK_WIFI6631_WDI_BAND_5000) ? 1u : 0u;
  req.IsWpa2   = (parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_RSNA_PSK ||
                  parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_RSNA ||
                  parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_WPA_PSK) ? 1u : 0u;
  if (parsed->BeaconBodyLen >= 12u) {
    req.CapInfo = (uint16_t)((uint16_t)parsed->BeaconBody[10u] | ((uint16_t)parsed->BeaconBody[11u] << 8));
  }
  req.CipherId = MapWdiCipherToGen4m(parsed->UnicastCipher);
  if (req.IsWpa2 && req.CipherId == MTK_WIFI6631_CIPHER_NONE) {
    req.CipherId = MTK_WIFI6631_CIPHER_CCMP;
    parsed->UnicastCipher = MTK_WIFI6631_WDI_CIPHER_ALGO_CCMP;
  }

  /* Match MulticastCipher to the AP's actual Beacon RSN/WPA Group Data Cipher Suite!
   * Mixed TKIP+CCMP routers (e.g. WPA/WPA2-Auto) advertise Group=TKIP in their Beacon while
   * Windows sends MulticastCipherList=[CCMP, TKIP]; reporting CCMP to WDI breaks EAPOL M3. */
  {
    uint8_t rsnGrpSuite[4], wpaGrpSuite[4], rsnRaw[16];
    BOOLEAN hasBcnRsn = ExtractBeaconRsnGroupSuite(parsed->BeaconBody, parsed->BeaconBodyLen, rsnGrpSuite, rsnRaw);
    BOOLEAN hasBcnWpa = ExtractBeaconWpaGroupSuite(parsed->BeaconBody, parsed->BeaconBodyLen, wpaGrpSuite);
    BOOLEAN isRsna = (parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_RSNA_PSK || parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_RSNA);
    BOOLEAN isWpa1 = (parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_WPA_PSK  || parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_WPA);

    if (isRsna && hasBcnRsn) {
      uint32_t bcnMcast = MapSuiteTypeToWdiCipher(rsnGrpSuite[3]);
      if (bcnMcast != MTK_WIFI6631_WDI_CIPHER_ALGO_NONE &&
          (parsed->MulticastCipherCount == 0u ||
           CipherListContains(parsed->MulticastCiphers, parsed->MulticastCipherCount, bcnMcast))) {
        parsed->MulticastCipher = bcnMcast;
      }
    } else if (isWpa1 && hasBcnWpa) {
      uint32_t bcnMcast = MapSuiteTypeToWdiCipher(wpaGrpSuite[3]);
      if (bcnMcast != MTK_WIFI6631_WDI_CIPHER_ALGO_NONE &&
          (parsed->MulticastCipherCount == 0u ||
           CipherListContains(parsed->MulticastCiphers, parsed->MulticastCipherCount, bcnMcast))) {
        parsed->MulticastCipher = bcnMcast;
      }
    }
    if (req.IsWpa2 && parsed->MulticastCipher == MTK_WIFI6631_WDI_CIPHER_ALGO_NONE) {
      parsed->MulticastCipher = parsed->UnicastCipher;
    }

    WriteDiagDword(L"ConnBcnLen",        (ULONG)parsed->BeaconBodyLen);
    WriteDiagDword(L"ConnBcnRsnDw0",     (ULONG)rsnRaw[0]  | ((ULONG)rsnRaw[1] << 8)  | ((ULONG)rsnRaw[2] << 16)  | ((ULONG)rsnRaw[3] << 24));
    WriteDiagDword(L"ConnBcnRsnDw1",     (ULONG)rsnRaw[4]  | ((ULONG)rsnRaw[5] << 8)  | ((ULONG)rsnRaw[6] << 16)  | ((ULONG)rsnRaw[7] << 24));
    WriteDiagDword(L"ConnBcnRsnDw2",     (ULONG)rsnRaw[8]  | ((ULONG)rsnRaw[9] << 8)  | ((ULONG)rsnRaw[10] << 16) | ((ULONG)rsnRaw[11] << 24));
    WriteDiagDword(L"ConnBcnRsnDw3",     (ULONG)rsnRaw[12] | ((ULONG)rsnRaw[13] << 8) | ((ULONG)rsnRaw[14] << 16) | ((ULONG)rsnRaw[15] << 24));
    WriteDiagDword(L"ConnMcastList0",    (parsed->MulticastCipherCount > 0u) ? parsed->MulticastCiphers[0] : 0u);
    WriteDiagDword(L"ConnMcastList1",    (parsed->MulticastCipherCount > 1u) ? parsed->MulticastCiphers[1] : 0u);
    WriteDiagDword(L"ConnChosenMcast",   parsed->MulticastCipher);
    WriteDiagDword(L"ConnChosenUnicast", parsed->UnicastCipher);

    /* Copy OS extra AssocReq IEs, and ensure valid RSN IE (tag 48) or WPA1 Vendor IE (0xDD) */
    if (parsed->ExtraAssocIesLen > 0u) {
      mergedIesLen = parsed->ExtraAssocIesLen;
      if (mergedIesLen > sizeof(mergedIes) - 26u) mergedIesLen = (uint16_t)(sizeof(mergedIes) - 26u);
      RtlCopyMemory(mergedIes, parsed->ExtraAssocIes, mergedIesLen);
    }
    if (isRsna && !HasIeTag(mergedIes, mergedIesLen, 48u) && mergedIesLen + 22u <= sizeof(mergedIes)) {
      uint8_t *rsn = mergedIes + mergedIesLen;
      rsn[0]  = 48u;   /* Element ID: RSN */
      rsn[1]  = 20u;   /* Length */
      rsn[2]  = 1u; rsn[3] = 0u; /* Version 1 */
      RtlCopyMemory(rsn + 4u, rsnGrpSuite, 4u); /* Group Data Cipher Suite */
      rsn[8]  = 1u; rsn[9] = 0u; /* Pairwise count = 1 */
      rsn[10] = 0x00u; rsn[11] = 0x0Fu; rsn[12] = 0xACu;
      rsn[13] = (req.CipherId == MTK_WIFI6631_CIPHER_TKIP) ? 2u : 4u; /* CCMP=4 or TKIP=2 */
      rsn[14] = 1u; rsn[15] = 0u; /* AKM count = 1 */
      rsn[16] = 0x00u; rsn[17] = 0x0Fu; rsn[18] = 0xACu;
      rsn[19] = (parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_RSNA) ? 1u : 2u; /* PSK=2, 802.1X=1 */
      rsn[20] = 0u; rsn[21] = 0u; /* RSN Capabilities */
      mergedIesLen = (uint16_t)(mergedIesLen + 22u);
    } else if (isWpa1 && !HasWpa1VendorIe(mergedIes, mergedIesLen) && mergedIesLen + 24u <= sizeof(mergedIes)) {
      uint8_t *wpa = mergedIes + mergedIesLen;
      wpa[0]  = 221u; /* Vendor Specific */
      wpa[1]  = 22u;  /* Length */
      wpa[2]  = 0x00u; wpa[3] = 0x50u; wpa[4] = 0xF2u; wpa[5] = 0x01u; /* WPA1 OUI + Type */
      wpa[6]  = 1u; wpa[7] = 0u; /* Version 1 */
      RtlCopyMemory(wpa + 8u, wpaGrpSuite, 4u); /* Group Cipher Suite */
      wpa[12] = 1u; wpa[13] = 0u; /* Pairwise count = 1 */
      wpa[14] = 0x00u; wpa[15] = 0x50u; wpa[16] = 0xF2u;
      wpa[17] = (req.CipherId == MTK_WIFI6631_CIPHER_TKIP) ? 2u : 4u; /* CCMP=4 or TKIP=2 */
      wpa[18] = 1u; wpa[19] = 0u; /* AKM count = 1 */
      wpa[20] = 0x00u; wpa[21] = 0x50u; wpa[22] = 0xF2u;
      wpa[23] = (parsed->AuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_WPA) ? 1u : 2u; /* PSK=2, 802.1X=1 */
      mergedIesLen = (uint16_t)(mergedIesLen + 24u);
    }
  }
  req.ExtraAssocIes    = mergedIes;
  req.ExtraAssocIesLen = mergedIesLen;

  /* Pause BOTH active and idle RX timers & clear stale keys/SW RX FIFO before joining */
  if (ctx->RxPollTimer) WdfTimerStop(ctx->RxPollTimer, TRUE);
  if (ctx->RxIdleTimer) WdfTimerStop(ctx->RxIdleTimer, TRUE);
  ctx->ActivePsProfile       = 0u;
  ctx->PairwiseKeyInstalled  = FALSE;
  ctx->GroupKeyInstalled     = FALSE;
  ctx->ActiveAuthAlgo        = parsed->AuthAlgo;
  ctx->ActiveUnicastCipher   = parsed->UnicastCipher;
  ctx->ActiveMulticastCipher = parsed->MulticastCipher;
  ClearSwRxRing(ctx);

  BeginHwControlSection(ctx);
  if (ctx->FwDownloadOk && ctx->RadioSwOn && ctx->RadioHwOn) {
    ok = MtkWifi6631ConnectSta(&ctx->WifiDev, &req, res, 3500u) ? TRUE : FALSE;
  } else {
    RtlZeroMemory(res, sizeof(*res));
    res->FailStage = 99u;
  }
  EndHwControlSection(ctx, FALSE);

  ctx->ConnectFailStage   = res->FailStage;
  ctx->ConnectAuthStatus  = res->AuthStatusCode;
  ctx->ConnectAssocStatus = res->AssocStatusCode;
  WriteDiagDword(L"ConnectFailStage", ctx->ConnectFailStage);
  WriteDiagDword(L"ConnectAuthStatus", ctx->ConnectAuthStatus);
  WriteDiagDword(L"ConnectAssocStatus", ctx->ConnectAssocStatus);
  WriteDiagDword(L"ConnectAid", (ULONG)res->AssocId);
  WriteDiagDword(L"ConnectChannel", (ULONG)req.Channel);
  WriteDiagDword(L"LastRxDw0", ctx->WifiDev.LastRxDw0);
  WriteDiagDword(L"LastRxFc0", ctx->WifiDev.LastRxFc0);
  WriteDiagDword(L"LastWaitRxSeen", ctx->WifiDev.LastWaitRxSeen);
  WriteDiagDword(L"LastEvtId", ctx->WifiDev.LastEvtId);
  WriteDiagDword(L"AssocReqLen", (ULONG)res->AssocReqBodyLen);
  WriteDiagDword(L"AssocExtraIesLen", (ULONG)mergedIesLen);
  WriteDiagDword(L"AssocAuthAlgo", (ULONG)parsed->AuthAlgo);
  WriteDiagDword(L"KeysInstalled", 0u);
  WriteDiagDword(L"S7Gp15_0", ctx->WifiDev.Stage7Gp15[0]);
  WriteDiagDword(L"S7Gp15_1", ctx->WifiDev.Stage7Gp15[1]);
  WriteDiagDword(L"S7Gp15_2", ctx->WifiDev.Stage7Gp15[2]);
  WriteDiagDword(L"S7Gp15_3", ctx->WifiDev.Stage7Gp15[3]);
  WriteDiagDword(L"S7Gp15_4", ctx->WifiDev.Stage7Gp15[4]);
  WriteDiagDword(L"S7Gp15_5", ctx->WifiDev.Stage7Gp15[5]);
  WriteDiagDword(L"S7Gp15_6", ctx->WifiDev.Stage7Gp15[6]);
  WriteDiagDword(L"S7Gp15_7", ctx->WifiDev.Stage7Gp15[7]);

  {
    MTK_WIFI6631_WDI_ASSOC_RESULT_INFO ainfo;
    uint32_t tlvLen;
    RtlZeroMemory(&ainfo, sizeof(ainfo));
    RtlCopyMemory(ainfo.Bssid, req.Bssid, 6u);
    ainfo.AuthAlgo        = parsed->AuthAlgo;
    ainfo.UnicastCipher   = parsed->UnicastCipher;
    ainfo.MulticastCipher = parsed->MulticastCipher;
    ainfo.BandId          = parsed->BandId;
    ainfo.PhyType         = (req.Is5G && ctx->WifiDev.LastAssocRspHasVht)
                              ? MTK_WIFI6631_WDI_PHY_TYPE_VHT
                              : MTK_WIFI6631_WDI_PHY_TYPE_HT;
    ainfo.PortAuthorized  = (!req.IsWpa2) ? true : false;
    ainfo.AssocReqBody    = res->AssocReqBody;
    ainfo.AssocReqBodyLen = res->AssocReqBodyLen;
    ainfo.AssocRspBody    = res->AssocRspBody;
    ainfo.AssocRspBodyLen = res->AssocRspBodyLen;
    ainfo.AuthRspBody     = res->AuthRspBody;
    ainfo.AuthRspBodyLen  = res->AuthRspLen;
    ainfo.BeaconBody      = parsed->BeaconBody;
    ainfo.BeaconBodyLen   = parsed->BeaconBodyLen;

    if (ok && res->Connected) {
      ctx->ConnectSuccessCount++;
      WriteDiagDword(L"ConnectSuccessCount", ctx->ConnectSuccessCount);
      WriteDiagDword(L"LastConnectSsid0", PackSsid4(parsed->Ssid, parsed->SsidLen));
      ainfo.AssocStatus = 0u; /* WDI_ASSOC_STATUS_SUCCESS */
      ainfo.StatusCode  = 0u;

      /* Arm hardware RX interrupt + adaptive safety-net poll BEFORE indicating AssocResult
       * so Windows wlansvc immediately receives 4-way EAPOL (0x888E) frames!
       * Only enter PS immediately on OPEN networks; WPA/WPA2 waits until PairwiseKeyInstalled. */
      UpdateWpdmaRxIrqMask(ctx, TRUE);
      ctx->ActivePsProfile = 0u;
      if (ctx->RxIdleTimer) (VOID)WdfTimerStop(ctx->RxIdleTimer, FALSE);
      WdfTimerStart(ctx->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(25));
      if (ctx->PowerSaveWorkItem && !req.IsWpa2 &&
          InterlockedCompareExchange(&ctx->DisplayOff, 0, 0) != 0) {
        WdfWorkItemEnqueue(ctx->PowerSaveWorkItem);
      }

      WriteDiagDword(L"ConnectIndStep", 1u);
      tlvLen = MtkWifi6631WdiBuildAssociationResultTlv(indBuf, 4096u, &ainfo);
      if (tlvLen > 0u) {
        SendWdiIndication(ctx, WDI_INDICATION_ASSOCIATION_RESULT, portId,
                          WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, indBuf, tlvLen);
      }

      WriteDiagDword(L"ConnectIndStep", 2u);
      {
        uint32_t linkKbps = 72200u; /* 1x1 20MHz HT MCS7 SGI */
        if (req.Is5G) {
          if (ctx->WifiDev.LastAssocRspHasVht && ctx->WifiDev.LastAssocRspVhtBw == 1u) {
            linkKbps = 433300u; /* 1x1 80MHz VHT MCS9 SGI */
          } else if (ctx->WifiDev.LastAssocRspSco == 1u || ctx->WifiDev.LastAssocRspSco == 3u) {
            linkKbps = 150000u; /* 1x1 40MHz HT/VHT SGI */
          }
        }
        tlvLen = MtkWifi6631WdiBuildLinkStateChangeTlv(indBuf, 4096u, req.Bssid, linkKbps, linkKbps,
                                               (uint8_t)MtkWifi6631WdiRssiToLinkQuality(bssRssi));
      }
      if (tlvLen > 0u) {
        SendWdiIndication(ctx, WDI_INDICATION_LINK_STATE_CHANGE, portId,
                          WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, indBuf, tlvLen);
      }

      WriteDiagDword(L"ConnectIndStep", 3u);
      SendWdiIndication(ctx, WDI_INDICATION_CONNECT_COMPLETE, portId, txId,
                        NDIS_STATUS_SUCCESS, NULL, 0u);
      WriteDiagDword(L"ConnectIndStep", 4u);
    } else {
      ctx->ConnectFailCount++;
      ctx->LastFailStage   = res->FailStage;
      ctx->LastFailChannel = req.Channel;
      ctx->LastFailAuthSt  = res->AuthStatusCode;
      ctx->LastFailAssocSt = res->AssocStatusCode;
      ctx->LastFailSsid0   = PackSsid4(parsed->Ssid, parsed->SsidLen);
      WriteDiagDword(L"ConnectFailCount", ctx->ConnectFailCount);
      WriteDiagDword(L"LastFailStage", ctx->LastFailStage);
      WriteDiagDword(L"LastFailChannel", ctx->LastFailChannel);
      WriteDiagDword(L"LastFailAuthSt", ctx->LastFailAuthSt);
      WriteDiagDword(L"LastFailAssocSt", ctx->LastFailAssocSt);
      WriteDiagDword(L"LastFailSsid0", ctx->LastFailSsid0);

      ainfo.AssocStatus = (res->FailStage == 6u) ? 41u : ((res->FailStage == 8u) ? 51u : 1u);
      ainfo.StatusCode  = (res->FailStage == 6u) ? res->AuthStatusCode : res->AssocStatusCode;
      WriteDiagDword(L"ConnectIndStep", 11u);
      tlvLen = MtkWifi6631WdiBuildAssociationResultTlv(indBuf, 4096u, &ainfo);
      if (tlvLen > 0u) {
        SendWdiIndication(ctx, WDI_INDICATION_ASSOCIATION_RESULT, portId,
                          WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, indBuf, tlvLen);
      }
      WriteDiagDword(L"ConnectIndStep", 12u);
      /* Per WDI spec: once ASSOCIATION_RESULT reports the failure status, complete
       * the connect task with NDIS_STATUS_SUCCESS so WiFiCx processes the result cleanly. */
      SendWdiIndication(ctx, WDI_INDICATION_CONNECT_COMPLETE, portId, txId,
                        NDIS_STATUS_SUCCESS, NULL, 0u);
      WriteDiagDword(L"ConnectIndStep", 13u);
    }
  }

Done:
  if (tlvIn)       ExFreePoolWithTag(tlvIn, MTK_WIFI6631_POOL_TAG);
  if (parsed)      ExFreePoolWithTag(parsed, MTK_WIFI6631_POOL_TAG);
  if (res)         ExFreePoolWithTag(res, MTK_WIFI6631_POOL_TAG);
  if (cachedMatch) ExFreePoolWithTag(cachedMatch, MTK_WIFI6631_POOL_TAG);
  if (indBuf)      ExFreePoolWithTag(indBuf, MTK_WIFI6631_POOL_TAG);
  InterlockedExchange(&ctx->ConnectInProgress, 0);
}

static VOID EvtDisconnectWorkItem(WDFWORKITEM WorkItem) {
  WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  WDI_PORT_ID portId = ctx->PendingDisconnectPortId;
  UINT32 txId = ctx->PendingDisconnectTxId;
  BOOLEAN fromWdi = ctx->PendingDisconnectFromWdi;

  if (ctx->RxPollTimer) WdfTimerStop(ctx->RxPollTimer, TRUE);
  if (ctx->RxIdleTimer) WdfTimerStop(ctx->RxIdleTimer, TRUE);
  UpdateWpdmaRxIrqMask(ctx, FALSE);
  ctx->ActivePsProfile      = 0u;
  ctx->PairwiseKeyInstalled = FALSE;
  ctx->GroupKeyInstalled    = FALSE;
  ClearSwRxRing(ctx);

  BeginHwControlSection(ctx);
  if (ctx->FwDownloadOk) {
    ctx->DisconnCalls++;
    ctx->DisconnOk = MtkWifi6631DisconnectSta(&ctx->WifiDev) ? 1u : 0u;
  }
  EndHwControlSection(ctx, FALSE);

  if (fromWdi) {
    SendWdiIndication(ctx, WDI_INDICATION_DISCONNECT_COMPLETE, portId, txId,
                      NDIS_STATUS_SUCCESS, NULL, 0u);
  } else {
    uint8_t disTlv[32];
    uint32_t tlvLen = MtkWifi6631WdiBuildDisassociationTlv(disTlv, sizeof(disTlv),
                                                   ctx->WifiDev.StaBssid, 60u /* PEER_DEAUTH */);
    if (tlvLen > 0u) {
      SendWdiIndication(ctx, WDI_INDICATION_DISASSOCIATION, ctx->PortId,
                        WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, disTlv, tlvLen);
    }
  }
  InterlockedExchange(&ctx->DisconnectInProgress, 0);
}

static VOID HandleCipherKeysCommand(PMTK_WIFI6631_DEVICE_CTX Ctx,
                                    const uint8_t *TlvBuf, uint32_t TlvLen,
                                    BOOLEAN IsDelete) {
  MTK_WIFI6631_WDI_PARSED_KEY keys[4];
  uint32_t count, i;
  if (!Ctx || !TlvBuf || TlvLen == 0u) return;

  count = MtkWifi6631WdiParseCipherKeys(TlvBuf, TlvLen, IsDelete != FALSE, keys, 4u);
  if (count == 0u) return;

  BeginHwControlSection(Ctx);
  if (Ctx->FwDownloadOk && Ctx->WifiDev.StaConnected) {
    for (i = 0u; i < count; ++i) {
      bool isPairwise = (keys[i].KeyType == MTK_WIFI6631_WDI_KEY_TYPE_PAIRWISE);
      bool isGroup    = (keys[i].KeyType == MTK_WIFI6631_WDI_KEY_TYPE_GROUP);
      uint8_t cipher  = MapWdiCipherToGen4m(keys[i].CipherAlgo);
      /* Exact wlanoidSetAddKey.asm (+0x3488c): STA GTK always uses AP BSSID, not FF:FF:FF:FF:FF:FF */
      BOOLEAN validPeerMac = isPairwise && keys[i].HasPeerMac &&
                             ((keys[i].PeerMac[0] & 0x01u) == 0u) &&
                             ((keys[i].PeerMac[0] | keys[i].PeerMac[1] | keys[i].PeerMac[2] |
                               keys[i].PeerMac[3] | keys[i].PeerMac[4] | keys[i].PeerMac[5]) != 0u);
      const uint8_t *peer = validPeerMac ? keys[i].PeerMac : Ctx->WifiDev.StaBssid;
      bool txKey;

      if (!isPairwise && !isGroup) continue;
      if (cipher == MTK_WIFI6631_CIPHER_NONE) cipher = MTK_WIFI6631_CIPHER_CCMP;
      txKey = isPairwise ? true : false;

      if (MtkWifi6631SetCipherKey(&Ctx->WifiDev, !IsDelete, isPairwise, txKey,
                                   cipher, (uint8_t)(keys[i].KeyId & 0xFFu),
                                   peer, keys[i].KeyMaterial, keys[i].KeyLen)) {
        if (!IsDelete) {
          if (isPairwise) Ctx->PairwiseKeyInstalled = TRUE;
          if (isGroup)    Ctx->GroupKeyInstalled    = TRUE;
        } else {
          if (isPairwise) Ctx->PairwiseKeyInstalled = FALSE;
          if (isGroup)    Ctx->GroupKeyInstalled    = FALSE;
        }
      }
    }
  }
  EndHwControlSection(Ctx, TRUE);

  WriteDiagDword(L"KeysInstalled",
                 (Ctx->PairwiseKeyInstalled ? 1u : 0u) | (Ctx->GroupKeyInstalled ? 2u : 0u));

  /* Once 4-way handshake installs the pairwise key, honor Display OFF power save */
  if (!IsDelete && Ctx->PairwiseKeyInstalled && Ctx->Running && Ctx->PowerSaveWorkItem &&
      InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0) != 0) {
    WdfWorkItemEnqueue(Ctx->PowerSaveWorkItem);
  }
}

static VOID EvtResetWorkItem(WDFWORKITEM WorkItem) {
  WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  WDI_PORT_ID portId = ctx->PendingResetPortId;
  UINT32 txId = ctx->PendingResetTxId;

  if (ctx->RxPollTimer) WdfTimerStop(ctx->RxPollTimer, TRUE);
  if (ctx->RxIdleTimer) WdfTimerStop(ctx->RxIdleTimer, TRUE);
  UpdateWpdmaRxIrqMask(ctx, FALSE);
  ctx->ActivePsProfile      = 0u;
  ctx->PairwiseKeyInstalled = FALSE;
  ctx->GroupKeyInstalled    = FALSE;
  ClearSwRxRing(ctx);

  if (ctx->FwDownloadOk && ctx->WifiDev.StaConnected) {
    BeginHwControlSection(ctx);
    (void)MtkWifi6631DisconnectSta(&ctx->WifiDev);
    EndHwControlSection(ctx, FALSE);
  }

  SendWdiIndication(ctx, WDI_INDICATION_DOT11_RESET_COMPLETE, portId, txId,
                    NDIS_STATUS_SUCCESS, NULL, 0u);
  InterlockedExchange(&ctx->ResetInProgress, 0);
}

static VOID EvtKeyWorkItem(WDFWORKITEM WorkItem) {
  WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  WIFIREQUEST req = ctx->PendingKeyRequest;
  PUCHAR tlv = ctx->PendingKeyTlv;
  UINT32 tlvLen = ctx->PendingKeyTlvLen;
  BOOLEAN isDelete = ctx->PendingKeyIsDelete;

  ctx->PendingKeyRequest  = NULL;
  ctx->PendingKeyTlv      = NULL;
  ctx->PendingKeyTlvLen   = 0u;
  ctx->PendingKeyIsDelete = FALSE;

  if (tlv && tlvLen > 0u) {
    HandleCipherKeysCommand(ctx, tlv, tlvLen, isDelete);
  }
  if (tlv) ExFreePoolWithTag(tlv, MTK_WIFI6631_POOL_TAG);

  if (req) {
    UINT inLen = 0u, outLen = 0u;
    WDI_MESSAGE_HEADER *hdr = (WDI_MESSAGE_HEADER *)WifiRequestGetInOutBuffer(req, &inLen, &outLen);
    if (hdr && outLen >= sizeof(WDI_MESSAGE_HEADER)) {
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(req, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
    } else {
      WifiRequestComplete(req, STATUS_SUCCESS, 0u);
    }
  }
  InterlockedExchange(&ctx->KeyInProgress, 0);
}

static BOOLEAN DrainHardwareRxToSwFifo(PMTK_WIFI6631_DEVICE_CTX Ctx, PUINT32 OutDrained) {
  BOOLEAN hasPending = FALSE;
  BOOLEAN gotDeauth = FALSE;
  BOOLEAN moreHw = FALSE;
  NETPACKETQUEUE notifyRxQ = NULL;
  NETPACKETQUEUE notifyTxQ = NULL;
  UINT32 budget = 0u;
  UINT32 drained = 0u;
  uint32_t dirtyRings = 0u;

  if (OutDrained) *OutDrained = 0u;
  if (!Ctx || !Ctx->Running || !Ctx->RxSwRing) return FALSE;
  if (!Ctx->WifiDev.StaConnected || Ctx->HwControlBusy != 0) return FALSE;

  WdfSpinLockAcquire(Ctx->RxLock);
  if (Ctx->Running && Ctx->RxSwRing && Ctx->WifiDev.StaConnected && Ctx->HwControlBusy == 0) {
    BOOLEAN swFull = FALSE;
    Ctx->WifiDev.RxNowMs = (uint32_t)((ULONGLONG)KeQueryInterruptTime() / 10000ULL);
    (void)MtkWifi6631RxBaTick(&Ctx->WifiDev, Ctx->WifiDev.RxNowMs);
    for (budget = 0u; budget < 256u; ++budget) {
      UINT32 nextHead = (Ctx->RxSwRing->Head + 1u) % MTK_WIFI6631_SW_RX_SLOTS;
      uint32_t ethLen = 0u;
      bool isDeauth = false;
      int r;
      if (nextHead == Ctx->RxSwRing->Tail) {
        swFull = TRUE;
        break; /* SW FIFO full */
      }

      r = MtkWifi6631PollRxEthFrameBatch(&Ctx->WifiDev,
                                          Ctx->RxSwRing->Slots[Ctx->RxSwRing->Head].Data,
                                          MTK_WIFI6631_MAX_ETH_FRAME, &ethLen, &isDeauth,
                                          &dirtyRings);
      if (r > 0 && ethLen >= 14u && ethLen <= MTK_WIFI6631_MAX_ETH_FRAME) {
        const UINT8 *d = Ctx->RxSwRing->Slots[Ctx->RxSwRing->Head].Data;
        if (d[12] == 0x88u && d[13] == 0x8Eu && ethLen >= 18u) {
          Ctx->RxEapolLen = ethLen;
          Ctx->RxEapolDw0 = (UINT32)d[0]  | ((UINT32)d[1] << 8)  | ((UINT32)d[2] << 16)  | ((UINT32)d[3] << 24);
          Ctx->RxEapolDw1 = (UINT32)d[6]  | ((UINT32)d[7] << 8)  | ((UINT32)d[8] << 16)  | ((UINT32)d[9] << 24);
          Ctx->RxEapolDw2 = (UINT32)d[12] | ((UINT32)d[13] << 8) | ((UINT32)d[14] << 16) | ((UINT32)d[15] << 24);
          if (ethLen >= 21u) {
            UINT32 ki = ((UINT32)d[19] << 8) | (UINT32)d[20];
            UINT32 kdl = (ethLen >= 113u) ? (((UINT32)d[111] << 8) | (UINT32)d[112]) : 0u;
            Ctx->RxEapolKeyInfo = (ki << 16) | (kdl & 0xFFFFu);
          }
        }
        Ctx->RxSwRing->Slots[Ctx->RxSwRing->Head].Len = (UINT16)ethLen;
        Ctx->RxSwRing->Head = nextHead;
        drained++;
        if ((budget & 0x0Fu) == 0x0Fu && dirtyRings != 0u) {
          MtkWifi6631CommitRxRings(&Ctx->WifiDev, dirtyRings);
          dirtyRings = 0u;
        }
      } else if (r < 0 || isDeauth) {
        gotDeauth = TRUE;
        break;
      } else {
        break;
      }
    }
    if (dirtyRings != 0u) {
      MtkWifi6631CommitRxRings(&Ctx->WifiDev, dirtyRings);
    }
    if (drained > Ctx->RxMaxBurst) {
      Ctx->RxMaxBurst = drained;
    }
    moreHw = (budget == 256u && !gotDeauth && !swFull) ? TRUE : FALSE;
  }
  hasPending = (Ctx->RxSwRing && Ctx->RxSwRing->Head != Ctx->RxSwRing->Tail) ? TRUE : FALSE;
  if (hasPending && Ctx->Running && Ctx->Adapter) {
    PMTK_WIFI6631_ADAPTER_CTX actx = GetWifiAdapterCtx(Ctx->Adapter);
    if (actx && actx->RxQueue && actx->RxQueueStarted && actx->RxNotifyEnabled) {
      notifyRxQ = actx->RxQueue;
      actx->RxNotifyEnabled = FALSE;
      WdfObjectReference(notifyRxQ);
    }
  }
  WdfSpinLockRelease(Ctx->RxLock);

  if (OutDrained) *OutDrained = drained;

  if (notifyRxQ) {
    NetRxQueueNotifyMoreReceivedPacketsAvailable(notifyRxQ);
    WdfObjectDereference(notifyRxQ);
  }

  /* Wake TX queue if NetAdapterCx asked for notification and TX0 slot/token is now free */
  if (Ctx->Running && Ctx->Adapter) {
    WdfSpinLockAcquire(Ctx->TxLock);
    {
      PMTK_WIFI6631_ADAPTER_CTX actx = GetWifiAdapterCtx(Ctx->Adapter);
      if (actx && actx->TxQueue && actx->TxQueueStarted && actx->TxNotifyEnabled &&
          (!Ctx->WifiDev.StaConnected || MtkWifi6631CanSendDataEth(&Ctx->WifiDev))) {
        notifyTxQ = actx->TxQueue;
        actx->TxNotifyEnabled = FALSE;
        WdfObjectReference(notifyTxQ);
      }
    }
    WdfSpinLockRelease(Ctx->TxLock);
  }
  if (notifyTxQ) {
    NetTxQueueNotifyMoreCompletedPacketsAvailable(notifyTxQ);
    WdfObjectDereference(notifyTxQ);
  }

  if (gotDeauth && Ctx->Running && InterlockedCompareExchange(&Ctx->DisconnectInProgress, 1, 0) == 0) {
    Ctx->PendingDisconnectPortId  = Ctx->PortId;
    Ctx->PendingDisconnectTxId    = WDI_TRANSACTION_ID_UNSOLICIT;
    Ctx->PendingDisconnectFromWdi = FALSE;
    WdfWorkItemEnqueue(Ctx->DisconnectWorkItem);
  }
  return moreHw;
}

/* GUID_CONSOLE_DISPLAY_STATE (0=OFF, 1=ON, 2=DIM). */
static const GUID gWifiConsoleDisplayGuid = {
  0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};

static VOID NTAPI EvtPowerSaveWorkItem(WDFWORKITEM WorkItem) {
  WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  uint8_t desiredProfile;
  BOOLEAN psEligible;
  if (!ctx || !ctx->Running) return;

  /* Never enter Fast/Max PS before WPA2 4-way handshake finishes (OPEN networks ok). */
  psEligible = (ctx->PairwiseKeyInstalled ||
                ctx->ActiveAuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_OPEN) ? TRUE : FALSE;

  if (!psEligible) {
    desiredProfile = 0u;
  } else if (InterlockedCompareExchange(&ctx->DisplayOff, 0, 0) != 0) {
    desiredProfile = 1u; /* Fast PS during Display OFF / Modern Standby screen-off */
  } else {
    desiredProfile = 0u; /* CAM (Continuous Active Mode) during Display ON */
  }

  /* Use BeginHwControlSection / EndHwControlSection(TRUE) so WPDMA RX IRQs are
   * cleanly quiesced during CMD 0x05 and ALWAYS re-unmasked afterward (zero IRQ leak). */
  BeginHwControlSection(ctx);
  if (ctx->Running && ctx->FwDownloadOk && ctx->WifiDev.StaConnected &&
      ctx->ActivePsProfile != desiredProfile) {
    if (MtkWifi6631SetPowerSaveProfile(&ctx->WifiDev, desiredProfile)) {
      ctx->ActivePsProfile = desiredProfile;
      WriteDiagDword(L"ActivePsProfile", (ULONG)desiredProfile);
    }
  }
  EndHwControlSection(ctx, TRUE);

  if (ctx->Running && ctx->WifiDev.StaConnected) {
    if (desiredProfile == 0u) {
      if (ctx->RxIdleTimer) (VOID)WdfTimerStop(ctx->RxIdleTimer, FALSE);
      if (ctx->RxPollTimer) WdfTimerStart(ctx->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(25));
    } else if (ctx->HasIrq && ctx->RxIdleTimer) {
      if (ctx->RxPollTimer) (VOID)WdfTimerStop(ctx->RxPollTimer, FALSE);
      WdfTimerStart(ctx->RxIdleTimer, WDF_REL_TIMEOUT_IN_MS(500));
    }
  }
}

static NTSTATUS NTAPI OnWifiPowerSetting(
  _In_ LPCGUID SettingGuid,
  _In_reads_bytes_(ValueLength) PVOID Value,
  _In_ ULONG ValueLength,
  _Inout_opt_ PVOID Ctx)
{
  PMTK_WIFI6631_DEVICE_CTX ctx = (PMTK_WIFI6631_DEVICE_CTX)Ctx;
  ULONG val;
  LONG next;
  if (!ctx || !SettingGuid || !Value || ValueLength < sizeof(ULONG)) return STATUS_SUCCESS;
  val = *(const ULONG *)Value;
  if (RtlEqualMemory(SettingGuid, &gWifiConsoleDisplayGuid, sizeof(GUID))) {
    next = (val == 0U) ? 1 : 0;
    if (InterlockedExchange(&ctx->DisplayOff, next) != next && ctx->Running && ctx->PowerSaveWorkItem) {
      WdfWorkItemEnqueue(ctx->PowerSaveWorkItem);
    }
  }
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtRxPollTimer(WDFTIMER Timer) {
  WDFDEVICE dev = (WDFDEVICE)WdfTimerGetParentObject(Timer);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  UINT32 drained = 0u;
  if (!ctx || !ctx->Running) return;
  if (ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
    (void)MtkWifi6631TxWatchdogTick(&ctx->WifiDev);
  }
  (VOID)DrainHardwareRxToSwFifo(ctx, &drained);
  if (drained > 0u) {
    InterlockedIncrement(&ctx->PollTimerHits);
  }
  if (ctx->Running && ctx->WifiDev.StaConnected) {
    BOOLEAN psEligible = (ctx->PairwiseKeyInstalled ||
                          ctx->ActiveAuthAlgo == MTK_WIFI6631_WDI_AUTH_ALGO_OPEN) ? TRUE : FALSE;
    BOOLEAN lowPwr = (InterlockedCompareExchange(&ctx->DisplayOff, 0, 0) != 0) ? TRUE : FALSE;
    if (psEligible && lowPwr && ctx->HasIrq && ctx->RxIdleTimer) {
      if (ctx->RxPollTimer) (VOID)WdfTimerStop(ctx->RxPollTimer, FALSE);
      WdfTimerStart(ctx->RxIdleTimer, WDF_REL_TIMEOUT_IN_MS(500));
    } else if (ctx->RxPollTimer) {
      if (ctx->RxIdleTimer) (VOID)WdfTimerStop(ctx->RxIdleTimer, FALSE);
      WdfTimerStart(ctx->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(25));
    }
  }
}

static VOID EvtScanWorkItem(WDFWORKITEM WorkItem) {
  WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  WDI_PORT_ID portId = ctx->PendingScanPortId;
  UINT32 txId = ctx->PendingScanTxId;
  BOOLEAN fromWdi = ctx->PendingScanFromWdi;
  BOOLEAN forceLive = ctx->PendingScanForceLive;

  ExecuteLiveScan(ctx, forceLive);

  if (fromWdi) {
    /* Push discovered live BSS beacons/probe responses to Windows wlansvc via WiFiCx */
    PUCHAR tlvBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_WIFI6631_WDI_BUF_MAX, MTK_WIFI6631_POOL_TAG);
    MTK_WIFI6631_SCAN_BSS *snap = (MTK_WIFI6631_SCAN_BSS *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(MTK_WIFI6631_SCAN_BSS) * MTK_WIFI6631_MAX_SCAN_BSS, MTK_WIFI6631_POOL_TAG);
    if (tlvBuf && snap) {
      UINT32 snapCount = 0u;
      uint32_t tlvLen;

      WdfSpinLockAcquire(ctx->StateLock);
      snapCount = ctx->BssCount;
      if (snapCount > MTK_WIFI6631_MAX_SCAN_BSS) snapCount = MTK_WIFI6631_MAX_SCAN_BSS;
      if (snapCount > 0u) RtlCopyMemory(snap, ctx->BssCache, sizeof(MTK_WIFI6631_SCAN_BSS) * snapCount);
      WdfSpinLockRelease(ctx->StateLock);

      tlvLen = MtkWifi6631WdiBuildBssEntryListTlvs(tlvBuf, MTK_WIFI6631_WDI_BUF_MAX, snap, snapCount);
      WriteDiagDword(L"LastScanPortId", (ULONG)portId);
      WriteDiagDword(L"LastBssCount", (ULONG)snapCount);
      WriteDiagDword(L"LastBssTlvLen", (ULONG)tlvLen);
      if (tlvLen > 0u) {
        /* WDI_INDICATION_BSS_ENTRY_LIST (0x3E) is a per-port indication routed by
         * CPort::OnIndication; sending WDI_PORT_ID_ADAPTER (0xFFFF) is dropped by CAdapter. */
        SendWdiIndication(ctx, WDI_INDICATION_BSS_ENTRY_LIST, portId,
                          WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, tlvBuf, tlvLen);
      }
    }
    if (snap) ExFreePoolWithTag(snap, MTK_WIFI6631_POOL_TAG);
    if (tlvBuf) ExFreePoolWithTag(tlvBuf, MTK_WIFI6631_POOL_TAG);

    SendWdiIndication(ctx, WDI_INDICATION_SCAN_COMPLETE, portId, txId,
                      NDIS_STATUS_SUCCESS, NULL, 0u);
  }

  InterlockedExchange(&ctx->ScanInProgress, 0);
}

/* ==================== WiFiCx Command Handler (M1 -> M3/M4) ==================== */

static VOID NTAPI EvtWifiDeviceSendCommand(WDFDEVICE Device, WIFIREQUEST SendRequest) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(Device);
  UINT16 msgId = WifiRequestGetMessageId(SendRequest);
  UINT inLen = 0u, outLen = 0u;
  WDI_MESSAGE_HEADER *hdr = (WDI_MESSAGE_HEADER *)WifiRequestGetInOutBuffer(SendRequest, &inLen, &outLen);
  WDI_PORT_ID portId = hdr ? hdr->PortId : WDI_PORT_ID_ADAPTER;
  UINT32 txId = hdr ? hdr->TransactionId : 0u;

  InterlockedIncrement((volatile LONG *)&ctx->WdiCmdCount);
  ctx->WdiLastMsgId = (UINT32)msgId;

  if (!hdr || outLen < sizeof(WDI_MESSAGE_HEADER)) {
    WifiRequestComplete(SendRequest, STATUS_BUFFER_TOO_SMALL, 0u);
    return;
  }

  switch (msgId) {
    case WDI_TASK_OPEN:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_OPEN_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      return;

    case WDI_TASK_CLOSE:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_CLOSE_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      return;

    case WDI_TASK_CREATE_PORT: {
      uint8_t tlv[16];
      uint32_t tlvLen;
      ctx->PortCreated = TRUE;
      ctx->PortId = 0u;
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      tlvLen = MtkWifi6631WdiBuildPortAttributesTlv(tlv, sizeof(tlv), ctx->ActiveMac, 0u);
      SendWdiIndication(ctx, WDI_INDICATION_CREATE_PORT_COMPLETE, portId, txId,
                        NDIS_STATUS_SUCCESS, tlv, tlvLen);
      return;
    }

    case WDI_TASK_DELETE_PORT:
      ctx->PortCreated = FALSE;
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_DELETE_PORT_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      return;

    case WDI_TASK_DOT11_RESET:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      if (InterlockedCompareExchange(&ctx->ResetInProgress, 1, 0) == 0) {
        ctx->PendingResetPortId = portId;
        ctx->PendingResetTxId   = txId;
        WdfWorkItemEnqueue(ctx->ResetWorkItem);
      } else {
        SendWdiIndication(ctx, WDI_INDICATION_DOT11_RESET_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      }
      return;

    case WDI_TASK_SET_READY_TO_RECEIVE_INDICATIONS:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_SET_READY_TO_RECEIVE_INDICATIONS_COMPLETE,
                        portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      return;

    case WDI_TASK_SET_RADIO_STATE: {
      uint8_t tlv[8];
      uint32_t tlvLen;
      BOOLEAN newSwOn = ctx->RadioSwOn;
      if (inLen >= sizeof(WDI_MESSAGE_HEADER) + 5u) {
        const PUCHAR p = (const PUCHAR)hdr + sizeof(WDI_MESSAGE_HEADER);
        newSwOn = (p[4] != 0u) ? TRUE : FALSE;
      }
      ctx->RadioSwOn = newSwOn;
      if (newSwOn) {
        ctx->RadioOnCount++;
        ctx->RadioHwOn = (ctx->FwDownloadOk && ctx->NicCapsOk) ? TRUE : FALSE;
        WriteDiagDword(L"RadioOnCount", ctx->RadioOnCount);
      } else {
        ctx->RadioOffCount++;
        WriteDiagDword(L"RadioOffCount", ctx->RadioOffCount);
        if (ctx->WifiDev.StaConnected &&
            InterlockedCompareExchange(&ctx->DisconnectInProgress, 1, 0) == 0) {
          ctx->PendingDisconnectPortId  = ctx->PortId;
          ctx->PendingDisconnectTxId    = WDI_TRANSACTION_ID_UNSOLICIT;
          ctx->PendingDisconnectFromWdi = FALSE;
          WdfWorkItemEnqueue(ctx->DisconnectWorkItem);
        }
      }
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_SET_RADIO_STATE_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      tlvLen = MtkWifi6631WdiBuildRadioStateTlv(tlv, sizeof(tlv), ctx->RadioHwOn != FALSE, ctx->RadioSwOn != FALSE);
      SendWdiIndication(ctx, WDI_INDICATION_RADIO_STATUS, WDI_PORT_ID_ADAPTER,
                        WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, tlv, tlvLen);
      return;
    }

    case WDI_TASK_ROAM: {
      /* Per WDI/WiFiCx spec (OID_WDI_TASK_ROAM): adapter may decide to stay on the
       * current AP by completing M4 (WDI_INDICATION_ROAM_COMPLETE) without any
       * disassociation/association indications. Previously falling into default:
       * skipped M4 and caused WiFiCx Event 5002 (0x02/0x64) PLDR surprise removal! */
      ctx->RoamTaskCount++;
      WriteDiagDword(L"RoamTaskCount", ctx->RoamTaskCount);
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_ROAM_COMPLETE, portId, txId,
                        NDIS_STATUS_SUCCESS, NULL, 0u);
      return;
    }

    case WDI_TASK_CHANGE_OPERATION_MODE:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_CHANGE_OPERATION_MODE_COMPLETE, portId, txId,
                        NDIS_STATUS_SUCCESS, NULL, 0u);
      return;

    case WDI_TASK_P2P_DISCOVER:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_P2P_DISCOVERY_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_P2P_SEND_REQUEST_ACTION_FRAME:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_P2P_SEND_REQUEST_ACTION_FRAME_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_P2P_SEND_RESPONSE_ACTION_FRAME:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_P2P_SEND_RESPONSE_ACTION_FRAME_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_START_AP:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_START_AP_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_STOP_AP:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_STOP_AP_COMPLETE, portId, txId,
                        NDIS_STATUS_SUCCESS, NULL, 0u);
      return;

    case WDI_TASK_SEND_AP_ASSOCIATION_RESPONSE:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_SEND_AP_ASSOCIATION_RESPONSE_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_SEND_REQUEST_ACTION_FRAME:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_SEND_REQUEST_ACTION_FRAME_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_SEND_RESPONSE_ACTION_FRAME:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_SEND_RESPONSE_ACTION_FRAME_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_IHV:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_IHV_TASK_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_REQUEST_FTM:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      SendWdiIndication(ctx, WDI_INDICATION_REQUEST_FTM_COMPLETE, portId, txId,
                        NDIS_STATUS_NOT_SUPPORTED, NULL, 0u);
      return;

    case WDI_TASK_SCAN: {
      BOOLEAN manualScan = FALSE;
      /* Parse WDI_TLV_SCAN_MODE (0x0006, 12B: [0..3]=AllowedScanType, [4..7]=ScanTrigger)
       * so user-opened Wi-Fi UI scans (MANUAL=1 / CONNECT=4) ALWAYS run a fresh hardware scan
       * and immediately discover newly enabled 2.4/5 GHz hotspots even while connected, while
       * periodic BACKGROUND=2 scans still serve BssCache with zero datapath blackout. */
      if (inLen > sizeof(WDI_MESSAGE_HEADER)) {
        const UINT8 *p = (const UINT8 *)hdr + sizeof(WDI_MESSAGE_HEADER);
        UINT32 rem = (UINT32)(inLen - sizeof(WDI_MESSAGE_HEADER));
        UINT32 off = 0u;
        while (off + 4u <= rem) {
          UINT16 tid = (UINT16)p[off] | ((UINT16)p[off + 1u] << 8);
          UINT16 tlen = (UINT16)p[off + 2u] | ((UINT16)p[off + 3u] << 8);
          if (off + 4u + (UINT32)tlen > rem) break;
          if (tid == 0x0006u && tlen >= 8u) {
            UINT32 trig = (UINT32)p[off + 8u] | ((UINT32)p[off + 9u] << 8) |
                          ((UINT32)p[off + 10u] << 16) | ((UINT32)p[off + 11u] << 24);
            ctx->LastScanTrigger = trig;
            if (trig == 1u || trig == 4u) { /* WDI_SCAN_TRIGGER_MANUAL or CONNECT */
              manualScan = TRUE;
            }
            break;
          }
          off += 4u + (UINT32)tlen;
        }
      }
      InterlockedIncrement((volatile LONG *)&ctx->WdiScanCount);
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      if (InterlockedCompareExchange(&ctx->ScanInProgress, 1, 0) == 0) {
        ctx->PendingScanPortId    = portId;
        ctx->PendingScanTxId      = txId;
        ctx->PendingScanFromWdi   = TRUE;
        ctx->PendingScanForceLive = manualScan;
        WdfWorkItemEnqueue(ctx->ScanWorkItem);
      } else {
        SendWdiIndication(ctx, WDI_INDICATION_SCAN_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      }
      return;
    }

    case WDI_TASK_DISCONNECT:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      if (InterlockedCompareExchange(&ctx->DisconnectInProgress, 1, 0) == 0) {
        ctx->PendingDisconnectPortId  = portId;
        ctx->PendingDisconnectTxId    = txId;
        ctx->PendingDisconnectFromWdi = TRUE;
        WdfWorkItemEnqueue(ctx->DisconnectWorkItem);
      } else {
        SendWdiIndication(ctx, WDI_INDICATION_DISCONNECT_COMPLETE, portId, txId, NDIS_STATUS_SUCCESS, NULL, 0u);
      }
      return;

    case WDI_TASK_CONNECT: {
      UINT32 tlvLen = (inLen > sizeof(WDI_MESSAGE_HEADER)) ? (UINT32)(inLen - sizeof(WDI_MESSAGE_HEADER)) : 0u;
      PUCHAR copy = NULL;
      hdr->Status = NDIS_STATUS_SUCCESS;
      if (tlvLen > 0u) {
        copy = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, tlvLen, MTK_WIFI6631_POOL_TAG);
        if (copy) {
          RtlCopyMemory(copy, (const UCHAR *)hdr + sizeof(WDI_MESSAGE_HEADER), tlvLen);
        }
      }
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      if (copy && InterlockedCompareExchange(&ctx->ConnectInProgress, 1, 0) == 0) {
        ctx->PendingConnectPortId = portId;
        ctx->PendingConnectTxId   = txId;
        ctx->PendingConnectTlv    = copy;
        ctx->PendingConnectTlvLen = tlvLen;
        WdfWorkItemEnqueue(ctx->ConnectWorkItem);
      } else {
        if (copy) ExFreePoolWithTag(copy, MTK_WIFI6631_POOL_TAG);
        SendWdiIndication(ctx, WDI_INDICATION_CONNECT_COMPLETE, portId, txId, NDIS_STATUS_FAILURE, NULL, 0u);
      }
      return;
    }

    case WDI_SET_ADD_CIPHER_KEYS:
    case WDI_SET_DELETE_CIPHER_KEYS: {
      UINT32 tlvLen = (inLen > sizeof(WDI_MESSAGE_HEADER)) ? (UINT32)(inLen - sizeof(WDI_MESSAGE_HEADER)) : 0u;
      if (tlvLen > 0u && InterlockedCompareExchange(&ctx->KeyInProgress, 1, 0) == 0) {
        PUCHAR copy = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, tlvLen, MTK_WIFI6631_POOL_TAG);
        if (copy) {
          RtlCopyMemory(copy, (const UCHAR *)hdr + sizeof(WDI_MESSAGE_HEADER), tlvLen);
          ctx->PendingKeyRequest  = SendRequest;
          ctx->PendingKeyTlv      = copy;
          ctx->PendingKeyTlvLen   = tlvLen;
          ctx->PendingKeyIsDelete = (msgId == WDI_SET_DELETE_CIPHER_KEYS) ? TRUE : FALSE;
          WdfWorkItemEnqueue(ctx->KeyWorkItem);
          return; /* Completed asynchronously at PASSIVE_LEVEL in EvtKeyWorkItem */
        }
        InterlockedExchange(&ctx->KeyInProgress, 0);
      }
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      return;
    }

    case WDI_GET_STATISTICS: {
      uint8_t stats[320];
      uint32_t statsLen = MtkWifi6631WdiBuildStatisticsTlvs(stats, sizeof(stats), ctx->ActiveMac,
                                                    ctx->WifiDev.TxDataCount + ctx->WifiDev.TxEapolCount,
                                                    ctx->WifiDev.RxEthCount);
      UINT needed = (UINT)(sizeof(WDI_MESSAGE_HEADER) + statsLen);
      if (outLen < needed) {
        WifiRequestSetBytesNeeded(SendRequest, needed);
        WifiRequestComplete(SendRequest, STATUS_BUFFER_OVERFLOW, 0u);
        return;
      }
      hdr->Status = NDIS_STATUS_SUCCESS;
      RtlCopyMemory((PUCHAR)hdr + sizeof(WDI_MESSAGE_HEADER), stats, statsLen);
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, needed);
      return;
    }

    case WDI_GET_AUTO_POWER_SAVE: {
      /* AutoPowerSaveParamsStruct in WiFiCxModel.xml is 60 bytes under TLV 0x00B3 */
      UINT needed = (UINT)(sizeof(WDI_MESSAGE_HEADER) + 4u + 60u);
      if (outLen < needed) {
        WifiRequestSetBytesNeeded(SendRequest, needed);
        WifiRequestComplete(SendRequest, STATUS_BUFFER_OVERFLOW, 0u);
        return;
      }
      hdr->Status = NDIS_STATUS_SUCCESS;
      {
        PUCHAR p = (PUCHAR)hdr + sizeof(WDI_MESSAGE_HEADER);
        RtlZeroMemory(p, 4u + 60u);
        p[0] = (UCHAR)(MTK_WIFI6631_WDI_TLV_GET_AUTO_POWER_SAVE & 0xFFu);
        p[1] = (UCHAR)(MTK_WIFI6631_WDI_TLV_GET_AUTO_POWER_SAVE >> 8);
        p[2] = 60u; p[3] = 0u;
      }
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, needed);
      return;
    }

    case WDI_GET_BSS_ENTRY_LIST: {
      PUCHAR tlvBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_WIFI6631_WDI_BUF_MAX, MTK_WIFI6631_POOL_TAG);
      MTK_WIFI6631_SCAN_BSS *snap = (MTK_WIFI6631_SCAN_BSS *)ExAllocatePool2(
          POOL_FLAG_NON_PAGED, sizeof(MTK_WIFI6631_SCAN_BSS) * MTK_WIFI6631_MAX_SCAN_BSS, MTK_WIFI6631_POOL_TAG);
      if (tlvBuf && snap) {
        UINT32 snapCount = 0u;
        uint32_t tlvLen;
        WdfSpinLockAcquire(ctx->StateLock);
        snapCount = ctx->BssCount;
        if (snapCount > MTK_WIFI6631_MAX_SCAN_BSS) snapCount = MTK_WIFI6631_MAX_SCAN_BSS;
        if (snapCount > 0u) RtlCopyMemory(snap, ctx->BssCache, sizeof(MTK_WIFI6631_SCAN_BSS) * snapCount);
        WdfSpinLockRelease(ctx->StateLock);
        tlvLen = MtkWifi6631WdiBuildBssEntryListTlvs(tlvBuf, MTK_WIFI6631_WDI_BUF_MAX, snap, snapCount);
        if (tlvLen > 0u) {
          SendWdiIndication(ctx, WDI_INDICATION_BSS_ENTRY_LIST, portId,
                            WDI_TRANSACTION_ID_UNSOLICIT, NDIS_STATUS_SUCCESS, tlvBuf, tlvLen);
        }
      }
      if (snap) ExFreePoolWithTag(snap, MTK_WIFI6631_POOL_TAG);
      if (tlvBuf) ExFreePoolWithTag(tlvBuf, MTK_WIFI6631_POOL_TAG);
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      return;
    }

    case WDI_SET_RECEIVE_PACKET_FILTER:
    case WDI_SET_MULTICAST_LIST:
    case WDI_SET_AUTO_POWER_SAVE:
    case WDI_SET_POWER_STATE:
    case WDI_SET_OPERATION_MODE:
    case WDI_SET_PRIVACY_EXEMPTION_LIST:
    case WDI_SET_DEFAULT_KEY_ID:
    case WDI_SET_ADAPTER_CONFIGURATION:
    case WDI_SET_FLUSH_BSS_ENTRY:
    case WDI_SET_CONNECTION_QUALITY:
    case WDI_SET_LOCATION_PRIVACY:
    case WDI_SET_NETWORK_LIST_OFFLOAD:
    case WDI_SET_END_DWELL_TIME:
    case WDI_SET_RECEIVE_COALESCING:
    case WDI_SET_CLEAR_RECEIVE_COALESCING:
    case WDI_TASK_DELETE_PEER_STATE:
    case WDI_ABORT_TASK:
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      return;

    default:
      ctx->LastUnknownWdiMsg = (UINT32)msgId;
      WriteDiagDword(L"LastUnknownWdiMsg", ctx->LastUnknownWdiMsg);
      hdr->Status = NDIS_STATUS_SUCCESS;
      WifiRequestComplete(SendRequest, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER));
      return;
  }
}

/* ==================== NetAdapterCx TX / RX Queues ==================== */

static VOID NTAPI EvtTxQueueAdvance(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = GetWifiAdapterCtx(q->Adapter);
  PMTK_WIFI6631_DEVICE_CTX ctx = actx ? GetWifiDevCtx(actx->Device) : NULL;
  NET_RING *pr = NetRingCollectionGetPacketRing(q->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(q->Rings);

  if (ctx) InterlockedIncrement(&ctx->TxAdvCalls);

  while (pr->BeginIndex != pr->EndIndex) {
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    if (!pkt->Ignore) {
      if (ctx && pkt->FragmentCount > 0u) {
        InterlockedIncrement(&ctx->TxPktsSeen);
      }
      if (pkt->FragmentCount > 0u &&
          ctx && ctx->Running && ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
        UINT32 fi = pkt->FragmentIndex;
        UINT32 totalLen = 0u;
        const UINT8 *rawFrame = NULL;
        BOOLEAN badFrag = FALSE;
        if (pkt->FragmentCount == 1u) {
          NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
          NET_FRAGMENT_VIRTUAL_ADDRESS *fva = NetExtensionGetFragmentVirtualAddress(&q->VaExt, fi);
          UINT32 vlen = (UINT32)frag->ValidLength;
          if (vlen > 0u) {
            if (!fva || !fva->VirtualAddress ||
                frag->Offset > frag->Capacity ||
                (UINT64)vlen > frag->Capacity - frag->Offset ||
                vlen > MTK_WIFI6631_MAX_DOT11_FRAME) {
              badFrag = TRUE;
            } else {
              rawFrame = (const UINT8 *)fva->VirtualAddress + frag->Offset;
              totalLen = vlen;
            }
          }
        } else {
          UINT16 fc;
          for (fc = 0u; fc < pkt->FragmentCount; ++fc) {
            NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
            NET_FRAGMENT_VIRTUAL_ADDRESS *fva = NetExtensionGetFragmentVirtualAddress(&q->VaExt, fi);
            UINT32 vlen = (UINT32)frag->ValidLength;
            if (vlen > 0u) {
              if (!fva || !fva->VirtualAddress ||
                  frag->Offset > frag->Capacity ||
                  (UINT64)vlen > frag->Capacity - frag->Offset ||
                  vlen > MTK_WIFI6631_MAX_DOT11_FRAME - totalLen) {
                badFrag = TRUE;
              } else {
                RtlCopyMemory(q->TxScratch + totalLen,
                              (const UINT8 *)fva->VirtualAddress + frag->Offset, vlen);
                totalLen += vlen;
              }
            }
            fi = NetRingIncrementIndex(fr, fi);
          }
          rawFrame = q->TxScratch;
        }

        if (!badFrag && rawFrame && totalLen >= 14u) {
          bool dot11Prot = false;
          BOOLEAN dot11Ok = TRUE;
          uint32_t ethLen = MtkWifi6631Dot11ToEth(rawFrame, totalLen,
                                                   q->TxEthBuf, sizeof(q->TxEthBuf), &dot11Prot);
          const uint8_t *ethFrame = q->TxEthBuf;
          if (ethLen == 0u && totalLen <= sizeof(q->TxEthBuf)) {
            /* Fallback if raw 802.3 Ethernet was ever passed directly */
            dot11Ok = FALSE;
            InterlockedIncrement(&ctx->TxDataFallbackCount);
            RtlCopyMemory(q->TxEthBuf, rawFrame, totalLen);
            ethLen = totalLen;
          }
          if (ethLen >= 14u) {
            UINT16 ethType = (UINT16)(((UINT16)ethFrame[12] << 8) | (UINT16)ethFrame[13]);
            bool isEapol = (ethType == 0x888Eu);
            bool hasExemp = false;
            UINT8 exemp = WDI_EXEMPT_NO_EXEMPTION;
            bool prot;

            if (q->ExemptionExt.Enabled) {
              const NET_PACKET_WIFI_EXEMPTION_ACTION *ex =
                  WifiExtensionGetExemptionAction(&q->ExemptionExt, pr->BeginIndex);
              if (ex) {
                hasExemp = true;
                exemp = ex->ExemptionAction;
              }
            }

            if (!ctx->PairwiseKeyInstalled) {
              prot = false;
            } else if (hasExemp && exemp == WDI_EXEMPT_ALWAYS) {
              prot = false;
            } else if (isEapol) {
              /* Initial WPA2 4-way handshake M2/M4 are plaintext; rekey EAPOL is protected */
              prot = (dot11Prot || (ctx->PairwiseKeyInstalled && ctx->GroupKeyInstalled));
            } else {
              prot = true;
            }

            if (ctx->TxFirstLen == 0u) {
              ctx->TxFirstLen     = totalLen;
              ctx->TxFirstDw0     = (UINT32)rawFrame[0] | ((UINT32)rawFrame[1] << 8) |
                                    ((UINT32)rawFrame[2] << 16) | ((UINT32)rawFrame[3] << 24);
              ctx->TxFirstEthType = ethType;
              ctx->TxFirstExemp   = hasExemp ? ((UINT32)exemp | 0x100u) : 0u;
              ctx->TxFirstProt    = prot ? 1u : 0u;
            }
            if (!isEapol && ctx->TxDataRawLen == 0u) {
              ctx->TxDataRawLen  = totalLen;
              ctx->TxDataRawDw0  = (UINT32)rawFrame[0]  | ((UINT32)rawFrame[1] << 8)  |
                                   ((UINT32)rawFrame[2] << 16) | ((UINT32)rawFrame[3] << 24);
              ctx->TxDataRawDw1  = (UINT32)rawFrame[4]  | ((UINT32)rawFrame[5] << 8)  |
                                   ((UINT32)rawFrame[6] << 16) | ((UINT32)rawFrame[7] << 24);
              if (totalLen >= 36u) {
                ctx->TxDataRawDw6 = (UINT32)rawFrame[24] | ((UINT32)rawFrame[25] << 8) |
                                    ((UINT32)rawFrame[26] << 16) | ((UINT32)rawFrame[27] << 24);
                ctx->TxDataRawDw7 = (UINT32)rawFrame[28] | ((UINT32)rawFrame[29] << 8) |
                                    ((UINT32)rawFrame[30] << 16) | ((UINT32)rawFrame[31] << 24);
                ctx->TxDataRawDw8 = (UINT32)rawFrame[32] | ((UINT32)rawFrame[33] << 8) |
                                    ((UINT32)rawFrame[34] << 16) | ((UINT32)rawFrame[35] << 24);
              }
              ctx->TxDataEthLen  = ethLen;
              ctx->TxDataEthDw0  = (UINT32)ethFrame[0] | ((UINT32)ethFrame[1] << 8) |
                                   ((UINT32)ethFrame[2] << 16) | ((UINT32)ethFrame[3] << 24);
              ctx->TxDataEthDw3  = (UINT32)ethFrame[12] | ((UINT32)ethFrame[13] << 8) |
                                   ((UINT32)ethFrame[14] << 16) | ((UINT32)ethFrame[15] << 24);
              ctx->TxDataDot11Ok = dot11Ok ? 1u : 0u;
              ctx->TxDataProt    = prot ? 1u : 0u;
              ctx->TxDataExemp   = hasExemp ? ((UINT32)exemp | 0x100u) : 0u;
            }

            {
              BOOLEAN txRingFull = FALSE;
              WdfSpinLockAcquire(ctx->TxLock);
              if (ctx->Running && ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
                bool forceCmd = (!isEapol && ctx->TxDataMode == 2u);
                uint8_t rateSel = 0u;
                if (ctx->TxDataMode == 1u)      rateSel = 1u; /* Basic */
                else if (ctx->TxDataMode == 3u) rateSel = 2u; /* 24M OFDM */
                else if (ctx->TxDataMode == 4u) rateSel = 3u; /* 54M OFDM */
                else if (ctx->TxDataMode == 5u) rateSel = 4u; /* HT-MM MCS 7 */
                else if (ctx->TxDataMode == 6u) rateSel = 5u; /* HT-MM MCS 5 */
                ctx->WifiDev.TxDataFixedRate = rateSel;
                if (!MtkWifi6631SendEthFrame(&ctx->WifiDev, ethFrame, ethLen, prot, forceCmd)) {
                  if (!isEapol && !forceCmd) {
                    /* Zero-drop NetAdapterCx backpressure: leave packet in TX ring until RX1
                     * TX_FREE_DONE frees a TX0 slot and calls NetTxQueueNotifyMoreCompletedPacketsAvailable. */
                    txRingFull = TRUE;
                  } else {
                    InterlockedIncrement(&ctx->TxSendFail);
                  }
                }
              }
              WdfSpinLockRelease(ctx->TxLock);
              if (txRingFull) {
                break;
              }
            }
          }
        }
      }
      fr->BeginIndex = NetRingAdvanceIndex(fr, fr->BeginIndex, pkt->FragmentCount);
    }
    pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
  }
}

static VOID NTAPI EvtTxQueueCancel(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  NET_RING *pr = NetRingCollectionGetPacketRing(q->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(q->Rings);

  while (pr->BeginIndex != pr->EndIndex) {
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    if (!pkt->Ignore) {
      pkt->Ignore = 1;
      fr->BeginIndex = NetRingAdvanceIndex(fr, fr->BeginIndex, pkt->FragmentCount);
    }
    pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
  }
}

static VOID NTAPI EvtTxQueueStart(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->TxLock);
    actx->TxQueue        = PacketQueue;
    actx->TxQueueStarted = TRUE;
    WdfSpinLockRelease(ctx->TxLock);
  }
}

static VOID NTAPI EvtTxQueueStop(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->TxLock);
    if (actx->TxQueue == PacketQueue) {
      actx->TxQueueStarted  = FALSE;
      actx->TxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->TxLock);
  }
}

static VOID NTAPI EvtTxQueueCleanup(WDFOBJECT QueueObj) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx((NETPACKETQUEUE)QueueObj);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->TxLock);
    if (actx->TxQueue == (NETPACKETQUEUE)QueueObj) {
      actx->TxQueueStarted  = FALSE;
      actx->TxNotifyEnabled = FALSE;
      actx->TxQueue         = NULL;
    }
    WdfSpinLockRelease(ctx->TxLock);
  }
}

static VOID NTAPI EvtRxQueueStart(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->RxLock);
    actx->RxQueue        = PacketQueue;
    actx->RxQueueStarted = TRUE;
    WdfSpinLockRelease(ctx->RxLock);
  }
}

static VOID NTAPI EvtRxQueueStop(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->RxLock);
    if (actx->RxQueue == PacketQueue) {
      actx->RxQueueStarted  = FALSE;
      actx->RxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->RxLock);
  }
}

static VOID NTAPI EvtRxQueueCleanup(WDFOBJECT QueueObj) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx((NETPACKETQUEUE)QueueObj);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->RxLock);
    if (actx->RxQueue == (NETPACKETQUEUE)QueueObj) {
      actx->RxQueueStarted  = FALSE;
      actx->RxNotifyEnabled = FALSE;
      actx->RxQueue         = NULL;
    }
    WdfSpinLockRelease(ctx->RxLock);
  }
}

static VOID NTAPI EvtRxQueueAdvance(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = GetWifiAdapterCtx(q->Adapter);
  PMTK_WIFI6631_DEVICE_CTX ctx = actx ? GetWifiDevCtx(actx->Device) : NULL;
  NET_RING *pr = NetRingCollectionGetPacketRing(q->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(q->Rings);

  if (!ctx || !ctx->Running || !ctx->RxSwRing) return;
  InterlockedIncrement(&ctx->RxAdvCalls);

  WdfSpinLockAcquire(ctx->RxLock);
  while (ctx->Running && ctx->RxSwRing &&
         ctx->RxSwRing->Tail != ctx->RxSwRing->Head &&
         pr->BeginIndex != pr->EndIndex &&
         fr->BeginIndex != fr->EndIndex) {
    MTK_WIFI6631_SW_RX_SLOT *slot = &ctx->RxSwRing->Slots[ctx->RxSwRing->Tail];
    UINT32 fi = fr->BeginIndex;
    NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    NET_FRAGMENT_VIRTUAL_ADDRESS *fva = NetExtensionGetFragmentVirtualAddress(&q->VaExt, fi);

    if (fva && fva->VirtualAddress &&
        slot->Len >= 14u && slot->Len <= MTK_WIFI6631_MAX_ETH_FRAME &&
        frag->Offset <= frag->Capacity) {
      /* WiFiCx/NetAdapterCx binds NdisMediumNative802_11 directly to nwifi.sys, which
       * requires Native 802.11 Data (FromDS=1) + 8-byte RFC1042 LLC/SNAP framing.
       * Format directly into the NetAdapterCx fragment buffer (zero intermediate copy). */
      uint32_t outCap = (uint32_t)((frag->Capacity - frag->Offset > 0xFFFFFFFFULL)
                                   ? 0xFFFFFFFFu : (frag->Capacity - frag->Offset));
      uint8_t *dstBuf = (uint8_t *)fva->VirtualAddress + frag->Offset;
      uint32_t dot11Len = MtkWifi6631EthToDot11(slot->Data, slot->Len,
                                                 ctx->WifiDev.StaBssid, ++ctx->RxDot11Seq,
                                                 dstBuf, outCap);
      if (dot11Len >= 32u) {
        if (ctx->RxIndicated == 0) {
          ctx->RxFragOff   = (UINT32)frag->Offset;
          ctx->RxFragCap   = (UINT32)frag->Capacity;
          ctx->RxPktBegin  = pr->BeginIndex;
          ctx->RxPktEnd    = pr->EndIndex;
          ctx->RxFragBegin = fr->BeginIndex;
          ctx->RxFragEnd   = fr->EndIndex;
        }
        frag->ValidLength = dot11Len;

        RtlZeroMemory(&pkt->Layout, sizeof(pkt->Layout));
        pkt->FragmentIndex             = fi;
        pkt->FragmentCount             = 1u;
        pkt->Ignore                    = 0u;
        pkt->Layout.Layer2Type         = NetPacketLayer2TypeIeee80211;
        pkt->Layout.Layer2HeaderLength = 24u;

        fr->BeginIndex = NetRingIncrementIndex(fr, fi);
        pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
        InterlockedIncrement(&ctx->RxIndicated);
      } else {
        InterlockedIncrement(&ctx->RxDropped);
      }
    } else {
      InterlockedIncrement(&ctx->RxDropped);
    }
    ctx->RxSwRing->Tail = (ctx->RxSwRing->Tail + 1u) % MTK_WIFI6631_SW_RX_SLOTS;
  }
  WdfSpinLockRelease(ctx->RxLock);
}

static VOID NTAPI EvtRxQueueCancel(NETPACKETQUEUE PacketQueue) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  NET_RING *pr = NetRingCollectionGetPacketRing(q->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(q->Rings);

  if (ctx && actx) {
    WdfSpinLockAcquire(ctx->RxLock);
    if (actx->RxQueue == PacketQueue) {
      actx->RxQueueStarted  = FALSE;
      actx->RxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->RxLock);
  }

  while (pr->BeginIndex != pr->EndIndex) {
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    pkt->Ignore        = 1;
    pkt->FragmentCount = 0;
    pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
  }
  fr->BeginIndex = fr->EndIndex;
}

static VOID NTAPI EvtQueueSetNotificationEnabled(NETPACKETQUEUE PacketQueue, BOOLEAN NotificationEnabled) {
  PMTK_WIFI6631_QUEUE_CTX q = GetWifiQueueCtx(PacketQueue);
  PMTK_WIFI6631_ADAPTER_CTX actx = (q && q->Adapter) ? GetWifiAdapterCtx(q->Adapter) : NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx = (actx && actx->Device) ? GetWifiDevCtx(actx->Device) : NULL;
  NETPACKETQUEUE notifyRxQ = NULL;
  NETPACKETQUEUE notifyTxQ = NULL;

  if (!actx || !ctx) return;
  if (PacketQueue == actx->TxQueue) {
    WdfSpinLockAcquire(ctx->TxLock);
    if (PacketQueue == actx->TxQueue) {
      actx->TxNotifyEnabled = NotificationEnabled;
      if (NotificationEnabled && ctx->Running && actx->TxQueueStarted &&
          (!ctx->WifiDev.StaConnected || MtkWifi6631CanSendDataEth(&ctx->WifiDev))) {
        notifyTxQ = actx->TxQueue;
        actx->TxNotifyEnabled = FALSE;
        WdfObjectReference(notifyTxQ);
      }
    }
    WdfSpinLockRelease(ctx->TxLock);
    if (notifyTxQ) {
      NetTxQueueNotifyMoreCompletedPacketsAvailable(notifyTxQ);
      WdfObjectDereference(notifyTxQ);
    }
    return;
  }

  WdfSpinLockAcquire(ctx->RxLock);
  if (PacketQueue == actx->RxQueue) {
    actx->RxNotifyEnabled = NotificationEnabled;
    if (NotificationEnabled && ctx->Running && actx->RxQueueStarted &&
        ctx->RxSwRing && ctx->RxSwRing->Head != ctx->RxSwRing->Tail) {
      notifyRxQ = actx->RxQueue;
      actx->RxNotifyEnabled = FALSE;
      WdfObjectReference(notifyRxQ);
    }
  }
  WdfSpinLockRelease(ctx->RxLock);

  if (notifyRxQ) {
    NetRxQueueNotifyMoreReceivedPacketsAvailable(notifyRxQ);
    WdfObjectDereference(notifyRxQ);
  }
}

static NTSTATUS NTAPI EvtAdapterCreateTxQueue(NETADAPTER Adapter, NETTXQUEUE_INIT *TxQueueInit) {
  NET_PACKET_QUEUE_CONFIG cfg;
  NET_EXTENSION_QUERY extQuery;
  WDF_OBJECT_ATTRIBUTES attrs;
  NETPACKETQUEUE queue = NULL;
  PMTK_WIFI6631_QUEUE_CTX qctx;
  PMTK_WIFI6631_ADAPTER_CTX actx = GetWifiAdapterCtx(Adapter);
  PMTK_WIFI6631_DEVICE_CTX ctx = actx ? GetWifiDevCtx(actx->Device) : NULL;
  NTSTATUS st;

  NET_PACKET_QUEUE_CONFIG_INIT(&cfg, EvtTxQueueAdvance, EvtQueueSetNotificationEnabled, EvtTxQueueCancel);
  cfg.EvtStart = EvtTxQueueStart;
  cfg.EvtStop  = EvtTxQueueStop;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_WIFI6631_QUEUE_CTX);
  attrs.EvtCleanupCallback = EvtTxQueueCleanup;
  st = NetTxQueueCreate(TxQueueInit, &attrs, &cfg, &queue);
  if (!NT_SUCCESS(st)) return st;

  qctx = GetWifiQueueCtx(queue);
  qctx->Adapter = Adapter;
  qctx->Rings   = NetTxQueueGetRingCollection(queue);
  NET_EXTENSION_QUERY_INIT(&extQuery,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
                           NetExtensionTypeFragment);
  NetTxQueueGetExtension(queue, &extQuery, &qctx->VaExt);
  NET_EXTENSION_QUERY_INIT(&extQuery,
                           NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_NAME,
                           NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_VERSION_1,
                           NetExtensionTypePacket);
  NetTxQueueGetExtension(queue, &extQuery, &qctx->ExemptionExt);
  if (ctx) {
    WdfSpinLockAcquire(ctx->TxLock);
    actx->TxQueue         = queue;
    actx->TxQueueStarted  = FALSE;
    actx->TxNotifyEnabled = FALSE;
    WdfSpinLockRelease(ctx->TxLock);
    {
      LONG cnt = InterlockedIncrement(&ctx->TxQueuesCreated);
      WriteDiagDword(L"TxQueuesCreated", (ULONG)cnt);
    }
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtAdapterCreateRxQueue(NETADAPTER Adapter, NETRXQUEUE_INIT *RxQueueInit) {
  NET_PACKET_QUEUE_CONFIG cfg;
  NET_EXTENSION_QUERY extQuery;
  WDF_OBJECT_ATTRIBUTES attrs;
  NETPACKETQUEUE queue = NULL;
  PMTK_WIFI6631_QUEUE_CTX qctx;
  PMTK_WIFI6631_ADAPTER_CTX actx = GetWifiAdapterCtx(Adapter);
  PMTK_WIFI6631_DEVICE_CTX ctx = actx ? GetWifiDevCtx(actx->Device) : NULL;
  NTSTATUS st;

  NET_PACKET_QUEUE_CONFIG_INIT(&cfg, EvtRxQueueAdvance, EvtQueueSetNotificationEnabled, EvtRxQueueCancel);
  cfg.EvtStart = EvtRxQueueStart;
  cfg.EvtStop  = EvtRxQueueStop;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_WIFI6631_QUEUE_CTX);
  attrs.EvtCleanupCallback = EvtRxQueueCleanup;
  st = NetRxQueueCreate(RxQueueInit, &attrs, &cfg, &queue);
  if (!NT_SUCCESS(st)) return st;

  qctx = GetWifiQueueCtx(queue);
  qctx->Adapter = Adapter;
  qctx->Rings   = NetRxQueueGetRingCollection(queue);
  NET_EXTENSION_QUERY_INIT(&extQuery,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
                           NetExtensionTypeFragment);
  NetRxQueueGetExtension(queue, &extQuery, &qctx->VaExt);
  if (ctx) {
    WdfSpinLockAcquire(ctx->RxLock);
    actx->RxQueue         = queue;
    actx->RxQueueStarted  = FALSE;
    actx->RxNotifyEnabled = FALSE;
    WdfSpinLockRelease(ctx->RxLock);
    {
      LONG cnt = InterlockedIncrement(&ctx->RxQueuesCreated);
      WriteDiagDword(L"RxQueuesCreated", (ULONG)cnt);
    }
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtWifiDeviceCreateAdapter(WDFDEVICE Device, NETADAPTER_INIT *AdapterInit) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(Device);
  NET_ADAPTER_DATAPATH_CALLBACKS dpCallbacks;
  WIFI_ADAPTER_TYPE adapterType;
  WDF_OBJECT_ATTRIBUTES attrs;
  NETADAPTER adapter = NULL;
  PMTK_WIFI6631_ADAPTER_CTX actx;
  NET_ADAPTER_LINK_LAYER_CAPABILITIES llCaps;
  NET_ADAPTER_LINK_LAYER_ADDRESS llAddr;
  NET_ADAPTER_TX_CAPABILITIES txCaps;
  NET_ADAPTER_RX_CAPABILITIES rxCaps;
  WIFI_ADAPTER_WAKE_CAPABILITIES wakeCaps;
  NTSTATUS st;

  adapterType = WifiAdapterInitGetType(AdapterInit);
  WriteDiagDword(L"AdapterInitType", (ULONG)adapterType);

  NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dpCallbacks, EvtAdapterCreateTxQueue, EvtAdapterCreateRxQueue);
  NetAdapterInitSetDatapathCallbacks(AdapterInit, &dpCallbacks);

  /* Use NetAdapterCx default single TX queue (no WMM/Peer TxDemux) so TX queue is
   * created immediately at NetAdapterStart for EAPOL 4-way handshake and data TX. */

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_WIFI6631_ADAPTER_CTX);
  st = NetAdapterCreate(AdapterInit, &attrs, &adapter);
  /* NEVER call NetAdapterCreate twice on one AdapterInit (NetAdapterCx bugchecks). */
  if (!NT_SUCCESS(st)) {
    ctx->DiagStage = 41u;
    ctx->LastNtStatus = st;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)st);
    return st;
  }

  actx = GetWifiAdapterCtx(adapter);
  actx->Device = Device;
  ctx->Adapter = adapter;

  st = WifiAdapterInitialize(adapter);
  if (!NT_SUCCESS(st)) {
    ctx->DiagStage = 42u;
    ctx->LastNtStatus = st;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)st);
    return st;
  }

  NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&llCaps, 433300000ULL, 433300000ULL);
  NetAdapterSetLinkLayerCapabilities(adapter, &llCaps);
  NetAdapterSetLinkLayerMtuSize(adapter, 1500u);

  NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&llAddr, 6u, ctx->ActiveMac);
  NetAdapterSetPermanentLinkLayerAddress(adapter, &llAddr);
  NetAdapterSetCurrentLinkLayerAddress(adapter, &llAddr);

  NET_ADAPTER_TX_CAPABILITIES_INIT(&txCaps, 1u);
  /* 1500B MTU + 24B 802.11 MAC + 8B LLC/SNAP + headroom -> request 2048B RX buffers */
  NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rxCaps, 2048u, 1u);
  NetAdapterSetDataPathCapabilities(adapter, &txCaps, &rxCaps);

  WIFI_ADAPTER_WAKE_CAPABILITIES_INIT(&wakeCaps);
  WifiAdapterSetWakeCapabilities(adapter, &wakeCaps);

  st = NetAdapterStart(adapter);
  ctx->DiagStage = NT_SUCCESS(st) ? 50u : 43u;
  ctx->LastNtStatus = st;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);
  WriteDiagDword(L"DiagStatus", (ULONG)st);
  return st;
}

/* ==================== WiFiCx Capabilities Registration ==================== */

static NTSTATUS RegisterWifiCxCapabilities(PMTK_WIFI6631_DEVICE_CTX Ctx) {
  WIFI_DEVICE_CAPABILITIES devCaps;
  WIFI_STATION_CAPABILITIES staCaps;
  WIFI_BAND_CAPABILITIES bandCaps;
  WIFI_PHY_CAPABILITIES phyCaps;
  NTSTATUS st;

  static DOT11_AUTH_CIPHER_PAIR sUnicastAlgos[] = {
    { DOT11_AUTH_ALGO_80211_OPEN,   DOT11_CIPHER_ALGO_NONE },
    { DOT11_AUTH_ALGO_RSNA_PSK,     DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_RSNA_PSK,     DOT11_CIPHER_ALGO_TKIP },
    { DOT11_AUTH_ALGO_RSNA,         DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA_PSK,      DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA_PSK,      DOT11_CIPHER_ALGO_TKIP }
  };
  static DOT11_AUTH_CIPHER_PAIR sMulticastAlgos[] = {
    { DOT11_AUTH_ALGO_80211_OPEN,   DOT11_CIPHER_ALGO_NONE },
    { DOT11_AUTH_ALGO_RSNA_PSK,     DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_RSNA_PSK,     DOT11_CIPHER_ALGO_TKIP },
    { DOT11_AUTH_ALGO_RSNA,         DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_RSNA,         DOT11_CIPHER_ALGO_TKIP },
    { DOT11_AUTH_ALGO_WPA_PSK,      DOT11_CIPHER_ALGO_CCMP },
    { DOT11_AUTH_ALGO_WPA_PSK,      DOT11_CIPHER_ALGO_TKIP }
  };

  static WDI_PHY_TYPE sPhy24[] = { WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_HT };
  static WDI_PHY_TYPE sPhy50[] = { WDI_PHY_TYPE_OFDM, WDI_PHY_TYPE_HT, WDI_PHY_TYPE_VHT };
  static UINT32 sWidths24[]    = { 20u, 40u };
  static UINT32 sWidths50[]    = { 20u, 40u, 80u };

  static WDI_CHANNEL_MAPPING_ENTRY sCh24[] = {
    {  1u, 2412u }, {  2u, 2417u }, {  3u, 2422u }, {  4u, 2427u }, {  5u, 2432u },
    {  6u, 2437u }, {  7u, 2442u }, {  8u, 2447u }, {  9u, 2452u }, { 10u, 2457u },
    { 11u, 2462u }, { 12u, 2467u }, { 13u, 2472u }
  };
  static WDI_CHANNEL_MAPPING_ENTRY sCh50[] = {
    {  36u, 5180u }, {  40u, 5200u }, {  44u, 5220u }, {  48u, 5240u },
    {  52u, 5260u }, {  56u, 5280u }, {  60u, 5300u }, {  64u, 5320u },
    { 100u, 5500u }, { 104u, 5520u }, { 108u, 5540u }, { 112u, 5560u },
    { 116u, 5580u }, { 120u, 5600u }, { 124u, 5620u }, { 128u, 5640u },
    { 132u, 5660u }, { 136u, 5680u }, { 140u, 5700u }, { 144u, 5720u },
    { 149u, 5745u }, { 153u, 5765u }, { 157u, 5785u }, { 161u, 5805u }, { 165u, 5825u }
  };

  WIFI_BAND_INFO bands[2];
  WIFI_PHY_INFO  phys[4];

  /* 1. Device capabilities */
  WIFI_DEVICE_CAPABILITIES_INIT(&devCaps);
  devCaps.HardwareRadioState = Ctx->RadioHwOn;
  devCaps.SoftwareRadioState = Ctx->RadioSwOn;
  devCaps.NumRxStreams = 1u;
  devCaps.NumTxStreams = 1u;
  devCaps.BluetoothCoexistenceSupport = WDI_BLUETOOTH_COEXISTENCE_WIFI_THROUGHPUT_DEGRADED;
  {
    const char *ver = Ctx->NicCapsOk && Ctx->NicCaps.FwBuild[0] ? Ctx->NicCaps.FwBuild : "MT6789-Gen4m";
    SIZE_T i = 0u;
    while (ver[i] && i + 1u < MAX_FIRMWARE_VERSION_LENGTH) {
      devCaps.FirmwareVersion[i] = (UCHAR)ver[i];
      ++i;
    }
    devCaps.FirmwareVersion[i] = 0u;
  }
  st = WifiDeviceSetDeviceCapabilities(Ctx->Device, &devCaps);
  if (!NT_SUCCESS(st)) return st;

  /* 2. Station capabilities */
  WIFI_STATION_CAPABILITIES_INIT(&staCaps);
  staCaps.ScanSSIDListSize              = 4u;
  staCaps.DesiredSSIDListSize           = 1u;
  staCaps.PrivacyExemptionListSize      = 4u;
  staCaps.KeyMappingTableSize           = 4u;
  staCaps.DefaultKeyTableSize           = 4u;
  staCaps.WEPKeyValueMaxLength          = 13u;
  staCaps.MaxNumPerSTA                  = 4u;
  staCaps.SupportedQOSFlags             = 1u;
  staCaps.NumSupportedUnicastAlgorithms = RTL_NUMBER_OF(sUnicastAlgos);
  staCaps.UnicastAlgorithmsList         = sUnicastAlgos;
  staCaps.NumSupportedMulticastDataAlgorithms = RTL_NUMBER_OF(sMulticastAlgos);
  staCaps.MulticastDataAlgorithmsList         = sMulticastAlgos;
  st = WifiDeviceSetStationCapabilities(Ctx->Device, &staCaps);
  if (!NT_SUCCESS(st)) return st;

  /* 3. Band capabilities (2.4 GHz + 5 GHz) */
  RtlZeroMemory(bands, sizeof(bands));
  bands[0].BandID               = WDI_BAND_ID_2400;
  bands[0].BandState            = TRUE;
  bands[0].NumValidPhyTypes     = RTL_NUMBER_OF(sPhy24);
  bands[0].ValidPhyTypeList     = sPhy24;
  bands[0].NumValidChannelTypes = RTL_NUMBER_OF(sCh24);
  bands[0].ValidChannelTypes    = sCh24;
  bands[0].NumChannelWidths     = RTL_NUMBER_OF(sWidths24);
  bands[0].ChannelWidthList     = sWidths24;

  bands[1].BandID               = WDI_BAND_ID_5000;
  bands[1].BandState            = TRUE;
  bands[1].NumValidPhyTypes     = RTL_NUMBER_OF(sPhy50);
  bands[1].ValidPhyTypeList     = sPhy50;
  bands[1].NumValidChannelTypes = RTL_NUMBER_OF(sCh50);
  bands[1].ValidChannelTypes    = sCh50;
  bands[1].NumChannelWidths     = RTL_NUMBER_OF(sWidths50);
  bands[1].ChannelWidthList     = sWidths50;

  RtlZeroMemory(&bandCaps, sizeof(bandCaps));
  bandCaps.Size         = sizeof(bandCaps);
  bandCaps.NumBands     = 2u;
  bandCaps.BandInfoList = bands;
  st = WifiDeviceSetBandCapabilities(Ctx->Device, &bandCaps);
  if (!NT_SUCCESS(st)) return st;

  /* 4. PHY capabilities (OFDM, ERP, HT, VHT) */
  RtlZeroMemory(phys, sizeof(phys));
  {
    static const UINT16 kRates[] = { 12u, 18u, 24u, 36u, 48u, 72u, 96u, 108u }; /* 6..54 Mbps in 0.5 Mbps units */
    static const WDI_PHY_TYPE kPhyTypes[4] = {
      WDI_PHY_TYPE_OFDM, WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_HT, WDI_PHY_TYPE_VHT
    };
    ULONG p, r;
    for (p = 0u; p < 4u; ++p) {
      phys[p].PhyType = kPhyTypes[p];
      phys[p].NumberDataRateEntries = RTL_NUMBER_OF(kRates);
      for (r = 0u; r < RTL_NUMBER_OF(kRates); ++r) {
        phys[p].DataRateList[r].DataRateFlag  = (UINT8)(WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE);
        phys[p].DataRateList[r].DataRateValue = kRates[r];
      }
    }
  }
  RtlZeroMemory(&phyCaps, sizeof(phyCaps));
  phyCaps.Size        = sizeof(phyCaps);
  phyCaps.NumPhyTypes = 4u;
  phyCaps.PhyInfoList = phys;
  return WifiDeviceSetPhyCapabilities(Ctx->Device, &phyCaps);
}

/* ==================== Interrupt & PnP Hardware Lifecycle ==================== */

static NTSTATUS NTAPI EvtWifiInterruptEnable(WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(AssociatedDevice);
  UNREFERENCED_PARAMETER(Interrupt);
  if (ctx && ctx->WpdmaVa) {
    ULONG sta = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u);
    if (sta != 0u && sta != 0xFFFFFFFFu) {
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u, sta);
    }
    ctx->IrqArmed = TRUE;
    if (ctx->Running && ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
      ctx->WpdmaIntMsk = MTK_WIFI6631_WPDMA_INT_RX_BOTH;
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, MTK_WIFI6631_WPDMA_INT_RX_BOTH);
    } else {
      ctx->WpdmaIntMsk = 0u;
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, 0u);
    }
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtWifiInterruptDisable(WDFINTERRUPT Interrupt, WDFDEVICE AssociatedDevice) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(AssociatedDevice);
  UNREFERENCED_PARAMETER(Interrupt);
  if (ctx) {
    ctx->IrqArmed    = FALSE;
    ctx->WpdmaIntMsk = 0u;
    if (ctx->WpdmaVa) {
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, 0u);
    }
  }
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtWifiInterruptDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx((WDFDEVICE)AssociatedObject);
  BOOLEAN moreHw;
  if (!ctx || !ctx->Running) return;
  InterlockedIncrement(&ctx->DpcCount);
  moreHw = DrainHardwareRxToSwFifo(ctx, NULL);
  if (moreHw && ctx->Running && ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
    WdfInterruptQueueDpcForIsr(Interrupt);
    return;
  }
  if (ctx->HasIrq && ctx->IrqArmed && ctx->Running &&
      ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
    WdfInterruptAcquireLock(Interrupt);
    if (ctx->IrqArmed && ctx->Running &&
        ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
      ctx->WpdmaIntMsk = MTK_WIFI6631_WPDMA_INT_RX_BOTH;
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, MTK_WIFI6631_WPDMA_INT_RX_BOTH);
    }
    WdfInterruptReleaseLock(Interrupt);
  }
}

static BOOLEAN NTAPI EvtWifiInterruptIsr(WDFINTERRUPT Interrupt, ULONG MessageID) {
  WDFDEVICE dev = WdfInterruptGetDevice(Interrupt);
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(dev);
  ULONG sta;
  UNREFERENCED_PARAMETER(MessageID);
  if (!ctx || !ctx->Running || !ctx->WpdmaVa) return FALSE;
  sta = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u);
  if (sta == 0u || sta == 0xFFFFFFFFu) return FALSE;
  if (ctx->WpdmaIntMsk == 0u && (sta & MTK_WIFI6631_WPDMA_INT_RX_BOTH) == 0u) return FALSE;
  /* Mask WPDMA interrupts immediately in ISR (NAPI-style) so level-triggered
   * GIC SPI 441 deasserts while DPC drains the hardware RX ring. */
  ctx->WpdmaIntMsk = 0u;
  WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, 0u);
  WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u, sta);
  InterlockedIncrement(&ctx->IsrCount);
  if (ctx->Running && ctx->WifiDev.StaConnected && ctx->HwControlBusy == 0) {
    WdfInterruptQueueDpcForIsr(Interrupt);
  }
  return TRUE;
}

static NTSTATUS NTAPI EvtDevicePrepareHardware(
  WDFDEVICE Device,
  WDFCMRESLIST ResourcesRaw,
  WDFCMRESLIST ResourcesTranslated
) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(Device);
  ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
  ULONG i;
  PUCHAR fwBuf = NULL;
  ULONG fwLen = 0u;
  MTK_WIFI6631_FW_IMAGE_INFO fwInfo;
  NTSTATUS st;
  UNREFERENCED_PARAMETER(ResourcesRaw);

  ctx->DiagStage = 10u;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);

  if (!ctx->RxSwRing) {
    ctx->RxSwRing = (MTK_WIFI6631_SW_RX_RING *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(MTK_WIFI6631_SW_RX_RING), MTK_WIFI6631_POOL_TAG);
    if (!ctx->RxSwRing) {
      ctx->DiagStage = 11u;
      ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
      WriteDiagDword(L"DiagStage", ctx->DiagStage);
      return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(ctx->RxSwRing, sizeof(MTK_WIFI6631_SW_RX_RING));
  }
  if (!ctx->RxBaState) {
    ctx->RxBaState = (MTK_WIFI6631_RX_BA_STATE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(MTK_WIFI6631_RX_BA_STATE), MTK_WIFI6631_POOL_TAG);
    if (!ctx->RxBaState) {
      ctx->DiagStage = 11u;
      ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
      WriteDiagDword(L"DiagStage", ctx->DiagStage);
      return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(ctx->RxBaState, sizeof(MTK_WIFI6631_RX_BA_STATE));
  }

#ifdef MTK_WIFI6631_VM_TEST
  UNREFERENCED_PARAMETER(count);
  UNREFERENCED_PARAMETER(i);

  ctx->SimHw = (MTK_WIFI6631_SIM_HW *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MTK_WIFI6631_SIM_HW), MTK_WIFI6631_POOL_TAG);
  if (!ctx->SimHw) {
    ctx->DiagStage = 11u;
    ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  RtlZeroMemory(&ctx->WifiDev, sizeof(ctx->WifiDev));
  ctx->WifiDev.RxBa             = ctx->RxBaState;
  MtkWifi6631SimInit(ctx->SimHw, &ctx->WifiDev);
  ctx->WifiDev.Ops.Ctx          = ctx->SimHw;
  ctx->WifiDev.Ops.ReadWpdma32  = MtkWifi6631SimReadWpdma32;
  ctx->WifiDev.Ops.WriteWpdma32 = MtkWifi6631SimWriteWpdma32;
  ctx->WifiDev.Ops.WriteEmi     = MtkWifi6631SimWriteEmi;
  ctx->WifiDev.Ops.CacheFlush   = WinWifiBarrier;
  ctx->WifiDev.Ops.CacheInv     = WinWifiBarrier;
  ctx->WifiDev.Ops.DelayUs      = WinWifiDelayUs;

  {
    static const uint32_t kCnt[5]    = { 16u, 16u, 16u, 32u, 32u };
    static const uint32_t kStride[5] = {
      MTK_WIFI6631_TX_BUF_SIZE, MTK_WIFI6631_TX_BUF_SIZE, MTK_WIFI6631_TX_BUF_SIZE,
      MTK_WIFI6631_RX_BUF_SIZE, MTK_WIFI6631_RX_BUF_SIZE
    };
    MTK_WIFI6631_DMA_RING *rings[5] = {
      &ctx->WifiDev.TxDataRing, &ctx->WifiDev.TxFwdlRing, &ctx->WifiDev.TxCmdRing,
      &ctx->WifiDev.RxDataRing, &ctx->WifiDev.RxEvtRing
    };
    ULONG r;
    for (r = 0u; r < 5u; ++r) {
      SIZE_T dsz = ((SIZE_T)kCnt[r] * sizeof(MTK_WIFI6631_WPDMA_DESC) + 63u) & ~(SIZE_T)63u;
      SIZE_T tot = dsz + (SIZE_T)kCnt[r] * (SIZE_T)kStride[r];
      PUCHAR mem = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, tot, MTK_WIFI6631_POOL_TAG);
      if (!mem) {
        ctx->DiagStage = 14u;
        ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
        WriteDiagDword(L"DiagStage", ctx->DiagStage);
        return STATUS_INSUFFICIENT_RESOURCES;
      }
      RtlZeroMemory(mem, tot);
      ctx->VmRingMem[r]  = mem;
      rings[r]->DescVa   = (MTK_WIFI6631_WPDMA_DESC *)mem;
      rings[r]->DescPa   = 0x60000000ULL + (uint64_t)r * 0x100000ULL;
      rings[r]->BufVa    = mem + dsz;
      rings[r]->BufPa    = rings[r]->DescPa + (uint64_t)dsz;
      rings[r]->Count    = kCnt[r];
      rings[r]->BufStride= kStride[r];
    }
  }
  ctx->MappedMmioCount = 2u;
#else
  /* 1. Map disjoint Mem0 (0x18004000/0x3000 WPDMA+DMASHDL) and Mem1 (0x7E2F0000/0x210000 EMI+Rings) */
  for (i = 0u; i < count; ++i) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
    if (!desc) continue;
    if (desc->Type == CmResourceTypeMemory) {
      BOOLEAN isWpdma = (desc->u.Memory.Start.QuadPart == 0x18004000LL) ||
                        (!ctx->WpdmaVa && desc->u.Memory.Length <= 0x10000u);
      /* Mem0 (WPDMA MMIO) uses strict Device-nGnRnE (PAGE_NOCACHE);
       * Mem1 (EMI RAM + DMA rings in Region 27) uses Normal Non-Cacheable (PAGE_WRITECOMBINE)
       * so ARM64 never faults on unaligned accesses while remaining DMA-coherent. */
      ULONG protect = isWpdma ? (PAGE_READWRITE | PAGE_NOCACHE) : (PAGE_READWRITE | PAGE_WRITECOMBINE);
      PVOID mapped = MmMapIoSpaceEx(desc->u.Memory.Start, desc->u.Memory.Length, protect);
      if (!mapped) {
        ctx->DiagStage = 11u;
        ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
        WriteDiagDword(L"DiagStage", ctx->DiagStage);
        return STATUS_INSUFFICIENT_RESOURCES;
      }
      if (isWpdma) {
        ctx->WpdmaVa  = (volatile UCHAR *)mapped;
        ctx->WpdmaLen = desc->u.Memory.Length;
      } else if (desc->u.Memory.Start.QuadPart == 0x7E2F0000LL || !ctx->EmiVa) {
        ctx->EmiVa  = (volatile UCHAR *)mapped;
        ctx->EmiPa  = desc->u.Memory.Start;
        ctx->EmiLen = desc->u.Memory.Length;
      } else {
        MmUnmapIoSpace(mapped, desc->u.Memory.Length);
        continue;
      }
      ctx->MappedMmioCount++;
    } else if (desc->Type == CmResourceTypeInterrupt) {
      WDF_INTERRUPT_CONFIG icfg;
      WDF_INTERRUPT_CONFIG_INIT(&icfg, EvtWifiInterruptIsr, EvtWifiInterruptDpc);
      icfg.EvtInterruptEnable  = EvtWifiInterruptEnable;
      icfg.EvtInterruptDisable = EvtWifiInterruptDisable;
      icfg.InterruptRaw        = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
      icfg.InterruptTranslated = desc;
      if (NT_SUCCESS(WdfInterruptCreate(Device, &icfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt))) {
        ctx->HasIrq = TRUE;
      }
    }
  }

  if (!ctx->WpdmaVa || !ctx->EmiVa) {
    ctx->DiagStage = 12u;
    ctx->LastNtStatus = STATUS_RESOURCE_TYPE_NOT_FOUND;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    return STATUS_RESOURCE_TYPE_NOT_FOUND;
  }

  if (ctx->EmiLen < 0x210000u) {
    ctx->DiagStage = 13u;
    ctx->LastNtStatus = STATUS_BUFFER_TOO_SMALL;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)STATUS_BUFFER_TOO_SMALL);
    return STATUS_BUFFER_TOO_SMALL;
  }

  RtlZeroMemory(&ctx->WifiDev, sizeof(ctx->WifiDev));
  ctx->WifiDev.RxBa             = ctx->RxBaState;
  ctx->WifiDev.Ops.Ctx          = ctx;
  ctx->WifiDev.Ops.ReadWpdma32  = WinWifiReadWpdma32;
  ctx->WifiDev.Ops.WriteWpdma32 = WinWifiWriteWpdma32;
  ctx->WifiDev.Ops.WriteEmi     = WinWifiWriteEmi;
  ctx->WifiDev.Ops.CacheFlush   = WinWifiBarrier;
  ctx->WifiDev.Ops.CacheInv     = WinWifiBarrier;
  ctx->WifiDev.Ops.DelayUs      = WinWifiDelayUs;

  /* 2. Carve all 5 uncached WPDMA rings high inside LK EMI-MPU Region 27 (offset 0x140000 -> PA 0x7E430000..0x7E4ED000),
   *    525 KiB above FW Region 4 (0x7E3ADAC0) so N9 runtime EMI .bss never clobbers TxDataRing descriptors!
   *    TxDataRing uses 128 slots x 1664 B stride (64B TXD+TXP + 1536B max Eth = 1600B) to fit comfortably in 832 KiB. */
  {
    ULONG ringCursor = 0x140000u;
    UINT64 emiPa = (UINT64)ctx->EmiPa.QuadPart;
    if (!CarveEmiRing(ctx->EmiVa, emiPa, ctx->EmiLen, &ringCursor, 128u, 1664u, &ctx->WifiDev.TxDataRing) ||
        !CarveEmiRing(ctx->EmiVa, emiPa, ctx->EmiLen, &ringCursor, 16u, MTK_WIFI6631_TX_BUF_SIZE, &ctx->WifiDev.TxFwdlRing) ||
        !CarveEmiRing(ctx->EmiVa, emiPa, ctx->EmiLen, &ringCursor, 32u, MTK_WIFI6631_TX_BUF_SIZE, &ctx->WifiDev.TxCmdRing)  ||
        !CarveEmiRing(ctx->EmiVa, emiPa, ctx->EmiLen, &ringCursor, 128u, MTK_WIFI6631_RX_BUF_SIZE, &ctx->WifiDev.RxDataRing) ||
        !CarveEmiRing(ctx->EmiVa, emiPa, ctx->EmiLen, &ringCursor, 96u, MTK_WIFI6631_RX_BUF_SIZE, &ctx->WifiDev.RxEvtRing)) {
      ctx->DiagStage = 14u;
      ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
      WriteDiagDword(L"DiagStage", ctx->DiagStage);
      WriteDiagDword(L"DiagStatus", (ULONG)STATUS_INSUFFICIENT_RESOURCES);
      return STATUS_INSUFFICIENT_RESOURCES;
    }
    WriteDiagDword(L"Tx0PaLo", (ULONG)(ctx->WifiDev.TxDataRing.DescPa & 0xFFFFFFFFULL));
    WriteDiagDword(L"RingEndOff", ringCursor);
  }
#endif

  /* 3. Initialize WPDMA + DMASHDL and load 5-region CONNAC v2 Wi-Fi firmware */
  ctx->DiagStage = 20u;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);
  {
    ULONG gloPre = ctx->WifiDev.Ops.ReadWpdma32
        ? ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u)
        : 0u;
    ULONG dummyPre = ctx->WifiDev.Ops.ReadWpdma32
        ? ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, 0x000040A8u - 0x4000u)
        : 0u;
    /* Cold boot leaves WPDMA_GLO_CFG=0x10001870 and dummy reg 0x40A8=0x00.
     * After N9 has booted (even after EvtDeviceReleaseHardware clears TX_EN|RX_EN),
     * WPDMA_GLO_CFG retains bit 30 (0x54001870) and dummy reg 0x40A8 retains 0x13. */
    BOOLEAN maybeAlive =
        (((gloPre & (MTK_WIFI6631_WPDMA_GLO_TX_EN | MTK_WIFI6631_WPDMA_GLO_RX_EN)) != 0u) ||
         ((gloPre & 0x40000000u) != 0u) ||
         (dummyPre == 0x13u) ||
         gN9FwBooted) ? TRUE : FALSE;
    WriteDiagDword(L"WpdmaGloPre", gloPre);
    WriteDiagDword(L"WpdmaDummyPre", dummyPre);
    WriteDiagDword(L"FwDownloadOk", 0u);
    WriteDiagDword(L"NicCapsOk", 0u);

    if (MtkWifi6631InitWpdma(&ctx->WifiDev)) {
      BOOLEAN reattached = FALSE;
      ctx->DiagStage = 21u;
      WriteDiagDword(L"DiagStage", ctx->DiagStage);

      /* Probe already-running N9 across PnP restart / PLDR / adapter disable-enable /
       * driver update so we never attempt cold FWDL against an already-booted N9 CPU. */
      if (maybeAlive) {
        ULONG attempt;
        uint32_t d, tmpLen = 0u;
        for (d = 0u; d < 16u; ++d) {
          if (MtkWifi6631RxRingPoll(&ctx->WifiDev, true, ctx->WifiDev.ScratchRx,
                                     MTK_WIFI6631_RX_BUF_SIZE, &tmpLen) <= 0) {
            break;
          }
        }
        for (attempt = 0u; attempt < 5u; ++attempt) {
          if (MtkWifi6631QueryNicCapability(&ctx->WifiDev, &ctx->NicCaps, 350u)) {
            reattached = TRUE;
            break;
          }
          WinWifiDelayUs(ctx, 100000u);
        }
      }

      if (reattached) {
        ctx->WifiDev.FwReady = 1u;
        ctx->FwDownloadOk    = 1u;
        ctx->NicCapsOk       = 1u;
        gN9FwBooted          = TRUE;
        RtlCopyMemory(ctx->ActiveMac, ctx->NicCaps.MacAddr, 6u);
        (void)MtkWifi6631UpdateBasicConfig(&ctx->WifiDev);
        (void)MtkWifi6631SetDomainInfo(&ctx->WifiDev);
        WriteDiagDword(L"FwAlreadyRunning", 1u);
        WriteDiagDword(L"FwDownloadOk", 1u);
        ctx->DiagStage = 26u;
        WriteDiagDword(L"DiagStage", ctx->DiagStage);
      } else {
        if (maybeAlive) {
          /* Re-reset WPDMA cleanly if the already-running probe timed out */
          (void)MtkWifi6631InitWpdma(&ctx->WifiDev);
        }
        WriteDiagDword(L"FwAlreadyRunning", 0u);
        st = LoadWifiFwFile(&fwBuf, &fwLen);
        if (NT_SUCCESS(st) && fwBuf) {
          ctx->FwFileLoaded = 1u;
          ctx->FwFileBytes  = fwLen;
          ctx->DiagStage    = 22u;
          WriteDiagDword(L"DiagStage", ctx->DiagStage);
          WriteDiagDword(L"FwBytes", fwLen);

          if (MtkWifi6631DownloadFw(&ctx->WifiDev, fwBuf, fwLen, &fwInfo)) {
            ULONG attempt;
            ctx->FwDownloadOk = 1u;
            ctx->DiagStage    = 25u;
            WriteDiagDword(L"DiagStage", ctx->DiagStage);
            WriteDiagDword(L"FwDownloadOk", 1u);

            for (attempt = 0u; attempt < 10u; ++attempt) {
              if (MtkWifi6631QueryNicCapability(&ctx->WifiDev, &ctx->NicCaps, 300u)) {
                ctx->NicCapsOk = 1u;
                gN9FwBooted    = TRUE;
                RtlCopyMemory(ctx->ActiveMac, ctx->NicCaps.MacAddr, 6u);
                (void)MtkWifi6631UpdateBasicConfig(&ctx->WifiDev);
                (void)MtkWifi6631SetDomainInfo(&ctx->WifiDev);
                break;
              }
              WinWifiDelayUs(ctx, 100000u);
            }
          }
          ExFreePoolWithTag(fwBuf, MTK_WIFI6631_POOL_TAG);
        } else {
          ctx->LastNtStatus = st;
          WriteDiagDword(L"FwLoadStatus", (ULONG)st);
        }
      }
    }
  }

  {
    /* Use hardware MAC when valid unicast & non-zero; otherwise use deterministic
     * locally-administered unicast MAC (MT6789 WIFI_RAM_CODE reports 00:00:00:00:00:00
     * until Android NVRAM/efuse MAC is injected, and WiFiCx rejects all-zero MACs). */
    BOOLEAN validHwMac = FALSE;
    if (ctx->NicCapsOk) {
      UINT8 orAll = ctx->NicCaps.MacAddr[0] | ctx->NicCaps.MacAddr[1] | ctx->NicCaps.MacAddr[2] |
                    ctx->NicCaps.MacAddr[3] | ctx->NicCaps.MacAddr[4] | ctx->NicCaps.MacAddr[5];
      if (orAll != 0u && (ctx->NicCaps.MacAddr[0] & 0x01u) == 0u) {
        validHwMac = TRUE;
      }
    }
    if (!validHwMac) {
      ctx->ActiveMac[0] = 0x02u; ctx->ActiveMac[1] = 0x13u; ctx->ActiveMac[2] = 0x00u;
      ctx->ActiveMac[3] = 0x01u; ctx->ActiveMac[4] = 0x67u; ctx->ActiveMac[5] = 0x89u;
    }
  }

  ctx->RadioHwOn = (ctx->FwDownloadOk && ctx->NicCapsOk) ? TRUE : FALSE;
  ctx->RadioSwOn = ctx->RadioHwOn;

  WriteDiagDword(L"NicCapsOk", ctx->NicCapsOk);
  WriteDiagDword(L"ErrStage", ctx->WifiDev.LastErrorStage);
  WriteDiagDword(L"WpdmaGloPost", WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u));
  if (ctx->WifiDev.TxDataRing.DescVa) {
    WriteDiagDword(L"Tx0Desc0PostFw", ctx->WifiDev.TxDataRing.DescVa[0].Ctrl0);
  }

  /* 4. Register WiFiCx device/station/band/PHY capabilities before returning */
  ctx->DiagStage = 30u;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);
  st = RegisterWifiCxCapabilities(ctx);
  if (!NT_SUCCESS(st)) {
    ctx->DiagStage = 31u;
    ctx->LastNtStatus = st;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)st);
    return st;
  }

  ctx->Running = 1u;
  gActiveWifiCtx = ctx;
  ctx->DiagStage = 35u;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);
  WriteDiagDword(L"DiagStatus", 0u);
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(Device);

  InterlockedExchange(&ctx->DisplayOff, 0);
  if (!ctx->ConsoleCallback) {
    (VOID)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
                                         &gWifiConsoleDisplayGuid, OnWifiPowerSetting, ctx, &ctx->ConsoleCallback);
  }

  if (PreviousState != WdfPowerDeviceD3Final) {
    if (ctx->WpdmaVa && ctx->FwDownloadOk) {
      ULONG glo = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u);
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u,
                          glo | MTK_WIFI6631_WPDMA_GLO_TX_EN | MTK_WIFI6631_WPDMA_GLO_RX_EN);
    }
    ctx->Running = 1u;
    if (ctx->WifiDev.StaConnected) {
      UpdateWpdmaRxIrqMask(ctx, TRUE);
      if (ctx->RxPollTimer) {
        WdfTimerStart(ctx->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(25));
      }
      if (ctx->PowerSaveWorkItem) {
        WdfWorkItemEnqueue(ctx->PowerSaveWorkItem);
      }
    }
  } else {
    ctx->Running = 1u;
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(Device);
  UNREFERENCED_PARAMETER(TargetState);

  if (ctx->ConsoleCallback) {
    (VOID)PoUnregisterPowerSettingCallback(ctx->ConsoleCallback);
    ctx->ConsoleCallback = NULL;
  }

  ctx->Running = 0u;
  if (ctx->RxPollTimer) WdfTimerStop(ctx->RxPollTimer, TRUE);
  if (ctx->RxIdleTimer) WdfTimerStop(ctx->RxIdleTimer, TRUE);
  if (ctx->PowerSaveWorkItem) WdfWorkItemFlush(ctx->PowerSaveWorkItem);
  if (ctx->ScanWorkItem) WdfWorkItemFlush(ctx->ScanWorkItem);
  if (ctx->ConnectWorkItem) WdfWorkItemFlush(ctx->ConnectWorkItem);
  if (ctx->DisconnectWorkItem) WdfWorkItemFlush(ctx->DisconnectWorkItem);
  if (ctx->ResetWorkItem) WdfWorkItemFlush(ctx->ResetWorkItem);
  if (ctx->KeyWorkItem) WdfWorkItemFlush(ctx->KeyWorkItem);
  KeFlushQueuedDpcs();

  if (ctx->WpdmaVa) {
    ULONG glo = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u);
    ULONG waitUs;
    ULONG sta;
    ctx->WpdmaIntMsk = 0u;
    WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, 0u);
    WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u,
                        glo & ~(MTK_WIFI6631_WPDMA_GLO_TX_EN | MTK_WIFI6631_WPDMA_GLO_RX_EN));
    for (waitUs = 0u; waitUs < 10000u; waitUs += 100u) {
      glo = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u);
      if ((glo & (MTK_WIFI6631_WPDMA_GLO_TX_BUSY | MTK_WIFI6631_WPDMA_GLO_RX_BUSY)) == 0u) {
        break;
      }
      KeStallExecutionProcessor(100u);
    }
    sta = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u);
    if (sta != 0u && sta != 0xFFFFFFFFu) {
      WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u, sta);
    }
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx(Device);
  UNREFERENCED_PARAMETER(ResourcesTranslated);

  if (gActiveWifiCtx == ctx) gActiveWifiCtx = NULL;
  ctx->Running = 0u;
  if (ctx->RxPollTimer) WdfTimerStop(ctx->RxPollTimer, TRUE);
  if (ctx->RxIdleTimer) WdfTimerStop(ctx->RxIdleTimer, TRUE);
  if (ctx->PowerSaveWorkItem) WdfWorkItemFlush(ctx->PowerSaveWorkItem);
  if (ctx->ScanWorkItem) WdfWorkItemFlush(ctx->ScanWorkItem);
  if (ctx->ConnectWorkItem) WdfWorkItemFlush(ctx->ConnectWorkItem);
  if (ctx->DisconnectWorkItem) WdfWorkItemFlush(ctx->DisconnectWorkItem);
  if (ctx->ResetWorkItem) WdfWorkItemFlush(ctx->ResetWorkItem);
  if (ctx->KeyWorkItem) WdfWorkItemFlush(ctx->KeyWorkItem);
  if (ctx->PendingConnectTlv) {
    ExFreePoolWithTag(ctx->PendingConnectTlv, MTK_WIFI6631_POOL_TAG);
    ctx->PendingConnectTlv = NULL;
    ctx->PendingConnectTlvLen = 0u;
  }
  if (ctx->PendingKeyTlv) {
    ExFreePoolWithTag(ctx->PendingKeyTlv, MTK_WIFI6631_POOL_TAG);
    ctx->PendingKeyTlv = NULL;
    ctx->PendingKeyTlvLen = 0u;
  }
  if (ctx->FwDownloadOk && ctx->WifiDev.StaConnected) {
    WdfWaitLockAcquire(ctx->HwLock, NULL);
    (void)MtkWifi6631DisconnectSta(&ctx->WifiDev);
    WdfWaitLockRelease(ctx->HwLock);
  }
  /* EvtInterruptDisable already disconnected the ISR before EvtDeviceReleaseHardware;
   * flush queued DPCs across all CPUs so no EvtWifiInterruptDpc touches RxSwRing/MMIO. */
  KeFlushQueuedDpcs();
  {
    MTK_WIFI6631_SW_RX_RING *ringToFree = NULL;
    MTK_WIFI6631_RX_BA_STATE *baToFree = NULL;
    WdfSpinLockAcquire(ctx->RxLock);
    ringToFree = ctx->RxSwRing;
    ctx->RxSwRing = NULL;
    baToFree = ctx->RxBaState;
    ctx->RxBaState = NULL;
    ctx->WifiDev.RxBa = NULL;
    WdfSpinLockRelease(ctx->RxLock);
    if (ringToFree) ExFreePoolWithTag(ringToFree, MTK_WIFI6631_POOL_TAG);
    if (baToFree)   ExFreePoolWithTag(baToFree, MTK_WIFI6631_POOL_TAG);
  }

  if (ctx->WpdmaVa) {
    volatile UCHAR *wpdmaToUnmap = ctx->WpdmaVa;
    ULONG wpdmaLen = ctx->WpdmaLen;
    ULONG glo = WinWifiReadWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u);
    WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u,
                        glo & ~(MTK_WIFI6631_WPDMA_GLO_TX_EN | MTK_WIFI6631_WPDMA_GLO_RX_EN));
    ctx->WpdmaIntMsk = 0u;
    WinWifiWriteWpdma32(ctx, MTK_WIFI6631_WPDMA_INT_MSK - 0x4000u, 0u);
    ctx->WpdmaVa = NULL;
    MmUnmapIoSpace((PVOID)wpdmaToUnmap, wpdmaLen);
  }
  if (ctx->EmiVa) {
    MmUnmapIoSpace((PVOID)ctx->EmiVa, ctx->EmiLen);
    ctx->EmiVa = NULL;
  }
#ifdef MTK_WIFI6631_VM_TEST
  {
    ULONG r;
    for (r = 0u; r < 5u; ++r) {
      if (ctx->VmRingMem[r]) {
        ExFreePoolWithTag(ctx->VmRingMem[r], MTK_WIFI6631_POOL_TAG);
        ctx->VmRingMem[r] = NULL;
      }
    }
    if (ctx->SimHw) {
      ExFreePoolWithTag(ctx->SimHw, MTK_WIFI6631_POOL_TAG);
      ctx->SimHw = NULL;
    }
  }
#endif
  return STATUS_SUCCESS;
}

/* ==================== Control Device (\\.\MT6789Wifi) ==================== */

static VOID NTAPI EvtControlIoDeviceControl(
  WDFQUEUE Queue,
  WDFREQUEST Request,
  size_t OutputBufferLength,
  size_t InputBufferLength,
  ULONG IoControlCode
) {
  PMTK_WIFI6631_DEVICE_CTX ctx = gActiveWifiCtx;
  NTSTATUS st = STATUS_SUCCESS;
  size_t info = 0;
  UNREFERENCED_PARAMETER(Queue);
  UNREFERENCED_PARAMETER(InputBufferLength);

  if (!ctx) {
    WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
    return;
  }

  switch (IoControlCode) {
    case IOCTL_MTK_WIFI6631_GET_TELEMETRY: {
      MTK_WIFI6631_TELEMETRY tel;
      PVOID outBuf = NULL;
      size_t minV1 = (size_t)FIELD_OFFSET(MTK_WIFI6631_TELEMETRY, StaConnected);
      size_t minV2 = (size_t)FIELD_OFFSET(MTK_WIFI6631_TELEMETRY, IsrCount);
      size_t minV3 = (size_t)FIELD_OFFSET(MTK_WIFI6631_TELEMETRY, RxBaAddCount);
      size_t copyLen;
      if (OutputBufferLength < minV1) { st = STATUS_BUFFER_TOO_SMALL; break; }
      copyLen = (OutputBufferLength >= sizeof(tel)) ? sizeof(tel)
              : ((OutputBufferLength >= minV3) ? minV3
              : ((OutputBufferLength >= minV2) ? minV2 : minV1));
      st = WdfRequestRetrieveOutputBuffer(Request, copyLen, &outBuf, NULL);
      if (!NT_SUCCESS(st)) break;

      RtlZeroMemory(&tel, sizeof(tel));
      tel.StructVersion      = (copyLen >= sizeof(tel)) ? 4u
                             : ((copyLen >= minV3) ? 3u
                             : ((copyLen >= minV2) ? 2u : 1u));
      tel.Running            = ctx->Running;
      tel.MappedMmioCount    = ctx->MappedMmioCount;
      tel.HasIrq             = ctx->HasIrq ? 1u : 0u;
      tel.FwFileLoaded       = ctx->FwFileLoaded;
      tel.FwFileBytes        = ctx->FwFileBytes;
      tel.FwDownloadOk       = ctx->FwDownloadOk;
      tel.NicCapsOk          = ctx->NicCapsOk;
      tel.LastErrorStage     = ctx->WifiDev.LastErrorStage;
      tel.WpdmaGloCfg        = ctx->WifiDev.Ops.ReadWpdma32 ? ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_GLO_CFG - 0x4000u) : 0u;
      tel.WpdmaIntSta        = ctx->WifiDev.Ops.ReadWpdma32 ? ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_INT_STA - 0x4000u) : 0u;
      tel.HwVersion          = ctx->NicCaps.HwVersion;
      tel.FwVersion          = ctx->NicCaps.FwVersion;
      tel.TxCmdCount         = ctx->WifiDev.TxCmdCount;
      tel.RxEvtCount         = ctx->WifiDev.RxEvtCount;
      tel.RxDataCount        = ctx->WifiDev.RxDataCount;
      tel.WdiCmdCount        = ctx->WdiCmdCount;
      tel.WdiScanCount       = ctx->WdiScanCount;
      tel.WdiIndicationsSent = ctx->WdiIndicationsSent;
      tel.WdiLastMsgId       = ctx->WdiLastMsgId;
      tel.RadioHwOn          = ctx->RadioHwOn ? 1u : 0u;
      tel.RadioSwOn          = ctx->RadioSwOn ? 1u : 0u;
      tel.PortCreated        = ctx->PortCreated ? 1u : 0u;
      tel.BssCount           = ctx->BssCount;
      tel.DiagStage          = ctx->DiagStage;
      tel.LastNtStatus       = (uint32_t)ctx->LastNtStatus;
      RtlCopyMemory(tel.MacAddr, ctx->ActiveMac, 6u);
      RtlCopyMemory(tel.FwBuild, ctx->NicCaps.FwBuild, 17u);
      tel.StaConnected       = ctx->WifiDev.StaConnected;
      tel.ConnectFailStage   = ctx->ConnectFailStage;
      tel.ConnectAuthStatus  = ctx->ConnectAuthStatus;
      tel.ConnectAssocStatus = ctx->ConnectAssocStatus;
      tel.StaAid             = ctx->WifiDev.StaAid;
      tel.KeysInstalledMask  = (ctx->PairwiseKeyInstalled ? 1u : 0u) | (ctx->GroupKeyInstalled ? 2u : 0u);
      tel.TxDataCount        = ctx->WifiDev.TxDataCount;
      tel.TxEapolCount       = ctx->WifiDev.TxEapolCount;
      tel.RxEthCount         = ctx->WifiDev.RxEthCount;
      tel.RxEapolCount       = ctx->WifiDev.RxEapolCount;
      RtlCopyMemory(tel.StaBssid, ctx->WifiDev.StaBssid, 6u);
      tel.StaChannel         = ctx->WifiDev.StaChannel;
      tel.IsrCount           = (uint32_t)ctx->IsrCount;
      tel.DpcCount           = (uint32_t)ctx->DpcCount;
      tel.PollTimerHits      = (uint32_t)ctx->PollTimerHits;
      tel.WpdmaIntMsk        = (uint32_t)ctx->WpdmaIntMsk;
      tel.RxBaAddCount       = ctx->WifiDev.RxBaAddCount;
      tel.RxBaReorderCount   = ctx->WifiDev.RxBaReorderCount;
      tel.RxBaDupDropCount   = ctx->WifiDev.RxBaDupDropCount;
      tel.RxBaTimeoutCount   = ctx->WifiDev.RxBaTimeoutCount;
      tel.RxBaBarCount       = ctx->WifiDev.RxBaBarCount;
      tel.RxBaNoSnCount      = ctx->WifiDev.RxBaNoSnCount;

      WriteDiagDword(L"RxAdvCalls",  (ULONG)ctx->RxAdvCalls);
      WriteDiagDword(L"RxIndicated", (ULONG)ctx->RxIndicated);
      WriteDiagDword(L"RxDropped",   (ULONG)ctx->RxDropped);
      WriteDiagDword(L"TxAdvCalls",  (ULONG)ctx->TxAdvCalls);
      WriteDiagDword(L"TxPktsSeen",  (ULONG)ctx->TxPktsSeen);
      WriteDiagDword(L"TxSendFail",  (ULONG)ctx->TxSendFail);
      WriteDiagDword(L"RxEapolLen",  ctx->RxEapolLen);
      WriteDiagDword(L"RxEapolDw0",  ctx->RxEapolDw0);
      WriteDiagDword(L"RxEapolDw1",  ctx->RxEapolDw1);
      WriteDiagDword(L"RxEapolDw2",  ctx->RxEapolDw2);
      WriteDiagDword(L"RxEapolKeyInfo", ctx->RxEapolKeyInfo);
      WriteDiagDword(L"RxFragOff",   ctx->RxFragOff);
      WriteDiagDword(L"RxFragCap",   ctx->RxFragCap);
      WriteDiagDword(L"RxPktBegin",  ctx->RxPktBegin);
      WriteDiagDword(L"RxPktEnd",    ctx->RxPktEnd);
      WriteDiagDword(L"RxFragBegin", ctx->RxFragBegin);
      WriteDiagDword(L"RxFragEnd",   ctx->RxFragEnd);
      WriteDiagDword(L"DisconnCalls", ctx->DisconnCalls);
      WriteDiagDword(L"DisconnOk",    ctx->DisconnOk);
      WriteDiagDword(L"TxFirstLen",   ctx->TxFirstLen);
      WriteDiagDword(L"TxFirstDw0",   ctx->TxFirstDw0);
      WriteDiagDword(L"TxFirstEth",   ctx->TxFirstEthType);
      WriteDiagDword(L"TxFirstExemp", ctx->TxFirstExemp);
      WriteDiagDword(L"TxFirstProt",  ctx->TxFirstProt);
      if (ctx->Running && ctx->WpdmaVa && ctx->WifiDev.Ops.ReadWpdma32) {
        WriteDiagDword(L"Tx0Cidx",     ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_TX_RING0_CIDX - 0x4000u));
        WriteDiagDword(L"Tx0Didx",     ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_TX_RING0_DIDX - 0x4000u));
        WriteDiagDword(L"Tx15Cidx",    ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x08u) - 0x4000u));
        WriteDiagDword(L"Tx15Didx",    ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x0Cu) - 0x4000u));
        WriteDiagDword(L"Rx0Cidx",     ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_RX_RING0_CIDX - 0x4000u));
        WriteDiagDword(L"Rx0Didx",     ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, MTK_WIFI6631_WPDMA_RX_RING0_DIDX - 0x4000u));
        WriteDiagDword(L"Rx1Cidx",     ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x08u) - 0x4000u));
        WriteDiagDword(L"Rx1Didx",     ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x0Cu) - 0x4000u));
        WriteDiagDword(L"DmaShdlSta",  ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_DMASHDL_BASE + 0x100u) - 0x4000u));
        WriteDiagDword(L"DmaShdlErr",  ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_DMASHDL_BASE + 0x09Cu) - 0x4000u));
        WriteDiagDword(L"DmaShdlGp0",  ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_DMASHDL_BASE + 0x140u) - 0x4000u));
        WriteDiagDword(L"DmaShdlGp15", ctx->WifiDev.Ops.ReadWpdma32(ctx->WifiDev.Ops.Ctx, (MTK_WIFI6631_DMASHDL_BASE + 0x17Cu) - 0x4000u));
      }
      if (ctx->Running && ctx->EmiVa && ctx->WifiDev.TxDataRing.DescVa) {
        WriteDiagDword(L"Tx0Desc0", ctx->WifiDev.TxDataRing.DescVa[0].Ctrl0);
      }
      WriteDiagDword(L"TxFreeDone",          ctx->WifiDev.TxFreeDoneCount);
      WriteDiagDword(L"TxTokenFreed",        ctx->WifiDev.TxTokenFreedCount);
      WriteDiagDword(L"TxRingBusy",          ctx->WifiDev.TxRingBusyCount);
      WriteDiagDword(L"TxTokenStallResets",  ctx->WifiDev.TxTokenStallResets);
      WriteDiagDword(L"LastTxFreeDw0",       ctx->WifiDev.LastTxFreeDw0);
      WriteDiagDword(L"LastTxFreeDw1",       ctx->WifiDev.LastTxFreeDw1);
      WriteDiagDword(L"LastTxFreeDw2",       ctx->WifiDev.LastTxFreeDw2);
      WriteDiagDword(L"Tx0FailCount",        ctx->WifiDev.Tx0FailCount);
      WriteDiagDword(L"Tx0LastDesc0",        ctx->WifiDev.Tx0LastDesc0);
      WriteDiagDword(L"TxDataMode",          ctx->TxDataMode);
      WriteDiagDword(L"TxDataRawLen",        ctx->TxDataRawLen);
      WriteDiagDword(L"TxDataRawDw0",        ctx->TxDataRawDw0);
      WriteDiagDword(L"TxDataRawDw1",        ctx->TxDataRawDw1);
      WriteDiagDword(L"TxDataRawDw6",        ctx->TxDataRawDw6);
      WriteDiagDword(L"TxDataRawDw7",        ctx->TxDataRawDw7);
      WriteDiagDword(L"TxDataRawDw8",        ctx->TxDataRawDw8);
      WriteDiagDword(L"TxDataEthLen",        ctx->TxDataEthLen);
      WriteDiagDword(L"TxDataEthDw0",        ctx->TxDataEthDw0);
      WriteDiagDword(L"TxDataEthDw3",        ctx->TxDataEthDw3);
      WriteDiagDword(L"TxDataDot11Ok",       ctx->TxDataDot11Ok);
      WriteDiagDword(L"TxDataProt",          ctx->TxDataProt);
      WriteDiagDword(L"TxDataExemp",         ctx->TxDataExemp);
      WriteDiagDword(L"TxDataFallbackCount", (ULONG)ctx->TxDataFallbackCount);
      WriteDiagDword(L"RoamTaskCount",       ctx->RoamTaskCount);
      WriteDiagDword(L"RadioOffCount",       ctx->RadioOffCount);
      WriteDiagDword(L"RadioOnCount",        ctx->RadioOnCount);
      WriteDiagDword(L"LastUnknownWdiMsg",   ctx->LastUnknownWdiMsg);
      WriteDiagDword(L"ScanCachedSkipCount", ctx->ScanCachedSkipCount);
      WriteDiagDword(L"RxDeauthCount",       ctx->WifiDev.RxDeauthCount);
      WriteDiagDword(L"RxDeauthIgnoredCount",ctx->WifiDev.RxDeauthIgnoredCount);
      WriteDiagDword(L"LastDeauthReason",    ctx->WifiDev.LastDeauthReason);
      WriteDiagDword(L"IsrCount",            (ULONG)ctx->IsrCount);
      WriteDiagDword(L"DpcCount",            (ULONG)ctx->DpcCount);
      WriteDiagDword(L"PollTimerHits",       (ULONG)ctx->PollTimerHits);
      WriteDiagDword(L"WpdmaIntMsk",         ctx->WpdmaIntMsk);
      WriteDiagDword(L"RxBaAddCount",        ctx->WifiDev.RxBaAddCount);
      WriteDiagDword(L"RxBaDelCount",        ctx->WifiDev.RxBaDelCount);
      WriteDiagDword(L"RxBaBarCount",        ctx->WifiDev.RxBaBarCount);
      WriteDiagDword(L"RxBaReorderCount",    ctx->WifiDev.RxBaReorderCount);
      WriteDiagDword(L"RxBaDupDropCount",    ctx->WifiDev.RxBaDupDropCount);
      WriteDiagDword(L"RxBaTimeoutCount",    ctx->WifiDev.RxBaTimeoutCount);
      WriteDiagDword(L"RxBaNoSnCount",       ctx->WifiDev.RxBaNoSnCount);
      WriteDiagDword(L"LastRxDataDw0",       ctx->WifiDev.LastRxDataDw0);
      WriteDiagDword(L"LastRxG3Dw0",         ctx->WifiDev.LastRxG3Dw0);
      WriteDiagDword(L"LastRxG3Dw1",         ctx->WifiDev.LastRxG3Dw1);
      WriteDiagDword(L"LastRxBaInfo",        ctx->WifiDev.LastRxBaInfo);
      WriteDiagDword(L"LastAssocRspHtCap",   ctx->WifiDev.LastAssocRspHtCap);
      WriteDiagDword(L"LastAssocRspVhtCap",  ctx->WifiDev.LastAssocRspVhtCap);
      WriteDiagDword(L"LastAssocRspVhtInfo", ((ULONG)ctx->WifiDev.LastAssocRspHasVht << 24) |
                                             ((ULONG)ctx->WifiDev.LastAssocRspSco << 16) |
                                             ((ULONG)ctx->WifiDev.LastAssocRspVhtBw << 8) |
                                             (ULONG)ctx->WifiDev.LastAssocRspVhtS1);
      WriteDiagDword(L"RxMaxBurst",          ctx->RxMaxBurst);

      RtlCopyMemory(outBuf, &tel, copyLen);
      info = copyLen;
      break;
    }

    case IOCTL_MTK_WIFI6631_GET_BSS_LIST: {
      MTK_WIFI6631_BSS_LIST_RESP *out = NULL;
      uint32_t i;
      if (OutputBufferLength < sizeof(*out)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
      if (!NT_SUCCESS(st)) break;

      RtlZeroMemory(out, sizeof(*out));
      WdfSpinLockAcquire(ctx->StateLock);
      out->Count = (ctx->BssCount <= MTK_WIFI6631_MAX_BSS_SUMMARY) ? ctx->BssCount : MTK_WIFI6631_MAX_BSS_SUMMARY;
      for (i = 0u; i < out->Count; ++i) {
        RtlCopyMemory(out->Entries[i].Bssid, ctx->BssCache[i].Bssid, 6u);
        out->Entries[i].Channel = ctx->BssCache[i].Channel;
        out->Entries[i].RssiDbm = ctx->BssCache[i].RssiDbm;
        out->Entries[i].SsidLen = ctx->BssCache[i].SsidLen;
        out->Entries[i].HasRsn  = ctx->BssCache[i].HasRsn;
        out->Entries[i].HasWpa  = ctx->BssCache[i].HasWpa;
        out->Entries[i].Privacy = ctx->BssCache[i].Privacy;
        RtlCopyMemory(out->Entries[i].Ssid, ctx->BssCache[i].Ssid, 33u);
      }
      WdfSpinLockRelease(ctx->StateLock);
      info = sizeof(*out);
      break;
    }

    case IOCTL_MTK_WIFI6631_TRIGGER_SCAN:
      ExecuteLiveScan(ctx, TRUE);
      st = STATUS_SUCCESS;
      break;

    case IOCTL_MTK_WIFI6631_SET_TX_MODE: {
      UINT32 *inMode = NULL;
      if (InputBufferLength < sizeof(UINT32)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(UINT32), (PVOID *)&inMode, NULL);
      if (!NT_SUCCESS(st)) break;
      ctx->TxDataMode = *inMode;
      WriteDiagDword(L"TxDataMode", ctx->TxDataMode);
      st = STATUS_SUCCESS;
      break;
    }

    default:
      st = STATUS_INVALID_DEVICE_REQUEST;
      break;
  }

  WdfRequestCompleteWithInformation(Request, st, info);
}

static VOID CreateControlDevice(WDFDRIVER Driver) {
  PWDFDEVICE_INIT init;
  UNICODE_STRING ntName, dosName;
  WDF_IO_QUEUE_CONFIG qcfg;
  NTSTATUS st;

  if (gControlDevice) return;
  init = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
  if (!init) return;

  RtlInitUnicodeString(&ntName, MTK_WIFI6631_NT_DEVICE_NAME);
  st = WdfDeviceInitAssignName(init, &ntName);
  if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return; }

  st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &gControlDevice);
  if (!NT_SUCCESS(st)) { gControlDevice = NULL; return; }

  RtlInitUnicodeString(&dosName, MTK_WIFI6631_DOS_LINK_NAME);
  (VOID)WdfDeviceCreateSymbolicLink(gControlDevice, &dosName);

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchSequential);
  qcfg.EvtIoDeviceControl = EvtControlIoDeviceControl;
  (VOID)WdfIoQueueCreate(gControlDevice, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
  WdfControlFinishInitializing(gControlDevice);
}

/* ==================== DriverEntry & EvtDriverDeviceAdd ==================== */

static VOID NTAPI EvtPnpDeviceCleanup(WDFOBJECT Object) {
  PMTK_WIFI6631_DEVICE_CTX ctx = GetWifiDevCtx((WDFDEVICE)Object);
  if (gActiveWifiCtx == ctx) gActiveWifiCtx = NULL;
  if (InterlockedDecrement(&gPnpDeviceCount) <= 0 && gControlDevice) {
    WDFDEVICE ctrl = gControlDevice;
    gControlDevice = NULL;
    WdfObjectDelete(ctrl);
  }
}

static NTSTATUS NTAPI EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDFDEVICE device = NULL;
  PMTK_WIFI6631_DEVICE_CTX ctx;
  WIFI_DEVICE_CONFIG wifiCfg;
  WDF_WORKITEM_CONFIG wiCfg;
  NTSTATUS st;

  WriteDiagDword(L"DiagStage", 1u);

  st = NetDeviceInitConfig(DeviceInit);
  if (!NT_SUCCESS(st)) { WriteDiagDword(L"DiagStatus", (ULONG)st); return st; }

  st = WifiDeviceInitConfig(DeviceInit);
  if (!NT_SUCCESS(st)) { WriteDiagDword(L"DiagStatus", (ULONG)st); return st; }

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
  pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
  pnp.EvtDeviceD0Entry         = EvtDeviceD0Entry;
  pnp.EvtDeviceD0Exit          = EvtDeviceD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_WIFI6631_DEVICE_CTX);
  attrs.EvtCleanupCallback = EvtPnpDeviceCleanup;
  st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(st)) { WriteDiagDword(L"DiagStatus", (ULONG)st); return st; }
  InterlockedIncrement(&gPnpDeviceCount);

  ctx = GetWifiDevCtx(device);
  RtlZeroMemory(ctx, sizeof(*ctx));
  ctx->Device     = device;
  /* Mode 0 (TX0 Cut-Through HW Auto-Rate + HW TX A-MPDU) is native-proven on MT6789
   * after fixing CMD 0x13 HT/AMPDU offsets (+0x28/+0x2A/+0x30/+0x84): 41+ Mbps DL/UL, 2ms GW ping. */
  ctx->TxDataMode = 0u;

  {
    WDF_DEVICE_STATE devState;
    WDF_DEVICE_STATE_INIT(&devState);
    devState.NotDisableable = WdfFalse;
    WdfDeviceSetDeviceState(device, &devState);
  }

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfWaitLockCreate(&attrs, &ctx->HwLock);
  if (!NT_SUCCESS(st)) return st;
  st = WdfSpinLockCreate(&attrs, &ctx->StateLock);
  if (!NT_SUCCESS(st)) return st;
  st = WdfSpinLockCreate(&attrs, &ctx->TxLock);
  if (!NT_SUCCESS(st)) return st;
  st = WdfSpinLockCreate(&attrs, &ctx->RxLock);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtScanWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->ScanWorkItem);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtConnectWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->ConnectWorkItem);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtDisconnectWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->DisconnectWorkItem);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtResetWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->ResetWorkItem);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtKeyWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->KeyWorkItem);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtPowerSaveWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->PowerSaveWorkItem);
  if (!NT_SUCCESS(st)) return st;

  {
    WDF_TIMER_CONFIG tCfg;
    WDF_OBJECT_ATTRIBUTES tAttrs;
    WDF_TIMER_CONFIG_INIT(&tCfg, EvtRxPollTimer);
    tCfg.AutomaticSerialization = FALSE;
    tCfg.TolerableDelay = 10;
    WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
    tAttrs.ParentObject = device;
    tAttrs.ExecutionLevel = WdfExecutionLevelDispatch;
    st = WdfTimerCreate(&tCfg, &tAttrs, &ctx->RxPollTimer);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT(&tCfg, EvtRxPollTimer);
    tCfg.AutomaticSerialization = FALSE;
    tCfg.TolerableDelay = 100;
    WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
    tAttrs.ParentObject = device;
    tAttrs.ExecutionLevel = WdfExecutionLevelDispatch;
    st = WdfTimerCreate(&tCfg, &tAttrs, &ctx->RxIdleTimer);
    if (!NT_SUCCESS(st)) return st;
  }

  WIFI_DEVICE_CONFIG_INIT(&wifiCfg, WDI_VERSION_1_0, EvtWifiDeviceSendCommand,
                          EvtWifiDeviceCreateAdapter, NULL);
  st = WifiDeviceInitialize(device, &wifiCfg);
  if (!NT_SUCCESS(st)) {
    ctx->DiagStage = 5u;
    ctx->LastNtStatus = st;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)st);
    return st;
  }

  CreateControlDevice(Driver);
  WriteDiagDword(L"DiagStage", 6u);
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtDriverUnload(WDFDRIVER Driver) {
  UNREFERENCED_PARAMETER(Driver);
  if (gControlDevice) {
    WdfObjectDelete(gControlDevice);
    gControlDevice = NULL;
  }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG cfg;
  WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
  cfg.EvtDriverUnload = EvtDriverUnload;
  cfg.DriverPoolTag   = MTK_WIFI6631_POOL_TAG;
  return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
