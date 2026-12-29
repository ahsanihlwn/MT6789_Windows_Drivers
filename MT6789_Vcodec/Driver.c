/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Windows 11 ARM64 KMDF 1.33 Driver for MediaTek MT6789 Hardware Video Codec
 * (VDEC + VENC, ACPI\SANI0010, \_SB.VCD0, \\.\MtkVcodec).
 *
 * Strictly disjoint MMIO & GICv3 IRQ ownership (zero overlap with GPU0/WCN0/AUD0/CAM0).
 * Modern Standby / S0-idle ready: engine clocks are demand-gated in D0 and gated OFF
 * on D0Exit and S0 idle (1500 ms).
 */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkwdf"
#include <wdf.h>
#include <initguid.h>
#include "VcodecCore/MtkVcodecCore.h"
#include "MtkVcodecIoctl.h"

#define MTK_VCODEC_POOL_TAG             'dcVM'
#define MTK_VCODEC_DEFAULT_DMA_BYTES    (4u * 1024u * 1024u) /* 4 MiB <4 GiB arena */
#define MTK_VCODEC_MIN_DMA_BYTES        (1u * 1024u * 1024u) /* 1 MiB fallback */
#define MTK_VCODEC_MAX_XFER_BYTES       (1u * 1024u * 1024u)

typedef struct _MTK_VCODEC_DEVICE_CTX {
  WDFDEVICE     Device;
  WDFWAITLOCK   HwLock;

  /* 4 disjoint MMIO windows matching Vcodec.asl _CRS */
  PUCHAR        BankVa[MTK_VCODEC_BANK_COUNT];
  ULONG         BankLen[MTK_VCODEC_BANK_COUNT];
  PHYSICAL_ADDRESS BankPa[MTK_VCODEC_BANK_COUNT];

  /* 2 disjoint GICv3 interrupts: 0 = VDEC (GSIV 490), 1 = VENC (GSIV 374) */
  WDFINTERRUPT  VdecInterrupt;
  WDFINTERRUPT  VencInterrupt;
  ULONG         VdecIrqGsiv;
  ULONG         VencIrqGsiv;

  /* IRQ completion events & latched results */
  KEVENT        VdecIrqEvent;
  KEVENT        VencIrqEvent;
  MTK_VDEC_IRQ_RESULT LastVdecIrq;
  MTK_VENC_IRQ_RESULT LastVencIrq;
  volatile LONG VdecIrqCount;
  volatile LONG VencIrqCount;

  /* Contiguous <4 GiB physical DMA arena (non-coherent _CCA=0 -> MmWriteCombined) */
  PVOID         DmaArenaVa;
  PHYSICAL_ADDRESS DmaArenaPa;
  ULONG         DmaArenaBytes;

  /* Power & clock tracking (ActiveClockMask read atomically by DIRQL ISRs) */
  volatile LONG ActiveClockMask;
  volatile LONG InD0;
  volatile LONG D0EntryCount;
  volatile LONG D0ExitCount;

  MTK_VCODEC_MMIO_OPS MmioOps;
} MTK_VCODEC_DEVICE_CTX, *PMTK_VCODEC_DEVICE_CTX;

typedef struct _MTK_VCODEC_DMA_SLOT {
  PVOID            Va;
  PHYSICAL_ADDRESS Pa;
  ULONG            Bytes;
} MTK_VCODEC_DMA_SLOT;

typedef struct _MTK_VCODEC_FILE_CTX {
  MTK_VCODEC_DMA_SLOT Slots[MTK_VCODEC_MAX_DMA_SLOTS];
} MTK_VCODEC_FILE_CTX, *PMTK_VCODEC_FILE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_VCODEC_DEVICE_CTX, MtkVcodecGetCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_VCODEC_FILE_CTX, MtkVcodecGetFileCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD MtkVcodecEvtDeviceAdd;
EVT_WDF_FILE_CLOSE MtkVcodecEvtFileClose;
EVT_WDF_DEVICE_PREPARE_HARDWARE MtkVcodecEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE MtkVcodecEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY MtkVcodecEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT MtkVcodecEvtD0Exit;
EVT_WDF_INTERRUPT_ISR MtkVcodecVdecIsr;
EVT_WDF_INTERRUPT_DPC MtkVcodecVdecDpc;
EVT_WDF_INTERRUPT_ISR MtkVcodecVencIsr;
EVT_WDF_INTERRUPT_DPC MtkVcodecVencDpc;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL MtkVcodecEvtIoDeviceControl;

/* ---- Injectable MMIO ops for freestanding MtkVcodecCore ---- */

static uint32_t MtkVcodecMmioRead32(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Offset) {
  PMTK_VCODEC_DEVICE_CTX dev = (PMTK_VCODEC_DEVICE_CTX)Ctx;
  if (!dev || Bank >= MTK_VCODEC_BANK_COUNT || !dev->BankVa[Bank]) {
    return 0u;
  }
  if ((Offset & 3u) != 0u || Offset + 4u > dev->BankLen[Bank]) {
    return 0u;
  }
  return READ_REGISTER_ULONG((volatile ULONG *)(dev->BankVa[Bank] + Offset));
}

static void MtkVcodecMmioWrite32(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Offset, uint32_t Value) {
  PMTK_VCODEC_DEVICE_CTX dev = (PMTK_VCODEC_DEVICE_CTX)Ctx;
  if (!dev || Bank >= MTK_VCODEC_BANK_COUNT || !dev->BankVa[Bank]) {
    return;
  }
  if ((Offset & 3u) != 0u || Offset + 4u > dev->BankLen[Bank]) {
    return;
  }
  WRITE_REGISTER_ULONG((volatile ULONG *)(dev->BankVa[Bank] + Offset), Value);
}

static void MtkVcodecMmioBarrier(void *Ctx) {
  UNREFERENCED_PARAMETER(Ctx);
  KeMemoryBarrier();
#if defined(_M_ARM64) || defined(__aarch64__)
  __dsb(_ARM64_BARRIER_SY);
#endif
}

static VOID MtkVcodecCacheCleanRange(PVOID Va, ULONG Bytes) {
  if (!Va || Bytes == 0u) return;
#if defined(_M_ARM64) || defined(__aarch64__)
  ULONG_PTR p = ((ULONG_PTR)Va) & ~(ULONG_PTR)63u;
  ULONG_PTR end = (ULONG_PTR)Va + (ULONG_PTR)Bytes;
  __dsb(_ARM64_BARRIER_ISH);
  for (; p < end; p += 64u) {
    __asm__ __volatile__("dc cvac, %0" :: "r"(p) : "memory");
  }
  __dsb(_ARM64_BARRIER_SY);
#else
  KeMemoryBarrier();
#endif
}

static VOID MtkVcodecCacheInvalidateRange(PVOID Va, ULONG Bytes) {
  if (!Va || Bytes == 0u) return;
#if defined(_M_ARM64) || defined(__aarch64__)
  ULONG_PTR p = ((ULONG_PTR)Va) & ~(ULONG_PTR)63u;
  ULONG_PTR end = (ULONG_PTR)Va + (ULONG_PTR)Bytes;
  __dsb(_ARM64_BARRIER_SY);
  for (; p < end; p += 64u) {
    __asm__ __volatile__("dc civac, %0" :: "r"(p) : "memory");
  }
  __dsb(_ARM64_BARRIER_SY);
#else
  KeMemoryBarrier();
#endif
}

static void MtkVcodecDelayUs(void *Ctx, uint32_t Microseconds) {
  UNREFERENCED_PARAMETER(Ctx);
  if (Microseconds > 0u) {
    KeStallExecutionProcessor(Microseconds > 50u ? 50u : Microseconds);
  }
}

/* ---- Helpers (caller holds HwLock) ---- */

static VOID MtkVcodecApplyClocksLocked(PMTK_VCODEC_DEVICE_CTX Dev, ULONG EngineMask, BOOLEAN Enable) {
  LONG mask = (LONG)(EngineMask & MTK_VCODEC_ENGINE_BOTH);
  if (!Dev->InD0 || mask == 0) {
    return;
  }
  if (Enable) {
    MtkVcodecClockSet(&Dev->MmioOps, (uint32_t)mask, true);
    MtkVcodecConfigureLarbBypass(&Dev->MmioOps, (uint32_t)mask);
    InterlockedOr(&Dev->ActiveClockMask, mask);
  } else {
    /* Clear ActiveClockMask BEFORE gating clocks OFF so DIRQL ISRs never read gated MMIO */
    InterlockedAnd(&Dev->ActiveClockMask, ~mask);
    MtkVcodecMmioBarrier(Dev);
    MtkVcodecClockSet(&Dev->MmioOps, (uint32_t)mask, false);
  }
}

/* ---- Interrupt Handlers ---- */

BOOLEAN MtkVcodecVdecIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID) {
  UNREFERENCED_PARAMETER(MessageID);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(WdfInterruptGetDevice(Interrupt));
  MTK_VDEC_IRQ_RESULT res;

  if (!dev || !dev->InD0 || !dev->BankVa[MTK_VCODEC_BANK_VDEC_WIN]) {
    return FALSE;
  }
  if ((ReadAcquire(&dev->ActiveClockMask) & (LONG)MTK_VCODEC_ENGINE_VDEC) == 0) {
    return FALSE; /* Never read gated VDEC_MISC MMIO */
  }
  if (!MtkVdecHandleIrq(&dev->MmioOps, &res)) {
    return FALSE;
  }

  dev->LastVdecIrq = res;
  InterlockedIncrement(&dev->VdecIrqCount);
  WdfInterruptQueueDpcForIsr(Interrupt);
  return TRUE;
}

VOID MtkVcodecVdecDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject) {
  UNREFERENCED_PARAMETER(Interrupt);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx((WDFDEVICE)AssociatedObject);
  if (dev) {
    KeSetEvent(&dev->VdecIrqEvent, IO_NO_INCREMENT, FALSE);
  }
}

BOOLEAN MtkVcodecVencIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID) {
  UNREFERENCED_PARAMETER(MessageID);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(WdfInterruptGetDevice(Interrupt));
  MTK_VENC_IRQ_RESULT res;

  if (!dev || !dev->InD0 || !dev->BankVa[MTK_VCODEC_BANK_VENC_SYS]) {
    return FALSE;
  }
  if ((ReadAcquire(&dev->ActiveClockMask) & (LONG)MTK_VCODEC_ENGINE_VENC) == 0) {
    return FALSE; /* Never read gated VENC_SYS MMIO */
  }
  if (!MtkVencHandleIrq(&dev->MmioOps, &res)) {
    return FALSE;
  }

  dev->LastVencIrq = res;
  InterlockedIncrement(&dev->VencIrqCount);
  WdfInterruptQueueDpcForIsr(Interrupt);
  return TRUE;
}

VOID MtkVcodecVencDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject) {
  UNREFERENCED_PARAMETER(Interrupt);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx((WDFDEVICE)AssociatedObject);
  if (dev) {
    KeSetEvent(&dev->VencIrqEvent, IO_NO_INCREMENT, FALSE);
  }
}

/* ---- PnP / Power Callbacks ---- */

NTSTATUS MtkVcodecEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated) {
  UNREFERENCED_PARAMETER(ResourcesRaw);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(Device);
  ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
  ULONG memIndex = 0u;
  ULONG irqIndex = 0u;

  static const ULONGLONG kExpectedPa[MTK_VCODEC_BANK_COUNT] = {
    MTK_VCODEC_PA_VDEC_WIN,
    MTK_VCODEC_PA_VENC_GCON,
    MTK_VCODEC_PA_SMI_LARB7,
    MTK_VCODEC_PA_VENC_SYS
  };
  static const ULONG kExpectedMinLen[MTK_VCODEC_BANK_COUNT] = {
    MTK_VCODEC_LEN_VDEC_WIN,
    MTK_VCODEC_LEN_VENC_GCON,
    MTK_VCODEC_LEN_SMI_LARB7,
    MTK_VCODEC_LEN_VENC_SYS
  };

  for (ULONG i = 0u; i < count; ++i) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
    if (!desc) continue;

    if (desc->Type == CmResourceTypeMemory && memIndex < MTK_VCODEC_BANK_COUNT) {
      if ((ULONGLONG)desc->u.Memory.Start.QuadPart != kExpectedPa[memIndex] ||
          desc->u.Memory.Length < kExpectedMinLen[memIndex]) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
      }
      PVOID va = MmMapIoSpaceEx(desc->u.Memory.Start, desc->u.Memory.Length,
                                PAGE_READWRITE | PAGE_NOCACHE);
      if (!va) {
        return STATUS_INSUFFICIENT_RESOURCES;
      }
      dev->BankVa[memIndex] = (PUCHAR)va;
      dev->BankLen[memIndex] = desc->u.Memory.Length;
      dev->BankPa[memIndex] = desc->u.Memory.Start;
      memIndex++;
    } else if (desc->Type == CmResourceTypeInterrupt) {
      if (irqIndex == 0u) {
        dev->VdecIrqGsiv = desc->u.Interrupt.Vector;
      } else if (irqIndex == 1u) {
        dev->VencIrqGsiv = desc->u.Interrupt.Vector;
      }
      irqIndex++;
    }
  }

  if (memIndex != MTK_VCODEC_BANK_COUNT || irqIndex < 2u) {
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }

  /* Allocate contiguous <4 GiB physical DMA arena for non-coherent SMI LARB4/LARB7 bypass */
  PHYSICAL_ADDRESS lowAddr, highAddr, boundary;
  lowAddr.QuadPart = 0x00100000LL;
  highAddr.QuadPart = 0xFFFFFFFFLL;
  boundary.QuadPart = 0LL;

  ULONG trySizes[3] = {
    MTK_VCODEC_DEFAULT_DMA_BYTES,
    2u * 1024u * 1024u,
    MTK_VCODEC_MIN_DMA_BYTES
  };
  for (ULONG s = 0u; s < 3u; ++s) {
    PVOID mem = MmAllocateContiguousMemorySpecifyCache(
        trySizes[s], lowAddr, highAddr, boundary, MmWriteCombined);
    if (mem) {
      PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(mem);
      if (MtkVcodecValidateJobDma((uint64_t)pa.QuadPart, trySizes[s], 0xFFFu)) {
        RtlZeroMemory(mem, trySizes[s]);
        MtkVcodecMmioBarrier(dev);
        dev->DmaArenaVa = mem;
        dev->DmaArenaPa = pa;
        dev->DmaArenaBytes = trySizes[s];
        break;
      }
      MmFreeContiguousMemorySpecifyCache(mem, trySizes[s], MmWriteCombined);
    }
  }
  if (!dev->DmaArenaVa) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  return STATUS_SUCCESS;
}

NTSTATUS MtkVcodecEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated) {
  UNREFERENCED_PARAMETER(ResourcesTranslated);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(Device);

  if (dev->DmaArenaVa) {
    MmFreeContiguousMemorySpecifyCache(dev->DmaArenaVa, dev->DmaArenaBytes, MmWriteCombined);
    dev->DmaArenaVa = NULL;
    dev->DmaArenaBytes = 0u;
    dev->DmaArenaPa.QuadPart = 0LL;
  }

  for (ULONG i = 0u; i < MTK_VCODEC_BANK_COUNT; ++i) {
    if (dev->BankVa[i]) {
      MmUnmapIoSpace(dev->BankVa[i], dev->BankLen[i]);
      dev->BankVa[i] = NULL;
      dev->BankLen[i] = 0u;
    }
  }

  return STATUS_SUCCESS;
}

NTSTATUS MtkVcodecEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState) {
  UNREFERENCED_PARAMETER(PreviousState);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(Device);

  WdfWaitLockAcquire(dev->HwLock, NULL);
  InterlockedExchange(&dev->InD0, 1);
  InterlockedIncrement(&dev->D0EntryCount);

  /* Briefly ungate both engines to guarantee SMI_LARB4 (0..11) & SMI_LARB7 (0..8)
   * physical DMA bypass (MMU_EN=0) is intact after boot or D3 resume, then gate OFF
   * for zero idle clock waste until a job runs. */
  MtkVcodecApplyClocksLocked(dev, MTK_VCODEC_ENGINE_BOTH, TRUE);
  MtkVcodecApplyClocksLocked(dev, MTK_VCODEC_ENGINE_BOTH, FALSE);

  WdfWaitLockRelease(dev->HwLock);
  return STATUS_SUCCESS;
}

NTSTATUS MtkVcodecEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState) {
  UNREFERENCED_PARAMETER(TargetState);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(Device);

  WdfWaitLockAcquire(dev->HwLock, NULL);
  InterlockedIncrement(&dev->D0ExitCount);

  /* Cleanly gate VDEC_GCON and VENC_GCON OFF for Modern Standby / S0ix */
  if (dev->InD0) {
    MtkVcodecApplyClocksLocked(dev, MTK_VCODEC_ENGINE_BOTH, FALSE);
    InterlockedExchange(&dev->InD0, 0);
  }
  WdfWaitLockRelease(dev->HwLock);
  return STATUS_SUCCESS;
}

/* ---- IOCTL Handlers ---- */

static NTSTATUS HandleGetCaps(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  MTK_VCODEC_CAPS_OUT *out = NULL;
  NTSTATUS st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
  if (!NT_SUCCESS(st)) return st;

  RtlZeroMemory(out, sizeof(*out));
  out->AbiVersion       = MTK_VCODEC_ABI_VERSION;
  out->CodecCapMask     = MTK_VCODEC_CAP_MT6789_ALL;
  out->VdecIrqGsiv      = MTK_VDEC_IRQ_GIC_INTID;
  out->VencIrqGsiv      = MTK_VENC_IRQ_GIC_INTID;
  out->VdecPhysBase     = (uint64_t)Dev->BankPa[MTK_VCODEC_BANK_VDEC_WIN].QuadPart;
  out->VdecPhysLength   = Dev->BankLen[MTK_VCODEC_BANK_VDEC_WIN];
  out->VencPhysBase     = (uint64_t)Dev->BankPa[MTK_VCODEC_BANK_VENC_SYS].QuadPart;
  out->VencPhysLength   = Dev->BankLen[MTK_VCODEC_BANK_VENC_SYS];
  out->DmaArenaBytes    = Dev->DmaArenaBytes;
  out->DmaArenaPhysBase = (uint64_t)Dev->DmaArenaPa.QuadPart;

  *OutLen = sizeof(*out);
  return STATUS_SUCCESS;
}

static NTSTATUS HandleGetStatus(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  MTK_VCODEC_STATUS_OUT *out = NULL;
  NTSTATUS st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
  if (!NT_SUCCESS(st)) return st;

  MTK_VCODEC_HW_SNAPSHOT snap;
  RtlZeroMemory(&snap, sizeof(snap));

  WdfWaitLockAcquire(Dev->HwLock, NULL);
  ULONG prevClocks = (ULONG)ReadAcquire(&Dev->ActiveClockMask);
  if (Dev->InD0) {
    /* Temporarily ensure engine clocks are active while probing sub-block registers
     * so gated MMIO reads never stall the AXI bus, then restore previous gate state. */
    ULONG toEnable = (~prevClocks) & MTK_VCODEC_ENGINE_BOTH;
    if (toEnable != 0u) {
      MtkVcodecApplyClocksLocked(Dev, toEnable, TRUE);
    }
    MtkVcodecProbeSnapshot(&Dev->MmioOps, &snap);
    if (toEnable != 0u) {
      MtkVcodecApplyClocksLocked(Dev, toEnable, FALSE);
    }
  }
  WdfWaitLockRelease(Dev->HwLock);

  RtlZeroMemory(out, sizeof(*out));
  out->AbiVersion       = MTK_VCODEC_ABI_VERSION;
  out->ActiveClockMask  = prevClocks;
  out->VdecGconVdecSta  = snap.VdecGconVdecSta;
  out->VdecGconLarbSta  = snap.VdecGconLarbSta;
  out->VdecGconLatSta   = snap.VdecGconLatSta;
  out->VdecMiscIrqReg   = snap.VdecMiscIrqReg;
  out->VdecAvcVldErr270 = snap.VdecAvcVldErr270;
  out->VdecAvcVldPic278 = snap.VdecAvcVldPic278;
  out->VencGconCgCon    = snap.VencGconCgCon;
  out->VencIrqStatus    = snap.VencIrqStatus;
  out->VencSwResetReg   = snap.VencSwResetReg;
  out->Larb4BypassMask  = snap.Larb4BypassMask;
  out->Larb7BypassMask  = snap.Larb7BypassMask;
  out->VdecIrqCount     = (uint32_t)Dev->VdecIrqCount;
  out->VencIrqCount     = (uint32_t)Dev->VencIrqCount;
  out->D0EntryCount     = (uint32_t)Dev->D0EntryCount;
  out->D0ExitCount      = (uint32_t)Dev->D0ExitCount;
  out->LastVdecMiscIrq  = Dev->LastVdecIrq.MiscIrqStatus;
  out->LastVencIrqRaw   = Dev->LastVencIrq.RawStatus;
  out->LastVencBsBytes  = Dev->LastVencIrq.BitstreamBytes;

  *OutLen = sizeof(*out);
  return STATUS_SUCCESS;
}

static NTSTATUS HandleResetEngine(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  MTK_VCODEC_RESET_IN *in = NULL;
  MTK_VCODEC_RESET_OUT *out = NULL;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
  if (!NT_SUCCESS(st)) return st;
  st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
  if (!NT_SUCCESS(st)) return st;

  ULONG mask = in->EngineMask & MTK_VCODEC_ENGINE_BOTH;
  if (mask == 0u) return STATUS_INVALID_PARAMETER;

  bool vdecTimedOut = false;
  WdfWaitLockAcquire(Dev->HwLock, NULL);
  if (!Dev->InD0) {
    WdfWaitLockRelease(Dev->HwLock);
    return STATUS_DEVICE_POWERED_OFF;
  }
  MtkVcodecApplyClocksLocked(Dev, mask, TRUE);
  if ((mask & MTK_VCODEC_ENGINE_VDEC) != 0u) {
    MtkVdecResetAndInitH264(&Dev->MmioOps, &vdecTimedOut);
  }
  if ((mask & MTK_VCODEC_ENGINE_VENC) != 0u) {
    MtkVencReset(&Dev->MmioOps);
  }
  WdfWaitLockRelease(Dev->HwLock);

  out->EngineMask = mask;
  out->VdecTimedOut = vdecTimedOut ? 1u : 0u;
  *OutLen = sizeof(*out);
  return STATUS_SUCCESS;
}

static NTSTATUS HandleSetClocks(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request) {
  MTK_VCODEC_CLOCK_IN *in = NULL;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
  if (!NT_SUCCESS(st)) return st;

  ULONG mask = in->EngineMask & MTK_VCODEC_ENGINE_BOTH;
  if (mask == 0u) return STATUS_INVALID_PARAMETER;

  WdfWaitLockAcquire(Dev->HwLock, NULL);
  if (!Dev->InD0) {
    WdfWaitLockRelease(Dev->HwLock);
    return STATUS_DEVICE_POWERED_OFF;
  }
  MtkVcodecApplyClocksLocked(Dev, mask, in->Enable != 0u);
  WdfWaitLockRelease(Dev->HwLock);
  return STATUS_SUCCESS;
}

static NTSTATUS HandleExecJob(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  MTK_VCODEC_JOB_REQ *req = NULL;
  size_t inLen = 0u;
  size_t outLenAvail = 0u;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, &inLen);
  if (!NT_SUCCESS(st)) return st;

  MTK_VCODEC_JOB_REQ *resp = NULL;
  st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*resp), (PVOID *)&resp, &outLenAvail);
  if (!NT_SUCCESS(st)) return st;

  if ((req->Engine != MTK_VCODEC_ENGINE_VDEC && req->Engine != MTK_VCODEC_ENGINE_VENC) ||
      req->OpCount == 0u || req->OpCount > MTK_VCODEC_MAX_BATCH_OPS) {
    return STATUS_INVALID_PARAMETER;
  }

  size_t needed = FIELD_OFFSET(MTK_VCODEC_JOB_REQ, Ops) +
                  ((size_t)req->OpCount * sizeof(MTK_VCODEC_REG_OP_IO));
  if (inLen < needed || outLenAvail < needed) {
    return STATUS_BUFFER_TOO_SMALL;
  }

  MTK_VCODEC_REG_OP *ops = (MTK_VCODEC_REG_OP *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, (SIZE_T)req->OpCount * sizeof(MTK_VCODEC_REG_OP), MTK_VCODEC_POOL_TAG);
  if (!ops) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  for (uint32_t i = 0u; i < req->OpCount; ++i) {
    ops[i].Offset = req->Ops[i].Offset;
    ops[i].Value  = req->Ops[i].Value;
    ops[i].Mask   = req->Ops[i].Mask;
    ops[i].Op     = req->Ops[i].Op;
  }

  WdfWaitLockAcquire(Dev->HwLock, NULL);
  if (!Dev->InD0) {
    WdfWaitLockRelease(Dev->HwLock);
    ExFreePoolWithTag(ops, MTK_VCODEC_POOL_TAG);
    return STATUS_DEVICE_POWERED_OFF;
  }

  MtkVcodecApplyClocksLocked(Dev, req->Engine, TRUE);
  if ((req->Flags & MTK_VCODEC_JOB_FLAG_RESET_FIRST) != 0u) {
    if (req->Engine == MTK_VCODEC_ENGINE_VDEC) {
      bool timedOut = false;
      MtkVdecResetAndInitH264(&Dev->MmioOps, &timedOut);
    } else {
      MtkVencReset(&Dev->MmioOps);
    }
  }

  /* Clear IRQ event BEFORE issuing hardware trigger writes to avoid lost wakeups */
  if ((req->Flags & MTK_VCODEC_JOB_FLAG_WAIT_IRQ) != 0u) {
    KeClearEvent((req->Engine == MTK_VCODEC_ENGINE_VDEC) ? &Dev->VdecIrqEvent : &Dev->VencIrqEvent);
  }

  if (!MtkVcodecExecuteRegBatch(&Dev->MmioOps, req->Engine, ops, req->OpCount)) {
    WdfWaitLockRelease(Dev->HwLock);
    ExFreePoolWithTag(ops, MTK_VCODEC_POOL_TAG);
    return STATUS_ACCESS_DENIED;
  }

  uint32_t waitStatus = 0u;
  uint32_t irqRaw = 0u;
  uint32_t extraReg = 0u;
  if ((req->Flags & MTK_VCODEC_JOB_FLAG_WAIT_IRQ) != 0u) {
    ULONG ms = req->TimeoutMs;
    if (ms == 0u) ms = 100u;
    if (ms > 5000u) ms = 5000u;
    LARGE_INTEGER timeout;
    timeout.QuadPart = -((LONGLONG)ms * 10000LL);
    PKEVENT ev = (req->Engine == MTK_VCODEC_ENGINE_VDEC) ? &Dev->VdecIrqEvent : &Dev->VencIrqEvent;
    NTSTATUS waitSt = KeWaitForSingleObject(ev, Executive, KernelMode, FALSE, &timeout);
    if (waitSt == STATUS_SUCCESS) {
      waitStatus = 1u;
      if (req->Engine == MTK_VCODEC_ENGINE_VDEC) {
        irqRaw = Dev->LastVdecIrq.MiscIrqStatus;
        extraReg = Dev->LastVdecIrq.AvcVldPic278;
      } else {
        irqRaw = Dev->LastVencIrq.RawStatus;
        extraReg = Dev->LastVencIrq.BitstreamBytes;
      }
    } else {
      waitStatus = 2u;
      /* CRITICAL: Drain in-flight SMI DMA via H264_HAL_SafeBreak before resetting
       * so D0Exit never gates GCON/LARB clocks OFF underneath an active AXI transaction. */
      if (req->Engine == MTK_VCODEC_ENGINE_VDEC) {
        bool timedOut = false;
        (void)MtkVdecSafeBreak(&Dev->MmioOps);
        MtkVdecResetAndInitH264(&Dev->MmioOps, &timedOut);
      } else {
        MtkVencReset(&Dev->MmioOps);
      }
    }
  }

  if ((req->Flags & MTK_VCODEC_JOB_FLAG_GATE_AFTER) != 0u) {
    MtkVcodecApplyClocksLocked(Dev, req->Engine, FALSE);
  }
  WdfWaitLockRelease(Dev->HwLock);

  /* With METHOD_BUFFERED, req and resp alias the same system buffer */
  resp->IrqWaitStatus     = waitStatus;
  resp->IrqRawStatus      = irqRaw;
  resp->BitstreamOrPicReg = extraReg;
  for (uint32_t i = 0u; i < req->OpCount; ++i) {
    resp->Ops[i].Value = ops[i].Value;
  }

  ExFreePoolWithTag(ops, MTK_VCODEC_POOL_TAG);
  *OutLen = needed;
  return STATUS_SUCCESS;
}

static NTSTATUS HandleDmaTransfer(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  MTK_VCODEC_DMA_XFER *xfer = NULL;
  size_t inLen = 0u;
  size_t outLenAvail = 0u;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data),
                                              (PVOID *)&xfer, &inLen);
  if (!NT_SUCCESS(st)) return st;
  st = WdfRequestRetrieveOutputBuffer(Request, FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data),
                                      (PVOID *)&xfer, &outLenAvail);
  if (!NT_SUCCESS(st)) return st;

  if (!Dev->DmaArenaVa || xfer->ByteLength == 0u || xfer->ByteLength > MTK_VCODEC_MAX_XFER_BYTES) {
    return STATUS_INVALID_PARAMETER;
  }
  if (xfer->ArenaOffset > Dev->DmaArenaBytes ||
      xfer->ByteLength > (Dev->DmaArenaBytes - xfer->ArenaOffset)) {
    return STATUS_INVALID_PARAMETER;
  }

  size_t needed = FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data) + (size_t)xfer->ByteLength;
  if (xfer->Direction == MTK_VCODEC_DMA_DIR_TO_DEVICE) {
    if (inLen < needed) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory((PUCHAR)Dev->DmaArenaVa + xfer->ArenaOffset, xfer->Data, xfer->ByteLength);
    MtkVcodecMmioBarrier(Dev);
    xfer->PhysAddrOut = (uint64_t)Dev->DmaArenaPa.QuadPart + (uint64_t)xfer->ArenaOffset;
    *OutLen = FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data);
    return STATUS_SUCCESS;
  } else if (xfer->Direction == MTK_VCODEC_DMA_DIR_FROM_DEVICE) {
    if (outLenAvail < needed) return STATUS_BUFFER_TOO_SMALL;
    MtkVcodecMmioBarrier(Dev);
    RtlCopyMemory(xfer->Data, (PUCHAR)Dev->DmaArenaVa + xfer->ArenaOffset, xfer->ByteLength);
    xfer->PhysAddrOut = (uint64_t)Dev->DmaArenaPa.QuadPart + (uint64_t)xfer->ArenaOffset;
    *OutLen = needed;
    return STATUS_SUCCESS;
  }

  return STATUS_INVALID_PARAMETER;
}

static VOID MtkVcodecFreeSlot(MTK_VCODEC_DMA_SLOT *Slot) {
  if (Slot && Slot->Va) {
    MmFreeContiguousMemorySpecifyCache(Slot->Va, Slot->Bytes, MmCached);
    Slot->Va = NULL;
    Slot->Bytes = 0u;
    Slot->Pa.QuadPart = 0LL;
  }
}

VOID MtkVcodecEvtFileClose(_In_ WDFFILEOBJECT FileObject) {
  PMTK_VCODEC_FILE_CTX fctx = MtkVcodecGetFileCtx(FileObject);
  if (!fctx) return;
  for (ULONG i = 0u; i < MTK_VCODEC_MAX_DMA_SLOTS; ++i) {
    MtkVcodecFreeSlot(&fctx->Slots[i]);
  }
}

static NTSTATUS HandleBufAlloc(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  UNREFERENCED_PARAMETER(Dev);
  WDFFILEOBJECT fo = WdfRequestGetFileObject(Request);
  if (!fo) return STATUS_INVALID_HANDLE;
  PMTK_VCODEC_FILE_CTX fctx = MtkVcodecGetFileCtx(fo);
  if (!fctx) return STATUS_INVALID_HANDLE;

  MTK_VCODEC_BUF_ALLOC_IN *in = NULL;
  MTK_VCODEC_BUF_ALLOC_OUT *out = NULL;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
  if (!NT_SUCCESS(st)) return st;
  st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
  if (!NT_SUCCESS(st)) return st;

  if (in->ByteLength == 0u || in->ByteLength > MTK_VCODEC_MAX_SLOT_BYTES) {
    return STATUS_INVALID_PARAMETER;
  }
  ULONG allocBytes = (in->ByteLength + 4095u) & ~4095u;
  if (allocBytes == 0u || allocBytes > MTK_VCODEC_MAX_SLOT_BYTES) {
    return STATUS_INVALID_PARAMETER;
  }

  ULONG freeIdx = MTK_VCODEC_MAX_DMA_SLOTS;
  for (ULONG i = 0u; i < MTK_VCODEC_MAX_DMA_SLOTS; ++i) {
    if (fctx->Slots[i].Va == NULL) {
      freeIdx = i;
      break;
    }
  }
  if (freeIdx >= MTK_VCODEC_MAX_DMA_SLOTS) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  PHYSICAL_ADDRESS lowAddr, highAddr, boundary;
  lowAddr.QuadPart = 0x00100000LL;
  highAddr.QuadPart = 0xFFFFFFFFLL;
  boundary.QuadPart = 0LL;

  /* Allocate MmCached contiguous <4 GiB memory + explicit ARM64 DC CVAC/CIVAC
   * cache maintenance for ~10x faster CPU readback (avoids ~80 MB/s uncached WC reads). */
  PVOID mem = MmAllocateContiguousMemorySpecifyCache(
      allocBytes, lowAddr, highAddr, boundary, MmCached);
  if (!mem) return STATUS_INSUFFICIENT_RESOURCES;

  PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(mem);
  if (!MtkVcodecValidateJobDma((uint64_t)pa.QuadPart, allocBytes, 0xFFFu)) {
    MmFreeContiguousMemorySpecifyCache(mem, allocBytes, MmCached);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  RtlZeroMemory(mem, allocBytes);
  MtkVcodecCacheInvalidateRange(mem, allocBytes);

  fctx->Slots[freeIdx].Va = mem;
  fctx->Slots[freeIdx].Pa = pa;
  fctx->Slots[freeIdx].Bytes = allocBytes;

  out->SlotId = freeIdx;
  out->ByteLength = allocBytes;
  out->PhysAddr = (uint64_t)pa.QuadPart;
  *OutLen = sizeof(*out);
  return STATUS_SUCCESS;
}

static NTSTATUS HandleBufFree(WDFREQUEST Request) {
  WDFFILEOBJECT fo = WdfRequestGetFileObject(Request);
  if (!fo) return STATUS_INVALID_HANDLE;
  PMTK_VCODEC_FILE_CTX fctx = MtkVcodecGetFileCtx(fo);
  if (!fctx) return STATUS_INVALID_HANDLE;

  MTK_VCODEC_BUF_FREE_IN *in = NULL;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
  if (!NT_SUCCESS(st)) return st;
  if (in->SlotId >= MTK_VCODEC_MAX_DMA_SLOTS) return STATUS_INVALID_PARAMETER;

  MtkVcodecFreeSlot(&fctx->Slots[in->SlotId]);
  return STATUS_SUCCESS;
}

static NTSTATUS HandleBufTransfer(PMTK_VCODEC_DEVICE_CTX Dev, WDFREQUEST Request, size_t *OutLen) {
  UNREFERENCED_PARAMETER(Dev);
  WDFFILEOBJECT fo = WdfRequestGetFileObject(Request);
  if (!fo) return STATUS_INVALID_HANDLE;
  PMTK_VCODEC_FILE_CTX fctx = MtkVcodecGetFileCtx(fo);
  if (!fctx) return STATUS_INVALID_HANDLE;

  MTK_VCODEC_BUF_XFER *xfer = NULL;
  size_t inLen = 0u, outLenAvail = 0u;
  NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data),
                                              (PVOID *)&xfer, &inLen);
  if (!NT_SUCCESS(st)) return st;
  st = WdfRequestRetrieveOutputBuffer(Request, FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data),
                                      (PVOID *)&xfer, &outLenAvail);
  if (!NT_SUCCESS(st)) return st;

  if (xfer->SlotId >= MTK_VCODEC_MAX_DMA_SLOTS || xfer->ByteLength == 0u ||
      xfer->ByteLength > MTK_VCODEC_MAX_SLOT_BYTES) {
    return STATUS_INVALID_PARAMETER;
  }
  MTK_VCODEC_DMA_SLOT *slot = &fctx->Slots[xfer->SlotId];
  if (!slot->Va || xfer->Offset > slot->Bytes ||
      xfer->ByteLength > (slot->Bytes - xfer->Offset)) {
    return STATUS_INVALID_PARAMETER;
  }

  size_t needed = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data) + (size_t)xfer->ByteLength;
  if (xfer->Direction == MTK_VCODEC_DMA_DIR_TO_DEVICE) {
    if (inLen < needed) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory((PUCHAR)slot->Va + xfer->Offset, xfer->Data, xfer->ByteLength);
    MtkVcodecCacheCleanRange((PUCHAR)slot->Va + xfer->Offset, xfer->ByteLength);
    xfer->PhysAddrOut = (uint64_t)slot->Pa.QuadPart + (uint64_t)xfer->Offset;
    *OutLen = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data);
    return STATUS_SUCCESS;
  } else if (xfer->Direction == MTK_VCODEC_DMA_DIR_FROM_DEVICE) {
    if (outLenAvail < needed) return STATUS_BUFFER_TOO_SMALL;
    MtkVcodecCacheInvalidateRange((PUCHAR)slot->Va + xfer->Offset, xfer->ByteLength);
    RtlCopyMemory(xfer->Data, (PUCHAR)slot->Va + xfer->Offset, xfer->ByteLength);
    xfer->PhysAddrOut = (uint64_t)slot->Pa.QuadPart + (uint64_t)xfer->Offset;
    *OutLen = needed;
    return STATUS_SUCCESS;
  }
  return STATUS_INVALID_PARAMETER;
}

VOID MtkVcodecEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode) {
  UNREFERENCED_PARAMETER(OutputBufferLength);
  UNREFERENCED_PARAMETER(InputBufferLength);
  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(WdfIoQueueGetDevice(Queue));
  NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
  size_t outLen = 0u;

  switch (IoControlCode) {
    case IOCTL_MTK_VCODEC_GET_CAPS:
      st = HandleGetCaps(dev, Request, &outLen);
      break;
    case IOCTL_MTK_VCODEC_GET_STATUS:
      st = HandleGetStatus(dev, Request, &outLen);
      break;
    case IOCTL_MTK_VCODEC_RESET_ENGINE:
      st = HandleResetEngine(dev, Request, &outLen);
      break;
    case IOCTL_MTK_VCODEC_SET_CLOCKS:
      st = HandleSetClocks(dev, Request);
      break;
    case IOCTL_MTK_VCODEC_EXEC_JOB:
      st = HandleExecJob(dev, Request, &outLen);
      break;
    case IOCTL_MTK_VCODEC_DMA_TRANSFER:
      st = HandleDmaTransfer(dev, Request, &outLen);
      break;
    case IOCTL_MTK_VCODEC_BUF_ALLOC:
      st = HandleBufAlloc(dev, Request, &outLen);
      break;
    case IOCTL_MTK_VCODEC_BUF_FREE:
      st = HandleBufFree(Request);
      break;
    case IOCTL_MTK_VCODEC_BUF_TRANSFER:
      st = HandleBufTransfer(dev, Request, &outLen);
      break;
    default:
      st = STATUS_INVALID_DEVICE_REQUEST;
      break;
  }

  WdfRequestCompleteWithInformation(Request, st, outLen);
}

/* ---- DriverEntry & EvtDeviceAdd ---- */

NTSTATUS MtkVcodecEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit) {
  UNREFERENCED_PARAMETER(Driver);

  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDevicePrepareHardware = MtkVcodecEvtPrepareHardware;
  pnp.EvtDeviceReleaseHardware = MtkVcodecEvtReleaseHardware;
  pnp.EvtDeviceD0Entry         = MtkVcodecEvtD0Entry;
  pnp.EvtDeviceD0Exit          = MtkVcodecEvtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

  WDF_FILEOBJECT_CONFIG fileCfg;
  WDF_FILEOBJECT_CONFIG_INIT(&fileCfg, WDF_NO_EVENT_CALLBACK, MtkVcodecEvtFileClose,
                             WDF_NO_EVENT_CALLBACK);
  WDF_OBJECT_ATTRIBUTES fileAttrs;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&fileAttrs, MTK_VCODEC_FILE_CTX);
  WdfDeviceInitSetFileObjectConfig(DeviceInit, &fileCfg, &fileAttrs);

  WDF_OBJECT_ATTRIBUTES attrs;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_VCODEC_DEVICE_CTX);

  WDFDEVICE device;
  NTSTATUS st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(st)) return st;

  PMTK_VCODEC_DEVICE_CTX dev = MtkVcodecGetCtx(device);
  RtlZeroMemory(dev, sizeof(*dev));
  dev->Device = device;
  KeInitializeEvent(&dev->VdecIrqEvent, NotificationEvent, FALSE);
  KeInitializeEvent(&dev->VencIrqEvent, NotificationEvent, FALSE);

  dev->MmioOps.Ctx     = dev;
  dev->MmioOps.Read32  = MtkVcodecMmioRead32;
  dev->MmioOps.Write32 = MtkVcodecMmioWrite32;
  dev->MmioOps.Barrier = MtkVcodecMmioBarrier;
  dev->MmioOps.DelayUs = MtkVcodecDelayUs;

  WDF_OBJECT_ATTRIBUTES lockAttrs;
  WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
  lockAttrs.ParentObject = device;
  st = WdfWaitLockCreate(&lockAttrs, &dev->HwLock);
  if (!NT_SUCCESS(st)) return st;

  /* Connect IRQ 0 (VDEC GSIV 490) and IRQ 1 (VENC GSIV 374) */
  WDF_INTERRUPT_CONFIG irqCfg;
  WDF_INTERRUPT_CONFIG_INIT(&irqCfg, MtkVcodecVdecIsr, MtkVcodecVdecDpc);
  st = WdfInterruptCreate(device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &dev->VdecInterrupt);
  if (!NT_SUCCESS(st)) return st;

  WDF_INTERRUPT_CONFIG_INIT(&irqCfg, MtkVcodecVencIsr, MtkVcodecVencDpc);
  st = WdfInterruptCreate(device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &dev->VencInterrupt);
  if (!NT_SUCCESS(st)) return st;

  /* Power-managed sequential IOCTL queue -> integrates cleanly with S0 idle & Modern Standby */
  WDF_IO_QUEUE_CONFIG qCfg;
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
  qCfg.PowerManaged = WdfTrue;
  qCfg.EvtIoDeviceControl = MtkVcodecEvtIoDeviceControl;
  st = WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
  if (!NT_SUCCESS(st)) return st;

  /* S0 idle auto-clock-gating (1500 ms idle timeout -> D3 -> clocks OFF) */
  WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS idleCfg;
  WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&idleCfg, IdleCannotWakeFromS0);
  idleCfg.IdleTimeout = 1500u;
  idleCfg.Enabled = WdfTrue;
  (VOID)WdfDeviceAssignS0IdleSettings(device, &idleCfg);

  DECLARE_CONST_UNICODE_STRING(symLink, L"\\DosDevices\\MtkVcodec");
  st = WdfDeviceCreateSymbolicLink(device, &symLink);
  if (!NT_SUCCESS(st)) return st;

  st = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_MTK_VCODEC, NULL);
  if (!NT_SUCCESS(st)) return st;

  return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG cfg;
  WDF_DRIVER_CONFIG_INIT(&cfg, MtkVcodecEvtDeviceAdd);
  return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
