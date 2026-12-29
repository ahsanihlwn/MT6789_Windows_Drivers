/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host Unit Test Suite for MT6789 H.264 Parser & VDEC/VENC Register Batch Compiler.
 * Compile with GCC/Clang -Wall -Wextra -Werror -fsanitize=address,undefined.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../VcodecCore/MtkVcodecCore.h"
#include "../H264Core/MtkH264Parser.h"
#include "../H264Core/MtkH264VdecRegs.h"
#include "../H264Core/MtkH264Prog.h"

/* Real minimal IDR slice NAL (Baseline 1920x1080, first_mb=0, type=7(I), pps=0, frame_num=0,
 * idr_pic_id=0, poc_lsb=0, no_output=0, lt=0, qp_delta=0, deblock_idc=0, alpha=0, beta=0) */
static const uint8_t kIdrSliceNal[] = {
  0x00, 0x00, 0x00, 0x01, 0x65, /* NAL type 5, ref_idc 3 */
  0x88, 0x84, 0x0F, 0x80
};

/* Real P-slice NAL (first_mb=0, type=0(P), pps=0, frame_num=1, poc_lsb=2, override=0,
 * ref_mod=0, adapt_mark=0, qp_delta=+2, deblock_idc=0, alpha=0, beta=0) */
static const uint8_t kPSliceNal[] = {
  0x00, 0x00, 0x00, 0x01, 0x41, /* NAL type 1, ref_idc 2 */
  0xE2, 0x40, 0x9C, 0x80
};

typedef struct {
  uint32_t VdecMem[MTK_VCODEC_LEN_VDEC_WIN / 4u];
  uint32_t VencSys[MTK_VCODEC_LEN_VENC_SYS / 4u];
  uint32_t FetchPolls;
} MOCK_H264_HW;

static uint32_t HwR32(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Off) {
  MOCK_H264_HW *hw = (MOCK_H264_HW *)Ctx;
  if (Bank == MTK_VCODEC_BANK_VDEC_WIN) {
    if (Off == VDEC_VLD_FETCH_OK_E8) {
      hw->FetchPolls++;
      if (hw->FetchPolls >= 2u) hw->VdecMem[Off / 4u] |= 1u;
    } else if (Off == VDEC_AVCVLD_REFLIST_RST) {
      hw->VdecMem[Off / 4u] &= ~1u; /* HW self-clears ref-list reset bit */
    }
    return hw->VdecMem[Off / 4u];
  }
  if (Bank == MTK_VCODEC_BANK_VENC_SYS) {
    return hw->VencSys[Off / 4u];
  }
  return 0u;
}

static void HwW32(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Off, uint32_t Val) {
  MOCK_H264_HW *hw = (MOCK_H264_HW *)Ctx;
  if (Bank == MTK_VCODEC_BANK_VDEC_WIN) hw->VdecMem[Off / 4u] = Val;
  else if (Bank == MTK_VCODEC_BANK_VENC_SYS) hw->VencSys[Off / 4u] = Val;
}

static void TestSpsPpsRoundtripAndSliceParse(void) {
  uint8_t annexB[256];
  size_t hdrLen = MtkH264WriteBaselineSpsPps(1920u, 1080u, 40u, annexB, sizeof(annexB));
  assert(hdrLen > 16u && hdrLen + sizeof(kIdrSliceNal) <= sizeof(annexB));
  memcpy(annexB + hdrLen, kIdrSliceNal, sizeof(kIdrSliceNal));

  MTK_H264_NAL nals[8];
  size_t n = MtkH264SplitAnnexB(annexB, hdrLen + sizeof(kIdrSliceNal), nals, 8u);
  assert(n == 3u);
  assert(nals[0].NalUnitType == H264_NAL_SPS);
  assert(nals[1].NalUnitType == H264_NAL_PPS);
  assert(nals[2].NalUnitType == H264_NAL_IDR_SLICE);

  MTK_H264_SPS sps;
  assert(MtkH264ParseSps(nals[0].Data, nals[0].Size, &sps));
  assert(sps.Valid && sps.ProfileIdc == 66u && sps.LevelIdc == 40u);
  assert(sps.Width == 1920u && sps.Height == 1080u);
  assert(sps.CodedWidth == 1920u && sps.CodedHeight == 1088u);
  assert(sps.PicWidthInMbsMinus1 == 119u && sps.PicHeightInMapUnitsMinus1 == 67u);
  assert(sps.FrameMbsOnlyFlag == 1u && sps.ChromaFormatIdc == 1u);

  MTK_H264_PPS pps;
  assert(MtkH264ParsePps(nals[1].Data, nals[1].Size, &sps, &pps));
  assert(pps.Valid && pps.PpsId == 0u && pps.SpsId == 0u);
  assert(pps.EntropyCodingModeFlag == 0u && pps.DeblockingFilterControlPresentFlag == 1u);

  MTK_H264_SLICE_HDR sl;
  assert(MtkH264ParseSliceHeader(nals[2].Data, nals[2].Size, &sps, &pps, &sl));
  assert(sl.Valid && sl.IsIdr && sl.SliceType == H264_SLICE_I);
  assert(sl.FirstMbInSlice == 0u && sl.FrameNum == 0u && sl.SliceQp == 26);

  /* Also verify EBSP->RBSP emulation-prevention stripping */
  const uint8_t ebsp[] = { 0x00, 0x00, 0x03, 0x01, 0xAA, 0x00, 0x00, 0x03, 0x03 };
  uint8_t rbsp[16];
  size_t rlen = MtkH264EbspToRbsp(ebsp, sizeof(ebsp), rbsp, sizeof(rbsp));
  assert(rlen == 7u && rbsp[0] == 0x00 && rbsp[1] == 0x00 && rbsp[2] == 0x01 &&
         rbsp[3] == 0xAA && rbsp[6] == 0x03);
  printf("[PASS] TestSpsPpsRoundtripAndSliceParse (1920x1080 -> coded 1920x1088)\n");
}

static void TestVdecBatchCompileAndExecute(void) {
  uint8_t annexB[128];
  size_t hdrLen = MtkH264WriteBaselineSpsPps(1280u, 720u, 31u, annexB, sizeof(annexB));
  MTK_H264_NAL nals[4];
  assert(MtkH264SplitAnnexB(annexB, hdrLen, nals, 4u) == 2u);
  MTK_H264_SPS sps;
  MTK_H264_PPS pps;
  assert(MtkH264ParseSps(nals[0].Data, nals[0].Size, &sps));
  assert(MtkH264ParsePps(nals[1].Data, nals[1].Size, &sps, &pps));

  MTK_H264_NAL sn[2];
  assert(MtkH264SplitAnnexB(kIdrSliceNal, sizeof(kIdrSliceNal), sn, 2u) == 1u);
  MTK_H264_SLICE_HDR sl;
  assert(MtkH264ParseSliceHeader(sn[0].Data, sn[0].Size, &sps, &pps, &sl));

  MTK_H264_REF_PIC ref0 = { 0x82000000u, 0x820E1000u, 0x83040000u, 0, 0u, 0u, false };
  MTK_H264_VDEC_FRAME_PARAMS fp;
  memset(&fp, 0, sizeof(fp));
  fp.Sps = &sps;
  fp.Pps = &pps;
  fp.Slice = &sl;
  fp.BsPa = 0x80000000u;
  fp.BsSize = 0x10000u;
  fp.DstYPa = 0x81000000u;
  fp.DstCPa = 0x810E1000u; /* 1280*720 = 0xE1000 (512B aligned) */
  fp.DstTotalSize = 0x151800u;
  fp.MvBufPa = 0x83000000u;
  fp.PredBuf0Pa = 0x83100000u;
  fp.PredBuf1Pa = 0x83140000u;
  fp.RefListL0 = &ref0;
  fp.RefListL0Count = 1u;

  MTK_VCODEC_REG_OP batch[MTK_VCODEC_MAX_BATCH_OPS];
  uint32_t opsCount = MtkH264BuildVdecBatch(&fp, batch, MTK_VCODEC_MAX_BATCH_OPS);
  assert(opsCount >= 60u && opsCount <= MTK_VCODEC_MAX_BATCH_OPS);

  /* Execute compiled batch through real MtkVcodecCore allowlist validator & mock HW! */
  static MOCK_H264_HW hw;
  memset(&hw, 0, sizeof(hw));
  MTK_VCODEC_MMIO_OPS mmio = { &hw, HwR32, HwW32, NULL, NULL };
  assert(MtkVcodecExecuteRegBatch(&mmio, MTK_VCODEC_ENGINE_VDEC, batch, opsCount));
  assert(hw.FetchPolls >= 2u);
  assert(hw.VdecMem[VDEC_AVCVLD_DEC_START / 4u] == 1u);
  assert(hw.VdecMem[VDEC_MC_DST_Y_224 / 4u] == (0x81000000u >> 9));
  assert(hw.VdecMem[VDEC_MC_DST_C_228 / 4u] == (0x810E1000u >> 8));
  /* Verify raw unshifted RefYPa / RefCPa written to all 32 MC+0x3DC / MC+0xB60 slots
   * and MaxFrameNum -> AVCVLD+0xA0, CurFrameNum -> AVCVLD+0xA4 (H264_HAL_InitPRefList) */
  assert(hw.VdecMem[VDEC_AVCVLD_MAX_FN_A0 / 4u] == 16u);
  assert(hw.VdecMem[VDEC_AVCVLD_CUR_FN_A4 / 4u] == 0u);
  assert(hw.VdecMem[VDEC_MC_REF_Y_BASE_3DC / 4u] == 0x82000000u);
  assert(hw.VdecMem[(VDEC_MC_REF_Y_BASE_3DC + 31u * 4u) / 4u] == 0x82000000u);
  assert(hw.VdecMem[VDEC_MC_REF_C_BASE_B60 / 4u] == 0x820E1000u);
  assert(hw.VdecMem[(VDEC_MC_REF_C_BASE_B60 + 31u * 4u) / 4u] == 0x820E1000u);
  assert(hw.VdecMem[VDEC_VLDTOP_TOT_MB_6C / 4u] == (80u * 45u));
  /* Verify authentic MT21 16x32 progressive mode contract (Vdec_Drv_H264_open + H264_HAL_DecStart) */
  assert(hw.VdecMem[VDEC_MC_FIELD_MODE_90 / 4u] == 4u);
  assert((hw.VdecMem[VDEC_MC_CFG_768 / 4u] & 7u) == 4u);
  assert((hw.VdecMem[VDEC_MC_CFG_920 / 4u] & 0x01000000u) != 0u);
  assert((hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG) / 4u] & VDEC_IRQ_CFG_EN) != 0u);

  /* Also verify P-slice header parsing (frame_num=1, poc_lsb=2, qp_delta=+2 -> SliceQp=28) */
  MTK_H264_NAL pnal[2];
  assert(MtkH264SplitAnnexB(kPSliceNal, sizeof(kPSliceNal), pnal, 2u) == 1u);
  MTK_H264_SLICE_HDR psl;
  assert(MtkH264ParseSliceHeader(pnal[0].Data, pnal[0].Size, &sps, &pps, &psl));
  assert(psl.Valid && !psl.IsIdr && psl.SliceType == H264_SLICE_P &&
         psl.FrameNum == 1u && psl.PicOrderCnt == 2 && psl.SliceQp == 28 &&
         psl.SliceHeaderBits > 0u);
  /* Verify BsStartBitOffset emits AVC_VLD barrel-shifter shift READ ops + peek */
  fp.BsStartBitOffset = 40u + sl.SliceHeaderBits;
  uint32_t shiftOps = MtkH264BuildVdecBatch(&fp, batch, MTK_VCODEC_MAX_BATCH_OPS);
  assert(shiftOps > opsCount && shiftOps <= MTK_VCODEC_MAX_BATCH_OPS);
  assert(MtkVcodecExecuteRegBatch(&mmio, MTK_VCODEC_ENGINE_VDEC, batch, shiftOps));
  printf("[PASS] TestVdecBatchCompileAndExecute (%u/%u ops, 1280x720 IDR + P-slice + BsShift=%u)\n",
         opsCount, shiftOps, fp.BsStartBitOffset);
}

static void TestVencBatchCompileAndExecute(void) {
  MTK_H264_VENC_FRAME_PARAMS ep;
  memset(&ep, 0, sizeof(ep));
  ep.Width = 1280u; ep.Height = 720u; ep.StrideY = 1280u;
  ep.Qp = 26u; ep.IsIdr = true;
  ep.SrcYPa = 0x84000000u; ep.SrcUvPa = 0x840E1000u;
  ep.RecYPa = 0x84200000u; ep.RecUvPa = 0x842E1000u;
  ep.Mv0Pa  = 0x84400000u; ep.Mv1Pa   = 0x84440000u;
  ep.RcCodePa = 0x84480000u; ep.RcInfoPa = 0x844C0000u;
  ep.BsOutPa = 0x84500000u; ep.BsOutBytes = 0x100000u;

  MTK_VCODEC_REG_OP batch[MTK_VCODEC_MAX_BATCH_OPS];
  uint32_t opsCount = MtkH264BuildVencBatch(&ep, batch, MTK_VCODEC_MAX_BATCH_OPS);
  assert(opsCount >= 25u && opsCount <= MTK_VCODEC_MAX_BATCH_OPS);

  static MOCK_H264_HW hw;
  memset(&hw, 0, sizeof(hw));
  MTK_VCODEC_MMIO_OPS mmio = { &hw, HwR32, HwW32, NULL, NULL };
  assert(MtkVcodecExecuteRegBatch(&mmio, MTK_VCODEC_ENGINE_VENC, batch, opsCount));
  assert(hw.VencSys[VENC_H264_PIC_SIZE_24 / 4u] == ((45u << 16) | 80u));
  assert(hw.VencSys[VENC_H264_BS_PA_64 / 4u] == (0x84500000u >> 4));
  assert(hw.VencSys[VENC_SYS_IRQ_EN_A4 / 4u] == 0x3Fu);
  assert(hw.VencSys[VENC_SYS_CTRL_TRIG / 4u] == 4u);
  /* Verify VENC fixed-QP FRM_QP_20 and FrameNum P-frame support */
  assert(hw.VencSys[VENC_H264_FRM_QP_20 / 4u] == 26u);
  assert(hw.VencSys[VENC_H264_FRM_NUM_14 / 4u] == 0u);
  ep.IsIdr = false; ep.FrameNum = 3u;
  uint32_t pOps = MtkH264BuildVencBatch(&ep, batch, MTK_VCODEC_MAX_BATCH_OPS);
  assert(pOps == opsCount);
  assert(MtkVcodecExecuteRegBatch(&mmio, MTK_VCODEC_ENGINE_VENC, batch, pOps));
  assert(hw.VencSys[VENC_H264_FRM_NUM_14 / 4u] == 3u);
  assert(hw.VencSys[VENC_H264_FRM_ID_18 / 4u] == 6u);
  printf("[PASS] TestVencBatchCompileAndExecute (%u ops, 1280x720 NV12 -> H.264 IDR+P fixed-QP)\n", opsCount);
}

static void TestBSliceBatchAndAvcc(void) {
  uint8_t annexB[128];
  size_t hdrLen = MtkH264WriteBaselineSpsPps(1920u, 1080u, 40u, annexB, sizeof(annexB));
  MTK_H264_NAL nals[4];
  assert(MtkH264SplitAnnexB(annexB, hdrLen, nals, 4u) == 2u);
  MTK_H264_SPS sps;
  MTK_H264_PPS pps;
  assert(MtkH264ParseSps(nals[0].Data, nals[0].Size, &sps));
  assert(MtkH264ParsePps(nals[1].Data, nals[1].Size, &sps, &pps));

  /* Synthetic B-slice header struct to verify L0 + L1 + colocated MV batch compilation */
  MTK_H264_SLICE_HDR bsl;
  memset(&bsl, 0, sizeof(bsl));
  bsl.Valid = true;
  bsl.NalRefIdc = 0u;
  bsl.NalUnitType = H264_NAL_SLICE;
  bsl.SliceType = H264_SLICE_B;
  bsl.FrameNum = 2u;
  bsl.PicOrderCnt = 2;
  bsl.DirectSpatialMvPredFlag = 1u;
  bsl.NumRefIdxL0ActiveMinus1 = 1u;
  bsl.NumRefIdxL1ActiveMinus1 = 0u;
  bsl.SliceHeaderBits = 40u;

  MTK_H264_REF_PIC l0[2] = {
    { 0x82000000u, 0x82200000u, 0x85000000u, 0, 0u, 0u, false },
    { 0x82400000u, 0x82600000u, 0x85080000u, 4, 1u, 1u, false }
  };
  MTK_H264_REF_PIC l1[1] = {
    { 0x82400000u, 0x82600000u, 0x85080000u, 4, 1u, 1u, false }
  };
  MTK_H264_VDEC_FRAME_PARAMS fp;
  memset(&fp, 0, sizeof(fp));
  fp.Sps = &sps; fp.Pps = &pps; fp.Slice = &bsl;
  fp.BsPa = 0x80000000u; fp.BsSize = 0x10000u; fp.BsStartBitOffset = 80u;
  fp.DstYPa = 0x81000000u; fp.DstCPa = 0x81200000u; fp.DstTotalSize = 0x300000u;
  fp.MvBufPa = 0x85100000u; fp.PredBuf0Pa = 0x86000000u; fp.PredBuf1Pa = 0x86080000u;
  fp.RefListL0 = l0; fp.RefListL0Count = 2u;
  fp.RefListL1 = l1; fp.RefListL1Count = 1u;

  MTK_VCODEC_REG_OP batch[MTK_VCODEC_MAX_BATCH_OPS];
  uint32_t opsCount = MtkH264BuildVdecBatch(&fp, batch, MTK_VCODEC_MAX_BATCH_OPS);
  assert(opsCount > 100u && opsCount <= MTK_VCODEC_MAX_BATCH_OPS);

  static MOCK_H264_HW hw;
  memset(&hw, 0, sizeof(hw));
  MTK_VCODEC_MMIO_OPS mmio = { &hw, HwR32, HwW32, NULL, NULL };
  assert(MtkVcodecExecuteRegBatch(&mmio, MTK_VCODEC_ENGINE_VDEC, batch, opsCount));
  assert(hw.VdecMem[VDEC_MC_B_REF_L0_Y_45C / 4u] == 0x82000000u);
  assert(hw.VdecMem[VDEC_MC_B_REF_L1_Y_4DC / 4u] == 0x82400000u);
  assert(hw.VdecMem[VDEC_MC_B_REF_L1_C_C60 / 4u] == 0x82600000u);
  assert(hw.VdecMem[VDEC_AVCMV_B_L1_MV_180 / 4u] == (0x85080000u >> 4));
  assert(hw.VdecMem[(VDEC_AVCMV_B_L1_MV_180 + 4u) / 4u] == ((0x85080000u >> 4) + 4u));

  /* Verify AVCC 4-byte length-prefixed NALU splitting & avcC config parsing */
  uint8_t avccPkt[16] = { 0, 0, 0, 3, 0x65, 0x88, 0x84, 0, 0, 0, 2, 0x06, 0x05 };
  MTK_H264_NAL anals[4];
  assert(MtkH264SplitAvcc(avccPkt, 13u, 4u, anals, 4u) == 2u);
  assert(anals[0].NalUnitType == H264_NAL_IDR_SLICE && anals[0].Size == 3u);
  assert(anals[1].NalUnitType == H264_NAL_SEI && anals[1].Size == 2u);

  uint8_t avccCfg[32];
  size_t spsLen = nals[0].Size, ppsLen = nals[1].Size;
  assert(7u + 2u + spsLen + 1u + 2u + ppsLen <= sizeof(avccCfg));
  size_t p = 0u;
  avccCfg[p++] = 1u; avccCfg[p++] = 66u; avccCfg[p++] = 0u; avccCfg[p++] = 40u; avccCfg[p++] = 0xFFu;
  avccCfg[p++] = 0xE1u; avccCfg[p++] = (uint8_t)(spsLen >> 8); avccCfg[p++] = (uint8_t)spsLen;
  memcpy(avccCfg + p, nals[0].Data, spsLen); p += spsLen;
  avccCfg[p++] = 1u; avccCfg[p++] = (uint8_t)(ppsLen >> 8); avccCfg[p++] = (uint8_t)ppsLen;
  memcpy(avccCfg + p, nals[1].Data, ppsLen); p += ppsLen;
  uint8_t nalLenSz = 0u;
  assert(MtkH264ParseAvccConfig(avccCfg, p, anals, 4u, &nalLenSz) == 2u);
  assert(nalLenSz == 4u && anals[0].NalUnitType == H264_NAL_SPS && anals[1].NalUnitType == H264_NAL_PPS);
  printf("[PASS] TestBSliceBatchAndAvcc (%u/%u ops, B L0+L1+ColMV + AVCC)\n",
         opsCount, MTK_VCODEC_MAX_BATCH_OPS);
}

static void TestMt21Detiler(void) {
  /* Synthetic 32x48 (padded to 32x64 MT21: 2x2 tiles of 16x32 Y and 16x16 UV) */
  const uint32_t w = 32u, h = 48u, cw = 32u, th = 64u;
  uint8_t mt21[32u * 64u * 3u / 2u];
  uint8_t nv12[32u * 48u * 3u / 2u];
  memset(mt21, 0xCC, sizeof(mt21));
  memset(nv12, 0x00, sizeof(nv12));

  /* Encode known coordinates into MT21 Y (16x32) and UV (16x16) tiles */
  for (uint32_t y = 0u; y < h; ++y) {
    for (uint32_t x = 0u; x < w; ++x) {
      uint32_t tx = x >> 4, ty = y >> 5, rx = x & 15u, ry = y & 31u;
      mt21[(ty * 2u + tx) * 512u + ry * 16u + rx] = (uint8_t)((y * 7u + x) & 0xFFu);
    }
  }
  const uint32_t uvOff = cw * th;
  for (uint32_t y = 0u; y < h / 2u; ++y) {
    for (uint32_t x = 0u; x < w; ++x) {
      uint32_t tx = x >> 4, ty = y >> 4, rx = x & 15u, ry = y & 15u;
      mt21[uvOff + (ty * 2u + tx) * 256u + ry * 16u + rx] = (uint8_t)((0x80u + y * 5u + x) & 0xFFu);
    }
  }

  assert(MtkH264DetileMt21ToNv12(mt21, cw, th, nv12, w, h, w));
  for (uint32_t y = 0u; y < h; ++y) {
    for (uint32_t x = 0u; x < w; ++x) {
      assert(nv12[y * w + x] == (uint8_t)((y * 7u + x) & 0xFFu));
    }
  }
  for (uint32_t y = 0u; y < h / 2u; ++y) {
    for (uint32_t x = 0u; x < w; ++x) {
      assert(nv12[w * h + y * w + x] == (uint8_t)((0x80u + y * 5u + x) & 0xFFu));
    }
  }
  printf("[PASS] TestMt21Detiler (32x48 from 32x64 MT21 16x32 Y + 16x16 UV -> linear NV12)\n");
}

int main(void) {
  TestSpsPpsRoundtripAndSliceParse();
  TestVdecBatchCompileAndExecute();
  TestVencBatchCompileAndExecute();
  TestBSliceBatchAndAvcc();
  TestMt21Detiler();
  printf("ALL_MTK_H264_CORE_TESTS_PASSED\n");
  return 0;
}
