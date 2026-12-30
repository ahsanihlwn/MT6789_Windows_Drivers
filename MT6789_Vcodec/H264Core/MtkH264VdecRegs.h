/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 H.264 VDEC & VENC Hardware Register Map.
 * 100% derived from Thumb-2 disassembly of stock MT6789 vendor/lib/mt6789/libvcodecdrv_v3a.so:
 *   - H264_HAL_SetSPSAVLD (0x8477c), H264_HAL_SetPPSAVLD (0x84990),
 *     H264_HAL_SetSHDRAVLD1 (0x84af8), H264_HAL_SetPOC (0x846ec),
 *     H264_HAL_InitH264BarrelShifter (0x85be0), bVDecWaitVldFetchOk (0x85b50),
 *     H264_HAL_SetPRefPicListReg (0x832f4), H264_HAL_DecStart (0x84cc8)
 *   - H264_SeqLvlMMRSetting (0xb2604), H264_FrmLvlMMRSetting (0xb2c38),
 *     H264_EncodeFrameEnc_SetBufs (0xb3078), H264_EncodeFrameEnc_SetRC (0xb2fdc),
 *     H264_EncodeFrameEnc_SetMV (0xb32c4), H264_EncodeFrameEnc_TriggerHW (0xb3670)
 */
#ifndef MTK_H264_VDEC_REGS_H_
#define MTK_H264_VDEC_REGS_H_

#include "../VcodecCore/MtkVcodecRegs.h"

/* ---- VDEC_VLD (VDEC_OFF_VLD = 0x20000) ---- */
#define VDEC_VLD_FETCH_CTRL       (VDEC_OFF_VLD + 0x008Cu) /* 0x00100000 fetch, 0x00800000 start */
#define VDEC_VLD_BS_START         (VDEC_OFF_VLD + 0x00B0u) /* Bitstream read pointer PA */
#define VDEC_VLD_RING_START_B4    (VDEC_OFF_VLD + 0x00B4u) /* Ring buffer start PA >> 6 */
#define VDEC_VLD_RING_END_B8      (VDEC_OFF_VLD + 0x00B8u) /* Ring buffer end PA >> 6 */
#define VDEC_VLD_DMA_CFG_C0       (VDEC_OFF_VLD + 0x00C0u) /* 0x00040000 (InitH264BarrelShift) */
#define VDEC_VLD_BS_CTRL_CC       (VDEC_OFF_VLD + 0x00CCu) /* 0 */
#define VDEC_VLD_FETCH_OK_E8      (VDEC_OFF_VLD + 0x00E8u) /* BIT0 == 1 -> fetch ready */
#define VDEC_VLD_RING_EN_EC       (VDEC_OFF_VLD + 0x00ECu) /* RMW |= 0x10000000 ring mode */
#define VDEC_VLD_BARL_RST_108     (VDEC_OFF_VLD + 0x0108u) /* 0x100 -> 0x0 FIFO reset */
#define VDEC_VLD_BS_END_110       (VDEC_OFF_VLD + 0x0110u) /* Bitstream write/end PA */

/* ---- VDEC_VLD_TOP (VDEC_OFF_VLD_TOP = 0x20800) ---- */
#define VDEC_VLDTOP_DST_Y_28      (VDEC_OFF_VLD_TOP + 0x0028u) /* dst_y_pa (InitH264BarrelShift) */
#define VDEC_VLDTOP_CFG_50        (VDEC_OFF_VLD_TOP + 0x0050u) /* 0xFFFFFFFF */
#define VDEC_VLDTOP_ENABLE_54     (VDEC_OFF_VLD_TOP + 0x0054u) /* RMW |= 1 (InitH264BarrelShift) */
#define VDEC_VLDTOP_CFG_58        (VDEC_OFF_VLD_TOP + 0x0058u) /* 0xFFFFFFFF */
#define VDEC_VLDTOP_PIC_MB_68     (VDEC_OFF_VLD_TOP + 0x0068u) /* mb_w-1 | ((mb_h-1) << 16) */
#define VDEC_VLDTOP_TOT_MB_6C     (VDEC_OFF_VLD_TOP + 0x006Cu) /* mb_w * mb_h */
#define VDEC_VLDTOP_PIC_DIM_70    (VDEC_OFF_VLD_TOP + 0x0070u) /* width | (height << 16) */
#define VDEC_VLDTOP_CFG_9C        (VDEC_OFF_VLD_TOP + 0x009Cu) /* [12:0] = 0x800 */
#define VDEC_VLDTOP_BITDEPTH_100  (VDEC_OFF_VLD_TOP + 0x0100u) /* luma | (chroma << 4) */

/* ---- VDEC_MC (VDEC_OFF_MC = 0x21000) ---- */
#define VDEC_MC_CODEC_SEL_24      (VDEC_OFF_MC + 0x0024u) /* 6 = H.264 (InitH264BarrelShift) */
#define VDEC_MC_FIELD_MODE_90     (VDEC_OFF_MC + 0x0090u) /* 0 = progressive frame */
#define VDEC_MC_PIC_W_208         (VDEC_OFF_MC + 0x0208u)
#define VDEC_MC_PIC_H_20C         (VDEC_OFF_MC + 0x020Cu)
#define VDEC_MC_DEC_EN_220        (VDEC_OFF_MC + 0x0220u) /* 1 */
#define VDEC_MC_DST_Y_224         (VDEC_OFF_MC + 0x0224u) /* dst_y_pa >> 9 */
#define VDEC_MC_DST_C_228         (VDEC_OFF_MC + 0x0228u) /* dst_c_pa >> 8 */
#define VDEC_MC_STRIDE_MB_22C     (VDEC_OFF_MC + 0x022Cu) /* mb_w */
#define VDEC_MC_CFG_238           (VDEC_OFF_MC + 0x0238u) /* 3 */
#define VDEC_MC_CFG_250           (VDEC_OFF_MC + 0x0250u) /* 1 */
#define VDEC_MC_MB_W_M1_260       (VDEC_OFF_MC + 0x0260u) /* mb_w - 1 */
#define VDEC_MC_MB_H_M1_264       (VDEC_OFF_MC + 0x0264u) /* mb_h - 1 */
#define VDEC_MC_REF_Y_BASE_3DC    (VDEC_OFF_MC + 0x03DCu) /* P-slice L0 + idx*4 (raw unshifted Y PA) */
#define VDEC_MC_B_REF_L0_Y_45C    (VDEC_OFF_MC + 0x045Cu) /* B-slice L0 + idx*4 (raw unshifted Y PA) */
#define VDEC_MC_B_REF_L1_Y_4DC    (VDEC_OFF_MC + 0x04DCu) /* B-slice L1 + idx*4 (raw unshifted Y PA) */
#define VDEC_MC_C_OFFSET_55C      (VDEC_OFF_MC + 0x055Cu) /* y_plane_size */
#define VDEC_MC_DST_Y_RAW_560     (VDEC_OFF_MC + 0x0560u) /* dst_y_pa */
#define VDEC_MC_REF_FIELD_564     (VDEC_OFF_MC + 0x0564u) /* 0 = P frame ref list */
#define VDEC_MC_B_REF_FIELD0_568  (VDEC_OFF_MC + 0x0568u) /* 0 = B L0 frame ref list */
#define VDEC_MC_B_REF_FIELD1_56C  (VDEC_OFF_MC + 0x056Cu) /* 0 = B L1 frame ref list */
#define VDEC_MC_CFG_5E4           (VDEC_OFF_MC + 0x05E4u) /* 0x00021000 */
#define VDEC_MC_CFG_768           (VDEC_OFF_MC + 0x0768u) /* RMW bits [2:0] = 0 */
#define VDEC_MC_WR_END_850        (VDEC_OFF_MC + 0x0850u) /* (dst_y_pa + y*3/2) >> 4 */
#define VDEC_MC_WR_START_854      (VDEC_OFF_MC + 0x0854u) /* dst_y_pa >> 4 */
#define VDEC_MC_WR_CHK_EN_858     (VDEC_OFF_MC + 0x0858u) /* 1 */
#define VDEC_MC_CFG_920           (VDEC_OFF_MC + 0x0920u) /* RMW |= 0x01000000 */
#define VDEC_MC_PITCH_MB_980      (VDEC_OFF_MC + 0x0980u) /* mb_w */
#define VDEC_MC_PRED_BUF0_A20     (VDEC_OFF_MC + 0x0A20u) /* Line/pred work buffer 0 PA */
#define VDEC_MC_PRED_BUF1_A24     (VDEC_OFF_MC + 0x0A24u) /* Line/pred work buffer 1 PA */
#define VDEC_MC_REF_C_BASE_B60    (VDEC_OFF_MC + 0x0B60u) /* P-slice L0 + idx*4 */
#define VDEC_MC_B_REF_L0_C_BE0    (VDEC_OFF_MC + 0x0BE0u) /* B-slice L0 + idx*4 */
#define VDEC_MC_B_REF_L1_C_C60    (VDEC_OFF_MC + 0x0C60u) /* B-slice L1 + idx*4 */

/* ---- VDEC_AVC_VLD (VDEC_OFF_AVC_VLD = 0x22000) ---- */
#define VDEC_AVCVLD_CTRL_84       (VDEC_OFF_AVC_VLD + 0x0084u) /* 0x6600E007 */
#define VDEC_AVCVLD_SPS_88        (VDEC_OFF_AVC_VLD + 0x0088u) /* H264_HAL_SetSPSAVLD */
#define VDEC_AVCVLD_FIRST_MB_8C   (VDEC_OFF_AVC_VLD + 0x008Cu) /* H264_HAL_SetSHDRAVLD1 */
#define VDEC_AVCVLD_PPS0_90       (VDEC_OFF_AVC_VLD + 0x0090u) /* H264_HAL_SetPPSAVLD */
#define VDEC_AVCVLD_PPS1_94       (VDEC_OFF_AVC_VLD + 0x0094u) /* H264_HAL_SetPPSAVLD */
#define VDEC_AVCVLD_SHDR_98       (VDEC_OFF_AVC_VLD + 0x0098u) /* H264_HAL_SetSHDRAVLD1 */
#define VDEC_AVCVLD_SLICE_QP_9C   (VDEC_OFF_AVC_VLD + 0x009Cu) /* H264_HAL_DecStart */
#define VDEC_AVCVLD_MAX_FN_A0     (VDEC_OFF_AVC_VLD + 0x00A0u) /* H264_HAL_InitPRefList (r2 = MaxFrameNum) */
#define VDEC_AVCVLD_CUR_FN_A4     (VDEC_OFF_AVC_VLD + 0x00A4u) /* H264_HAL_InitPRefList (r3 = CurFrameNum) */
#define VDEC_AVCVLD_REF_L0_A8     (VDEC_OFF_AVC_VLD + 0x00A8u) /* P-slice L0 + idx*4 */
#define VDEC_AVCVLD_B_REF_L0_128  (VDEC_OFF_AVC_VLD + 0x0128u) /* B-slice L0 + idx*4 */
#define VDEC_AVCVLD_B_REF_L1_1A8  (VDEC_OFF_AVC_VLD + 0x01A8u) /* B-slice L1 + idx*4 */
#define VDEC_AVCVLD_REFLIST_RST   (VDEC_OFF_AVC_VLD + 0x0228u) /* 1 -> poll BIT0 == 0 */
#define VDEC_AVCVLD_CABAC_INIT    (VDEC_OFF_AVC_VLD + 0x0234u) /* 1 if CABAC */
#define VDEC_AVCVLD_DEC_START     (VDEC_OFF_AVC_VLD + 0x0238u) /* 1 = START DECODE! */
#define VDEC_AVCVLD_CABAC_BUSY    (VDEC_OFF_AVC_VLD + 0x025Cu) /* BIT30 == 0 when ready */
#define VDEC_AVCVLD_ERR_MASK_26C  (VDEC_OFF_AVC_VLD + 0x026Cu) /* 0x7FFFBCB7 */
#define VDEC_AVCVLD_ERR_MASK_280  (VDEC_OFF_AVC_VLD + 0x0280u) /* 0x7FFFBCB7 */
#define VDEC_AVCVLD_BARL_MODE_28C (VDEC_OFF_AVC_VLD + 0x028Cu) /* 1 during init, 0 after */
#define VDEC_AVCVLD_CFG_2B4       (VDEC_OFF_AVC_VLD + 0x02B4u) /* 0xFFFFFFFF */
#define VDEC_AVCVLD_CFG_2B8       (VDEC_OFF_AVC_VLD + 0x02B8u) /* 0xFFFFFFFF */
#define VDEC_AVCVLD_CFG_2C8       (VDEC_OFF_AVC_VLD + 0x02C8u) /* 0xF900A03B */
#define VDEC_AVCVLD_CFG_2D0       (VDEC_OFF_AVC_VLD + 0x02D0u) /* 0x08009101 -> 0x08001201 */
#define VDEC_AVCVLD_CFG_2D4       (VDEC_OFF_AVC_VLD + 0x02D4u) /* 0x00204008 */

/* ---- VDEC_AVC_MV (VDEC_OFF_AVC_MV = 0x23000) ---- */
#define VDEC_AVCMV_REF_POC_BASE   (VDEC_OFF_AVC_MV + 0x0000u) /* P-slice L0 + idx*8 (top/bot) */
#define VDEC_AVCMV_B_L0_POC_80    (VDEC_OFF_AVC_MV + 0x0080u) /* B-slice L0 + idx*8 (top/bot) */
#define VDEC_AVCMV_B_L1_POC_100   (VDEC_OFF_AVC_MV + 0x0100u) /* B-slice L1 + idx*8 (top/bot) */
#define VDEC_AVCMV_B_L1_MV_180    (VDEC_OFF_AVC_MV + 0x0180u) /* B-slice L1 colocated MV + idx*8 */
#define VDEC_AVCMV_CUR_POC_200    (VDEC_OFF_AVC_MV + 0x0200u)
#define VDEC_AVCMV_TOP_POC_204    (VDEC_OFF_AVC_MV + 0x0204u)
#define VDEC_AVCMV_BOT_POC_208    (VDEC_OFF_AVC_MV + 0x0208u)
#define VDEC_AVCMV_MV_BUF_20C     (VDEC_OFF_AVC_MV + 0x020Cu) /* mv_buf_pa >> 4 */

/* ---- VDEC_MISC Guard Ranges (VDEC_OFF_MISC = 0x25000) ---- */
#define VDEC_MISC_GUARD_EN_28     (VDEC_OFF_MISC + 0x0028u) /* RMW |= 1 */
#define VDEC_MISC_DST_START_3C    (VDEC_OFF_MISC + 0x003Cu) /* dst_y_pa */
#define VDEC_MISC_DST_END_40      (VDEC_OFF_MISC + 0x0040u) /* dst_y_pa + dst_size */
#define VDEC_MISC_BS_START_54     (VDEC_OFF_MISC + 0x0054u) /* bs_pa */
#define VDEC_MISC_BS_END_58       (VDEC_OFF_MISC + 0x0058u) /* bs_pa + bs_size */

/* ---- VENC_SYS (MTK_VCODEC_BANK_VENC_SYS, 0x17020000) ---- */
#define VENC_H264_HW_MODE_SEL_00  0x0000u /* H264_SetHWModeSel (0x0200BF60 fixed-QP pipeline enable) */
#define VENC_H264_ENC_INFO0_04    0x0004u /* H264_SeqLvlMMRSetting_EncInfo: [31:26] = init QP */
#define VENC_H264_ENC_INFO1_08    0x0008u /* H264_SeqLvlMMRSetting_EncInfo: [15:10] = chroma/init QP */
#define VENC_H264_ENC_INFO2_0C    0x000Cu /* H264_SeqLvlMMRSetting_EncInfo: seq flags */
#define VENC_H264_ENC_CTRL_10     0x0010u /* H264_FrmLvlMMRSetting+0x10c (0x0312B406 IDR, 0x03128400 P) */
#define VENC_H264_FRM_NUM_14      0x0014u /* H264_FrmLvlMMRSetting_EncInfoOthers */
#define VENC_H264_FRM_ID_18       0x0018u
#define VENC_H264_FRM_INFO_1C     0x001Cu
#define VENC_H264_FRM_QP_20       0x0020u /* Fixed frame QP (0..51) or 0xFF for RC */
#define VENC_H264_PIC_SIZE_24     0x0024u /* (mb_h << 16) | mb_w */
#define VENC_H264_STRIDE_FMT_28   0x0028u /* pad_h | (pad_w<<5) | (y_mb<<11) | (uv_mb<<20) | (fmt<<29) */
#define VENC_H264_TOT_MB_2C       0x002Cu /* mb_w * mb_h */
#define VENC_H264_SEQ_CFG_30      0x0030u /* profile | level | flags */
#define VENC_H264_RC_CFG_48       0x0048u
#define VENC_H264_RC_CFG_4C       0x004Cu
#define VENC_H264_QP_CFG_50       0x0050u
#define VENC_H264_MODE_CFG_54     0x0054u
#define VENC_H264_BS_PA_64        0x0064u /* bs_pa >> 4 */
#define VENC_H264_BS_SZ_68        0x0068u /* bs_bytes >> 7 */
#define VENC_H264_SRC_Y_6C        0x006Cu /* src_y_pa >> 4 */
#define VENC_H264_SRC_UV_70       0x0070u /* src_uv_pa >> 4 */
#define VENC_H264_REF_Y_74        0x0074u /* ref_y_pa >> 4 */
#define VENC_H264_REF_UV_78       0x0078u /* ref_uv_pa >> 4 */
#define VENC_H264_REC_Y_7C        0x007Cu /* rec_y_pa >> 4 */
#define VENC_H264_REC_UV_80       0x0080u /* rec_uv_pa >> 4 */
#define VENC_H264_MV0_84          0x0084u /* mv0_pa >> 4 */
#define VENC_H264_MV1_88          0x0088u /* mv1_pa >> 4 */
#define VENC_H264_RC_CODE_8C      0x008Cu /* rc_code_pa >> 4 */
#define VENC_H264_RC_INFO_90      0x0090u /* rc_info_pa >> 4 */
#define VENC_H264_SRC_V_94        0x0094u /* 0 for NV12 */
#define VENC_H264_FRM_CFG_124     0x0124u
#define VENC_H264_FRM_CFG_128     0x0128u
#define VENC_H264_CFG_12C         0x012Cu /* 0x200 */
#define VENC_H264_GOP_CFG_16C     0x016Cu
#define VENC_H264_CFG_11C8        0x11C8u /* 0x6 */
#define VENC_H264_CFG_1204        0x1204u
#define VENC_H264_AFBC_1268       0x1268u /* 0 = linear NV12 */

#endif /* MTK_H264_VDEC_REGS_H_ */
