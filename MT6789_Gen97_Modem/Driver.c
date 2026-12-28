/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Windows 11 ARM64 KMDF 1.33 + NetAdapterCx 2.3 + MbbCx 1.0 driver
 * for MediaTek MT6789 Platform (MediaTek MT6789 Gen97 MD1) Integrated LTE Modem
 * & Dual-SIM (ACPI\SANI0009, \_SB.MDM0).
 *
 * Strictly disjoint from SANI0001..SANI0008, SANI0062, and USB:
 *   Mem0: 0x10209000 (0x1000) AP_CCIF0
 *   Mem1: 0x1020A000 (0x1000) MD_CCIF0
 *   Mem2: 0x1020E000 (0x1000) MD1_CFG
 *   Mem3: 0x0D0CF000 (0x1000) MD_RGU
 *   Mem4: 0x10014000 (0x1000) DPMAIF_UL
 *   Mem5: 0x1022C000 (0x3000) DPMAIF_AO
 *   Int0: 258 (AP_CCIF0 IRQ0), Int1: 259 (AP_CCIF0 IRQ1),
 *   Int2: 142 (MD_WDT),        Int3: 273 (DPMAIF)
 *
 * Wired Gen97 CCIF0 Shared Memory Transport (SMEM_USER_CCISM_MCU):
 *   Q0: Control / HS2 (80K RX / 128K TX)
 *   Q1: In-kernel CCCI_RPC responder (80K RX / 40K TX, stock DTBO SIM1/2 EINT & GPIO)
 *   Q4: CCCI_FS bridge to safe user-mode mtkfsd.exe (20K RX / 20K TX, zero physical UFS writes)
 *   Q5: AT ttyC0 channel (20K RX / 20K TX) -> live SIM/carrier/signal -> MbbCx 1.0
 */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <net/virtualaddress.h>
#include <mbbcx.h>
#include <wdmsec.h>

#include "MtkModemCore.h"
#include "MtkModemIoctl.h"
#include "MtkMkimgRo.h"
#include "../../MT6789_UFSHCI_Storage/Shared/MtkUfsRoIoctl.h"

#define MTK_GEN97MD_POOL_TAG          'dM97'
#define MTK_GEN97MD_PARAM_REG_PATH    L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\MtkGen97Modem\\Parameters"
#define MTK_GEN97MD_MBIM_QUEUE_SLOTS  16u
#define MTK_GEN97MD_MBIM_MAX_FRAG     4096u
#define MTK_GEN97MD_FS_QUEUE_SLOTS    8u
#define MTK_GEN97MD_AT_RX_BUF_SZ      2048u
#define MTK_GEN97MD_RING_SCRATCH_SZ   4096u
#define MTK_DPMAIF_PIT_CNT            2048u
#define MTK_DPMAIF_BAT_CNT            1024u
#define MTK_DPMAIF_FRG_BAT_CNT        256u
#define MTK_DPMAIF_RX_BUF_STRIDE      2048u
#define MTK_DPMAIF_UL_DRB_CNT         256u
#define MTK_DPMAIF_PIT_BYTES          (MTK_DPMAIF_PIT_CNT * 12u)                     /* 24,576 B */
#define MTK_DPMAIF_BAT_BYTES          (MTK_DPMAIF_BAT_CNT * 8u)                      /*  8,192 B */
#define MTK_DPMAIF_FRG_BAT_BYTES      4096u                                          /* >= 256 * 8 */
#define MTK_DPMAIF_RX_POOL_BYTES      (MTK_DPMAIF_BAT_CNT * MTK_DPMAIF_RX_BUF_STRIDE)/* 2 MiB */
#define MTK_DPMAIF_FRG_POOL_BYTES     (MTK_DPMAIF_FRG_BAT_CNT * MTK_DPMAIF_RX_BUF_STRIDE) /* 512 KiB */
#define MTK_DPMAIF_TX_SLOTS           (MTK_DPMAIF_UL_DRB_CNT / 2u)
#define MTK_DPMAIF_TX_POOL_BYTES      (MTK_DPMAIF_TX_SLOTS * MTK_DPMAIF_RX_BUF_STRIDE)
#define MTK_DPMAIF_UL_DRB_BYTES       (MTK_DPMAIF_UL_QUEUE_COUNT * MTK_DPMAIF_UL_DRB_CNT * 8u)
#define MTK_DPMAIF_SW_RX_SLOTS        512u
#define MTK_DPMAIF_RX_DRAIN_BUDGET    1024u /* Up to 512 full packets (MSG+DATA PIT) per DPC */

typedef struct _MTK_DPMAIF_SW_RX_SLOT {
  uint32_t Len;
  uint8_t  NetifId;
  uint8_t  Pad[3];
  uint8_t  Data[MTK_DPMAIF_RX_BUF_STRIDE];
} MTK_DPMAIF_SW_RX_SLOT;

typedef struct _MTK_MBIM_RESP_SLOT {
  ULONG Len;
  UCHAR Data[MTK_GEN97MD_MBIM_MAX_FRAG];
} MTK_MBIM_RESP_SLOT;

typedef struct _MTK_MD_FS_REQ_SLOT {
  ULONG Len;
  UCHAR Data[MTK_GEN97MD_FS_MAX_PKT_BYTES];
} MTK_MD_FS_REQ_SLOT;

typedef struct _MTK_GEN97MD_DEVICE_CTX {
  WDFDEVICE           Device;
  NETADAPTER          Adapter;
  WDFINTERRUPT        Interrupts[4];
  WDFSPINLOCK         Lock;
  WDFSPINLOCK         DpmaifLock;
  WDFTIMER            PollTimer;
  WDFTIMER            IdlePollTimer;
  PVOID               ConsoleCallback;
  volatile LONG       DisplayOff;
  ULONGLONG           LastActivityMs;
  ULONGLONG           LastPollMs;

  /* Mapped hardware MMIO windows (order matches Modem.asl _CRS) */
  volatile UCHAR     *MmioVa[6];
  ULONG               MmioLen[6];
  ULONG               MappedMmioCount;
  ULONG               ConnectedIrqCount;
  volatile UCHAR     *GpioRoVa;
  ULONG               GpioRoLen;
  volatile UCHAR     *ScpsysVa;
  ULONG               ScpsysLen;
  volatile UCHAR     *InfracfgVa;
  ULONG               InfracfgLen;
  volatile UCHAR     *TopckgenVa;
  ULONG               TopckgenLen;
  volatile UCHAR     *MdCcif4Va;
  ULONG               MdCcif4Len;

  /* LK handoff & Bank4 non-cacheable shared memory (EfiReservedMemoryType) */
  ULONG               TagPa;
  PUCHAR              TagMemVa;
  ULONG               TagMemLen;
  PUCHAR              TagSnapshot;
  PUCHAR              MkimgHdrVa;
  ULONG               MkimgHdrLen;
  PUCHAR              SmemNcVa;
  ULONG               SmemNcLen;
  PUCHAR              NbtrVa;
  ULONG               NbtrLen;
  ULONG               RuntimeApPa;
  PUCHAR              RuntimeVa;
  ULONG               RuntimeLen;
  PUCHAR              MdssDbgVa;
  ULONG               MdssDbgLen;
  ULONG               ExSmemApPa;
  ULONG               ExSmemMdPa;
  PUCHAR              ExSmemVa;
  ULONG               ExSmemLen;
  PUCHAR              Smem16Va;
  ULONG               Smem16Len;
  PUCHAR              Smem18Va;
  ULONG               Smem18Len;
  PUCHAR              Smem20Va;
  ULONG               Smem20Len;
  ULONG               Smem22ApPa;
  PUCHAR              Smem22Va;
  ULONG               Smem22Len;
  PUCHAR              Smem78Va;
  ULONG               Smem78Len;
  PUCHAR              Smem41Va;
  ULONG               Smem41Len;
  ULONG               Smem42MdPa;
  PUCHAR              Smem42Va;
  ULONG               Smem42Len;
  PUCHAR              Md1DrdiBuf;
  ULONG               Md1DrdiLen;
  ULONG               CcismApPa;
  ULONG               CcismMdPa;
  ULONG               CcismSize;
  uint8_t            *CcifQPtr[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT];
  uint32_t            CcifQSize[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT];
  ULONG               RingsReady;

  /* NonPaged scratch buffers for ring RX/TX & MBIM indicate without stack bloat */
  PUCHAR              RingRxScratch;
  PUCHAR              RingTxScratch;
  PUCHAR              MbimIndScratch;

  /* Contiguous DMA-coherent (<4 GiB) rings for DPMAIF v1 (stock ccci_dpmaif.ko) */
  PUCHAR                 DpmaifPitVa;
  PUCHAR                 DpmaifBatVa;
  PUCHAR                 DpmaifFrgBatVa;
  PUCHAR                 DpmaifBatPoolVa;
  PUCHAR                 DpmaifFrgPoolVa;
  PUCHAR                 DpmaifDrbVa;
  PUCHAR                 DpmaifTxPoolVa;
  PUCHAR                 DpmaifTxAssembleBuf;
  MTK_DPMAIF_SW_RX_SLOT *DpmaifSwRxSlots;
  ULONG                  SwRxHead;
  ULONG                  SwRxTail;
  ULONG                  SwRxDrops;
  MTK_DPMAIF_RING_STATE  DpmaifRing;
  ULONG                  DpmaifReady;
  ULONG                  DpmaifErr;
  volatile LONG          DpmaifIrqCount;
  volatile LONG          DpmaifEmptyIrqStreak;
  volatile LONG          DpmaifIrqStormTripped;
  volatile LONG          LastDpmaifTisr;
  volatile LONG          LastDpmaifRisr;
  volatile LONG          WdtIrqCount;
  volatile LONG          LinkConnected;
  ULONG                  SignalRefreshTicks;
  ULONG                  GpioPollTicks;

  /* Core state & telemetry */
  MTK_GEN97MD_STATE     Core;
  MTK_GEN97MD_OPS       Ops;
  ULONG               Running;
  ULONG               DiagStage;
  NTSTATUS            LastNtStatus;
  ULONG               TagVersion;
  ULONG               TagCount;
  ULONG               MkimgMagic;
  ULONG               MkimgDsize;
  CHAR                MkimgName[36];
  ULONG               SmcCheckDone;
  ULONG               SmcBootStatus;
  ULONG               SmcBootSta0;
  ULONG               SmcBootSta1;
  ULONG               SmcCheckFlags[3];
  volatile LONG       PendingRch;
  volatile LONG       IrqCount;
  ULONG               AdapterCreated;
  ULONG               InitAtStep;
  ULONG               InitAtTicks;
  ULONG               SimPollTicks;
  ULONG               SimPollStep;
  ULONG               SimPollAttempts;
  ULONG               ManualAtHoldTicks;
  uint16_t            TxSeq[257];

  /* MBIM response FIFO */
  MTK_MBIM_RESP_SLOT *MbimFifo;
  ULONG               MbimHead;
  ULONG               MbimTail;

  /* Pending CCCI_FS request FIFO for user-mode mtkfsd.exe */
  MTK_MD_FS_REQ_SLOT    *FsFifo;
  ULONG               FsHead;
  ULONG               FsTail;

  /* Buffered AT RX text & line parser accumulator */
  CHAR                AtRxBuf[MTK_GEN97MD_AT_RX_BUF_SZ];
  ULONG               AtRxLen;
  CHAR                AtLineAcc[256];
  ULONG               AtLineLen;
  volatile LONG       InIdlePoll;
} MTK_GEN97MD_DEVICE_CTX, *PMTK_GEN97MD_DEVICE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_GEN97MD_DEVICE_CTX, GetModemDevCtx)

typedef struct _MTK_GEN97MD_ADAPTER_CTX {
  WDFDEVICE           Device;
  NETPACKETQUEUE      TxQueue;
  NETPACKETQUEUE      RxQueue;
  BOOLEAN             TxQueueStarted;
  BOOLEAN             TxNotifyEnabled;
  BOOLEAN             RxQueueStarted;
  BOOLEAN             RxNotifyEnabled;
} MTK_GEN97MD_ADAPTER_CTX, *PMTK_GEN97MD_ADAPTER_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_GEN97MD_ADAPTER_CTX, GetModemAdapterCtx)

typedef struct _MTK_GEN97MD_QUEUE_CTX {
  NETADAPTER                 Adapter;
  const NET_RING_COLLECTION *Rings;
  NET_EXTENSION              VirtualAddressExtension;
  volatile LONG              QueueStarted;
} MTK_GEN97MD_QUEUE_CTX, *PMTK_GEN97MD_QUEUE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_GEN97MD_QUEUE_CTX, GetModemQueueCtx)

static WDFDEVICE gControlDevice = NULL;
static PMTK_GEN97MD_DEVICE_CTX gActiveModemCtx = NULL;
static volatile LONG gPnpDeviceCount = 0;

/* ==================== Registry Diagnostics Helper ==================== */

static VOID WriteDiagDword(PCWSTR Name, ULONG Value) {
  OBJECT_ATTRIBUTES oa;
  UNICODE_STRING keyPath, valName;
  HANDLE hKey = NULL;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  RtlInitUnicodeString(&keyPath, MTK_GEN97MD_PARAM_REG_PATH);
  InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
    RtlInitUnicodeString(&valName, Name);
    (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
    ZwClose(hKey);
  }
}

/* ==================== Hardware Callbacks for ModemCore ==================== */

static int RegionToMmioIdx(MTK_GEN97MD_REGION r) {
  switch (r) {
    case MTK_GEN97MD_REG_AP_CCIF0:  return 0;
    case MTK_GEN97MD_REG_MD_CCIF0:  return 1;
    case MTK_GEN97MD_REG_MD1_CFG:   return 2;
    case MTK_GEN97MD_REG_MD_RGU:    return 3;
    case MTK_GEN97MD_REG_DPMAIF_UL: return 4;
    case MTK_GEN97MD_REG_DPMAIF_AO: return 5;
    default:                   return -1;
  }
}

static uint32_t WinModemRead32(void *Ctx, MTK_GEN97MD_REGION Reg, uint32_t Off) {
  PMTK_GEN97MD_DEVICE_CTX d = (PMTK_GEN97MD_DEVICE_CTX)Ctx;
  int idx;
  if (!d) return 0u;
  if (Reg == MTK_GEN97MD_REG_GPIO) {
    if (!d->GpioRoVa || Off + 4u > d->GpioRoLen) return 0u;
    return READ_REGISTER_ULONG((volatile ULONG *)(d->GpioRoVa + Off));
  }
  if (Reg == MTK_GEN97MD_REG_SCPSYS) {
    if (!d->ScpsysVa || Off + 4u > d->ScpsysLen) return 0u;
    return READ_REGISTER_ULONG((volatile ULONG *)(d->ScpsysVa + Off));
  }
  if (Reg == MTK_GEN97MD_REG_INFRACFG) {
    if (!d->InfracfgVa || Off + 4u > d->InfracfgLen) return 0u;
    return READ_REGISTER_ULONG((volatile ULONG *)(d->InfracfgVa + Off));
  }
  if (Reg == MTK_GEN97MD_REG_TOPCKGEN) {
    if (!d->TopckgenVa || Off + 4u > d->TopckgenLen) return 0u;
    return READ_REGISTER_ULONG((volatile ULONG *)(d->TopckgenVa + Off));
  }
  idx = RegionToMmioIdx(Reg);
  if (idx < 0 || !d->MmioVa[idx] || Off + 4u > d->MmioLen[idx]) return 0u;
  return READ_REGISTER_ULONG((volatile ULONG *)(d->MmioVa[idx] + Off));
}

static void WinModemWrite32(void *Ctx, MTK_GEN97MD_REGION Reg, uint32_t Off, uint32_t Val) {
  PMTK_GEN97MD_DEVICE_CTX d = (PMTK_GEN97MD_DEVICE_CTX)Ctx;
  int idx;
  if (!d) return;
  if (Reg == MTK_GEN97MD_REG_SCPSYS) {
    if (!d->ScpsysVa || Off + 4u > d->ScpsysLen) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(d->ScpsysVa + Off), Val);
    KeMemoryBarrier();
    return;
  }
  if (Reg == MTK_GEN97MD_REG_INFRACFG) {
    if (!d->InfracfgVa || Off + 4u > d->InfracfgLen) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(d->InfracfgVa + Off), Val);
    KeMemoryBarrier();
    return;
  }
  if (Reg == MTK_GEN97MD_REG_TOPCKGEN) {
    if (!d->TopckgenVa || Off + 4u > d->TopckgenLen) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(d->TopckgenVa + Off), Val);
    KeMemoryBarrier();
    return;
  }
  idx = RegionToMmioIdx(Reg);
  if (idx < 0 || !d->MmioVa[idx] || Off + 4u > d->MmioLen[idx]) return;
  WRITE_REGISTER_ULONG((volatile ULONG *)(d->MmioVa[idx] + Off), Val);
  KeMemoryBarrier();
}

static int WinModemSmcCall(void *Ctx, uint64_t Fid, uint64_t A1, uint64_t A2, uint64_t A3, MTK_GEN97MD_SMC_RES *Res) {
  register uint64_t x0 __asm__("x0") = Fid;
  register uint64_t x1 __asm__("x1") = A1;
  register uint64_t x2 __asm__("x2") = A2;
  register uint64_t x3 __asm__("x3") = A3;
  UNREFERENCED_PARAMETER(Ctx);
  __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory");
  if (Res) { Res->a0 = x0; Res->a1 = x1; Res->a2 = x2; Res->a3 = x3; }
  return 1;
}

static void WinModemDelayUs(void *Ctx, uint32_t Us) {
  UNREFERENCED_PARAMETER(Ctx);
  if (Us == 0u) return;
  if (KeGetCurrentIrql() == PASSIVE_LEVEL && Us >= 1000u) {
    LARGE_INTEGER li;
    li.QuadPart = -((LONGLONG)Us * 10LL);
    KeDelayExecutionThread(KernelMode, FALSE, &li);
  } else {
    while (Us > 0u) {
      ULONG step = (Us > 50u) ? 50u : Us;
      KeStallExecutionProcessor(step);
      Us -= step;
    }
  }
}

static int WinModemAmmsDrdiCopy(void *Ctx, uint32_t SrcOff, uint32_t DstOff, uint32_t Len) {
  PMTK_GEN97MD_DEVICE_CTX d = (PMTK_GEN97MD_DEVICE_CTX)Ctx;
  if (!d || !d->Smem41Va || !d->Md1DrdiBuf || Len == 0u) return 0;
  if (SrcOff > d->Md1DrdiLen || Len > d->Md1DrdiLen - SrcOff) return 0;
  if (DstOff > d->Smem41Len || Len > d->Smem41Len - DstOff) return 0;
  RtlCopyMemory(d->Smem41Va + DstOff, d->Md1DrdiBuf + SrcOff, Len);
  KeMemoryBarrier();
  return 1;
}

typedef struct _KM_UFS_RO_CTX {
  HANDLE   Handle;
  uint32_t PartId;
} KM_UFS_RO_CTX;

static int KmUfsRoReadBlocks(void *Vctx, uint64_t Lba, uint32_t Count, void *Buf) {
  KM_UFS_RO_CTX *c = (KM_UFS_RO_CTX *)Vctx;
  MTK_UFS_RO_READ_REQ req;
  IO_STATUS_BLOCK iosb;
  NTSTATUS st;
  if (!c || !c->Handle || !Buf || Count == 0u || Count > MTK_UFS_RO_MAX_READ_BLOCKS) return 0;
  req.PartId     = c->PartId;
  req.BlockCount = Count;
  req.RelLba     = Lba;
  RtlZeroMemory(&iosb, sizeof(iosb));
  st = ZwDeviceIoControlFile(c->Handle, NULL, NULL, NULL, &iosb,
                             IOCTL_MTK_UFS_RO_READ_BLOCKS,
                             &req, sizeof(req),
                             Buf, Count * MTK_UFS_RO_BLOCK_BYTES);
  return (NT_SUCCESS(st) && iosb.Information == (ULONG_PTR)(Count * MTK_UFS_RO_BLOCK_BYTES)) ? 1 : 0;
}

static BOOLEAN TryLoadMd1DrdiFromUfs(PMTK_GEN97MD_DEVICE_CTX Ctx) {
  static const uint32_t kSlots[2] = { MTK_UFS_RO_PART_MD1IMG_A, MTK_UFS_RO_PART_MD1IMG_B };
  OBJECT_ATTRIBUTES oa;
  UNICODE_STRING path;
  IO_STATUS_BLOCK iosb;
  HANDLE hf = NULL;
  PUCHAR scratch = NULL;
  NTSTATUS st;
  ULONG i;

  RtlInitUnicodeString(&path, MTK_UFS_RO_KM_OPEN_PATH);
  InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  st = ZwCreateFile(&hf, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
                    FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
  if (!NT_SUCCESS(st)) return FALSE;

  scratch = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_MKIMG_BLOCK_BYTES, MTK_GEN97MD_POOL_TAG);
  if (!scratch) {
    ZwClose(hf);
    return FALSE;
  }

  for (i = 0u; i < 2u; ++i) {
    MTK_UFS_RO_QUERY_REQ qreq;
    MTK_UFS_RO_PART_INFO qinfo;
    KM_UFS_RO_CTX rctx;
    MTK_MKIMG_ENTRY_INFO entry;

    qreq.PartId = kSlots[i];
    RtlZeroMemory(&qinfo, sizeof(qinfo));
    RtlZeroMemory(&iosb, sizeof(iosb));
    st = ZwDeviceIoControlFile(hf, NULL, NULL, NULL, &iosb,
                               IOCTL_MTK_UFS_RO_QUERY_PART,
                               &qreq, sizeof(qreq), &qinfo, sizeof(qinfo));
    if (!NT_SUCCESS(st) || !qinfo.Present || qinfo.PartitionBytes < 512ULL) continue;

    rctx.Handle = hf;
    rctx.PartId = kSlots[i];
    RtlZeroMemory(&entry, sizeof(entry));
    if (MtkMkimgRoFind(KmUfsRoReadBlocks, &rctx, qinfo.PartitionBytes,
                       "md1drdi", scratch, &entry) &&
        entry.DataSize > 0u && entry.DataSize <= (2u * 1024u * 1024u)) {
      PUCHAR buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, entry.DataSize, MTK_GEN97MD_POOL_TAG);
      if (buf) {
        if (MtkMkimgRoReadRange(KmUfsRoReadBlocks, &rctx, qinfo.PartitionBytes,
                                entry.DataOffset, buf, entry.DataSize, scratch)) {
          Ctx->Md1DrdiBuf = buf;
          Ctx->Md1DrdiLen = entry.DataSize;
          ExFreePoolWithTag(scratch, MTK_GEN97MD_POOL_TAG);
          ZwClose(hf);
          return TRUE;
        }
        ExFreePoolWithTag(buf, MTK_GEN97MD_POOL_TAG);
      }
    }
  }

  ExFreePoolWithTag(scratch, MTK_GEN97MD_POOL_TAG);
  ZwClose(hf);
  return FALSE;
}

static VOID LoadMd1DrdiFromSnapshot(PMTK_GEN97MD_DEVICE_CTX Ctx) {
  OBJECT_ATTRIBUTES oa;
  UNICODE_STRING path;
  IO_STATUS_BLOCK iosb;
  HANDLE hf = NULL;
  FILE_STANDARD_INFORMATION fsi;
  ULONG sz = 0u;
  PUCHAR buf = NULL;
  NTSTATUS st;
  if (!Ctx || Ctx->Md1DrdiBuf || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  /* Primary Android-equivalent path: read md1drdi directly from physical UFS md1img_a/b (strictly RO). */
  if (TryLoadMd1DrdiFromUfs(Ctx)) return;
  /* Fallback: local snapshot file if UFS RO interface is unavailable. */
  RtlInitUnicodeString(&path, L"\\??\\C:\\ProgramData\\SAN-I\\ModemRo\\md1drdi.bin");
  InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  st = ZwCreateFile(&hf, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
                    FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                    FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
  if (!NT_SUCCESS(st)) return;
  RtlZeroMemory(&fsi, sizeof(fsi));
  st = ZwQueryInformationFile(hf, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
  if (NT_SUCCESS(st) && fsi.EndOfFile.QuadPart > 0 && fsi.EndOfFile.QuadPart <= (2LL * 1024 * 1024)) {
    sz = (ULONG)fsi.EndOfFile.QuadPart;
    buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, MTK_GEN97MD_POOL_TAG);
    if (buf) {
      RtlZeroMemory(&iosb, sizeof(iosb));
      st = ZwReadFile(hf, NULL, NULL, NULL, &iosb, buf, sz, NULL, NULL);
      if (NT_SUCCESS(st) && iosb.Information > 0u) {
        Ctx->Md1DrdiBuf = buf;
        Ctx->Md1DrdiLen = (ULONG)iosb.Information;
        buf = NULL;
      }
      if (buf) ExFreePoolWithTag(buf, MTK_GEN97MD_POOL_TAG);
    }
  }
  ZwClose(hf);
}

/* ==================== Internal FIFO & Q5 AT Transport Helpers ==================== */

/* Caller MUST hold Ctx->Lock */
static BOOLEAN PushMbimResponseLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, const UCHAR *Data, ULONG Len) {
  ULONG nextTail;
  if (!Ctx || !Ctx->MbimFifo || !Data || Len == 0u || Len > MTK_GEN97MD_MBIM_MAX_FRAG) return FALSE;
  nextTail = (Ctx->MbimTail + 1u) % MTK_GEN97MD_MBIM_QUEUE_SLOTS;
  if (nextTail == Ctx->MbimHead) return FALSE;
  Ctx->MbimFifo[Ctx->MbimTail].Len = Len;
  RtlCopyMemory(Ctx->MbimFifo[Ctx->MbimTail].Data, Data, Len);
  Ctx->MbimTail = nextTail;
  return TRUE;
}

static BOOLEAN PopMbimResponse(PMTK_GEN97MD_DEVICE_CTX Ctx, UCHAR *Out, ULONG OutCap,
                               ULONG *OutLen, BOOLEAN *OutMore) {
  BOOLEAN ok = FALSE;
  BOOLEAN more = FALSE;
  *OutLen = 0u;
  if (OutMore) *OutMore = FALSE;
  if (!Ctx || !Ctx->MbimFifo || !Out) return FALSE;
  WdfSpinLockAcquire(Ctx->Lock);
  if (Ctx->MbimHead != Ctx->MbimTail) {
    ULONG len = Ctx->MbimFifo[Ctx->MbimHead].Len;
    if (len <= OutCap) {
      RtlCopyMemory(Out, Ctx->MbimFifo[Ctx->MbimHead].Data, len);
      *OutLen = len;
      ok = TRUE;
    }
    Ctx->MbimHead = (Ctx->MbimHead + 1u) % MTK_GEN97MD_MBIM_QUEUE_SLOTS;
    more = (Ctx->MbimHead != Ctx->MbimTail) ? TRUE : FALSE;
  }
  WdfSpinLockRelease(Ctx->Lock);
  if (OutMore) *OutMore = more;
  return ok;
}

/* Exact match to stock ccci_ccif.ko:md_ccif_op_send_skb (0xa164..0xa1b0):
 *   - Stamp per-channel 15-bit tx_seq[ch] into hdr.channel[30:16] and bit 31 (assert_bit)
 *   - Before HS2 (hs2_received == 0), clear assert_bit on RPC_TX (33) and FS_TX (15)
 *   - Increment tx_seq[ch] only when MtkCcciRingWrite succeeds
 * Caller MUST hold Ctx->Lock */
static BOOLEAN WriteCcciRingLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, ULONG QIdx, UCHAR *Pkt, ULONG Len) {
  uint32_t chWord, ch;
  uint16_t seq;
  if (!Ctx || !Ctx->RingsReady || QIdx >= MTK_GEN97MD_GEN97_RING_QUEUE_COUNT ||
      !Ctx->CcifQPtr[QIdx] || !Pkt || Len < sizeof(MTK_CCCI_HEADER)) {
    return FALSE;
  }
  chWord = (uint32_t)Pkt[8] | ((uint32_t)Pkt[9] << 8) |
           ((uint32_t)Pkt[10] << 16) | ((uint32_t)Pkt[11] << 24);
  ch = chWord & 0xFFFFu;
  if (ch < 257u) {
    seq = Ctx->TxSeq[ch];
    chWord = ch | (((uint32_t)(seq & 0x7FFFu)) << 16) | 0x80000000u;
    if (!Ctx->Core.hs2_received &&
        (ch == MTK_CCCI_CH_RPC_TX || ch == MTK_CCCI_CH_FS_TX)) {
      chWord &= 0x7FFFFFFFu;
    }
    Pkt[8]  = (UCHAR)(chWord & 0xFFu);
    Pkt[9]  = (UCHAR)((chWord >> 8) & 0xFFu);
    Pkt[10] = (UCHAR)((chWord >> 16) & 0xFFu);
    Pkt[11] = (UCHAR)((chWord >> 24) & 0xFFu);
  }
  if (!MtkCcciRingWrite(Ctx->CcifQPtr[QIdx], Ctx->CcifQSize[QIdx], Pkt, Len)) {
    return FALSE;
  }
  if (ch < 257u) {
    Ctx->TxSeq[ch]++;
  }
  (void)MtkCcifNotifyMd(&Ctx->Ops, QIdx);
  return TRUE;
}

/* Caller MUST hold Ctx->Lock */
static BOOLEAN SendAtLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, const char *Cmd, ULONG Len) {
  MTK_CCCI_HEADER hdr;
  ULONG total;
  if (!Ctx || !Cmd || Len == 0u) return FALSE;
  Ctx->Core.at_tx_count++;
  if (!Ctx->RingsReady || !Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q5] || !Ctx->RingTxScratch) return FALSE;
  if (Len > MTK_GEN97MD_AT_MAX_BYTES) Len = MTK_GEN97MD_AT_MAX_BYTES;
  total = (ULONG)sizeof(hdr) + Len;
  if (total > MTK_GEN97MD_RING_SCRATCH_SZ) return FALSE;

  RtlZeroMemory(&hdr, sizeof(hdr));
  hdr.data1   = total;
  hdr.channel = MTK_CCCI_CH_UART2_TX;
  RtlCopyMemory(Ctx->RingTxScratch, &hdr, sizeof(hdr));
  RtlCopyMemory(Ctx->RingTxScratch + sizeof(hdr), Cmd, Len);
  return WriteCcciRingLocked(Ctx, MTK_GEN97MD_CCIF_CH_RING_Q5, Ctx->RingTxScratch, total);
}

static VOID AppendStrSafe(char *Dst, ULONG Cap, ULONG *Pos, const char *Src) {
  if (!Dst || !Pos || !Src) return;
  while (*Src && *Pos + 1u < Cap) {
    Dst[(*Pos)++] = *Src++;
  }
  if (*Pos < Cap) Dst[*Pos] = 0;
}

static VOID AppendU32Safe(char *Dst, ULONG Cap, ULONG *Pos, uint32_t Val) {
  char rev[16];
  ULONG n = 0u;
  if (!Dst || !Pos) return;
  if (Val == 0u) {
    if (*Pos + 1u < Cap) Dst[(*Pos)++] = '0';
    if (*Pos < Cap) Dst[*Pos] = 0;
    return;
  }
  while (Val > 0u && n < sizeof(rev)) {
    rev[n++] = (char)('0' + (Val % 10u));
    Val /= 10u;
  }
  while (n > 0u && *Pos + 1u < Cap) {
    Dst[(*Pos)++] = rev[--n];
  }
  if (*Pos < Cap) Dst[*Pos] = 0;
}

static VOID UpdateAdapterLinkState(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN Connected) {
  NET_ADAPTER_LINK_STATE ls;
  if (!Ctx || !Ctx->Adapter) return;
  if (Connected) {
    ULONG64 txSpd = 236800ULL, rxSpd = 236800ULL;
    uint32_t dc = Ctx->Core.sim.data_class;
    if (dc & MTK_MBIM_DATA_CLASS_LTE) {
      txSpd = 150000000ULL; rxSpd = 300000000ULL;
    } else if (dc & (MTK_MBIM_DATA_CLASS_HSDPA | MTK_MBIM_DATA_CLASS_HSUPA)) {
      txSpd = 5760000ULL; rxSpd = 21000000ULL;
    } else if (dc & MTK_MBIM_DATA_CLASS_UMTS) {
      txSpd = 384000ULL; rxSpd = 384000ULL;
    } else if (dc & MTK_MBIM_DATA_CLASS_EDGE) {
      txSpd = 236800ULL; rxSpd = 236800ULL;
    } else if (dc & MTK_MBIM_DATA_CLASS_GPRS) {
      txSpd = 85600ULL; rxSpd = 85600ULL;
    }
    NET_ADAPTER_LINK_STATE_INIT(
        &ls,
        rxSpd,
        MediaConnectStateConnected,
        MediaDuplexStateFull,
        NetAdapterPauseFunctionTypeUnsupported,
        NetAdapterAutoNegotiationFlagNone);
    ls.TxLinkSpeed = txSpd;
    ls.RxLinkSpeed = rxSpd;
    InterlockedExchange(&Ctx->LinkConnected, 1);
  } else {
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&ls);
    InterlockedExchange(&Ctx->LinkConnected, 0);
    if (Ctx->DpmaifLock) {
      WdfSpinLockAcquire(Ctx->DpmaifLock);
      Ctx->SwRxHead = 0u;
      Ctx->SwRxTail = 0u;
      WdfSpinLockRelease(Ctx->DpmaifLock);
    }
  }
  NetAdapterSetLinkState(Ctx->Adapter, &ls);
}

/* Caller MUST hold Ctx->Lock. Refreshes live SIM1/SIM2 tray GPIO pins (read-only) and
 * emits MBIM_CID_MS_SLOT_INFO_STATUS indications if either slot's composite state changes. */
static VOID RefreshSimTrayGpiosLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN *OutNotifyMbim) {
  uint32_t din0, prevS0, prevS1, curS0, curS1, indLen = 0u;
  if (!Ctx || !Ctx->GpioRoVa || Ctx->GpioRoLen < MTK_GEN97MD_GPIO_DIN_BASE + 4u) return;

  prevS0 = MtkMbimGetSlotState(&Ctx->Core, 0u);
  prevS1 = MtkMbimGetSlotState(&Ctx->Core, 1u);

  din0 = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->GpioRoVa + MTK_GEN97MD_GPIO_DIN_BASE));
  Ctx->Core.sim.sim1_tray_present = (uint8_t)((din0 >> MTK_GEN97MD_GPIO_SIM1_HOT_PLUG) & 1u);
  Ctx->Core.sim.sim2_tray_present = (uint8_t)((din0 >> MTK_GEN97MD_GPIO_SIM2_HOT_PLUG) & 1u);

  if (Ctx->Core.mbim_open && Ctx->MbimIndScratch) {
    curS0 = MtkMbimGetSlotState(&Ctx->Core, 0u);
    curS1 = MtkMbimGetSlotState(&Ctx->Core, 1u);
    if (curS0 != prevS0 &&
        MtkMbimBuildSlotInfoIndicate(&Ctx->Core, 0u, Ctx->MbimIndScratch, 512u, &indLen) &&
        PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
      if (OutNotifyMbim) *OutNotifyMbim = TRUE;
    }
    if (curS1 != prevS1 &&
        MtkMbimBuildSlotInfoIndicate(&Ctx->Core, 1u, Ctx->MbimIndScratch, 512u, &indLen) &&
        PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
      if (OutNotifyMbim) *OutNotifyMbim = TRUE;
    }
  }
}

/* Caller MUST hold Ctx->Lock. Drives async Dual-SIM Single-Active (DSSA) slot switch via AT+ESIMMAP. */
static VOID StepSlotSwitchLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN *OutNotifyMbim, LONG *OutLinkChange) {
  MTK_GEN97MD_SIM_INFO *sim = &Ctx->Core.sim;
  uint32_t respLen = 0u;

  if (!sim->slot_switch_pending) return;

  /* Stage 1: Drop any active PDN, reset active SIM runtime state, put RF into flight mode (AT+CFUN=4) */
  if (sim->slot_switch_stage == 1u) {
    if (sim->session_active) {
      sim->session_active   = 0u;
      sim->pdn_eif_up       = 0u;
      sim->pdn_ipv4_valid   = 0u;
      sim->pdn_ipv6_valid   = 0u;
      sim->pdn_ipv4_dns_cnt = 0u;
      sim->pdn_ipv6_dns_cnt = 0u;
      if (Ctx->Core.mbim_open && Ctx->MbimIndScratch &&
          MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_CONNECT, Ctx->MbimIndScratch, 512u, &respLen) &&
          PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
        if (OutNotifyMbim) *OutNotifyMbim = TRUE;
      }
      if (OutLinkChange) *OutLinkChange = -1;
    }
    sim->cpin_ready       = 0u;
    sim->ready_state      = MTK_MBIM_READY_NOT_INITIALIZED;
    sim->pin_type         = 0u;
    sim->pin_state        = 0u;
    sim->reg_state        = MTK_MBIM_REG_DEREGISTERED;
    sim->packet_state     = 4u;
    sim->data_class       = 0u;
    sim->eps_registered   = 0u;
    sim->rssi             = 99u;
    sim->error_rate       = 99u;
    sim->imsi[0]          = 0;
    sim->iccid[0]         = 0;
    sim->provider_id[0]   = 0;
    sim->provider_name[0] = 0;
    sim->pdn_at_ok        = 0u;
    sim->pdn_at_err       = 0u;
    sim->slot_switch_ticks = 0u;
    (void)SendAtLocked(Ctx, "AT+CFUN=4\r", 10u);
    sim->slot_switch_stage = 2u;
    return;
  }

  sim->slot_switch_ticks++;

  /* Stage 2: Wait for AT+CFUN=4 OK (max 2.5s), then execute AT+ESIMMAP=1 (SIM1) or AT+ESIMMAP=2 (SIM2) */
  if (sim->slot_switch_stage == 2u) {
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->slot_switch_ticks >= 250u) {
      const char *mapCmd = (sim->slot_switch_target == 1u) ? "AT+ESIMMAP=2\r" : "AT+ESIMMAP=1\r";
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, mapCmd, 13u);
      sim->slot_switch_stage = 3u;
    }
    return;
  }

  /* Stage 3: Wait for AT+ESIMMAP OK + 1.5s USIM settle, then complete MBIM SET + notify slot/SIM change */
  if (sim->slot_switch_stage == 3u) {
    if ((sim->pdn_at_ok && sim->slot_switch_ticks >= 150u) || sim->slot_switch_ticks >= 350u) {
      sim->active_slot           = (uint8_t)(sim->slot_switch_target & 1u);
      sim->slot_switch_done_sent = 1u;
      RefreshSimTrayGpiosLocked(Ctx, NULL);
      if (Ctx->MbimIndScratch) {
        if (MtkMbimBuildSlotMappingsDone(&Ctx->Core, sim->slot_switch_txn, MTK_MBIM_STATUS_SUCCESS,
                                         Ctx->MbimIndScratch, 512u, &respLen) &&
            PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
          if (OutNotifyMbim) *OutNotifyMbim = TRUE;
        }
        if (Ctx->Core.mbim_open) {
          if (MtkMbimBuildSlotInfoIndicate(&Ctx->Core, 0u, Ctx->MbimIndScratch, 512u, &respLen) &&
              PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
            if (OutNotifyMbim) *OutNotifyMbim = TRUE;
          }
          if (MtkMbimBuildSlotInfoIndicate(&Ctx->Core, 1u, Ctx->MbimIndScratch, 512u, &respLen) &&
              PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
            if (OutNotifyMbim) *OutNotifyMbim = TRUE;
          }
          if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_SUBSCRIBER_READY_STATUS,
                                   Ctx->MbimIndScratch, 512u, &respLen) &&
              PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
            if (OutNotifyMbim) *OutNotifyMbim = TRUE;
          }
          if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_REGISTER_STATE,
                                   Ctx->MbimIndScratch, 512u, &respLen) &&
              PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
            if (OutNotifyMbim) *OutNotifyMbim = TRUE;
          }
        }
      }
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+CGDCONT=1,\"IPV4V6\",\"\"\r", 25u);
      sim->slot_switch_stage = 4u;
    }
    return;
  }

  /* Stages 4..9: Carrier-agnostic 4G LTE Initial Attach + RF bring-up on newly mapped SIM slot */
  if (sim->slot_switch_stage == 4u) {
    if (sim->slot_switch_ticks >= 35u) {
      static const char kIaApn[] = "AT+EIAAPN=\"\",0,\"IPV4V6\",0,\"\",\"\",0,\"\",0,\"\"\r";
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, kIaApn, (ULONG)(sizeof(kIaApn) - 1u));
      sim->slot_switch_stage = 5u;
    }
    return;
  }
  if (sim->slot_switch_stage == 5u) {
    if (sim->slot_switch_ticks >= 35u) {
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+EGTYPE=4\r", 12u);
      sim->slot_switch_stage = 6u;
    }
    return;
  }
  if (sim->slot_switch_stage == 6u) {
    if (sim->slot_switch_ticks >= 35u) {
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+ERAT=6,4\r", 12u);
      sim->slot_switch_stage = 7u;
    }
    return;
  }
  if (sim->slot_switch_stage == 7u) {
    if (sim->slot_switch_ticks >= 35u) {
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+CFUN=1\r", 10u);
      sim->slot_switch_stage = 8u;
    }
    return;
  }
  if (sim->slot_switch_stage == 8u) {
    if (sim->slot_switch_ticks >= 250u) {
      sim->slot_switch_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+EFUN=1\r", 10u);
      sim->slot_switch_stage = 9u;
    }
    return;
  }
  if (sim->slot_switch_stage == 9u) {
    if (sim->slot_switch_ticks >= 200u) {
      (void)SendAtLocked(Ctx, "AT+CGATT=1\r", 11u);
      sim->slot_switch_pending   = 0u;
      sim->slot_switch_stage     = 0u;
      sim->slot_switch_ticks     = 0u;
      sim->slot_switch_done_sent = 0u;
      /* Kick Phase B immediately to query CPIN/ICCID/CIMI/COPS/CEREG/CESQ on newly active SIM */
      Ctx->SimPollAttempts = 0u;
      Ctx->SimPollStep     = 0u;
      Ctx->SimPollTicks    = 80u;
    }
  }
}

/* Caller MUST hold Ctx->Lock. Drives async MBIM_CID_CONNECT Activate/Deactivate over Q5 AT. */
static VOID StepPdnConnectLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN *OutNotifyMbim, LONG *OutLinkChange) {
  MTK_GEN97MD_SIM_INFO *sim = &Ctx->Core.sim;
  char cmd[192];
  ULONG pos = 0u;
  uint32_t respLen = 0u;

  if (!sim->pdn_pending) return;

  if (sim->pdn_pending_cmd == MTK_MBIM_ACT_CMD_DEACTIVATE) {
    if (sim->pdn_at_stage == 1u) {
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->pdn_stage_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+CGACT=0,1\r", 13u);
      sim->pdn_at_stage = 2u;
      return;
    }
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->pdn_stage_ticks >= 300u) {
      uint32_t txn  = sim->pdn_pending_txn;
      uint32_t sess = sim->pdn_pending_sess;
      sim->pdn_pending      = 0u;
      sim->pdn_at_stage     = 0u;
      sim->session_active   = 0u;
      sim->pdn_eif_up       = 0u;
      sim->pdn_ipv4_valid   = 0u;
      sim->pdn_ipv6_valid   = 0u;
      sim->pdn_ipv4_dns_cnt = 0u;
      sim->pdn_ipv6_dns_cnt = 0u;
      if (Ctx->MbimIndScratch &&
          MtkMbimBuildConnectDone(&Ctx->Core, txn, sess, MTK_MBIM_STATUS_SUCCESS, 0u,
                                  Ctx->MbimIndScratch, 512u, &respLen) &&
          PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
        if (OutNotifyMbim) *OutNotifyMbim = TRUE;
      }
      if (OutLinkChange) *OutLinkChange = -1;
    }
    return;
  }

  /* Activate flow:
   *   1: AT+CGDCONT=1,"<pdp>","<apn>"
   *   2: wait OK -> AT+CGACT=1,1
   *   3: wait OK + (+EIF: <tid>, ifup) -> AT+EIF=<tid>,"ifst","up",<atype>
   *   4: wait OK -> AT+EPDN=1,"ifst",1
   *   5: wait OK -> AT+CGPADDR=1
   *   6: wait OK -> AT+CGCONTRDP (bare, no =1!)
   *   7: wait OK -> complete MBIM_CID_CONNECT + indicate IP_CONFIGURATION + link up */
  if (sim->pdn_at_stage == 1u) {
    const char *pdpType = "IPV4V6";
    if (sim->pdn_req_ip_type == MTK_MBIM_IP_TYPE_IPV4) pdpType = "IP";
    else if (sim->pdn_req_ip_type == MTK_MBIM_IP_TYPE_IPV6) pdpType = "IPV6";
    cmd[0] = 0; pos = 0u;
    AppendStrSafe(cmd, sizeof(cmd), &pos, "AT+CGDCONT=1,\"");
    AppendStrSafe(cmd, sizeof(cmd), &pos, pdpType);
    AppendStrSafe(cmd, sizeof(cmd), &pos, "\",\"");
    AppendStrSafe(cmd, sizeof(cmd), &pos, sim->pdn_apn);
    AppendStrSafe(cmd, sizeof(cmd), &pos, "\"\r");
    sim->pdn_at_ok = 0u;
    sim->pdn_at_err = 0u;
    sim->pdn_stage_ticks = 0u;
    (void)SendAtLocked(Ctx, cmd, pos);
    sim->pdn_at_stage = 2u;
    return;
  }

  if (sim->pdn_at_stage == 2u) {
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->pdn_stage_ticks >= 300u) {
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->pdn_eif_up = 0u;
      sim->pdn_stage_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+CGACT=1,1\r", 13u);
      sim->pdn_at_stage = 3u;
    }
    return;
  }

  if (sim->pdn_at_stage == 3u) {
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_err) {
      uint32_t txn  = sim->pdn_pending_txn;
      uint32_t sess = sim->pdn_pending_sess;
      sim->pdn_pending    = 0u;
      sim->pdn_at_stage   = 0u;
      sim->session_active = 0u;
      if (Ctx->MbimIndScratch &&
          MtkMbimBuildConnectDone(&Ctx->Core, txn, sess, MTK_MBIM_STATUS_FAILURE, sim->pdn_last_cme_err,
                                  Ctx->MbimIndScratch, 512u, &respLen) &&
          PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
        if (OutNotifyMbim) *OutNotifyMbim = TRUE;
      }
      if (OutLinkChange) *OutLinkChange = -1;
      return;
    }
    if ((sim->pdn_at_ok && sim->pdn_eif_up) ||
        (sim->pdn_at_ok && sim->pdn_stage_ticks >= 150u) ||
        sim->pdn_stage_ticks >= 1200u) {
      uint32_t tid   = sim->pdn_trans_intf_id ? sim->pdn_trans_intf_id : 100u;
      uint32_t atype = (sim->pdn_addr_type >= 1u && sim->pdn_addr_type <= 3u) ? sim->pdn_addr_type : 3u;
      sim->pdn_trans_intf_id = tid;
      sim->pdn_netif_id      = tid % 100u;
      cmd[0] = 0; pos = 0u;
      AppendStrSafe(cmd, sizeof(cmd), &pos, "AT+EIF=");
      AppendU32Safe(cmd, sizeof(cmd), &pos, tid);
      AppendStrSafe(cmd, sizeof(cmd), &pos, ",\"ifst\",\"up\",");
      AppendU32Safe(cmd, sizeof(cmd), &pos, atype);
      AppendStrSafe(cmd, sizeof(cmd), &pos, "\r");
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->pdn_stage_ticks = 0u;
      (void)SendAtLocked(Ctx, cmd, pos);
      sim->pdn_at_stage = 4u;
    }
    return;
  }

  if (sim->pdn_at_stage == 4u) {
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->pdn_stage_ticks >= 200u) {
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->pdn_stage_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+EPDN=1,\"ifst\",1\r", 19u);
      sim->pdn_at_stage = 5u;
    }
    return;
  }

  if (sim->pdn_at_stage == 5u) {
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->pdn_stage_ticks >= 200u) {
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->pdn_stage_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+CGPADDR=1\r", 13u);
      sim->pdn_at_stage = 6u;
    }
    return;
  }

  if (sim->pdn_at_stage == 6u) {
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->pdn_stage_ticks >= 200u) {
      sim->pdn_at_ok = 0u;
      sim->pdn_at_err = 0u;
      sim->pdn_stage_ticks = 0u;
      (void)SendAtLocked(Ctx, "AT+CGCONTRDP\r", 13u);
      sim->pdn_at_stage = 7u;
    }
    return;
  }

  if (sim->pdn_at_stage == 7u) {
    sim->pdn_stage_ticks++;
    if (sim->pdn_at_ok || sim->pdn_at_err || sim->pdn_stage_ticks >= 200u) {
      uint32_t txn  = sim->pdn_pending_txn;
      uint32_t sess = sim->pdn_pending_sess;
      sim->pdn_pending  = 0u;
      sim->pdn_at_stage = 0u;
      if (sim->pdn_ipv4_valid || sim->pdn_ipv6_valid) {
        sim->session_active = 1u;
        sim->packet_state   = 2u;
        if (sim->pdn_ipv4_valid && sim->pdn_ipv6_valid) {
          sim->pdn_ip_type = MTK_MBIM_IP_TYPE_IPV4V6;
        } else if (sim->pdn_ipv4_valid) {
          sim->pdn_ip_type = MTK_MBIM_IP_TYPE_IPV4;
        } else {
          sim->pdn_ip_type = MTK_MBIM_IP_TYPE_IPV6;
        }
        if (Ctx->MbimIndScratch) {
          if (MtkMbimBuildConnectDone(&Ctx->Core, txn, sess, MTK_MBIM_STATUS_SUCCESS, 0u,
                                      Ctx->MbimIndScratch, 512u, &respLen) &&
              PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
            if (OutNotifyMbim) *OutNotifyMbim = TRUE;
          }
          if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_IP_CONFIGURATION,
                                   Ctx->MbimIndScratch, 512u, &respLen) &&
              PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
            if (OutNotifyMbim) *OutNotifyMbim = TRUE;
          }
        }
        if (OutLinkChange) *OutLinkChange = 1;
      } else {
        sim->session_active = 0u;
        if (Ctx->MbimIndScratch &&
            MtkMbimBuildConnectDone(&Ctx->Core, txn, sess, MTK_MBIM_STATUS_FAILURE, sim->pdn_last_cme_err,
                                    Ctx->MbimIndScratch, 512u, &respLen) &&
            PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, respLen)) {
          if (OutNotifyMbim) *OutNotifyMbim = TRUE;
        }
        if (OutLinkChange) *OutLinkChange = -1;
      }
    }
  }
}

static VOID StepPacedAtInitLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN *OutNotifyMbim, LONG *OutLinkChange) {
  /* Proven zero-crash MT6789 Gen97 single-channel (ttyC0) AOSP-aligned boot & RF power-on flow:
   * 1. Pre-+EIND:128: AT, ATE0, AT+CMEE=1, AT+EBOOT=1.
   * 2. Gate on +EIND: 128 (md_boot_ready, up to 35s wait) + 3.0s settle.
   * 3. Post-+EIND:128: IMEI, registration + AOSP real-time signal URCs (+ECSQ=1, +EONS=1,
   *    +PSBEARER=1, +EIAREG=1, +ECCAUSE=1), IMS-off (+EIMSCFG=0,0,0,0,0,0), data allow
   *    (+EDALLOW=1), carrier-agnostic 3GPP empty Initial Attach APN (+CGDCONT=1 + +EIAAPN="")
   *    and LTE-preferred multi-RAT (+EGTYPE=4, +ERAT=6,4) BEFORE AT+CFUN=1 (wait 3.0s) ->
   *    AT+EFUN=1 (wait 3.0s) -> USIM queries + AT+CGATT=1 + net queries. */
  static const char *kInitCmds[] = {
    /* Steps 0..3: pre-+EIND:128 safe handshake */
    "AT\r", "ATE0\r", "AT+CMEE=1\r", "AT+EBOOT=1\r",
    /* --- Step 4 GATE: wait for +EIND: 128 (md_boot_ready) + 3.0s settle --- */
    "AT+EGMR=0,7\r", "AT+ESIMMAP?\r", "AT+CEREG=3\r", "AT+CREG=2\r", "AT+EGREG=3,1\r",
    "AT+EREGINFO=1\r", "AT+PSBEARER=1\r", "AT+ECSQ=1\r", "AT+EONS=1\r",
    "AT+EIAREG=1\r", "AT+ECCAUSE=1\r", "AT+COPS=3,0\r", "AT+CEMODE=2\r",
    "AT+EIMSCFG=0,0,0,0,0,0\r", "AT+EDALLOW=1\r",
    "AT+CGDCONT=1,\"IPV4V6\",\"\"\r",
    "AT+EIAAPN=\"\",0,\"IPV4V6\",0,\"\",\"\",0,\"\",0,\"\"\r",
    "AT+EGTYPE=4\r",
    "AT+ERAT=6,4\r",
    "AT+CFUN=1\r",
    /* Step 24 waits 3.0s after AT+CFUN=1 (step 23) */
    "AT+EFUN=1\r",
    /* Step 25 waits 3.0s after AT+EFUN=1 (step 24) for RF PA + USIM init */
    "AT+CPIN?\r", "AT+ICCID\r", "AT+CIMI\r",
    "AT+EGTYPE=4\r", "AT+CGATT=1\r",
    "AT+EFUN?\r", "AT+CFUN?\r", "AT+COPS?\r", "AT+CEREG?\r", "AT+CGATT?\r",
    "AT+CESQ\r", "AT+CSQ\r"
  };
  static const char *kSimPollCmds[] = {
    "AT+EGMR=0,7\r", "AT+CPIN?\r", "AT+ICCID\r", "AT+CIMI\r", "AT+EFUN?\r"
  };
  static const char *kNetPollCmds[] = {
    "AT+COPS?\r", "AT+CEREG?\r", "AT+CGATT?\r", "AT+CESQ\r", "AT+CSQ\r"
  };
  const ULONG initCount = (ULONG)(sizeof(kInitCmds) / sizeof(kInitCmds[0]));
  const ULONG simPollCount = (ULONG)(sizeof(kSimPollCmds) / sizeof(kSimPollCmds[0]));
  const ULONG netPollCount = (ULONG)(sizeof(kNetPollCmds) / sizeof(kNetPollCmds[0]));

  if (!Ctx->Core.hs2_received || Ctx->Core.fsm_state != MTK_GEN97MD_STATE_READY ||
      Ctx->Core.last_error != 0u) {
    return;
  }

  /* Phase A: Paced initial AT sequence */
  if (Ctx->InitAtStep < initCount) {
    ULONG waitTicks;
    Ctx->InitAtTicks++;
    if (Ctx->InitAtStep == 4u) {
      /* Wait for +EIND: 128 (full MD1 boot ready), up to 35s fallback,
       * plus 3.0s settle once md_boot_ready is observed. */
      if (!Ctx->Core.sim.md_boot_ready) {
        if (Ctx->InitAtTicks < 3500u) return;
        waitTicks = 3500u;
      } else {
        waitTicks = 300u;
      }
    } else if (Ctx->InitAtStep == 0u) {
      waitTicks = 50u;
    } else if (Ctx->InitAtStep == 24u || Ctx->InitAtStep == 25u) {
      /* 3.0s settle after AT+CFUN=1 (step 23) and AT+EFUN=1 (step 24) */
      waitTicks = 300u;
    } else {
      waitTicks = 35u;
    }
    if (Ctx->InitAtTicks >= waitTicks) {
      const char *cmd = kInitCmds[Ctx->InitAtStep++];
      ULONG len = 0u;
      Ctx->InitAtTicks = 0u;
      while (cmd[len]) ++len;
      (void)SendAtLocked(Ctx, cmd, len);
    }
    return;
  }

  /* Async Dual-SIM slot switch and PDN connect/disconnect take priority over background polls */
  if (Ctx->Core.sim.slot_switch_pending) {
    StepSlotSwitchLocked(Ctx, OutNotifyMbim, OutLinkChange);
    return;
  }

  if (Ctx->Core.sim.pdn_pending) {
    StepPdnConnectLocked(Ctx, OutNotifyMbim, OutLinkChange);
    return;
  }

  /* Pause Phase B polling while manual AT commands / PLMN scans are running */
  if (Ctx->ManualAtHoldTicks > 0u) {
    Ctx->ManualAtHoldTicks--;
    return;
  }

  /* Phase B: Bounded self-healing SIM & network poll (1s while waiting for SIM, 2s for net) */
  if (Ctx->SimPollAttempts < 24u &&
      (Ctx->Core.sim.ready_state != MTK_MBIM_READY_INITIALIZED ||
       Ctx->Core.sim.imei[0] == 0 ||
       Ctx->Core.sim.imsi[0] == 0 || Ctx->Core.sim.iccid[0] == 0 ||
       (Ctx->Core.sim.reg_state != MTK_MBIM_REG_HOME &&
        Ctx->Core.sim.reg_state != MTK_MBIM_REG_ROAMING) ||
       Ctx->Core.sim.rssi == 99u)) {
    ULONG pollPeriod = (Ctx->Core.sim.ready_state != MTK_MBIM_READY_INITIALIZED ||
                        Ctx->Core.sim.imei[0] == 0 || Ctx->Core.sim.imsi[0] == 0 ||
                        Ctx->Core.sim.iccid[0] == 0) ? 100u : 200u;
    Ctx->SimPollTicks++;
    if (Ctx->SimPollTicks >= pollPeriod) {
      const char *cmd = NULL;
      ULONG len = 0u;
      Ctx->SimPollTicks = 0u;
      if (Ctx->Core.sim.ready_state != MTK_MBIM_READY_INITIALIZED ||
          Ctx->Core.sim.imei[0] == 0 || Ctx->Core.sim.imsi[0] == 0 || Ctx->Core.sim.iccid[0] == 0) {
        if (Ctx->SimPollStep >= simPollCount) Ctx->SimPollStep = 0u;
        cmd = kSimPollCmds[Ctx->SimPollStep++];
        if (Ctx->SimPollStep >= simPollCount) {
          Ctx->SimPollStep = 0u;
          Ctx->SimPollAttempts++;
        }
      } else {
        if (Ctx->SimPollStep >= netPollCount) Ctx->SimPollStep = 0u;
        cmd = kNetPollCmds[Ctx->SimPollStep++];
        if (Ctx->SimPollStep >= netPollCount) {
          Ctx->SimPollStep = 0u;
          Ctx->SimPollAttempts++;
        }
      }
      if (cmd) {
        while (cmd[len]) ++len;
        (void)SendAtLocked(Ctx, cmd, len);
      }
    }
    return;
  }

  /* Phase C: Gentle 10s live signal refresh once registered so taskbar bars stay accurate */
  if (Ctx->Core.sim.ready_state == MTK_MBIM_READY_INITIALIZED &&
      (Ctx->Core.sim.reg_state == MTK_MBIM_REG_HOME ||
       Ctx->Core.sim.reg_state == MTK_MBIM_REG_ROAMING)) {
    Ctx->SignalRefreshTicks++;
    if (Ctx->SignalRefreshTicks >= 1000u) {
      Ctx->SignalRefreshTicks = 0u;
      (void)SendAtLocked(Ctx, "AT+CESQ\r", 8u);
    }
  }
}

static VOID IngestAtBytesLocked(PMTK_GEN97MD_DEVICE_CTX Ctx, const uint8_t *Data, uint32_t Len,
                                BOOLEAN *OutNotifyMbim) {
  uint32_t i;
  for (i = 0u; i < Len; ++i) {
    CHAR c = (CHAR)Data[i];
    if (Ctx->AtRxLen + 1u >= MTK_GEN97MD_AT_RX_BUF_SZ) {
      ULONG drop = MTK_GEN97MD_AT_RX_BUF_SZ / 2u;
      ULONG keep = (Ctx->AtRxLen > drop) ? (Ctx->AtRxLen - drop) : 0u;
      if (keep > 0u) RtlMoveMemory(Ctx->AtRxBuf, Ctx->AtRxBuf + drop, keep);
      Ctx->AtRxLen = keep;
      Ctx->AtRxBuf[Ctx->AtRxLen] = 0;
    }
    Ctx->AtRxBuf[Ctx->AtRxLen++] = c;
    Ctx->AtRxBuf[Ctx->AtRxLen] = 0;
    if (c == '\n' || c == '\r') {
      if (Ctx->AtLineLen > 0u) {
        uint32_t prevReady = Ctx->Core.sim.ready_state;
        uint32_t prevReg   = Ctx->Core.sim.reg_state;
        uint32_t prevRssi  = Ctx->Core.sim.rssi;
        uint32_t prevSwRad = Ctx->Core.sim.sw_radio_on;
        uint32_t prevClass = Ctx->Core.sim.data_class;
        uint32_t prevPkt   = Ctx->Core.sim.packet_state;
        uint32_t prevS0    = MtkMbimGetSlotState(&Ctx->Core, 0u);
        uint32_t prevS1    = MtkMbimGetSlotState(&Ctx->Core, 1u);
        char     prevImsi0 = Ctx->Core.sim.imsi[0];
        char     prevIcc0  = Ctx->Core.sim.iccid[0];
        char     prevProv0 = Ctx->Core.sim.provider_name[0];
        Ctx->AtLineAcc[Ctx->AtLineLen] = 0;
        (void)MtkGen97ModemParseAtLine(&Ctx->Core, Ctx->AtLineAcc);
        Ctx->AtLineLen = 0u;

        if (Ctx->Core.mbim_open && Ctx->MbimIndScratch) {
          uint32_t indLen = 0u;
          uint32_t curS0 = MtkMbimGetSlotState(&Ctx->Core, 0u);
          uint32_t curS1 = MtkMbimGetSlotState(&Ctx->Core, 1u);
          if (curS0 != prevS0) {
            /* Per Microsoft MBIMEx Multi-SIM rule: slot state change precedes SUBSCRIBER_READY_STATUS */
            if (MtkMbimBuildSlotInfoIndicate(&Ctx->Core, 0u,
                                             Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
          if (curS1 != prevS1) {
            if (MtkMbimBuildSlotInfoIndicate(&Ctx->Core, 1u,
                                             Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
          if (Ctx->Core.sim.sw_radio_on != prevSwRad) {
            if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_RADIO_STATE,
                                     Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
          if (Ctx->Core.sim.ready_state != prevReady ||
              (Ctx->Core.sim.ready_state == MTK_MBIM_READY_INITIALIZED &&
               (Ctx->Core.sim.imsi[0] != prevImsi0 || Ctx->Core.sim.iccid[0] != prevIcc0))) {
            if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_SUBSCRIBER_READY_STATUS,
                                     Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
          if (Ctx->Core.sim.reg_state != prevReg ||
              Ctx->Core.sim.data_class != prevClass ||
              Ctx->Core.sim.provider_name[0] != prevProv0) {
            if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_REGISTER_STATE,
                                     Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
          if (Ctx->Core.sim.packet_state != prevPkt || Ctx->Core.sim.data_class != prevClass) {
            if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_PACKET_SERVICE,
                                     Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
          if (Ctx->Core.sim.rssi != prevRssi) {
            if (MtkMbimBuildIndicate(&Ctx->Core, MTK_MBIM_CID_SIGNAL_STATE,
                                     Ctx->MbimIndScratch, 512u, &indLen) &&
                PushMbimResponseLocked(Ctx, Ctx->MbimIndScratch, indLen)) {
              if (OutNotifyMbim) *OutNotifyMbim = TRUE;
            }
          }
        }
      }
    } else if (Ctx->AtLineLen + 1u < sizeof(Ctx->AtLineAcc)) {
      Ctx->AtLineAcc[Ctx->AtLineLen++] = c;
    }
  }
}

/* ==================== CCIF0 Event Drain (SRAM + Q0/Q1/Q4/Q5) ==================== */

static VOID DrainDpmaifAndNotifyRx(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN UnmaskIrqs);

static VOID ProcessCcifEvents(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN IsPollTick) {
  uint32_t rch;
  BOOLEAN notifyMbim = FALSE;
  LONG linkChange = 0;
  if (!Ctx || !Ctx->Running || !Ctx->MmioVa[0]) return;
  rch = (uint32_t)InterlockedExchange(&Ctx->PendingRch, 0) | MtkCcifAckRx(&Ctx->Ops);

  if (rch != 0u) {
    WdfSpinLockAcquire(Ctx->Lock);
    Ctx->Core.last_rch_seen |= rch;
    if ((rch & ((1u << MTK_GEN97MD_CCIF_D2H_EXCEPTION_INIT) |
                (1u << MTK_GEN97MD_CCIF_D2H_EXCEPTION_INIT_DONE) |
                (1u << MTK_GEN97MD_CCIF_D2H_EXCEPTION_CLEARQ) |
                (1u << MTK_GEN97MD_CCIF_D2H_EXCEPTION_ALLQ_RST))) != 0u) {
      Ctx->Core.last_error = 0x2F0u | ((rch >> MTK_GEN97MD_CCIF_D2H_EXCEPTION_INIT) & 0x0Fu);
      if ((rch & (1u << MTK_GEN97MD_CCIF_D2H_EXCEPTION_INIT)) != 0u) {
        (void)MtkCcifNotifyMd(&Ctx->Ops, MTK_GEN97MD_CCIF_H2D_EXCEPTION_ACK);
      }
      if ((rch & (1u << MTK_GEN97MD_CCIF_D2H_EXCEPTION_CLEARQ)) != 0u) {
        (void)MtkCcifNotifyMd(&Ctx->Ops, MTK_GEN97MD_CCIF_H2D_EXCEPTION_CLEARQ);
      }
    }
    WdfSpinLockRelease(Ctx->Lock);
  }

  /* 1. D2H_SRAM (ch 15): HS1 handshake -> populate SMEM_USER_RAW_RUNTIME -> H2D_SRAM (+0x1F0/+0x200) */
  if ((rch & (1u << MTK_GEN97MD_CCIF_D2H_SRAM)) != 0u) {
    UCHAR sramRx[MTK_GEN97MD_CCIF_SRAM_SIZE];
    UCHAR sramTx[MTK_GEN97MD_CCIF_SRAM_SIZE];
    uint32_t txLen = 0u, trngSeed = 0u;
    uint64_t unixSec = 1764800000ULL;
    LARGE_INTEGER sysTime, perfCnt;
    MTK_GEN97MD_SMC_RES rndRes;

    MtkCcifReadSram(&Ctx->Ops, sramRx, sizeof(sramRx));

    perfCnt = KeQueryPerformanceCounter(NULL);
    trngSeed = (uint32_t)perfCnt.LowPart ^ 0x53414E49u;
    RtlZeroMemory(&rndRes, sizeof(rndRes));
    if (Ctx->Ops.smc_call &&
        Ctx->Ops.smc_call(Ctx->Ops.ctx, MTK_GEN97MD_MTK_SIP_KERNEL_GET_RND, 0x74726E67u, 0u, 0u, &rndRes) &&
        rndRes.a0 != 0ULL) {
      trngSeed = (uint32_t)rndRes.a0;
    }
    KeQuerySystemTimePrecise(&sysTime);
    if (sysTime.QuadPart > 116444736000000000LL) {
      unixSec = (uint64_t)((sysTime.QuadPart - 116444736000000000LL) / 10000000LL);
    }

    WdfSpinLockAcquire(Ctx->Lock);
    /* Match md_cd_send_runtime_data_v2: initialize SMEM_USER_RAW_MDSS_DBG guards before HS1 reply */
    if (Ctx->MdssDbgVa && Ctx->MdssDbgLen >= 0xB0u) {
      RtlZeroMemory(Ctx->MdssDbgVa, 0xB0u);
      *(volatile uint64_t *)(Ctx->MdssDbgVa + 0x00u) = 0x4444444444444444ULL;
      *(volatile uint64_t *)(Ctx->MdssDbgVa + 0xA8u) = 0x4444444444444444ULL;
    }
    (void)MtkGen97ModemProcessHs1Ex(
        &Ctx->Ops, &Ctx->Core,
        Ctx->TagSnapshot, Ctx->TagMemLen,
        Ctx->RuntimeVa,
        (Ctx->RuntimeLen >= MTK_CCCI_SMEM_SIZE_RUNTIME_AP) ? MTK_CCCI_SMEM_SIZE_RUNTIME_AP : 0u,
        trngSeed, unixSec,
        sramRx, sizeof(sramRx),
        sramTx, sizeof(sramTx), &txLen);
    WdfSpinLockRelease(Ctx->Lock);
  }

  if (!Ctx->RingsReady || !Ctx->RingRxScratch || !Ctx->RingTxScratch) return;

  WdfSpinLockAcquire(Ctx->Lock);

  /* 2. Q0 (Control / HS2) - drain on IRQ OR whenever ring has unread data */
  if (Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q0] &&
      ((rch & (1u << MTK_GEN97MD_CCIF_CH_RING_Q0)) != 0u ||
       MtkCcciRingReadable(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q0], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q0]) > 0u)) {
    uint32_t got = 0u, guard = 0u;
    while (guard++ < 16u &&
           MtkCcciRingRead(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q0], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q0],
                           Ctx->RingRxScratch, MTK_GEN97MD_RING_SCRATCH_SZ, &got) == 1) {
      if (got >= sizeof(MTK_CCCI_HEADER)) {
        MTK_CCCI_HEADER ch;
        RtlCopyMemory(&ch, Ctx->RingRxScratch, sizeof(ch));
        (void)MtkGen97ModemProcessControlMsg(&Ctx->Core, &ch);
      }
    }
  }

  /* 3. Q1 (Multiplexed: CH_RPC_RX=32 -> in-kernel CCCI_RPC; other channels like ch 34 ccci_ipc drained safely) */
  if (Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q1] &&
      ((rch & (1u << MTK_GEN97MD_CCIF_CH_RING_Q1)) != 0u ||
       MtkCcciRingReadable(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q1], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q1]) > 0u)) {
    uint32_t got = 0u, respLen = 0u, guard = 0u;
    while (guard++ < 32u &&
           MtkCcciRingRead(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q1], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q1],
                           Ctx->RingRxScratch, MTK_GEN97MD_RING_SCRATCH_SZ, &got) == 1) {
      if (got >= sizeof(MTK_CCCI_HEADER)) {
        MTK_CCCI_HEADER q1h;
        RtlCopyMemory(&q1h, Ctx->RingRxScratch, sizeof(q1h));
        if ((q1h.channel & 0xFFFFu) == MTK_CCCI_CH_RPC_RX) {
          if (MtkGen97ModemHandleRpcPacket(&Ctx->Ops, &Ctx->Core, Ctx->RingRxScratch, got,
                                           Ctx->RingTxScratch, MTK_GEN97MD_RING_SCRATCH_SZ, &respLen) &&
              respLen > 0u) {
            (void)WriteCcciRingLocked(Ctx, MTK_GEN97MD_CCIF_CH_RING_Q1, Ctx->RingTxScratch, respLen);
          }
        }
      }
    }
  }

  /* 4. Q4 (CCCI_FS ch=14 -> enqueue for safe user-mode mtkfsd.exe) */
  if (Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q4] && Ctx->FsFifo &&
      ((rch & (1u << MTK_GEN97MD_CCIF_CH_RING_Q4)) != 0u ||
       MtkCcciRingReadable(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q4], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q4]) > 0u)) {
    uint32_t got = 0u, guard = 0u;
    while (guard++ < 8u &&
           MtkCcciRingRead(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q4], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q4],
                           Ctx->RingRxScratch, MTK_GEN97MD_FS_MAX_PKT_BYTES, &got) == 1) {
      MTK_CCCI_HEADER fsh;
      if (got < sizeof(MTK_CCCI_HEADER)) continue;
      RtlCopyMemory(&fsh, Ctx->RingRxScratch, sizeof(fsh));
      if ((fsh.channel & 0xFFFFu) != MTK_CCCI_CH_FS_RX) continue;
      ULONG nextTail = (Ctx->FsTail + 1u) % MTK_GEN97MD_FS_QUEUE_SLOTS;
      Ctx->Core.fs_rx_count++;
      if (got >= 20u) {
        Ctx->Core.last_fs_op =
            (uint32_t)Ctx->RingRxScratch[16] |
            ((uint32_t)Ctx->RingRxScratch[17] << 8) |
            ((uint32_t)Ctx->RingRxScratch[18] << 16) |
            ((uint32_t)Ctx->RingRxScratch[19] << 24);
      }
      if (nextTail != Ctx->FsHead && got <= MTK_GEN97MD_FS_MAX_PKT_BYTES) {
        Ctx->FsFifo[Ctx->FsTail].Len = got;
        RtlCopyMemory(Ctx->FsFifo[Ctx->FsTail].Data, Ctx->RingRxScratch, got);
        Ctx->FsTail = nextTail;
      }
    }
  }

  /* 5. Q5 (AT ttyC0 RX ch=10 -> live 3GPP parser + unsolicited MBIM_INDICATE_STATUS_MSG) */
  if (Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q5] &&
      ((rch & (1u << MTK_GEN97MD_CCIF_CH_RING_Q5)) != 0u ||
       MtkCcciRingReadable(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q5], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q5]) > 0u)) {
    uint32_t got = 0u, guard = 0u;
    uint32_t prevClass = Ctx->Core.sim.data_class;
    while (guard++ < 16u &&
           MtkCcciRingRead(Ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q5], Ctx->CcifQSize[MTK_GEN97MD_CCIF_CH_RING_Q5],
                           Ctx->RingRxScratch, MTK_GEN97MD_RING_SCRATCH_SZ, &got) == 1) {
      if (got > sizeof(MTK_CCCI_HEADER)) {
        MTK_CCCI_HEADER ath;
        RtlCopyMemory(&ath, Ctx->RingRxScratch, sizeof(ath));
        if ((ath.channel & 0xFFFFu) == MTK_CCCI_CH_UART2_RX) {
          IngestAtBytesLocked(Ctx, Ctx->RingRxScratch + sizeof(MTK_CCCI_HEADER),
                              got - (uint32_t)sizeof(MTK_CCCI_HEADER), &notifyMbim);
        }
      }
    }
    if (Ctx->Core.sim.session_active && Ctx->Core.sim.data_class != prevClass && linkChange == 0) {
      linkChange = 1;
    }
  }

  /* 5b. Drain auxiliary queues (Q2 ttyC1/5, Q3 c2k, Q6 IMS, Q8 extra) so MD1 TX rings never stall full */
  {
    static const uint32_t kAuxQs[4] = {
      MTK_GEN97MD_CCIF_CH_RING_Q2, MTK_GEN97MD_CCIF_CH_RING_Q3,
      MTK_GEN97MD_CCIF_CH_RING_Q6, MTK_GEN97MD_CCIF_CH_RING_Q8
    };
    uint32_t qi;
    for (qi = 0u; qi < 4u; ++qi) {
      uint32_t q = kAuxQs[qi];
      if (Ctx->CcifQPtr[q] &&
          ((rch & (1u << q)) != 0u || MtkCcciRingReadable(Ctx->CcifQPtr[q], Ctx->CcifQSize[q]) > 0u)) {
        uint32_t got = 0u, guard = 0u;
        while (guard++ < 16u &&
               MtkCcciRingRead(Ctx->CcifQPtr[q], Ctx->CcifQSize[q],
                               Ctx->RingRxScratch, MTK_GEN97MD_RING_SCRATCH_SZ, &got) == 1) {
          /* Drained safely */
        }
      }
    }
  }

  /* 6. Paced AT init, async slot switch/PDN connect, live tray GPIO poll, and USIM polling */
  if (IsPollTick) {
    Ctx->GpioPollTicks++;
    if (Ctx->GpioPollTicks >= 50u) {
      Ctx->GpioPollTicks = 0u;
      RefreshSimTrayGpiosLocked(Ctx, &notifyMbim);
    }
    StepPacedAtInitLocked(Ctx, &notifyMbim, &linkChange);
  }

  WdfSpinLockRelease(Ctx->Lock);

  if (linkChange > 0) {
    UpdateAdapterLinkState(Ctx, TRUE);
  } else if (linkChange < 0) {
    UpdateAdapterLinkState(Ctx, FALSE);
  }

  if (notifyMbim && Ctx->Device) {
    MbbDeviceResponseAvailable(Ctx->Device);
  }

  /* Reclaim SMEM ID 42 UL TX descriptors promptly on CCIF ch 23 (dpmaif_smem_tx_irq_func) */
  if ((rch & (1u << MTK_GEN97MD_CCIF_D2H_DPMAIF_SMEM_TX)) != 0u && Ctx->DpmaifReady) {
    DrainDpmaifAndNotifyRx(Ctx, FALSE);
  }
}

static BOOLEAN NTAPI EvtModemIsr(WDFINTERRUPT Interrupt, ULONG MessageID) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(WdfInterruptGetDevice(Interrupt));
  uint32_t rch;
  UNREFERENCED_PARAMETER(MessageID);
  if (!ctx || !ctx->MmioVa[0]) return FALSE;
  /* Level-triggered GICv3 AP_CCIF0 IRQ (INTID 258/259): MUST ack AP_CCIF0_ACK
   * at DIRQL before returning TRUE, otherwise GICv3 re-asserts infinitely and
   * triggers DPC_WATCHDOG_VIOLATION (0x133)! */
  rch = MtkCcifAckRx(&ctx->Ops);
  if (rch == 0u) return FALSE;
  InterlockedOr(&ctx->PendingRch, (LONG)rch);
  InterlockedIncrement(&ctx->IrqCount);
  WdfInterruptQueueDpcForIsr(Interrupt);
  return TRUE;
}

static VOID KickModemFastPoll(PMTK_GEN97MD_DEVICE_CTX Ctx) {
  if (!Ctx || !Ctx->Running) return;
  Ctx->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
  if (InterlockedExchange(&Ctx->InIdlePoll, 0) != 0) {
    if (Ctx->IdlePollTimer) (VOID)WdfTimerStop(Ctx->IdlePollTimer, FALSE);
    if (Ctx->PollTimer) WdfTimerStart(Ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));
  }
}

static VOID NTAPI EvtModemDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx((WDFDEVICE)AssociatedObject);
  UNREFERENCED_PARAMETER(Interrupt);
  KickModemFastPoll(ctx);
  ProcessCcifEvents(ctx, FALSE);
}

static BOOLEAN NTAPI EvtWdtIsr(WDFINTERRUPT Interrupt, ULONG MessageID) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(WdfInterruptGetDevice(Interrupt));
  UNREFERENCED_PARAMETER(MessageID);
  if (ctx) InterlockedIncrement(&ctx->WdtIrqCount);
  return TRUE;
}

static int DpmaifSwRxEmitCb(void *UserCtx, uint8_t NetifId, const uint8_t *Pkt, uint32_t PktLen) {
  PMTK_GEN97MD_DEVICE_CTX ctx = (PMTK_GEN97MD_DEVICE_CTX)UserCtx;
  ULONG nextTail;
  if (!ctx || !ctx->DpmaifSwRxSlots || !Pkt || PktLen == 0u || PktLen > MTK_DPMAIF_RX_BUF_STRIDE) {
    return 0;
  }
  /* Discard unsolicited pre-link DL packets cleanly while media is disconnected
   * (MtkDpmaifRxDrain still refills hardware PIT/BAT credits so DPMAIF never stalls). */
  if (InterlockedCompareExchange(&ctx->LinkConnected, 0, 0) == 0) {
    return 0;
  }
  nextTail = (ctx->SwRxTail + 1u) % MTK_DPMAIF_SW_RX_SLOTS;
  if (nextTail == ctx->SwRxHead) {
    ctx->SwRxDrops++;
    return 0;
  }
  ctx->DpmaifSwRxSlots[ctx->SwRxTail].Len     = PktLen;
  ctx->DpmaifSwRxSlots[ctx->SwRxTail].NetifId = NetifId;
  RtlCopyMemory(ctx->DpmaifSwRxSlots[ctx->SwRxTail].Data, Pkt, PktLen);
  ctx->SwRxTail = nextTail;
  return 1;
}

static VOID DrainDpmaifAndNotifyRx(PMTK_GEN97MD_DEVICE_CTX Ctx, BOOLEAN UnmaskIrqs) {
  NETPACKETQUEUE notifyRxQ = NULL;
  if (!Ctx || !Ctx->Running || !Ctx->DpmaifReady || !Ctx->DpmaifLock) return;

  WdfSpinLockAcquire(Ctx->DpmaifLock);
  if (Ctx->DpmaifReady) {
    uint32_t prevPit = Ctx->DpmaifRing.rx_pit_seen;
    uint32_t freedUl = MtkDpmaifTxReclaim(&Ctx->Ops, &Ctx->DpmaifRing);
    (void)MtkDpmaifRxDrain(&Ctx->Ops, &Ctx->DpmaifRing, MTK_DPMAIF_RX_DRAIN_BUDGET, DpmaifSwRxEmitCb, Ctx);
    if (Ctx->DpmaifRing.rx_pit_seen != prevPit || freedUl > 0u) {
      InterlockedExchange(&Ctx->DpmaifEmptyIrqStreak, 0);
    }
    if (InterlockedCompareExchange(&Ctx->LinkConnected, 0, 0) != 0 &&
        Ctx->SwRxHead != Ctx->SwRxTail && Ctx->Adapter) {
      PMTK_GEN97MD_ADAPTER_CTX actx = GetModemAdapterCtx(Ctx->Adapter);
      if (actx && actx->RxQueue && actx->RxQueueStarted && actx->RxNotifyEnabled) {
        notifyRxQ = actx->RxQueue;
        actx->RxNotifyEnabled = FALSE;
        WdfObjectReference(notifyRxQ);
      }
    }
    if (UnmaskIrqs && InterlockedCompareExchange(&Ctx->DpmaifIrqStormTripped, 0, 0) == 0) {
      MtkDpmaifUnmaskDlIrq(&Ctx->Ops);
      WinModemWrite32(Ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMCR0, MTK_DPMAIF_UL_INT_UNMASK_V1);
    }
  }
  WdfSpinLockRelease(Ctx->DpmaifLock);

  if (notifyRxQ) {
    NetRxQueueNotifyMoreReceivedPacketsAvailable(notifyRxQ);
    WdfObjectDereference(notifyRxQ);
  }
}

static BOOLEAN NTAPI EvtDpmaifIsr(WDFINTERRUPT Interrupt, ULONG MessageID) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(WdfInterruptGetDevice(Interrupt));
  uint32_t ulSta, ulMsk, dlSta, dlMsk, ulAct, dlAct, ipBusy;
  LONG streak;
  UNREFERENCED_PARAMETER(MessageID);
  if (!ctx || !ctx->MmioVa[5] || ctx->MmioLen[5] < MTK_DPMAIF_PD_AP_IP_BUSY_MASK + 4u) {
    return FALSE;
  }
  ulSta  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TISAR0);
  ulMsk  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMR0);
  dlSta  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RISAR0);
  dlMsk  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMR0);
  ipBusy = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_IP_BUSY);
  if (ipBusy != 0u) {
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_IP_BUSY, ipBusy);
  }
  ulAct = ulSta & ~ulMsk;
  dlAct = dlSta & ~dlMsk;
  if (ulAct == 0u && dlAct == 0u) {
    return FALSE;
  }
  /* Level-triggered GICv3 INTID 273: W1C-ack AND mask active bits at DIRQL
   * (including PD_DL_CON3 bit 0 per drv1_dpmaif_mask_dl_interrupt), then drain in DPC. */
  if (ulAct != 0u) {
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TISAR0, ulAct);
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMSR0, ulAct);
    InterlockedOr(&ctx->LastDpmaifTisr, (LONG)ulAct);
  }
  if (dlAct != 0u) {
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RISAR0, dlAct);
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMSR0, dlAct);
    if ((dlAct & 1u) != 0u) {
      uint32_t c3 = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
      WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, c3 | 1u);
    }
    InterlockedOr(&ctx->LastDpmaifRisr, (LONG)dlAct);
  }
  InterlockedIncrement(&ctx->DpmaifIrqCount);
  streak = InterlockedIncrement(&ctx->DpmaifEmptyIrqStreak);
  if (streak >= 2000) {
    /* Emergency storm circuit-breaker: keep DPMAIF IRQs masked and fall back to 10 ms poll timer */
    InterlockedExchange(&ctx->DpmaifIrqStormTripped, 1);
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMSR0, 0xFFFFFFFFu);
    WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMSR0, 0xFFFFFFFFu);
    if (ctx->MmioVa[4]) {
      uint32_t c3 = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
      WinModemWrite32(ctx, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, c3 | 1u);
    }
    return TRUE;
  }
  WdfInterruptQueueDpcForIsr(Interrupt);
  return TRUE;
}

static VOID NTAPI EvtDpmaifDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx((WDFDEVICE)AssociatedObject);
  UNREFERENCED_PARAMETER(Interrupt);
  KickModemFastPoll(ctx);
  DrainDpmaifAndNotifyRx(ctx, TRUE);
}

static PVOID AllocDma32(SIZE_T Bytes) {
  PHYSICAL_ADDRESS lo, hi, bnd;
  lo.QuadPart  = 0LL;
  hi.QuadPart  = 0xFFFFFFFFLL;
  bnd.QuadPart = 0LL;
  /* CRITICAL ARM64 FIX: Use MmWriteCombined (Normal Non-Cacheable = Linux dma_alloc_coherent),
   * NOT MmNonCached (Device-nGnRnE), so compiler-generated unaligned SIMD/ldp/stp packet copies
   * in MtkDpmaifTxEnqueue/MtkDpmaifRxDrain never trigger ARM64 alignment faults! */
  return MmAllocateContiguousMemorySpecifyCache(Bytes, lo, hi, bnd, MmWriteCombined);
}

static VOID FreeDpmaifRings(PMTK_GEN97MD_DEVICE_CTX Ctx) {
  if (!Ctx) return;
  if (Ctx->DpmaifPitVa)     { MmFreeContiguousMemory(Ctx->DpmaifPitVa);     Ctx->DpmaifPitVa     = NULL; }
  if (Ctx->DpmaifBatVa)     { MmFreeContiguousMemory(Ctx->DpmaifBatVa);     Ctx->DpmaifBatVa     = NULL; }
  if (Ctx->DpmaifFrgBatVa)  { MmFreeContiguousMemory(Ctx->DpmaifFrgBatVa);  Ctx->DpmaifFrgBatVa  = NULL; }
  if (Ctx->DpmaifBatPoolVa) { MmFreeContiguousMemory(Ctx->DpmaifBatPoolVa); Ctx->DpmaifBatPoolVa = NULL; }
  if (Ctx->DpmaifFrgPoolVa) { MmFreeContiguousMemory(Ctx->DpmaifFrgPoolVa); Ctx->DpmaifFrgPoolVa = NULL; }
  if (Ctx->DpmaifDrbVa)     { MmFreeContiguousMemory(Ctx->DpmaifDrbVa);     Ctx->DpmaifDrbVa     = NULL; }
  if (Ctx->DpmaifTxPoolVa)  { MmFreeContiguousMemory(Ctx->DpmaifTxPoolVa);  Ctx->DpmaifTxPoolVa  = NULL; }
  Ctx->DpmaifReady = 0u;
}

static BOOLEAN PrepareDpmaifRingsForStart(PMTK_GEN97MD_DEVICE_CTX Ctx, MTK_GEN97MD_DPMAIF_CFG *OutCfg) {
  ULONG i, q;
  uint64_t batPoolPa, frgPoolPa, drbBasePa;
  if (!Ctx || !OutCfg) return FALSE;
  RtlZeroMemory(OutCfg, sizeof(*OutCfg));

  if (!Ctx->DpmaifPitVa)     Ctx->DpmaifPitVa     = (PUCHAR)AllocDma32(MTK_DPMAIF_PIT_BYTES);
  if (!Ctx->DpmaifBatVa)     Ctx->DpmaifBatVa     = (PUCHAR)AllocDma32(MTK_DPMAIF_BAT_BYTES);
  if (!Ctx->DpmaifFrgBatVa)  Ctx->DpmaifFrgBatVa  = (PUCHAR)AllocDma32(MTK_DPMAIF_FRG_BAT_BYTES);
  if (!Ctx->DpmaifBatPoolVa) Ctx->DpmaifBatPoolVa = (PUCHAR)AllocDma32(MTK_DPMAIF_RX_POOL_BYTES);
  if (!Ctx->DpmaifFrgPoolVa) Ctx->DpmaifFrgPoolVa = (PUCHAR)AllocDma32(MTK_DPMAIF_FRG_POOL_BYTES);
  if (!Ctx->DpmaifDrbVa)     Ctx->DpmaifDrbVa     = (PUCHAR)AllocDma32(MTK_DPMAIF_UL_DRB_BYTES);
  if (!Ctx->DpmaifTxPoolVa)  Ctx->DpmaifTxPoolVa  = (PUCHAR)AllocDma32(MTK_DPMAIF_TX_POOL_BYTES);
  if (!Ctx->DpmaifPitVa || !Ctx->DpmaifBatVa || !Ctx->DpmaifFrgBatVa ||
      !Ctx->DpmaifBatPoolVa || !Ctx->DpmaifFrgPoolVa || !Ctx->DpmaifDrbVa ||
      !Ctx->DpmaifTxPoolVa) {
    FreeDpmaifRings(Ctx);
    return FALSE;
  }

  RtlZeroMemory(Ctx->DpmaifPitVa, MTK_DPMAIF_PIT_BYTES);
  RtlZeroMemory(Ctx->DpmaifBatVa, MTK_DPMAIF_BAT_BYTES);
  RtlZeroMemory(Ctx->DpmaifFrgBatVa, MTK_DPMAIF_FRG_BAT_BYTES);
  RtlZeroMemory(Ctx->DpmaifDrbVa, MTK_DPMAIF_UL_DRB_BYTES);

  batPoolPa = (uint64_t)MmGetPhysicalAddress(Ctx->DpmaifBatPoolVa).QuadPart;
  frgPoolPa = (uint64_t)MmGetPhysicalAddress(Ctx->DpmaifFrgPoolVa).QuadPart;
  drbBasePa = (uint64_t)MmGetPhysicalAddress(Ctx->DpmaifDrbVa).QuadPart;

  for (i = 0u; i < MTK_DPMAIF_BAT_CNT; ++i) {
    uint64_t p = batPoolPa + (uint64_t)i * MTK_DPMAIF_RX_BUF_STRIDE;
    *(volatile uint32_t *)(Ctx->DpmaifBatVa + i * 8u + 0u) = (uint32_t)(p & 0xFFFFFFFFu);
    *(volatile uint32_t *)(Ctx->DpmaifBatVa + i * 8u + 4u) = (uint32_t)((p >> 32) & 0xFFu);
  }
  for (i = 0u; i < MTK_DPMAIF_FRG_BAT_CNT; ++i) {
    uint64_t p = frgPoolPa + (uint64_t)i * MTK_DPMAIF_RX_BUF_STRIDE;
    *(volatile uint32_t *)(Ctx->DpmaifFrgBatVa + i * 8u + 0u) = (uint32_t)(p & 0xFFFFFFFFu);
    *(volatile uint32_t *)(Ctx->DpmaifFrgBatVa + i * 8u + 4u) = (uint32_t)((p >> 32) & 0xFFu);
  }
  KeMemoryBarrier();

  OutCfg->pit_pa      = (uint64_t)MmGetPhysicalAddress(Ctx->DpmaifPitVa).QuadPart;
  OutCfg->pit_cnt     = MTK_DPMAIF_PIT_CNT;
  OutCfg->bat_pa      = (uint64_t)MmGetPhysicalAddress(Ctx->DpmaifBatVa).QuadPart;
  OutCfg->bat_cnt     = MTK_DPMAIF_BAT_CNT;
  OutCfg->frg_bat_pa  = (uint64_t)MmGetPhysicalAddress(Ctx->DpmaifFrgBatVa).QuadPart;
  OutCfg->frg_bat_cnt = MTK_DPMAIF_FRG_BAT_CNT;
  OutCfg->ul_drb_cnt  = MTK_DPMAIF_UL_DRB_CNT;
  for (q = 0u; q < MTK_DPMAIF_UL_QUEUE_COUNT; ++q) {
    OutCfg->ul_drb_pa[q] = drbBasePa + (uint64_t)q * (MTK_DPMAIF_UL_DRB_CNT * 8u);
  }
  return TRUE;
}

/* GUID_CONSOLE_DISPLAY_STATE (0=OFF, 1=ON, 2=DIM). */
static const GUID gModemConsoleDisplayGuid = {
  0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};

static NTSTATUS NTAPI OnModemPowerSetting(
  _In_ LPCGUID SettingGuid,
  _In_reads_bytes_(ValueLength) PVOID Value,
  _In_ ULONG ValueLength,
  _Inout_opt_ PVOID Ctx)
{
  PMTK_GEN97MD_DEVICE_CTX ctx = (PMTK_GEN97MD_DEVICE_CTX)Ctx;
  ULONG val;
  LONG next;
  if (!ctx || !SettingGuid || !Value || ValueLength < sizeof(ULONG)) return STATUS_SUCCESS;
  val = *(const ULONG *)Value;
  if (RtlEqualMemory(SettingGuid, &gModemConsoleDisplayGuid, sizeof(GUID))) {
    next = (val == 0U) ? 1 : 0;
    if (InterlockedExchange(&ctx->DisplayOff, next) != next && next == 0 && ctx->Running && ctx->PollTimer) {
      InterlockedExchange(&ctx->InIdlePoll, 0);
      ctx->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
      if (ctx->IdlePollTimer) (VOID)WdfTimerStop(ctx->IdlePollTimer, FALSE);
      WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));
    }
  }
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtModemPollTimer(WDFTIMER Timer) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(WdfTimerGetParentObject(Timer));
  ULONGLONG nowMs;
  BOOLEAN busy = FALSE;
  if (!ctx || !ctx->Running) return;
  nowMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
  ctx->LastPollMs = nowMs;

  ProcessCcifEvents(ctx, TRUE);
  if (ctx->Running && ctx->DpmaifReady) {
    uint32_t pitWr = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_PIT_WR_IDX) & 0xFFFFu;
    if (pitWr != ctx->DpmaifRing.pit_rd_idx || ctx->SwRxHead != ctx->SwRxTail ||
        ctx->DpmaifRing.ul_drb_widx != ctx->DpmaifRing.ul_drb_ridx) {
      busy = TRUE;
      DrainDpmaifAndNotifyRx(ctx, FALSE);
    }
  }

  /* Keep 10 ms fast polling during MD1 handshake, paced AT init, Phase B SIM/network
   * registration, slot switch, PDN attach, manual AT, or active data bursts; back off
   * to coalesced 100 ms (Display ON) / 500 ms (Display OFF/LPE) once registered & idle. */
  if (!ctx->Core.hs1_received || !ctx->Core.hs2_received ||
      ctx->Core.sim.ready_state != MTK_MBIM_READY_INITIALIZED ||
      ctx->Core.sim.slot_switch_pending || ctx->Core.sim.pdn_pending ||
      ctx->ManualAtHoldTicks > 0u ||
      (ctx->SimPollAttempts < 24u &&
       (ctx->Core.sim.imei[0] == 0 || ctx->Core.sim.imsi[0] == 0 || ctx->Core.sim.iccid[0] == 0 ||
        (ctx->Core.sim.reg_state != MTK_MBIM_REG_HOME &&
         ctx->Core.sim.reg_state != MTK_MBIM_REG_ROAMING) ||
        ctx->Core.sim.rssi == 99u))) {
    busy = TRUE;
  }
  if (busy) {
    ctx->LastActivityMs = nowMs;
  }

  if (ctx->Running) {
    BOOLEAN lowPwr = (InterlockedCompareExchange(&ctx->DisplayOff, 0, 0) != 0) ? TRUE : FALSE;
    if (busy || (nowMs - ctx->LastActivityMs) < 2000ULL || !ctx->IdlePollTimer) {
      InterlockedExchange(&ctx->InIdlePoll, 0);
      if (ctx->IdlePollTimer) (VOID)WdfTimerStop(ctx->IdlePollTimer, FALSE);
      WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));
    } else if (lowPwr) {
      InterlockedExchange(&ctx->InIdlePoll, 1);
      if (ctx->PollTimer) (VOID)WdfTimerStop(ctx->PollTimer, FALSE);
      WdfTimerStart(ctx->IdlePollTimer, WDF_REL_TIMEOUT_IN_MS(500));
    } else {
      InterlockedExchange(&ctx->InIdlePoll, 1);
      if (ctx->PollTimer) (VOID)WdfTimerStop(ctx->PollTimer, FALSE);
      WdfTimerStart(ctx->IdlePollTimer, WDF_REL_TIMEOUT_IN_MS(100));
    }
  }
}

/* ==================== NetAdapterCx 2.3 DPMAIF v1 Data Queues ==================== */

static VOID NTAPI EvtTxQueueStart(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  InterlockedExchange(&qctx->QueueStarted, 1);
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    actx->TxQueue        = PacketQueue;
    actx->TxQueueStarted = TRUE;
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
}

static VOID NTAPI EvtTxQueueStop(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  InterlockedExchange(&qctx->QueueStarted, 0);
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    if (actx->TxQueue == PacketQueue) {
      actx->TxQueueStarted  = FALSE;
      actx->TxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
}

static VOID NTAPI EvtTxQueueCleanup(WDFOBJECT QueueObj) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx((NETPACKETQUEUE)QueueObj);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    if (actx->TxQueue == (NETPACKETQUEUE)QueueObj) {
      actx->TxQueueStarted  = FALSE;
      actx->TxNotifyEnabled = FALSE;
      actx->TxQueue         = NULL;
    }
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
}

static VOID NTAPI EvtRxQueueStart(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  InterlockedExchange(&qctx->QueueStarted, 1);
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    actx->RxQueue        = PacketQueue;
    actx->RxQueueStarted = TRUE;
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
}

static VOID NTAPI EvtRxQueueStop(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  InterlockedExchange(&qctx->QueueStarted, 0);
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    if (actx->RxQueue == PacketQueue) {
      actx->RxQueueStarted  = FALSE;
      actx->RxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
}

static VOID NTAPI EvtRxQueueCleanup(WDFOBJECT QueueObj) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx((NETPACKETQUEUE)QueueObj);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    if (actx->RxQueue == (NETPACKETQUEUE)QueueObj) {
      actx->RxQueueStarted  = FALSE;
      actx->RxNotifyEnabled = FALSE;
      actx->RxQueue         = NULL;
    }
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
}

static VOID NTAPI EvtTxQueueAdvance(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(GetModemAdapterCtx(qctx->Adapter)->Device);
  NET_RING *pr = NetRingCollectionGetPacketRing(qctx->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(qctx->Rings);
  BOOLEAN canTx;
  uint8_t netifId;
  uint32_t enqueued = 0u;

  if (pr->BeginIndex == pr->EndIndex) return;

  canTx = (ctx && ctx->Running && ctx->DpmaifReady && ctx->DpmaifLock && ctx->DpmaifTxAssembleBuf)
              ? TRUE : FALSE;
  if (!canTx) {
    while (pr->BeginIndex != pr->EndIndex) {
      NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
      if (!pkt->Ignore && pkt->FragmentCount > 0u) {
        fr->BeginIndex = NetRingAdvanceIndex(fr, fr->BeginIndex, pkt->FragmentCount);
      }
      pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
    }
    return;
  }

  netifId = (uint8_t)(ctx->Core.sim.pdn_netif_id & 0xFFu);
  WdfSpinLockAcquire(ctx->DpmaifLock);
  if (ctx->DpmaifReady) {
    (void)MtkDpmaifTxReclaim(&ctx->Ops, &ctx->DpmaifRing);
  }
  while (pr->BeginIndex != pr->EndIndex) {
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    if (!pkt->Ignore && pkt->FragmentCount > 0u) {
      if (ctx->DpmaifReady && qctx->VirtualAddressExtension.Enabled) {
        if (pkt->FragmentCount == 1u) {
          /* Single-fragment zero-extra-copy fast-path straight into SMEM ID 42 */
          UINT32 fIdx = pkt->FragmentIndex;
          NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fIdx);
          uint32_t flen = (uint32_t)frag->ValidLength;
          NET_FRAGMENT_VIRTUAL_ADDRESS *va = NetExtensionGetFragmentVirtualAddress(
              &qctx->VirtualAddressExtension, fIdx);
          if (va && va->VirtualAddress &&
              flen >= 20u &&
              frag->Offset <= frag->Capacity &&
              (UINT64)flen <= frag->Capacity - frag->Offset) {
            if (MtkDpmaifTxEnqueueNoKick(&ctx->Ops, &ctx->DpmaifRing, netifId,
                                         (const UCHAR *)va->VirtualAddress + frag->Offset, flen)) {
              enqueued++;
              if ((enqueued & 63u) == 0u) {
                MtkDpmaifTxKick(&ctx->Ops, &ctx->DpmaifRing);
              }
            }
          } else {
            ctx->DpmaifRing.tx_drops++;
          }
        } else {
          uint32_t totalLen = 0u, fi;
          UINT32 fIdx = pkt->FragmentIndex;
          BOOLEAN overflow = FALSE;
          for (fi = 0u; fi < pkt->FragmentCount; ++fi) {
            NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fIdx);
            uint32_t flen = (uint32_t)frag->ValidLength;
            if (flen > 0u) {
              if (frag->Offset <= frag->Capacity &&
                  (UINT64)flen <= frag->Capacity - frag->Offset &&
                  totalLen + flen <= MTK_DPMAIF_RX_BUF_STRIDE) {
                NET_FRAGMENT_VIRTUAL_ADDRESS *va = NetExtensionGetFragmentVirtualAddress(
                    &qctx->VirtualAddressExtension, fIdx);
                if (va && va->VirtualAddress) {
                  RtlCopyMemory(ctx->DpmaifTxAssembleBuf + totalLen,
                                (const UCHAR *)va->VirtualAddress + frag->Offset, flen);
                  totalLen += flen;
                } else {
                  overflow = TRUE;
                }
              } else {
                overflow = TRUE;
              }
            }
            fIdx = NetRingIncrementIndex(fr, fIdx);
          }
          if (!overflow && totalLen >= 20u) {
            if (MtkDpmaifTxEnqueueNoKick(&ctx->Ops, &ctx->DpmaifRing, netifId,
                                         ctx->DpmaifTxAssembleBuf, totalLen)) {
              enqueued++;
              if ((enqueued & 63u) == 0u) {
                MtkDpmaifTxKick(&ctx->Ops, &ctx->DpmaifRing);
              }
            }
          } else if (overflow) {
            ctx->DpmaifRing.tx_drops++;
          }
        }
      }
      fr->BeginIndex = NetRingAdvanceIndex(fr, fr->BeginIndex, pkt->FragmentCount);
    }
    pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
  }
  if (enqueued > 0u && ctx->DpmaifReady) {
    MtkDpmaifTxKick(&ctx->Ops, &ctx->DpmaifRing);
  }
  WdfSpinLockRelease(ctx->DpmaifLock);
  if (enqueued > 0u) {
    KickModemFastPoll(ctx);
  }
}

static VOID NTAPI EvtRxQueueAdvance(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  NET_RING *pr = NetRingCollectionGetPacketRing(qctx->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(qctx->Rings);

  if (!ctx || !ctx->Running || !ctx->DpmaifLock || !ctx->DpmaifSwRxSlots) return;

  WdfSpinLockAcquire(ctx->DpmaifLock);
  if (InterlockedCompareExchange(&ctx->LinkConnected, 0, 0) == 0) {
    ctx->SwRxHead = ctx->SwRxTail;
    WdfSpinLockRelease(ctx->DpmaifLock);
    return;
  }
  while (ctx->Running &&
         ctx->SwRxHead != ctx->SwRxTail &&
         pr->BeginIndex != pr->EndIndex &&
         fr->BeginIndex != fr->EndIndex) {
    MTK_DPMAIF_SW_RX_SLOT *slot = &ctx->DpmaifSwRxSlots[ctx->SwRxHead];
    UINT32 fi = fr->BeginIndex;
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
    NET_FRAGMENT_VIRTUAL_ADDRESS *va = qctx->VirtualAddressExtension.Enabled
        ? NetExtensionGetFragmentVirtualAddress(&qctx->VirtualAddressExtension, fi)
        : NULL;
    uint32_t len = slot->Len;

    if (va && va->VirtualAddress && frag->Offset <= frag->Capacity) {
      uint32_t outCap = (uint32_t)((frag->Capacity - frag->Offset > 0xFFFFFFFFULL)
                                   ? 0xFFFFFFFFu : (frag->Capacity - frag->Offset));
      uint8_t ver = (len >= 20u) ? (uint8_t)(slot->Data[0] & 0xF0u) : 0u;
      uint8_t ihl = (ver == 0x40u) ? (uint8_t)((slot->Data[0] & 0x0Fu) * 4u) : 0u;
      BOOLEAN validIp = ((ver == 0x40u && len >= 20u && len <= outCap && ihl >= 20u && ihl <= len) ||
                         (ver == 0x60u && len >= 40u && len <= outCap));
      if (validIp) {
        /* Preserve OS-supplied frag->Offset (never overwrite frag->Offset = 0 on SYSTEM_MANAGED RX) */
        RtlCopyMemory((UCHAR *)va->VirtualAddress + frag->Offset, slot->Data, len);
        frag->ValidLength = len;

        RtlZeroMemory(&pkt->Layout, sizeof(pkt->Layout));
        pkt->FragmentIndex             = fi;
        pkt->FragmentCount             = 1u;
        pkt->Ignore                    = 0u;
        pkt->Layout.Layer2Type         = NetPacketLayer2TypeNull;
        pkt->Layout.Layer2HeaderLength = 0u;
        /* CRITICAL NetAdapterCx invariant (ParseLayer3 / ParseIPv4 / ParseIPv6 FRE_ASSERT):
         * Layer3Type == IPv4UnspecifiedOptions or IPv6UnspecifiedExtensions MUST leave
         * Layer3HeaderLength == 0 so NetAdapterCx parses L3/L4 headers without asserting. */
        pkt->Layout.Layer3Type         = (ver == 0x40u)
                                             ? NetPacketLayer3TypeIPv4UnspecifiedOptions
                                             : NetPacketLayer3TypeIPv6UnspecifiedExtensions;
        pkt->Layout.Layer3HeaderLength = 0u;

        fr->BeginIndex = NetRingIncrementIndex(fr, fi);
        pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
      } else {
        ctx->SwRxDrops++;
      }
    } else {
      ctx->SwRxDrops++;
    }
    ctx->SwRxHead = (ctx->SwRxHead + 1u) % MTK_DPMAIF_SW_RX_SLOTS;
  }
  WdfSpinLockRelease(ctx->DpmaifLock);
}

static VOID NTAPI EvtQueueSetNotificationEnabled(NETPACKETQUEUE PacketQueue, BOOLEAN NotificationEnabled) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  NETPACKETQUEUE notifyRxQ = NULL;

  if (!actx || !ctx || !ctx->DpmaifLock) return;
  WdfSpinLockAcquire(ctx->DpmaifLock);
  if (PacketQueue == actx->RxQueue) {
    actx->RxNotifyEnabled = NotificationEnabled;
    if (NotificationEnabled && ctx->Running && actx->RxQueueStarted &&
        InterlockedCompareExchange(&ctx->LinkConnected, 0, 0) != 0 &&
        ctx->SwRxHead != ctx->SwRxTail) {
      notifyRxQ = actx->RxQueue;
      actx->RxNotifyEnabled = FALSE;
      WdfObjectReference(notifyRxQ);
    }
  } else if (PacketQueue == actx->TxQueue) {
    actx->TxNotifyEnabled = NotificationEnabled;
  }
  WdfSpinLockRelease(ctx->DpmaifLock);

  if (notifyRxQ) {
    NetRxQueueNotifyMoreReceivedPacketsAvailable(notifyRxQ);
    WdfObjectDereference(notifyRxQ);
  }
}

static VOID NTAPI EvtTxQueueCancel(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  NET_RING *pr = NetRingCollectionGetPacketRing(qctx->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(qctx->Rings);

  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    if (actx->TxQueue == PacketQueue) {
      actx->TxQueueStarted  = FALSE;
      actx->TxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
  while (pr->BeginIndex != pr->EndIndex) {
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    if (!pkt->Ignore) {
      pkt->Ignore = 1;
      fr->BeginIndex = NetRingAdvanceIndex(fr, fr->BeginIndex, pkt->FragmentCount);
    }
    pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
  }
}

static VOID NTAPI EvtRxQueueCancel(NETPACKETQUEUE PacketQueue) {
  PMTK_GEN97MD_QUEUE_CTX qctx = GetModemQueueCtx(PacketQueue);
  PMTK_GEN97MD_ADAPTER_CTX actx = (qctx && qctx->Adapter) ? GetModemAdapterCtx(qctx->Adapter) : NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx = (actx && actx->Device) ? GetModemDevCtx(actx->Device) : NULL;
  NET_RING *pr = NetRingCollectionGetPacketRing(qctx->Rings);
  NET_RING *fr = NetRingCollectionGetFragmentRing(qctx->Rings);

  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    if (actx->RxQueue == PacketQueue) {
      actx->RxQueueStarted  = FALSE;
      actx->RxNotifyEnabled = FALSE;
    }
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
  while (pr->BeginIndex != pr->EndIndex) {
    NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
    pkt->Ignore        = 1;
    pkt->FragmentCount = 0;
    pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
  }
  fr->BeginIndex = fr->EndIndex;
}

static NTSTATUS NTAPI EvtAdapterCreateTxQueue(NETADAPTER Adapter, NETTXQUEUE_INIT *TxQueueInit) {
  NET_PACKET_QUEUE_CONFIG qCfg;
  NET_EXTENSION_QUERY extQuery;
  WDF_OBJECT_ATTRIBUTES attrs;
  NETPACKETQUEUE queue = NULL;
  PMTK_GEN97MD_QUEUE_CTX qctx;
  PMTK_GEN97MD_ADAPTER_CTX actx = GetModemAdapterCtx(Adapter);
  PMTK_GEN97MD_DEVICE_CTX ctx = actx ? GetModemDevCtx(actx->Device) : NULL;
  NTSTATUS st;

  NET_PACKET_QUEUE_CONFIG_INIT(&qCfg, EvtTxQueueAdvance, EvtQueueSetNotificationEnabled, EvtTxQueueCancel);
  qCfg.EvtStart = EvtTxQueueStart;
  qCfg.EvtStop  = EvtTxQueueStop;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_GEN97MD_QUEUE_CTX);
  attrs.EvtCleanupCallback = EvtTxQueueCleanup;
  st = NetTxQueueCreate(TxQueueInit, &attrs, &qCfg, &queue);
  if (!NT_SUCCESS(st)) return st;

  qctx = GetModemQueueCtx(queue);
  qctx->Adapter      = Adapter;
  qctx->Rings        = NetTxQueueGetRingCollection(queue);
  qctx->QueueStarted = 0;
  NET_EXTENSION_QUERY_INIT(&extQuery,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
                           NetExtensionTypeFragment);
  NetTxQueueGetExtension(queue, &extQuery, &qctx->VirtualAddressExtension);
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    actx->TxQueue         = queue;
    actx->TxQueueStarted  = FALSE;
    actx->TxNotifyEnabled = FALSE;
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtAdapterCreateRxQueue(NETADAPTER Adapter, NETRXQUEUE_INIT *RxQueueInit) {
  NET_PACKET_QUEUE_CONFIG qCfg;
  NET_EXTENSION_QUERY extQuery;
  WDF_OBJECT_ATTRIBUTES attrs;
  NETPACKETQUEUE queue = NULL;
  PMTK_GEN97MD_QUEUE_CTX qctx;
  PMTK_GEN97MD_ADAPTER_CTX actx = GetModemAdapterCtx(Adapter);
  PMTK_GEN97MD_DEVICE_CTX ctx = actx ? GetModemDevCtx(actx->Device) : NULL;
  NTSTATUS st;

  NET_PACKET_QUEUE_CONFIG_INIT(&qCfg, EvtRxQueueAdvance, EvtQueueSetNotificationEnabled, EvtRxQueueCancel);
  qCfg.EvtStart = EvtRxQueueStart;
  qCfg.EvtStop  = EvtRxQueueStop;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_GEN97MD_QUEUE_CTX);
  attrs.EvtCleanupCallback = EvtRxQueueCleanup;
  st = NetRxQueueCreate(RxQueueInit, &attrs, &qCfg, &queue);
  if (!NT_SUCCESS(st)) return st;

  qctx = GetModemQueueCtx(queue);
  qctx->Adapter      = Adapter;
  qctx->Rings        = NetRxQueueGetRingCollection(queue);
  qctx->QueueStarted = 0;
  NET_EXTENSION_QUERY_INIT(&extQuery,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                           NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
                           NetExtensionTypeFragment);
  NetRxQueueGetExtension(queue, &extQuery, &qctx->VirtualAddressExtension);
  if (ctx && actx && ctx->DpmaifLock) {
    WdfSpinLockAcquire(ctx->DpmaifLock);
    actx->RxQueue         = queue;
    actx->RxQueueStarted  = FALSE;
    actx->RxNotifyEnabled = FALSE;
    WdfSpinLockRelease(ctx->DpmaifLock);
  }
  return STATUS_SUCCESS;
}

/* ==================== MbbCx 1.0 Control Plane Callbacks ==================== */

static VOID NTAPI EvtMbbDeviceSendMbimFragment(WDFDEVICE Device, MBBREQUEST SendRequest) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  size_t reqSize = 0u;
  PVOID reqBuf = MbbRequestGetBuffer(SendRequest, &reqSize);
  UCHAR *respBuf = NULL;
  uint32_t respLen = 0u;
  char atCmd[64];
  int ok = 0;

  atCmd[0] = 0;
  if (!reqBuf || reqSize < sizeof(MTK_MBIM_MSG_HDR)) {
    MbbRequestComplete(SendRequest, STATUS_INVALID_PARAMETER);
    return;
  }

  respBuf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_GEN97MD_MBIM_MAX_FRAG, MTK_GEN97MD_POOL_TAG);
  if (!respBuf) {
    MbbRequestComplete(SendRequest, STATUS_INSUFFICIENT_RESOURCES);
    return;
  }

  WdfSpinLockAcquire(ctx->Lock);
  {
    MTK_MBIM_MSG_HDR reqHdr;
    BOOLEAN pushed = FALSE;
    RtlCopyMemory(&reqHdr, reqBuf, sizeof(reqHdr));
    /* Flush stale unsolicited indications on MBIM_OPEN / MBIM_CLOSE so MbbCx
     * receives OPEN_DONE / CLOSE_DONE immediately and never triggers PnP reset. */
    if (reqHdr.message_type == MTK_MBIM_OPEN_MSG || reqHdr.message_type == MTK_MBIM_CLOSE_MSG) {
      ctx->MbimHead = 0u;
      ctx->MbimTail = 0u;
    }
    BOOLEAN asyncPending = FALSE;
    ok = MtkMbimProcessMessage(&ctx->Core, (const uint8_t *)reqBuf, (uint32_t)reqSize,
                               respBuf, MTK_GEN97MD_MBIM_MAX_FRAG, &respLen, atCmd, sizeof(atCmd));
    if (ok && atCmd[0] != 0) {
      ULONG alen = 0u;
      while (atCmd[alen]) ++alen;
      (void)SendAtLocked(ctx, atCmd, alen);
    }
    if (ok && respLen > 0u) {
      pushed = PushMbimResponseLocked(ctx, respBuf, respLen);
    } else if (ok && respLen == 0u &&
               (ctx->Core.sim.pdn_pending || ctx->Core.sim.slot_switch_pending)) {
      asyncPending = TRUE;
    }
    WdfSpinLockRelease(ctx->Lock);

    if (ok && respLen > 0u) {
      if (pushed) {
        MbbRequestComplete(SendRequest, STATUS_SUCCESS);
        MbbDeviceResponseAvailable(Device);
      } else {
        MbbRequestComplete(SendRequest, STATUS_INSUFFICIENT_RESOURCES);
      }
    } else if (asyncPending) {
      /* Async MBIM_CID_CONNECT SET: MbbDeviceResponseAvailable fires once AT PDN completes */
      KickModemFastPoll(ctx);
      MbbRequestComplete(SendRequest, STATUS_SUCCESS);
    } else {
      MbbRequestComplete(SendRequest, STATUS_INVALID_DEVICE_REQUEST);
    }
    if (ok && atCmd[0] != 0) {
      KickModemFastPoll(ctx);
    }
  }
  ExFreePoolWithTag(respBuf, MTK_GEN97MD_POOL_TAG);
}

static VOID NTAPI EvtMbbDeviceReceiveMbimFragment(WDFDEVICE Device, MBBREQUEST ReceiveRequest) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  size_t bufSize = 0u;
  PVOID outBuf = MbbRequestGetBuffer(ReceiveRequest, &bufSize);
  ULONG gotLen = 0u;
  BOOLEAN more = FALSE;

  if (!outBuf || bufSize == 0u) {
    MbbRequestCompleteWithInformation(ReceiveRequest, STATUS_INVALID_PARAMETER, 0u);
    return;
  }
  if (PopMbimResponse(ctx, (UCHAR *)outBuf, (ULONG)bufSize, &gotLen, &more)) {
    MbbRequestCompleteWithInformation(ReceiveRequest, STATUS_SUCCESS, gotLen);
    if (more) {
      MbbDeviceResponseAvailable(Device);
    }
  } else {
    MbbRequestCompleteWithInformation(ReceiveRequest, STATUS_NO_MORE_ENTRIES, 0u);
  }
}

static VOID NTAPI EvtMbbDeviceSendDssData(WDFDEVICE Device, DSS_SESSION_ID SessionId, WDFMEMORY Data) {
  UNREFERENCED_PARAMETER(Device);
  UNREFERENCED_PARAMETER(SessionId);
  MbbDeviceSendDeviceServiceSessionDataComplete(Data, STATUS_NOT_SUPPORTED);
}

static NTSTATUS NTAPI EvtMbbDeviceCreateAdapter(WDFDEVICE Device, NETADAPTER_INIT *AdapterInit) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  NET_ADAPTER_DATAPATH_CALLBACKS dpCallbacks;
  WDF_OBJECT_ATTRIBUTES attrs;
  NETADAPTER adapter = NULL;
  PMTK_GEN97MD_ADAPTER_CTX actx;
  NET_ADAPTER_LINK_LAYER_CAPABILITIES llCaps;
  NET_ADAPTER_TX_CAPABILITIES txCaps;
  NET_ADAPTER_RX_CAPABILITIES rxCaps;
  NTSTATUS st;

  NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dpCallbacks, EvtAdapterCreateTxQueue, EvtAdapterCreateRxQueue);
  NetAdapterInitSetDatapathCallbacks(AdapterInit, &dpCallbacks);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_GEN97MD_ADAPTER_CTX);
  st = NetAdapterCreate(AdapterInit, &attrs, &adapter);
  if (!NT_SUCCESS(st)) {
    ctx->DiagStage = 41u;
    ctx->LastNtStatus = st;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)st);
    return st;
  }

  actx = GetModemAdapterCtx(adapter);
  actx->Device = Device;
  ctx->Adapter = adapter;

  st = MbbAdapterInitialize(adapter);
  if (!NT_SUCCESS(st)) {
    ctx->DiagStage = 42u;
    ctx->LastNtStatus = st;
    WriteDiagDword(L"DiagStage", ctx->DiagStage);
    WriteDiagDword(L"DiagStatus", (ULONG)st);
    return st;
  }

  NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&llCaps, 150000000ULL, 300000000ULL);
  NetAdapterSetLinkLayerCapabilities(adapter, &llCaps);
  NetAdapterSetLinkLayerMtuSize(adapter, 1500u);

  NET_ADAPTER_TX_CAPABILITIES_INIT(&txCaps, 1u);
  txCaps.FragmentRingNumberOfElementsHint = 512u;
  NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rxCaps, 2048u, 1u);
  rxCaps.FragmentRingNumberOfElementsHint = 512u;
  NetAdapterSetDataPathCapabilities(adapter, &txCaps, &rxCaps);

  UpdateAdapterLinkState(ctx, ctx->Core.sim.session_active ? TRUE : FALSE);

  st = NetAdapterStart(adapter);
  ctx->AdapterCreated = NT_SUCCESS(st) ? 1u : 0u;
  ctx->DiagStage = NT_SUCCESS(st) ? 50u : 43u;
  ctx->LastNtStatus = st;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);
  WriteDiagDword(L"DiagStatus", (ULONG)st);
  return st;
}

/* ==================== Control Device IOCTLs (\\.\MtkGen97Modem) ==================== */

static VOID FillTelemetry(PMTK_GEN97MD_DEVICE_CTX Ctx, MTK_GEN97MD_TELEMETRY *Out) {
  RtlZeroMemory(Out, sizeof(*Out));
  Out->StructVersion     = MTK_GEN97MD_TELEMETRY_VERSION;
  Out->StructSize        = sizeof(*Out);
  Out->Running           = Ctx->Running;
  Out->MappedMmioCount   = Ctx->MappedMmioCount;
  Out->ConnectedIrqCount = Ctx->ConnectedIrqCount;
  Out->DiagStage         = Ctx->DiagStage;
  Out->LastNtStatus      = (uint32_t)Ctx->LastNtStatus;
  Out->TagPa             = Ctx->TagPa;
  Out->TagVersion        = Ctx->TagVersion;
  Out->TagCount          = Ctx->TagCount;
  Out->MkimgMagic        = Ctx->MkimgMagic;
  Out->MkimgDsize        = Ctx->MkimgDsize;
  RtlCopyMemory(Out->MkimgName, Ctx->MkimgName, sizeof(Out->MkimgName));
  Out->ApCcifRchnum      = WinModemRead32(Ctx, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_RCHNUM);
  Out->ApCcifBusy        = WinModemRead32(Ctx, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_BUSY);
  Out->Md1Cfg300         = WinModemRead32(Ctx, MTK_GEN97MD_REG_MD1_CFG, 0x0300u);
  Out->SmcCheckDone      = Ctx->SmcCheckDone;
  Out->SmcBootStatus     = Ctx->SmcBootSta0;
  Out->SmcBootSta0       = Ctx->SmcBootSta0;
  Out->SmcBootSta1       = Ctx->SmcBootSta1;
  Out->SmcCheckFlags[0]  = Ctx->SmcCheckFlags[0];
  Out->SmcCheckFlags[1]  = Ctx->SmcCheckFlags[1];
  Out->SmcCheckFlags[2]  = Ctx->SmcCheckFlags[2];
  Out->CcismApPa         = Ctx->CcismApPa;
  Out->CcismMdPa         = Ctx->CcismMdPa;
  Out->CcismSize         = Ctx->CcismSize;
  Out->RingsReady        = Ctx->RingsReady;
  Out->RuntimeApPa       = Ctx->RuntimeApPa;
  Out->RuntimeMapped     = (Ctx->RuntimeVa != NULL) ? 1u : 0u;
  Out->GpioMapped        = (Ctx->GpioRoVa != NULL) ? 1u : 0u;
  if (Ctx->GpioRoVa && Ctx->GpioRoLen >= MTK_GEN97MD_GPIO_DIN_BASE + 4u) {
    uint32_t din0 = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->GpioRoVa + MTK_GEN97MD_GPIO_DIN_BASE));
    Out->Sim1GpioPin = (din0 >> MTK_GEN97MD_GPIO_SIM1_HOT_PLUG) & 1u;
    Out->Sim2GpioPin = (din0 >> MTK_GEN97MD_GPIO_SIM2_HOT_PLUG) & 1u;
  }
  if (Ctx->NbtrVa && Ctx->NbtrLen >= 8u) {
    Out->NbtrWord0 = *(const volatile uint32_t *)(Ctx->NbtrVa + 0u);
    Out->NbtrWord1 = *(const volatile uint32_t *)(Ctx->NbtrVa + 4u);
  }
  if (Ctx->RuntimeVa && Ctx->RuntimeLen >= MTK_CCCI_SMEM_SIZE_RUNTIME_AP + 8u) {
    Out->MdRtWord0 = *(const volatile uint32_t *)(Ctx->RuntimeVa + MTK_CCCI_SMEM_SIZE_RUNTIME_AP + 0u);
    Out->MdRtWord1 = *(const volatile uint32_t *)(Ctx->RuntimeVa + MTK_CCCI_SMEM_SIZE_RUNTIME_AP + 4u);
  }

  WdfSpinLockAcquire(Ctx->Lock);
  Out->SmcBootSlave     = Ctx->Core.smc_boot_slave;
  Out->SmcLetGoRet      = Ctx->Core.smc_let_go_ret;
  Out->NbtrMdPa         = Ctx->Core.nbtr_md_pa;
  Out->NbtrSize         = Ctx->Core.nbtr_size;
  Out->RuntimeMdPa      = Ctx->Core.runtime_data_md_pa;
  Out->FsmState         = Ctx->Core.fsm_state;
  Out->MdReleased       = Ctx->Core.md_released;
  Out->Hs1Received      = Ctx->Core.hs1_received;
  Out->Hs2Received      = Ctx->Core.hs2_received;
  Out->Hs1RtBytes       = Ctx->Core.hs1_rt_bytes;
  Out->Hs1FeatCount     = Ctx->Core.hs1_feat_count;
  Out->LastRchSeen      = Ctx->Core.last_rch_seen;
  Out->CtlRxCount       = Ctx->Core.ctl_rx_count;
  Out->LastCtlData0     = Ctx->Core.last_ctl_data0;
  Out->LastCtlData1     = Ctx->Core.last_ctl_data1;
  Out->LastCtlCh        = Ctx->Core.last_ctl_ch;
  Out->LastCtlRes       = Ctx->Core.last_ctl_res;
  Out->LastRpcOp        = Ctx->Core.last_rpc_op;
  Out->LastRpcUnhandled = Ctx->Core.last_rpc_unhandled;
  Out->LastFsOp         = Ctx->Core.last_fs_op;
  RtlCopyMemory(Out->Hs1MdFeatures, Ctx->Core.hs1_md_features, sizeof(Out->Hs1MdFeatures));
  if (Ctx->RingsReady) {
    ULONG qi;
    for (qi = 0u; qi < MTK_GEN97MD_GEN97_RING_QUEUE_COUNT; ++qi) {
      if (Ctx->CcifQPtr[qi]) {
        Out->QReadable[qi] = MtkCcciRingReadable(Ctx->CcifQPtr[qi], Ctx->CcifQSize[qi]);
      }
    }
  }
  Out->IrqCount         = (uint32_t)Ctx->IrqCount;
  Out->RpcRxCount     = Ctx->Core.rpc_rx_count;
  Out->RpcTxCount     = Ctx->Core.rpc_tx_count;
  Out->FsRxCount      = Ctx->Core.fs_rx_count;
  Out->FsTxCount      = Ctx->Core.fs_tx_count;
  Out->AtTxCount      = Ctx->Core.at_tx_count;
  Out->AtRxCount      = Ctx->Core.at_rx_count;
  Out->MbimCmdCount   = Ctx->Core.mbim_cmd_count;
  Out->MbimOpen       = Ctx->Core.mbim_open;
  Out->AdapterCreated = Ctx->AdapterCreated;
  Out->LastError      = Ctx->Core.last_error;

  Out->SimReadyState  = Ctx->Core.sim.ready_state;
  Out->PinType        = Ctx->Core.sim.pin_type;
  Out->PinState       = Ctx->Core.sim.pin_state;
  Out->HwRadioOn      = Ctx->Core.sim.hw_radio_on;
  Out->SwRadioOn      = Ctx->Core.sim.sw_radio_on;
  Out->RegState       = Ctx->Core.sim.reg_state;
  Out->DataClass      = Ctx->Core.sim.data_class;
  Out->PacketState    = Ctx->Core.sim.packet_state;
  Out->Rssi           = Ctx->Core.sim.rssi;
  Out->ErrorRate      = Ctx->Core.sim.error_rate;
  RtlCopyMemory(Out->Imei, Ctx->Core.sim.imei, sizeof(Out->Imei));
  RtlCopyMemory(Out->Imsi, Ctx->Core.sim.imsi, sizeof(Out->Imsi));
  RtlCopyMemory(Out->Iccid, Ctx->Core.sim.iccid, sizeof(Out->Iccid));
  RtlCopyMemory(Out->ProviderId, Ctx->Core.sim.provider_id, sizeof(Out->ProviderId));
  RtlCopyMemory(Out->ProviderName, Ctx->Core.sim.provider_name, sizeof(Out->ProviderName));
  Out->SessionActive  = Ctx->Core.sim.session_active;
  Out->PdnTransIntfId = Ctx->Core.sim.pdn_trans_intf_id;
  Out->PdnNetifId     = Ctx->Core.sim.pdn_netif_id;
  Out->PdnIpv4Valid   = Ctx->Core.sim.pdn_ipv4_valid;
  Out->PdnMtu         = Ctx->Core.sim.pdn_mtu;
  RtlCopyMemory(Out->PdnIpv4, Ctx->Core.sim.pdn_ipv4, 4u);
  if (Ctx->Core.sim.pdn_ipv4_dns_cnt >= 1u) RtlCopyMemory(Out->PdnDns1, Ctx->Core.sim.pdn_ipv4_dns[0], 4u);
  if (Ctx->Core.sim.pdn_ipv4_dns_cnt >= 2u) RtlCopyMemory(Out->PdnDns2, Ctx->Core.sim.pdn_ipv4_dns[1], 4u);
  Out->ActiveSlot        = Ctx->Core.sim.active_slot;
  Out->SlotSwitchPending = Ctx->Core.sim.slot_switch_pending;
  WdfSpinLockRelease(Ctx->Lock);

  Out->DpmaifReady    = Ctx->DpmaifReady;
  Out->DpmaifErr      = Ctx->DpmaifErr;
  Out->DpmaifIrqCount = (uint32_t)Ctx->DpmaifIrqCount;
  if (Ctx->DpmaifLock) {
    WdfSpinLockAcquire(Ctx->DpmaifLock);
    Out->DpmaifTxPkts   = Ctx->DpmaifRing.tx_pkts;
    Out->DpmaifTxBytes  = Ctx->DpmaifRing.tx_bytes;
    Out->DpmaifTxDrops  = Ctx->DpmaifRing.tx_drops;
    Out->DpmaifRxPkts   = Ctx->DpmaifRing.rx_pkts;
    Out->DpmaifRxBytes  = Ctx->DpmaifRing.rx_bytes;
    Out->DpmaifRxDrops  = Ctx->DpmaifRing.rx_drops + Ctx->SwRxDrops;
    Out->DpmaifPitRdIdx = Ctx->DpmaifRing.pit_rd_idx;
    Out->DpmaifUlWidx   = Ctx->DpmaifRing.ul_drb_widx;
    Out->DpmaifUlRidx   = Ctx->DpmaifRing.ul_drb_ridx;
    WdfSpinLockRelease(Ctx->DpmaifLock);
  }
  if (Ctx->MmioVa[4] && Ctx->MmioLen[4] >= MTK_DPMAIF_PD_DL_PIT_WR_IDX + 4u) {
    Out->DpmaifPitWrIdx = WinModemRead32(Ctx, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_PIT_WR_IDX) & 0xFFFFu;
  }
}

static VOID NTAPI EvtControlIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                            size_t OutputBufferLength, size_t InputBufferLength,
                                            ULONG IoControlCode) {
  PMTK_GEN97MD_DEVICE_CTX ctx = gActiveModemCtx;
  NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
  ULONG_PTR info = 0u;
  UNREFERENCED_PARAMETER(Queue);

  if (!ctx) {
    WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
    return;
  }

  switch (IoControlCode) {
    case IOCTL_MTK_GEN97MD_GET_TELEMETRY: {
      MTK_GEN97MD_TELEMETRY *outBuf = NULL;
      if (OutputBufferLength < sizeof(MTK_GEN97MD_TELEMETRY)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_GEN97MD_TELEMETRY), (PVOID *)&outBuf, NULL);
      if (NT_SUCCESS(st)) {
        uint64_t cd = 0u;
        uint32_t s0 = 0u, s1 = 0u, fl[3] = { 0u, 0u, 0u };
        if (MtkGen97ModemQueryBootStatusEx(&ctx->Ops, &cd, &s0, &s1, fl)) {
          ctx->SmcCheckDone     = (ULONG)cd;
          ctx->SmcBootSta0      = s0;
          ctx->SmcBootSta1      = s1;
          ctx->SmcBootStatus    = s0;
          ctx->SmcCheckFlags[0] = fl[0];
          ctx->SmcCheckFlags[1] = fl[1];
          ctx->SmcCheckFlags[2] = fl[2];
        }
        FillTelemetry(ctx, outBuf);
        info = sizeof(MTK_GEN97MD_TELEMETRY);
      }
      break;
    }

    case IOCTL_MTK_GEN97MD_RELEASE_MODEM: {
      uint64_t cd = 0u;
      uint32_t s0 = 0u, s1 = 0u, fl[3] = { 0u, 0u, 0u };
      int ok = 1;
      LoadMd1DrdiFromSnapshot(ctx);
      WdfSpinLockAcquire(ctx->Lock);
      ctx->Running           = 0u;
      ctx->InitAtStep        = 0u;
      ctx->InitAtTicks       = 0u;
      ctx->SimPollTicks      = 0u;
      ctx->SimPollStep       = 0u;
      ctx->SimPollAttempts   = 0u;
      ctx->ManualAtHoldTicks = 0u;
      RtlZeroMemory(ctx->TxSeq, sizeof(ctx->TxSeq));
      ctx->Core.hs1_received = 0u;
      ctx->Core.hs2_received = 0u;
      ctx->Core.last_error   = 0u;
      ctx->Core.rpc_rx_count = 0u;
      ctx->Core.rpc_tx_count = 0u;
      ctx->Core.fs_rx_count  = 0u;
      ctx->Core.fs_tx_count  = 0u;
      ctx->Core.at_tx_count  = 0u;
      ctx->Core.at_rx_count  = 0u;
      ctx->Core.ctl_rx_count = 0u;
      ctx->Core.last_rch_seen = 0u;
      ctx->FsHead = ctx->FsTail = 0u;
      ctx->AtRxLen = ctx->AtLineLen = 0u;
      ctx->SignalRefreshTicks = 0u;
      ctx->Core.sim.pdn_pending    = 0u;
      ctx->Core.sim.pdn_at_stage   = 0u;
      ctx->Core.sim.session_active = 0u;
      ctx->Core.sim.pdn_eif_up     = 0u;
      ctx->Core.sim.pdn_ipv4_valid = 0u;
      ctx->Core.sim.pdn_ipv6_valid = 0u;
      ctx->Core.sim.active_slot           = 0u;
      ctx->Core.sim.slot_switch_pending   = 0u;
      ctx->Core.sim.slot_switch_stage     = 0u;
      ctx->Core.sim.slot_switch_ticks     = 0u;
      ctx->Core.sim.slot_switch_done_sent = 0u;
      WdfSpinLockRelease(ctx->Lock);

      if (ctx->PollTimer) WdfTimerStop(ctx->PollTimer, TRUE);
      if (ctx->IdlePollTimer) WdfTimerStop(ctx->IdlePollTimer, TRUE);
      InterlockedExchange(&ctx->InIdlePoll, 0);
      KeFlushQueuedDpcs();

      /* Full MT6789 scpsys_md_power_off -> power_on + bus_protect clear + CCIF0 soft-reset
       * matching ccci_md_all.ko:md_start_platform so cold-booted Windows can start MD1 without
       * prior manual MDPROBE.EFI --boot-hs1 in UEFI Shell. */
      if (ctx->ScpsysVa && ctx->InfracfgVa) {
        ok = MtkGen97ModemPowerCycleAndArm(&ctx->Ops, &ctx->Core);
      } else {
        MtkGen97ModemResetCcifSramAndNbtr(&ctx->Ops, ctx->Core.nbtr_md_pa, ctx->Core.nbtr_size);
      }

      /* Stock MT6789 DPMAIF v1 idle + reset + ring bring-up (dpmaif_stop_hw.992 ->
       * dpmaif_hw_reset_for_6789 -> dpmaif_start.988) executed at PASSIVE_LEVEL before
       * MtkGen97ModemLetMdGo. Stopping HW first prevents warm-restart Err=0x123. */
      ctx->DpmaifReady = 0u;
      ctx->DpmaifErr   = 0u;
      InterlockedExchange(&ctx->DpmaifIrqCount, 0);
      InterlockedExchange(&ctx->DpmaifEmptyIrqStreak, 0);
      InterlockedExchange(&ctx->DpmaifIrqStormTripped, 0);
      InterlockedExchange(&ctx->LastDpmaifTisr, 0);
      InterlockedExchange(&ctx->LastDpmaifRisr, 0);
      if (ok && ctx->InfracfgVa && ctx->MmioVa[4] && ctx->MmioVa[5]) {
        MTK_GEN97MD_DPMAIF_CFG dpCfg;
        int dpOk = 0;
        ULONG dpTry;
        (void)MtkGen97ModemDpmaifStopHw(&ctx->Ops, &ctx->Core);
        for (dpTry = 0u; dpTry < 2u; ++dpTry) {
          ctx->Core.last_error = 0u;
          dpOk = MtkGen97ModemDpmaifHwReset(&ctx->Ops, &ctx->Core);
          if (dpOk && PrepareDpmaifRingsForStart(ctx, &dpCfg)) {
            dpOk = MtkGen97ModemDpmaifStart(&ctx->Ops, &ctx->Core, &dpCfg);
          } else if (dpOk) {
            ctx->Core.last_error = 0x120Au;
            dpOk = 0;
          }
          if (dpOk) break;
        }
        if (dpOk) {
          uint64_t txPoolPa = (uint64_t)MmGetPhysicalAddress(ctx->DpmaifTxPoolVa).QuadPart;
          int smem42Ok = 0;
          /* Zero & initialize SMEM ID 42 (5 MiB) at PASSIVE_LEVEL BEFORE acquiring DpmaifLock
           * and BEFORE MtkGen97ModemLetMdGo, matching stock ccci_dpmaif_hif_init_v1! */
          if (ctx->Smem42Va && ctx->Smem42Len >= MTK_DPMAIF_SMEM_UL_MIN_BYTES && ctx->Smem42MdPa != 0u) {
            smem42Ok = MtkDpmaifSmemUlPrepareMem(ctx->Smem42Va, ctx->Smem42Len);
          }
          WdfSpinLockAcquire(ctx->DpmaifLock);
          MtkDpmaifRingInit(&ctx->DpmaifRing,
                            ctx->DpmaifPitVa, MTK_DPMAIF_PIT_CNT,
                            ctx->DpmaifBatPoolVa, MTK_DPMAIF_BAT_CNT, MTK_DPMAIF_RX_BUF_STRIDE,
                            ctx->DpmaifFrgPoolVa, MTK_DPMAIF_FRG_BAT_CNT, MTK_DPMAIF_RX_BUF_STRIDE,
                            ctx->DpmaifDrbVa, MTK_DPMAIF_UL_DRB_CNT,
                            ctx->DpmaifTxPoolVa, txPoolPa, MTK_DPMAIF_RX_BUF_STRIDE);
          if (smem42Ok) {
            (void)MtkDpmaifSmemUlAttach(&ctx->DpmaifRing, ctx->Smem42Va, ctx->Smem42MdPa, ctx->Smem42Len);
          }
          ctx->SwRxHead  = 0u;
          ctx->SwRxTail  = 0u;
          ctx->SwRxDrops = 0u;
          ctx->DpmaifReady = 1u;
          WdfSpinLockRelease(ctx->DpmaifLock);
        } else {
          ctx->DpmaifErr = ctx->Core.last_error;
          ctx->Core.last_error = 0u;
        }
      }

      WdfSpinLockAcquire(ctx->Lock);
      /* Match stock ccci_md_clear_smem + wmt_drv.ko + ccci_ccif.ko:
       * 1. Ensure INFRACFG_AO+0x39C maps ConnSys MCIF window to SMEM 22 (0x8D600000 >> 16)
       * 2. Ack any stale MD_CCIF4 (0x1024D014) pending RX channels from ConnSys (0xFF)
       * 3. Zero MCIF_SHM (SMEM 22, 256 KiB) + NC SMEM scratch/exception regions before MD1 boot */
      if (ok && ctx->InfracfgVa && ctx->Smem22ApPa != 0u) {
        uint32_t old39c = WinModemRead32(ctx, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CONSYS_MCIF_REMAP);
        uint32_t new39c = (old39c & ~MTK_GEN97MD_IFRAO_CONSYS_REMAP_MASK) |
                          ((ctx->Smem22ApPa >> 16) & MTK_GEN97MD_IFRAO_CONSYS_REMAP_MASK);
        WinModemWrite32(ctx, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CONSYS_MCIF_REMAP, new39c);
      }
      if (ok && ctx->MdCcif4Va) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->MdCcif4Va + MTK_GEN97MD_CCIF_ACK), 0xFFu);
        KeMemoryBarrier();
      }
      if (ok && ctx->Smem22Va && ctx->Smem22Len > 0u) {
        RtlZeroMemory(ctx->Smem22Va, ctx->Smem22Len);
        KeMemoryBarrier();
      }
      if (ok && ctx->Smem78Va && ctx->Smem78Len > 0u) {
        RtlZeroMemory(ctx->Smem78Va, ctx->Smem78Len);
      }
      if (ok && ctx->ExSmemVa && ctx->ExSmemLen > 0u) {
        RtlZeroMemory(ctx->ExSmemVa, ctx->ExSmemLen);
      }
      if (ok && ctx->Smem16Va && ctx->Smem16Len > 0u) {
        RtlZeroMemory(ctx->Smem16Va, ctx->Smem16Len);
      }
      if (ok && ctx->Smem18Va && ctx->Smem18Len > 0u) {
        RtlZeroMemory(ctx->Smem18Va, ctx->Smem18Len);
      }
      if (ok && ctx->SmemNcVa && ctx->SmemNcLen >= MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU) {
        if (MtkGen97ModemInitGen97Rings(ctx->SmemNcVa, ctx->SmemNcLen, ctx->CcifQPtr, ctx->CcifQSize)) {
          ctx->RingsReady = 1u;
        }
      }
      if (ok && ctx->Smem20Va && ctx->Smem20Len >= MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU_EXP) {
        (void)MtkGen97ModemInitGen97ExpRings(ctx->Smem20Va, ctx->Smem20Len);
      }
      ctx->Running = 1u;
      if (ok) {
        ok = MtkGen97ModemLetMdGo(&ctx->Ops, &ctx->Core);
      }
      WdfSpinLockRelease(ctx->Lock);

      if (ctx->PollTimer) WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));

      if (MtkGen97ModemQueryBootStatusEx(&ctx->Ops, &cd, &s0, &s1, fl)) {
        ctx->SmcCheckDone     = (ULONG)cd;
        ctx->SmcBootSta0      = s0;
        ctx->SmcBootSta1      = s1;
        ctx->SmcBootStatus    = s0;
        ctx->SmcCheckFlags[0] = fl[0];
        ctx->SmcCheckFlags[1] = fl[1];
        ctx->SmcCheckFlags[2] = fl[2];
      }
      st = ok ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
      break;
    }

    case IOCTL_MTK_GEN97MD_SEND_AT: {
      MTK_GEN97MD_AT_XFER *inBuf = NULL, *outBuf = NULL;
      MTK_GEN97MD_AT_XFER reqCopy;
      if (InputBufferLength < sizeof(MTK_GEN97MD_AT_XFER) || OutputBufferLength < sizeof(MTK_GEN97MD_AT_XFER)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_GEN97MD_AT_XFER), (PVOID *)&inBuf, NULL);
      if (!NT_SUCCESS(st)) break;
      /* Copy METHOD_BUFFERED input BEFORE zeroing shared system buffer! */
      RtlCopyMemory(&reqCopy, inBuf, sizeof(reqCopy));
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_GEN97MD_AT_XFER), (PVOID *)&outBuf, NULL);
      if (!NT_SUCCESS(st)) break;
      RtlZeroMemory(outBuf, sizeof(*outBuf));
      WdfSpinLockAcquire(ctx->Lock);
      if (reqCopy.Len > 0u && reqCopy.Len <= MTK_GEN97MD_AT_MAX_BYTES) {
        /* Pause background Phase B polling for 45s so manual AT / PLMN scan never collides */
        ctx->ManualAtHoldTicks = 4500u;
        (void)SendAtLocked(ctx, reqCopy.Data, reqCopy.Len);
      }
      if (ctx->AtRxLen > 0u) {
        ULONG n = (ctx->AtRxLen < MTK_GEN97MD_AT_MAX_BYTES - 1u) ? ctx->AtRxLen : (MTK_GEN97MD_AT_MAX_BYTES - 1u);
        RtlCopyMemory(outBuf->Data, ctx->AtRxBuf, n);
        outBuf->Data[n] = 0;
        outBuf->Len = n;
        if (ctx->AtRxLen > n) {
          RtlMoveMemory(ctx->AtRxBuf, ctx->AtRxBuf + n, ctx->AtRxLen - n);
          ctx->AtRxLen -= n;
          ctx->AtRxBuf[ctx->AtRxLen] = 0;
        } else {
          ctx->AtRxLen = 0u;
        }
      }
      WdfSpinLockRelease(ctx->Lock);
      info = sizeof(MTK_GEN97MD_AT_XFER);
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_GEN97MD_POLL_FS_REQ: {
      MTK_GEN97MD_FS_PKT *outBuf = NULL;
      if (OutputBufferLength < sizeof(MTK_GEN97MD_FS_PKT)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_GEN97MD_FS_PKT), (PVOID *)&outBuf, NULL);
      if (!NT_SUCCESS(st)) break;
      RtlZeroMemory(outBuf, sizeof(*outBuf));
      WdfSpinLockAcquire(ctx->Lock);
      if (ctx->FsFifo && ctx->FsHead != ctx->FsTail) {
        ULONG n = ctx->FsFifo[ctx->FsHead].Len;
        if (n <= MTK_GEN97MD_FS_MAX_PKT_BYTES) {
          outBuf->Len = n;
          RtlCopyMemory(outBuf->Data, ctx->FsFifo[ctx->FsHead].Data, n);
        }
        ctx->FsHead = (ctx->FsHead + 1u) % MTK_GEN97MD_FS_QUEUE_SLOTS;
      }
      WdfSpinLockRelease(ctx->Lock);
      info = sizeof(MTK_GEN97MD_FS_PKT);
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_GEN97MD_SEND_FS_RESP: {
      MTK_GEN97MD_FS_PKT *inBuf = NULL;
      if (InputBufferLength < sizeof(uint32_t)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(uint32_t), (PVOID *)&inBuf, NULL);
      if (!NT_SUCCESS(st)) break;
      WdfSpinLockAcquire(ctx->Lock);
      ctx->Core.fs_tx_count++;
      if (ctx->RingsReady && ctx->CcifQPtr[MTK_GEN97MD_CCIF_CH_RING_Q4] &&
          inBuf->Len > 0u && inBuf->Len <= MTK_GEN97MD_FS_MAX_PKT_BYTES) {
        (void)WriteCcciRingLocked(ctx, MTK_GEN97MD_CCIF_CH_RING_Q4, inBuf->Data, inBuf->Len);
      }
      WdfSpinLockRelease(ctx->Lock);
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_GEN97MD_DUMP_TAGS: {
      MTK_GEN97MD_TAG_DUMP *outBuf = NULL;
      if (OutputBufferLength < sizeof(MTK_GEN97MD_TAG_DUMP)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_GEN97MD_TAG_DUMP), (PVOID *)&outBuf, NULL);
      if (!NT_SUCCESS(st)) break;
      RtlZeroMemory(outBuf, sizeof(*outBuf));
      outBuf->TagPa      = ctx->TagPa;
      outBuf->TagVersion = ctx->TagVersion;
      if (ctx->TagSnapshot && ctx->TagMemLen >= 64u) {
        MTK_CCCI_TAG_INFO *tmp = (MTK_CCCI_TAG_INFO *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, sizeof(MTK_CCCI_TAG_INFO) * MTK_GEN97MD_MAX_DUMP_TAGS, MTK_GEN97MD_POOL_TAG);
        if (tmp) {
          uint32_t ver = 0u, cnt, k;
          cnt = MtkCcciTagEnum(ctx->TagSnapshot, ctx->TagMemLen, tmp, MTK_GEN97MD_MAX_DUMP_TAGS, &ver);
          outBuf->TagVersion = ver;
          outBuf->TagCount   = (cnt > MTK_GEN97MD_MAX_DUMP_TAGS) ? MTK_GEN97MD_MAX_DUMP_TAGS : cnt;
          for (k = 0u; k < outBuf->TagCount; ++k) {
            RtlCopyMemory(outBuf->Tags[k].Name, tmp[k].name, 64u);
            outBuf->Tags[k].DataOffset = tmp[k].data_offset;
            outBuf->Tags[k].DataSize   = tmp[k].data_size;
            outBuf->Tags[k].NextOffset = tmp[k].next_offset;
            outBuf->Tags[k].Val0       = tmp[k].val0;
            outBuf->Tags[k].Val1       = tmp[k].val1;
          }
          ExFreePoolWithTag(tmp, MTK_GEN97MD_POOL_TAG);
        }
        {
          uint32_t ncOff = 0u, ncSz = 0u;
          if (MtkCcciTagFind(ctx->TagSnapshot, ctx->TagMemLen, "nc_smem_layout", &ncOff, &ncSz) &&
              ncOff <= ctx->TagMemLen && ncSz <= ctx->TagMemLen - ncOff) {
            uint32_t sc = ncSz / (uint32_t)sizeof(MTK_LK_SMEM_REGION), k;
            if (sc > MTK_GEN97MD_MAX_DUMP_SMEM) sc = MTK_GEN97MD_MAX_DUMP_SMEM;
            outBuf->SmemCount = sc;
            for (k = 0u; k < sc; ++k) {
              const uint8_t *rp = ctx->TagSnapshot + ncOff + k * (uint32_t)sizeof(MTK_LK_SMEM_REGION);
              MTK_LK_SMEM_REGION sr;
              RtlCopyMemory(&sr, rp, sizeof(sr));
              outBuf->Smem[k].ApPhy  = sr.base_ap_view_phy;
              outBuf->Smem[k].Id     = sr.id;
              outBuf->Smem[k].Offset = sr.offset;
              outBuf->Smem[k].Size   = sr.size;
              outBuf->Smem[k].MdPhy  = (sr.base_md_view_phy >= MTK_GEN97MD_BANK4_BASE)
                                           ? sr.base_md_view_phy
                                           : (MTK_GEN97MD_BANK4_BASE + sr.offset);
            }
          }
        }
      }
      info = sizeof(MTK_GEN97MD_TAG_DUMP);
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_GEN97MD_DUMP_MEM: {
      MTK_GEN97MD_MEM_DUMP *outBuf = NULL;
      uint32_t off;
      if (OutputBufferLength < sizeof(MTK_GEN97MD_MEM_DUMP)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_GEN97MD_MEM_DUMP), (PVOID *)&outBuf, NULL);
      if (!NT_SUCCESS(st)) break;
      RtlZeroMemory(outBuf, sizeof(*outBuf));
      outBuf->ExSmemApPa = ctx->ExSmemApPa;
      outBuf->ExSmemMdPa = ctx->ExSmemMdPa;
      outBuf->ExSmemSize = ctx->ExSmemLen;
      outBuf->ApRtLen    = ctx->Core.hs1_rt_bytes;
      if (ctx->InfracfgVa) {
        outBuf->Reserved0 = WinModemRead32(ctx, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CONSYS_MCIF_REMAP);
      }
      if (ctx->MmioVa[0]) {
        for (off = 0u; off + 4u <= 512u; off += 4u) {
          uint32_t v = WinModemRead32(ctx, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_CHDATA + off);
          RtlCopyMemory(outBuf->ApCcifSram + off, &v, 4u);
        }
      }
      if (ctx->MmioVa[1]) {
        for (off = 0u; off + 4u <= 512u; off += 4u) {
          uint32_t v = WinModemRead32(ctx, MTK_GEN97MD_REG_MD_CCIF0, MTK_GEN97MD_CCIF_CHDATA + off);
          RtlCopyMemory(outBuf->MdCcifSram + off, &v, 4u);
        }
      }
      if (ctx->ExSmemVa && ctx->ExSmemLen > 0u) {
        ULONG n = (ctx->ExSmemLen < sizeof(outBuf->ExSmem)) ? ctx->ExSmemLen : sizeof(outBuf->ExSmem);
        RtlCopyMemory(outBuf->ExSmem, ctx->ExSmemVa, n);
      }
      if (ctx->MdssDbgVa && ctx->MdssDbgLen > 0u) {
        ULONG n = (ctx->MdssDbgLen < sizeof(outBuf->MdssDbg)) ? ctx->MdssDbgLen : sizeof(outBuf->MdssDbg);
        RtlCopyMemory(outBuf->MdssDbg, ctx->MdssDbgVa, n);
      }
      if (ctx->NbtrVa && ctx->NbtrLen > 0u) {
        ULONG n = (ctx->NbtrLen < sizeof(outBuf->Nbtr)) ? ctx->NbtrLen : sizeof(outBuf->Nbtr);
        RtlCopyMemory(outBuf->Nbtr, ctx->NbtrVa, n);
      }
      if (ctx->RuntimeVa && ctx->RuntimeLen > 0u) {
        ULONG n = (ctx->RuntimeLen < sizeof(outBuf->ApRt)) ? ctx->RuntimeLen : sizeof(outBuf->ApRt);
        RtlCopyMemory(outBuf->ApRt, ctx->RuntimeVa, n);
        if (ctx->RuntimeLen > MTK_CCCI_SMEM_SIZE_RUNTIME_AP) {
          ULONG avail = ctx->RuntimeLen - MTK_CCCI_SMEM_SIZE_RUNTIME_AP;
          ULONG m = (avail < sizeof(outBuf->MdRt)) ? avail : sizeof(outBuf->MdRt);
          RtlCopyMemory(outBuf->MdRt, ctx->RuntimeVa + MTK_CCCI_SMEM_SIZE_RUNTIME_AP, m);
        }
      }
      if (ctx->TagSnapshot && ctx->TagMemLen >= 64u) {
        uint32_t eOff = 0u, eSz = 0u;
        if (MtkCcciTagFind(ctx->TagSnapshot, ctx->TagMemLen, "err_trace", &eOff, &eSz) &&
            eOff <= ctx->TagMemLen && eSz <= ctx->TagMemLen - eOff) {
          ULONG n = (eSz < sizeof(outBuf->ErrTrace)) ? eSz : sizeof(outBuf->ErrTrace);
          outBuf->ErrTraceLen = n;
          RtlCopyMemory(outBuf->ErrTrace, ctx->TagSnapshot + eOff, n);
        }
      }
      if (ctx->Smem16Va && ctx->Smem16Len > 0u) {
        ULONG n = (ctx->Smem16Len < sizeof(outBuf->Smem16)) ? ctx->Smem16Len : sizeof(outBuf->Smem16);
        outBuf->Smem16Size = ctx->Smem16Len;
        RtlCopyMemory(outBuf->Smem16, ctx->Smem16Va, n);
      }
      if (ctx->Smem18Va && ctx->Smem18Len > 0u) {
        ULONG n = (ctx->Smem18Len < sizeof(outBuf->Smem18)) ? ctx->Smem18Len : sizeof(outBuf->Smem18);
        outBuf->Smem18Size = ctx->Smem18Len;
        RtlCopyMemory(outBuf->Smem18, ctx->Smem18Va, n);
      }
      outBuf->DpmaifState[0] = ctx->DpmaifReady;
      outBuf->DpmaifState[1] = ctx->DpmaifErr;
      outBuf->DpmaifState[2] = (uint32_t)ctx->DpmaifIrqCount;
      outBuf->DpmaifState[3] = (uint32_t)ctx->LastDpmaifTisr;
      outBuf->DpmaifState[4] = (uint32_t)ctx->LastDpmaifRisr;
      outBuf->DpmaifState[5] = (uint32_t)ctx->WdtIrqCount;
      if (ctx->MmioVa[5] && ctx->MmioLen[5] >= MTK_DPMAIF_PD_AP_IP_BUSY_MASK + 4u) {
        outBuf->DpmaifState[6]  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_MD_DL_BASE + 0x00u);
        outBuf->DpmaifState[7]  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_MD_DL_BASE + 0x04u);
        outBuf->DpmaifState[8]  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0);
        outBuf->DpmaifState[9]  = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_BASE + 0x88u);
        outBuf->DpmaifState[10] = WinModemRead32(ctx, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
        outBuf->DpmaifState[11] = WinModemRead32(ctx, MTK_GEN97MD_REG_TOPCKGEN, MTK_TOPCKGEN_CLK_CFG_13);
      }
      info = sizeof(MTK_GEN97MD_MEM_DUMP);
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
  WDFDEVICE ctrl = NULL;
  WDF_IO_QUEUE_CONFIG qCfg;
  NTSTATUS st;

  if (gControlDevice) return;
  init = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
  if (!init) return;

  RtlInitUnicodeString(&ntName, MTK_GEN97MD_NT_DEVICE_NAME);
  st = WdfDeviceInitAssignName(init, &ntName);
  if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return; }

  st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &ctrl);
  if (!NT_SUCCESS(st)) return;

  RtlInitUnicodeString(&dosName, MTK_GEN97MD_DOS_DEVICE_NAME);
  st = WdfDeviceCreateSymbolicLink(ctrl, &dosName);
  if (!NT_SUCCESS(st)) { WdfObjectDelete(ctrl); return; }

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
  qCfg.EvtIoDeviceControl = EvtControlIoDeviceControl;
  st = WdfIoQueueCreate(ctrl, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
  if (!NT_SUCCESS(st)) { WdfObjectDelete(ctrl); return; }

  WdfControlFinishInitializing(ctrl);
  gControlDevice = ctrl;
}

/* ==================== PnP PrepareHardware / ReleaseHardware ==================== */

static NTSTATUS NTAPI EvtDevicePrepareHardware(WDFDEVICE Device,
                                               WDFCMRESLIST ResourcesRaw,
                                               WDFCMRESLIST ResourcesTranslated) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
  ULONG i, memIdx = 0u, irqIdx = 0u;
  PHYSICAL_ADDRESS pa;
  MBB_DEVICE_MBIM_PARAMETERS mbimParams;
  uint64_t cd = 0u, bs = 0u;
  NTSTATUS st;

  ctx->DiagStage = 10u;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);

  for (i = 0u; i < count; ++i) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
    if (!desc) continue;
    if (desc->Type == CmResourceTypeMemory && memIdx < 6u) {
      ctx->MmioVa[memIdx] = (volatile UCHAR *)MmMapIoSpaceEx(
          desc->u.Memory.Start, desc->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
      if (!ctx->MmioVa[memIdx]) {
        ctx->LastNtStatus = STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
      }
      ctx->MmioLen[memIdx] = desc->u.Memory.Length;
      ctx->MappedMmioCount++;
      memIdx++;
    } else if (desc->Type == CmResourceTypeInterrupt && irqIdx < 4u) {
      WDF_INTERRUPT_CONFIG iCfg;
      if (irqIdx == 2u) {
        WDF_INTERRUPT_CONFIG_INIT(&iCfg, EvtWdtIsr, NULL);
      } else if (irqIdx == 3u) {
        WDF_INTERRUPT_CONFIG_INIT(&iCfg, EvtDpmaifIsr, EvtDpmaifDpc);
      } else {
        WDF_INTERRUPT_CONFIG_INIT(&iCfg, EvtModemIsr, EvtModemDpc);
      }
      iCfg.InterruptRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
      iCfg.InterruptTranslated = desc;
      st = WdfInterruptCreate(Device, &iCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupts[irqIdx]);
      if (NT_SUCCESS(st)) {
        ctx->ConnectedIrqCount++;
        irqIdx++;
      }
    }
  }

  /* Inspect LK ccci_tag_mem: probe live MT6789 address (0xBF7F0000) first, fallback 0xBFDF0000.
   * CRITICAL ARM64 FIX: Use PAGE_READONLY (Normal Cacheable, matching UEFI EfiReservedMemoryType
   * WRITE_BACK!) instead of PAGE_NOCACHE (Device-nGnRnE), and copy to a Normal NonPaged snapshot
   * buffer so all tag & 4-byte-aligned nc_smem_layout reads are 100% cache-coherent and alignment-safe. */
  {
    static const uint32_t kTagCands[2] = { MTK_GEN97MD_PA_CCCI_TAG_MEM_LIVE, MTK_GEN97MD_PA_CCCI_TAG_MEM };
    ULONG ci;
    PUCHAR snap = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_GEN97MD_SZ_CCCI_TAG_MEM, MTK_GEN97MD_POOL_TAG);
    for (ci = 0u; ci < 2u; ++ci) {
      uint32_t tagVer = 0u, tagCnt = 0u;
      PUCHAR va;
      const uint8_t *scanPtr;
      pa.QuadPart = (LONGLONG)kTagCands[ci];
      va = (PUCHAR)MmMapIoSpaceEx(pa, MTK_GEN97MD_SZ_CCCI_TAG_MEM, PAGE_READONLY);
      if (!va) continue;
      if (snap) {
        RtlCopyMemory(snap, va, MTK_GEN97MD_SZ_CCCI_TAG_MEM);
        scanPtr = snap;
      } else {
        scanPtr = va;
      }
      tagCnt = MtkCcciTagScan(scanPtr, MTK_GEN97MD_SZ_CCCI_TAG_MEM, &tagVer);
      if (tagCnt > 0u) {
        ctx->TagPa       = kTagCands[ci];
        ctx->TagMemVa    = va;
        ctx->TagMemLen   = MTK_GEN97MD_SZ_CCCI_TAG_MEM;
        ctx->TagSnapshot = snap;
        ctx->TagCount    = tagCnt;
        ctx->TagVersion  = tagVer;
        snap = NULL;
        break;
      }
      MmUnmapIoSpace(va, MTK_GEN97MD_SZ_CCCI_TAG_MEM);
    }
    if (snap) ExFreePoolWithTag(snap, MTK_GEN97MD_POOL_TAG);
  }

  if (ctx->TagMemVa) {
    const uint8_t *tagSrc = ctx->TagSnapshot ? ctx->TagSnapshot : ctx->TagMemVa;
    uint32_t smemOff = 0u, smemSz = 0u, cacheOffVal = MTK_GEN97MD_BANK4_CACHE_OFF;
    MTK_LK_SMEM_REGION reg;
    uint32_t regMdPa = 0u;

    /* 1. Bank4 NC total size from smem_layout */
    ctx->Core.smem_nc_md_pa = MTK_GEN97MD_BANK4_BASE;
    if (MtkCcciTagFind(tagSrc, ctx->TagMemLen, "smem_layout", &smemOff, &smemSz) &&
        smemSz >= sizeof(MTK_LK_SMEM_LAYOUT)) {
      MTK_LK_SMEM_LAYOUT lay;
      RtlCopyMemory(&lay, tagSrc + smemOff, sizeof(lay));
      ctx->Core.smem_nc_size = (lay.total_smem_size != 0u) ? lay.total_smem_size : lay.ap_md1_smem_size;
    }

    /* 2. Bank4 Cacheable offset & size from LK tags */
    if (MtkCcciTagFind(tagSrc, ctx->TagMemLen, "md1_smem_cahce_offset", &smemOff, &smemSz) &&
        smemSz >= 4u) {
      RtlCopyMemory(&cacheOffVal, tagSrc + smemOff, 4u);
    }
    ctx->Core.smem_c_md_pa = MTK_GEN97MD_BANK4_BASE + cacheOffVal;
    ctx->Core.smem_c_size  = 0x016A0000u; /* live MT6789 LK default */
    if (MtkCcciTagFind(tagSrc, ctx->TagMemLen, "c_smem_layout", &smemOff, &smemSz) &&
        smemSz >= sizeof(MTK_LK_SMEM_REGION)) {
      uint32_t cnt = smemSz / (uint32_t)sizeof(MTK_LK_SMEM_REGION), k, maxEnd = 0u;
      for (k = 0u; k < cnt; ++k) {
        MTK_LK_SMEM_REGION cr;
        RtlCopyMemory(&cr, tagSrc + smemOff + k * (uint32_t)sizeof(MTK_LK_SMEM_REGION), sizeof(cr));
        if (cr.offset + cr.size > maxEnd) maxEnd = cr.offset + cr.size;
      }
      if (maxEnd > 0u) ctx->Core.smem_c_size = maxEnd;
    }

    /* 3. Dynamic nc_smem_layout user IDs (handles live +0x800000 shift!)
     *    Map Bank4 NC SMEM with PAGE_WRITECOMBINE (ARM64 Normal Non-Cacheable = Linux ioremap_wc)
     *    so MD1 DMA sees writes immediately AND unaligned byte/ring copies never fault. */
    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_RAW_DBM, &reg, &regMdPa)) {
      ctx->Core.nbtr_md_pa = regMdPa;
      ctx->Core.nbtr_size  = reg.size;
      if (reg.base_ap_view_phy != 0ULL && reg.size >= 8u) {
        ULONG mapLen = (reg.size > 0x4000u) ? 0x4000u : reg.size;
        pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
        ctx->NbtrVa = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
        if (ctx->NbtrVa) ctx->NbtrLen = mapLen;
      }
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_RAW_RUNTIME, &reg, &regMdPa)) {
      ctx->Core.runtime_data_md_pa = regMdPa;
      if (reg.base_ap_view_phy != 0ULL && reg.size >= MTK_GEN97MD_SMEM_NC_SZ_RUNTIME) {
        ULONG mapLen = (reg.size > 0x2000u) ? 0x2000u : reg.size;
        ctx->RuntimeApPa = (ULONG)reg.base_ap_view_phy;
        pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
        ctx->RuntimeVa = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
        if (ctx->RuntimeVa) ctx->RuntimeLen = mapLen;
      }
    } else {
      ctx->Core.runtime_data_md_pa = MTK_GEN97MD_BANK4_BASE + MTK_GEN97MD_SMEM_NC_OFF_RUNTIME;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_RAW_MDSS_DBG, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size >= 0xB0u) {
      ULONG mapLen = (reg.size > 0x1000u) ? 0x1000u : reg.size;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->MdssDbgVa = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->MdssDbgVa) ctx->MdssDbgLen = mapLen;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, 12u, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size > 0u) {
      ULONG mapLen = (reg.size > 0x10000u) ? 0x10000u : reg.size;
      ctx->ExSmemApPa = (ULONG)reg.base_ap_view_phy;
      ctx->ExSmemMdPa = regMdPa;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->ExSmemVa = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->ExSmemVa) ctx->ExSmemLen = mapLen;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, 16u, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size > 0u) {
      ULONG mapLen = (reg.size > 0x8000u) ? 0x8000u : reg.size;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem16Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem16Va) ctx->Smem16Len = mapLen;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, 18u, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size > 0u) {
      ULONG mapLen = (reg.size > 0xC000u) ? 0xC000u : reg.size;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem18Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem18Va) ctx->Smem18Len = mapLen;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_CCISM_MCU, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size >= MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU) {
      ULONG mapLen = (reg.size > 0x00400000u) ? 0x00400000u : reg.size;
      ctx->CcismApPa = (ULONG)reg.base_ap_view_phy;
      ctx->CcismMdPa = regMdPa;
      ctx->CcismSize = reg.size;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->SmemNcVa = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->SmemNcVa) {
        ctx->SmemNcLen = mapLen;
        if (MtkGen97ModemInitGen97Rings(ctx->SmemNcVa, mapLen, ctx->CcifQPtr, ctx->CcifQSize)) {
          ctx->RingsReady = 1u;
        }
      }
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_CCISM_MCU_EXP, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size >= MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU_EXP) {
      ULONG mapLen = (reg.size > 0x00100000u) ? 0x00100000u : reg.size;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem20Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem20Va) {
        ctx->Smem20Len = mapLen;
        (void)MtkGen97ModemInitGen97ExpRings(ctx->Smem20Va, mapLen);
      }
    }

    if (MtkCcciFindSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_RAW_AMMS_POS, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size > 0u) {
      ULONG mapLen = (reg.size > 0x00100000u) ? 0x00100000u : reg.size;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem41Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem41Va) ctx->Smem41Len = mapLen;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_DPMAIF_UL_SMEM, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size >= MTK_DPMAIF_SMEM_UL_MIN_BYTES) {
      ULONG mapLen = (reg.size > 0x00800000u) ? 0x00800000u : reg.size;
      ctx->Smem42MdPa = regMdPa;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem42Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem42Va) ctx->Smem42Len = mapLen;
    }

    if (MtkCcciFindSmemUser(tagSrc, ctx->TagMemLen, MTK_GEN97MD_SMEM_USER_RAW_MD_CONSYS, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size > 0u) {
      ULONG mapLen = (reg.size > 0x00100000u) ? 0x00100000u : reg.size;
      ctx->Smem22ApPa = (ULONG)reg.base_ap_view_phy;
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem22Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem22Va) ctx->Smem22Len = mapLen;
    }

    if (MtkCcciFindNcSmemUser(tagSrc, ctx->TagMemLen, 7u, &reg, &regMdPa) &&
        reg.base_ap_view_phy != 0ULL && reg.size > 0u) {
      ULONG mapLen = 0x2000u; /* SMEM 7 (4 KiB) + SMEM 8 (4 KiB) contiguous */
      pa.QuadPart = (LONGLONG)reg.base_ap_view_phy;
      ctx->Smem78Va = (PUCHAR)MmMapIoSpaceEx(pa, mapLen, PAGE_READWRITE | PAGE_WRITECOMBINE);
      if (ctx->Smem78Va) ctx->Smem78Len = mapLen;
    }
  }

  /* Map GPIO read-only for genuine live SIM1_GPIO23 / SIM2_GPIO24 DIN reads (ZERO writes!) */
  pa.QuadPart = (LONGLONG)MTK_GEN97MD_PA_GPIO;
  ctx->GpioRoVa = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READONLY | PAGE_NOCACHE);
  if (ctx->GpioRoVa) {
    uint32_t din0;
    ctx->GpioRoLen = 0x1000u;
    din0 = READ_REGISTER_ULONG((volatile ULONG *)(ctx->GpioRoVa + MTK_GEN97MD_GPIO_DIN_BASE));
    ctx->Core.sim.sim1_tray_present = (uint8_t)((din0 >> MTK_GEN97MD_GPIO_SIM1_HOT_PLUG) & 1u);
    ctx->Core.sim.sim2_tray_present = (uint8_t)((din0 >> MTK_GEN97MD_GPIO_SIM2_HOT_PLUG) & 1u);
  }

  /* Map SCPSYS (0x10006000) & INFRACFG_AO (0x10001000) for MD1-only PowerCycleAndArm */
  pa.QuadPart = (LONGLONG)MTK_GEN97MD_PA_SPM_SCPSYS;
  ctx->ScpsysVa = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
  if (ctx->ScpsysVa) ctx->ScpsysLen = 0x1000u;
  pa.QuadPart = (LONGLONG)MTK_GEN97MD_PA_INFRACFG_AO;
  ctx->InfracfgVa = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
  if (ctx->InfracfgVa) ctx->InfracfgLen = 0x1000u;
  pa.QuadPart = (LONGLONG)MTK_GEN97MD_PA_TOPCKGEN;
  ctx->TopckgenVa = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
  if (ctx->TopckgenVa) ctx->TopckgenLen = 0x1000u;

  /* Map MD_CCIF4 (0x1024D000) for PCCIF4 ACK cleanup (ccci_ccif.ko:ccif_set_clk_off) */
  pa.QuadPart = (LONGLONG)MTK_GEN97MD_PA_MD_CCIF4;
  ctx->MdCcif4Va = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
  if (ctx->MdCcif4Va) ctx->MdCcif4Len = 0x1000u;

  /* Program INFRACFG_AO+0x39C (CONSYS_MCIF_EMI_REMAP) immediately so running ConnSys/Wi-Fi
   * maps its MCIF window to SMEM 22 (0x8D600000) instead of invalid PA 0x00000000! */
  if (ctx->InfracfgVa && ctx->Smem22ApPa != 0u) {
    uint32_t old39c = WinModemRead32(ctx, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CONSYS_MCIF_REMAP);
    uint32_t new39c = (old39c & ~MTK_GEN97MD_IFRAO_CONSYS_REMAP_MASK) |
                      ((ctx->Smem22ApPa >> 16) & MTK_GEN97MD_IFRAO_CONSYS_REMAP_MASK);
    WinModemWrite32(ctx, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CONSYS_MCIF_REMAP, new39c);
  }

  pa.QuadPart = (LONGLONG)MTK_GEN97MD_PA_MD_MEM_USAGE;
  ctx->MkimgHdrVa = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READONLY);
  if (ctx->MkimgHdrVa) {
    MTK_GEN97MD_MKIMG_HDR mh;
    ctx->MkimgHdrLen = 0x1000u;
    if (MtkGen97ModemParseMkimgHeader(ctx->MkimgHdrVa, 512u, &mh)) {
      ctx->MkimgMagic = mh.magic;
      ctx->MkimgDsize = mh.dsize;
      RtlCopyMemory(ctx->MkimgName, mh.name, 32u);
      ctx->MkimgName[32] = 0;
    }
  }

  {
    uint32_t s0 = 0u, s1 = 0u, fl[3] = { 0u, 0u, 0u };
    if (MtkGen97ModemQueryBootStatusEx(&ctx->Ops, &cd, &s0, &s1, fl)) {
      ctx->SmcCheckDone     = (ULONG)cd;
      ctx->SmcBootSta0      = s0;
      ctx->SmcBootSta1      = s1;
      ctx->SmcBootStatus    = s0;
      ctx->SmcCheckFlags[0] = fl[0];
      ctx->SmcCheckFlags[1] = fl[1];
      ctx->SmcCheckFlags[2] = fl[2];
    }
  }
  UNREFERENCED_PARAMETER(bs);

  MBB_DEVICE_MBIM_PARAMETERS_INIT(&mbimParams, MbbMbimVersion1Dot0, MTK_GEN97MD_MBIM_MAX_FRAG,
                                  MbbMbimExtendedVersion1Dot0);
  MbbDeviceSetMbimParameters(Device, &mbimParams);

  ctx->Running = 1u;
  gActiveModemCtx = ctx;
  WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));

  ctx->DiagStage = 20u;
  ctx->LastNtStatus = STATUS_SUCCESS;
  WriteDiagDword(L"DiagStage", ctx->DiagStage);
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  ULONG i;
  UNREFERENCED_PARAMETER(ResourcesTranslated);

  ctx->Running = 0u;
  ctx->RingsReady = 0u;
  if (ctx->DpmaifReady && ctx->MmioVa[4] && ctx->MmioVa[5]) {
    ctx->DpmaifReady = 0u;
    KeFlushQueuedDpcs();
    (void)MtkGen97ModemDpmaifStopHw(&ctx->Ops, &ctx->Core);
  }
  if (ctx->PollTimer) WdfTimerStop(ctx->PollTimer, TRUE);
  if (ctx->IdlePollTimer) WdfTimerStop(ctx->IdlePollTimer, TRUE);
  if (gActiveModemCtx == ctx) gActiveModemCtx = NULL;

  for (i = 0u; i < 6u; ++i) {
    if (ctx->MmioVa[i]) {
      MmUnmapIoSpace((PVOID)ctx->MmioVa[i], ctx->MmioLen[i]);
      ctx->MmioVa[i] = NULL;
      ctx->MmioLen[i] = 0u;
    }
  }
  if (ctx->GpioRoVa)   { MmUnmapIoSpace((PVOID)ctx->GpioRoVa, ctx->GpioRoLen); ctx->GpioRoVa = NULL; }
  if (ctx->ScpsysVa)   { MmUnmapIoSpace((PVOID)ctx->ScpsysVa, ctx->ScpsysLen); ctx->ScpsysVa = NULL; }
  if (ctx->InfracfgVa) { MmUnmapIoSpace((PVOID)ctx->InfracfgVa, ctx->InfracfgLen); ctx->InfracfgVa = NULL; }
  if (ctx->TopckgenVa) { MmUnmapIoSpace((PVOID)ctx->TopckgenVa, ctx->TopckgenLen); ctx->TopckgenVa = NULL; }
  if (ctx->MdCcif4Va)  { MmUnmapIoSpace((PVOID)ctx->MdCcif4Va, ctx->MdCcif4Len); ctx->MdCcif4Va = NULL; }
  if (ctx->SmemNcVa)   { MmUnmapIoSpace(ctx->SmemNcVa, ctx->SmemNcLen); ctx->SmemNcVa = NULL; }
  if (ctx->RuntimeVa)  { MmUnmapIoSpace(ctx->RuntimeVa, ctx->RuntimeLen); ctx->RuntimeVa = NULL; }
  if (ctx->NbtrVa)     { MmUnmapIoSpace(ctx->NbtrVa, ctx->NbtrLen); ctx->NbtrVa = NULL; }
  if (ctx->MdssDbgVa)  { MmUnmapIoSpace(ctx->MdssDbgVa, ctx->MdssDbgLen); ctx->MdssDbgVa = NULL; }
  if (ctx->ExSmemVa)   { MmUnmapIoSpace(ctx->ExSmemVa, ctx->ExSmemLen); ctx->ExSmemVa = NULL; }
  if (ctx->Smem16Va)   { MmUnmapIoSpace(ctx->Smem16Va, ctx->Smem16Len); ctx->Smem16Va = NULL; }
  if (ctx->Smem18Va)   { MmUnmapIoSpace(ctx->Smem18Va, ctx->Smem18Len); ctx->Smem18Va = NULL; }
  if (ctx->Smem20Va)   { MmUnmapIoSpace(ctx->Smem20Va, ctx->Smem20Len); ctx->Smem20Va = NULL; }
  if (ctx->Smem22Va)   { MmUnmapIoSpace(ctx->Smem22Va, ctx->Smem22Len); ctx->Smem22Va = NULL; }
  if (ctx->Smem78Va)   { MmUnmapIoSpace(ctx->Smem78Va, ctx->Smem78Len); ctx->Smem78Va = NULL; }
  if (ctx->Smem41Va)   { MmUnmapIoSpace(ctx->Smem41Va, ctx->Smem41Len); ctx->Smem41Va = NULL; }
  if (ctx->Smem42Va)   { MmUnmapIoSpace(ctx->Smem42Va, ctx->Smem42Len); ctx->Smem42Va = NULL; }
  if (ctx->TagMemVa)    { MmUnmapIoSpace(ctx->TagMemVa, ctx->TagMemLen); ctx->TagMemVa = NULL; }
  if (ctx->TagSnapshot) { ExFreePoolWithTag(ctx->TagSnapshot, MTK_GEN97MD_POOL_TAG); ctx->TagSnapshot = NULL; }
  if (ctx->MkimgHdrVa)  { MmUnmapIoSpace(ctx->MkimgHdrVa, ctx->MkimgHdrLen); ctx->MkimgHdrVa = NULL; }
  FreeDpmaifRings(ctx);
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtPnpDeviceCleanup(WDFOBJECT Object) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx((WDFDEVICE)Object);
  if (gActiveModemCtx == ctx) gActiveModemCtx = NULL;
  if (ctx->MbimFifo)       { ExFreePoolWithTag(ctx->MbimFifo, MTK_GEN97MD_POOL_TAG); ctx->MbimFifo = NULL; }
  if (ctx->FsFifo)         { ExFreePoolWithTag(ctx->FsFifo, MTK_GEN97MD_POOL_TAG); ctx->FsFifo = NULL; }
  if (ctx->RingRxScratch)  { ExFreePoolWithTag(ctx->RingRxScratch, MTK_GEN97MD_POOL_TAG); ctx->RingRxScratch = NULL; }
  if (ctx->RingTxScratch)       { ExFreePoolWithTag(ctx->RingTxScratch, MTK_GEN97MD_POOL_TAG); ctx->RingTxScratch = NULL; }
  if (ctx->MbimIndScratch)      { ExFreePoolWithTag(ctx->MbimIndScratch, MTK_GEN97MD_POOL_TAG); ctx->MbimIndScratch = NULL; }
  if (ctx->Md1DrdiBuf)          { ExFreePoolWithTag(ctx->Md1DrdiBuf, MTK_GEN97MD_POOL_TAG); ctx->Md1DrdiBuf = NULL; }
  if (ctx->DpmaifTxAssembleBuf) { ExFreePoolWithTag(ctx->DpmaifTxAssembleBuf, MTK_GEN97MD_POOL_TAG); ctx->DpmaifTxAssembleBuf = NULL; }
  if (ctx->DpmaifSwRxSlots)     { ExFreePoolWithTag(ctx->DpmaifSwRxSlots, MTK_GEN97MD_POOL_TAG); ctx->DpmaifSwRxSlots = NULL; }
  if (InterlockedDecrement(&gPnpDeviceCount) <= 0 && gControlDevice) {
    WDFDEVICE ctrl = gControlDevice;
    gControlDevice = NULL;
    WdfObjectDelete(ctrl);
  }
}

/* ==================== DriverEntry & EvtDriverDeviceAdd ==================== */

static NTSTATUS NTAPI EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  UNREFERENCED_PARAMETER(PreviousState);
  ctx->Running = 1u;
  ctx->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
  InterlockedExchange(&ctx->DisplayOff, 0);
  if (!ctx->ConsoleCallback) {
    (VOID)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
                                         &gModemConsoleDisplayGuid, OnModemPowerSetting, ctx, &ctx->ConsoleCallback);
  }
  if (ctx->PollTimer) WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState) {
  PMTK_GEN97MD_DEVICE_CTX ctx = GetModemDevCtx(Device);
  if (ctx->ConsoleCallback) {
    (VOID)PoUnregisterPowerSettingCallback(ctx->ConsoleCallback);
    ctx->ConsoleCallback = NULL;
  }
  ctx->Running = 0u;
  if (ctx->PollTimer) WdfTimerStop(ctx->PollTimer, TRUE);
  if (ctx->IdlePollTimer) WdfTimerStop(ctx->IdlePollTimer, TRUE);
  /* Only tear down DPMAIF hardware on final D3 (shutdown/remove). Transient S0ix D3
   * transitions must preserve DPMAIF rings so 4G LTE data resumes cleanly in D0Entry! */
  if (TargetState == WdfPowerDeviceD3Final && ctx->DpmaifReady && ctx->MmioVa[4] && ctx->MmioVa[5]) {
    ctx->DpmaifReady = 0u;
    KeFlushQueuedDpcs();
    (void)MtkGen97ModemDpmaifStopHw(&ctx->Ops, &ctx->Core);
  } else {
    KeFlushQueuedDpcs();
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDFDEVICE device = NULL;
  PMTK_GEN97MD_DEVICE_CTX ctx;
  MBB_DEVICE_CONFIG mbbCfg;
  WDF_TIMER_CONFIG tCfg;
  WDF_OBJECT_ATTRIBUTES tAttrs;
  NTSTATUS st;

  WriteDiagDword(L"DiagStage", 1u);

  st = NetDeviceInitConfig(DeviceInit);
  if (!NT_SUCCESS(st)) { WriteDiagDword(L"DiagStatus", (ULONG)st); return st; }

  st = MbbDeviceInitConfig(DeviceInit);
  if (!NT_SUCCESS(st)) { WriteDiagDword(L"DiagStatus", (ULONG)st); return st; }

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
  pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
  pnp.EvtDeviceD0Entry         = EvtDeviceD0Entry;
  pnp.EvtDeviceD0Exit          = EvtDeviceD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_GEN97MD_DEVICE_CTX);
  attrs.EvtCleanupCallback = EvtPnpDeviceCleanup;
  st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(st)) { WriteDiagDword(L"DiagStatus", (ULONG)st); return st; }
  InterlockedIncrement(&gPnpDeviceCount);

  ctx = GetModemDevCtx(device);
  RtlZeroMemory(ctx, sizeof(*ctx));
  ctx->Device = device;
  MtkGen97ModemStateInit(&ctx->Core);
  ctx->Ops.ctx          = ctx;
  ctx->Ops.mmio_read32  = WinModemRead32;
  ctx->Ops.mmio_write32 = WinModemWrite32;
  ctx->Ops.smc_call       = WinModemSmcCall;
  ctx->Ops.delay_us       = WinModemDelayUs;
  ctx->Ops.amms_drdi_copy = WinModemAmmsDrdiCopy;

  ctx->MbimFifo = (MTK_MBIM_RESP_SLOT *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(MTK_MBIM_RESP_SLOT) * MTK_GEN97MD_MBIM_QUEUE_SLOTS, MTK_GEN97MD_POOL_TAG);
  ctx->FsFifo = (MTK_MD_FS_REQ_SLOT *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(MTK_MD_FS_REQ_SLOT) * MTK_GEN97MD_FS_QUEUE_SLOTS, MTK_GEN97MD_POOL_TAG);
  ctx->RingRxScratch       = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_GEN97MD_RING_SCRATCH_SZ, MTK_GEN97MD_POOL_TAG);
  ctx->RingTxScratch       = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_GEN97MD_RING_SCRATCH_SZ, MTK_GEN97MD_POOL_TAG);
  ctx->MbimIndScratch      = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 512u, MTK_GEN97MD_POOL_TAG);
  ctx->DpmaifTxAssembleBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, MTK_DPMAIF_RX_BUF_STRIDE, MTK_GEN97MD_POOL_TAG);
  ctx->DpmaifSwRxSlots     = (MTK_DPMAIF_SW_RX_SLOT *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(MTK_DPMAIF_SW_RX_SLOT) * MTK_DPMAIF_SW_RX_SLOTS, MTK_GEN97MD_POOL_TAG);
  if (!ctx->MbimFifo || !ctx->FsFifo || !ctx->RingRxScratch || !ctx->RingTxScratch ||
      !ctx->MbimIndScratch || !ctx->DpmaifTxAssembleBuf || !ctx->DpmaifSwRxSlots) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfSpinLockCreate(&attrs, &ctx->Lock);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfSpinLockCreate(&attrs, &ctx->DpmaifLock);
  if (!NT_SUCCESS(st)) return st;

  WDF_TIMER_CONFIG_INIT(&tCfg, EvtModemPollTimer);
  tCfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
  tAttrs.ParentObject = device;
  tAttrs.ExecutionLevel = WdfExecutionLevelDispatch;
  st = WdfTimerCreate(&tCfg, &tAttrs, &ctx->PollTimer);
  if (!NT_SUCCESS(st)) return st;

  WDF_TIMER_CONFIG_INIT(&tCfg, EvtModemPollTimer);
  tCfg.AutomaticSerialization = FALSE;
  tCfg.TolerableDelay = 100;
  WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
  tAttrs.ParentObject = device;
  tAttrs.ExecutionLevel = WdfExecutionLevelDispatch;
  st = WdfTimerCreate(&tCfg, &tAttrs, &ctx->IdlePollTimer);
  if (!NT_SUCCESS(st)) return st;

  MBB_DEVICE_CONFIG_INIT(&mbbCfg,
                         EvtMbbDeviceSendMbimFragment,
                         EvtMbbDeviceReceiveMbimFragment,
                         EvtMbbDeviceSendDssData,
                         EvtMbbDeviceCreateAdapter);
  st = MbbDeviceInitialize(device, &mbbCfg);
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
    WDFDEVICE ctrl = gControlDevice;
    gControlDevice = NULL;
    WdfObjectDelete(ctrl);
  }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG cfg;
  WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
  cfg.EvtDriverUnload = EvtDriverUnload;
  cfg.DriverPoolTag   = MTK_GEN97MD_POOL_TAG;
  return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
