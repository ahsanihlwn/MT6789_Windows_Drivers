/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 H.264 VDEC & VENC Hardware Register Batch Compilers.
 * Emits authentic MTK_VCODEC_REG_OP sequences verified against libvcodecdrv_v3a.so
 * for atomic kernel execution via IOCTL_MTK_VCODEC_EXEC_JOB.
 */
#ifndef MTK_H264_PROG_H_
#define MTK_H264_PROG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../VcodecCore/MtkVcodecCore.h"
#include "MtkH264Parser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t RefYPa;       /* 512B-aligned <4 GiB PA */
  uint32_t RefCPa;       /* 256B-aligned <4 GiB PA */
  uint32_t MvBufPa;      /* 16B-aligned <4 GiB collocated MV PA (used for B-slice L1) */
  int32_t  Poc;
  uint32_t PicNum;
  uint8_t  DpbSlot;
  bool     IsLongTerm;
} MTK_H264_REF_PIC;

typedef struct {
  const MTK_H264_SPS       *Sps;
  const MTK_H264_PPS       *Pps;
  const MTK_H264_SLICE_HDR *Slice;
  uint32_t BsPa;         /* 16B-aligned <4 GiB bitstream slice NAL PA */
  uint32_t BsSize;       /* Bitstream buffer size (16B aligned, >= 256) */
  uint32_t BsStartBitOffset; /* Bits from BsPa to slice_data() (start_code+nal_hdr+slice_hdr) */
  uint32_t DstYPa;       /* 512B-aligned <4 GiB NV12 Luma output PA */
  uint32_t DstCPa;       /* 256B-aligned <4 GiB NV12 Chroma output PA */
  uint32_t DstTotalSize; /* Total NV12 frame buffer bytes (>= Y + C) */
  uint32_t MvBufPa;      /* 16B-aligned <4 GiB collocated MV buffer PA */
  uint32_t PredBuf0Pa;   /* 16B-aligned <4 GiB VDEC line/pred work buffer 0 */
  uint32_t PredBuf1Pa;   /* 16B-aligned <4 GiB VDEC line/pred work buffer 1 */
  const MTK_H264_REF_PIC *RefListL0;
  uint32_t RefListL0Count;
  const MTK_H264_REF_PIC *RefListL1;
  uint32_t RefListL1Count;
} MTK_H264_VDEC_FRAME_PARAMS;

typedef struct {
  uint32_t Width;        /* 16..1920, even */
  uint32_t Height;       /* 16..1088, even */
  uint32_t StrideY;      /* 16B-aligned >= Width */
  uint8_t  Qp;           /* [1..51], default 26 */
  bool     IsIdr;        /* true = IDR keyframe, false = P-frame */
  uint32_t FrameNum;     /* 0 on IDR, increments 1,2,... for P-frames */
  uint32_t SrcYPa;       /* 16B-aligned <4 GiB NV12 input Y PA */
  uint32_t SrcUvPa;      /* 16B-aligned <4 GiB NV12 input UV PA */
  uint32_t RefYPa;       /* 16B-aligned <4 GiB reference Y PA */
  uint32_t RefUvPa;      /* 16B-aligned <4 GiB reference UV PA */
  uint32_t RecYPa;       /* 16B-aligned <4 GiB reconstructed Y PA */
  uint32_t RecUvPa;      /* 16B-aligned <4 GiB reconstructed UV PA */
  uint32_t Mv0Pa;        /* 16B-aligned <4 GiB MV buffer 0 PA */
  uint32_t Mv1Pa;        /* 16B-aligned <4 GiB MV buffer 1 PA */
  uint32_t RcCodePa;     /* 16B-aligned <4 GiB RC work buffer 0 PA */
  uint32_t RcInfoPa;     /* 16B-aligned <4 GiB RC work buffer 1 PA */
  uint32_t BsOutPa;      /* 16B-aligned <4 GiB bitstream output PA */
  uint32_t BsOutBytes;   /* 128B-aligned >= 4096 */
} MTK_H264_VENC_FRAME_PARAMS;

/* Compiles a full MT6789 VDEC H.264 decode job batch (<= MTK_VCODEC_MAX_BATCH_OPS).
 * Returns number of ops emitted, or 0 on validation error. */
uint32_t MtkH264BuildVdecBatch(const MTK_H264_VDEC_FRAME_PARAMS *Params,
                               MTK_VCODEC_REG_OP *OutBatch, uint32_t MaxOps);

/* Compiles a full MT6789 VENC H.264 NV12 encode job batch (<= MTK_VCODEC_MAX_BATCH_OPS).
 * Returns number of ops emitted, or 0 on validation error. */
uint32_t MtkH264BuildVencBatch(const MTK_H264_VENC_FRAME_PARAMS *Params,
                               MTK_VCODEC_REG_OP *OutBatch, uint32_t MaxOps);

/* Detiles MT6789 VDEC hardware MT21 tiled NV12 (16x32 Y tiles, 16x16 UV tiles,
 * 32-row aligned TileHeight) into standard linear raster NV12 (Width x Height). */
bool MtkH264DetileMt21ToNv12(const uint8_t *Mt21Src, uint32_t CodedWidth, uint32_t TileHeight,
                             uint8_t *Nv12Dst, uint32_t Width, uint32_t Height,
                             uint32_t OutStride);

#ifdef __cplusplus
}
#endif

#endif /* MTK_H264_PROG_H_ */
