/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 Hardware Video Codec (VDEC + VENC) Silicon Register Contract.
 *
 * 100% derived from stock P13001L binaries:
 *   - P13001L/vendor_boot/dtb/0.dts (/soc/vdec@16000000, /soc/venc@17000000)
 *   - clk-common.ko + clk-mt6789-vcodec.ko + clk-mt6789.ko
 *   - mtk-scpsys-mt6789.ko
 *   - mtk-vcodec-common.ko (mtk_vcodec_dec_irq_handler, mtk_vcodec_enc_irq_handler, clean_irq_status)
 *   - libvcodecdrv_v3a.so (H264_HAL_SetRegBase/ResetHW/InitVDecHW/ReadFinishFlag/GetErrMsg,
 *                          H264_ResetVENC, H264_EncodeFrameEnc_TriggerHW)
 *   - libvcodec_utility_v3a.so (VENC_GetHWRegBase, VENC_WriteHW, VENC_ReadHW)
 */
#ifndef MTK_VCODEC_REGS_H_
#define MTK_VCODEC_REGS_H_

#include <stdint.h>

/* Disjoint ACPI\SANI0010 (\_SB.VCD0) MMIO banks matching Vcodec.asl _CRS order */
typedef enum {
  MTK_VCODEC_BANK_VDEC_WIN  = 0, /* 0x16000000 (0x30000 = 192 KiB) */
  MTK_VCODEC_BANK_VENC_GCON = 1, /* 0x17000000 (0x01000 =   4 KiB) */
  MTK_VCODEC_BANK_SMI_LARB7 = 2, /* 0x17010000 (0x01000 =   4 KiB) */
  MTK_VCODEC_BANK_VENC_SYS  = 3, /* 0x17020000 (0x02000 =   8 KiB) */
  MTK_VCODEC_BANK_COUNT     = 4
} MTK_VCODEC_BANK;

/* Physical addresses & lengths (verified from 0.dts + libvcodecdrv_v3a.so + libvcodec_utility_v3a.so) */
#define MTK_VCODEC_PA_VDEC_WIN        0x16000000ULL
#define MTK_VCODEC_LEN_VDEC_WIN       0x00030000u
#define MTK_VCODEC_PA_VENC_GCON       0x17000000ULL
#define MTK_VCODEC_LEN_VENC_GCON      0x00001000u
#define MTK_VCODEC_PA_SMI_LARB7       0x17010000ULL
#define MTK_VCODEC_LEN_SMI_LARB7      0x00001000u
#define MTK_VCODEC_PA_VENC_SYS        0x17020000ULL
#define MTK_VCODEC_LEN_VENC_SYS       0x00002000u

/* GICv3 Interrupts (SPI + 32 = GSIV) */
#define MTK_VDEC_IRQ_GIC_SPI          458u
#define MTK_VDEC_IRQ_GIC_INTID        (32u + MTK_VDEC_IRQ_GIC_SPI) /* 490 */
#define MTK_VENC_IRQ_GIC_SPI          342u
#define MTK_VENC_IRQ_GIC_INTID        (32u + MTK_VENC_IRQ_GIC_SPI) /* 374 */

/* Sub-block offsets inside MTK_VCODEC_BANK_VDEC_WIN (0x16000000..0x1602FFFF) */
#define VDEC_OFF_BASE                 0x00000u /* 0x16000000 */
#define VDEC_OFF_VLD                  0x20000u /* 0x16020000 */
#define VDEC_OFF_VLD_TOP              0x20800u /* 0x16020800 */
#define VDEC_OFF_MC                   0x21000u /* 0x16021000 */
#define VDEC_OFF_AVC_VLD              0x22000u /* 0x16022000 */
#define VDEC_OFF_AVC_MV               0x23000u /* 0x16023000 */
#define VDEC_OFF_PP                   0x24000u /* 0x16024000 */
#define VDEC_OFF_MISC                 0x25000u /* 0x16025000 (16 KiB) */
#define VDEC_OFF_UFO                  0x29800u /* 0x16029800 */
#define VDEC_OFF_SMI_LARB4            0x2E000u /* 0x1602E000 */
#define VDEC_OFF_GCON                 0x2F000u /* 0x1602F000 (VDEC_SYS) */

/* VDEC_GCON (0x1602F000) active-high setclr_inv clock gates (clk-mt6789-vcodec.ko) */
#define VDEC_GCON_VDEC_SET            0x0000u /* STA & SET: BIT0 cken, BIT4 active, BIT8 cken_eng */
#define VDEC_GCON_VDEC_CLR            0x0004u /* CLR */
#define VDEC_GCON_LARB_SET            0x0008u /* STA & SET: BIT0 vde2_larb1_cken */
#define VDEC_GCON_LARB_CLR            0x000Cu /* CLR */
#define VDEC_GCON_SYS_RST_18          0x0018u /* H264_HAL_ResetHW writes 1 here */
#define VDEC_GCON_MINI_MDP            0x0190u /* no_setclr_inv: BIT0 vde2_mini_mdp */
#define VDEC_GCON_LAT_SET             0x0200u /* STA & SET: BIT0 cken, BIT4 active, BIT8 cken_eng */
#define VDEC_GCON_LAT_CLR             0x0204u /* CLR */
#define VDEC_GCON_ENG_MASK            0x00000111u
#define VDEC_GCON_LARB_MASK           0x00000001u

/* VDEC_VLD (0x16020000) & VDEC_AVC_VLD (0x16022000) key registers */
#define VDEC_VLD_POLL_F4              0x00F4u /* H264_HAL_ResetHW poll reg (bit 15 / bit 0) */
#define VDEC_VLD_RST_108              0x0108u /* H264_HAL_ResetHW: 0x101 assert, 0x0 release */
#define VDEC_AVC_VLD_ERR_270          0x0270u /* H264_HAL_GetErrMsg */
#define VDEC_AVC_VLD_FIN_274          0x0274u /* H264_HAL_ReadFinishFlag */
#define VDEC_AVC_VLD_PIC_278          0x0278u /* H264_HAL_DecPicComplete (BIT31) */
#define VDEC_AVC_VLD_ERR_280          0x0280u /* H264_HAL_GetErrMsg mask */
#define VDEC_AVC_VLD_ERR_284          0x0284u /* H264_HAL_GetErrMsg status */

/* VDEC_MISC (0x16025000) key registers (mtk-vcodec-common.ko & H264_HAL_*) */
#define VDEC_MISC_CFG_00              0x0000u
#define VDEC_MISC_CFG_04              0x0004u
#define VDEC_MISC_CFG_84              0x0084u
#define VDEC_MISC_IRQ_CFG             0x00A4u /* mtk_vcodec_dec_irq_handler & H264_HAL_ReadFinishFlag */
#define VDEC_MISC_CFG_C8              0x00C8u
#define VDEC_MISC_CFG_CC              0x00CCu
#define VDEC_MISC_CFG_EC              0x00ECu
#define VDEC_MISC_CFG_F4              0x00F4u
#define VDEC_MISC_SAFE_BREAK_100      0x0100u /* H264_HAL_SafeBreak: BIT0 = 1 */
#define VDEC_MISC_SAFE_BREAK_STA_104  0x0104u /* H264_HAL_SafeBreak: poll (v & 0x11) == 0x11 */
#define VDEC_MISC_CFG_160             0x0160u /* H264_HAL_InitVDecHW writes 0x0065FF10 */
#define VDEC_MISC_CFG_178             0x0178u

/* VDEC_MISC_IRQ_CFG (+0x00A4) bits */
#define VDEC_IRQ_CFG_EN               (1u << 0)  /* 0x00000001 */
#define VDEC_IRQ_CLR                  (1u << 4)  /* 0x00000010 */
#define VDEC_IRQ_STATUS_DEC_SUCCESS   (1u << 16) /* 0x00010000 */

/* VENC_GCON (0x17000000) active-high setclr_inv clock gates (clk-mt6789-vcodec.ko) */
#define VENC_GCON_CG_CON              0x0000u /* STA: 1 = clock enabled */
#define VENC_GCON_CG_SET              0x0004u /* SET: write 1 to ENABLE */
#define VENC_GCON_CG_CLR              0x0008u /* CLR: write 1 to DISABLE */
#define VENC_GCON_CG_LARB_BIT         (1u << 0)
#define VENC_GCON_CG_VENC_BIT         (1u << 4)
#define VENC_GCON_CG_JPGENC_BIT       (1u << 8)
#define VENC_GCON_CG_GALS_BIT         (1u << 28)
#define VENC_GCON_VENC_MASK           (VENC_GCON_CG_LARB_BIT | VENC_GCON_CG_VENC_BIT | VENC_GCON_CG_GALS_BIT)

/* SMI LARB physical DMA bypass (NON_SEC_CON[p] = +0x380 + p*4; MMU_EN = BIT0) */
#define MTK_SMI_LARB_NON_SEC_CON(p)   (0x0380u + ((p) * 4u))
#define MTK_SMI_LARB4_VDEC_PORTS      12u /* ports 0..11 from 0.dts line 5318 */
#define MTK_SMI_LARB7_VENC_PORTS      9u  /* ports 0..8  from 0.dts line 5357 (9..12 JPGENC untouched) */

/* VENC_SYS (0x17020000) direct MMIO registers (mtk-vcodec-common.ko & libvcodecdrv_v3a.so) */
#define VENC_SYS_PIC_SIZE             0x0024u /* H264_SeqLvlMMRSetting */
#define VENC_SYS_SEQ_CFG_30           0x0030u /* H264_SeqLvlMMRSetting */
#define VENC_SYS_RC_CFG_48            0x0048u /* H264_SeqLvlMMRSetting */
#define VENC_SYS_RC_CFG_4C            0x004Cu /* H264_SeqLvlMMRSetting */
#define VENC_SYS_CTRL_TRIG            0x0058u /* H264_EncodeFrameEnc_TriggerHW writes 0x4 */
#define VENC_SYS_IRQ_STATUS           0x005Cu /* mtk_vcodec_enc_irq_handler */
#define VENC_SYS_IRQ_ACK              0x0060u /* clean_irq_status */
#define VENC_SYS_BS_ADDR              0x0070u /* H264_EncodeFrameEnc_SetBufs (PA >> 4) */
#define VENC_SYS_BS_SIZE_94           0x0094u /* H264_EncodeFrameEnc_SetBufs */
#define VENC_SYS_BS_BYTE_CNT          0x0098u /* H264_EncodeFrameEnc_ReadResult */
#define VENC_SYS_IRQ_EN_A4            0x00A4u /* H264_EncodeFrameEnc_TriggerHW writes 0x3F */
#define VENC_SYS_SW_RESET_A8          0x00A8u /* H264_ResetVENC: 0 -> rd -> 1 -> rd */
#define VENC_SYS_TRIG_EC              0x00ECu /* H264_EncodeFrameEnc_TriggerHW writes 0x1 */

/* VENC_SYS_IRQ_STATUS (+0x005C) / ACK (+0x0060) bits (clean_irq_status @ 0x13b4) */
#define VENC_IRQ_FRM_DONE             (1u << 0) /* 0x01 */
#define VENC_IRQ_PAUSE                (1u << 1) /* 0x02 */
#define VENC_IRQ_SWITCH               (1u << 2) /* 0x04 */
#define VENC_IRQ_DRAM                 (1u << 3) /* 0x08 */
#define VENC_IRQ_SPS_DONE             (1u << 4) /* 0x10 */
#define VENC_IRQ_PPS_DONE             (1u << 5) /* 0x20 */
#define VENC_IRQ_SLICE_DONE           (1u << 7) /* 0x80 */
#define VENC_IRQ_ALL_KNOWN_MASK       0x000000BFu

/* Authentic MT6789 silicon codec capability bitmask (verified via libvcodecdrv_v3a.so) */
#define MTK_VCODEC_CAP_VDEC_H264      (1u << 0)
#define MTK_VCODEC_CAP_VDEC_HEVC      (1u << 1)
#define MTK_VCODEC_CAP_VDEC_VP9       (1u << 2)
#define MTK_VCODEC_CAP_VDEC_VP8       (1u << 3)
#define MTK_VCODEC_CAP_VDEC_MPEG4     (1u << 4)
#define MTK_VCODEC_CAP_VDEC_MPEG2     (1u << 5)
/* Bit 6 intentionally reserved for AV1 — MT6789 silicon has ZERO HW AV1 support! */
#define MTK_VCODEC_CAP_VENC_H264      (1u << 16)
#define MTK_VCODEC_CAP_VENC_HEVC      (1u << 17)
#define MTK_VCODEC_CAP_DIRECT_MMIO    (1u << 24) /* Verified no GCE/VCP needed */
#define MTK_VCODEC_CAP_MT6789_ALL     (MTK_VCODEC_CAP_VDEC_H264  | \
                                       MTK_VCODEC_CAP_VDEC_HEVC  | \
                                       MTK_VCODEC_CAP_VDEC_VP9   | \
                                       MTK_VCODEC_CAP_VDEC_VP8   | \
                                       MTK_VCODEC_CAP_VDEC_MPEG4 | \
                                       MTK_VCODEC_CAP_VDEC_MPEG2 | \
                                       MTK_VCODEC_CAP_VENC_H264  | \
                                       MTK_VCODEC_CAP_VENC_HEVC  | \
                                       MTK_VCODEC_CAP_DIRECT_MMIO)

#endif /* MTK_VCODEC_REGS_H_ */
