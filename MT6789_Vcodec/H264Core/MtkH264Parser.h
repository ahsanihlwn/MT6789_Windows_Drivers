/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding C99 ITU-T H.264 (AVC) Annex-B / AVCC Bitstream Parser
 * + Minimal Baseline SPS/PPS RBSP Writer for MT6789 VDEC/VENC.
 */
#ifndef MTK_H264_PARSER_H_
#define MTK_H264_PARSER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define H264_NAL_SLICE      1u
#define H264_NAL_IDR_SLICE  5u
#define H264_NAL_SEI        6u
#define H264_NAL_SPS        7u
#define H264_NAL_PPS        8u
#define H264_NAL_AUD        9u

#define H264_SLICE_P        0u
#define H264_SLICE_B        1u
#define H264_SLICE_I        2u

typedef struct {
  const uint8_t *Data;      /* Points to NAL header byte (after start code / length prefix) */
  size_t         Size;      /* NAL byte length including NAL header byte */
  size_t         StartOffset; /* Offset of NAL header byte inside input buffer */
  uint8_t        NalRefIdc;
  uint8_t        NalUnitType;
} MTK_H264_NAL;

typedef struct {
  bool     Valid;
  uint8_t  ProfileIdc;
  uint8_t  LevelIdc;
  uint8_t  SpsId;
  uint8_t  ChromaFormatIdc;          /* 1 = 4:2:0 */
  uint8_t  BitDepthLumaMinus8;       /* 0 = 8-bit */
  uint8_t  BitDepthChromaMinus8;     /* 0 = 8-bit */
  uint8_t  Log2MaxFrameNumMinus4;    /* 0..12 */
  uint8_t  PicOrderCntType;          /* 0, 1, or 2 */
  uint8_t  Log2MaxPicOrderCntLsbMinus4;
  uint8_t  DeltaPicOrderAlwaysZeroFlag;
  uint8_t  MaxNumRefFrames;          /* 0..16 */
  uint8_t  FrameMbsOnlyFlag;         /* 1 = progressive */
  uint8_t  MbAdaptiveFrameFieldFlag;
  uint8_t  Direct8x8InferenceFlag;
  uint32_t PicWidthInMbsMinus1;
  uint32_t PicHeightInMapUnitsMinus1;
  uint32_t Width;                    /* Cropped display width */
  uint32_t Height;                   /* Cropped display height */
  uint32_t CodedWidth;               /* 16-pixel aligned width */
  uint32_t CodedHeight;              /* 16-pixel aligned height */
  bool     HasVuiBitstreamRestriction;
  uint8_t  MaxNumReorderFrames;      /* From VUI bitstream_restriction if present */
  uint8_t  MaxDecFrameBuffering;     /* From VUI bitstream_restriction if present */
} MTK_H264_SPS;

typedef struct {
  bool     Valid;
  uint8_t  PpsId;
  uint8_t  SpsId;
  uint8_t  EntropyCodingModeFlag;    /* 0 = CAVLC, 1 = CABAC */
  uint8_t  BottomFieldPicOrderInFramePresentFlag;
  uint8_t  NumRefIdxL0DefaultActiveMinus1;
  uint8_t  NumRefIdxL1DefaultActiveMinus1;
  uint8_t  WeightedPredFlag;
  uint8_t  WeightedBipredIdc;
  int8_t   PicInitQpMinus26;
  int8_t   ChromaQpIndexOffset;
  int8_t   SecondChromaQpIndexOffset;
  uint8_t  DeblockingFilterControlPresentFlag;
  uint8_t  ConstrainedIntraPredFlag;
  uint8_t  RedundantPicCntPresentFlag;
  uint8_t  Transform8x8ModeFlag;
  uint8_t  PicScalingMatrixPresentFlag;
  uint8_t  ScalingListPresent[8];
} MTK_H264_PPS;

#define MTK_H264_MAX_REF_MODS 8u
#define MTK_H264_MAX_MMCOS    8u

typedef struct {
  uint8_t  Op;   /* 0=sub short-term, 1=add short-term, 2=long-term */
  uint32_t Val;  /* abs_diff_pic_num_minus1 or long_term_pic_num */
} MTK_H264_REF_MOD;

typedef struct {
  uint8_t  Op;   /* 1=unmark ST, 2=unmark LT, 5=reset all */
  uint32_t Val;  /* difference_of_pic_nums_minus1 or long_term_pic_num */
} MTK_H264_MMCO;

typedef struct {
  bool     Valid;
  uint8_t  NalRefIdc;
  uint8_t  NalUnitType;
  bool     IsIdr;
  uint32_t FirstMbInSlice;
  uint8_t  SliceType;                /* Normalized 0=P, 1=B, 2=I */
  uint8_t  PpsId;
  uint32_t FrameNum;
  uint8_t  FieldPicFlag;
  uint8_t  BottomFieldFlag;
  uint32_t IdrPicId;
  uint32_t PicOrderCntLsb;
  int32_t  DeltaPicOrderCntBottom;
  int32_t  DeltaPicOrderCnt[2];
  uint8_t  DirectSpatialMvPredFlag;
  uint8_t  NumRefIdxL0ActiveMinus1;
  uint8_t  NumRefIdxL1ActiveMinus1;
  uint8_t  RefModL0Count;
  MTK_H264_REF_MOD RefModL0[MTK_H264_MAX_REF_MODS];
  uint8_t  RefModL1Count;
  MTK_H264_REF_MOD RefModL1[MTK_H264_MAX_REF_MODS];
  uint8_t  MmcoCount;
  MTK_H264_MMCO Mmco[MTK_H264_MAX_MMCOS];
  uint8_t  CabacInitIdc;
  int8_t   SliceQpDelta;
  int32_t  SliceQp;                  /* Clamped [0..51] */
  uint8_t  DisableDeblockingFilterIdc;
  int8_t   SliceAlphaC0OffsetDiv2;
  int8_t   SliceBetaOffsetDiv2;
  int32_t  PicOrderCnt;
  uint32_t SliceHeaderBits;          /* RBSP bit offset where slice_data() begins */
  bool     HasExplicitWeights;       /* True if pred_weight_table() sets non-default weights */
} MTK_H264_SLICE_HDR;

/* Scans Annex-B (00 00 01 / 00 00 00 01) buffer into NAL units. Returns count found. */
size_t MtkH264SplitAnnexB(const uint8_t *Buf, size_t Len,
                          MTK_H264_NAL *OutNals, size_t MaxNals);

/* Scans AVCC length-prefixed (1/2/4-byte big-endian) buffer into NAL units. */
size_t MtkH264SplitAvcc(const uint8_t *Buf, size_t Len, uint8_t LengthSizeBytes,
                        MTK_H264_NAL *OutNals, size_t MaxNals);

/* Extracts SPS/PPS NALs and NALU length size (1..4) from ISO/IEC 14496-15 avcC record. */
size_t MtkH264ParseAvccConfig(const uint8_t *Avcc, size_t Len,
                              MTK_H264_NAL *OutNals, size_t MaxNals,
                              uint8_t *OutNalLenSize);

/* Converts EBSP (NAL payload without 1-byte NAL header) to RBSP by stripping 00 00 03. */
size_t MtkH264EbspToRbsp(const uint8_t *Ebsp, size_t EbspLen,
                         uint8_t *RbspOut, size_t RbspCap);

bool MtkH264ParseSps(const uint8_t *NalData, size_t NalSize, MTK_H264_SPS *OutSps);
bool MtkH264ParsePps(const uint8_t *NalData, size_t NalSize,
                     const MTK_H264_SPS *Sps, MTK_H264_PPS *OutPps);
bool MtkH264ParseSliceHeader(const uint8_t *NalData, size_t NalSize,
                             const MTK_H264_SPS *Sps, const MTK_H264_PPS *Pps,
                             MTK_H264_SLICE_HDR *OutHdr);

/* Generates Annex-B Baseline Profile SPS + PPS NAL units for VENC output prepending. */
size_t MtkH264WriteBaselineSpsPps(uint32_t Width, uint32_t Height, uint8_t LevelIdc,
                                  uint8_t *OutBuf, size_t OutCap);

#ifdef __cplusplus
}
#endif

#endif /* MTK_H264_PARSER_H_ */
