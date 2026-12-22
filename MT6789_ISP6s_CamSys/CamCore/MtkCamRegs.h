/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 ISP 6s Camera Subsystem Hardware Register Map.
 * Derived 100% from stock vendor_boot/dtb/0.dts, libcam.halsensor.so,
 * libimageio_plat_drv.so, camera_isp.ko, clk-mt6789-cam.ko, and mtk-smi.ko.
 */
#ifndef MTK_CAM_REGS_H_
#define MTK_CAM_REGS_H_

#include <stdint.h>

/* Disjoint ACPI\SANI000E (_SB.CAM0) MMIO region indices */
typedef enum {
  MTK_CAM_REG_I2C2           = 0,  /* 0x11EB0000 (4 KiB) */
  MTK_CAM_REG_I2C4           = 1,  /* 0x11EB1000 (4 KiB) — Front S5K4HAYX @ 0x10 */
  MTK_CAM_REG_I2C8           = 2,  /* 0x11EB2000 (4 KiB) — Rear HI1333 @ 0x20 */
  MTK_CAM_REG_IMP_IIC_WRAP_S = 3,  /* 0x11EB4000 (4 KiB) */
  MTK_CAM_REG_MIPI_RX_ANA    = 4,  /* 0x11C80000 (64 KiB) */
  MTK_CAM_REG_CAMSYS_MAIN    = 5,  /* 0x1A000000 (64 KiB) */
  MTK_CAM_REG_CAMSV          = 6,  /* 0x1A092000 (24 KiB: CAMSV2..7) */
  MTK_CAM_REG_COUNT          = 7
} MTK_CAM_REG_BANK;

/* Expected physical bases & sizes (strictly matched against _CRS) */
#define MTK_CAM_PA_I2C2             0x11EB0000ULL
#define MTK_CAM_PA_I2C4             0x11EB1000ULL
#define MTK_CAM_PA_I2C8             0x11EB2000ULL
#define MTK_CAM_PA_IMP_IIC_WRAP_S   0x11EB4000ULL
#define MTK_CAM_PA_MIPI_RX_ANA      0x11C80000ULL
#define MTK_CAM_PA_CAMSYS_MAIN      0x1A000000ULL
#define MTK_CAM_PA_CAMSV            0x1A092000ULL

/* IMP_IIC_WRAP_S (0x11EB4000) clock gate offsets */
#define MTK_CAM_IMP_S_CG_STA        0x0E00u
#define MTK_CAM_IMP_S_CG_CLR        0x0E04u
#define MTK_CAM_IMP_S_CG_SET        0x0E08u
#define MTK_CAM_IMP_S_I2C248_MASK   0x0007u

/* MT6983-compatible I2C PIO register offsets (verified live on I2C4/6/8) */
#define MTK_CAM_I2C_DATA            0x00u
#define MTK_CAM_I2C_IRQ_MASK        0x08u
#define MTK_CAM_I2C_IRQ_STATUS      0x0Cu
#define MTK_CAM_I2C_CONTROL         0x10u
#define MTK_CAM_I2C_WRITE_LEN       0x14u
#define MTK_CAM_I2C_TRANSACTIONS    0x18u
#define MTK_CAM_I2C_DELAY_LEN       0x1Cu
#define MTK_CAM_I2C_TIMING          0x20u
#define MTK_CAM_I2C_START           0x24u
#define MTK_CAM_I2C_EXT_CONF        0x28u
#define MTK_CAM_I2C_LTIMING         0x2Cu
#define MTK_CAM_I2C_HS              0x30u
#define MTK_CAM_I2C_IO_CONFIG       0x34u
#define MTK_CAM_I2C_FIFO_CLEAR      0x38u
#define MTK_CAM_I2C_SOFTRESET       0x3Cu
#define MTK_CAM_I2C_CLOCK_DIV       0x40u
#define MTK_CAM_I2C_READ_LEN        0x44u
#define MTK_CAM_I2C_SLAVE_ADDR1     0x94u

#define MTK_CAM_I2C_DONE_BIT        0x01u
#define MTK_CAM_I2C_ERR_BITS        0x0Eu
#define MTK_CAM_I2C_IRQ_ALL         0x0Fu

/* MIPI_RX_ANA (0x11C80000) per-CSI-port block offsets (from SeninfDrvImp::init) */
#define MTK_MIPI_CSI0_PHYA_A        0x0000u
#define MTK_MIPI_CSI0_PHYA_B        0x1000u
#define MTK_MIPI_CSI0_DPHY          0x2000u
#define MTK_MIPI_CSI1_PHYA_A        0x4000u
#define MTK_MIPI_CSI1_PHYA_B        0x5000u
#define MTK_MIPI_CSI1_DPHY          0x6000u
#define MTK_MIPI_CSI2_PHYA_A        0x8000u
#define MTK_MIPI_CSI2_PHYA_B        0x9000u
#define MTK_MIPI_CSI2_DPHY          0xA000u

/* CAMSYS_MAIN (0x1A000000) sub-block offsets */
#define MTK_CAMSYS_CG_CON           0x0000u
#define MTK_CAMSYS_CG_SET           0x0004u
#define MTK_CAMSYS_CG_CLR           0x0008u
#define MTK_CAMSYS_LARB13_OFF       0x1000u  /* 0x1A001000: NON_SEC_CON[p] = +0x380 + p*4 */
#define MTK_CAMSYS_LARB14_OFF       0x2000u  /* 0x1A002000 */
#define MTK_CAMSYS_SENINF_TOP       0x4000u  /* 0x1A004000 */
#define MTK_CAMSYS_SENINF_CAM_MUX   0x4400u  /* 0x1A004400 */

/* Per-SENINF sub-block offsets relative to CAMSYS_MAIN (idx 0..5 -> 0x4000 + idx*0x1000) */
#define MTK_SENINF_CTRL_OFF(idx)    (0x4200u + (idx) * 0x1000u)
#define MTK_SENINF_TG_OFF(idx)      (0x4600u + (idx) * 0x1000u)
#define MTK_SENINF_CSI2_OFF(idx)    (0x4A00u + (idx) * 0x1000u)
#define MTK_SENINF_MUX_OFF(idx)     (0x4D00u + (idx) * 0x1000u)

/* SENINF_CAM_MUX (0x1A004400) register offsets */
#define MTK_CAM_MUX_CTRL_0          0x0000u  /* cam_mux 0..3 (4 bits @ 0,8,16,24) */
#define MTK_CAM_MUX_CTRL_1          0x0004u  /* cam_mux 4..7 */
#define MTK_CAM_MUX_CTRL_2          0x0008u  /* cam_mux 8..11 */
#define MTK_CAM_MUX_CTRL_3          0x000Cu  /* cam_mux 12 */
#define MTK_CAM_MUX_EN              0x0010u  /* bit N = enable cam_mux N */
#define MTK_CAM_MUX_OPT(n)          (0x0020u + (n) * 4u) /* [0]=VC_EN, [1]=DT_EN, [12:8]=VC, [21:16]=DT */
#define MTK_CAM_MUX_IRQ_EN          0x00A0u
#define MTK_CAM_MUX_IRQ_STATUS      0x00A8u
#define MTK_CAM_MUX_CHK_SIZE(n)     (0x0104u + (n) * 0x10u)
#define MTK_CAM_MUX_CHK_CTL(n)      (0x0108u + (n) * 0x10u)
#define MTK_CAM_MUX_CHK_RES(n)      (0x010Cu + (n) * 0x10u)

/* CAMSV2..7 (0x1A092000 + camsv_idx * 0x1000, camsv_idx 0=CAMSV2, 1=CAMSV3) */
#define MTK_CAMSV_STRIDE            0x1000u
#define MTK_CAMSV_MODULE_EN         0x0010u  /* [0]=TG_EN [2]=PAK_EN [4]=IMGO_EN [28]=DB_LOAD_SRC [30]=DB_EN */
#define MTK_CAMSV_FMT_SEL           0x0014u  /* [2:0]: 0=RAW8, 1=RAW10, 2=RAW12, 3=YUV422 */
#define MTK_CAMSV_INT_EN            0x0018u  /* [0]=VSYNC [10]=PASS1_DONE [16]=SW_PASS1_DONE */
#define MTK_CAMSV_INT_STATUS        0x001Cu  /* W1C or R/C interrupt status */
#define MTK_CAMSV_SW_CTL            0x0020u  /* [0]=IMGO_RST_TRIG [1]=IMGO_RST_ST [2]=SW_RST */
#define MTK_CAMSV_FBC_INC           0x002Cu  /* [0]=FBC_IMGO_INC (enqueue buffer) */
#define MTK_CAMSV_CLK_EN            0x0030u  /* [0]=TG_DP [2]=PAK_DP [15]=IMGO_DP */
#define MTK_CAMSV_PAK               0x004Cu  /* [6:5]: 1=RAW10 packed (0x20), 0=unpacked */
#define MTK_CAMSV_DB_SUB_SEL        0x0058u
#define MTK_CAMSV_MISC              0x005Cu
#define MTK_CAMSV_TG_SEN_MODE       0x0130u  /* [0]=CMOS_EN [1]=SOT_MODE [13]=DBL_BUS [16]=TIME_STP_EN */
#define MTK_CAMSV_TG_VF_CON         0x0134u  /* [0]=VFDATA_EN [1]=SINGLE_MODE */
#define MTK_CAMSV_TG_SEN_GRAB_PXL   0x0138u  /* [31:16]=PXL_E [15:0]=PXL_S */
#define MTK_CAMSV_TG_SEN_GRAB_LIN   0x013Cu  /* [31:16]=LIN_E [15:0]=LIN_S */
#define MTK_CAMSV_TG_FRMSIZE_ST     0x0168u  /* Live captured [29:16]=lines [13:0]=pixels (TG_CHECK) */
#define MTK_CAMSV_TG_FRMSIZE_ST_R   0x016Cu
#define MTK_CAMSV_TG_PATH_CFG       0x01A4u  /* TG_SUB_PERIOD */
#define MTK_CAMSV_IMGO_SPFUN        0x0418u
#define MTK_CAMSV_IMGO_BASE_ADDR    0x0420u
#define MTK_CAMSV_IMGO_OFST_ADDR    0x0428u
#define MTK_CAMSV_IMGO_XSIZE        0x0430u  /* bytes_per_line - 1 */
#define MTK_CAMSV_IMGO_YSIZE        0x0434u  /* height - 1 */
#define MTK_CAMSV_IMGO_STRIDE       0x0438u  /* stride | 0x080F0000 */
#define MTK_CAMSV_IMGO_CON          0x043Cu  /* 0x80000080 */
#define MTK_CAMSV_IMGO_CON2         0x0440u  /* 0x014000A0 */
#define MTK_CAMSV_IMGO_CON3         0x0444u  /* 0x014000A0 */
#define MTK_CAMSV_IMGO_CROP         0x0448u
#define MTK_CAMSV_SPARE_7B0         0x07B0u
#define MTK_CAMSV_SPARE_7C4         0x07C4u
#define MTK_CAMSV_IMGO_FH_EN        0x0800u  /* [0]=IMGO_EN / FH_EN */
#define MTK_CAMSV_IMGO_FH_BASE      0x0804u
#define MTK_CAMSV_FBC_IMGO_CTL1     0x0A00u  /* [10]=LOCK_EN [11]=DB_EN [15]=FBC_EN */
#define MTK_CAMSV_FBC_IMGO_CTL2     0x0A04u  /* [23:16]=FBC_CNT */

/* MIPI CSI-2 Data Types */
#define MTK_CSI2_DT_RAW8            0x2Au
#define MTK_CSI2_DT_RAW10           0x2Bu
#define MTK_CSI2_DT_RAW12           0x2Cu

#endif /* MTK_CAM_REGS_H_ */
