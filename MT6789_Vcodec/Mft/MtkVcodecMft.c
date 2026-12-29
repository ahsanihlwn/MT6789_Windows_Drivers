/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Zero-CRT Native ARM64 Windows Media Foundation Transform (MtkVcodecMft.dll)
 * bridging Windows Media Foundation (IMFTransform) to MT6789 Hardware VDEC & VENC
 * via \\.\MtkVcodec (MtkVcodec.sys, ACPI\SANI0010).
 *
 * Production Features:
 *   - CLSID_MtkH264DecMft: MFVideoFormat_H264 / H264_ES -> MFVideoFormat_NV12 (VDEC, GSIV 490)
 *       * Progressive 8-bit 4:2:0 Baseline / Main / High Profile (CAVLC & CABAC)
 *       * Full I, P, and B-slice decoding (L0 + L1 + colocated MV + ref_pic_list_modification)
 *       * 8-slot <4 GiB DPB with POC Type 0 MSB wrap, MMCO, sliding window, POC display reorder
 *       * Annex-B and AVCC (ISO/IEC 14496-15 avcC) input auto-detection
 *       * Zero per-frame heap alloc + 128-bit SIMD MT21 -> linear NV12 detiling + IMF2DBuffer
 *       * Real IMFAttributes, dynamic format change, COMMAND_DRAIN, COMMAND_FLUSH
 *   - CLSID_MtkH264EncMft: MFVideoFormat_NV12 -> MFVideoFormat_H264 (VENC, GSIV 374)
 *       * Fixed-QP hardware IDR + P-frame encoding with authentic HW SPS/PPS emission
 *
 * Links ONLY inbox Windows 11 ARM64 system DLLs (kernel32, ole32, advapi32, mfplat, mfuuid).
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <unknwn.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <initguid.h>
#include "../VcodecCore/MtkVcodecRegs.h"
#include "../MtkVcodecIoctl.h"
#include "../H264Core/MtkH264Parser.h"
#include "../H264Core/MtkH264Prog.h"

/* CLSID_MtkH264DecMft: {67890010-4832-3634-4445-434D46543031} */
DEFINE_GUID(CLSID_MtkH264DecMft,
            0x67890010, 0x4832, 0x3634, 0x44, 0x45, 0x43, 0x4D, 0x46, 0x54, 0x30, 0x31);

/* CLSID_MtkH264EncMft: {67890010-4832-3634-454E-434D46543031} */
DEFINE_GUID(CLSID_MtkH264EncMft,
            0x67890010, 0x4832, 0x3634, 0x45, 0x4E, 0x43, 0x4D, 0x46, 0x54, 0x30, 0x31);

static HMODULE gModule = NULL;
static volatile LONG gDllRefCount = 0;

/* ---- Zero-CRT Fast SIMD Memory Helpers ---- */
typedef uint8_t mft_u8x16_u __attribute__((vector_size(16), aligned(1)));

static void *ZAlloc(SIZE_T bytes) {
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
}
static void *ZAllocRaw(SIZE_T bytes) {
  return HeapAlloc(GetProcessHeap(), 0, bytes);
}
static void ZFree(void *p) {
  if (p) HeapFree(GetProcessHeap(), 0, p);
}
static void ZCopy(void *dst, const void *src, SIZE_T n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  SIZE_T i = 0u;
  for (; i + 64u <= n; i += 64u) {
    *(mft_u8x16_u *)(d + i)       = *(const mft_u8x16_u *)(s + i);
    *(mft_u8x16_u *)(d + i + 16u) = *(const mft_u8x16_u *)(s + i + 16u);
    *(mft_u8x16_u *)(d + i + 32u) = *(const mft_u8x16_u *)(s + i + 32u);
    *(mft_u8x16_u *)(d + i + 48u) = *(const mft_u8x16_u *)(s + i + 48u);
  }
  for (; i + 16u <= n; i += 16u) {
    *(mft_u8x16_u *)(d + i) = *(const mft_u8x16_u *)(s + i);
  }
  for (; i < n; ++i) d[i] = s[i];
}
static void ZZero(void *dst, SIZE_T n) {
  uint8_t *d = (uint8_t *)dst;
  static const mft_u8x16_u z16 = { 0 };
  SIZE_T i = 0u;
  for (; i + 16u <= n; i += 16u) {
    *(mft_u8x16_u *)(d + i) = z16;
  }
  for (; i < n; ++i) d[i] = 0u;
}
/* Provide freestanding memcpy/memset for Clang struct assignments under /NODEFAULTLIB */
void * __cdecl memcpy(void *dst, const void *src, size_t n) {
  ZCopy(dst, src, n);
  return dst;
}
void * __cdecl memset(void *dst, int v, size_t n) {
  if (v == 0) { ZZero(dst, n); return dst; }
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) d[i] = (uint8_t)v;
  return dst;
}
static int GuidEq(const GUID *a, const GUID *b) {
  const uint32_t *pa = (const uint32_t *)a;
  const uint32_t *pb = (const uint32_t *)b;
  return (pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2] && pa[3] == pb[3]);
}

/* ---- Kernel Driver Slot Helpers ---- */
typedef struct {
  uint32_t SlotId;
  uint32_t Bytes;
  uint32_t PhysAddr; /* Strictly <4 GiB */
  BOOL     Allocated;
} DMA_SLOT_HANDLE;

static BOOL SlotAlloc(HANDLE hDev, uint32_t bytes, DMA_SLOT_HANDLE *out) {
  MTK_VCODEC_BUF_ALLOC_IN in = { bytes };
  MTK_VCODEC_BUF_ALLOC_OUT res;
  ZZero(&res, sizeof(res));
  DWORD ret = 0u;
  if (!DeviceIoControl(hDev, IOCTL_MTK_VCODEC_BUF_ALLOC, &in, sizeof(in),
                       &res, sizeof(res), &ret, NULL)) {
    return FALSE;
  }
  if (res.PhysAddr == 0ULL || res.PhysAddr > 0xFFFFFFFFULL) return FALSE;
  out->SlotId = res.SlotId;
  out->Bytes = res.ByteLength;
  out->PhysAddr = (uint32_t)res.PhysAddr;
  out->Allocated = TRUE;
  return TRUE;
}

static void SlotFree(HANDLE hDev, DMA_SLOT_HANDLE *s) {
  if (s && s->Allocated && hDev != INVALID_HANDLE_VALUE) {
    MTK_VCODEC_BUF_FREE_IN in = { s->SlotId };
    DWORD ret = 0u;
    DeviceIoControl(hDev, IOCTL_MTK_VCODEC_BUF_FREE, &in, sizeof(in), NULL, 0, &ret, NULL);
    ZZero(s, sizeof(*s));
  }
}

/* ============================================================================
 * Shared IMFTransform Object (IsEncoder == FALSE -> VDEC H.264->NV12;
 *                             IsEncoder == TRUE  -> VENC NV12->H.264)
 * ============================================================================ */
#define MTK_MFT_DPB_COUNT 8u

typedef struct {
  BOOL     InUse;
  BOOL     IsReference;
  BOOL     NeedsDisplay;
  BOOL     IsKeyFrame;
  uint32_t DisplayEpoch;
  int32_t  Poc;
  uint32_t FrameNum;
  int32_t  FrameNumWrap;
  uint32_t RefYPa;
  uint32_t RefCPa;
  uint32_t MvBufPa;
  LONGLONG Pts;
  LONGLONG Dur;
} MTK_DPB_ENTRY;

typedef struct _MTK_VCODEC_MFT {
  IMFTransform     Mft;
  volatile LONG    RefCount;
  CRITICAL_SECTION Lock;
  BOOL             IsEncoder;
  HANDLE           DevHandle;
  IMFAttributes   *Attrs;

  IMFMediaType    *InputType;
  IMFMediaType    *OutputType;
  uint32_t         Width;
  uint32_t         Height;
  uint32_t         CodedWidth;
  uint32_t         CodedHeight;
  uint32_t         VdecTileHeight; /* 32-row aligned height for MT21 16x32 Y / 16x16 UV */
  uint32_t         OutStride;      /* Linear NV12 output stride (>= Width) */
  uint32_t         FpsNum;
  uint32_t         FpsDen;
  uint32_t         ParNum;
  uint32_t         ParDen;
  uint32_t         AvgBitrate;
  uint8_t          AvccNalLenSize; /* 0 = Annex-B/auto, 1/2/4 = AVCC length prefix */

  /* Persistent pre-allocated scratch buffers (ZERO per-frame HeapAlloc/HeapFree!) */
  MTK_VCODEC_BUF_XFER *XferBuf;
  uint32_t             XferBufCap;
  MTK_VCODEC_JOB_REQ  *JobReqBuf;
  MTK_VCODEC_REG_OP   *BatchBuf;

  /* Hardware DMA slots */
  BOOL             DmaReady;
  DMA_SLOT_HANDLE  BsSlot;
  DMA_SLOT_HANDLE  WorkSlot0;  /* VDEC: per-DPB MV pool (4/2 MiB); VENC: MV0/MV1 */
  DMA_SLOT_HANDLE  WorkSlot1;  /* VDEC: Pred0/1 (1 MiB);           VENC: RC0/RC1 */
  uint32_t         MvStrideBytes;
  DMA_SLOT_HANDLE  FrameSlots[MTK_MFT_DPB_COUNT];

  /* H.264 Decoder DPB & POC State */
  MTK_H264_SPS     Sps;
  MTK_H264_PPS     Pps;
  MTK_DPB_ENTRY    Dpb[MTK_MFT_DPB_COUNT];
  uint32_t         DisplayEpoch;
  uint32_t         ReorderDepth;
  int32_t          PrevPocMsb;
  int32_t          PrevPocLsb;
  int32_t          LastEmittedPoc;
  BOOL             HasEmittedFrame;
  BOOL             Draining;
  BOOL             NeedHwReset;

  /* H.264 Encoder State */
  uint32_t         EncFrameIdx;
  uint32_t         EncPingPong;
  uint8_t          EncQp;
  uint8_t          HwSpsPps[128];
  uint32_t         HwSpsPpsLen;
  BOOL             EncHasOutput;
  uint32_t         EncOutBytes;
  BOOL             EncOutIsKey;
  LONGLONG         EncOutPts;
  LONGLONG         EncOutDur;

  /* Dynamic Format Change Flag */
  BOOL             StreamChangePending;
} MTK_VCODEC_MFT;

/* ---- Zero-Alloc Slot Transfer & Batch Execution ---- */
static BOOL EnsureXferBuf(MTK_VCODEC_MFT *self, uint32_t payloadBytes) {
  if (self->XferBuf && self->XferBufCap >= payloadBytes) return TRUE;
  uint32_t cap = (payloadBytes < MTK_VCODEC_MAX_SLOT_BYTES)
                   ? MTK_VCODEC_MAX_SLOT_BYTES : payloadBytes;
  SIZE_T total = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data) + cap;
  MTK_VCODEC_BUF_XFER *nb = (MTK_VCODEC_BUF_XFER *)ZAllocRaw(total);
  if (!nb) return FALSE;
  ZFree(self->XferBuf);
  self->XferBuf = nb;
  self->XferBufCap = cap;
  return TRUE;
}

static BOOL SlotWriteFast(MTK_VCODEC_MFT *self, const DMA_SLOT_HANDLE *s,
                          uint32_t off, const void *data, uint32_t len) {
  if (!s || !s->Allocated || len == 0u || off + len > s->Bytes) return FALSE;
  if (!EnsureXferBuf(self, len)) return FALSE;
  MTK_VCODEC_BUF_XFER *x = self->XferBuf;
  x->SlotId = s->SlotId;
  x->Direction = MTK_VCODEC_DMA_DIR_TO_DEVICE;
  x->Offset = off;
  x->ByteLength = len;
  ZCopy(x->Data, data, len);
  SIZE_T total = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data) + len;
  DWORD ret = 0u;
  return DeviceIoControl(self->DevHandle, IOCTL_MTK_VCODEC_BUF_TRANSFER, x, (DWORD)total,
                         x, (DWORD)FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data), &ret, NULL);
}

static BOOL SlotWriteZeroTailFast(MTK_VCODEC_MFT *self, const DMA_SLOT_HANDLE *s,
                                  const uint8_t *nalData, uint32_t nalSize, uint32_t paddedLen) {
  if (!s || !s->Allocated || paddedLen < nalSize + 4u || paddedLen > s->Bytes) return FALSE;
  if (!EnsureXferBuf(self, paddedLen)) return FALSE;
  MTK_VCODEC_BUF_XFER *x = self->XferBuf;
  x->SlotId = s->SlotId;
  x->Direction = MTK_VCODEC_DMA_DIR_TO_DEVICE;
  x->Offset = 0u;
  x->ByteLength = paddedLen;
  x->Data[0] = 0u; x->Data[1] = 0u; x->Data[2] = 0u; x->Data[3] = 1u;
  ZCopy(x->Data + 4u, nalData, nalSize);
  ZZero(x->Data + 4u + nalSize, paddedLen - (nalSize + 4u));
  SIZE_T total = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data) + paddedLen;
  DWORD ret = 0u;
  return DeviceIoControl(self->DevHandle, IOCTL_MTK_VCODEC_BUF_TRANSFER, x, (DWORD)total,
                         x, (DWORD)FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data), &ret, NULL);
}

/* Reads directly into self->XferBuf->Data with ZERO extra user-space copy! */
static BOOL SlotReadInPlace(MTK_VCODEC_MFT *self, const DMA_SLOT_HANDLE *s,
                            uint32_t off, uint32_t len) {
  if (!s || !s->Allocated || len == 0u || off + len > s->Bytes) return FALSE;
  if (!EnsureXferBuf(self, len)) return FALSE;
  MTK_VCODEC_BUF_XFER *x = self->XferBuf;
  x->SlotId = s->SlotId;
  x->Direction = MTK_VCODEC_DMA_DIR_FROM_DEVICE;
  x->Offset = off;
  x->ByteLength = len;
  SIZE_T total = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data) + len;
  DWORD ret = 0u;
  return DeviceIoControl(self->DevHandle, IOCTL_MTK_VCODEC_BUF_TRANSFER,
                         x, (DWORD)FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data),
                         x, (DWORD)total, &ret, NULL);
}

static BOOL ExecBatchFast(MTK_VCODEC_MFT *self, uint32_t engine, uint32_t flags,
                          uint32_t timeoutMs, const MTK_VCODEC_REG_OP *ops, uint32_t count,
                          uint32_t *outWaitStatus, uint32_t *outExtraReg) {
  if (!self->JobReqBuf || count == 0u || count > MTK_VCODEC_MAX_BATCH_OPS) return FALSE;
  MTK_VCODEC_JOB_REQ *req = self->JobReqBuf;
  SIZE_T bytes = FIELD_OFFSET(MTK_VCODEC_JOB_REQ, Ops) + count * sizeof(MTK_VCODEC_REG_OP_IO);
  req->Engine = engine;
  req->Flags = flags;
  req->TimeoutMs = timeoutMs;
  req->OpCount = count;
  req->IrqWaitStatus = 0u;
  req->IrqRawStatus = 0u;
  req->BitstreamOrPicReg = 0u;
  for (uint32_t i = 0u; i < count; ++i) {
    req->Ops[i].Offset = ops[i].Offset;
    req->Ops[i].Value  = ops[i].Value;
    req->Ops[i].Mask   = ops[i].Mask;
    req->Ops[i].Op     = ops[i].Op;
  }
  DWORD ret = 0u;
  BOOL ok = DeviceIoControl(self->DevHandle, IOCTL_MTK_VCODEC_EXEC_JOB, req, (DWORD)bytes,
                            req, (DWORD)bytes, &ret, NULL);
  if (ok) {
    if (outWaitStatus) *outWaitStatus = req->IrqWaitStatus;
    if (outExtraReg)   *outExtraReg   = req->BitstreamOrPicReg;
  }
  return ok;
}

static void ResetDpbState(MTK_VCODEC_MFT *self) {
  ZZero(self->Dpb, sizeof(self->Dpb));
  self->DisplayEpoch = 0u;
  self->ReorderDepth = 0u;
  self->PrevPocMsb = 0;
  self->PrevPocLsb = 0;
  self->LastEmittedPoc = 0;
  self->HasEmittedFrame = FALSE;
  self->Draining = FALSE;
  self->EncHasOutput = FALSE;
}

static void FreeMftDma(MTK_VCODEC_MFT *self) {
  SlotFree(self->DevHandle, &self->BsSlot);
  SlotFree(self->DevHandle, &self->WorkSlot0);
  SlotFree(self->DevHandle, &self->WorkSlot1);
  for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
    SlotFree(self->DevHandle, &self->FrameSlots[i]);
  }
  self->DmaReady = FALSE;
  self->HwSpsPpsLen = 0u;
  ResetDpbState(self);
}

static BOOL EnsureMftDma(MTK_VCODEC_MFT *self) {
  if (self->DmaReady) return TRUE;
  uint32_t cw = (self->Width + 15u) & ~15u;
  uint32_t ch = (self->Height + 15u) & ~15u;
  uint32_t th = (self->Height + 31u) & ~31u; /* MT21 16x32 tiles require 32-row alignment */
  if (cw < 16u || ch < 16u || cw > 1920u || th > 1088u) return FALSE;
  self->CodedWidth = cw;
  self->CodedHeight = ch;
  self->VdecTileHeight = th;
  if (self->OutStride < self->Width) self->OutStride = self->Width;

  uint32_t slotH = th; /* 32-row alignment for both VDEC MT21 and VENC Rec/Ref buffers */
  uint32_t nv12Bytes = (cw * slotH * 3u) / 2u + (self->IsEncoder ? (64u * 1024u) : 0u);
  if (nv12Bytes > MTK_VCODEC_MAX_SLOT_BYTES) return FALSE;

  uint32_t bsBytes = self->IsEncoder ? (2u * 1024u * 1024u) : (1024u * 1024u);
  if (!SlotAlloc(self->DevHandle, bsBytes, &self->BsSlot)) goto fail;

  if (self->IsEncoder) {
    if (!SlotAlloc(self->DevHandle, 512u * 1024u, &self->WorkSlot0)) goto fail;
    if (!SlotAlloc(self->DevHandle, 512u * 1024u, &self->WorkSlot1)) goto fail;
    self->MvStrideBytes = 0u;
  } else {
    /* Try 4 MiB (512 KiB/DPB slot for 1080p B-frame colocated MV), fall back to 2 MiB */
    if (SlotAlloc(self->DevHandle, 4u * 1024u * 1024u, &self->WorkSlot0)) {
      self->MvStrideBytes = 512u * 1024u;
    } else if (SlotAlloc(self->DevHandle, 2u * 1024u * 1024u, &self->WorkSlot0)) {
      self->MvStrideBytes = 256u * 1024u;
    } else {
      goto fail;
    }
    if (!SlotAlloc(self->DevHandle, 1024u * 1024u, &self->WorkSlot1)) goto fail;
  }

  uint32_t frameSlotsNeeded = self->IsEncoder ? 3u : MTK_MFT_DPB_COUNT;
  for (uint32_t i = 0u; i < frameSlotsNeeded; ++i) {
    if (!SlotAlloc(self->DevHandle, nv12Bytes, &self->FrameSlots[i])) goto fail;
  }

  if (!EnsureXferBuf(self, nv12Bytes > bsBytes ? nv12Bytes : bsBytes)) goto fail;

  self->DmaReady = TRUE;
  self->NeedHwReset = TRUE;
  return TRUE;

fail:
  FreeMftDma(self);
  return FALSE;
}

/* ---- DPB Display Queue Helpers ---- */
static uint32_t CountPendingDisplay(const MTK_VCODEC_MFT *self) {
  uint32_t c = 0u;
  for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
    if (self->Dpb[i].InUse && self->Dpb[i].NeedsDisplay) c++;
  }
  return c;
}

static BOOL HasOlderEpochPending(const MTK_VCODEC_MFT *self) {
  for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
    if (self->Dpb[i].InUse && self->Dpb[i].NeedsDisplay &&
        self->Dpb[i].DisplayEpoch < self->DisplayEpoch) {
      return TRUE;
    }
  }
  return FALSE;
}

static int FindNextDisplaySlot(const MTK_VCODEC_MFT *self) {
  int best = -1;
  for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
    if (!self->Dpb[i].InUse || !self->Dpb[i].NeedsDisplay) continue;
    if (best < 0 ||
        self->Dpb[i].DisplayEpoch < self->Dpb[best].DisplayEpoch ||
        (self->Dpb[i].DisplayEpoch == self->Dpb[best].DisplayEpoch &&
         self->Dpb[i].Poc < self->Dpb[best].Poc)) {
      best = (int)i;
    }
  }
  return best;
}

static BOOL HasReadyOutput(const MTK_VCODEC_MFT *self) {
  if (self->IsEncoder) return self->EncHasOutput;
  uint32_t pending = CountPendingDisplay(self);
  if (pending == 0u) return FALSE;
  if (self->Draining || HasOlderEpochPending(self)) return TRUE;
  return (pending > self->ReorderDepth);
}

static int FindFreeDpbSlot(const MTK_VCODEC_MFT *self) {
  for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
    if (!self->Dpb[i].InUse || (!self->Dpb[i].IsReference && !self->Dpb[i].NeedsDisplay)) {
      return (int)i;
    }
  }
  return -1;
}

static HRESULT CreateVideoMediaType(const GUID *subType, uint32_t w, uint32_t h,
                                    uint32_t fpsNum, uint32_t fpsDen,
                                    uint32_t parNum, uint32_t parDen,
                                    uint32_t stride, IMFMediaType **ppType) {
  IMFMediaType *mt = NULL;
  HRESULT hr = MFCreateMediaType(&mt);
  if (FAILED(hr)) return hr;
  IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, subType);
  IMFMediaType_SetUINT32(mt, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT64)h);
  IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_RATE, ((UINT64)fpsNum << 32) | (UINT64)fpsDen);
  IMFMediaType_SetUINT64(mt, &MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)parNum << 32) | (UINT64)parDen);
  if (GuidEq(subType, &MFVideoFormat_NV12)) {
    uint32_t effStride = (stride >= w) ? stride : w;
    IMFMediaType_SetUINT32(mt, &MF_MT_DEFAULT_STRIDE, effStride);
    IMFMediaType_SetUINT32(mt, &MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    IMFMediaType_SetUINT32(mt, &MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    IMFMediaType_SetUINT32(mt, &MF_MT_SAMPLE_SIZE, (effStride * h * 3u) / 2u);
    IMFMediaType_SetUINT32(mt, &MF_MT_YUV_MATRIX,
                           (h >= 720u) ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601);
    IMFMediaType_SetUINT32(mt, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    MFVideoArea area;
    ZZero(&area, sizeof(area));
    area.Area.cx = (LONG)w;
    area.Area.cy = (LONG)h;
    IMFMediaType_SetBlob(mt, &MF_MT_MINIMUM_DISPLAY_APERTURE,
                         (const UINT8 *)&area, sizeof(area));
  }
  *ppType = mt;
  return S_OK;
}

static void ParseSequenceHeaderBlob(MTK_VCODEC_MFT *self, const uint8_t *blob, size_t blobLen) {
  if (!blob || blobLen < 5u) return;
  MTK_H264_NAL nals[16];
  size_t nc = 0u;
  if (blob[0] == 1u && blobLen >= 7u && (blob[5] & 0xE0u) == 0xE0u) {
    uint8_t nalLenSz = 4u;
    nc = MtkH264ParseAvccConfig(blob, blobLen, nals, 16u, &nalLenSz);
    if (nc > 0u) self->AvccNalLenSize = nalLenSz;
  }
  if (nc == 0u) {
    nc = MtkH264SplitAnnexB(blob, blobLen, nals, 16u);
  }
  for (size_t i = 0u; i < nc; ++i) {
    if (nals[i].NalUnitType == H264_NAL_SPS) {
      MTK_H264_SPS sps;
      if (MtkH264ParseSps(nals[i].Data, nals[i].Size, &sps)) {
        self->Sps = sps;
        self->Width = sps.Width;
        self->Height = sps.Height;
        self->OutStride = sps.Width;
      }
    } else if (nals[i].NalUnitType == H264_NAL_PPS && self->Sps.Valid) {
      MtkH264ParsePps(nals[i].Data, nals[i].Size, &self->Sps, &self->Pps);
    }
  }
}

/* ---- IMFTransform Methods ---- */

static HRESULT STDMETHODCALLTYPE Mft_QueryInterface(IMFTransform *This, REFIID riid, void **ppv) {
  if (!ppv) return E_POINTER;
  if (GuidEq(riid, &IID_IUnknown) || GuidEq(riid, &IID_IMFTransform)) {
    *ppv = This;
    IMFTransform_AddRef(This);
    return S_OK;
  }
  *ppv = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE Mft_AddRef(IMFTransform *This) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  return (ULONG)InterlockedIncrement(&self->RefCount);
}

static ULONG STDMETHODCALLTYPE Mft_Release(IMFTransform *This) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  ULONG rc = (ULONG)InterlockedDecrement(&self->RefCount);
  if (rc == 0u) {
    FreeMftDma(self);
    ZFree(self->XferBuf);
    ZFree(self->JobReqBuf);
    ZFree(self->BatchBuf);
    if (self->DevHandle != INVALID_HANDLE_VALUE) CloseHandle(self->DevHandle);
    if (self->InputType) IMFMediaType_Release(self->InputType);
    if (self->OutputType) IMFMediaType_Release(self->OutputType);
    if (self->Attrs) IMFAttributes_Release(self->Attrs);
    DeleteCriticalSection(&self->Lock);
    ZFree(self);
    InterlockedDecrement(&gDllRefCount);
  }
  return rc;
}

static HRESULT STDMETHODCALLTYPE Mft_GetStreamLimits(
    IMFTransform *This, DWORD *pdwInMin, DWORD *pdwInMax, DWORD *pdwOutMin, DWORD *pdwOutMax) {
  (void)This;
  if (!pdwInMin || !pdwInMax || !pdwOutMin || !pdwOutMax) return E_POINTER;
  *pdwInMin = 1u; *pdwInMax = 1u; *pdwOutMin = 1u; *pdwOutMax = 1u;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetStreamCount(
    IMFTransform *This, DWORD *pcInputStreams, DWORD *pcOutputStreams) {
  (void)This;
  if (!pcInputStreams || !pcOutputStreams) return E_POINTER;
  *pcInputStreams = 1u; *pcOutputStreams = 1u;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetStreamIDs(
    IMFTransform *This, DWORD dwInSize, DWORD *pdwInIDs, DWORD dwOutSize, DWORD *pdwOutIDs) {
  (void)This; (void)dwInSize; (void)pdwInIDs; (void)dwOutSize; (void)pdwOutIDs;
  return E_NOTIMPL; /* Fixed stream IDs 0 and 0 */
}

static HRESULT STDMETHODCALLTYPE Mft_GetInputStreamInfo(
    IMFTransform *This, DWORD dwInputStreamID, MFT_INPUT_STREAM_INFO *pStreamInfo) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (dwInputStreamID != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!pStreamInfo) return E_POINTER;
  ZZero(pStreamInfo, sizeof(*pStreamInfo));
  pStreamInfo->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES | MFT_INPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER;
  pStreamInfo->cbSize = self->IsEncoder ? ((self->Width * self->Height * 3u) / 2u) : 0u;
  pStreamInfo->cbAlignment = 16u;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetOutputStreamInfo(
    IMFTransform *This, DWORD dwOutputStreamID, MFT_OUTPUT_STREAM_INFO *pStreamInfo) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (dwOutputStreamID != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!pStreamInfo) return E_POINTER;
  ZZero(pStreamInfo, sizeof(*pStreamInfo));
  pStreamInfo->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                         MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES;
  uint32_t st = (self->OutStride >= self->Width) ? self->OutStride : self->Width;
  pStreamInfo->cbSize = self->IsEncoder ? (2u * 1024u * 1024u) : ((st * self->Height * 3u) / 2u);
  pStreamInfo->cbAlignment = 16u;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetAttributes(IMFTransform *This, IMFAttributes **ppAttrs) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (!ppAttrs) return E_POINTER;
  if (!self->Attrs) { *ppAttrs = NULL; return E_NOTIMPL; }
  *ppAttrs = self->Attrs;
  IMFAttributes_AddRef(self->Attrs);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE Mft_GetInputStreamAttributes(
    IMFTransform *This, DWORD id, IMFAttributes **ppAttrs) {
  (void)This; (void)id; (void)ppAttrs;
  return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE Mft_GetOutputStreamAttributes(
    IMFTransform *This, DWORD id, IMFAttributes **ppAttrs) {
  (void)This; (void)id; (void)ppAttrs;
  return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE Mft_DeleteInputStream(IMFTransform *This, DWORD id) {
  (void)This; (void)id; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE Mft_AddInputStreams(IMFTransform *This, DWORD c, DWORD *ids) {
  (void)This; (void)c; (void)ids; return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE Mft_GetInputAvailableType(
    IMFTransform *This, DWORD id, DWORD idx, IMFMediaType **ppType) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!ppType) return E_POINTER;
  if (self->IsEncoder) {
    if (idx > 0u) return MF_E_NO_MORE_TYPES;
    return CreateVideoMediaType(&MFVideoFormat_NV12, self->Width, self->Height,
                                self->FpsNum, self->FpsDen, self->ParNum, self->ParDen,
                                self->Width, ppType);
  }
  if (idx == 0u) {
    return CreateVideoMediaType(&MFVideoFormat_H264, self->Width, self->Height,
                                self->FpsNum, self->FpsDen, self->ParNum, self->ParDen,
                                self->Width, ppType);
  }
  if (idx == 1u) {
    return CreateVideoMediaType(&MFVideoFormat_H264_ES, self->Width, self->Height,
                                self->FpsNum, self->FpsDen, self->ParNum, self->ParDen,
                                self->Width, ppType);
  }
  return MF_E_NO_MORE_TYPES;
}

static HRESULT STDMETHODCALLTYPE Mft_GetOutputAvailableType(
    IMFTransform *This, DWORD id, DWORD idx, IMFMediaType **ppType) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (idx > 0u) return MF_E_NO_MORE_TYPES;
  if (!ppType) return E_POINTER;
  if (!self->InputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
  return CreateVideoMediaType(self->IsEncoder ? &MFVideoFormat_H264 : &MFVideoFormat_NV12,
                              self->Width, self->Height, self->FpsNum, self->FpsDen,
                              self->ParNum, self->ParDen, self->OutStride, ppType);
}

static HRESULT STDMETHODCALLTYPE Mft_SetInputType(
    IMFTransform *This, DWORD id, IMFMediaType *pType, DWORD dwFlags) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&self->Lock);
  if (!pType) {
    if ((dwFlags & MFT_SET_TYPE_TEST_ONLY) == 0u) {
      if (self->InputType) { IMFMediaType_Release(self->InputType); self->InputType = NULL; }
      FreeMftDma(self);
    }
    LeaveCriticalSection(&self->Lock);
    return S_OK;
  }

  GUID major, sub;
  if (FAILED(IMFMediaType_GetGUID(pType, &MF_MT_MAJOR_TYPE, &major)) ||
      FAILED(IMFMediaType_GetGUID(pType, &MF_MT_SUBTYPE, &sub)) ||
      !GuidEq(&major, &MFMediaType_Video)) {
    LeaveCriticalSection(&self->Lock);
    return MF_E_INVALIDMEDIATYPE;
  }
  BOOL okSub = self->IsEncoder
                 ? GuidEq(&sub, &MFVideoFormat_NV12)
                 : (GuidEq(&sub, &MFVideoFormat_H264) || GuidEq(&sub, &MFVideoFormat_H264_ES));
  if (!okSub) {
    LeaveCriticalSection(&self->Lock);
    return MF_E_INVALIDMEDIATYPE;
  }

  UINT64 fs = 0ULL;
  uint32_t w = self->Width, h = self->Height;
  if (SUCCEEDED(IMFMediaType_GetUINT64(pType, &MF_MT_FRAME_SIZE, &fs))) {
    uint32_t fw = (uint32_t)(fs >> 32);
    uint32_t fh = (uint32_t)(fs & 0xFFFFFFFFULL);
    if (fw != 0u && fh != 0u) {
      if (fw < 16u || fh < 16u || fw > 1920u || fh > 1088u || (fw & 1u) || (fh & 1u)) {
        LeaveCriticalSection(&self->Lock);
        return MF_E_INVALIDMEDIATYPE;
      }
      w = fw; h = fh;
    }
  }

  if ((dwFlags & MFT_SET_TYPE_TEST_ONLY) == 0u) {
    if (self->InputType) IMFMediaType_Release(self->InputType);
    self->InputType = pType;
    IMFMediaType_AddRef(pType);
    self->Width = w;
    self->Height = h;
    self->OutStride = w;
    self->AvccNalLenSize = 0u;
    UINT64 fr = 0ULL;
    if (SUCCEEDED(IMFMediaType_GetUINT64(pType, &MF_MT_FRAME_RATE, &fr)) && (fr & 0xFFFFFFFFULL) != 0ULL) {
      self->FpsNum = (uint32_t)(fr >> 32);
      self->FpsDen = (uint32_t)(fr & 0xFFFFFFFFULL);
    }
    UINT64 par = 0ULL;
    if (SUCCEEDED(IMFMediaType_GetUINT64(pType, &MF_MT_PIXEL_ASPECT_RATIO, &par)) && (par & 0xFFFFFFFFULL) != 0ULL) {
      self->ParNum = (uint32_t)(par >> 32);
      self->ParDen = (uint32_t)(par & 0xFFFFFFFFULL);
    }
    if (!self->IsEncoder) {
      UINT32 blobLen = 0u;
      if (SUCCEEDED(IMFMediaType_GetBlobSize(pType, &MF_MT_MPEG_SEQUENCE_HEADER, &blobLen)) &&
          blobLen >= 5u && blobLen <= 4096u) {
        uint8_t *blob = (uint8_t *)ZAllocRaw(blobLen);
        if (blob) {
          if (SUCCEEDED(IMFMediaType_GetBlob(pType, &MF_MT_MPEG_SEQUENCE_HEADER, blob, blobLen, &blobLen))) {
            ParseSequenceHeaderBlob(self, blob, blobLen);
          }
          ZFree(blob);
        }
      }
    }
    FreeMftDma(self);
  }
  LeaveCriticalSection(&self->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_SetOutputType(
    IMFTransform *This, DWORD id, IMFMediaType *pType, DWORD dwFlags) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&self->Lock);
  if (!pType) {
    if ((dwFlags & MFT_SET_TYPE_TEST_ONLY) == 0u && self->OutputType) {
      IMFMediaType_Release(self->OutputType);
      self->OutputType = NULL;
    }
    LeaveCriticalSection(&self->Lock);
    return S_OK;
  }

  GUID major, sub;
  if (FAILED(IMFMediaType_GetGUID(pType, &MF_MT_MAJOR_TYPE, &major)) ||
      FAILED(IMFMediaType_GetGUID(pType, &MF_MT_SUBTYPE, &sub)) ||
      !GuidEq(&major, &MFMediaType_Video)) {
    LeaveCriticalSection(&self->Lock);
    return MF_E_INVALIDMEDIATYPE;
  }
  const GUID *want = self->IsEncoder ? &MFVideoFormat_H264 : &MFVideoFormat_NV12;
  if (!GuidEq(&sub, want)) {
    LeaveCriticalSection(&self->Lock);
    return MF_E_INVALIDMEDIATYPE;
  }

  if ((dwFlags & MFT_SET_TYPE_TEST_ONLY) == 0u) {
    if (self->OutputType) IMFMediaType_Release(self->OutputType);
    self->OutputType = pType;
    IMFMediaType_AddRef(pType);
    if (!self->IsEncoder) {
      UINT32 st = 0u;
      if (SUCCEEDED(IMFMediaType_GetUINT32(pType, &MF_MT_DEFAULT_STRIDE, &st)) &&
          (int32_t)st >= (int32_t)self->Width && st <= 4096u) {
        self->OutStride = st;
      } else {
        self->OutStride = self->Width;
      }
    } else {
      UINT32 br = 0u;
      if (SUCCEEDED(IMFMediaType_GetUINT32(pType, &MF_MT_AVG_BITRATE, &br)) && br > 0u) {
        self->AvgBitrate = br;
        if (br >= 8000000u) self->EncQp = 22u;
        else if (br >= 4000000u) self->EncQp = 26u;
        else if (br >= 2000000u) self->EncQp = 30u;
        else self->EncQp = 34u;
      }
    }
    self->StreamChangePending = FALSE;
  }
  LeaveCriticalSection(&self->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetInputCurrentType(
    IMFTransform *This, DWORD id, IMFMediaType **ppType) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!ppType) return E_POINTER;
  if (!self->InputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
  *ppType = self->InputType;
  IMFMediaType_AddRef(*ppType);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetOutputCurrentType(
    IMFTransform *This, DWORD id, IMFMediaType **ppType) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!ppType) return E_POINTER;
  if (!self->OutputType) return MF_E_TRANSFORM_TYPE_NOT_SET;
  *ppType = self->OutputType;
  IMFMediaType_AddRef(*ppType);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetInputStatus(IMFTransform *This, DWORD id, DWORD *pdwFlags) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!pdwFlags) return E_POINTER;
  EnterCriticalSection(&self->Lock);
  BOOL accept = self->IsEncoder ? (!self->EncHasOutput)
                                : (!HasReadyOutput(self) && FindFreeDpbSlot(self) >= 0);
  *pdwFlags = accept ? MFT_INPUT_STATUS_ACCEPT_DATA : 0u;
  LeaveCriticalSection(&self->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_GetOutputStatus(IMFTransform *This, DWORD *pdwFlags) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  if (!pdwFlags) return E_POINTER;
  EnterCriticalSection(&self->Lock);
  *pdwFlags = HasReadyOutput(self) ? MFT_OUTPUT_STATUS_SAMPLE_READY : 0u;
  LeaveCriticalSection(&self->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_SetOutputBounds(IMFTransform *This, LONGLONG lo, LONGLONG hi) {
  (void)This; (void)lo; (void)hi; return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE Mft_ProcessEvent(IMFTransform *This, DWORD id, IMFMediaEvent *ev) {
  (void)This; (void)id; (void)ev; return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE Mft_ProcessMessage(
    IMFTransform *This, MFT_MESSAGE_TYPE msg, ULONG_PTR param) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  (void)param;
  EnterCriticalSection(&self->Lock);
  if (msg == MFT_MESSAGE_COMMAND_FLUSH) {
    ResetDpbState(self);
    self->EncFrameIdx = 0u;
    self->NeedHwReset = TRUE;
    MTK_VCODEC_CLOCK_IN cin = { self->IsEncoder ? 2u : 1u, 0u };
    DWORD ret = 0u;
    DeviceIoControl(self->DevHandle, IOCTL_MTK_VCODEC_SET_CLOCKS, &cin, sizeof(cin), NULL, 0, &ret, NULL);
  } else if (msg == MFT_MESSAGE_COMMAND_DRAIN || msg == MFT_MESSAGE_NOTIFY_END_OF_STREAM) {
    self->Draining = TRUE;
  } else if (msg == MFT_MESSAGE_NOTIFY_BEGIN_STREAMING || msg == MFT_MESSAGE_NOTIFY_START_OF_STREAM) {
    self->Draining = FALSE;
  }
  LeaveCriticalSection(&self->Lock);
  return S_OK;
}

/* ---- H.264 Reference List Construction (ITU-T H.264 8.2.4.2 & 8.2.4.3) ---- */
static void ApplyRefListMod(MTK_H264_REF_PIC *list, uint32_t *count, uint32_t maxActive,
                            const MTK_H264_REF_MOD *mods, uint32_t modCount,
                            const MTK_VCODEC_MFT *self, uint32_t curFrameNum, uint32_t maxFrameNum) {
  if (modCount == 0u || maxActive == 0u) return;
  uint32_t picNumPred = curFrameNum;
  uint32_t refIdx = 0u;
  for (uint32_t m = 0u; m < modCount && refIdx < maxActive; ++m) {
    uint8_t op = mods[m].Op;
    if (op != 0u && op != 1u) continue;
    uint32_t diff = mods[m].Val + 1u;
    if (op == 0u) {
      picNumPred = (picNumPred >= diff) ? (picNumPred - diff) : (picNumPred + maxFrameNum - diff);
    } else {
      picNumPred = (picNumPred + diff) % maxFrameNum;
    }
    int32_t targetPicNum = (picNumPred > curFrameNum)
                             ? ((int32_t)picNumPred - (int32_t)maxFrameNum)
                             : (int32_t)picNumPred;
    /* Locate matching reference slot in DPB */
    int foundDpb = -1;
    for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
      if (self->Dpb[i].InUse && self->Dpb[i].IsReference &&
          self->Dpb[i].FrameNumWrap == targetPicNum) {
        foundDpb = (int)i;
        break;
      }
    }
    if (foundDpb < 0) continue;
    MTK_H264_REF_PIC entry;
    entry.RefYPa = self->Dpb[foundDpb].RefYPa;
    entry.RefCPa = self->Dpb[foundDpb].RefCPa;
    entry.MvBufPa = self->Dpb[foundDpb].MvBufPa;
    entry.Poc = self->Dpb[foundDpb].Poc;
    entry.PicNum = self->Dpb[foundDpb].FrameNum;
    entry.DpbSlot = (uint8_t)foundDpb;
    entry.IsLongTerm = false;

    uint32_t n = *count;
    if (n < maxActive) n++;
    for (uint32_t c = n - 1u; c > refIdx; --c) {
      list[c] = list[c - 1u];
    }
    list[refIdx++] = entry;
    /* Remove any duplicate later in the list */
    uint32_t w = refIdx;
    for (uint32_t c = refIdx; c < n; ++c) {
      if (list[c].DpbSlot != (uint8_t)foundDpb) {
        list[w++] = list[c];
      }
    }
    *count = w;
  }
}

static void BuildRefLists(MTK_VCODEC_MFT *self, const MTK_H264_SLICE_HDR *sl,
                          MTK_H264_REF_PIC *l0, uint32_t *l0Count,
                          MTK_H264_REF_PIC *l1, uint32_t *l1Count) {
  *l0Count = 0u;
  *l1Count = 0u;
  if (sl->SliceType == H264_SLICE_I) return;

  const uint32_t maxFn = 1u << ((uint32_t)self->Sps.Log2MaxFrameNumMinus4 + 4u);
  int refSlots[MTK_MFT_DPB_COUNT];
  uint32_t refN = 0u;
  for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
    if (!self->Dpb[i].InUse || !self->Dpb[i].IsReference) continue;
    self->Dpb[i].FrameNumWrap = (self->Dpb[i].FrameNum > sl->FrameNum)
                                  ? ((int32_t)self->Dpb[i].FrameNum - (int32_t)maxFn)
                                  : (int32_t)self->Dpb[i].FrameNum;
    refSlots[refN++] = (int)i;
  }
  if (refN == 0u) return;

  if (sl->SliceType == H264_SLICE_P) {
    /* Sort descending by FrameNumWrap */
    for (uint32_t a = 0u; a < refN; ++a) {
      for (uint32_t b = a + 1u; b < refN; ++b) {
        if (self->Dpb[refSlots[b]].FrameNumWrap > self->Dpb[refSlots[a]].FrameNumWrap) {
          int tmp = refSlots[a]; refSlots[a] = refSlots[b]; refSlots[b] = tmp;
        }
      }
    }
    for (uint32_t i = 0u; i < refN; ++i) {
      const MTK_DPB_ENTRY *e = &self->Dpb[refSlots[i]];
      l0[i].RefYPa = e->RefYPa; l0[i].RefCPa = e->RefCPa; l0[i].MvBufPa = e->MvBufPa;
      l0[i].Poc = e->Poc; l0[i].PicNum = e->FrameNum;
      l0[i].DpbSlot = (uint8_t)refSlots[i]; l0[i].IsLongTerm = false;
    }
    *l0Count = refN;
    ApplyRefListMod(l0, l0Count, (uint32_t)sl->NumRefIdxL0ActiveMinus1 + 1u,
                    sl->RefModL0, sl->RefModL0Count, self, sl->FrameNum, maxFn);
    return;
  }

  /* B-slice L0: past (POC < cur) descending, then future (POC > cur) ascending */
  int past[MTK_MFT_DPB_COUNT], fut[MTK_MFT_DPB_COUNT];
  uint32_t pN = 0u, fN = 0u;
  for (uint32_t i = 0u; i < refN; ++i) {
    if (self->Dpb[refSlots[i]].Poc < sl->PicOrderCnt) past[pN++] = refSlots[i];
    else fut[fN++] = refSlots[i];
  }
  for (uint32_t a = 0u; a < pN; ++a) {
    for (uint32_t b = a + 1u; b < pN; ++b) {
      if (self->Dpb[past[b]].Poc > self->Dpb[past[a]].Poc) {
        int tmp = past[a]; past[a] = past[b]; past[b] = tmp;
      }
    }
  }
  for (uint32_t a = 0u; a < fN; ++a) {
    for (uint32_t b = a + 1u; b < fN; ++b) {
      if (self->Dpb[fut[b]].Poc < self->Dpb[fut[a]].Poc) {
        int tmp = fut[a]; fut[a] = fut[b]; fut[b] = tmp;
      }
    }
  }

  uint32_t c0 = 0u;
  for (uint32_t i = 0u; i < pN; ++i) {
    const MTK_DPB_ENTRY *e = &self->Dpb[past[i]];
    l0[c0].RefYPa = e->RefYPa; l0[c0].RefCPa = e->RefCPa; l0[c0].MvBufPa = e->MvBufPa;
    l0[c0].Poc = e->Poc; l0[c0].PicNum = e->FrameNum;
    l0[c0].DpbSlot = (uint8_t)past[i]; l0[c0].IsLongTerm = false;
    c0++;
  }
  for (uint32_t i = 0u; i < fN; ++i) {
    const MTK_DPB_ENTRY *e = &self->Dpb[fut[i]];
    l0[c0].RefYPa = e->RefYPa; l0[c0].RefCPa = e->RefCPa; l0[c0].MvBufPa = e->MvBufPa;
    l0[c0].Poc = e->Poc; l0[c0].PicNum = e->FrameNum;
    l0[c0].DpbSlot = (uint8_t)fut[i]; l0[c0].IsLongTerm = false;
    c0++;
  }
  *l0Count = c0;

  /* B-slice L1: future (POC > cur) ascending, then past (POC < cur) descending */
  uint32_t c1 = 0u;
  for (uint32_t i = 0u; i < fN; ++i) {
    const MTK_DPB_ENTRY *e = &self->Dpb[fut[i]];
    l1[c1].RefYPa = e->RefYPa; l1[c1].RefCPa = e->RefCPa; l1[c1].MvBufPa = e->MvBufPa;
    l1[c1].Poc = e->Poc; l1[c1].PicNum = e->FrameNum;
    l1[c1].DpbSlot = (uint8_t)fut[i]; l1[c1].IsLongTerm = false;
    c1++;
  }
  for (uint32_t i = 0u; i < pN; ++i) {
    const MTK_DPB_ENTRY *e = &self->Dpb[past[i]];
    l1[c1].RefYPa = e->RefYPa; l1[c1].RefCPa = e->RefCPa; l1[c1].MvBufPa = e->MvBufPa;
    l1[c1].Poc = e->Poc; l1[c1].PicNum = e->FrameNum;
    l1[c1].DpbSlot = (uint8_t)past[i]; l1[c1].IsLongTerm = false;
    c1++;
  }
  /* ITU-T H.264 8.2.4.2.3: if L1.count > 1 and L1 == L0, swap L1[0] and L1[1] */
  if (c1 > 1u && c1 == c0) {
    BOOL identical = TRUE;
    for (uint32_t i = 0u; i < c1; ++i) {
      if (l0[i].DpbSlot != l1[i].DpbSlot) { identical = FALSE; break; }
    }
    if (identical) {
      MTK_H264_REF_PIC tmp = l1[0]; l1[0] = l1[1]; l1[1] = tmp;
    }
  }
  *l1Count = c1;

  ApplyRefListMod(l0, l0Count, (uint32_t)sl->NumRefIdxL0ActiveMinus1 + 1u,
                  sl->RefModL0, sl->RefModL0Count, self, sl->FrameNum, maxFn);
  ApplyRefListMod(l1, l1Count, (uint32_t)sl->NumRefIdxL1ActiveMinus1 + 1u,
                  sl->RefModL1, sl->RefModL1Count, self, sl->FrameNum, maxFn);
}

static HRESULT RunVdecSample(MTK_VCODEC_MFT *self, const uint8_t *data, DWORD len,
                             LONGLONG ts, LONGLONG dur) {
  MTK_H264_NAL nals[24];
  size_t nalCount = 0u;
  if (self->AvccNalLenSize > 0u) {
    nalCount = MtkH264SplitAvcc(data, len, self->AvccNalLenSize, nals, 24u);
  }
  if (nalCount == 0u) {
    nalCount = MtkH264SplitAnnexB(data, len, nals, 24u);
  }
  if (nalCount == 0u && self->AvccNalLenSize == 0u) {
    nalCount = MtkH264SplitAvcc(data, len, 4u, nals, 24u);
    if (nalCount > 0u) self->AvccNalLenSize = 4u;
  }
  if (nalCount == 0u) return MF_E_INVALID_STREAM_DATA;

  const MTK_H264_NAL *sliceNal = NULL;
  for (size_t i = 0u; i < nalCount; ++i) {
    if (nals[i].NalUnitType == H264_NAL_SPS) {
      MTK_H264_SPS sps;
      if (MtkH264ParseSps(nals[i].Data, nals[i].Size, &sps)) {
        if (!self->Sps.Valid || sps.Width != self->Width || sps.Height != self->Height ||
            sps.CodedWidth != self->CodedWidth || sps.CodedHeight != self->CodedHeight) {
          if (self->OutputType && (sps.Width != self->Width || sps.Height != self->Height)) {
            self->StreamChangePending = TRUE;
          }
          self->Width = sps.Width;
          self->Height = sps.Height;
          self->OutStride = sps.Width;
          FreeMftDma(self);
        }
        self->Sps = sps;
        if (sps.HasVuiBitstreamRestriction) {
          uint32_t r = sps.MaxNumReorderFrames;
          if (r > MTK_MFT_DPB_COUNT - 2u) r = MTK_MFT_DPB_COUNT - 2u;
          self->ReorderDepth = r;
        } else if (sps.ProfileIdc == 66u || sps.PicOrderCntType == 2u) {
          self->ReorderDepth = 0u;
        }
      }
    } else if (nals[i].NalUnitType == H264_NAL_PPS) {
      MTK_H264_PPS pps;
      if (MtkH264ParsePps(nals[i].Data, nals[i].Size, &self->Sps, &pps)) {
        self->Pps = pps;
      }
    } else if (nals[i].NalUnitType == H264_NAL_SLICE || nals[i].NalUnitType == H264_NAL_IDR_SLICE) {
      if (!sliceNal) sliceNal = &nals[i];
    }
  }

  if (!sliceNal || !self->Sps.Valid || !self->Pps.Valid) {
    return S_OK; /* Consumed SPS/PPS/SEI-only packet; wait for VCL slice */
  }

  if (!EnsureMftDma(self)) return E_OUTOFMEMORY;

  MTK_H264_SLICE_HDR sl;
  if (!MtkH264ParseSliceHeader(sliceNal->Data, sliceNal->Size, &self->Sps, &self->Pps, &sl)) {
    return MF_E_INVALID_STREAM_DATA;
  }

  /* Compute unwrapped POC (ITU-T H.264 8.2.1.1 for POC Type 0) */
  if (sl.IsIdr) {
    for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
      self->Dpb[i].IsReference = FALSE; /* Preserve NeedsDisplay on old-epoch frames! */
    }
    if (CountPendingDisplay(self) > 0u) self->DisplayEpoch++;
    self->PrevPocMsb = 0;
    self->PrevPocLsb = 0;
    sl.PicOrderCnt = 0;
  } else if (self->Sps.PicOrderCntType == 0u) {
    int32_t maxLsb = 1 << ((int32_t)self->Sps.Log2MaxPicOrderCntLsbMinus4 + 4);
    int32_t lsb = (int32_t)sl.PicOrderCntLsb;
    int32_t msb = self->PrevPocMsb;
    if (lsb < self->PrevPocLsb && (self->PrevPocLsb - lsb) >= (maxLsb / 2)) {
      msb = self->PrevPocMsb + maxLsb;
    } else if (lsb > self->PrevPocLsb && (lsb - self->PrevPocLsb) > (maxLsb / 2)) {
      msb = self->PrevPocMsb - maxLsb;
    }
    sl.PicOrderCnt = msb + lsb;
    if (sl.NalRefIdc != 0u) {
      self->PrevPocMsb = msb;
      self->PrevPocLsb = lsb;
    }
  }

  /* Auto-enable reorder depth for Main/High streams without VUI when B-frames / POC jump appear */
  if (!self->Sps.HasVuiBitstreamRestriction && self->Sps.ProfileIdc != 66u &&
      self->Sps.PicOrderCntType == 0u) {
    if (sl.SliceType == H264_SLICE_B ||
        (self->HasEmittedFrame && sl.PicOrderCnt > self->LastEmittedPoc + 2)) {
      uint32_t want = (self->Sps.MaxNumRefFrames > 1u) ? self->Sps.MaxNumRefFrames : 2u;
      if (want > 4u) want = 4u;
      if (want > self->ReorderDepth) self->ReorderDepth = want;
    }
  }

  int freeSlot = FindFreeDpbSlot(self);
  if (freeSlot < 0) {
    /* Evict oldest reference that has already been displayed */
    int evict = -1;
    for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
      if (self->Dpb[i].InUse && !self->Dpb[i].NeedsDisplay) {
        if (evict < 0 || self->Dpb[i].Poc < self->Dpb[evict].Poc) evict = (int)i;
      }
    }
    if (evict < 0) return MF_E_NOTACCEPTING;
    self->Dpb[evict].InUse = FALSE;
    self->Dpb[evict].IsReference = FALSE;
    freeSlot = evict;
  }

  uint32_t dstSlot = (uint32_t)freeSlot;
  uint32_t ySize = self->CodedWidth * self->VdecTileHeight; /* 32-row aligned MT21 Y plane */
  uint32_t dstYPa = self->FrameSlots[dstSlot].PhysAddr;
  uint32_t dstCPa = dstYPa + ySize;
  uint32_t dstMvPa = self->WorkSlot0.PhysAddr + dstSlot * self->MvStrideBytes;

  /* Copy slice NAL + >=1024B zero ring tail padding (ZERO per-frame HeapAlloc!) */
  uint32_t bsBytes = (uint32_t)sliceNal->Size + 4u;
  uint32_t bsPadded = (bsBytes + 1024u + 63u) & ~63u;
  if (bsPadded > self->BsSlot.Bytes) return E_OUTOFMEMORY;
  if (!SlotWriteZeroTailFast(self, &self->BsSlot, sliceNal->Data,
                             (uint32_t)sliceNal->Size, bsPadded)) {
    return E_FAIL;
  }

  MTK_H264_REF_PIC refL0[MTK_MFT_DPB_COUNT];
  MTK_H264_REF_PIC refL1[MTK_MFT_DPB_COUNT];
  uint32_t refL0Count = 0u, refL1Count = 0u;
  BuildRefLists(self, &sl, refL0, &refL0Count, refL1, &refL1Count);

  MTK_H264_VDEC_FRAME_PARAMS fp;
  ZZero(&fp, sizeof(fp));
  fp.Sps = &self->Sps;
  fp.Pps = &self->Pps;
  fp.Slice = &sl;
  fp.BsPa = self->BsSlot.PhysAddr;
  fp.BsSize = bsPadded;
  fp.BsStartBitOffset = 40u + sl.SliceHeaderBits;
  fp.DstYPa = dstYPa;
  fp.DstCPa = dstCPa;
  fp.DstTotalSize = self->FrameSlots[dstSlot].Bytes;
  fp.MvBufPa = dstMvPa;
  fp.PredBuf0Pa = self->WorkSlot1.PhysAddr;
  fp.PredBuf1Pa = self->WorkSlot1.PhysAddr + (512u * 1024u);
  fp.RefListL0 = refL0;
  fp.RefListL0Count = refL0Count;
  fp.RefListL1 = refL1;
  fp.RefListL1Count = refL1Count;

  uint32_t opCount = MtkH264BuildVdecBatch(&fp, self->BatchBuf, MTK_VCODEC_MAX_BATCH_OPS);
  if (opCount == 0u) return E_INVALIDARG;

  uint32_t flags = MTK_VCODEC_JOB_FLAG_WAIT_IRQ | MTK_VCODEC_JOB_FLAG_RESET_FIRST;
  self->NeedHwReset = FALSE;
  uint32_t waitSt = 0u, picReg = 0u;
  BOOL execOk = ExecBatchFast(self, MTK_VCODEC_ENGINE_VDEC, flags, 500u,
                              self->BatchBuf, opCount, &waitSt, &picReg);
  if (!execOk || waitSt != 1u) {
    self->NeedHwReset = TRUE;
    return E_FAIL;
  }

  /* Apply MMCO / Sliding Window DPB reference marking */
  if (sl.NalRefIdc != 0u) {
    const uint32_t maxFn = 1u << ((uint32_t)self->Sps.Log2MaxFrameNumMinus4 + 4u);
    for (uint32_t m = 0u; m < sl.MmcoCount; ++m) {
      if (sl.Mmco[m].Op == 5u) {
        for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) self->Dpb[i].IsReference = FALSE;
      } else if (sl.Mmco[m].Op == 1u) {
        int32_t target = (int32_t)sl.FrameNum - (int32_t)(sl.Mmco[m].Val + 1u);
        for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
          if (self->Dpb[i].InUse && self->Dpb[i].IsReference) {
            int32_t fw = (self->Dpb[i].FrameNum > sl.FrameNum)
                           ? ((int32_t)self->Dpb[i].FrameNum - (int32_t)maxFn)
                           : (int32_t)self->Dpb[i].FrameNum;
            if (fw == target) self->Dpb[i].IsReference = FALSE;
          }
        }
      }
    }
    uint32_t maxRefs = (self->Sps.MaxNumRefFrames > 0u) ? self->Sps.MaxNumRefFrames : 1u;
    if (maxRefs > MTK_MFT_DPB_COUNT - 2u) maxRefs = MTK_MFT_DPB_COUNT - 2u;
    for (;;) {
      uint32_t refCnt = 0u;
      int oldest = -1;
      for (uint32_t i = 0u; i < MTK_MFT_DPB_COUNT; ++i) {
        if (!self->Dpb[i].InUse || !self->Dpb[i].IsReference) continue;
        refCnt++;
        int32_t fw = (self->Dpb[i].FrameNum > sl.FrameNum)
                       ? ((int32_t)self->Dpb[i].FrameNum - (int32_t)maxFn)
                       : (int32_t)self->Dpb[i].FrameNum;
        self->Dpb[i].FrameNumWrap = fw;
        if (oldest < 0 || fw < self->Dpb[oldest].FrameNumWrap) {
          oldest = (int)i;
        }
      }
      if (refCnt < maxRefs || oldest < 0) break;
      self->Dpb[oldest].IsReference = FALSE;
    }
  }

  MTK_DPB_ENTRY *de = &self->Dpb[dstSlot];
  de->InUse = TRUE;
  de->IsReference = (sl.NalRefIdc != 0u);
  de->NeedsDisplay = TRUE;
  de->IsKeyFrame = sl.IsIdr;
  de->DisplayEpoch = self->DisplayEpoch;
  de->Poc = sl.PicOrderCnt;
  de->FrameNum = sl.FrameNum;
  de->FrameNumWrap = (int32_t)sl.FrameNum;
  de->RefYPa = dstYPa;
  de->RefCPa = dstCPa;
  de->MvBufPa = dstMvPa;
  de->Pts = ts;
  de->Dur = dur;
  return S_OK;
}

static HRESULT RunVencSample(MTK_VCODEC_MFT *self, const uint8_t *data, DWORD len,
                             LONGLONG ts, LONGLONG dur) {
  if (!EnsureMftDma(self)) return E_OUTOFMEMORY;
  uint32_t ySize = self->CodedWidth * self->CodedHeight;
  uint32_t nv12Size = ySize + (ySize / 2u);
  uint32_t tightSize = (self->Width * self->Height * 3u) / 2u;
  if (len < tightSize) return MF_E_INVALID_STREAM_DATA;

  if (self->CodedWidth == self->Width && self->CodedHeight == self->Height && len >= nv12Size) {
    if (!SlotWriteFast(self, &self->FrameSlots[0], 0u, data, nv12Size)) return E_FAIL;
  } else {
    /* Pad non-16-aligned dimensions cleanly into CodedWidth x CodedHeight */
    if (!EnsureXferBuf(self, nv12Size)) return E_OUTOFMEMORY;
    MTK_VCODEC_BUF_XFER *x = self->XferBuf;
    ZZero(x->Data, nv12Size);
    for (uint32_t r = 0u; r < self->Height; ++r) {
      ZCopy(x->Data + r * self->CodedWidth, data + r * self->Width, self->Width);
    }
    const uint8_t *srcUv = data + self->Width * self->Height;
    uint8_t *dstUv = x->Data + ySize;
    for (uint32_t r = 0u; r < self->Height / 2u; ++r) {
      ZCopy(dstUv + r * self->CodedWidth, srcUv + r * self->Width, self->Width);
    }
    x->SlotId = self->FrameSlots[0].SlotId;
    x->Direction = MTK_VCODEC_DMA_DIR_TO_DEVICE;
    x->Offset = 0u;
    x->ByteLength = nv12Size;
    SIZE_T total = FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data) + nv12Size;
    DWORD ret = 0u;
    if (!DeviceIoControl(self->DevHandle, IOCTL_MTK_VCODEC_BUF_TRANSFER, x, (DWORD)total,
                         x, (DWORD)FIELD_OFFSET(MTK_VCODEC_BUF_XFER, Data), &ret, NULL)) {
      return E_FAIL;
    }
  }

  uint32_t gopPos = self->EncFrameIdx % 30u;
  BOOL isIdr = (gopPos == 0u);
  uint32_t recIdx = 1u + (self->EncPingPong & 1u);
  uint32_t refIdx = 1u + ((self->EncPingPong ^ 1u) & 1u);

  MTK_H264_VENC_FRAME_PARAMS ep;
  ZZero(&ep, sizeof(ep));
  ep.Width = self->Width;
  ep.Height = self->Height;
  ep.StrideY = self->CodedWidth;
  ep.Qp = self->EncQp;
  ep.IsIdr = (isIdr != FALSE);
  ep.FrameNum = gopPos;
  uint32_t recYSize = (self->CodedWidth * self->VdecTileHeight + 4095u) & ~4095u;
  ep.SrcYPa = self->FrameSlots[0].PhysAddr;
  ep.SrcUvPa = ep.SrcYPa + ySize;
  ep.RefYPa = self->FrameSlots[refIdx].PhysAddr;
  ep.RefUvPa = ep.RefYPa + recYSize;
  ep.RecYPa = self->FrameSlots[recIdx].PhysAddr;
  ep.RecUvPa = ep.RecYPa + recYSize;
  ep.Mv0Pa = self->WorkSlot0.PhysAddr;
  ep.Mv1Pa = self->WorkSlot0.PhysAddr + (256u * 1024u);
  ep.RcCodePa = self->WorkSlot1.PhysAddr;
  ep.RcInfoPa = self->WorkSlot1.PhysAddr + (256u * 1024u);
  ep.BsOutPa = self->BsSlot.PhysAddr;
  ep.BsOutBytes = self->BsSlot.Bytes;

  uint32_t opCount = MtkH264BuildVencBatch(&ep, self->BatchBuf, MTK_VCODEC_MAX_BATCH_OPS);
  if (opCount == 0u) return E_INVALIDARG;

  uint32_t flags = MTK_VCODEC_JOB_FLAG_WAIT_IRQ | MTK_VCODEC_JOB_FLAG_RESET_FIRST;
  if (isIdr && self->HwSpsPpsLen == 0u && opCount > 0u) {
    uint32_t hdrPos = 0u;
    for (uint32_t trig = 1u; trig <= 2u; ++trig) {
      self->BatchBuf[opCount - 1u].Value = trig;
      uint32_t hwSt = 0u, hwLen = 0u;
      if (ExecBatchFast(self, MTK_VCODEC_ENGINE_VENC, flags, 500u,
                        self->BatchBuf, opCount, &hwSt, &hwLen) &&
          hwSt == 1u && hwLen > 4u && hdrPos + hwLen <= sizeof(self->HwSpsPps)) {
        if (SlotReadInPlace(self, &self->BsSlot, 0u, hwLen)) {
          ZCopy(self->HwSpsPps + hdrPos, self->XferBuf->Data, hwLen);
          hdrPos += hwLen;
        }
      }
    }
    self->HwSpsPpsLen = hdrPos;
    self->BatchBuf[opCount - 1u].Value = 4u;
  }

  uint32_t waitSt = 0u, bsBytes = 0u;
  BOOL execOk = ExecBatchFast(self, MTK_VCODEC_ENGINE_VENC, flags, 500u,
                              self->BatchBuf, opCount, &waitSt, &bsBytes);
  if (!execOk || waitSt != 1u || bsBytes == 0u || bsBytes > self->BsSlot.Bytes) {
    return E_FAIL;
  }

  self->EncFrameIdx++;
  self->EncPingPong ^= 1u;
  self->EncOutBytes = bsBytes;
  self->EncOutIsKey = isIdr;
  self->EncOutPts = ts;
  self->EncOutDur = dur;
  self->EncHasOutput = TRUE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE Mft_ProcessInput(
    IMFTransform *This, DWORD id, IMFSample *pSample, DWORD dwFlags) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  (void)dwFlags;
  if (id != 0u) return MF_E_INVALIDSTREAMNUMBER;
  if (!pSample) return E_POINTER;

  EnterCriticalSection(&self->Lock);
  if (!self->InputType || !self->OutputType) {
    LeaveCriticalSection(&self->Lock);
    return MF_E_TRANSFORM_TYPE_NOT_SET;
  }
  if (HasReadyOutput(self)) {
    LeaveCriticalSection(&self->Lock);
    return MF_E_NOTACCEPTING;
  }

  IMFMediaBuffer *buf = NULL;
  HRESULT hr = IMFSample_ConvertToContiguousBuffer(pSample, &buf);
  if (FAILED(hr)) { LeaveCriticalSection(&self->Lock); return hr; }

  BYTE *ptr = NULL;
  DWORD curLen = 0u;
  hr = IMFMediaBuffer_Lock(buf, &ptr, NULL, &curLen);
  if (SUCCEEDED(hr)) {
    LONGLONG ts = 0LL, dur = 0LL;
    IMFSample_GetSampleTime(pSample, &ts);
    IMFSample_GetSampleDuration(pSample, &dur);
    hr = self->IsEncoder ? RunVencSample(self, ptr, curLen, ts, dur)
                         : RunVdecSample(self, ptr, curLen, ts, dur);
    IMFMediaBuffer_Unlock(buf);
  }
  IMFMediaBuffer_Release(buf);
  LeaveCriticalSection(&self->Lock);
  return hr;
}

static HRESULT STDMETHODCALLTYPE Mft_ProcessOutput(
    IMFTransform *This, DWORD dwFlags, DWORD cOutputBufferCount,
    MFT_OUTPUT_DATA_BUFFER *pOutputSamples, DWORD *pdwStatus) {
  MTK_VCODEC_MFT *self = (MTK_VCODEC_MFT *)This;
  (void)dwFlags;
  if (!pOutputSamples || !pdwStatus || cOutputBufferCount < 1u) return E_INVALIDARG;
  *pdwStatus = 0u;

  EnterCriticalSection(&self->Lock);
  if (self->StreamChangePending) {
    pOutputSamples[0].dwStatus = MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE;
    LeaveCriticalSection(&self->Lock);
    return MF_E_TRANSFORM_STREAM_CHANGE;
  }
  if (!HasReadyOutput(self)) {
    if (self->Draining && !self->IsEncoder && CountPendingDisplay(self) == 0u) {
      self->Draining = FALSE;
    }
    LeaveCriticalSection(&self->Lock);
    return MF_E_TRANSFORM_NEED_MORE_INPUT;
  }

  int dispSlot = -1;
  uint8_t spsPps[128];
  size_t hdrBytes = 0u;
  uint32_t outTotal = 0u;
  uint32_t effStride = (self->OutStride >= self->Width) ? self->OutStride : self->Width;
  LONGLONG outPts = 0LL, outDur = 0LL;
  BOOL outIsKey = FALSE;

  if (self->IsEncoder) {
    if (self->EncOutIsKey) {
      if (self->HwSpsPpsLen > 0u && self->HwSpsPpsLen <= sizeof(spsPps)) {
        ZCopy(spsPps, self->HwSpsPps, self->HwSpsPpsLen);
        hdrBytes = self->HwSpsPpsLen;
      } else {
        hdrBytes = MtkH264WriteBaselineSpsPps(self->Width, self->Height, 40u, spsPps, sizeof(spsPps));
      }
    }
    outTotal = (uint32_t)hdrBytes + self->EncOutBytes;
    outPts = self->EncOutPts;
    outDur = self->EncOutDur;
    outIsKey = self->EncOutIsKey;
  } else {
    dispSlot = FindNextDisplaySlot(self);
    if (dispSlot < 0) {
      LeaveCriticalSection(&self->Lock);
      return MF_E_TRANSFORM_NEED_MORE_INPUT;
    }
    outTotal = (effStride * self->Height * 3u) / 2u;
    outPts = self->Dpb[dispSlot].Pts;
    outDur = self->Dpb[dispSlot].Dur;
    outIsKey = self->Dpb[dispSlot].IsKeyFrame;
  }

  IMFSample *sample = pOutputSamples[0].pSample;
  BOOL createdSample = FALSE;
  if (!sample) {
    HRESULT hr = MFCreateSample(&sample);
    if (FAILED(hr)) { LeaveCriticalSection(&self->Lock); return hr; }
    IMFMediaBuffer *mb = NULL;
    hr = MFCreateMemoryBuffer(outTotal, &mb);
    if (FAILED(hr)) { IMFSample_Release(sample); LeaveCriticalSection(&self->Lock); return hr; }
    IMFSample_AddBuffer(sample, mb);
    IMFMediaBuffer_Release(mb);
    createdSample = TRUE;
  }

  IMFMediaBuffer *buf = NULL;
  HRESULT hr = IMFSample_ConvertToContiguousBuffer(sample, &buf);
  if (FAILED(hr)) {
    if (createdSample) IMFSample_Release(sample);
    LeaveCriticalSection(&self->Lock);
    return hr;
  }

  if (self->IsEncoder) {
    BYTE *dst = NULL;
    DWORD maxLen = 0u;
    hr = IMFMediaBuffer_Lock(buf, &dst, &maxLen, NULL);
    if (SUCCEEDED(hr)) {
      if (maxLen < outTotal) {
        hr = MF_E_BUFFERTOOSMALL;
      } else {
        if (hdrBytes > 0u) ZCopy(dst, spsPps, hdrBytes);
        if (!SlotReadInPlace(self, &self->BsSlot, 0u, self->EncOutBytes)) {
          hr = E_FAIL;
        } else {
          ZCopy(dst + hdrBytes, self->XferBuf->Data, self->EncOutBytes);
        }
      }
      IMFMediaBuffer_Unlock(buf);
    }
    if (SUCCEEDED(hr)) IMFMediaBuffer_SetCurrentLength(buf, outTotal);
  } else {
    /* VDEC fast zero-copy-in-MFT path: read MT21 into persistent XferBuf, detile with 128-bit SIMD */
    uint32_t tileBytes = (self->CodedWidth * self->VdecTileHeight * 3u) / 2u;
    if (!SlotReadInPlace(self, &self->FrameSlots[dispSlot], 0u, tileBytes)) {
      hr = E_FAIL;
    } else {
      /* Support IMF2DBuffer (used by Windows Media Player / EVR / D3D11 sinks) + standard IMFMediaBuffer */
      IMF2DBuffer *buf2d = NULL;
      if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &IID_IMF2DBuffer, (void **)&buf2d)) && buf2d) {
        BYTE *scan0 = NULL;
        LONG pitch = 0;
        hr = IMF2DBuffer_Lock2D(buf2d, &scan0, &pitch);
        if (SUCCEEDED(hr)) {
          if (pitch < (LONG)self->Width) {
            hr = MF_E_BUFFERTOOSMALL;
          } else if (!MtkH264DetileMt21ToNv12(self->XferBuf->Data, self->CodedWidth,
                                              self->VdecTileHeight, scan0, self->Width,
                                              self->Height, (uint32_t)pitch)) {
            hr = E_FAIL;
          }
          IMF2DBuffer_Unlock2D(buf2d);
          if (SUCCEEDED(hr)) {
            IMFMediaBuffer_SetCurrentLength(buf, ((uint32_t)pitch * self->Height * 3u) / 2u);
          }
        }
        IMF2DBuffer_Release(buf2d);
      } else {
        BYTE *dst = NULL;
        DWORD maxLen = 0u;
        hr = IMFMediaBuffer_Lock(buf, &dst, &maxLen, NULL);
        if (SUCCEEDED(hr)) {
          if (maxLen < outTotal) {
            hr = MF_E_BUFFERTOOSMALL;
          } else if (!MtkH264DetileMt21ToNv12(self->XferBuf->Data, self->CodedWidth,
                                              self->VdecTileHeight, dst, self->Width,
                                              self->Height, effStride)) {
            hr = E_FAIL;
          }
          IMFMediaBuffer_Unlock(buf);
        }
        if (SUCCEEDED(hr)) IMFMediaBuffer_SetCurrentLength(buf, outTotal);
      }
    }
  }

  if (SUCCEEDED(hr)) {
    IMFSample_SetSampleTime(sample, outPts);
    if (outDur > 0LL) IMFSample_SetSampleDuration(sample, outDur);
    if (outIsKey) {
      IMFSample_SetUINT32(sample, &MFSampleExtension_CleanPoint, 1u);
    }
    pOutputSamples[0].pSample = sample;
    pOutputSamples[0].dwStatus = 0u;
    if (self->IsEncoder) {
      self->EncHasOutput = FALSE;
    } else {
      self->Dpb[dispSlot].NeedsDisplay = FALSE;
      self->LastEmittedPoc = self->Dpb[dispSlot].Poc;
      self->HasEmittedFrame = TRUE;
      if (!self->Dpb[dispSlot].IsReference) {
        self->Dpb[dispSlot].InUse = FALSE;
      }
      if (self->Draining && CountPendingDisplay(self) == 0u) {
        self->Draining = FALSE;
      }
    }
  } else if (createdSample) {
    IMFSample_Release(sample);
  }
  IMFMediaBuffer_Release(buf);
  LeaveCriticalSection(&self->Lock);
  return hr;
}

static IMFTransformVtbl gMftVtbl = {
  Mft_QueryInterface,
  Mft_AddRef,
  Mft_Release,
  Mft_GetStreamLimits,
  Mft_GetStreamCount,
  Mft_GetStreamIDs,
  Mft_GetInputStreamInfo,
  Mft_GetOutputStreamInfo,
  Mft_GetAttributes,
  Mft_GetInputStreamAttributes,
  Mft_GetOutputStreamAttributes,
  Mft_DeleteInputStream,
  Mft_AddInputStreams,
  Mft_GetInputAvailableType,
  Mft_GetOutputAvailableType,
  Mft_SetInputType,
  Mft_SetOutputType,
  Mft_GetInputCurrentType,
  Mft_GetOutputCurrentType,
  Mft_GetInputStatus,
  Mft_GetOutputStatus,
  Mft_SetOutputBounds,
  Mft_ProcessEvent,
  Mft_ProcessMessage,
  Mft_ProcessInput,
  Mft_ProcessOutput
};

static HRESULT CreateMtkVcodecMft(BOOL isEncoder, REFIID riid, void **ppv) {
  HANDLE hDev = CreateFileW(MTK_VCODEC_DOS_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (hDev == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
  }

  MTK_VCODEC_CAPS_OUT caps;
  ZZero(&caps, sizeof(caps));
  DWORD ret = 0u;
  uint32_t reqCap = isEncoder ? MTK_VCODEC_CAP_VENC_H264 : MTK_VCODEC_CAP_VDEC_H264;
  if (!DeviceIoControl(hDev, IOCTL_MTK_VCODEC_GET_CAPS, NULL, 0, &caps, sizeof(caps), &ret, NULL) ||
      caps.AbiVersion < 2u || (caps.CodecCapMask & reqCap) == 0u) {
    CloseHandle(hDev);
    return E_NOINTERFACE;
  }

  MTK_VCODEC_MFT *obj = (MTK_VCODEC_MFT *)ZAlloc(sizeof(*obj));
  if (!obj) { CloseHandle(hDev); return E_OUTOFMEMORY; }

  SIZE_T jobBytes = FIELD_OFFSET(MTK_VCODEC_JOB_REQ, Ops) +
                    MTK_VCODEC_MAX_BATCH_OPS * sizeof(MTK_VCODEC_REG_OP_IO);
  obj->JobReqBuf = (MTK_VCODEC_JOB_REQ *)ZAlloc(jobBytes);
  obj->BatchBuf = (MTK_VCODEC_REG_OP *)ZAlloc(MTK_VCODEC_MAX_BATCH_OPS * sizeof(MTK_VCODEC_REG_OP));
  if (!obj->JobReqBuf || !obj->BatchBuf) {
    ZFree(obj->JobReqBuf);
    ZFree(obj->BatchBuf);
    ZFree(obj);
    CloseHandle(hDev);
    return E_OUTOFMEMORY;
  }

  if (SUCCEEDED(MFCreateAttributes(&obj->Attrs, 4u)) && obj->Attrs) {
    IMFAttributes_SetUINT32(obj->Attrs, &MF_TRANSFORM_ASYNC, 0u);
    IMFAttributes_SetUINT32(obj->Attrs, &MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, 1u);
    IMFAttributes_SetUINT32(obj->Attrs, &MF_SA_D3D11_AWARE, 0u);
    IMFAttributes_SetString(obj->Attrs, &MFT_FRIENDLY_NAME_Attribute,
                            isEncoder ? L"MT6789 Hardware H.264 Encoder"
                                      : L"MT6789 Hardware H.264 Decoder");
  }

  obj->Mft.lpVtbl = &gMftVtbl;
  obj->RefCount = 1;
  obj->IsEncoder = isEncoder;
  obj->DevHandle = hDev;
  obj->Width = 1280u;
  obj->Height = 720u;
  obj->OutStride = 1280u;
  obj->FpsNum = 30u;
  obj->FpsDen = 1u;
  obj->ParNum = 1u;
  obj->ParDen = 1u;
  obj->EncQp = 26u;
  obj->NeedHwReset = TRUE;
  InitializeCriticalSection(&obj->Lock);
  InterlockedIncrement(&gDllRefCount);

  HRESULT hr = Mft_QueryInterface(&obj->Mft, riid, ppv);
  Mft_Release(&obj->Mft);
  return hr;
}

/* ---- COM Class Factory ---- */
typedef struct {
  IClassFactory Factory;
  BOOL          IsEncoder;
} MTK_CLASS_FACTORY;

static HRESULT STDMETHODCALLTYPE Cf_QueryInterface(IClassFactory *This, REFIID riid, void **ppv) {
  if (!ppv) return E_POINTER;
  if (GuidEq(riid, &IID_IUnknown) || GuidEq(riid, &IID_IClassFactory)) {
    *ppv = This;
    InterlockedIncrement(&gDllRefCount);
    return S_OK;
  }
  *ppv = NULL;
  return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE Cf_AddRef(IClassFactory *This) {
  (void)This; return (ULONG)InterlockedIncrement(&gDllRefCount);
}
static ULONG STDMETHODCALLTYPE Cf_Release(IClassFactory *This) {
  (void)This; return (ULONG)InterlockedDecrement(&gDllRefCount);
}
static HRESULT STDMETHODCALLTYPE Cf_CreateInstance(
    IClassFactory *This, IUnknown *pOuter, REFIID riid, void **ppv) {
  if (pOuter) return CLASS_E_NOAGGREGATION;
  MTK_CLASS_FACTORY *cf = (MTK_CLASS_FACTORY *)This;
  return CreateMtkVcodecMft(cf->IsEncoder, riid, ppv);
}
static HRESULT STDMETHODCALLTYPE Cf_LockServer(IClassFactory *This, BOOL fLock) {
  (void)This;
  if (fLock) InterlockedIncrement(&gDllRefCount);
  else InterlockedDecrement(&gDllRefCount);
  return S_OK;
}

static IClassFactoryVtbl gCfVtbl = {
  Cf_QueryInterface, Cf_AddRef, Cf_Release, Cf_CreateInstance, Cf_LockServer
};
static MTK_CLASS_FACTORY gDecFactory = { { &gCfVtbl }, FALSE };
static MTK_CLASS_FACTORY gEncFactory = { { &gCfVtbl }, TRUE };

/* ---- COM DLL Exports & MFT Registration ---- */
HRESULT STDAPICALLTYPE DllCanUnloadNow(void) {
  return (gDllRefCount == 0) ? S_OK : S_FALSE;
}

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
  if (GuidEq(rclsid, &CLSID_MtkH264DecMft)) {
    return Cf_QueryInterface(&gDecFactory.Factory, riid, ppv);
  }
  if (GuidEq(rclsid, &CLSID_MtkH264EncMft)) {
    return Cf_QueryInterface(&gEncFactory.Factory, riid, ppv);
  }
  if (ppv) *ppv = NULL;
  return CLASS_E_CLASSNOTAVAILABLE;
}

static HRESULT RegClsid(const wchar_t *clsidPath, const wchar_t *desc) {
  wchar_t dllPath[MAX_PATH];
  DWORD n = GetModuleFileNameW(gModule, dllPath, MAX_PATH);
  if (n == 0u || n >= MAX_PATH) return E_FAIL;

  HKEY hKey = NULL, hInproc = NULL;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, clsidPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
    return E_ACCESSDENIED;
  }
  DWORD descBytes = 0u;
  while (desc[descBytes]) descBytes++;
  RegSetValueExW(hKey, NULL, 0, REG_SZ, (const BYTE *)desc, (descBytes + 1u) * sizeof(wchar_t));

  if (RegCreateKeyExW(hKey, L"InprocServer32", 0, NULL, 0, KEY_WRITE, NULL, &hInproc, NULL) == ERROR_SUCCESS) {
    RegSetValueExW(hInproc, NULL, 0, REG_SZ, (const BYTE *)dllPath, (n + 1u) * sizeof(wchar_t));
    static const wchar_t kBoth[] = L"Both";
    RegSetValueExW(hInproc, L"ThreadingModel", 0, REG_SZ, (const BYTE *)kBoth, sizeof(kBoth));
    RegCloseKey(hInproc);
  }
  RegCloseKey(hKey);
  return S_OK;
}

HRESULT STDAPICALLTYPE DllRegisterServer(void) {
  HRESULT hr = RegClsid(L"SOFTWARE\\Classes\\CLSID\\{67890010-4832-3634-4445-434D46543031}",
                        L"MediaTek MT6789 Hardware H.264 Video Decoder MFT");
  if (FAILED(hr)) return hr;
  hr = RegClsid(L"SOFTWARE\\Classes\\CLSID\\{67890010-4832-3634-454E-434D46543031}",
                L"MediaTek MT6789 Hardware H.264 Video Encoder MFT");
  if (FAILED(hr)) return hr;

  MFT_REGISTER_TYPE_INFO decInTypes[2] = {
    { MFMediaType_Video, MFVideoFormat_H264 },
    { MFMediaType_Video, MFVideoFormat_H264_ES }
  };
  MFT_REGISTER_TYPE_INFO h264Type = { MFMediaType_Video, MFVideoFormat_H264 };
  MFT_REGISTER_TYPE_INFO nv12Type = { MFMediaType_Video, MFVideoFormat_NV12 };

  hr = MFTRegister(CLSID_MtkH264DecMft, MFT_CATEGORY_VIDEO_DECODER,
                   L"MT6789 Hardware H.264 Decoder", MFT_ENUM_FLAG_SYNCMFT,
                   2u, decInTypes, 1u, &nv12Type, NULL);
  if (FAILED(hr)) return hr;

  return MFTRegister(CLSID_MtkH264EncMft, MFT_CATEGORY_VIDEO_ENCODER,
                     L"MT6789 Hardware H.264 Encoder", MFT_ENUM_FLAG_SYNCMFT,
                     1u, &nv12Type, 1u, &h264Type, NULL);
}

HRESULT STDAPICALLTYPE DllUnregisterServer(void) {
  MFTUnregister(CLSID_MtkH264DecMft);
  MFTUnregister(CLSID_MtkH264EncMft);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{67890010-4832-3634-4445-434D46543031}");
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\{67890010-4832-3634-454E-434D46543031}");
  return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    gModule = hInst;
    DisableThreadLibraryCalls(hInst);
  }
  return TRUE;
}
