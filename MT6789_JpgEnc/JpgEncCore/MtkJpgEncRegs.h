/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 Hardware JPEG Encoder (jpgenc@17030000) Register Map.
 * Derived 100% from stock mtk_jpeg.ko disassembly, mt6789.dts,
 * mtk-scpsys-mt6789.c, and mt6789-larb-port.h.
 */
#ifndef MTK_JPGENC_REGS_H_
#define MTK_JPGENC_REGS_H_

#include <stdint.h>

/* Disjoint ACPI\SANI000F (\_SB.JPG0) MMIO banks */
typedef enum {
  MTK_JPG_BANK_VENC_GCON = 0, /* 0x17000000 (4 KiB)  */
  MTK_JPG_BANK_SMI_LARB7 = 1, /* 0x17010000 (4 KiB)  */
  MTK_JPG_BANK_JPGENC    = 2, /* 0x17030000 (64 KiB) */
  MTK_JPG_BANK_COUNT     = 3
} MTK_JPG_BANK;

#define MTK_JPG_PA_VENC_GCON        0x17000000ULL
#define MTK_JPG_PA_SMI_LARB7        0x17010000ULL
#define MTK_JPG_PA_JPGENC           0x17030000ULL
#define MTK_JPG_IRQ_GIC_SPI         343u
#define MTK_JPG_IRQ_GIC_INTID       (32u + MTK_JPG_IRQ_GIC_SPI) /* 375 */

/* SMI LARB7 physical bypass registers (NON_SEC_CON[p] = +0x380 + p*4) */
#define MTK_LARB_NON_SEC_CON(port)  (0x0380u + ((port) * 4u))
#define MTK_L7_PORT_JPGENC_Y_RDMA   9u
#define MTK_L7_PORT_JPGENC_C_RDMA   10u
#define MTK_L7_PORT_JPGENC_Q_TABLE  11u
#define MTK_L7_PORT_JPGENC_BSDMA    12u

/* VENC_GCON (0x17000000) CG_SET/CLR (SET_CLR_INV: writing 1 to CLR enables clock) */
#define MTK_VENC_GCON_CG_CON        0x0000u
#define MTK_VENC_GCON_CG_SET        0x0004u
#define MTK_VENC_GCON_CG_CLR        0x0008u
#define MTK_VENC_CG_LARB_BIT        (1u << 0)
#define MTK_VENC_CG_VENC_BIT        (1u << 4)
#define MTK_VENC_CG_JPGENC_BIT      (1u << 8)

/* JPGENC (0x17030000) direct MMIO registers (verified from mtk_jpeg.ko) */
#define JPEG_ENC_RSTB               0x0100u
#define JPEG_ENC_CTRL               0x0104u
#define JPEG_ENC_QUALITY            0x0108u
#define JPEG_ENC_BLK_NUM            0x010Cu
#define JPEG_ENC_INT_STS            0x011Cu
#define JPEG_ENC_DST_ADDR0          0x0120u
#define JPEG_ENC_DMA_ADDR0          0x0124u
#define JPEG_ENC_STALL_ADDR0        0x0128u
#define JPEG_ENC_OFFSET_ADDR        0x0138u
#define JPEG_ENC_RST_MCU_NUM        0x0150u
#define JPEG_ENC_IMG_SIZE           0x0154u
#define JPEG_ENC_BYTE_OFFSET_MASK   0x016Cu
#define JPEG_ENC_SRC_LUMA_ADDR      0x0170u
#define JPEG_ENC_SRC_CHROMA_ADDR    0x0174u
#define JPEG_ENC_MEM_STRIDE         0x0178u
#define JPEG_ENC_IMG_STRIDE         0x017Cu
#define JPEG_ENC_PASS2_RST          0x0314u

/* Optional 34-bit DMA address extension registers */
#define JPEG_ENC_SRC_LUMA_ADDR_EXT   0x0584u
#define JPEG_ENC_SRC_CHROMA_ADDR_EXT 0x0588u
#define JPEG_ENC_DST_ADDR0_EXT       0x0590u
#define JPEG_ENC_STALL_ADDR0_EXT     0x0594u

/* JPEG_ENC_CTRL bits */
#define JPEG_ENC_CTRL_INT_EN_BIT        (1u << 0)
#define JPEG_ENC_CTRL_ENABLE_BIT        (1u << 2)
#define JPEG_ENC_CTRL_FMT_SHIFT         3u
#define JPEG_ENC_CTRL_FMT_MASK          (3u << 3)
#define JPEG_ENC_CTRL_EXIF_BIT          (1u << 5)
#define JPEG_ENC_CTRL_RESTART_EN_BIT    (1u << 10)
#define JPEG_ENC_CTRL_PARAM_MASK        0x00000438u /* FMT | EXIF | RESTART_EN */

/* JPEG_ENC_INT_STS bits */
#define JPEG_ENC_INT_DONE               (1u << 0)
#define JPEG_ENC_INT_STALL              (1u << 1)
#define JPEG_ENC_INT_DONE_EXT           (1u << 4)
#define JPEG_ENC_INT_ALL_MASK           0x00000013u

/* Hardware pixel formats (verified from mtk_jpeg_enc_formats in mtk_jpeg.ko) */
typedef enum {
  MTK_JPG_FMT_YUYV = 0,
  MTK_JPG_FMT_YVYU = 1,
  MTK_JPG_FMT_NV12 = 2,
  MTK_JPG_FMT_NV21 = 3
} MTK_JPG_FMT;

#endif /* MTK_JPGENC_REGS_H_ */
