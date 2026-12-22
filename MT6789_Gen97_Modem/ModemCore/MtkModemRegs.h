/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Stock-verified hardware register, SMC, CCCI, RPC, FS, DTBO SIM, and MBIM 1.0
 * contract for MediaTek MT6789 Platform (MediaTek MT6789 Helio G99 Gen97 MD1).
 *
 * Provenance (zero invented addresses/IDs):
 *   - MT6789/vendor_boot/dtb/0.dts (mddriver, ccifdriver@10209000, dpmaif@10014000, mt6366)
 *   - .cache/mtk001l-port/evidence/dtbo-entry-0.dtb (fragments 43, 48, 49)
 *   - .cache/mtk001l-port/evidence/stock-contract/lk-handoff-fixture.dtb
 *   - .cache/mtk001l-port/vendor_dlkm_stock/modules/ccci_md_all.ko (disassembly verified)
 *   - MT6789/vendor_a/bin/ccci_fsd & ccci_rpcd (jump-table & string verified)
 *   - MT6789 kernel source: eccci/, ccci_util/, clk-mt6789-bus.c, mtk-scpsys-mt6789.c
 */
#ifndef MTK_GEN97MD_REGS_H_
#define MTK_GEN97MD_REGS_H_

#include <stdint.h>

/* ==================== Physical MMIO & Reserved DRAM Bases ==================== */

/* Shared SoC blocks (UEFI pre-init / read-only probe ONLY; NOT claimed in Modem.aml!) */
#define MTK_GEN97MD_PA_TOPCKGEN          0x10000000u
#define MTK_GEN97MD_PA_INFRACFG_AO       0x10001000u
#define MTK_GEN97MD_PA_GPIO              0x10005000u
#define MTK_GEN97MD_PA_SPM_SCPSYS        0x10006000u
#define MTK_GEN97MD_PA_PWRAP             0x10026000u
#define MTK_GEN97MD_PA_AP_CCIF4          0x1024C000u /* CONNSYS->MD PCCIF4 (mt6789.dts) */
#define MTK_GEN97MD_PA_MD_CCIF4          0x1024D000u /* MD->CONNSYS PCCIF4 (ccci_ccif.ko) */

/* TOPCKGEN DPMAIF main mux/gate (clk-mt6789.c: CLK_TOP_DPMAIF_MAIN_SEL in CLK_CFG_13) */
#define MTK_TOPCKGEN_CLK_CFG_UPDATE1     0x0008u
#define MTK_TOPCKGEN_CLK_CFG_13          0x00E0u
#define MTK_TOPCKGEN_CLK_CFG_13_SET      0x00E4u
#define MTK_TOPCKGEN_CLK_CFG_13_CLR      0x00E8u
#define MTK_TOPCKGEN_DPMAIF_PDN_BIT      (1u << 31)
#define MTK_TOPCKGEN_DPMAIF_SEL_SHIFT    24u
#define MTK_TOPCKGEN_DPMAIF_SEL_MASK     (0x7u << 24)
#define MTK_TOPCKGEN_DPMAIF_UPD1_BIT     (1u << 24)
#define MTK_TOPCKGEN_DPMAIF_SRC_MAINPLL_D6 2u /* mainpll_d6 = 364 MHz */

/* Modem-exclusive MMIO blocks (claimed disjointly by ACPI\SANI0009, \_SB.MDM0) */
#define MTK_GEN97MD_PA_AP_CCIF0          0x10209000u
#define MTK_GEN97MD_SZ_AP_CCIF0          0x00001000u
#define MTK_GEN97MD_PA_MD_CCIF0          0x1020A000u
#define MTK_GEN97MD_SZ_MD_CCIF0          0x00001000u
#define MTK_GEN97MD_PA_MD1_CFG           0x1020E000u
#define MTK_GEN97MD_SZ_MD1_CFG           0x00001000u
#define MTK_GEN97MD_PA_MD_RGU            0x0D0CF000u
#define MTK_GEN97MD_SZ_MD_RGU            0x00001000u
#define MTK_GEN97MD_PA_DPMAIF_UL         0x10014000u
#define MTK_GEN97MD_SZ_DPMAIF_UL         0x00001000u
#define MTK_GEN97MD_PA_DPMAIF_AO         0x1022C000u
#define MTK_GEN97MD_SZ_DPMAIF_AO         0x00003000u

/* LK reserved-memory defaults (live MT6789 R95 LK = 0xBF7F0000, fixture = 0xBFDF0000) */
#define MTK_GEN97MD_PA_CCCI_TAG_MEM_LIVE 0xBF7F0000u
#define MTK_GEN97MD_PA_CCCI_TAG_MEM      0xBFDF0000u
#define MTK_GEN97MD_SZ_CCCI_TAG_MEM      0x00010000u /* 64 KiB */
#define MTK_GEN97MD_PA_MD_MEM_USAGE      0xDE000000u
#define MTK_GEN97MD_SZ_MD_MEM_USAGE      0x20000000u /* 512 MiB */

/* Gen97 Bank4 Shared Memory layout (live nc_smem_layout + ccci_ccif.ko / ccci_md_all.ko) */
#define MTK_GEN97MD_BANK4_BASE           0x40000000u
#define MTK_GEN97MD_BANK4_CACHE_OFF      0x08000000u /* md1_smem_cahce_offset = 128 MiB */
#define MTK_GEN97MD_SMEM_USER_RAW_MDSS_DBG  0x00u       /* id=0  (0x4444444444444444 section-level dbg) */
#define MTK_GEN97MD_SMEM_USER_RAW_DBM       0x0Du       /* id=13 ("nbtr" boot trace -> AP_CCIF0 +0x2F4) */
#define MTK_GEN97MD_SMEM_USER_RAW_RUNTIME   0x0Eu       /* id=14 (AP/MD runtime data 2 KiB + 2 KiB) */
#define MTK_GEN97MD_SMEM_USER_CCISM_MCU     0x13u       /* id=19 (Gen97 Q0..Q15 CCIF ring pool) */
#define MTK_GEN97MD_SMEM_USER_CCISM_MCU_EXP 0x14u       /* id=20 (Gen97 Q0..Q15 EXP CCIF ring pool) */
#define MTK_GEN97MD_SMEM_USER_RAW_MD_CONSYS 0x16u       /* id=22 (MCIF_SHM 0x8D600000 / 256 KiB) */
#define MTK_GEN97MD_SMEM_USER_RAW_PHY_CAP   0x17u       /* id=23 */
#define MTK_GEN97MD_SMEM_USER_RAW_SIB       0x28u       /* id=40 (MT6789 Gen97 >= 6297 feature 29) */
#define MTK_GEN97MD_SMEM_USER_RAW_AMMS_POS  0x29u       /* id=41 (MT6789 feature 45) */
#define MTK_GEN97MD_SMEM_USER_RAW_EXT42     0x2Au       /* id=42 (MT6789 feature 49: DPMAIF SMEM UL TX) */
#define MTK_GEN97MD_SMEM_USER_DPMAIF_UL_SMEM MTK_GEN97MD_SMEM_USER_RAW_EXT42
#define MTK_GEN97MD_SMEM_NC_OFF_RUNTIME     0x0000E800u /* legacy unshifted fallback */
#define MTK_GEN97MD_SMEM_NC_SZ_RUNTIME      0x00001000u
#define MTK_GEN97MD_SMEM_NC_OFF_CCISM_MCU   0x00029000u /* legacy unshifted fallback */
#define MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU    0x000B4400u
#define MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU_EXP 0x0001E400u
#define MTK_GEN97MD_GEN97_RING_QUEUE_COUNT  9u

/* GICv3 INTIDs (SPI + 32) from MT6789/vendor_boot/dtb/0.dts */
#define MTK_GEN97MD_IRQ_WDT              142u /* SPI 110 (0x6E) + 32 */
#define MTK_GEN97MD_IRQ_CCIF0_0          258u /* SPI 226 (0xE2) + 32 */
#define MTK_GEN97MD_IRQ_CCIF0_1          259u /* SPI 227 (0xE3) + 32 */
#define MTK_GEN97MD_IRQ_DPMAIF           273u /* SPI 241 (0xF1) + 32 */

/* ==================== MT6789 Gen97 Modem Metadata ==================== */

#define MTK_GEN97MD_GENERATION           0x1897u /* Gen97 (6297) */
#define MTK_GEN97MD_POWER_FLOW_CFG       0x12u   /* BIT(1) SRCLKEN_O1 | BIT(4) SKIP_TOPCLK */
#define MTK_GEN97MD_SRCLKEN_O1_MASK      0x00200000u
#define MTK_GEN97MD_MKIMG_MAGIC          0x58881688u
#define MTK_GEN97MD_MKIMG_EXT_MAGIC      0x58891689u

/* ==================== EL3 ATF SIP SMC Contract (ccci_md_all.ko verified) ==================== */

#define MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL  0xC2000505u
#define MTK_GEN97MD_MTK_SIP_KERNEL_GET_RND       0xC200026Au

/* x1 sub-commands for MTK_SIP_KERNEL_CCCI_CONTROL */
#define MTK_CCCI_SMC_MD_POWER_CONFIG     6u
#define MTK_CCCI_SMC_MD_FLIGHT_MODE_SET  7u

/* x2 sub-ops for MD_POWER_CONFIG (x1 = 6) */
#define MTK_GEN97MD_PWR_KERNEL_BOOT_UP        0u
#define MTK_GEN97MD_PWR_CHECK_FLAG            1u
#define MTK_GEN97MD_PWR_CHECK_DONE            3u
#define MTK_GEN97MD_PWR_BOOT_STATUS           4u

/* ==================== SPM / SCPSYS MT6789_POWER_DOMAIN_MD (0x10006000) ==================== */

#define MTK_GEN97MD_SPM_POWERON_CONFIG_EN        0x0000u
#define MTK_GEN97MD_SPM_POWERON_CONFIG_KEY       0x0B160001u
#define MTK_GEN97MD_SPM_SW_FLAG_REG              0x0008u /* srclken_o1_bit 0x00200000 */
#define MTK_GEN97MD_SPM_PWR_STATUS               0x016Cu
#define MTK_GEN97MD_SPM_PWR_STATUS_2ND           0x0170u
#define MTK_GEN97MD_SPM_MD1_PWR_CON              0x0300u
#define MTK_GEN97MD_SPM_MD_EXT_BUCK_ISO_CON      0x0398u

#define MTK_GEN97MD_SCPSYS_MD1_STA_BIT           (1u << 0)
#define MTK_GEN97MD_SCPSYS_PWR_RST_B             (1u << 0)
#define MTK_GEN97MD_SCPSYS_PWR_ISO               (1u << 1)
#define MTK_GEN97MD_SCPSYS_PWR_ON                (1u << 2)
#define MTK_GEN97MD_SCPSYS_PWR_ON_2ND            (1u << 3)
#define MTK_GEN97MD_SCPSYS_PWR_CLK_DIS           (1u << 4)
#define MTK_GEN97MD_SCPSYS_MD_EXTB_ISO_MASK      0x3u

/* ==================== INFRACFG_AO (0x10001000) Clocks & Bus Protect ==================== */

/* clk-mt6789-bus.c verified CG1 & CG3 registers */
#define MTK_GEN97MD_IFRAO_CG1_SET                0x0088u
#define MTK_GEN97MD_IFRAO_CG1_CLR                0x008Cu
#define MTK_GEN97MD_IFRAO_CG1_STA                0x0094u
#define MTK_GEN97MD_IFRAO_CG1_CCIF1_AP_BIT       (1u << 12)
#define MTK_GEN97MD_IFRAO_CG1_CCIF1_MD_BIT       (1u << 13)
#define MTK_GEN97MD_IFRAO_CG1_CCIF_AP_BIT        (1u << 23)
#define MTK_GEN97MD_IFRAO_CG1_CCIF_MD_BIT        (1u << 26)
#define MTK_GEN97MD_IFRAO_CG1_MD_MASK            (MTK_GEN97MD_IFRAO_CG1_CCIF_AP_BIT | MTK_GEN97MD_IFRAO_CG1_CCIF_MD_BIT | \
                                          MTK_GEN97MD_IFRAO_CG1_CCIF1_AP_BIT | MTK_GEN97MD_IFRAO_CG1_CCIF1_MD_BIT)

#define MTK_GEN97MD_IFRAO_CG3_SET                0x00C0u
#define MTK_GEN97MD_IFRAO_CG3_CLR                0x00C4u
#define MTK_GEN97MD_IFRAO_CG3_STA                0x00C8u
#define MTK_GEN97MD_IFRAO_CG3_CCIF5_MD_BIT       (1u << 10)
#define MTK_GEN97MD_IFRAO_CG3_CCIF2_AP_BIT       (1u << 16)
#define MTK_GEN97MD_IFRAO_CG3_CCIF2_MD_BIT       (1u << 17)
#define MTK_GEN97MD_IFRAO_CG3_DPMAIF_MAIN_BIT    (1u << 26)
#define MTK_GEN97MD_IFRAO_CG3_CCIF4_AP_BIT       (1u << 28)
#define MTK_GEN97MD_IFRAO_CG3_CCIF4_MD_BIT       (1u << 29)
#define MTK_GEN97MD_IFRAO_CG3_MD_MASK            (MTK_GEN97MD_IFRAO_CG3_DPMAIF_MAIN_BIT | MTK_GEN97MD_IFRAO_CG3_CCIF4_MD_BIT | \
                                          MTK_GEN97MD_IFRAO_CG3_CCIF5_MD_BIT)

/* INFRACFG_AO CCIF0 & DPMAIF soft-reset
 * (ccci_ccif.ko:ccci_reset_ccif_hw 0x150/0x154 = 0x100;
 *  ccci_dpmaif.ko:dpmaif_hw_reset_for_6789 0x140/0x144 = 0x40, 0x150/0x154 = 0x04, 0xB84/0xB88/0xB90 = 0x20) */
#define MTK_GEN97MD_IFRAO_RST1_SET               0x0140u
#define MTK_GEN97MD_IFRAO_RST1_CLR               0x0144u
#define MTK_GEN97MD_IFRAO_RST1_DPMAIF_BIT        (1u << 6)
#define MTK_GEN97MD_IFRAO_RST2_SET               0x0150u
#define MTK_GEN97MD_IFRAO_RST2_CLR               0x0154u
#define MTK_GEN97MD_IFRAO_RST2_DPMAIF_BIT        (1u << 2)
#define MTK_GEN97MD_IFRAO_RST2_CCIF0_BIT         (1u << 8)
#define MTK_GEN97MD_IFRAO_DPMAIF_PROT_BIT        (1u << 5)
/* ccci_dpmaif.ko:dpmaif_late_init.1003 (0x2ca3c..0x2ca84): INFRACFG_AO + 0xC00 = (v & ~0x3000) | 0x1000 */
#define MTK_GEN97MD_IFRAO_DPMAIF_BUS_CFG         0x0C00u

/* ==================== DPMAIF v1 Hardware Registers (ccci_dpmaif.ko verified) ====================
 * 0.dts dpmaif@10014000 reg order mapped into existing Modem.asl windows:
 *   MTK_GEN97MD_REG_DPMAIF_UL (0x10014000, 0x1000):
 *     +0x0000: PD_UL   (0x10014000)
 *     +0x0400: PD_DL   (0x10014400)
 *   MTK_GEN97MD_REG_DPMAIF_AO (0x1022C000, 0x3000):
 *     +0x0000: AO_MD_DL (0x1022C000)
 *     +0x1000: AO_UL    (0x1022D000)
 *     +0x1100: AO_DL    (0x1022D100)
 *     +0x1400: PD_MISC  (0x1022D400)
 */
#define MTK_DPMAIF_PD_UL_BASE                    0x0000u
#define MTK_DPMAIF_PD_UL_RW_IDX0                 (MTK_DPMAIF_PD_UL_BASE + 0x60u)
#define MTK_DPMAIF_PD_DL_BASE                    0x0400u
#define MTK_DPMAIF_PD_DL_CON0                    (MTK_DPMAIF_PD_DL_BASE + 0x00u)
#define MTK_DPMAIF_PD_DL_MTU                     (MTK_DPMAIF_PD_DL_BASE + 0x04u)
#define MTK_DPMAIF_PD_DL_CON2                    (MTK_DPMAIF_PD_DL_BASE + 0x08u)
#define MTK_DPMAIF_PD_DL_CON3                    (MTK_DPMAIF_PD_DL_BASE + 0x0Cu)
#define MTK_DPMAIF_PD_DL_BAT_RIDX                (MTK_DPMAIF_PD_DL_BASE + 0x18u)
#define MTK_DPMAIF_PD_DL_PIT_WR_IDX              (MTK_DPMAIF_PD_DL_BASE + 0x28u)
#define MTK_DPMAIF_PD_DL_FRG_CON                 (MTK_DPMAIF_PD_DL_BASE + 0x30u)
#define MTK_DPMAIF_PD_DL_FRG_RIDX                (MTK_DPMAIF_PD_DL_BASE + 0x48u)

#define MTK_DPMAIF_AO_MD_DL_BASE                 0x0000u
/* Stock ccci_dpmaif.ko:dpmaif_set_skb_data_to_smem_drb (0x30ec0..0x30ed4): write 3 -> MD1 UL SMEM IRQ */
#define MTK_DPMAIF_AO_MD_DL_SW_IRQ               (MTK_DPMAIF_AO_MD_DL_BASE + 0x1Cu)
#define MTK_DPMAIF_AO_UL_BASE                    0x1000u
#define MTK_DPMAIF_AO_UL_CHNL_ARB0               (MTK_DPMAIF_AO_UL_BASE + 0x10u)
#define MTK_DPMAIF_AO_UL_CH0_BASE_LO             (MTK_DPMAIF_AO_UL_BASE + 0x20u)
#define MTK_DPMAIF_AO_UL_CH0_BASE_HI_SZ          (MTK_DPMAIF_AO_UL_BASE + 0x24u)
#define MTK_DPMAIF_AO_UL_CH_STRIDE               0x0010u
#define MTK_DPMAIF_AO_UL_CH0_RD_IDX              (MTK_DPMAIF_AO_UL_BASE + 0x60u)
#define MTK_DPMAIF_AO_UL_STA                     (MTK_DPMAIF_AO_UL_BASE + 0x88u)
#define MTK_DPMAIF_AO_UL_CH0_ADD_WCNT            (MTK_DPMAIF_AO_UL_BASE + 0xB0u)
#define MTK_DPMAIF_AO_UL_HW_WIDX_01              (MTK_DPMAIF_AO_UL_BASE + 0xC0u)

#define MTK_DPMAIF_AO_DL_BASE                    0x1100u
#define MTK_DPMAIF_AO_DL_BAT_INIT                (MTK_DPMAIF_AO_DL_BASE + 0x00u)
#define MTK_DPMAIF_AO_DL_BAT_ADD                 (MTK_DPMAIF_AO_DL_BASE + 0x04u)
#define MTK_DPMAIF_AO_DL_BAT_BASE_LO             (MTK_DPMAIF_AO_DL_BASE + 0x08u)
#define MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ          (MTK_DPMAIF_AO_DL_BASE + 0x0Cu)
#define MTK_DPMAIF_AO_DL_PIT_INIT                (MTK_DPMAIF_AO_DL_BASE + 0x20u)
#define MTK_DPMAIF_AO_DL_PIT_ADD                 (MTK_DPMAIF_AO_DL_BASE + 0x24u)
#define MTK_DPMAIF_AO_DL_PIT_BASE_LO             (MTK_DPMAIF_AO_DL_BASE + 0x28u)
#define MTK_DPMAIF_AO_DL_PIT_BASE_HI_SZ          (MTK_DPMAIF_AO_DL_BASE + 0x2Cu)
#define MTK_DPMAIF_AO_DL_PIT_EN                  (MTK_DPMAIF_AO_DL_BASE + 0x34u)
#define MTK_DPMAIF_AO_DL_STA                     (MTK_DPMAIF_AO_DL_BASE + 0xB4u)

#define MTK_DPMAIF_PD_MISC_BASE                  0x1400u
#define MTK_DPMAIF_PD_AP_L2TISAR0                (MTK_DPMAIF_PD_MISC_BASE + 0x00u)
#define MTK_DPMAIF_PD_AP_L2TIMR0                 (MTK_DPMAIF_PD_MISC_BASE + 0x04u)
#define MTK_DPMAIF_PD_AP_L2TIMCR0                (MTK_DPMAIF_PD_MISC_BASE + 0x08u)
#define MTK_DPMAIF_PD_AP_L2TIMSR0                (MTK_DPMAIF_PD_MISC_BASE + 0x0Cu)
#define MTK_DPMAIF_PD_AP_L2RISAR0                (MTK_DPMAIF_PD_MISC_BASE + 0x50u)
#define MTK_DPMAIF_PD_AP_L2RIMR0                 (MTK_DPMAIF_PD_MISC_BASE + 0x54u)
#define MTK_DPMAIF_PD_AP_L2RIMCR0                (MTK_DPMAIF_PD_MISC_BASE + 0x58u)
#define MTK_DPMAIF_PD_AP_L2RIMSR0                (MTK_DPMAIF_PD_MISC_BASE + 0x5Cu)
#define MTK_DPMAIF_PD_AP_IP_BUSY                 (MTK_DPMAIF_PD_MISC_BASE + 0x60u)
#define MTK_DPMAIF_PD_AP_IP_BUSY_MASK            (MTK_DPMAIF_PD_MISC_BASE + 0x64u)

#define MTK_DPMAIF_UL_INT_UNMASK_V1              0x00000001u /* UL Q0 done only */
#define MTK_DPMAIF_DL_INT_UNMASK_V1              0x00000001u /* DL packet done only */
#define MTK_DPMAIF_DL_MTU_V1                     0x00000C08u /* 3080 bytes */
#define MTK_DPMAIF_UL_QUEUE_COUNT                4u

/* Stock MT6789 tx_sw_solution (SMEM ID 42, ccci_dpmaif_hif_init_v1 0x271fc..0x273e8):
 *   +0x000000..+0x00002F: 3 x {rd_idx, wr_idx, rls_idx, drb_cnt=1024}
 *   +0x000030..+0x00C02F: 3 x (1024 * 16B) DRB rings (Q0@+0x30, Q1@+0x4030, Q2@+0x8030)
 *   +0x00C030..+0x4BC02F: 3 x (1024 * 1600B) packet data pools (Q0@+0xC030, Q1@+0x19C030, Q2@+0x32C030) */
#define MTK_DPMAIF_SMEM_UL_Q_CNT                 3u
#define MTK_DPMAIF_SMEM_UL_DRB_CNT               1024u
#define MTK_DPMAIF_SMEM_UL_SLOT_BYTES            1600u
#define MTK_DPMAIF_SMEM_UL_QINFO_BYTES           (MTK_DPMAIF_SMEM_UL_Q_CNT * 16u)
#define MTK_DPMAIF_SMEM_UL_DRB_AREA_BYTES        (MTK_DPMAIF_SMEM_UL_Q_CNT * MTK_DPMAIF_SMEM_UL_DRB_CNT * 16u)
#define MTK_DPMAIF_SMEM_UL_DATA_OFF              (MTK_DPMAIF_SMEM_UL_QINFO_BYTES + MTK_DPMAIF_SMEM_UL_DRB_AREA_BYTES)
#define MTK_DPMAIF_SMEM_UL_MIN_BYTES             (MTK_DPMAIF_SMEM_UL_DATA_OFF + \
                                                  MTK_DPMAIF_SMEM_UL_Q_CNT * MTK_DPMAIF_SMEM_UL_DRB_CNT * MTK_DPMAIF_SMEM_UL_SLOT_BYTES)

/* INFRACFG_AO ConnSys<->MD MCIF EMI remap (wmt_drv.ko:consys_emi_set_remapping_reg 0x5c84..0x5ca0) */
#define MTK_GEN97MD_IFRAO_CONSYS_MCIF_REMAP      0x039Cu
#define MTK_GEN97MD_IFRAO_CONSYS_REMAP_MASK      0x000FFFFFu

/* mtk-scpsys-mt6789.c verified MD1 bus-protect registers */
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN         0x0220u
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1       0x0228u
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_SET     0x02A0u
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_CLR     0x02A4u
#define MTK_GEN97MD_IFRAO_MD1_PROT_STEP0_MASK    (1u << 7)

#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU     0x0B80u
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_SET 0x0B84u
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_CLR 0x0B88u
#define MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1_MCU   0x0B90u
#define MTK_GEN97MD_IFRAO_MD1_PROT_STEP1_MASK    ((1u << 0) | (1u << 10) | (1u << 15))

/* ==================== MT6366 PMIC Rails & PWRAP SWINF2 (UEFI Only) ==================== */

/* MT6789 PWRAP SWINF2 offsets (live-verified on MT6789 by BatteryCore & AudioCore) */
#define MTK_GEN97MD_PWRAP_SWINF2_CMD          0x0880u
#define MTK_GEN97MD_PWRAP_SWINF2_WDATA        0x0884u
#define MTK_GEN97MD_PWRAP_SWINF2_RDATA        0x0894u
#define MTK_GEN97MD_PWRAP_SWINF2_VLDCLR       0x08A4u
#define MTK_GEN97MD_PWRAP_SWINF2_STATUS       0x08A8u
#define MTK_GEN97MD_PWRAP_CMD_WRITE_BIT       (1u << 29)

/* MT6366 buck_vmodem & ldo_vsram_others: 500000 + sel * 6250 uV => 825000 uV = 0x34 */
#define MTK_GEN97MD_MT6366_BUCK_VMODEM_CON0      0x1588u /* bit 0 = enable */
#define MTK_GEN97MD_MT6366_BUCK_VMODEM_ELR0      0x159Eu /* [6:0] = vosel */
#define MTK_GEN97MD_MT6366_BUCK_VMODEM_DBG0      0x15A6u /* [6:0] = da_vosel */
#define MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_CON0    0x1BA6u /* bit 0 = enable */
#define MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_ELR     0x1BC0u /* [6:0] = vosel */
#define MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_DBG0    0x1BF2u /* [6:0] = da_vosel */
#define MTK_GEN97MD_MT6366_VMODEM_825MV_SEL      0x34u
#define MTK_GEN97MD_MT6366_VSRAM_825MV_SEL       0x34u

/* MT6366 SIM LDOs (controlled by MD1 via PMIC/SRCLKEN; read-only telemetry) */
#define MTK_GEN97MD_MT6366_LDO_VSIM1_CON0        0x1D48u
#define MTK_GEN97MD_MT6366_LDO_VSIM1_ELR         0x1E2Cu
#define MTK_GEN97MD_MT6366_LDO_VSIM2_CON0        0x1D5Cu
#define MTK_GEN97MD_MT6366_LDO_VSIM2_ELR         0x1E30u

/* ==================== MT6789 Stock DTBO SIM Wiring (Fragments 43, 48, 49) ==================== */

#define MTK_GEN97MD_GPIO_DIN_BASE                0x0200u /* + (pin/32)*0x10, bit (pin%32) */
#define MTK_GEN97MD_GPIO_SIM1_HOT_PLUG           23u
#define MTK_GEN97MD_GPIO_SIM2_HOT_PLUG           24u
#define MTK_GEN97MD_GPIO_SIM1_SCLK               77u
#define MTK_GEN97MD_GPIO_SIM1_SRST               78u
#define MTK_GEN97MD_GPIO_SIM1_SIO                79u
#define MTK_GEN97MD_GPIO_SIM2_SCLK               80u
#define MTK_GEN97MD_GPIO_SIM2_SRST               81u
#define MTK_GEN97MD_GPIO_SIM2_SIO                82u
#define MTK_GEN97MD_GPIO_FDD_BAND_DETECT_1ST     111u

/* Exact DTBO EINT attributes for IPC_RPC_GET_EINT_ATTR_OP (0x4005) */
#define MTK_GEN97MD_SIM1_EINT_NUM                0u
#define MTK_GEN97MD_SIM1_EINT_DEBOUNCE_MS        10u  /* 0x2710 us / 1000 */
#define MTK_GEN97MD_SIM1_EINT_POLA               0u   /* IRQ_TYPE_LEVEL_LOW (0x8) */
#define MTK_GEN97MD_SIM1_EINT_SENS               1u   /* LEVEL */
#define MTK_GEN97MD_SIM1_EINT_SOCKET             0u
#define MTK_GEN97MD_SIM1_EINT_DEDICATED          0u
#define MTK_GEN97MD_SIM1_EINT_SRCPIN             1u

#define MTK_GEN97MD_SIM2_EINT_NUM                1u
#define MTK_GEN97MD_SIM2_EINT_DEBOUNCE_MS        10u  /* 0x2710 us / 1000 */
#define MTK_GEN97MD_SIM2_EINT_POLA               0u   /* IRQ_TYPE_LEVEL_LOW (0x8) */
#define MTK_GEN97MD_SIM2_EINT_SENS               1u   /* LEVEL */
#define MTK_GEN97MD_SIM2_EINT_SOCKET             0u
#define MTK_GEN97MD_SIM2_EINT_DEDICATED          0u
#define MTK_GEN97MD_SIM2_EINT_SRCPIN             2u

/* ==================== CCIF0 Mailbox Registers (ccif_hif_reg.h) ==================== */

#define MTK_GEN97MD_CCIF_CON                     0x0000u
#define MTK_GEN97MD_CCIF_BUSY                    0x0004u
#define MTK_GEN97MD_CCIF_START                   0x0008u
#define MTK_GEN97MD_CCIF_TCHNUM                  0x000Cu
#define MTK_GEN97MD_CCIF_RCHNUM                  0x0010u
#define MTK_GEN97MD_CCIF_ACK                     0x0014u
#define MTK_GEN97MD_CCIF_IRQ0_MASK               0x0020u
#define MTK_GEN97MD_CCIF_IRQ1_MASK               0x0024u
#define MTK_GEN97MD_CCIF_CHDATA                  0x0100u
#define MTK_GEN97MD_CCIF_SRAM_SIZE               512u
/* Stock ccci_ccif.ko:ccif_hif_fill_rt_header splits the 512B SRAM (AP_CCIF0 + 0x100):
 *   +0x000..+0x0EF: up_header (16B) + md_query_ap_feature (224B) [MD->AP D2H_SRAM]
 *   +0x0F0..+0x0FF: down_header (16B: 0, 0xAC, 1, 0x5555FFFF)     [AP->MD H2D_SRAM]
 *   +0x100..+0x19B: ap_query_md_feature_v2_1 (156B)              [AP->MD H2D_SRAM]
 *   +0x1F4..+0x1FF: "nbtr" (12B)                                 [AP_CCIF0 + 0x2F4] */
#define MTK_GEN97MD_CCIF_H2D_SRAM_HDR_OFF        0x00F0u
#define MTK_GEN97MD_CCIF_H2D_SRAM_DATA_OFF       0x0100u
#define MTK_GEN97MD_CCIF_CON_ARB                 0x00000001u
/* Stock ccci_ccif.ko:ccci_reset_ccif_hw writes "nbtr" + SMEM_USER_RAW_DBM at AP_CCIF0+0x2F4 */
#define MTK_GEN97MD_CCIF_NBTR_MAGIC              0x7274626Eu /* "nbtr" */
#define MTK_GEN97MD_CCIF_NBTR_OFF                0x02F4u     /* +0x2F4 magic, +0x2F8 md_pa, +0x2FC size */

/* CCIF channel indices (ccci_hif_ccif.h) */
#define MTK_GEN97MD_CCIF_CH_RING_Q0              0u  /* Control / HS */
#define MTK_GEN97MD_CCIF_CH_RING_Q1              1u  /* RPC */
#define MTK_GEN97MD_CCIF_CH_RING_Q2              2u  /* MDLog */
#define MTK_GEN97MD_CCIF_CH_RING_Q3              3u  /* Misc */
#define MTK_GEN97MD_CCIF_CH_RING_Q4              4u  /* FS */
#define MTK_GEN97MD_CCIF_CH_RING_Q5              5u  /* AT ttyC0 */
#define MTK_GEN97MD_CCIF_CH_RING_Q6              6u  /* IMS */
#define MTK_GEN97MD_CCIF_CH_RING_Q7              7u  /* Reserved */
#define MTK_GEN97MD_CCIF_CH_RING_Q8              8u  /* Extra */
#define MTK_GEN97MD_CCIF_H2D_SRAM                15u
#define MTK_GEN97MD_CCIF_H2D_EXCEPTION_ACK       16u /* md_cd_exception: 0xc018 -> ch 16 */
#define MTK_GEN97MD_CCIF_H2D_EXCEPTION_CLEARQ    17u
#define MTK_GEN97MD_CCIF_H2D_FORCE_MD_ASSERT     18u
#define MTK_GEN97MD_CCIF_H2D_MPU_FORCE_ASSERT    19u
#define MTK_GEN97MD_CCIF_D2H_SRAM                15u
#define MTK_GEN97MD_CCIF_D2H_EXCEPTION_INIT      16u /* md_ccif_handle_exception: bit 16 (0x10000) */
#define MTK_GEN97MD_CCIF_D2H_EXCEPTION_INIT_DONE 17u
#define MTK_GEN97MD_CCIF_D2H_EXCEPTION_CLEARQ    18u
#define MTK_GEN97MD_CCIF_D2H_EXCEPTION_ALLQ_RST  19u
#define MTK_GEN97MD_CCIF_D2H_DPMAIF_SMEM_TX      23u /* ccci_ccif.ko:ccif_mask_setting bit 23 */

/* ==================== CCCI Header, Ring Buffer & Channels ==================== */

#define MTK_CCCI_RING_GUARD_HEAD         0xEE0000EEu
#define MTK_CCCI_RING_GUARD_TAIL         0xFF0000FFu
#define MTK_CCCI_PKT_HEADER_MAGIC        0xAABBAABBu
#define MTK_CCCI_PKT_FOOTER_MAGIC        0xCCDDEEFFu

#define MTK_CCCI_CH_CONTROL_RX           0u
#define MTK_CCCI_CH_CONTROL_TX           1u
#define MTK_CCCI_CH_SYSTEM_RX            2u
#define MTK_CCCI_CH_SYSTEM_TX            3u
#define MTK_CCCI_CH_UART2_RX             10u /* ttyC0 AT */
#define MTK_CCCI_CH_UART2_TX             12u /* ttyC0 AT */
#define MTK_CCCI_CH_FS_RX                14u
#define MTK_CCCI_CH_FS_TX                15u
#define MTK_CCCI_CH_RPC_RX               32u
#define MTK_CCCI_CH_RPC_TX               33u

/* Control channel message IDs (ccci_fsm_internal.h / port_ctlmsg.c) */
#define MTK_CCCI_CTL_MD_INIT_START_BOOT  0x00000000u
#define MTK_CCCI_CTL_MD_NORMAL_BOOT      0x00000000u
#define MTK_CCCI_CTL_MD_EX               0x00000004u
#define MTK_CCCI_CTL_MD_DRV_VER_ERROR    0x00000005u
#define MTK_CCCI_CTL_MD_EX_REC_OK        0x00000006u
#define MTK_CCCI_CTL_MD_EX_RESUME        0x00000007u
#define MTK_CCCI_CTL_MD_EX_PASS          0x00000008u
#define MTK_CCCI_CTL_MD_BOOT_UP          0x00000201u
#define MTK_CCCI_CTL_MD_BOOT_READY_ID    0x5555FFFFu /* HS1 check token in down_header.reserved */

/* Runtime feature handshake patterns (ccci_modem.h) */
#define MTK_GEN97MD_FEATURE_QUERY_PATTERN     0x49434343u /* "CCCI" */
#define MTK_GEN97MD_AP_FEATURE_QUERY_PATTERN     0x43434349u /* "ICCC" */
#define MTK_CCCI_FEATURE_COUNT           64u
#define MTK_CCCI_SMEM_SIZE_RUNTIME_AP    0x00000800u /* 2 KiB */
#define MTK_CCCI_SMEM_SIZE_RUNTIME_MD    0x00000800u /* 2 KiB */
#define MTK_CCCI_SHARE_MEM_MULTI_MPU     2u

/* CCCI RPC opcodes (port_rpc.h) */
#define MTK_GEN97MD_RPC_API_RESP_ID              0xFFFF0000u
#define MTK_GEN97MD_RPC_OP_GET_TDD_EINT_NUM      0x4001u
#define MTK_GEN97MD_RPC_OP_GET_GPIO_NUM          0x4002u
#define MTK_GEN97MD_RPC_OP_GET_ADC_NUM           0x4003u
#define MTK_GEN97MD_RPC_OP_GET_EMI_CLK_TYPE      0x4004u
#define MTK_GEN97MD_RPC_OP_GET_EINT_ATTR         0x4005u
#define MTK_GEN97MD_RPC_OP_GET_GPIO_VAL          0x4006u
#define MTK_GEN97MD_RPC_OP_GET_ADC_VAL           0x4007u
#define MTK_GEN97MD_RPC_OP_GET_RF_CLK_BUF        0x4008u
#define MTK_GEN97MD_RPC_OP_GET_GPIO_ADC          0x4009u
#define MTK_GEN97MD_RPC_OP_USIM2NFC              0x400Au
#define MTK_GEN97MD_RPC_OP_DSP_EMI_MPU           0x400Bu
#define MTK_GEN97MD_RPC_OP_LHIF_MAPPING          0x400Du
#define MTK_GEN97MD_RPC_OP_DTSI_QUERY            0x400Eu
#define MTK_GEN97MD_RPC_OP_QUERY_AP_PROPERTY     0x400Fu
#define MTK_GEN97MD_RPC_OP_SAR_TABLE_IDX         0x4010u
#define MTK_GEN97MD_RPC_OP_TRNG                  0x4012u
#define MTK_GEN97MD_RPC_OP_QUERY_CARD_TYPE       0x4013u
#define MTK_GEN97MD_RPC_OP_AMMS_DRDI_CTRL        0x4014u
#define MTK_GEN97MD_RPC_OP_MDCAP_AAC_CTL         0x4015u
#define MTK_GEN97MD_RPC_OP_IT                    0x4321u

/* SIM hotplug EINT query types (port_rpc.h) */
#define MTK_GEN97MD_SIM_EINT_NUM                 0u
#define MTK_GEN97MD_SIM_EINT_DEBOUNCE            1u
#define MTK_GEN97MD_SIM_EINT_POLA                2u
#define MTK_GEN97MD_SIM_EINT_SENS                3u
#define MTK_GEN97MD_SIM_EINT_SOCKE               4u
#define MTK_GEN97MD_SIM_EINT_DEDICATEDEN         5u
#define MTK_GEN97MD_SIM_EINT_SRCPIN              6u

/* CCCI FS opcodes (verified 0x1001..0x1025 from MT6789/vendor_a/bin/ccci_fsd) */
#define MTK_MD_FS_OP_RESP_BIT               0xFFFF0000u
#define MTK_MD_FS_OP_OPEN                   0x1001u
#define MTK_MD_FS_OP_SEEK                   0x1002u
#define MTK_MD_FS_OP_READ                   0x1003u
#define MTK_MD_FS_OP_WRITE                  0x1004u
#define MTK_MD_FS_OP_CLOSE                  0x1005u
#define MTK_MD_FS_OP_CLOSEALL               0x1006u
#define MTK_MD_FS_OP_CREATEDIR              0x1007u
#define MTK_MD_FS_OP_REMOVEDIR              0x1008u
#define MTK_MD_FS_OP_GETFILESIZE            0x1009u
#define MTK_MD_FS_OP_GETFOLDERSIZE          0x100Au
#define MTK_MD_FS_OP_RENAME                 0x100Bu
#define MTK_MD_FS_OP_MOVE                   0x100Cu
#define MTK_MD_FS_OP_COUNT                  0x100Du
#define MTK_MD_FS_OP_GETDISKINFO            0x100Eu
#define MTK_MD_FS_OP_DELETE                 0x100Fu
#define MTK_MD_FS_OP_GETATTRIBUTES          0x1010u
#define MTK_MD_FS_OP_OPENHINT               0x1011u
#define MTK_MD_FS_OP_FINDFIRST              0x1012u
#define MTK_MD_FS_OP_FINDNEXT               0x1013u
#define MTK_MD_FS_OP_FINDCLOSE              0x1014u
#define MTK_MD_FS_OP_LOCKFAT                0x1015u
#define MTK_MD_FS_OP_UNLOCKALL              0x1016u
#define MTK_MD_FS_OP_SHUTDOWN               0x1017u
#define MTK_MD_FS_OP_XDELETE                0x1018u
#define MTK_MD_FS_OP_CLEARDISKFLAG          0x1019u
#define MTK_MD_FS_OP_GETDRIVE               0x101Au
#define MTK_MD_FS_OP_GETCLUSTERSIZE         0x101Bu
#define MTK_MD_FS_OP_SETDISKFLAG            0x101Cu
#define MTK_MD_FS_OP_OTP_WRITE              0x101Du
#define MTK_MD_FS_OP_OTP_READ               0x101Eu
#define MTK_MD_FS_OP_OTP_QUERYLEN           0x101Fu
#define MTK_MD_FS_OP_OTP_LOCK               0x1020u
#define MTK_MD_FS_OP_RESTORE                0x1021u
#define MTK_MD_FS_OP_CMPT_READ              0x1022u
#define MTK_MD_FS_OP_GETMD5                 0x1023u
#define MTK_MD_FS_OP_CMPT_WRITE             0x1024u
#define MTK_MD_FS_OP_GETFILEDETAIL          0x1025u

/* Standard MTK FS error codes (port_rpc.h & ccci_fsd) */
#define MTK_MD_FS_NO_ERROR                  0
#define MTK_MD_FS_NO_OP                    (-1)
#define MTK_MD_FS_PARAM_ERROR              (-2)
#define MTK_MD_FS_NO_FEATURE               (-3)
#define MTK_MD_FS_NO_MATCH                 (-4)
#define MTK_MD_FS_FUNC_FAIL                (-5)
#define MTK_MD_FS_FILE_NOT_FOUND           (-9)
#define MTK_MD_FS_PATH_NOT_FOUND           (-19)
#define MTK_MD_FS_ACCESS_DENIED            (-16)
#define MTK_MD_FS_INVALID_HANDLE           (-45)

/* ==================== MBIM 1.0 Standard Protocol Constants ==================== */

#define MTK_MBIM_OPEN_MSG                0x00000001u
#define MTK_MBIM_CLOSE_MSG               0x00000002u
#define MTK_MBIM_COMMAND_MSG             0x00000003u
#define MTK_MBIM_HOST_ERROR_MSG          0x00000004u

#define MTK_MBIM_OPEN_DONE               0x80000001u
#define MTK_MBIM_CLOSE_DONE              0x80000002u
#define MTK_MBIM_COMMAND_DONE            0x80000003u
#define MTK_MBIM_FUNCTION_ERROR_MSG      0x80000004u
#define MTK_MBIM_INDICATE_STATUS_MSG     0x80000007u

#define MTK_MBIM_CMD_QUERY               0u
#define MTK_MBIM_CMD_SET                 1u

#define MTK_MBIM_STATUS_SUCCESS          0u
#define MTK_MBIM_STATUS_BUSY             1u
#define MTK_MBIM_STATUS_FAILURE          2u
#define MTK_MBIM_STATUS_SIM_NOT_INSERTED 3u
#define MTK_MBIM_STATUS_BAD_SIM          4u
#define MTK_MBIM_STATUS_PIN_REQUIRED     5u
#define MTK_MBIM_STATUS_NO_DEVICE_SUPPORT 15u
#define MTK_MBIM_STATUS_INVALID_PARAMETERS 20u

/* UUID_BASIC_CONNECT: a289cc33-bcbb-8b4f-b6b0-133ec2aae6df */
#define MTK_MBIM_CID_DEVICE_CAPS              1u
#define MTK_MBIM_CID_SUBSCRIBER_READY_STATUS  2u
#define MTK_MBIM_CID_RADIO_STATE              3u
#define MTK_MBIM_CID_PIN                      4u
#define MTK_MBIM_CID_PIN_LIST                 5u
#define MTK_MBIM_CID_HOME_PROVIDER            6u
#define MTK_MBIM_CID_PREFERRED_PROVIDERS      7u
#define MTK_MBIM_CID_VISIBLE_PROVIDERS        8u
#define MTK_MBIM_CID_REGISTER_STATE           9u
#define MTK_MBIM_CID_PACKET_SERVICE           10u
#define MTK_MBIM_CID_SIGNAL_STATE             11u
#define MTK_MBIM_CID_CONNECT                  12u
#define MTK_MBIM_CID_PROVISIONED_CONTEXTS     13u
#define MTK_MBIM_CID_IP_CONFIGURATION         15u
#define MTK_MBIM_CID_DEVICE_SERVICES          16u
#define MTK_MBIM_CID_DEVICE_SERVICE_SUBSCRIBE 19u

/* MBIM Subscriber Ready State (USB-IF MBIM 1.0 Table 10-16) */
#define MTK_MBIM_READY_NOT_INITIALIZED        0u
#define MTK_MBIM_READY_INITIALIZED            1u
#define MTK_MBIM_READY_SIM_NOT_INSERTED       2u
#define MTK_MBIM_READY_BAD_SIM                3u
#define MTK_MBIM_READY_FAILURE                4u
#define MTK_MBIM_READY_NOT_ACTIVATED          5u
#define MTK_MBIM_READY_DEVICE_LOCKED          6u

/* MBIM Register State (USB-IF MBIM 1.0 Table 10-58) */
#define MTK_MBIM_REG_UNKNOWN                  0u
#define MTK_MBIM_REG_DEREGISTERED             1u
#define MTK_MBIM_REG_SEARCHING                2u
#define MTK_MBIM_REG_HOME                     3u
#define MTK_MBIM_REG_ROAMING                  4u
#define MTK_MBIM_REG_PARTNER                  5u
#define MTK_MBIM_REG_DENIED                   6u

/* MBIM Data Class flags (USB-IF MBIM 1.0 Table 10-7) */
#define MTK_MBIM_DATA_CLASS_NONE              0x00000000u
#define MTK_MBIM_DATA_CLASS_GPRS              0x00000001u
#define MTK_MBIM_DATA_CLASS_EDGE              0x00000002u
#define MTK_MBIM_DATA_CLASS_UMTS              0x00000004u
#define MTK_MBIM_DATA_CLASS_HSDPA             0x00000008u
#define MTK_MBIM_DATA_CLASS_HSUPA             0x00000010u
#define MTK_MBIM_DATA_CLASS_LTE               0x00000020u

/* MBIM Connect & IP Configuration constants (USB-IF MBIM 1.0 Tables 10-70..10-81) */
#define MTK_MBIM_ACT_CMD_DEACTIVATE           0u
#define MTK_MBIM_ACT_CMD_ACTIVATE             1u

#define MTK_MBIM_ACT_STATE_UNKNOWN            0u
#define MTK_MBIM_ACT_STATE_ACTIVATED          1u
#define MTK_MBIM_ACT_STATE_ACTIVATING         2u
#define MTK_MBIM_ACT_STATE_DEACTIVATED        3u
#define MTK_MBIM_ACT_STATE_DEACTIVATING       4u

#define MTK_MBIM_IP_TYPE_DEFAULT              0u
#define MTK_MBIM_IP_TYPE_IPV4                 1u
#define MTK_MBIM_IP_TYPE_IPV6                 2u
#define MTK_MBIM_IP_TYPE_IPV4V6               3u
#define MTK_MBIM_IP_TYPE_IPV4ANDIPV6          4u

#define MTK_MBIM_IP_AVAIL_ADDR                (1u << 0)
#define MTK_MBIM_IP_AVAIL_GW                  (1u << 1)
#define MTK_MBIM_IP_AVAIL_DNS                 (1u << 2)
#define MTK_MBIM_IP_AVAIL_MTU                 (1u << 3)

/* UUID_MS_BASIC_CONNECT_EXTENSIONS: 3d01dcc5-fef5-4d05-0d3a-bef7058e9aaf (MBIMEx Multi-SIM DSSA) */
#define MTK_MBIM_CID_MS_SYS_CAPS              5u
#define MTK_MBIM_CID_MS_DEVICE_CAPS_V2        6u
#define MTK_MBIM_CID_MS_DEVICE_SLOT_MAPPINGS  7u
#define MTK_MBIM_CID_MS_SLOT_INFO_STATUS      8u

/* MBIM_MS_UICCSLOT_STATE / WWAN_UICCSLOT_STATE (WDK wwan.h) */
#define MTK_MBIM_SLOT_UNKNOWN                 0u
#define MTK_MBIM_SLOT_OFF_EMPTY               1u
#define MTK_MBIM_SLOT_OFF                     2u
#define MTK_MBIM_SLOT_EMPTY                   3u
#define MTK_MBIM_SLOT_NOT_READY               4u
#define MTK_MBIM_SLOT_ACTIVE                  5u
#define MTK_MBIM_SLOT_ERROR                   6u

#endif /* MTK_GEN97MD_REGS_H_ */
