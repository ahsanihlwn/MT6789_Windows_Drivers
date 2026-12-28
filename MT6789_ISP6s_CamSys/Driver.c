/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 ISP 6s Camera Subsystem Windows 11 ARM64 AVStream Minidriver.
 *
 * Binds to ACPI\SANI000E (_SB.CAM0), maps 7 disjoint MMIO regions (I2C2/4/8,
 * IMP_IIC_WRAP_S, MIPI_RX_ANA, CAMSYS_MAIN, CAMSV2..7), allocates a contiguous
 * < 4 GiB non-cached RAW10 DMA buffer, communicates with the allowlisted
 * KernelMode Camera GPIO proxy in \Device\MtkBt6631, publishes two standard
 * Windows Video Camera AVStream filters (Rear HI1333 & Front S5K4HAYX), and
 * exposes \DosDevices\MtkIsp6sCamSys for live hardware probing & diagnostics.
 */
#include "MtkCamDrv.h"
#include <aux_klib.h>
#include "../MT6631_Bluetooth/MtkBtIoctl.h"

static PDEVICE_OBJECT             gControlDevice = NULL;
static MTK_CAM_DEVICE_CTX *volatile gActiveCamCtx = NULL;
static PDRIVER_DISPATCH           gKsMajor[IRP_MJ_MAXIMUM_FUNCTION + 1];
static PDRIVER_UNLOAD             gKsUnload      = NULL;
static PFAST_IO_DISPATCH          gKsFastIo      = NULL;
static FAST_IO_DISPATCH           gCamFastIo;

/* ==================== Board Verification (FACP EDK2/MT6789) ==================== */

static BOOLEAN VerifyMt6789Board(VOID) {
  UCHAR buf[512];
  UCHAR sum = 0;
  ULONG len = 0, i;
  if (!NT_SUCCESS(AuxKlibInitialize())) return FALSE;
  if (!NT_SUCCESS(AuxKlibGetSystemFirmwareTable(0x41435049u, 0x50434146u, buf, sizeof(buf), &len))) {
    return FALSE;
  }
  if (len < 36u || len > sizeof(buf)) return FALSE;
  if (RtlCompareMemory(buf, "FACP", 4) != 4) return FALSE;
  if (RtlCompareMemory(buf + 10, "EDK2  ", 6) != 6) return FALSE;
  if (RtlCompareMemory(buf + 16, "BOCHS ", 6) == 6 ||
      RtlCompareMemory(buf + 16, "BXPC  ", 6) == 6) return FALSE;
  for (i = 0; i < len; ++i) sum = (UCHAR)(sum + buf[i]);
  return sum == 0u;
}

/* ==================== MMIO + Delay + Allowlisted BT GPIO Proxy Ops ==================== */

static uint32_t CamOpRead32(void *vctx, uint32_t bank, uint32_t off) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)vctx;
  if (!ctx || bank >= MTK_CAM_REG_COUNT || !ctx->MmioBase[bank] || off + 4u > ctx->MmioLen[bank]) return 0u;
  return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->MmioBase[bank] + off));
}

static void CamOpWrite32(void *vctx, uint32_t bank, uint32_t off, uint32_t val) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)vctx;
  if (!ctx || bank >= MTK_CAM_REG_COUNT || !ctx->MmioBase[bank] || off + 4u > ctx->MmioLen[bank]) return;
  WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->MmioBase[bank] + off), val);
}

static uint16_t CamOpRead16(void *vctx, uint32_t bank, uint32_t off) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)vctx;
  if (!ctx || bank >= MTK_CAM_REG_COUNT || !ctx->MmioBase[bank] || off + 2u > ctx->MmioLen[bank]) return 0u;
  return READ_REGISTER_USHORT((volatile USHORT *)((PUCHAR)ctx->MmioBase[bank] + off));
}

static void CamOpWrite16(void *vctx, uint32_t bank, uint32_t off, uint16_t val) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)vctx;
  if (!ctx || bank >= MTK_CAM_REG_COUNT || !ctx->MmioBase[bank] || off + 2u > ctx->MmioLen[bank]) return;
  WRITE_REGISTER_USHORT((volatile USHORT *)((PUCHAR)ctx->MmioBase[bank] + off), val);
}

static uint8_t CamOpRead8(void *vctx, uint32_t bank, uint32_t off) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)vctx;
  if (!ctx || bank >= MTK_CAM_REG_COUNT || !ctx->MmioBase[bank] || off + 1u > ctx->MmioLen[bank]) return 0u;
  return READ_REGISTER_UCHAR((volatile UCHAR *)((PUCHAR)ctx->MmioBase[bank] + off));
}

static void CamOpWrite8(void *vctx, uint32_t bank, uint32_t off, uint8_t val) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)vctx;
  if (!ctx || bank >= MTK_CAM_REG_COUNT || !ctx->MmioBase[bank] || off + 1u > ctx->MmioLen[bank]) return;
  WRITE_REGISTER_UCHAR((volatile UCHAR *)((PUCHAR)ctx->MmioBase[bank] + off), val);
}

static void CamOpDelayUs(void *vctx, uint32_t us) {
  UNREFERENCED_PARAMETER(vctx);
  if (us == 0u) return;
  if (KeGetCurrentIrql() == PASSIVE_LEVEL && us >= 1000u) {
    LARGE_INTEGER interval;
    interval.QuadPart = -((LONGLONG)us * 10LL);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
  } else {
    KeStallExecutionProcessor(us);
  }
}

static int CallBtCamProxy(MTK_CAM_DEVICE_CTX *ctx, uint32_t op, uint32_t pin, uint32_t val,
                          MTK_BT6631_CAM_GPIO_RESP *outResp) {
  UNICODE_STRING devName;
  PFILE_OBJECT fileObj = NULL;
  PDEVICE_OBJECT devObj = NULL;
  KEVENT event;
  IO_STATUS_BLOCK iosb;
  PIRP irp;
  NTSTATUS st;
  MTK_BT6631_CAM_GPIO_REQ req;
  MTK_BT6631_CAM_GPIO_RESP resp;

  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return 0;
  RtlInitUnicodeString(&devName, MTK_BT6631_NT_DEVICE_NAME);
  st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
  if (ctx) ctx->LastProxyOpenNt = st;
  if (!NT_SUCCESS(st) || !devObj) {
    if (ctx) ctx->BtProxyReachable = FALSE;
    return 0;
  }

  req.Op = op;
  req.Pin = pin;
  req.Value = val;
  RtlZeroMemory(&resp, sizeof(resp));
  RtlZeroMemory(&iosb, sizeof(iosb));
  KeInitializeEvent(&event, NotificationEvent, FALSE);

  irp = IoBuildDeviceIoControlRequest(
      IOCTL_MTK_BT6631_CAM_GPIO_CTRL,
      devObj,
      &req, sizeof(req),
      &resp, sizeof(resp),
      TRUE, /* InternalDeviceControl -> MtkBt6631CtlIoInternalDeviceControl */
      &event,
      &iosb);
  if (!irp) {
    ObDereferenceObject(fileObj);
    return 0;
  }
  IoGetNextIrpStackLocation(irp)->FileObject = fileObj;

  st = IoCallDriver(devObj, irp);
  if (st == STATUS_PENDING) {
    KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
    st = iosb.Status;
  }
  ObDereferenceObject(fileObj);
  if (ctx) ctx->LastProxyCallNt = st;

  if (!NT_SUCCESS(st) || resp.Ok == 0u) {
    return 0;
  }
  if (ctx) ctx->BtProxyReachable = TRUE;
  if (outResp) *outResp = resp;
  return 1;
}

static int CamOpGpioSetOutput(void *vctx, uint32_t pin, uint32_t high) {
  return CallBtCamProxy((MTK_CAM_DEVICE_CTX *)vctx, MTK_BT6631_CAM_OP_SET_OUTPUT, pin, high ? 1u : 0u, NULL);
}

static int CamOpGpioSetMode(void *vctx, uint32_t pin, uint32_t mode) {
  return CallBtCamProxy((MTK_CAM_DEVICE_CTX *)vctx, MTK_BT6631_CAM_OP_SET_MODE, pin, mode, NULL);
}

static int CamOpQueryCamPwr(void *vctx, uint32_t ensure_on, uint32_t *pwr_sta, uint32_t *cam_con) {
  MTK_BT6631_CAM_GPIO_RESP resp;
  if (!CallBtCamProxy((MTK_CAM_DEVICE_CTX *)vctx, MTK_BT6631_CAM_OP_QUERY_CAM_PWR, 0u, ensure_on ? 1u : 0u, &resp)) {
    return 0;
  }
  if (pwr_sta) *pwr_sta = resp.PwrStatus;
  if (cam_con) *cam_con = resp.CamPwrCon;
  return 1;
}

/* ==================== Helpers ==================== */

ULONG MtkCamComputeRaw10Stride(ULONG width) {
  /* MIPI CSI-2 RAW10 packed: 5 bytes per 4 pixels, aligned up to 16-byte DMA burst */
  ULONG bytes = ((width + 3u) / 4u) * 5u;
  return (bytes + 15u) & ~15u;
}

static BOOLEAN EnsureHwReadyLocked(MTK_CAM_DEVICE_CTX *ctx) {
  if (!ctx || !ctx->FacpVerified || ctx->MappedCount != MTK_CAM_REG_COUNT || !ctx->DmaVirt[0]) {
    return FALSE;
  }
  if (!ctx->HwReady) {
    if (MtkCamInitSubsystem(&ctx->Ops, &ctx->State)) {
      ctx->HwReady = TRUE;
    }
  }
  return ctx->HwReady;
}

static VOID FreeHardwareResources(MTK_CAM_DEVICE_CTX *ctx) {
  ULONG i;
  if (!ctx) return;

  MtkCamLock(ctx);
  if (ctx->HwReady) {
    for (i = 0; i < CAM_SENSOR_SLOT_COUNT; ++i) {
      if (ctx->State.slot_powered[i] || ctx->State.slot_streaming[i]) {
        MtkCamStopStream(&ctx->Ops, &ctx->State, i);
      }
    }
  }
  if (ctx->TimerBoostActive) {
    ExSetTimerResolution(0, FALSE);
    ctx->TimerBoostActive = FALSE;
  }
  ctx->ActivePinCtx = NULL;
  InterlockedExchange(&ctx->ActiveStreamSlot, (LONG)MTK_CAM_ACTIVE_NONE);
  ctx->HwReady = FALSE;
  for (i = 0; i < MTK_CAM_DMA_BUF_COUNT; ++i) {
    if (ctx->DmaVirt[i]) {
      MmFreeContiguousMemorySpecifyCache(ctx->DmaVirt[i], ctx->DmaBytes, MmWriteCombined);
      ctx->DmaVirt[i] = NULL;
      ctx->DmaPhys[i].QuadPart = 0;
    }
  }
  ctx->DmaBytes = 0;
  if (ctx->DemosaicScratch) {
    ExFreePoolWithTag(ctx->DemosaicScratch, MTK_CAM_POOL_TAG);
    ctx->DemosaicScratch = NULL;
  }
  for (i = 0; i < MTK_CAM_REG_COUNT; ++i) {
    if (ctx->MmioBase[i]) {
      MmUnmapIoSpace(ctx->MmioBase[i], ctx->MmioLen[i]);
      ctx->MmioBase[i] = NULL;
      ctx->MmioLen[i] = 0;
    }
  }
  ctx->MappedCount = 0;
  MtkCamUnlock(ctx);
}

/* ==================== KSDevice PnP Dispatch ==================== */

static NTSTATUS MtkCamDeviceAdd(IN PKSDEVICE Device) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(MTK_CAM_DEVICE_CTX), MTK_CAM_POOL_TAG);
  if (!ctx) return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(ctx, sizeof(*ctx));
  ctx->KsDevice = Device;
  ctx->ActiveStreamSlot = (LONG)MTK_CAM_ACTIVE_NONE;
  KeInitializeMutex(&ctx->HwLock, 0);

  ctx->Ops.ctx             = ctx;
  ctx->Ops.mmio_read32     = CamOpRead32;
  ctx->Ops.mmio_write32    = CamOpWrite32;
  ctx->Ops.mmio_read16     = CamOpRead16;
  ctx->Ops.mmio_write16    = CamOpWrite16;
  ctx->Ops.mmio_read8      = CamOpRead8;
  ctx->Ops.mmio_write8     = CamOpWrite8;
  ctx->Ops.delay_us        = CamOpDelayUs;
  ctx->Ops.gpio_set_output = CamOpGpioSetOutput;
  ctx->Ops.gpio_set_mode   = CamOpGpioSetMode;
  ctx->Ops.query_cam_pwr   = CamOpQueryCamPwr;

  Device->Context = ctx;
  return STATUS_SUCCESS;
}

static NTSTATUS MtkCamDeviceStart(
    IN PKSDEVICE Device,
    IN PIRP Irp,
    IN PCM_RESOURCE_LIST TranslatedResourceList OPTIONAL,
    IN PCM_RESOURCE_LIST UntranslatedResourceList OPTIONAL) {
  static const ULONGLONG kExpectedPa[MTK_CAM_REG_COUNT] = {
    MTK_CAM_PA_I2C2,
    MTK_CAM_PA_I2C4,
    MTK_CAM_PA_I2C8,
    MTK_CAM_PA_IMP_IIC_WRAP_S,
    MTK_CAM_PA_MIPI_RX_ANA,
    MTK_CAM_PA_CAMSYS_MAIN,
    MTK_CAM_PA_CAMSV
  };
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)Device->Context;
  ULONG i, k;
  PHYSICAL_ADDRESS lowAddr, highAddr, boundaryAddr;

  UNREFERENCED_PARAMETER(Irp);
  UNREFERENCED_PARAMETER(UntranslatedResourceList);
  if (!ctx) return STATUS_INVALID_DEVICE_STATE;

  FreeHardwareResources(ctx);

  ctx->FacpVerified = VerifyMt6789Board();
  if (!ctx->FacpVerified) {
    /* Refuse MMIO on foreign boards cleanly */
    return STATUS_DEVICE_DOES_NOT_EXIST;
  }

  if (TranslatedResourceList && TranslatedResourceList->Count > 0) {
    PCM_PARTIAL_RESOURCE_LIST prl = &TranslatedResourceList->List[0].PartialResourceList;
    for (i = 0; i < prl->Count; ++i) {
      PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &prl->PartialDescriptors[i];
      if (desc->Type == CmResourceTypeMemory) {
        ULONGLONG pa = (ULONGLONG)desc->u.Memory.Start.QuadPart;
        ULONG len = desc->u.Memory.Length;
        for (k = 0; k < MTK_CAM_REG_COUNT; ++k) {
          if (pa == kExpectedPa[k] && ctx->MmioBase[k] == NULL && len >= 0x1000u) {
            PVOID va = MmMapIoSpaceEx(desc->u.Memory.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
            if (va) {
              ctx->MmioBase[k] = va;
              ctx->MmioLen[k]  = len;
              ctx->MappedCount++;
            }
          }
        }
      }
    }
  }

  if (ctx->MappedCount != MTK_CAM_REG_COUNT) {
    FreeHardwareResources(ctx);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  lowAddr.QuadPart = 0;
  highAddr.QuadPart = 0xFFFFFFFFULL;
  boundaryAddr.QuadPart = 0;
  ctx->DmaBytes = MTK_CAM_DMA_BYTES;
  for (i = 0; i < MTK_CAM_DMA_BUF_COUNT; ++i) {
    PVOID dmaVa = MmAllocateContiguousMemorySpecifyCache(
        MTK_CAM_DMA_BYTES, lowAddr, highAddr, boundaryAddr, MmWriteCombined);
    if (!dmaVa) {
      if (i == 0u) {
        FreeHardwareResources(ctx);
        return STATUS_INSUFFICIENT_RESOURCES;
      }
      break; /* Slot 1 optional: fall back cleanly to single-buffer DMA if RAM fragmented */
    }
    PHYSICAL_ADDRESS dmaPa = MmGetPhysicalAddress(dmaVa);
    if (dmaPa.QuadPart == 0 || dmaPa.QuadPart + MTK_CAM_DMA_BYTES > 0x100000000ULL) {
      MmFreeContiguousMemorySpecifyCache(dmaVa, MTK_CAM_DMA_BYTES, MmWriteCombined);
      if (i == 0u) {
        FreeHardwareResources(ctx);
        return STATUS_INSUFFICIENT_RESOURCES;
      }
      break;
    }
    RtlZeroMemory(dmaVa, MTK_CAM_DMA_BYTES);
    ctx->DmaVirt[i] = dmaVa;
    ctx->DmaPhys[i] = dmaPa;
  }

  ctx->DemosaicScratch = (MTK_CAM_DEMOSAIC_SCRATCH *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(MTK_CAM_DEMOSAIC_SCRATCH), MTK_CAM_POOL_TAG);
  if (ctx->DemosaicScratch) {
    RtlZeroMemory(ctx->DemosaicScratch, sizeof(MTK_CAM_DEMOSAIC_SCRATCH));
  }

  /* Best-effort initial subsystem init (retried lazily if MtkBt6631 starts later) */
  MtkCamLock(ctx);
  (void)EnsureHwReadyLocked(ctx);
  MtkCamUnlock(ctx);

  InterlockedExchangePointer((PVOID volatile *)&gActiveCamCtx, ctx);
  return STATUS_SUCCESS;
}

static VOID MtkCamDeviceStop(IN PKSDEVICE Device, IN PIRP Irp) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)Device->Context;
  UNREFERENCED_PARAMETER(Irp);
  if (gActiveCamCtx == ctx) {
    InterlockedExchangePointer((PVOID volatile *)&gActiveCamCtx, NULL);
  }
  FreeHardwareResources(ctx);
}

static VOID MtkCamDeviceRemove(IN PKSDEVICE Device, IN PIRP Irp) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)Device->Context;
  UNREFERENCED_PARAMETER(Irp);
  if (gActiveCamCtx == ctx) {
    InterlockedExchangePointer((PVOID volatile *)&gActiveCamCtx, NULL);
  }
  FreeHardwareResources(ctx);
  if (ctx) {
    ExFreePoolWithTag(ctx, MTK_CAM_POOL_TAG);
    Device->Context = NULL;
  }
}

static VOID MtkCamDeviceSetPower(
    IN PKSDEVICE Device,
    IN PIRP Irp,
    IN DEVICE_POWER_STATE To,
    IN DEVICE_POWER_STATE From) {
  MTK_CAM_DEVICE_CTX *ctx = (MTK_CAM_DEVICE_CTX *)Device->Context;
  ULONG i;
  UNREFERENCED_PARAMETER(Irp);
  UNREFERENCED_PARAMETER(From);
  if (!ctx) return;

  /* Modern Standby / D3 power-down: cleanly stop any active sensor stream and
   * release 1 ms global timer boost so ISP6s never blocks DRIPS residency. */
  if (To != PowerDeviceD0) {
    MtkCamLock(ctx);
    if (ctx->HwReady) {
      for (i = 0; i < CAM_SENSOR_SLOT_COUNT; ++i) {
        if (ctx->State.slot_powered[i] || ctx->State.slot_streaming[i]) {
          MtkCamStopStream(&ctx->Ops, &ctx->State, i);
        }
      }
    }
    if (ctx->TimerBoostActive) {
      ExSetTimerResolution(0, FALSE);
      ctx->TimerBoostActive = FALSE;
    }
    ctx->ActivePinCtx = NULL;
    InterlockedExchange(&ctx->ActiveStreamSlot, (LONG)MTK_CAM_ACTIVE_NONE);
    MtkCamUnlock(ctx);
  }
}

const KSDEVICE_DISPATCH gMtkCamDeviceDispatch = {
  MtkCamDeviceAdd,    /* Add */
  MtkCamDeviceStart,  /* Start */
  NULL,               /* PostStart */
  NULL,               /* QueryStop */
  NULL,               /* CancelStop */
  MtkCamDeviceStop,   /* Stop */
  NULL,               /* QueryRemove */
  NULL,               /* CancelRemove */
  MtkCamDeviceRemove, /* Remove */
  NULL,               /* QueryCapabilities */
  MtkCamDeviceStop,   /* SurpriseRemoval */
  NULL,               /* QueryPower */
  MtkCamDeviceSetPower, /* SetPower */
  NULL                /* QueryInterface */
};

static const KSDEVICE_DESCRIPTOR gMtkCamDeviceDescriptor = {
  &gMtkCamDeviceDispatch,
  2,
  gMtkCamFilterDescriptors,
  KSDEVICE_DESCRIPTOR_VERSION_2,
  0
};

/* ==================== Control Device IOCTL Dispatch ==================== */

static NTSTATUS HandleControlIoctl(PIRP Irp) {
  PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
  ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
  ULONG inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
  ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
  PVOID buf = Irp->AssociatedIrp.SystemBuffer;
  MTK_CAM_DEVICE_CTX *ctx = gActiveCamCtx;
  NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
  ULONG info = 0;

  if (!ctx) {
    st = STATUS_DEVICE_NOT_READY;
    goto done;
  }

  switch (code) {
    case IOCTL_MTK_CAM_GET_STATUS: {
      MTK_CAM_STATUS_INFO *out = (MTK_CAM_STATUS_INFO *)buf;
      uint32_t pwr = 0, con = 0;
      if (outLen < sizeof(*out)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      RtlZeroMemory(out, sizeof(*out));
      MtkCamLock(ctx);
      (void)EnsureHwReadyLocked(ctx);
      (void)CamOpQueryCamPwr(ctx, 0u, &pwr, &con);
      out->StructSize              = sizeof(*out);
      out->HwReady                 = ctx->HwReady ? 1u : 0u;
      out->FacpVerified            = ctx->FacpVerified ? 1u : 0u;
      out->BtProxyReachable        = ctx->BtProxyReachable ? 1u : 0u;
      out->MappedMmioCount         = ctx->MappedCount;
      out->DmaPhysAddr             = (uint32_t)ctx->DmaPhys[0].LowPart;
      out->DmaSizeBytes            = ctx->DmaVirt[1] ? (ctx->DmaBytes * 2u) : ctx->DmaBytes;
      out->PwrStatus               = pwr;
      out->CamPwrCon               = con;
      out->SlotPresent[0]          = ctx->State.slot_present[0];
      out->SlotPresent[1]          = ctx->State.slot_present[1];
      out->SlotChipId[0]           = ctx->State.slot_chip_id[0];
      out->SlotChipId[1]           = ctx->State.slot_chip_id[1];
      out->I2cTxOk                 = ctx->State.i2c_tx_ok;
      out->I2cTxErr                = ctx->State.i2c_tx_err;
      out->FramesCaptured          = ctx->State.frames_captured;
      out->FramesTimeout           = ctx->State.frames_timeout;
      out->LastIntStatus           = ctx->State.last_int_status;
      out->LastTgFrmSize           = ctx->State.last_tg_frmsize;
      out->LastCamsvCtl            = ctx->State.last_camsv_ctl;
      out->LastCamMuxChk           = ctx->State.last_cam_mux_chk;
      out->ActiveStreamSlot        = (uint32_t)ctx->ActiveStreamSlot;
      out->AvStreamFramesDelivered = (uint32_t)ctx->AvStreamFramesDelivered;
      out->AvStreamFramesFailed    = (uint32_t)ctx->AvStreamFramesFailed;
      out->CamsysCgCon             = CamOpRead32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_CG_CON);
      out->ImpIicWrapSCgSta        = CamOpRead32(ctx, MTK_CAM_REG_IMP_IIC_WRAP_S, MTK_CAM_IMP_S_CG_STA);
      out->LastProxyOpenNt         = (uint32_t)ctx->LastProxyOpenNt;
      out->LastProxyCallNt         = (uint32_t)ctx->LastProxyCallNt;
      MtkCamUnlock(ctx);
      info = sizeof(*out);
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_CAM_PROBE_SENSORS: {
      MTK_CAM_PROBE_RESULT *out = (MTK_CAM_PROBE_RESULT *)buf;
      uint16_t rearId = 0, frontId = 0;
      uint32_t pwr = 0, con = 0;
      if (outLen < sizeof(*out)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      RtlZeroMemory(out, sizeof(*out));
      MtkCamLock(ctx);
      if (ctx->ActiveStreamSlot != (LONG)MTK_CAM_ACTIVE_NONE) {
        MtkCamUnlock(ctx);
        st = STATUS_DEVICE_BUSY;
        break;
      }
      if (!EnsureHwReadyLocked(ctx)) {
        MtkCamUnlock(ctx);
        st = STATUS_DEVICE_NOT_READY;
        break;
      }
      out->StructSize    = sizeof(*out);
      out->RearExpected  = gCameraSensorProfiles[CAM_SENSOR_SLOT_REAR].chip_id_expect;
      out->FrontExpected = gCameraSensorProfiles[CAM_SENSOR_SLOT_FRONT].chip_id_expect;
      out->RearOk        = MtkCamProbeSlot(&ctx->Ops, &ctx->State, CAM_SENSOR_SLOT_REAR, &rearId) ? 1u : 0u;
      out->RearChipId    = rearId;
      out->FrontOk       = MtkCamProbeSlot(&ctx->Ops, &ctx->State, CAM_SENSOR_SLOT_FRONT, &frontId) ? 1u : 0u;
      out->FrontChipId   = frontId;
      out->I2cTxOk       = ctx->State.i2c_tx_ok;
      out->I2cTxErr      = ctx->State.i2c_tx_err;
      (void)CamOpQueryCamPwr(ctx, 0u, &pwr, &con);
      out->PwrStatus     = pwr;
      out->CamPwrCon     = con;
      MtkCamUnlock(ctx);
      info = sizeof(*out);
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_CAM_CAPTURE_FRAME: {
      MTK_CAM_CAPTURE_REQ req;
      MTK_CAM_CAPTURE_RESP *resp = (MTK_CAM_CAPTURE_RESP *)buf;
      ULONG payloadBytes, stride = 0, camsvIdx = 0;
      uint32_t srcW = 0, srcH = 0;
      ULONG bayerOrder = CAM_BAYER_GRBG;
      ULONG warmup, f, capOk = 0;
      uint8_t *dstPixels;

      if (inLen < sizeof(req)) { st = STATUS_INVALID_PARAMETER; break; }
      RtlCopyMemory(&req, buf, sizeof(req));
      if (req.Mode > MTK_CAM_MODE_TEST_PATTERN || req.Format > MTK_CAM_FMT_YUY2 ||
          req.OutWidth < 64u || req.OutWidth > 1920u || (req.OutWidth & 1u) != 0u ||
          req.OutHeight < 64u || req.OutHeight > 1440u || (req.OutHeight & 1u) != 0u) {
        st = STATUS_INVALID_PARAMETER;
        break;
      }
      if (req.TimeoutMs < 100u) req.TimeoutMs = 100u;
      if (req.TimeoutMs > 5000u) req.TimeoutMs = 5000u;
      warmup = (req.WarmupFrames > 4u) ? 4u : req.WarmupFrames;

      payloadBytes = (req.Format == MTK_CAM_FMT_NV12)
          ? (req.OutWidth * req.OutHeight * 3u / 2u)
          : (req.OutWidth * req.OutHeight * 2u);
      if (outLen < sizeof(*resp) + payloadBytes) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }

      RtlZeroMemory(resp, sizeof(*resp));
      dstPixels = (uint8_t *)(resp + 1);

      MtkCamLock(ctx);
      if (ctx->ActiveStreamSlot != (LONG)MTK_CAM_ACTIVE_NONE) {
        MtkCamUnlock(ctx);
        st = STATUS_DEVICE_BUSY;
        break;
      }
      if (!EnsureHwReadyLocked(ctx)) {
        MtkCamUnlock(ctx);
        st = STATUS_DEVICE_NOT_READY;
        break;
      }

      RtlZeroMemory(ctx->DmaVirt[0], ctx->DmaBytes);
      if (req.Mode == MTK_CAM_MODE_TEST_PATTERN) {
        srcW = 640u; srcH = 480u;
        stride = MtkCamComputeRaw10Stride(srcW);
        camsvIdx = 0u;
        bayerOrder = CAM_BAYER_GRBG;
        if (MtkCamStartTestPattern(&ctx->Ops, &ctx->State, camsvIdx,
                                   (uint32_t)ctx->DmaPhys[0].LowPart, srcW, srcH, stride)) {
          for (f = 0; f <= warmup; ++f) {
            capOk = MtkCamCaptureSingleFrame(&ctx->Ops, &ctx->State, camsvIdx,
                                             (uint32_t)ctx->DmaPhys[0].LowPart, req.TimeoutMs) ? 1u : 0u;
          }
        }
        /* Stop CAMSV2 + SW_RST + SENINF_TG/CTRL test model cleanly */
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_TG_VF_CON, 0u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_MODULE_EN, 0u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_FBC_IMGO_CTL1, 0u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_SW_CTL, 1u);
        CamOpDelayUs(ctx, 50u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_SW_CTL, 4u);
        CamOpDelayUs(ctx, 50u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_SW_CTL, 0u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_TG_OFF(0u) + 0x08u, 0u);
        CamOpWrite32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_CTRL_OFF(0u) + 0x20u, 0u);
      } else {
        uint32_t slot = req.Mode;
        const CAM_SENSOR_PROFILE *prof = &gCameraSensorProfiles[slot];
        stride = MtkCamComputeRaw10Stride(prof->preview_width);
        camsvIdx = prof->camsv_idx;
        bayerOrder = prof->bayer_order;
        if (MtkCamStartSensorStream(&ctx->Ops, &ctx->State, slot,
                                    (uint32_t)ctx->DmaPhys[0].LowPart, stride, &srcW, &srcH)) {
          for (f = 0; f <= warmup; ++f) {
            capOk = MtkCamCaptureSingleFrame(&ctx->Ops, &ctx->State, camsvIdx,
                                             (uint32_t)ctx->DmaPhys[0].LowPart, req.TimeoutMs) ? 1u : 0u;
          }
          MtkCamStopStream(&ctx->Ops, &ctx->State, slot);
        }
      }

      /* Compute honest raw DMA byte statistics (never fake pixels) */
      {
        const uint8_t *raw = (const uint8_t *)ctx->DmaVirt[0];
        ULONG totalBytes = srcH * stride;
        ULONG sampleBytes = (totalBytes > 262144u) ? 262144u : totalBytes;
        ULONG nz = 0, rmin = 255, rmax = 0;
        ULONGLONG rsum = 0;
        ULONG idx;
        for (idx = 0; idx < sampleBytes; ++idx) {
          uint8_t b = raw[idx];
          if (b != 0u) nz++;
          if (b < rmin) rmin = b;
          if (b > rmax) rmax = b;
          rsum += b;
        }
        resp->RawSampleBytes  = sampleBytes;
        resp->RawNonZeroBytes = nz;
        resp->RawMin          = sampleBytes ? rmin : 0u;
        resp->RawMax          = sampleBytes ? rmax : 0u;
        resp->RawAvg          = sampleBytes ? (uint32_t)(rsum / sampleBytes) : 0u;

        if (srcW >= 4u && srcH >= 4u && stride > 0u) {
          if (req.Format == MTK_CAM_FMT_NV12) {
            MtkBayerRaw10PackedToNv12Ex(raw, srcW, srcH, stride, bayerOrder, 1u,
                                        dstPixels, req.OutWidth, req.OutHeight,
                                        ctx->DemosaicScratch, NULL);
          } else {
            MtkBayerRaw10PackedToYuy2Ex(raw, srcW, srcH, stride, bayerOrder, 1u,
                                        dstPixels, req.OutWidth, req.OutHeight,
                                        ctx->DemosaicScratch, NULL);
          }
          {
            ULONG yCount = req.OutWidth * req.OutHeight;
            ULONG ymin = 255, ymax = 0;
            ULONGLONG ysum = 0;
            for (idx = 0; idx < yCount; ++idx) {
              uint8_t yv = (req.Format == MTK_CAM_FMT_NV12) ? dstPixels[idx] : dstPixels[idx * 2u];
              if (yv < ymin) ymin = yv;
              if (yv > ymax) ymax = yv;
              ysum += yv;
            }
            resp->YMin = ymin;
            resp->YMax = ymax;
            resp->YAvg = yCount ? (uint32_t)(ysum / yCount) : 0u;
          }
        }
      }

      resp->StructSize    = sizeof(*resp);
      resp->CaptureOk     = capOk;
      resp->Mode          = req.Mode;
      resp->SrcWidth      = srcW;
      resp->SrcHeight     = srcH;
      resp->DstWidth      = req.OutWidth;
      resp->DstHeight     = req.OutHeight;
      resp->Format        = req.Format;
      resp->LastIntStatus = ctx->State.last_int_status;
      resp->LastTgFrmSize = ctx->State.last_tg_frmsize;
      resp->LastCamsvCtl  = ctx->State.last_camsv_ctl;
      resp->LastCamMuxChk = ctx->State.last_cam_mux_chk;
      resp->PayloadBytes  = payloadBytes;
      MtkCamUnlock(ctx);

      info = sizeof(*resp) + payloadBytes;
      st = STATUS_SUCCESS;
      break;
    }

    case IOCTL_MTK_CAM_DEBUG_REGS: {
      MTK_CAM_DEBUG_REGS_INFO *out = (MTK_CAM_DEBUG_REGS_INFO *)buf;
      ULONG cm;
      if (outLen < sizeof(*out)) { st = STATUS_BUFFER_TOO_SMALL; break; }
      RtlZeroMemory(out, sizeof(*out));
      MtkCamLock(ctx);
      out->StructSize       = sizeof(*out);
      out->CamsysCgCon      = CamOpRead32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_CG_CON);
      out->Larb13NonSec0    = CamOpRead32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB13_OFF + 0x0380u);
      out->SeninfTopMuxCtrl0= CamOpRead32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_SENINF_TOP + 0x10u);
      out->SeninfCamMuxEn   = CamOpRead32(ctx, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_SENINF_CAM_MUX + MTK_CAM_MUX_EN);
      for (cm = 0; cm < 8u; ++cm) {
        out->SeninfCamMuxChk[cm] = CamOpRead32(ctx, MTK_CAM_REG_CAMSYS_MAIN,
            MTK_CAMSYS_SENINF_CAM_MUX + MTK_CAM_MUX_CHK_RES(3u + cm));
      }
      out->Camsv2ModEn      = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_MODULE_EN);
      out->Camsv2IntSta     = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_INT_STATUS);
      out->Camsv2TgFrmSize  = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_TG_FRMSIZE_ST);
      out->Camsv2FbcCtl2    = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_FBC_IMGO_CTL2);
      out->Camsv3ModEn      = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_STRIDE + MTK_CAMSV_MODULE_EN);
      out->Camsv3IntSta     = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_STRIDE + MTK_CAMSV_INT_STATUS);
      out->Camsv3TgFrmSize  = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_STRIDE + MTK_CAMSV_TG_FRMSIZE_ST);
      out->Camsv3FbcCtl2    = CamOpRead32(ctx, MTK_CAM_REG_CAMSV, MTK_CAMSV_STRIDE + MTK_CAMSV_FBC_IMGO_CTL2);
      out->Csi0DphySta      = CamOpRead32(ctx, MTK_CAM_REG_MIPI_RX_ANA, MTK_MIPI_CSI0_DPHY + 0x00u);
      out->Csi1DphySta      = CamOpRead32(ctx, MTK_CAM_REG_MIPI_RX_ANA, MTK_MIPI_CSI1_DPHY + 0x00u);
      MtkCamUnlock(ctx);
      info = sizeof(*out);
      st = STATUS_SUCCESS;
      break;
    }

    default:
      st = STATUS_INVALID_DEVICE_REQUEST;
      break;
  }

done:
  Irp->IoStatus.Status = st;
  Irp->IoStatus.Information = info;
  IoCompleteRequest(Irp, IO_NO_INCREMENT);
  return st;
}

static BOOLEAN MtkCamFastIoRead(
    PFILE_OBJECT FileObject,
    PLARGE_INTEGER FileOffset,
    ULONG Length,
    BOOLEAN Wait,
    ULONG LockKey,
    PVOID Buffer,
    PIO_STATUS_BLOCK IoStatus,
    PDEVICE_OBJECT DeviceObject) {
  if (DeviceObject == gControlDevice) return FALSE;
  if (gKsFastIo && gKsFastIo->FastIoRead) {
    return gKsFastIo->FastIoRead(FileObject, FileOffset, Length, Wait, LockKey, Buffer, IoStatus, DeviceObject);
  }
  return FALSE;
}

static BOOLEAN MtkCamFastIoWrite(
    PFILE_OBJECT FileObject,
    PLARGE_INTEGER FileOffset,
    ULONG Length,
    BOOLEAN Wait,
    ULONG LockKey,
    PVOID Buffer,
    PIO_STATUS_BLOCK IoStatus,
    PDEVICE_OBJECT DeviceObject) {
  if (DeviceObject == gControlDevice) return FALSE;
  if (gKsFastIo && gKsFastIo->FastIoWrite) {
    return gKsFastIo->FastIoWrite(FileObject, FileOffset, Length, Wait, LockKey, Buffer, IoStatus, DeviceObject);
  }
  return FALSE;
}

static BOOLEAN MtkCamFastIoDeviceControl(
    PFILE_OBJECT FileObject,
    BOOLEAN Wait,
    PVOID InputBuffer OPTIONAL,
    ULONG InputBufferLength,
    PVOID OutputBuffer OPTIONAL,
    ULONG OutputBufferLength,
    ULONG IoControlCode,
    PIO_STATUS_BLOCK IoStatus,
    PDEVICE_OBJECT DeviceObject) {
  if (DeviceObject == gControlDevice) {
    return FALSE; /* Always route control device cleanly to IRP_MJ_DEVICE_CONTROL */
  }
  if (gKsFastIo && gKsFastIo->FastIoDeviceControl) {
    return gKsFastIo->FastIoDeviceControl(
        FileObject, Wait, InputBuffer, InputBufferLength,
        OutputBuffer, OutputBufferLength, IoControlCode, IoStatus, DeviceObject);
  }
  return FALSE;
}

static NTSTATUS MtkCamDispatchAny(PDEVICE_OBJECT DevObj, PIRP Irp) {
  PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
  UCHAR mj = sp->MajorFunction;

  if (DevObj == gControlDevice) {
    if (mj == IRP_MJ_DEVICE_CONTROL) {
      return HandleControlIoctl(Irp);
    }
    if (mj == IRP_MJ_CREATE || mj == IRP_MJ_CLOSE ||
        mj == IRP_MJ_CLEANUP || mj == IRP_MJ_FLUSH_BUFFERS) {
      Irp->IoStatus.Status = STATUS_SUCCESS;
      Irp->IoStatus.Information = 0;
      IoCompleteRequest(Irp, IO_NO_INCREMENT);
      return STATUS_SUCCESS;
    }
    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
  }

  if (mj <= IRP_MJ_MAXIMUM_FUNCTION && gKsMajor[mj]) {
    return gKsMajor[mj](DevObj, Irp);
  }
  Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
  Irp->IoStatus.Information = 0;
  IoCompleteRequest(Irp, IO_NO_INCREMENT);
  return STATUS_INVALID_DEVICE_REQUEST;
}

static VOID MtkCamDriverUnload(PDRIVER_OBJECT DriverObject) {
  UNICODE_STRING dosName;
  if (gControlDevice) {
    RtlInitUnicodeString(&dosName, MTK_CAM_DOS_DEVICE_NAME);
    IoDeleteSymbolicLink(&dosName);
    IoDeleteDevice(gControlDevice);
    gControlDevice = NULL;
  }
  if (gKsFastIo) {
    DriverObject->FastIoDispatch = gKsFastIo;
  }
  if (gKsUnload) {
    gKsUnload(DriverObject);
  }
}

/* ==================== DriverEntry ==================== */

NTSTATUS DriverEntry(IN PDRIVER_OBJECT DriverObject, IN PUNICODE_STRING RegistryPath) {
  NTSTATUS st;
  UNICODE_STRING ntName, dosName;
  ULONG i;

  st = KsInitializeDriver(DriverObject, RegistryPath, &gMtkCamDeviceDescriptor);
  if (!NT_SUCCESS(st)) {
    return st;
  }

  /* Save ALL 28 AVStream major functions + FastIoDispatch so ZERO control-device IRPs can ever reach ks.sys */
  for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i) {
    gKsMajor[i] = DriverObject->MajorFunction[i];
  }
  gKsUnload = DriverObject->DriverUnload;
  gKsFastIo = DriverObject->FastIoDispatch;
  if (gKsFastIo && gKsFastIo->SizeOfFastIoDispatch <= sizeof(gCamFastIo)) {
    RtlZeroMemory(&gCamFastIo, sizeof(gCamFastIo));
    RtlCopyMemory(&gCamFastIo, gKsFastIo, gKsFastIo->SizeOfFastIoDispatch);
    gCamFastIo.FastIoRead = MtkCamFastIoRead;
    gCamFastIo.FastIoWrite = MtkCamFastIoWrite;
    gCamFastIo.FastIoDeviceControl = MtkCamFastIoDeviceControl;
    DriverObject->FastIoDispatch = &gCamFastIo;
  }

  RtlInitUnicodeString(&ntName, MTK_CAM_NT_DEVICE_NAME);
  RtlInitUnicodeString(&dosName, MTK_CAM_DOS_DEVICE_NAME);
  st = IoCreateDevice(DriverObject, 0, &ntName, FILE_DEVICE_VIDEO, FILE_DEVICE_SECURE_OPEN, FALSE, &gControlDevice);
  if (NT_SUCCESS(st)) {
    gControlDevice->Flags |= DO_BUFFERED_IO;
    st = IoCreateSymbolicLink(&dosName, &ntName);
    if (!NT_SUCCESS(st)) {
      IoDeleteDevice(gControlDevice);
      gControlDevice = NULL;
    } else {
      gControlDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    }
  }

  for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i) {
    DriverObject->MajorFunction[i] = MtkCamDispatchAny;
  }
  DriverObject->DriverUnload = MtkCamDriverUnload;
  return STATUS_SUCCESS;
}
