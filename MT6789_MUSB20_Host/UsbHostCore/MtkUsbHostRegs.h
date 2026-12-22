/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Stock-verified MT6789 MUSB20, USB2 Generic T-PHY v2, SC89890H OTG, and
 * USB 2.0 / Bulk-Only Transport (BOT) SCSI register & protocol constants
 * for MediaTek MT6789 Platform.
 *
 * Provenance (zero invented addresses/IDs):
 *   - MT6789/vendor_boot/dtb/0.dts (/soc/usb0@11200000, /soc/usb-phy@11f40000)
 *   - recovery-usb-resources-20261116-001..003 (GICv3 INTID 160, Level-High)
 *   - Stock module disassembly: phy-mtk-tphy.ko, sc8989x_charger.ko, musb_main.ko
 *   - Prior REA libraries: MusbHostStart.c, MusbHostStop.c, MusbPlatformReset.c,
 *     MusbHostPio.c, MusbBulkTxPio.c, MusbBulkRxPio.c, UsbPhyHostLease.c
 */
#ifndef MTK_MUSB20_HOST_REGS_H_
#define MTK_MUSB20_HOST_REGS_H_

#include <stdint.h>

/* ==================== Disjoint Physical MMIO & IRQ (ACPI\SANI000A) ==================== */

#define MTK_MUSB20_PA_MUSB              0x11200000u
#define MTK_MUSB20_SZ_MUSB              0x00010000u
#define MTK_MUSB20_PA_TPHY              0x11F40000u
#define MTK_MUSB20_SZ_TPHY              0x00010000u
#define MTK_MUSB20_IRQ_GIC              160u /* SPI 128 (0x80) + 32, Level-High */

/* ==================== MT6789 MUSB20 Controller Registers (0x11200000) ==================== */

#define MTK_MUSB20_FADDR               0x0000u
#define MTK_MUSB20_POWER               0x0001u
#define MTK_MUSB20_INTRTX              0x0002u /* 16-bit W1C on MT6789 */
#define MTK_MUSB20_INTRRX              0x0004u /* 16-bit W1C on MT6789 */
#define MTK_MUSB20_INTRTXE             0x0006u /* 16-bit */
#define MTK_MUSB20_INTRRXE             0x0008u /* 16-bit */
#define MTK_MUSB20_INTRUSB             0x000Au /* 8-bit W1C */
#define MTK_MUSB20_INTRUSBE            0x000Bu /* 8-bit */
#define MTK_MUSB20_FRAME               0x000Cu /* 16-bit */
#define MTK_MUSB20_INDEX               0x000Eu /* 8-bit */
#define MTK_MUSB20_TESTMODE            0x000Fu /* standard; MTK force-host reg is 0x74 */

/* Indexed Endpoint Registers (selected via MTK_MUSB20_INDEX) */
#define MTK_MUSB20_TXMAXP              0x0010u /* 16-bit */
#define MTK_MUSB20_CSR0                0x0012u /* 16-bit (EP0) */
#define MTK_MUSB20_TXCSR               0x0012u /* 16-bit (EP1..15) */
#define MTK_MUSB20_RXMAXP              0x0014u /* 16-bit */
#define MTK_MUSB20_RXCSR               0x0016u /* 16-bit */
#define MTK_MUSB20_COUNT0              0x0018u /* 8-bit (EP0) */
#define MTK_MUSB20_RXCOUNT             0x0018u /* 16-bit (EP1..15) */
#define MTK_MUSB20_TYPE0               0x001Au /* 8-bit (EP0) */
#define MTK_MUSB20_TXTYPE              0x001Au /* 8-bit (EP1..15) */
#define MTK_MUSB20_NAKLIMIT0           0x001Bu /* 8-bit (EP0) */
#define MTK_MUSB20_TXINTERVAL          0x001Bu /* 8-bit (EP1..15) */
#define MTK_MUSB20_RXTYPE              0x001Cu /* 8-bit */
#define MTK_MUSB20_RXINTERVAL          0x001Du /* 8-bit */

/* FIFO Windows: EP n is at 0x20 + 4*n */
#define MTK_MUSB20_FIFO_BASE           0x0020u
#define MTK_MUSB20_FIFO(ep)            (MTK_MUSB20_FIFO_BASE + 4u * (uint32_t)(ep))

/* Additional Control & Dynamic FIFO Registers */
#define MTK_MUSB20_DEVCTL              0x0060u /* 8-bit */
#define MTK_MUSB20_TXFIFOSZ            0x0062u /* 8-bit ([4]=DPB double-packet buffer, [3:0]=log2(sz/8)) */
#define MTK_MUSB20_RXFIFOSZ            0x0063u /* 8-bit */
#define MTK_MUSB20_FIFOSZ_DPB          0x10u   /* Enable double-packet buffering (2x FIFO bank) */
#define MTK_MUSB20_TXFIFOADD           0x0064u /* 16-bit (units of 8 bytes) */
#define MTK_MUSB20_RXFIFOADD           0x0066u /* 16-bit (units of 8 bytes) */
#define MTK_MUSB20_FIFO_RAM_BYTES      8192u   /* MT6789 MUSB20 total dynamic FIFO RAM */
#define MTK_MUSB20_HWVERS              0x006Cu /* 16-bit */
#define MTK_MUSB20_MTK_TESTMODE        0x0074u /* 8/16-bit MTK platform test/host-force */
#define MTK_MUSB20_RXTOG               0x0080u /* 32-bit MTK RX data toggle */
#define MTK_MUSB20_TXTOG               0x0084u /* 32-bit MTK TX data toggle */
#define MTK_MUSB20_L1INTM              0x00A4u /* 32-bit MTK Level-1 interrupt mask */
#define MTK_MUSB20_L1INTS              0x00A0u /* 32-bit MTK Level-1 interrupt status */

/* MT6789 MUSB20 HSDMA Engine Registers (8 channels, stride 0x10, 0x200..0x27C) */
#define MTK_MUSB20_DMA_INTR            0x0200u /* 8-bit W1C channel IRQ status */
#define MTK_MUSB20_DMA_CNTL_BASE       0x0204u /* stride 0x10 up to 0x274 */
#define MTK_MUSB20_DMA_CNTL_END        0x0274u
#define MTK_MUSB20_DMA_CNTL(ch)        (0x0204u + 0x10u * (uint32_t)(ch))
#define MTK_MUSB20_DMA_ADDR(ch)        (0x0208u + 0x10u * (uint32_t)(ch))
#define MTK_MUSB20_DMA_COUNT(ch)       (0x020Cu + 0x10u * (uint32_t)(ch))
#define MTK_MUSB20_DMA_CNTL_EN         (1u << 0)
#define MTK_MUSB20_DMA_CNTL_DIR_TX     (1u << 1) /* 1=RAM->FIFO (TX), 0=FIFO->RAM (RX) */
#define MTK_MUSB20_DMA_CNTL_MODE1      (1u << 2) /* 1=multi-packet Mode 1, 0=single-packet Mode 0 */
#define MTK_MUSB20_DMA_CNTL_IRQ_EN     (1u << 3)
#define MTK_MUSB20_DMA_CNTL_EP_SHIFT   4u        /* [7:4] = endpoint number */
#define MTK_MUSB20_DMA_CNTL_BUSERR     (1u << 8)
#define MTK_MUSB20_DMA_CNTL_BURST_INCR16 (3u << 9) /* [10:9] = 3 (INCR16 AXI burst) */

/* QoS chunked scheduler quantum & dedicated display Bulk TX endpoint slot */
#define MTK_MUSB20_DISP_TX_EP          12u     /* Dedicated 2x512B double-buffered Bulk TX FIFO */
#define MTK_MUSB20_QOS_BULK_SLICE_BYTES 16384u /* 16 KiB (~0.5 ms HS) slice releases HwLock for HID/Display */

/* Multipoint Target Address Registers: EP n stride 8 bytes */
#define MTK_MUSB20_TXFUNCADDR(ep)      (0x0480u + 8u * (uint32_t)(ep))
#define MTK_MUSB20_TXHUBADDR(ep)       (0x0482u + 8u * (uint32_t)(ep))
#define MTK_MUSB20_RXFUNCADDR(ep)      (0x0484u + 8u * (uint32_t)(ep))
#define MTK_MUSB20_RXHUBADDR(ep)       (0x0486u + 8u * (uint32_t)(ep))

/* MUSB MTK L1INT bits (0xA0 L1INTS / 0xA4 L1INTM) */
#define MTK_MUSB20_L1_TX               0x01u
#define MTK_MUSB20_L1_RX               0x02u
#define MTK_MUSB20_L1_USBCOM           0x04u
#define MTK_MUSB20_L1_HOST_IRQ_MASK    (MTK_MUSB20_L1_RX | MTK_MUSB20_L1_USBCOM)
#define MTK_MUSB20_INTRRXE_SLOTS       0x0FFCu /* EP2..EP11 Interrupt IN slots only */

/* MUSB MTK SWRST / ULPI_REG_DATA bits (0x74) */
#define MTK_MUSB20_SWRST_DISUSBRESET   0x01u
#define MTK_MUSB20_SWRST_SWRST         0x02u
#define MTK_MUSB20_SWRST_UNDO_SRPFIX   0x08u
#define MTK_MUSB20_SWRST_NOISE_STILL   0x80u

/* MUSB POWER bits (0x01, mtk_musb_reg.h: bit0=ENSUSPEND, bit1=SUSPENDM) */
#define MTK_MUSB20_POWER_ENSUSPEND     0x01u
#define MTK_MUSB20_POWER_SUSPENDM      0x01u /* Legacy alias matching MtkMusb20HostCore 0.1.0.1..4 */
#define MTK_MUSB20_POWER_RESUME        0x04u
#define MTK_MUSB20_POWER_RESET         0x08u
#define MTK_MUSB20_POWER_HSMODE        0x10u
#define MTK_MUSB20_POWER_HSENAB        0x20u
#define MTK_MUSB20_POWER_SOFTCONN      0x40u

/* MUSB INTRUSB bits (0x0A / 0x0B) */
#define MTK_MUSB20_INTR_SUSPEND        0x01u
#define MTK_MUSB20_INTR_RESUME         0x02u
#define MTK_MUSB20_INTR_BABBLE         0x04u
#define MTK_MUSB20_INTR_SOF            0x08u
#define MTK_MUSB20_INTR_CONNECT        0x10u
#define MTK_MUSB20_INTR_DISCONNECT     0x20u
#define MTK_MUSB20_INTR_SESSREQ        0x40u
#define MTK_MUSB20_INTR_VBUSERROR      0x80u

/* MUSB DEVCTL bits (0x60) */
#define MTK_MUSB20_DEVCTL_SESSION      0x01u
#define MTK_MUSB20_DEVCTL_HR           0x02u
#define MTK_MUSB20_DEVCTL_HM           0x04u /* Host Mode active */
#define MTK_MUSB20_DEVCTL_VBUS_MASK    0x18u
#define MTK_MUSB20_DEVCTL_LSDEV        0x20u
#define MTK_MUSB20_DEVCTL_FSDEV        0x40u
#define MTK_MUSB20_DEVCTL_BDEVICE      0x80u

/* MUSB EP0 CSR0 Host bits (0x12, verified against MusbHostPio.c) */
#define MTK_MUSB20_CSR0_RXPKTRDY       0x0001u
#define MTK_MUSB20_CSR0_TXPKTRDY       0x0002u
#define MTK_MUSB20_CSR0_RXSTALL        0x0004u
#define MTK_MUSB20_CSR0_SETUPPKT       0x0008u
#define MTK_MUSB20_CSR0_ERROR          0x0010u
#define MTK_MUSB20_CSR0_REQPKT         0x0020u
#define MTK_MUSB20_CSR0_STATUSPKT      0x0040u
#define MTK_MUSB20_CSR0_NAKTIMEOUT     0x0080u
#define MTK_MUSB20_CSR0_FLUSHFIFO      0x0100u
#define MTK_MUSB20_CSR0_DISPING        0x0800u
#define MTK_MUSB20_CSR0_H_SETUP        0x080Au /* Stock MusbHostPio.c SETUP command */
#define MTK_MUSB20_CSR0_H_IN           0x0020u /* REQPKT */
#define MTK_MUSB20_CSR0_H_OUT          0x0002u /* TXPKTRDY */
#define MTK_MUSB20_CSR0_H_STATUS_IN    0x0060u /* STATUSPKT | REQPKT */
#define MTK_MUSB20_CSR0_H_STATUS_OUT   0x0042u /* STATUSPKT | TXPKTRDY */

/* MUSB Bulk TXCSR Host bits (0x12, verified against MusbBulkTxPio.c) */
#define MTK_MUSB20_TXCSR_TXPKTRDY      0x0001u
#define MTK_MUSB20_TXCSR_FIFONOTEMPTY  0x0002u
#define MTK_MUSB20_TXCSR_H_ERROR       0x0004u
#define MTK_MUSB20_TXCSR_FLUSHFIFO     0x0008u
#define MTK_MUSB20_TXCSR_H_RXSTALL     0x0020u
#define MTK_MUSB20_TXCSR_H_NAKTIMEOUT  0x0080u
#define MTK_MUSB20_TXCSR_H_ISSUE       0x00A7u /* Exact stock MusbBulkTxPio.c write */

/* MUSB Bulk/Interrupt RXCSR Host bits (0x16, verified against MusbBulkRxPio.c & MusbHostInterruptIn.c) */
#define MTK_MUSB20_RXCSR_RXPKTRDY      0x0001u
#define MTK_MUSB20_RXCSR_H_ERROR       0x0004u
#define MTK_MUSB20_RXCSR_H_NAKTIMEOUT  0x0008u
#define MTK_MUSB20_RXCSR_FLUSHFIFO     0x0010u
#define MTK_MUSB20_RXCSR_H_REQPKT      0x0020u
#define MTK_MUSB20_RXCSR_H_RXSTALL     0x0040u
#define MTK_MUSB20_RXCSR_INCOMPRX      0x0100u
#define MTK_MUSB20_RXCSR_H_INT_REQPKT  0x1020u /* Stock MusbHostInterruptIn.c: DISNYET/int-mode | REQPKT */
#define MTK_MUSB20_RXCSR_CLEAR_KEEP    0x004Du /* Preserves W0C bits when clearing RXPKTRDY */

/* Dedicated hardware RX slots for async Interrupt IN endpoints (EP2..EP11, 64B each) */
#define MTK_MUSB20_INT_SLOT_FIRST      2u
#define MTK_MUSB20_INT_SLOT_LAST       11u
#define MTK_MUSB20_INT_SLOT_COUNT      10u

/* MUSB TYPE0 / TXTYPE / RXTYPE speed & protocol encodings */
#define MTK_MUSB20_SPEED_HIGH          0x40u
#define MTK_MUSB20_SPEED_FULL          0x80u
#define MTK_MUSB20_SPEED_LOW           0xC0u
#define MTK_MUSB20_PROTO_BULK          0x20u
#define MTK_MUSB20_PROTO_INT           0x30u

/* ==================== MT6789 USB2 Generic T-PHY v2 (0x11F40000) ==================== */

#define MTK_MUSB20_TPHY_U2_BANK_OFF         0x0300u /* UsbBoard.c & phy-mtk-tphy.ko: com = +0x300 */
#define MTK_MUSB20_TPHY_USBPHYACR0          0x0300u /* PA0_RG_USB20_INTR_EN = bit 5 */
#define MTK_MUSB20_TPHY_USBPHYACR1          0x0304u /* VRT_SEL [14:12], TERM_SEL [10:8] */
#define MTK_MUSB20_TPHY_USBPHYACR5          0x0314u /* HS_100U_U3_EN = bit 11 */
#define MTK_MUSB20_TPHY_USBPHYACR6          0x0318u /* REV6 [31:30], REV4 [28], BC11 [23], VBUSCMP [20], DISCTH [7:4], SQTH [3:0] */
#define MTK_MUSB20_TPHY_U2PHYACR4           0x0320u /* P2C_U2_GPIO_CTR_MSK [9:8] */
#define MTK_MUSB20_TPHY_U2PHYDCR0           0x0360u
#define MTK_MUSB20_TPHY_U2PHYDTM0           0x0368u
#define MTK_MUSB20_TPHY_U2PHYDTM1           0x036Cu

#define MTK_MUSB20_TPHY_ACR0_INTR_EN        (1u << 5)
#define MTK_MUSB20_TPHY_ACR1_VRT_MASK       (0x7u << 12)
#define MTK_MUSB20_TPHY_ACR1_VRT(x)         (((uint32_t)(x) & 0x7u) << 12)
#define MTK_MUSB20_TPHY_ACR1_TERM_MASK      (0x7u << 8)
#define MTK_MUSB20_TPHY_ACR1_TERM(x)        (((uint32_t)(x) & 0x7u) << 8)
#define MTK_MUSB20_TPHY_ACR5_HS_100U_U3_EN  (1u << 11)
#define MTK_MUSB20_TPHY_ACR6_REV6_MASK      (0x3u << 30)
#define MTK_MUSB20_TPHY_ACR6_REV6(x)        (((uint32_t)(x) & 0x3u) << 30)
#define MTK_MUSB20_TPHY_ACR6_REV4           (1u << 28)
#define MTK_MUSB20_TPHY_ACR6_BC11_SW_EN     (1u << 23)
#define MTK_MUSB20_TPHY_ACR6_OTG_VBUSCMP_EN (1u << 20)
#define MTK_MUSB20_TPHY_ACR6_DISCTH_MASK    (0xFu << 4)
#define MTK_MUSB20_TPHY_ACR6_DISCTH(x)      (((uint32_t)(x) & 0xFu) << 4)
#define MTK_MUSB20_TPHY_ACR6_SQTH_MASK      0x0Fu
#define MTK_MUSB20_TPHY_ACR6_SQTH(x)        ((uint32_t)(x) & 0x0Fu)
#define MTK_MUSB20_TPHY_ACR4_GPIO_CTR_MSK   0x0300u
#define MTK_MUSB20_TPHY_DTM0_FORCE_UART_EN  (1u << 26)
#define MTK_MUSB20_TPHY_DTM0_FORCE_SUSPENDM (1u << 18)
#define MTK_MUSB20_TPHY_DTM0_RG_SUSPENDM    (1u << 3)
/* Exact ~(P2C_RG_XCVRSEL | P2C_RG_DATAIN | P2C_DTM0_PART_MASK) from phy-mtk-tphy.ko 0xff41c30b */
#define MTK_MUSB20_TPHY_DTM0_CLEAR_HOST_MSK 0x00BE3CF4u
#define MTK_MUSB20_TPHY_DTM1_RG_UART_EN     (1u << 16)
#define MTK_MUSB20_TPHY_DTM1_RG_VBUSVALID   (1u << 5)
#define MTK_MUSB20_TPHY_DTM1_RG_SESSEND     (1u << 4)
#define MTK_MUSB20_TPHY_DTM1_RG_AVALID      (1u << 2)

/* ==================== USB 2.0 Standard & Mass Storage BOT (BBB) ==================== */

#define MTK_MUSB20_REQ_GET_STATUS       0x00u
#define MTK_MUSB20_REQ_CLEAR_FEATURE    0x01u
#define MTK_MUSB20_REQ_SET_ADDRESS      0x05u
#define MTK_MUSB20_REQ_GET_DESCRIPTOR   0x06u
#define MTK_MUSB20_REQ_SET_CONFIG       0x09u
#define MTK_MUSB20_REQ_BOT_GET_MAX_LUN  0xFEu
#define MTK_MUSB20_REQ_BOT_RESET        0xFFu

#define MTK_MUSB20_DESC_DEVICE          0x01u
#define MTK_MUSB20_DESC_CONFIG          0x02u
#define MTK_MUSB20_DESC_STRING          0x03u
#define MTK_MUSB20_DESC_INTERFACE       0x04u
#define MTK_MUSB20_DESC_ENDPOINT        0x05u

#define MTK_MUSB20_CLASS_MASS_STORAGE   0x08u
#define MTK_MUSB20_SUBCLASS_SCSI        0x06u
#define MTK_MUSB20_PROTO_BBB            0x50u

#define MTK_MUSB20_BOT_CBW_SIGNATURE        0x43425355u /* "USBC" */
#define MTK_MUSB20_BOT_CSW_SIGNATURE        0x53425355u /* "USBS" */
#define MTK_MUSB20_BOT_CBW_SIZE             31u
#define MTK_MUSB20_BOT_CSW_SIZE             13u
#define MTK_MUSB20_BOT_FLAG_DATA_IN         0x80u
#define MTK_MUSB20_BOT_FLAG_DATA_OUT        0x00u

/* SCSI Primary / Block Commands */
#define MTK_MUSB20_SCSI_TEST_UNIT_READY     0x00u
#define MTK_MUSB20_SCSI_REQUEST_SENSE       0x03u
#define MTK_MUSB20_SCSI_INQUIRY             0x12u
#define MTK_MUSB20_SCSI_READ_CAPACITY_10    0x25u
#define MTK_MUSB20_SCSI_READ_10             0x28u
#define MTK_MUSB20_SCSI_WRITE_10            0x2Au

/* ==================== OTG 5V Boost Electrical Safety Thresholds ==================== */

#define MTK_MUSB20_OTG_MIN_SOC_PCT          10u   /* Refuse 5V OTG boost below 10% SOC */
#define MTK_MUSB20_OTG_MIN_VBAT_MV          3500u /* Refuse 5V OTG boost below 3500 mV */
#define SC89890H_REG03            0x03u
#define SC89890H_REG0A            0x0Au
#define SC89890H_REG03_WD_RST     0x40u
#define SC89890H_REG03_OTG_CFG    0x20u
#define SC89890H_REG03_CHG_CFG    0x10u
#define SC89890H_REG0A_5V15_1A2   0xC3u /* Stock 0.dts + live recovery trace verified */

#endif /* MTK_MUSB20_HOST_REGS_H_ */
