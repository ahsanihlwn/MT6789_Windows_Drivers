/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 H.264 VDEC & VENC Hardware Register Batch Compilers.
 */
#include "MtkH264Prog.h"
#include "MtkH264VdecRegs.h"

static bool EmitW(MTK_VCODEC_REG_OP *b, uint32_t *n, uint32_t cap, uint32_t off, uint32_t val) {
  if (*n >= cap) return false;
  b[*n].Offset = off;
  b[*n].Value  = val;
  b[*n].Mask   = 0u;
  b[*n].Op     = MTK_VCODEC_REG_OP_WRITE;
  (*n)++;
  return true;
}

static bool EmitR(MTK_VCODEC_REG_OP *b, uint32_t *n, uint32_t cap, uint32_t off) {
  if (*n >= cap) return false;
  b[*n].Offset = off;
  b[*n].Value  = 0u;
  b[*n].Mask   = 0u;
  b[*n].Op     = MTK_VCODEC_REG_OP_READ;
  (*n)++;
  return true;
}

static bool EmitRmw(MTK_VCODEC_REG_OP *b, uint32_t *n, uint32_t cap,
                    uint32_t off, uint32_t mask, uint32_t val) {
  if (*n >= cap) return false;
  b[*n].Offset = off;
  b[*n].Value  = val;
  b[*n].Mask   = mask;
  b[*n].Op     = MTK_VCODEC_REG_OP_RMW;
  (*n)++;
  return true;
}

static bool EmitPoll(MTK_VCODEC_REG_OP *b, uint32_t *n, uint32_t cap,
                     uint32_t off, uint32_t mask, uint32_t expect) {
  if (*n >= cap) return false;
  b[*n].Offset = off;
  b[*n].Value  = expect;
  b[*n].Mask   = mask;
  b[*n].Op     = MTK_VCODEC_REG_OP_POLL;
  (*n)++;
  return true;
}

uint32_t MtkH264BuildVdecBatch(const MTK_H264_VDEC_FRAME_PARAMS *P,
                               MTK_VCODEC_REG_OP *OutBatch, uint32_t MaxOps) {
  if (!P || !P->Sps || !P->Sps->Valid || !P->Pps || !P->Pps->Valid ||
      !P->Slice || !P->Slice->Valid || !OutBatch || MaxOps < 96u) {
    return 0u;
  }
  if (!P->Sps->FrameMbsOnlyFlag || P->Sps->ChromaFormatIdc != 1u ||
      P->Sps->BitDepthLumaMinus8 != 0u || P->Sps->BitDepthChromaMinus8 != 0u) {
    return 0u; /* Strictly progressive 8-bit 4:2:0 NV12 */
  }
  /* Enforce hardware DMA alignment contracts */
  if ((P->BsPa & 0xFu) != 0u || P->BsPa == 0u || P->BsSize < 64u ||
      P->BsStartBitOffset > 512u ||
      (P->DstYPa & 0x1FFu) != 0u || P->DstYPa == 0u ||
      (P->DstCPa & 0xFFu) != 0u || P->DstCPa <= P->DstYPa ||
      (P->MvBufPa & 0xFu) != 0u || P->MvBufPa == 0u ||
      (P->PredBuf0Pa & 0xFu) != 0u || P->PredBuf0Pa == 0u) {
    return 0u;
  }

  const MTK_H264_SPS *sps = P->Sps;
  const MTK_H264_PPS *pps = P->Pps;
  const MTK_H264_SLICE_HDR *sl = P->Slice;
  const uint32_t mbW = sps->PicWidthInMbsMinus1 + 1u;
  const uint32_t mbH = sps->PicHeightInMapUnitsMinus1 + 1u;
  const uint32_t codedW = mbW * 16u;
  const uint32_t codedH = mbH * 16u;
  const uint32_t yPlaneBytes = P->DstCPa - P->DstYPa;
  if (yPlaneBytes < codedW * codedH || P->DstTotalSize < yPlaneBytes + (yPlaneBytes / 2u)) {
    return 0u;
  }

  uint32_t n = 0u;

  /* 1. Barrel Shift Ring & Codec Mode Setup (H264_HAL_InitH264BarrelShift @ 0x86130)
   *    CRITICAL: Sets VLD ring bounds (B4/B8), ring enable (EC BIT28), MC H.264 mode (MC+24=6)
   *    so VLD DMA never wraps to PA 0x00000000! */
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_DMA_CFG_C0, 0x00040000u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CTRL_84, 0x6600E007u)) return 0u;
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_VLDTOP_ENABLE_54, 1u, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_CODEC_SEL_24, 6u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_RING_START_B4, P->BsPa >> 6)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_RING_END_B8, (P->BsPa + P->BsSize) >> 6)) return 0u;
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_VLD_RING_EN_EC, 0x10000000u, 0x10000000u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_DST_Y_28, P->DstYPa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_BARL_MODE_28C, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_BARL_MODE_28C, 0u)) return 0u;

  /* 1a. Barrel Shifter Init (H264_HAL_InitH264BarrelShifter @ 0x85be0) */
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_VLD_BS_END_110, 1u, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_BS_START, P->BsPa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_BS_START, P->BsPa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_BS_END_110, P->BsPa + P->BsSize)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_BARL_MODE_28C, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_BARL_RST_108, 0x100u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_BARL_RST_108, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_BS_CTRL_CC, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_FETCH_CTRL, 0x00100000u)) return 0u;
  if (!EmitPoll(OutBatch, &n, MaxOps, VDEC_VLD_FETCH_OK_E8, 1u, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLD_FETCH_CTRL, 0x00800000u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_BARL_MODE_28C, 0u)) return 0u;

  /* 1b. Advance VDEC_AVC_VLD barrel shifter past start code + NAL hdr + slice_header()
   *     so hardware decodes slice_data() directly (ReadAVCVLD(nbits*4) shifts nbits). */
  if (P->BsStartBitOffset > 0u) {
    uint32_t remBits = P->BsStartBitOffset;
    while (remBits >= 8u) {
      if (!EmitR(OutBatch, &n, MaxOps, VDEC_OFF_AVC_VLD + 0x0020u)) return 0u;
      remBits -= 8u;
    }
    if (remBits > 0u) {
      if (!EmitR(OutBatch, &n, MaxOps, VDEC_OFF_AVC_VLD + (remBits * 4u))) return 0u;
    }
    /* Peek next 32 bits (offset +0x00) matching H264_HAL_InitH264BarrelShifter @ 0x85d80 */
    if (!EmitR(OutBatch, &n, MaxOps, VDEC_OFF_AVC_VLD + 0x0000u)) return 0u;
  }

  /* 2. SPS Registers (H264_HAL_SetSPSAVLD @ 0x8477c) */
  uint32_t spsReg =
      ((uint32_t)(sps->ChromaFormatIdc & 3u) << 0) |
      ((uint32_t)(sps->Log2MaxFrameNumMinus4 & 0xFu) << 2) |
      ((uint32_t)(sps->PicOrderCntType & 3u) << 6) |
      ((uint32_t)(sps->Log2MaxPicOrderCntLsbMinus4 & 0xFu) << 8) |
      ((uint32_t)(sps->DeltaPicOrderAlwaysZeroFlag & 1u) << 12) |
      ((uint32_t)(sps->MaxNumRefFrames & 0x1Fu) << 13) |
      ((uint32_t)(sps->FrameMbsOnlyFlag & 1u) << 18) |
      ((uint32_t)(sps->MbAdaptiveFrameFieldFlag & 1u) << 19) |
      ((uint32_t)(sps->Direct8x8InferenceFlag & 1u) << 20) |
      0x00200000u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_SPS_88, spsReg)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_PIC_MB_68,
             (sps->PicWidthInMbsMinus1 & 0xFFFFu) |
             ((sps->PicHeightInMapUnitsMinus1 & 0xFFFFu) << 16))) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_BITDEPTH_100,
             (uint32_t)(sps->BitDepthLumaMinus8 & 0xFu) |
             ((uint32_t)(sps->BitDepthChromaMinus8 & 0xFu) << 4))) return 0u;

  /* 3. PPS Registers (H264_HAL_SetPPSAVLD @ 0x84990 & parsePPS @ 0x8c96e):
   *    [pps+0x584] is signed 6-bit pic_init_qp_minus26 (NOT 26 + minus26!).
   *    If WeightedPredFlag is set in PPS but slice uses all-default weights (weight=1, offset=0),
   *    clear bit 2 to avoid reading empty HW pred_weight SRAM (bit-exact per H.264 8.4.2.3.2). */
  uint32_t initQpM26 = (uint32_t)pps->PicInitQpMinus26 & 0x3Fu;
  uint32_t effWp = (pps->WeightedPredFlag && sl->HasExplicitWeights) ? 1u : 0u;
  uint32_t effWb = (pps->WeightedBipredIdc == 1u && !sl->HasExplicitWeights)
                     ? 0u : (uint32_t)(pps->WeightedBipredIdc & 3u);
  uint32_t pps0 =
      ((uint32_t)(pps->EntropyCodingModeFlag & 1u) << 0) |
      ((uint32_t)(pps->BottomFieldPicOrderInFramePresentFlag & 1u) << 1) |
      (effWp << 2) |
      (effWb << 3) |
      (initQpM26 << 5) |
      (((uint32_t)pps->ChromaQpIndexOffset & 0x1Fu) << 11) |
      ((uint32_t)(pps->DeblockingFilterControlPresentFlag & 1u) << 16) |
      ((uint32_t)(pps->ConstrainedIntraPredFlag & 1u) << 17) |
      ((uint32_t)(pps->Transform8x8ModeFlag & 1u) << 18) |
      (((uint32_t)pps->SecondChromaQpIndexOffset & 0x1Fu) << 19);
  uint32_t pps1 =
      ((uint32_t)(pps->NumRefIdxL0DefaultActiveMinus1 & 0x1Fu) << 0) |
      ((uint32_t)(pps->NumRefIdxL1DefaultActiveMinus1 & 0x1Fu) << 5);
  for (uint32_t i = 0u; i < 8u; ++i) {
    if (pps->ScalingListPresent[i]) pps1 |= (1u << (10u + i));
  }
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_PPS0_90, pps0)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_PPS1_94, pps1)) return 0u;

  /* 4. Slice Header & POC (H264_HAL_SetSHDRAVLD1 @ 0x84af8 & H264_HAL_SetPOC @ 0x846ec) */
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_AVCVLD_FIRST_MB_8C,
               0x0001FFFFu, sl->FirstMbInSlice & 0x1FFFu)) return 0u;
  uint32_t shdr =
      ((uint32_t)(sl->SliceType & 0xFu) << 13) |
      ((uint32_t)(sl->FieldPicFlag & 1u) << 17) |
      ((uint32_t)(sl->BottomFieldFlag & 1u) << 18) |
      ((uint32_t)(sl->DirectSpatialMvPredFlag & 1u) << 19) |
      ((uint32_t)(sl->NumRefIdxL0ActiveMinus1 & 0x1Fu) << 20) |
      ((uint32_t)(sl->NumRefIdxL1ActiveMinus1 & 0x1Fu) << 25);
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_AVCVLD_SHDR_98, 0xFFFFE000u, shdr)) return 0u;

  uint32_t poc18 = (uint32_t)sl->PicOrderCnt & 0x3FFFFu;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_CUR_POC_200, poc18)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_TOP_POC_204, poc18)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_BOT_POC_208, poc18)) return 0u;

  /* 5. Reference Picture List Init & L0/L1 Setup:
   *    - P/I slices: H264_HAL_InitPRefList (0x83138) + H264_HAL_SetPRefPicListReg (0x832f4)
   *    - B slices  : H264_HAL_InitBRefList (0x85a90) + H264_HAL_SetBRefPicListReg (0x83dbc)
   *      Writes MC+0x45C/0xBE0 (B L0 Y/C), MC+0x4DC/0xC60 (B L1 Y/C), AVCVLD+0x128/0x1A8,
   *      AVCMV+0x80/0x100 (L0/L1 POCs) and AVCMV+0x180 (L1 colocated MV buffer PA >> 4). */
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_REF_FIELD_564, 0u)) return 0u;
  if (sl->SliceType == H264_SLICE_B) {
    if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_B_REF_FIELD0_568, 0u)) return 0u;
    if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_B_REF_FIELD1_56C, 0u)) return 0u;
  }
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_REFLIST_RST, 1u)) return 0u;
  if (!EmitPoll(OutBatch, &n, MaxOps, VDEC_AVCVLD_REFLIST_RST, 1u, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_MAX_FN_A0,
             1u << ((uint32_t)sps->Log2MaxFrameNumMinus4 + 4u))) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CUR_FN_A4, sl->FrameNum)) return 0u;

  uint32_t refCount0 = (P->RefListL0 && P->RefListL0Count > 0u) ? P->RefListL0Count : 0u;
  if (refCount0 > 16u) refCount0 = 16u;
  const uint32_t fbY0 = (refCount0 > 0u) ? P->RefListL0[0].RefYPa : P->DstYPa;
  const uint32_t fbC0 = (refCount0 > 0u) ? P->RefListL0[0].RefCPa : P->DstCPa;

  if (sl->SliceType == H264_SLICE_B) {
    uint32_t refCount1 = (P->RefListL1 && P->RefListL1Count > 0u) ? P->RefListL1Count : 0u;
    if (refCount1 > 16u) refCount1 = 16u;
    const uint32_t fbY1 = (refCount1 > 0u) ? P->RefListL1[0].RefYPa : fbY0;
    const uint32_t fbC1 = (refCount1 > 0u) ? P->RefListL1[0].RefCPa : fbC0;
    /* Cap active list entries so full batch always fits safely inside MTK_VCODEC_MAX_BATCH_OPS (256) */
    uint32_t l0Active = (refCount0 > 8u) ? 8u : refCount0;
    uint32_t l1Active = (refCount1 > 8u) ? 8u : refCount1;
    uint32_t prefill = 16u;
    if (l0Active + l1Active > 12u) prefill = 12u;
    for (uint32_t idx = 0u; idx < prefill; ++idx) {
      const uint32_t y0 = (idx < refCount0) ? P->RefListL0[idx].RefYPa : fbY0;
      const uint32_t c0 = (idx < refCount0) ? P->RefListL0[idx].RefCPa : fbC0;
      const uint32_t y1 = (idx < refCount1) ? P->RefListL1[idx].RefYPa : fbY1;
      const uint32_t c1 = (idx < refCount1) ? P->RefListL1[idx].RefCPa : fbC1;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_B_REF_L0_Y_45C + idx * 4u, y0)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_B_REF_L0_C_BE0 + idx * 4u, c0)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_B_REF_L1_Y_4DC + idx * 4u, y1)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_B_REF_L1_C_C60 + idx * 4u, c1)) return 0u;
    }
    for (uint32_t idx = 0u; idx < l0Active; ++idx) {
      const MTK_H264_REF_PIC *r = &P->RefListL0[idx];
      uint32_t picNumReg = (r->PicNum & 0x7FFFFu) | (r->IsLongTerm ? 0x80000u : 0u);
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_B_REF_L0_128 + idx * 4u, picNumReg)) return 0u;
      uint32_t mvTop = ((uint32_t)r->Poc & 0x3FFFFu) |
                       ((r->IsLongTerm ? 1u : 0u) << 20) |
                       0x00200000u |
                       ((uint32_t)(r->DpbSlot & 0x1Fu) << 23);
      uint32_t mvBot = mvTop | 0x00400000u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_B_L0_POC_80 + idx * 8u, mvTop)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_B_L0_POC_80 + idx * 8u + 4u, mvBot)) return 0u;
    }
    for (uint32_t idx = 0u; idx < l1Active; ++idx) {
      const MTK_H264_REF_PIC *r = &P->RefListL1[idx];
      uint32_t picNumReg = (r->PicNum & 0x7FFFFu) | (r->IsLongTerm ? 0x80000u : 0u);
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_B_REF_L1_1A8 + idx * 4u, picNumReg)) return 0u;
      uint32_t mvTop = ((uint32_t)r->Poc & 0x3FFFFu) |
                       ((r->IsLongTerm ? 1u : 0u) << 20) |
                       0x00200000u |
                       ((uint32_t)(r->DpbSlot & 0x1Fu) << 23);
      uint32_t mvBot = mvTop | 0x00400000u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_B_L1_POC_100 + idx * 8u, mvTop)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_B_L1_POC_100 + idx * 8u + 4u, mvBot)) return 0u;
      uint32_t colMv = ((r->MvBufPa != 0u) ? r->MvBufPa : P->MvBufPa) >> 4;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_B_L1_MV_180 + idx * 8u, colMv)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_B_L1_MV_180 + idx * 8u + 4u, colMv + 4u)) return 0u;
    }
  } else {
    for (uint32_t idx = 0u; idx < 32u; ++idx) {
      const uint32_t yPa = (idx < refCount0) ? P->RefListL0[idx].RefYPa : fbY0;
      const uint32_t cPa = (idx < refCount0) ? P->RefListL0[idx].RefCPa : fbC0;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_REF_Y_BASE_3DC + idx * 4u, yPa)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_REF_C_BASE_B60 + idx * 4u, cPa)) return 0u;
    }
    for (uint32_t idx = 0u; idx < refCount0; ++idx) {
      const MTK_H264_REF_PIC *r = &P->RefListL0[idx];
      uint32_t picNumReg = (r->PicNum & 0x7FFFFu) | (r->IsLongTerm ? 0x80000u : 0u);
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_REF_L0_A8 + idx * 4u, picNumReg)) return 0u;
      /* Progressive frame: top_poc == bot_poc -> BIT21 (0x200000) set per 0x83578 */
      uint32_t mvTop = ((uint32_t)r->Poc & 0x3FFFFu) |
                       ((r->IsLongTerm ? 1u : 0u) << 20) |
                       0x00200000u |
                       ((uint32_t)(r->DpbSlot & 0x1Fu) << 23);
      uint32_t mvBot = mvTop | 0x00400000u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_REF_POC_BASE + idx * 8u, mvTop)) return 0u;
      if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_REF_POC_BASE + idx * 8u + 4u, mvBot)) return 0u;
    }
  }

  /* 6. MC / VLD_TOP / AVC_VLD / MISC Decode Setup (H264_HAL_DecStart @ 0x84cc8) */
  /* Vdec_Drv_H264_open @ 0x7f850 sets [ctx+0x7] = 4 (MT21 16x32 progressive mode);
   * H264_HAL_DecStart writes [ctx+0x7] to BOTH MC+0x90 (@ 0x84da0) and MC+0x768[2:0] (@ 0x852f6).
   * Leaving 0 caused MC ref reads to interpret 16x32 tiles as even/odd field-split! */
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_FIELD_MODE_90, 4u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_CFG_58, 0xFFFFFFFFu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_PIC_W_208, codedW)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_PIC_H_20C, codedH)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_OFF_MISC + VDEC_MISC_CFG_04, 0x10u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_PIC_DIM_70, codedW | (codedH << 16))) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_ERR_MASK_280, 0x7FFFBCB7u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_ERR_MASK_26C, 0x7FFFBCB7u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_DEC_EN_220, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_DST_Y_224, P->DstYPa >> 9)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_DST_C_228, P->DstCPa >> 8)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_CFG_250, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_CFG_238, 3u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_MB_W_M1_260, mbW - 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_MB_H_M1_264, mbH - 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_STRIDE_MB_22C, mbW)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_WR_END_850, (P->DstYPa + P->DstTotalSize) >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_WR_START_854, P->DstYPa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_WR_CHK_EN_858, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_CFG_5E4, 0x00021000u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_DST_Y_RAW_560, P->DstYPa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_C_OFFSET_55C, yPlaneBytes)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_PITCH_MB_980, mbW)) return 0u;

  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CFG_2C8, 0xF900A03Bu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CFG_2D0, 0x08009101u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CFG_2B4, 0xFFFFFFFFu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CFG_2B8, 0xFFFFFFFFu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCMV_MV_BUF_20C, P->MvBufPa >> 4)) return 0u;

  /* H264_HAL_DecStart @ 0x85248..0x85282 & parseSliceHeader @ 0x8e388..0x8e3a4:
   *   [6:0]   = signed 7-bit slice_qp_delta (HW computes 26 + pic_init_qp_minus26 + slice_qp_delta)
   *   [8:7]   = disable_deblocking_filter_idc
   *   [12:9]  = slice_alpha_c0_offset_div2
   *   [16:13] = slice_beta_offset_div2
   *   [19]    = (nal_ref_idc != 0)
   *   [21:20] = cabac_init_idc */
  uint32_t sliceQpReg =
      ((uint32_t)sl->SliceQpDelta & 0x7Fu) |
      ((uint32_t)(sl->DisableDeblockingFilterIdc & 3u) << 7) |
      (((uint32_t)sl->SliceAlphaC0OffsetDiv2 & 0xFu) << 9) |
      (((uint32_t)sl->SliceBetaOffsetDiv2 & 0xFu) << 13) |
      ((sl->NalRefIdc != 0u ? 1u : 0u) << 19) |
      ((uint32_t)(sl->CabacInitIdc & 3u) << 20);
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_SLICE_QP_9C, sliceQpReg)) return 0u;

  if (pps->EntropyCodingModeFlag != 0u) {
    if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CABAC_INIT, 1u)) return 0u;
    /* H264_HAL_DecStart @ 0x852a6: ldrb [sp,#0x27]; lsls #30; bmi -> polls BIT 25 == 0 */
    if (!EmitPoll(OutBatch, &n, MaxOps, VDEC_AVCVLD_CABAC_BUSY, 0x02000000u, 0u)) return 0u;
  }

  /* Exact authentic H264_HAL_DecStart @ 0x852cc..0x85306:
   *   MC+0x90 = 4, MC+0x920 |= BIT24, MC+0x768[2:0] = 4, MISC+0xCC = 0x51E30182 (from reset). */
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_MC_CFG_920, 0x01000000u, 0x01000000u)) return 0u;
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_MC_CFG_768, 0x00000007u, 4u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_TOT_MB_6C, mbW * mbH)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_VLDTOP_CFG_50, 0xFFFFFFFFu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_PRED_BUF0_A20, P->PredBuf0Pa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MC_PRED_BUF1_A24, P->PredBuf1Pa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CFG_2D0, 0x08001201u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CFG_2D4, 0x00204008u)) return 0u;
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_VLDTOP_CFG_9C, 0x00001FFFu, 0x00000800u)) return 0u;

  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_MISC_GUARD_EN_28, 1u, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MISC_DST_START_3C, P->DstYPa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MISC_DST_END_40, P->DstYPa + P->DstTotalSize)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MISC_BS_START_54, P->BsPa)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_MISC_BS_END_58, P->BsPa + P->BsSize)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_CTRL_84, 0x6600E007u)) return 0u;

  /* Enable VDEC IRQ (VDEC_MISC+0xA4 BIT0) and KICK HARDWARE DECODE! */
  if (!EmitRmw(OutBatch, &n, MaxOps, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG,
               VDEC_IRQ_CFG_EN, VDEC_IRQ_CFG_EN)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VDEC_AVCVLD_DEC_START, 1u)) return 0u;

  return n;
}

uint32_t MtkH264BuildVencBatch(const MTK_H264_VENC_FRAME_PARAMS *P,
                               MTK_VCODEC_REG_OP *OutBatch, uint32_t MaxOps) {
  if (!P || !OutBatch || MaxOps < 32u) return 0u;
  if (P->Width < 16u || P->Width > 1920u || P->Height < 16u || P->Height > 1088u ||
      (P->Width & 1u) != 0u || (P->Height & 1u) != 0u || P->StrideY < P->Width ||
      P->Qp < 1u || P->Qp > 51u || P->BsOutBytes < 4096u) {
    return 0u;
  }
  if ((P->SrcYPa & 0xFu) != 0u || P->SrcYPa == 0u ||
      (P->SrcUvPa & 0xFu) != 0u || P->SrcUvPa == 0u ||
      (P->RecYPa & 0xFu) != 0u || P->RecYPa == 0u ||
      (P->RecUvPa & 0xFu) != 0u || P->RecUvPa == 0u ||
      (P->BsOutPa & 0xFu) != 0u || P->BsOutPa == 0u) {
    return 0u;
  }

  const uint32_t mbW = (P->Width + 15u) >> 4;
  const uint32_t mbH = (P->Height + 15u) >> 4;
  const uint32_t pitchMb = (P->StrideY + 15u) >> 4;
  const uint32_t padW = ((P->StrideY - P->Width) & 0x1Fu);
  const uint32_t padH = (((mbH * 16u) - P->Height) & 0x1Fu);

  uint32_t n = 0u;

  /* 1. Seq-level MMR (H264_SetHWModeSel @ 0xb37e8 + H264_SetEncParam_Basic @ 0xadb10
   *    + H264_ThroughputSetting @ 0xb2100 + H264_SeqLvlMMRSetting_EncInfo @ 0xb2464):
   *    Exact stock MT6789 defaults: [0x1b0..0x1b8]={22,23,24}, [0x1d4..0x1f0]={1,1,1,0/1},
   *    ME search range [0x1f4..0x200]={80,48,48,32}, [0x204..0x228]={0,4,0,2,1,1,1,1,1,0}. */
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_HW_MODE_SEL_00, 0x0200BF60u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_ENC_INFO0_04, 0x58000000u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_ENC_INFO1_08, 0x626E5FAFu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_ENC_INFO2_0C, 0x102F8000u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_PIC_SIZE_24, (mbH << 16) | mbW)) return 0u;
  /* fmt=4 (NV12) at bits [31:29] */
  uint32_t strideFmt = padH | (padW << 5) | (pitchMb << 11) | (pitchMb << 20) | (4u << 29);
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_STRIDE_FMT_28, strideFmt)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_TOT_MB_2C, mbW * mbH)) return 0u;
  /* Baseline profile (0 << 29), level 40 (40 << 22), deblocking enabled */
  uint32_t seqCfg30 = (40u << 22);
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_SEQ_CFG_30, seqCfg30)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_RC_CFG_48, 0u)) return 0u; /* Fixed QP mode (RC OFF) */
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_RC_CFG_4C, 30u << 16)) return 0u; /* 30 fps */
  uint32_t qpPacked = ((uint32_t)P->Qp) | ((uint32_t)P->Qp << 8) |
                      ((uint32_t)P->Qp << 16) | ((uint32_t)P->Qp << 24);
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_QP_CFG_50, qpPacked)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_CFG_11C8, 6u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_MODE_CFG_54, 0x00000808u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_CFG_12C, 0x00000200u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_CFG_1204, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_AFBC_1268, 0u)) return 0u; /* Linear NV12 */

  /* 2. Frame-level MMR (H264_FrmLvlMMRSetting @ 0xb2c38 & +0x10c @ 0xb2d44 -> reg 0x10,
   *    EncInfoOthers @ 0xb2b9c -> regs 0x14=frame_num, 0x18=poc, 0x1C=info, 0x20=fixed QP) */
  uint32_t fn = P->IsIdr ? 0u : P->FrameNum;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_ENC_CTRL_10,
             P->IsIdr ? 0x0312B406u : 0x03128400u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_FRM_NUM_14, fn)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_FRM_ID_18, fn * 2u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_FRM_INFO_1C, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_FRM_QP_20, (uint32_t)P->Qp)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_GOP_CFG_16C, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_FRM_CFG_124, 0u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_FRM_CFG_128, P->IsIdr ? 0u : (1u << 20))) return 0u;

  /* 3. Buffers & MV/RC pointers (SetBufs @ 0xb3078, SetMV @ 0xb32c4, SetRC @ 0xb2fdc) */
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_BS_SZ_68, P->BsOutBytes >> 7)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_BS_PA_64, P->BsOutPa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_SRC_Y_6C, P->SrcYPa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_SRC_UV_70, P->SrcUvPa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_SRC_V_94, 0u)) return 0u;

  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_REF_Y_74, (P->RefYPa ? P->RefYPa : P->RecYPa) >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_REF_UV_78, (P->RefUvPa ? P->RefUvPa : P->RecUvPa) >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_REC_Y_7C, P->RecYPa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_REC_UV_80, P->RecUvPa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_MV0_84, P->Mv0Pa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_MV1_88, P->Mv1Pa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_RC_CODE_8C, P->RcCodePa >> 4)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_H264_RC_INFO_90, P->RcInfoPa >> 4)) return 0u;

  /* 4. Enable VENC IRQ & KICK HARDWARE ENCODE (H264_EncodeFrameEnc_TriggerHW @ 0xb36b8..0xb36f0) */
  if (!EmitW(OutBatch, &n, MaxOps, VENC_SYS_IRQ_EN_A4, 0x3Fu)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_SYS_TRIG_EC, 1u)) return 0u;
  if (!EmitW(OutBatch, &n, MaxOps, VENC_SYS_CTRL_TRIG, 4u)) return 0u;

  return n;
}

/* Portable 128-bit unaligned vector copy -> single ARM64 NEON ldr q0 / str q0! */
typedef uint8_t mtk_u8x16_u __attribute__((vector_size(16), aligned(1)));

static inline void Copy16Fast(uint8_t *dst, const uint8_t *src) {
  *(mtk_u8x16_u *)dst = *(const mtk_u8x16_u *)src;
}

bool MtkH264DetileMt21ToNv12(const uint8_t *Mt21Src, uint32_t CodedWidth, uint32_t TileHeight,
                             uint8_t *Nv12Dst, uint32_t Width, uint32_t Height,
                             uint32_t OutStride) {
  if (!Mt21Src || !Nv12Dst || Width < 2u || Height < 2u || (Height & 1u) != 0u ||
      (CodedWidth & 15u) != 0u || (TileHeight & 31u) != 0u ||
      CodedWidth < Width || TileHeight < Height || OutStride < Width) {
    return false;
  }

  const uint32_t tilesX = CodedWidth >> 4;
  const uint32_t tilesY = TileHeight >> 5;
  const uint32_t yTilePlaneBytes = CodedWidth * TileHeight;
  const uint8_t *srcY = Mt21Src;
  const uint8_t *srcUv = Mt21Src + yTilePlaneBytes;
  uint8_t *dstY = Nv12Dst;
  uint8_t *dstUv = Nv12Dst + (size_t)OutStride * Height;
  const size_t st = (size_t)OutStride;

  /* 1. Detile Y plane: 16x32 pixel blocks (512 B/tile) -> linear raster (128-bit SIMD!) */
  for (uint32_t ty = 0u; ty < tilesY; ++ty) {
    const uint32_t yBase = ty << 5;
    if (yBase >= Height) break;
    const uint32_t rows = (Height - yBase < 32u) ? (Height - yBase) : 32u;
    const uint8_t *tileRow = srcY + (size_t)(ty * tilesX) * 512u;
    uint8_t *outRowBase = dstY + (size_t)yBase * st;
    for (uint32_t tx = 0u; tx < tilesX; ++tx) {
      const uint32_t xBase = tx << 4;
      if (xBase >= Width) break;
      const uint32_t cols = (Width - xBase < 16u) ? (Width - xBase) : 16u;
      const uint8_t *tile = tileRow + (size_t)tx * 512u;
      uint8_t *out = outRowBase + xBase;
      if (cols == 16u) {
        uint32_t r = 0u;
        for (; r + 4u <= rows; r += 4u) {
          Copy16Fast(out, tile);
          Copy16Fast(out + st, tile + 16u);
          Copy16Fast(out + st * 2u, tile + 32u);
          Copy16Fast(out + st * 3u, tile + 48u);
          out += st * 4u;
          tile += 64u;
        }
        for (; r < rows; ++r) {
          Copy16Fast(out, tile);
          out += st;
          tile += 16u;
        }
      } else {
        for (uint32_t r = 0u; r < rows; ++r) {
          const uint8_t *s = tile + (r << 4);
          uint8_t *d = out + (size_t)r * st;
          for (uint32_t c = 0u; c < cols; ++c) d[c] = s[c];
        }
      }
    }
  }

  /* 2. Detile UV plane: 16x16 interleaved U,V blocks (256 B/tile) -> linear raster */
  const uint32_t uvHeight = Height >> 1;
  for (uint32_t ty = 0u; ty < tilesY; ++ty) {
    const uint32_t yBase = ty << 4;
    if (yBase >= uvHeight) break;
    const uint32_t rows = (uvHeight - yBase < 16u) ? (uvHeight - yBase) : 16u;
    const uint8_t *tileRow = srcUv + (size_t)(ty * tilesX) * 256u;
    uint8_t *outRowBase = dstUv + (size_t)yBase * st;
    for (uint32_t tx = 0u; tx < tilesX; ++tx) {
      const uint32_t xBase = tx << 4;
      if (xBase >= Width) break;
      const uint32_t cols = (Width - xBase < 16u) ? (Width - xBase) : 16u;
      const uint8_t *tile = tileRow + (size_t)tx * 256u;
      uint8_t *out = outRowBase + xBase;
      if (cols == 16u) {
        uint32_t r = 0u;
        for (; r + 4u <= rows; r += 4u) {
          Copy16Fast(out, tile);
          Copy16Fast(out + st, tile + 16u);
          Copy16Fast(out + st * 2u, tile + 32u);
          Copy16Fast(out + st * 3u, tile + 48u);
          out += st * 4u;
          tile += 64u;
        }
        for (; r < rows; ++r) {
          Copy16Fast(out, tile);
          out += st;
          tile += 16u;
        }
      } else {
        for (uint32_t r = 0u; r < rows; ++r) {
          const uint8_t *s = tile + (r << 4);
          uint8_t *d = out + (size_t)r * st;
          for (uint32_t c = 0u; c < cols; ++c) d[c] = s[c];
        }
      }
    }
  }
  return true;
}
