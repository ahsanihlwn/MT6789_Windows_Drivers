/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 ISP 6s AVStream Video Capture Filters (Rear SK Hynix HI1333 + Front Samsung S5K4HAYX).
 * Publishes standard Windows KSCATEGORY_VIDEO_CAMERA / CAPTURE / VIDEO endpoints (NV12 & YUY2)
 * using synchronous PASSIVE_LEVEL pin-centric AVStream processing (zero custom kernel threads).
 */
#include "MtkCamDrv.h"

/* Standard FOURCC media subtypes (defined explicitly to stay WDK-self-contained) */
#define MTK_FOURCC_NV12  0x3231564Eu  /* 'NV12' */
#define MTK_FOURCC_YUY2  0x32595559u  /* 'YUY2' */

const GUID GUID_MTK_CAM_FILTER_REAR  = { STATIC_GUID_MTK_CAM_FILTER_REAR };
const GUID GUID_MTK_CAM_FILTER_FRONT = { STATIC_GUID_MTK_CAM_FILTER_FRONT };

#define STATIC_MTK_SUBTYPE_NV12 \
  0x3231564EL, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
#define STATIC_MTK_SUBTYPE_YUY2 \
  0x32595559L, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71

static const GUID kMtkSubtypeYuy2 = {
  0x32595559L, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 }
};

/* Helper macro to declare a clean KS_DATARANGE_VIDEO entry */
#define MTK_DEFINE_VIDEO_RANGE(Name, SubtypeMacro, FourCC, Bpp, Width, Height, ImgBytes) \
static const KS_DATARANGE_VIDEO Name = { \
  { \
    sizeof(KS_DATARANGE_VIDEO), \
    0, \
    (ImgBytes), \
    0, \
    { STATIC_KSDATAFORMAT_TYPE_VIDEO }, \
    { SubtypeMacro }, \
    { STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO } \
  }, \
  TRUE,  /* bFixedSizeSamples */ \
  FALSE, /* bTemporalCompression */ \
  0, \
  0, \
  { \
    { STATIC_KSDATAFORMAT_SPECIFIER_VIDEOINFO }, \
    0, \
    { (Width), (Height) }, \
    { (Width), (Height) }, \
    { (Width), (Height) }, \
    1, 1, 1, 1, \
    { (Width), (Height) }, \
    { (Width), (Height) }, \
    1, 1, 0, 0, 0, 0, \
    333333LL,   /* 30 fps */ \
    666667LL,   /* 15 fps */ \
    (LONG)((ImgBytes) * 8u * 15u), \
    (LONG)((ImgBytes) * 8u * 30u) \
  }, \
  { \
    { 0, 0, (Width), (Height) }, \
    { 0, 0, (Width), (Height) }, \
    (DWORD)((ImgBytes) * 8u * 30u), \
    0, \
    333333LL, \
    { \
      sizeof(KS_BITMAPINFOHEADER), \
      (Width), \
      (Height), \
      1, \
      (Bpp), \
      (FourCC), \
      (ImgBytes), \
      0, 0, 0, 0 \
    } \
  } \
}

MTK_DEFINE_VIDEO_RANGE(gRangeNv12_640x480,  STATIC_MTK_SUBTYPE_NV12, MTK_FOURCC_NV12, 12,  640, 480,  640u * 480u * 3u / 2u);
MTK_DEFINE_VIDEO_RANGE(gRangeNv12_1280x720, STATIC_MTK_SUBTYPE_NV12, MTK_FOURCC_NV12, 12, 1280, 720, 1280u * 720u * 3u / 2u);
MTK_DEFINE_VIDEO_RANGE(gRangeYuy2_640x480,  STATIC_MTK_SUBTYPE_YUY2, MTK_FOURCC_YUY2, 16,  640, 480,  640u * 480u * 2u);
MTK_DEFINE_VIDEO_RANGE(gRangeYuy2_1280x720, STATIC_MTK_SUBTYPE_YUY2, MTK_FOURCC_YUY2, 16, 1280, 720, 1280u * 720u * 2u);

static const PKSDATARANGE gMtkCamPinDataRanges[] = {
  (PKSDATARANGE)&gRangeNv12_640x480,
  (PKSDATARANGE)&gRangeNv12_1280x720,
  (PKSDATARANGE)&gRangeYuy2_640x480,
  (PKSDATARANGE)&gRangeYuy2_1280x720
};

DECLARE_SIMPLE_FRAMING_EX(
    gMtkCamAllocatorFraming,
    STATIC_KSMEMORY_TYPE_KERNEL_NONPAGED,
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    8,
    0,
    640u * 480u * 3u / 2u,
    1280u * 720u * 2u
);

typedef struct _MTK_CAM_PIN_CTX {
  MTK_CAM_DEVICE_CTX *DevCtx;
  PKSPIN              Pin;
  ULONG               Slot;
  ULONG               Width;
  ULONG               Height;
  ULONG               FourCC;
  ULONG               FrameBytes;
  ULONG               SrcWidth;
  ULONG               SrcHeight;
  ULONG               RawStride;
  LONGLONG            FrameInterval;
  ULONGLONG           FrameIndex;
  LONGLONG            LastPts100ns;
  ULONG               InFlightBuf;
  BOOLEAN             HasInFlight;
  uint32_t            AeExpProduct;   /* shutter_lines * gain_x16 */
  uint16_t            AeLastShutter;
  uint16_t            AeLastGainX16;
  BOOLEAN             Running;
} MTK_CAM_PIN_CTX;

static ULONG ResolveFilterSlot(PKSFILTER Filter) {
  if (Filter && Filter->Descriptor && Filter->Descriptor->ReferenceGuid &&
      IsEqualGUID(Filter->Descriptor->ReferenceGuid, &GUID_MTK_CAM_FILTER_FRONT)) {
    return CAM_SENSOR_SLOT_FRONT;
  }
  return CAM_SENSOR_SLOT_REAR;
}

static VOID ApplyVideoFormat(MTK_CAM_PIN_CTX *pctx, const KS_DATAFORMAT_VIDEOINFOHEADER *fmt) {
  ULONG w = 640u, h = 480u, fcc = MTK_FOURCC_NV12;
  if (fmt && fmt->DataFormat.FormatSize >= sizeof(KS_DATAFORMAT_VIDEOINFOHEADER)) {
    LONG bw = fmt->VideoInfoHeader.bmiHeader.biWidth;
    LONG bh = fmt->VideoInfoHeader.bmiHeader.biHeight;
    if (bw > 0) w = (ULONG)bw;
    if (bh != 0) h = (ULONG)(bh < 0 ? -bh : bh);
    fcc = fmt->VideoInfoHeader.bmiHeader.biCompression;
    if (fcc != MTK_FOURCC_NV12 && fcc != MTK_FOURCC_YUY2) {
      fcc = IsEqualGUID(&fmt->DataFormat.SubFormat, &kMtkSubtypeYuy2) ? MTK_FOURCC_YUY2 : MTK_FOURCC_NV12;
    }
    pctx->FrameInterval = fmt->VideoInfoHeader.AvgTimePerFrame ? fmt->VideoInfoHeader.AvgTimePerFrame : 333333LL;
  } else {
    pctx->FrameInterval = 333333LL;
  }
  pctx->Width = w;
  pctx->Height = h;
  pctx->FourCC = fcc;
  pctx->FrameBytes = (fcc == MTK_FOURCC_NV12) ? (w * h * 3u / 2u) : (w * h * 2u);
}

/* ==================== Synchronous Sensor Start / Stop & Closed-Loop HW AE/AG ==================== */

static VOID UpdateHardwareAeAgLocked(MTK_CAM_PIN_CTX *pctx, uint32_t avgG) {
  MTK_CAM_DEVICE_CTX *ctx = pctx->DevCtx;
  uint32_t maxShutter = (pctx->Slot == CAM_SENSOR_SLOT_REAR) ? 3344u : 2520u;
  uint32_t minProd = 128u * 16u;               /* 128 lines * 1.0x gain */
  uint32_t maxProd = maxShutter * 240u;        /* 30fps full frame * 15.0x gain */
  uint32_t curProd = pctx->AeExpProduct;
  uint32_t targetProd;
  uint16_t newShutter, newGainX16;

  /* Wide deadband [140..270] around target 200 prevents exposure hunting/flicker */
  if (avgG >= 140u && avgG <= 270u) {
    return;
  }
  {
    uint32_t effG = (avgG < 18u) ? 18u : avgG;
    uint64_t ideal = ((uint64_t)curProd * 200ULL) / (uint64_t)effG;
    /* Dampen step (50% blend) for smooth convergence without overshoot */
    uint64_t blended = ((uint64_t)curProd + ideal) >> 1;
    if (blended < minProd) blended = minProd;
    if (blended > maxProd) blended = maxProd;
    targetProd = (uint32_t)blended;
  }

  /* Exposure-first split: maximize shutter up to 30fps before increasing analog gain */
  if (targetProd <= maxShutter * 16u) {
    newShutter = (uint16_t)(targetProd / 16u);
    if (newShutter < 16u) newShutter = 16u;
    newGainX16 = 16u;
  } else {
    newShutter = (uint16_t)maxShutter;
    newGainX16 = (uint16_t)(targetProd / maxShutter);
    if (newGainX16 < 16u) newGainX16 = 16u;
    if (newGainX16 > 240u) newGainX16 = 240u;
  }

  pctx->AeExpProduct = (uint32_t)newShutter * (uint32_t)newGainX16;
  if (newShutter != pctx->AeLastShutter || newGainX16 != pctx->AeLastGainX16) {
    if (MtkCamSetSensorExposureGain(&ctx->Ops, &ctx->State, pctx->Slot, newShutter, newGainX16)) {
      pctx->AeLastShutter = newShutter;
      pctx->AeLastGainX16 = newGainX16;
    }
  }
}

static NTSTATUS StartSensorForPin(MTK_CAM_PIN_CTX *pctx) {
  MTK_CAM_DEVICE_CTX *ctx;
  const CAM_SENSOR_PROFILE *prof;
  uint32_t srcW = 0, srcH = 0;
  ULONG stride;
  BOOLEAN started = FALSE;

  if (!pctx || !pctx->DevCtx) return STATUS_INVALID_DEVICE_STATE;
  ctx = pctx->DevCtx;
  prof = &gCameraSensorProfiles[pctx->Slot];
  stride = MtkCamComputeRaw10Stride(prof->preview_width);

  MtkCamLock(ctx);
  if (pctx->Running && ctx->ActivePinCtx == pctx) {
    MtkCamUnlock(ctx);
    return STATUS_SUCCESS;
  }

  /* Preempt any previously active camera pin cleanly (Windows 11 Camera App Front<->Rear switch
   * frequently transitions the new pin to RUN before the old pin reaches STOP!). */
  if (ctx->ActivePinCtx != NULL && ctx->ActivePinCtx != pctx) {
    MTK_CAM_PIN_CTX *oldPin = (MTK_CAM_PIN_CTX *)ctx->ActivePinCtx;
    MtkCamStopStream(&ctx->Ops, &ctx->State, oldPin->Slot);
    oldPin->Running     = FALSE;
    oldPin->HasInFlight = FALSE;
    ctx->ActivePinCtx   = NULL;
    InterlockedExchange(&ctx->ActiveStreamSlot, (LONG)MTK_CAM_ACTIVE_NONE);
  }

  if (!ctx->HwReady && ctx->FacpVerified && ctx->MappedCount == MTK_CAM_REG_COUNT && ctx->DmaVirt[0]) {
    if (MtkCamInitSubsystem(&ctx->Ops, &ctx->State)) {
      ctx->HwReady = TRUE;
    }
  }

  if (ctx->HwReady && ctx->DmaVirt[0]) {
    if (!ctx->TimerBoostActive) {
      ExSetTimerResolution(10000, TRUE); /* 1ms sleep precision, 0% CPU spin during VSYNC wait */
      ctx->TimerBoostActive = TRUE;
    }
    RtlZeroMemory(ctx->DmaVirt[0], ctx->DmaBytes);
    if (ctx->DmaVirt[1]) {
      RtlZeroMemory(ctx->DmaVirt[1], ctx->DmaBytes);
    }
    if (MtkCamStartSensorStream(&ctx->Ops, &ctx->State, pctx->Slot,
                                (uint32_t)ctx->DmaPhys[0].LowPart, stride, &srcW, &srcH)) {
      /* Warm up 1 frame so first delivered AVStream frame has settled sensor exposure,
       * then immediately enqueue Buf 0 into CAMSV2 for zero-bubble ping-pong streaming! */
      (void)MtkCamCaptureSingleFrame(&ctx->Ops, &ctx->State, prof->camsv_idx,
                                     (uint32_t)ctx->DmaPhys[0].LowPart, 500u);
      MtkCamEnqueueFrame(&ctx->Ops, prof->camsv_idx, (uint32_t)ctx->DmaPhys[0].LowPart);
      started = TRUE;
    }
  }

  if (!started) {
    if (ctx->TimerBoostActive) {
      ExSetTimerResolution(0, FALSE);
      ctx->TimerBoostActive = FALSE;
    }
    MtkCamUnlock(ctx);
    return STATUS_UNSUCCESSFUL;
  }

  pctx->SrcWidth      = srcW;
  pctx->SrcHeight     = srcH;
  pctx->RawStride     = stride;
  pctx->FrameIndex    = 0;
  pctx->LastPts100ns  = 0;
  pctx->InFlightBuf   = 0u;
  pctx->HasInFlight   = TRUE;
  if (ctx->DemosaicScratch) {
    ctx->DemosaicScratch->gains_valid = 0u;
  }
  if (pctx->Slot == CAM_SENSOR_SLOT_REAR) {
    pctx->AeLastShutter = 3344u;
    pctx->AeLastGainX16 = 96u;  /* 6.0x initial indoor gain */
  } else {
    pctx->AeLastShutter = 2048u;
    pctx->AeLastGainX16 = 80u;  /* 5.0x stock S5K4HAYX initial gain */
  }
  pctx->AeExpProduct  = (uint32_t)pctx->AeLastShutter * (uint32_t)pctx->AeLastGainX16;
  pctx->Running       = TRUE;
  ctx->ActivePinCtx   = pctx;
  InterlockedExchange(&ctx->ActiveStreamSlot, (LONG)pctx->Slot);
  MtkCamUnlock(ctx);
  return STATUS_SUCCESS;
}

static VOID StopSensorForPin(MTK_CAM_PIN_CTX *pctx) {
  MTK_CAM_DEVICE_CTX *ctx;
  if (!pctx || !pctx->DevCtx) return;
  ctx = pctx->DevCtx;

  MtkCamLock(ctx);
  if (ctx->ActivePinCtx == pctx) {
    MtkCamStopStream(&ctx->Ops, &ctx->State, pctx->Slot);
    ctx->ActivePinCtx = NULL;
    InterlockedExchange(&ctx->ActiveStreamSlot, (LONG)MTK_CAM_ACTIVE_NONE);
    if (ctx->TimerBoostActive) {
      ExSetTimerResolution(0, FALSE);
      ctx->TimerBoostActive = FALSE;
    }
  }
  pctx->HasInFlight = FALSE;
  pctx->Running     = FALSE;
  MtkCamUnlock(ctx);
}

/* ==================== Pin Dispatch Callbacks ==================== */

static NTSTATUS MtkCamPinIntersectHandler(
    IN PVOID Context,
    IN PIRP Irp,
    IN PKSP_PIN PinInstance,
    IN PKSDATARANGE CallerDataRange,
    IN PKSDATARANGE DescriptorDataRange,
    IN ULONG DataBufferSize,
    OUT PVOID Data OPTIONAL,
    OUT PULONG DataSize) {
  const KS_DATARANGE_VIDEO *descRange = (const KS_DATARANGE_VIDEO *)DescriptorDataRange;
  KS_DATAFORMAT_VIDEOINFOHEADER *outFmt;

  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Irp);
  UNREFERENCED_PARAMETER(PinInstance);

  if (!CallerDataRange || !DescriptorDataRange || !DataSize) {
    return STATUS_INVALID_PARAMETER;
  }
  if (!IsEqualGUID(&CallerDataRange->MajorFormat, &KSDATAFORMAT_TYPE_WILDCARD) &&
      !IsEqualGUID(&CallerDataRange->MajorFormat, &descRange->DataRange.MajorFormat)) {
    return STATUS_NO_MATCH;
  }
  if (!IsEqualGUID(&CallerDataRange->SubFormat, &KSDATAFORMAT_SUBTYPE_WILDCARD) &&
      !IsEqualGUID(&CallerDataRange->SubFormat, &descRange->DataRange.SubFormat)) {
    return STATUS_NO_MATCH;
  }
  if (!IsEqualGUID(&CallerDataRange->Specifier, &KSDATAFORMAT_SPECIFIER_WILDCARD) &&
      !IsEqualGUID(&CallerDataRange->Specifier, &descRange->DataRange.Specifier)) {
    return STATUS_NO_MATCH;
  }
  if (IsEqualGUID(&CallerDataRange->Specifier, &descRange->DataRange.Specifier) &&
      CallerDataRange->FormatSize >= sizeof(KS_DATARANGE_VIDEO)) {
    const KS_DATARANGE_VIDEO *callerVid = (const KS_DATARANGE_VIDEO *)CallerDataRange;
    LONG cw = callerVid->VideoInfoHeader.bmiHeader.biWidth;
    LONG ch = callerVid->VideoInfoHeader.bmiHeader.biHeight;
    if (ch < 0) ch = -ch;
    if (cw > 0 && ch > 0 &&
        (cw != descRange->VideoInfoHeader.bmiHeader.biWidth ||
         ch != descRange->VideoInfoHeader.bmiHeader.biHeight)) {
      return STATUS_NO_MATCH;
    }
  }

  *DataSize = sizeof(KS_DATAFORMAT_VIDEOINFOHEADER);
  if (DataBufferSize == 0) {
    return STATUS_BUFFER_OVERFLOW;
  }
  if (DataBufferSize < sizeof(KS_DATAFORMAT_VIDEOINFOHEADER) || !Data) {
    return STATUS_BUFFER_TOO_SMALL;
  }

  outFmt = (KS_DATAFORMAT_VIDEOINFOHEADER *)Data;
  RtlZeroMemory(outFmt, sizeof(*outFmt));
  outFmt->DataFormat            = descRange->DataRange;
  outFmt->DataFormat.FormatSize = sizeof(KS_DATAFORMAT_VIDEOINFOHEADER);
  outFmt->VideoInfoHeader       = descRange->VideoInfoHeader;
  return STATUS_SUCCESS;
}

static NTSTATUS MtkCamPinCreate(IN PKSPIN Pin, IN PIRP Irp) {
  PKSFILTER filter = KsPinGetParentFilter(Pin);
  PKSDEVICE device = KsFilterGetDevice(filter);
  MTK_CAM_DEVICE_CTX *devCtx = device ? (MTK_CAM_DEVICE_CTX *)device->Context : NULL;
  MTK_CAM_PIN_CTX *pctx;

  UNREFERENCED_PARAMETER(Irp);
  if (!devCtx) return STATUS_DEVICE_NOT_READY;

  pctx = (MTK_CAM_PIN_CTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MTK_CAM_PIN_CTX), MTK_CAM_POOL_TAG);
  if (!pctx) return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(pctx, sizeof(*pctx));
  pctx->DevCtx = devCtx;
  pctx->Pin    = Pin;
  pctx->Slot   = ResolveFilterSlot(filter);

  ApplyVideoFormat(pctx, (const KS_DATAFORMAT_VIDEOINFOHEADER *)Pin->ConnectionFormat);
  Pin->StreamHeaderSize = sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO);
  Pin->Context = pctx;
  return STATUS_SUCCESS;
}

static NTSTATUS MtkCamPinClose(IN PKSPIN Pin, IN PIRP Irp) {
  MTK_CAM_PIN_CTX *pctx = (MTK_CAM_PIN_CTX *)Pin->Context;
  UNREFERENCED_PARAMETER(Irp);
  if (pctx) {
    StopSensorForPin(pctx);
    ExFreePoolWithTag(pctx, MTK_CAM_POOL_TAG);
    Pin->Context = NULL;
  }
  return STATUS_SUCCESS;
}

static NTSTATUS MtkCamPinSetDataFormat(
    IN PKSPIN Pin,
    IN PKSDATAFORMAT OldFormat OPTIONAL,
    IN PKSMULTIPLE_ITEM OldAttributeList OPTIONAL,
    IN const KSDATARANGE *DataRange,
    IN const KSATTRIBUTE_LIST *AttributeRange OPTIONAL) {
  MTK_CAM_PIN_CTX *pctx = (MTK_CAM_PIN_CTX *)Pin->Context;
  UNREFERENCED_PARAMETER(OldFormat);
  UNREFERENCED_PARAMETER(OldAttributeList);
  UNREFERENCED_PARAMETER(DataRange);
  UNREFERENCED_PARAMETER(AttributeRange);
  if (pctx && Pin->ConnectionFormat) {
    ApplyVideoFormat(pctx, (const KS_DATAFORMAT_VIDEOINFOHEADER *)Pin->ConnectionFormat);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS MtkCamPinSetDeviceState(
    IN PKSPIN Pin,
    IN KSSTATE ToState,
    IN KSSTATE FromState) {
  MTK_CAM_PIN_CTX *pctx = (MTK_CAM_PIN_CTX *)Pin->Context;
  if (!pctx) return STATUS_INVALID_DEVICE_STATE;

  if (ToState == KSSTATE_RUN && FromState != KSSTATE_RUN) {
    return StartSensorForPin(pctx);
  }
  if (FromState == KSSTATE_RUN && ToState != KSSTATE_RUN) {
    StopSensorForPin(pctx);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS MtkCamPinProcess(IN PKSPIN Pin) {
  MTK_CAM_PIN_CTX *pctx = (MTK_CAM_PIN_CTX *)Pin->Context;
  MTK_CAM_DEVICE_CTX *ctx;
  const CAM_SENSOR_PROFILE *prof;
  PKSSTREAM_POINTER sp;
  int capOk;

  if (!pctx || !pctx->Running || !pctx->DevCtx) {
    /* Return STATUS_PENDING (NOT STATUS_SUCCESS!) so ks.sys stops calling Process()
     * instead of spinning forever on unadvanced LeadingEdge buffers! */
    return STATUS_PENDING;
  }
  if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
    return STATUS_PENDING;
  }
  ctx = pctx->DevCtx;
  prof = &gCameraSensorProfiles[pctx->Slot];

  sp = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
  if (!sp) {
    return STATUS_SUCCESS;
  }

  MtkCamLock(ctx);
  if (!pctx->Running || ctx->ActivePinCtx != pctx || !ctx->DmaVirt[0]) {
    MtkCamUnlock(ctx);
    KsStreamPointerUnlock(sp, FALSE);
    return STATUS_PENDING;
  }

  {
    BOOLEAN pingPong = (ctx->DmaVirt[1] != NULL) ? TRUE : FALSE;
    ULONG curBuf = pctx->HasInFlight ? pctx->InFlightBuf : 0u;
    const uint8_t *curVirt = (const uint8_t *)ctx->DmaVirt[curBuf];
    uint32_t avgG = 200u;

    if (!pctx->HasInFlight) {
      MtkCamEnqueueFrame(&ctx->Ops, prof->camsv_idx, (uint32_t)ctx->DmaPhys[curBuf].LowPart);
      pctx->InFlightBuf = curBuf;
      pctx->HasInFlight = TRUE;
    }

    capOk = MtkCamWaitFrameDone(&ctx->Ops, &ctx->State, prof->camsv_idx, 500u);
    pctx->HasInFlight = FALSE;

    if (capOk && pingPong) {
      /* Immediately arm the alternate DMA buffer so CAMSV2 captures frame N+1
       * in parallel while the CPU demosaics frame N from curBuf outside HwLock! */
      ULONG nextBuf = 1u - curBuf;
      MtkCamEnqueueFrame(&ctx->Ops, prof->camsv_idx, (uint32_t)ctx->DmaPhys[nextBuf].LowPart);
      pctx->InFlightBuf = nextBuf;
      pctx->HasInFlight = TRUE;
      MtkCamUnlock(ctx);

      if (sp->OffsetOut.Data && sp->OffsetOut.Count >= pctx->FrameBytes) {
        KeMemoryBarrier();
        if (pctx->FourCC == MTK_FOURCC_NV12) {
          MtkBayerRaw10PackedToNv12Ex(curVirt, pctx->SrcWidth, pctx->SrcHeight,
                                      pctx->RawStride, prof->bayer_order, 1u,
                                      sp->OffsetOut.Data, pctx->Width, pctx->Height,
                                      ctx->DemosaicScratch, &avgG);
        } else {
          MtkBayerRaw10PackedToYuy2Ex(curVirt, pctx->SrcWidth, pctx->SrcHeight,
                                      pctx->RawStride, prof->bayer_order, 1u,
                                      sp->OffsetOut.Data, pctx->Width, pctx->Height,
                                      ctx->DemosaicScratch, &avgG);
        }
        /* Run closed-loop hardware AE/AG every 6th frame only when outside deadband */
        if ((pctx->FrameIndex % 6ULL) == 0ULL && (avgG < 140u || avgG > 270u)) {
          MtkCamLock(ctx);
          if (pctx->Running && ctx->ActivePinCtx == pctx) {
            UpdateHardwareAeAgLocked(pctx, avgG);
          }
          MtkCamUnlock(ctx);
        }
      }
    } else {
      if (capOk && sp->OffsetOut.Data && sp->OffsetOut.Count >= pctx->FrameBytes) {
        KeMemoryBarrier();
        if (pctx->FourCC == MTK_FOURCC_NV12) {
          MtkBayerRaw10PackedToNv12Ex(curVirt, pctx->SrcWidth, pctx->SrcHeight,
                                      pctx->RawStride, prof->bayer_order, 1u,
                                      sp->OffsetOut.Data, pctx->Width, pctx->Height,
                                      ctx->DemosaicScratch, &avgG);
        } else {
          MtkBayerRaw10PackedToYuy2Ex(curVirt, pctx->SrcWidth, pctx->SrcHeight,
                                      pctx->RawStride, prof->bayer_order, 1u,
                                      sp->OffsetOut.Data, pctx->Width, pctx->Height,
                                      ctx->DemosaicScratch, &avgG);
        }
        if ((pctx->FrameIndex % 6ULL) == 0ULL && (avgG < 140u || avgG > 270u)) {
          UpdateHardwareAeAgLocked(pctx, avgG);
        }
      }
      if (!pingPong && pctx->Running) {
        MtkCamEnqueueFrame(&ctx->Ops, prof->camsv_idx, (uint32_t)ctx->DmaPhys[0].LowPart);
        pctx->InFlightBuf = 0u;
        pctx->HasInFlight = TRUE;
      }
      MtkCamUnlock(ctx);
    }
  }

  if (capOk && sp->OffsetOut.Data && sp->OffsetOut.Count >= pctx->FrameBytes) {
    PKSSTREAM_HEADER hdr = sp->StreamHeader;
    if (hdr) {
      LARGE_INTEGER qpcFreq, qpcNow;
      LONGLONG pts100ns = 0;
      LONGLONG prevPts = pctx->LastPts100ns;
      LONGLONG frameDur = pctx->FrameInterval;
      qpcNow = KeQueryPerformanceCounter(&qpcFreq);
      if (qpcFreq.QuadPart > 0) {
        ULONGLONG q = (ULONGLONG)qpcNow.QuadPart;
        ULONGLONG f = (ULONGLONG)qpcFreq.QuadPart;
        pts100ns = (LONGLONG)((q / f) * 10000000ULL + ((q % f) * 10000000ULL) / f);
      }
      if (pts100ns <= prevPts) {
        pts100ns = prevPts + 1LL;
      }
      if (prevPts > 0) {
        LONGLONG delta = pts100ns - prevPts;
        if (delta < 166667LL) delta = 166667LL;
        if (delta > 1000000LL) delta = 1000000LL;
        frameDur = delta;
      }
      pctx->LastPts100ns = pts100ns;

      /* Exact Microsoft WDK avssamp pattern + real 100ns QPC PresentationTime & Duration */
      hdr->DataUsed                     = pctx->FrameBytes;
      hdr->PresentationTime.Time        = pts100ns;
      hdr->PresentationTime.Numerator   = 1;
      hdr->PresentationTime.Denominator = 1;
      hdr->Duration                     = frameDur;
      hdr->OptionsFlags                 = KSSTREAM_HEADER_OPTIONSF_TIMEVALID |
                                          KSSTREAM_HEADER_OPTIONSF_DURATIONVALID |
                                          KSSTREAM_HEADER_OPTIONSF_SPLICEPOINT;
      if (hdr->Size >= sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO)) {
        PKS_FRAME_INFO fi = (PKS_FRAME_INFO)(hdr + 1);
        RtlZeroMemory(fi, sizeof(*fi));
        fi->ExtendedHeaderSize = sizeof(KS_FRAME_INFO);
        fi->PictureNumber      = (LONGLONG)(pctx->FrameIndex + 1ULL);
        fi->DropCount          = 0;
        fi->dwFrameFlags       = KS_VIDEO_FLAG_FRAME;
      }
    }
    KsStreamPointerAdvanceOffsetsAndUnlock(sp, 0, 0, TRUE);
    pctx->FrameIndex++;
    InterlockedIncrement(&ctx->AvStreamFramesDelivered);
    return STATUS_SUCCESS;
  }

  KsStreamPointerUnlock(sp, FALSE);
  InterlockedIncrement(&ctx->AvStreamFramesFailed);
  return STATUS_PENDING;
}

static const KSPIN_DISPATCH gMtkCamPinDispatch = {
  MtkCamPinCreate,         /* Create */
  MtkCamPinClose,          /* Close */
  MtkCamPinProcess,        /* Process (PASSIVE_LEVEL synchronous pin-centric capture) */
  NULL,                    /* Reset */
  MtkCamPinSetDataFormat,  /* SetDataFormat */
  MtkCamPinSetDeviceState, /* SetDeviceState */
  NULL,                    /* Connect */
  NULL,                    /* Disconnect */
  NULL,                    /* Clock */
  NULL                     /* Allocator */
};

static const KSPIN_DESCRIPTOR_EX gMtkCamPinDescriptors[] = {
  {
    &gMtkCamPinDispatch,
    NULL,
    {
      DEFINE_KSPIN_DEFAULT_INTERFACES,
      DEFINE_KSPIN_DEFAULT_MEDIUMS,
      SIZEOF_ARRAY(gMtkCamPinDataRanges),
      gMtkCamPinDataRanges,
      KSPIN_DATAFLOW_OUT,
      KSPIN_COMMUNICATION_BOTH,
      &PINNAME_VIDEO_CAPTURE,
      &PINNAME_VIDEO_CAPTURE,
      0
    },
    KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY,
    1,
    0,
    &gMtkCamAllocatorFraming,
    MtkCamPinIntersectHandler
  }
};

static const GUID gMtkCamFilterCategories[] = {
  { STATIC_KSCATEGORY_VIDEO },
  { STATIC_KSCATEGORY_CAPTURE },
  { STATIC_KSCATEGORY_VIDEO_CAMERA }
};

static const KSFILTER_DESCRIPTOR gRearCamFilterDescriptor = {
  NULL,
  NULL,
  KSFILTER_DESCRIPTOR_VERSION,
  KSFILTER_FLAG_PRIORITIZE_REFERENCEGUID,
  &GUID_MTK_CAM_FILTER_REAR,
  DEFINE_KSFILTER_PIN_DESCRIPTORS(gMtkCamPinDescriptors),
  DEFINE_KSFILTER_CATEGORIES(gMtkCamFilterCategories),
  DEFINE_KSFILTER_NODE_DESCRIPTORS_NULL,
  DEFINE_KSFILTER_DEFAULT_CONNECTIONS,
  NULL
};

static const KSFILTER_DESCRIPTOR gFrontCamFilterDescriptor = {
  NULL,
  NULL,
  KSFILTER_DESCRIPTOR_VERSION,
  KSFILTER_FLAG_PRIORITIZE_REFERENCEGUID,
  &GUID_MTK_CAM_FILTER_FRONT,
  DEFINE_KSFILTER_PIN_DESCRIPTORS(gMtkCamPinDescriptors),
  DEFINE_KSFILTER_CATEGORIES(gMtkCamFilterCategories),
  DEFINE_KSFILTER_NODE_DESCRIPTORS_NULL,
  DEFINE_KSFILTER_DEFAULT_CONNECTIONS,
  NULL
};

const KSFILTER_DESCRIPTOR *const gMtkCamFilterDescriptors[2] = {
  &gRearCamFilterDescriptor,
  &gFrontCamFilterDescriptor
};
