/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MT6789 (MT6789) USB Host & Mass Storage (BOT/SCSI) Core.
 * Zero libc dependencies, strict bounds checks, ASan/UBSan clean.
 */
#include "MtkUsbHostCore.h"

/* ==================== Freestanding Helpers ==================== */

static void u_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0; i < n; ++i) p[i] = 0u;
}

static void u_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0; i < n; ++i) d[i] = s[i];
}

static uint16_t rd_le16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_be32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)((v >> 24) & 0xFFu);
  p[1] = (uint8_t)((v >> 16) & 0xFFu);
  p[2] = (uint8_t)((v >> 8) & 0xFFu);
  p[3] = (uint8_t)(v & 0xFFu);
}

static uint8_t m_r8(const MTK_MUSB20_HOST_OPS *ops, uint32_t off) {
  return ops->read8(ops->ctx, MTK_MUSB20_BANK_MUSB, off);
}
static uint16_t m_r16(const MTK_MUSB20_HOST_OPS *ops, uint32_t off) {
  return ops->read16(ops->ctx, MTK_MUSB20_BANK_MUSB, off);
}
static uint32_t m_r32(const MTK_MUSB20_HOST_OPS *ops, uint32_t off) {
  return ops->read32(ops->ctx, MTK_MUSB20_BANK_MUSB, off);
}
static void m_w8(const MTK_MUSB20_HOST_OPS *ops, uint32_t off, uint8_t v) {
  ops->write8(ops->ctx, MTK_MUSB20_BANK_MUSB, off, v);
}
static void m_w16(const MTK_MUSB20_HOST_OPS *ops, uint32_t off, uint16_t v) {
  ops->write16(ops->ctx, MTK_MUSB20_BANK_MUSB, off, v);
}
static void m_w32(const MTK_MUSB20_HOST_OPS *ops, uint32_t off, uint32_t v) {
  ops->write32(ops->ctx, MTK_MUSB20_BANK_MUSB, off, v);
}
static uint32_t p_r32(const MTK_MUSB20_HOST_OPS *ops, uint32_t off) {
  return ops->read32(ops->ctx, MTK_MUSB20_BANK_TPHY, off);
}
static void p_w32(const MTK_MUSB20_HOST_OPS *ops, uint32_t off, uint32_t v) {
  ops->write32(ops->ctx, MTK_MUSB20_BANK_TPHY, off, v);
}
static void udelay(const MTK_MUSB20_HOST_OPS *ops, uint32_t us) {
  if (ops && ops->delay_us && us > 0u) ops->delay_us(ops->ctx, us);
}

static int ops_valid(const MTK_MUSB20_HOST_OPS *ops) {
  return ops && ops->read8 && ops->read16 && ops->read32 &&
         ops->write8 && ops->write16 && ops->write32 && ops->delay_us;
}

static uint8_t speed_to_musb_bits(uint8_t speed) {
  if (speed == MTK_MUSB20_SPD_HIGH) return MTK_MUSB20_SPEED_HIGH;
  if (speed == MTK_MUSB20_SPD_LOW)  return MTK_MUSB20_SPEED_LOW;
  return MTK_MUSB20_SPEED_FULL;
}

/* ==================== 1. Init & Electrical OTG Safety ==================== */

void MtkMusb20HostStateInit(MTK_MUSB20_HOST_STATE *st) {
  if (!st) return;
  u_zero(st, sizeof(*st));
  st->csw_tag_seq = 1u;
}

MTK_MUSB20_OTG_DENY_REASON MtkMusb20OtgEvaluateSafety(const MTK_MUSB20_OTG_SAFETY_INPUT *in) {
  if (!in) return MTK_MUSB20_OTG_DENY_QUARANTINED;
  if (in->charger_quarantined) return MTK_MUSB20_OTG_DENY_QUARANTINED;
  if (in->charger_fault)       return MTK_MUSB20_OTG_DENY_CHG_FAULT;
  if (in->jeita_fault)         return MTK_MUSB20_OTG_DENY_JEITA_FAULT;
  if (in->ext_vbus_present)    return MTK_MUSB20_OTG_DENY_EXT_VBUS;
  if (in->soc_pct < MTK_MUSB20_OTG_MIN_SOC_PCT)   return MTK_MUSB20_OTG_DENY_LOW_SOC;
  if (in->vbat_mv < MTK_MUSB20_OTG_MIN_VBAT_MV)   return MTK_MUSB20_OTG_DENY_LOW_VBAT;
  return MTK_MUSB20_OTG_ALLOW;
}

/* ==================== 2. Read-Only Probe ==================== */

int MtkMusb20HostProbeReadOnly(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_PROBE_INFO *out) {
  if (!ops_valid(ops) || !out) return 0;
  u_zero(out, sizeof(*out));
  out->musb_hwvers   = m_r16(ops, MTK_MUSB20_HWVERS);
  out->musb_power    = m_r8(ops, MTK_MUSB20_POWER);
  out->musb_devctl   = m_r8(ops, MTK_MUSB20_DEVCTL);
  out->musb_intrusb  = m_r8(ops, MTK_MUSB20_INTRUSB);
  out->musb_intrusbe = m_r8(ops, MTK_MUSB20_INTRUSBE);
  out->musb_intrtxe  = m_r16(ops, MTK_MUSB20_INTRTXE);
  out->musb_intrrxe  = m_r16(ops, MTK_MUSB20_INTRRXE);
  out->musb_l1intm   = m_r32(ops, MTK_MUSB20_L1INTM);
  out->tphy_dtm0     = p_r32(ops, MTK_MUSB20_TPHY_U2PHYDTM0);
  out->tphy_dtm1     = p_r32(ops, MTK_MUSB20_TPHY_U2PHYDTM1);
  return 1;
}

/* ==================== 3. MT6789 MUSB + T-PHY Host Lifecycle ==================== */

static void musb_platform_reset(const MTK_MUSB20_HOST_OPS *ops) {
  uint32_t off, v32;
  uint16_t v16;
  /* Exact stock MusbPlatformReset.c order */
  for (off = MTK_MUSB20_DMA_CNTL_BASE; off <= MTK_MUSB20_DMA_CNTL_END; off += 0x10u) {
    m_w16(ops, off, 0u);
  }
  v32 = m_r32(ops, MTK_MUSB20_DMA_CNTL_BASE);
  m_w32(ops, MTK_MUSB20_DMA_CNTL_BASE, v32 | 0x0600u);
  v32 = m_r32(ops, MTK_MUSB20_DMA_CNTL_BASE);
  m_w32(ops, MTK_MUSB20_DMA_CNTL_BASE, v32 | 0x4000u);
  v16 = m_r16(ops, MTK_MUSB20_MTK_TESTMODE);
  m_w16(ops, MTK_MUSB20_MTK_TESTMODE, (uint16_t)(v16 | 0x0003u));
}

static void musb_program_host_fifos(const MTK_MUSB20_HOST_OPS *ops) {
  uint8_t ep;
  /* Double-buffered High-Speed QoS FIFO map inside MT6789 8,192 B FIFO RAM:
   *   EP0           : [0x0000..0x0007]   64 B (Control)
   *   EP1  TX       : [0x0008..0x0087] 1024 B (2x512 B DPB Bulk/Int OUT)
   *   EP1  RX       : [0x0088..0x0107] 1024 B (2x512 B DPB Bulk IN)
   *   EP2..EP11 RX  : [0x0108..0x0157]  640 B (10 x 64 B Async HID/Hub Interrupt IN)
   *   EP12 TX       : [0x0158..0x01D7] 1024 B (2x512 B DPB Display Stream Bulk OUT)
   * Total dynamic FIFO used: 3,776 B / 8,192 B (zero overlap, 4,416 B headroom).
   */
  m_w8(ops, MTK_MUSB20_INDEX, 1u);
  m_w8(ops, MTK_MUSB20_TXFIFOSZ, (uint8_t)(MTK_MUSB20_FIFOSZ_DPB | 6u));
  m_w16(ops, MTK_MUSB20_TXFIFOADD, 0x0008u);
  m_w8(ops, MTK_MUSB20_RXFIFOSZ, (uint8_t)(MTK_MUSB20_FIFOSZ_DPB | 6u));
  m_w16(ops, MTK_MUSB20_RXFIFOADD, 0x0088u);

  for (ep = MTK_MUSB20_INT_SLOT_FIRST; ep <= MTK_MUSB20_INT_SLOT_LAST; ++ep) {
    uint16_t addr = (uint16_t)(0x0108u + (uint16_t)(ep - MTK_MUSB20_INT_SLOT_FIRST) * 8u);
    m_w8(ops, MTK_MUSB20_INDEX, ep);
    m_w8(ops, MTK_MUSB20_RXFIFOSZ, 3u);
    m_w16(ops, MTK_MUSB20_RXFIFOADD, addr);
  }

  m_w8(ops, MTK_MUSB20_INDEX, MTK_MUSB20_DISP_TX_EP);
  m_w8(ops, MTK_MUSB20_TXFIFOSZ, (uint8_t)(MTK_MUSB20_FIFOSZ_DPB | 6u));
  m_w16(ops, MTK_MUSB20_TXFIFOADD, 0x0158u);

  m_w8(ops, MTK_MUSB20_INDEX, 0u);
}

static void record_host_evt(MTK_MUSB20_HOST_STATE *st, uint8_t intrusb, uint8_t devctl,
                            uint8_t power, uint8_t prev_conn, uint8_t new_conn) {
  MTK_MUSB20_EVT_ENTRY *e = &st->evt_ring[st->evt_count & (MTK_MUSB20_EVT_RING_LEN - 1u)];
  e->intrusb = intrusb;
  e->devctl  = devctl;
  e->power   = power;
  e->flags   = (uint8_t)((prev_conn ? 1u : 0u) | (new_conn ? 2u : 0u));
  st->evt_count++;
}

int MtkMusb20HostStart(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st) {
  uint32_t acr0, acr1, acr5, acr6, acr4, dtm0, dtm1;
  uint8_t tm, devctl;
  if (!ops_valid(ops) || !st) return 0;

  /* 1. Clear gadget SOFTCONN, stop active host session, and quiesce DMA/QMU */
  m_w8(ops, MTK_MUSB20_POWER, 0u);
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  m_w8(ops, MTK_MUSB20_DEVCTL, (uint8_t)(devctl & ~MTK_MUSB20_DEVCTL_SESSION));
  musb_platform_reset(ops);

  /* 2. Stock generic-disable + W1C clear + mask L1INTM (PIO polling mode, zero GIC storm) */
  m_w32(ops, MTK_MUSB20_L1INTM, 0u);
  m_w8(ops, MTK_MUSB20_INTRUSBE, 0u);
  m_w16(ops, MTK_MUSB20_INTRTXE, 0u);
  m_w16(ops, MTK_MUSB20_INTRRXE, 0u);
  m_w16(ops, MTK_MUSB20_INTRRX, 0xFFFFu);
  m_w16(ops, MTK_MUSB20_INTRTX, 0xFFFFu);
  m_w8(ops, MTK_MUSB20_INTRUSB, 0xFFu);

  /* 3. Snapshot T-PHY registers and run stock u2_phy_instance_init + power_on + 0.dts host tuning
   *    (verified from phy-mtk-tphy.ko + MT6789/vendor_boot/dtb/0.dts:
   *     eye-vrt=4, eye-term=4, rev4=1, rx_sqth=5, discth=7) */
  acr0 = p_r32(ops, MTK_MUSB20_TPHY_USBPHYACR0);
  acr1 = p_r32(ops, MTK_MUSB20_TPHY_USBPHYACR1);
  acr5 = p_r32(ops, MTK_MUSB20_TPHY_USBPHYACR5);
  acr6 = p_r32(ops, MTK_MUSB20_TPHY_USBPHYACR6);
  acr4 = p_r32(ops, MTK_MUSB20_TPHY_U2PHYACR4);
  dtm0 = p_r32(ops, MTK_MUSB20_TPHY_U2PHYDTM0);
  dtm1 = p_r32(ops, MTK_MUSB20_TPHY_U2PHYDTM1);

  st->phy_saved_acr0 = acr0;
  st->phy_saved_acr1 = acr1;
  st->phy_saved_acr5 = acr5;
  st->phy_saved_acr6 = acr6;
  st->phy_saved_acr4 = acr4;
  st->phy_saved_dtm0 = dtm0;
  st->phy_saved_dtm1 = dtm1;

  p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR0, acr0 | MTK_MUSB20_TPHY_ACR0_INTR_EN);
  p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR1,
        (acr1 & ~(MTK_MUSB20_TPHY_ACR1_VRT_MASK | MTK_MUSB20_TPHY_ACR1_TERM_MASK)) |
        MTK_MUSB20_TPHY_ACR1_VRT(4u) | MTK_MUSB20_TPHY_ACR1_TERM(4u));
  p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR5, acr5 & ~MTK_MUSB20_TPHY_ACR5_HS_100U_U3_EN);

  /* Exact u2_phy_instance_power_on DTM0/DTM1/ACR4 reset & UTMI release */
  dtm0 |= MTK_MUSB20_TPHY_DTM0_FORCE_SUSPENDM;
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM0, dtm0);
  dtm0 &= ~MTK_MUSB20_TPHY_DTM0_RG_SUSPENDM;
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM0, dtm0);
  dtm0 |= MTK_MUSB20_TPHY_DTM0_RG_SUSPENDM;
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM0, dtm0);
  udelay(ops, 30u);

  dtm0 &= ~(MTK_MUSB20_TPHY_DTM0_FORCE_SUSPENDM | MTK_MUSB20_TPHY_DTM0_RG_SUSPENDM | MTK_MUSB20_TPHY_DTM0_FORCE_UART_EN);
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM0, dtm0);
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM1, dtm1 & ~MTK_MUSB20_TPHY_DTM1_RG_UART_EN);
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYACR4, acr4 & ~MTK_MUSB20_TPHY_ACR4_GPIO_CTR_MSK);
  dtm0 &= ~(MTK_MUSB20_TPHY_DTM0_FORCE_SUSPENDM | MTK_MUSB20_TPHY_DTM0_CLEAR_HOST_MSK);
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM0, dtm0);

  /* Disable BC1.1 switch on DP/DM, enable OTG VBUS comparator, set 0.dts DISCTH=7 & SQTH=5 & REV4/6 */
  acr6 &= ~(MTK_MUSB20_TPHY_ACR6_BC11_SW_EN | MTK_MUSB20_TPHY_ACR6_REV6_MASK |
            MTK_MUSB20_TPHY_ACR6_DISCTH_MASK | MTK_MUSB20_TPHY_ACR6_SQTH_MASK);
  acr6 |= MTK_MUSB20_TPHY_ACR6_OTG_VBUSCMP_EN | MTK_MUSB20_TPHY_ACR6_REV4 |
          MTK_MUSB20_TPHY_ACR6_REV6(1u) | MTK_MUSB20_TPHY_ACR6_DISCTH(7u) | MTK_MUSB20_TPHY_ACR6_SQTH(5u);
  p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR6, acr6);

  /* Idle PHY step (do_host_work step 1) */
  dtm1 = p_r32(ops, MTK_MUSB20_TPHY_U2PHYDTM1);
  dtm1 = (dtm1 | 0x0011u) & ~0x002Eu;
  dtm1 |= 0x3F00u;
  dtm1 &= ~MTK_MUSB20_TPHY_DTM1_RG_UART_EN;
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM1, dtm1);
  udelay(ops, 5000u);

  /* 4. Force host testmode (0x89 matching stock MUSB_ULPI_REG_DATA=89: NOISE_STILL_SOF | UNDO_SRPFIX | DISUSBRESET) */
  tm = m_r8(ops, MTK_MUSB20_MTK_TESTMODE);
  m_w8(ops, MTK_MUSB20_MTK_TESTMODE,
       (uint8_t)((tm & ~0x40u) | MTK_MUSB20_SWRST_NOISE_STILL | MTK_MUSB20_SWRST_UNDO_SRPFIX | MTK_MUSB20_SWRST_DISUSBRESET));
  m_w8(ops, MTK_MUSB20_POWER, (uint8_t)(MTK_MUSB20_POWER_HSENAB | MTK_MUSB20_POWER_ENSUSPEND));

  /* 5. Allocate dynamic FIFOs (EP1 Bulk 512B TX/RX, EP2..EP7 Int 64B RX) */
  musb_program_host_fifos(ops);

  /* 6. Start MUSB Host session & switch DTM1 to Host A-device mode (VBUSVALID|AVALID, ~SESSEND, ~IDDIG) */
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  m_w8(ops, MTK_MUSB20_DEVCTL, (uint8_t)(devctl | MTK_MUSB20_DEVCTL_SESSION));

  dtm1 = p_r32(ops, MTK_MUSB20_TPHY_U2PHYDTM1);
  dtm1 = (dtm1 & ~0x0012u) | 0x022Du | 0x3F00u;
  dtm1 &= ~MTK_MUSB20_TPHY_DTM1_RG_UART_EN;
  p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM1, dtm1);
  st->phy_switched = 1u;

  /* Wait 10 ms and clear any transient startup inrush VBUSERROR/BABBLE before unmasking IRQs */
  udelay(ops, 10000u);
  m_w8(ops, MTK_MUSB20_INTRUSB, (uint8_t)(MTK_MUSB20_INTR_VBUSERROR | MTK_MUSB20_INTR_BABBLE));
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  if ((devctl & MTK_MUSB20_DEVCTL_SESSION) == 0u) {
    m_w8(ops, MTK_MUSB20_DEVCTL, (uint8_t)(devctl | MTK_MUSB20_DEVCTL_SESSION));
  }

  /* 7. Enable EP2..11 RX interrupts + root hub events (caller enables L1INTM_HOST_IRQ_MASK when ready) */
  m_w16(ops, MTK_MUSB20_INTRRXE, MTK_MUSB20_INTRRXE_SLOTS);
  m_w8(ops, MTK_MUSB20_INTRUSBE, (uint8_t)(MTK_MUSB20_INTR_CONNECT | MTK_MUSB20_INTR_DISCONNECT |
                                          MTK_MUSB20_INTR_BABBLE | MTK_MUSB20_INTR_VBUSERROR));
  st->host_active     = 1u;
  st->port_connected  = 0u;
  st->port_enabled    = 0u;
  st->port_reset_done = 0u;
  st->port_speed      = MTK_MUSB20_SPD_UNKNOWN;
  st->vbus_error      = 0u;
  st->connect_change  = 0u;
  st->enable_change   = 0u;
  st->reset_change    = 0u;
  st->ep1_tx_toggle   = 0u;
  st->ep1_rx_toggle   = 0u;
  st->evt_count       = 0u;
  u_zero(st->evt_ring, sizeof(st->evt_ring));
  record_host_evt(st, (uint8_t)(m_r8(ops, MTK_MUSB20_INTRUSB) & ~MTK_MUSB20_INTR_SOF),
                  m_r8(ops, MTK_MUSB20_DEVCTL), m_r8(ops, MTK_MUSB20_POWER), 0u, 0u);
  return 1;
}

int MtkMusb20HostStop(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st) {
  uint8_t devctl, ep;
  uint32_t off;
  if (!ops_valid(ops) || !st) return 0;

  /* Abort any active Interrupt IN RX slots before dropping session */
  for (ep = MTK_MUSB20_INT_SLOT_FIRST; ep <= MTK_MUSB20_INT_SLOT_LAST; ++ep) {
    MtkMusb20HostIntInAbort(ops, ep);
  }

  /* Exact stock MusbHostStop.c order: clear SESSION -> restore T-PHY -> mask/W1C IRQs -> flush DMA */
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  m_w8(ops, MTK_MUSB20_DEVCTL, (uint8_t)(devctl & ~MTK_MUSB20_DEVCTL_SESSION));

  if (st->phy_switched) {
    p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM1, st->phy_saved_dtm1);
    p_w32(ops, MTK_MUSB20_TPHY_U2PHYDTM0, st->phy_saved_dtm0);
    p_w32(ops, MTK_MUSB20_TPHY_U2PHYACR4, st->phy_saved_acr4);
    p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR6, st->phy_saved_acr6);
    p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR5, st->phy_saved_acr5);
    p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR1, st->phy_saved_acr1);
    p_w32(ops, MTK_MUSB20_TPHY_USBPHYACR0, st->phy_saved_acr0);
    st->phy_switched = 0u;
  }

  m_w32(ops, MTK_MUSB20_L1INTM, 0u);
  m_w8(ops, MTK_MUSB20_INTRUSBE, 0u);
  m_w16(ops, MTK_MUSB20_INTRTXE, 0u);
  m_w16(ops, MTK_MUSB20_INTRRXE, 0u);
  m_w16(ops, MTK_MUSB20_INTRRX, 0xFFFFu);
  m_w16(ops, MTK_MUSB20_INTRTX, 0xFFFFu);
  m_w8(ops, MTK_MUSB20_INTRUSB, 0xFFu);

  for (off = MTK_MUSB20_DMA_CNTL_BASE; off <= MTK_MUSB20_DMA_CNTL_END; off += 0x10u) {
    m_w16(ops, off, 0u);
  }

  if (st->port_connected) st->connect_change = 1u;
  if (st->port_enabled)   st->enable_change = 1u;
  st->host_active = 0u;
  st->port_connected = 0u;
  st->port_enabled = 0u;
  st->port_reset_done = 0u;
  st->port_speed = MTK_MUSB20_SPD_UNKNOWN;
  return 1;
}

int MtkMusb20HostPollEvents(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st) {
  uint8_t intr, intr_sig, devctl, pwr, prev_conn;
  if (!ops_valid(ops) || !st || !st->host_active) return 0;

  prev_conn = st->port_connected;
  intr      = m_r8(ops, MTK_MUSB20_INTRUSB);
  devctl    = m_r8(ops, MTK_MUSB20_DEVCTL);
  pwr       = m_r8(ops, MTK_MUSB20_POWER);

  if (intr != 0u) {
    /* W1C all latched INTRUSB bits including INTR_CONNECT (0x10);
     * leaving 0x10 un-cleared causes an infinite L1 USBCOM IRQ storm! */
    m_w8(ops, MTK_MUSB20_INTRUSB, intr);
  }
  intr_sig = (uint8_t)(intr & (uint8_t)~MTK_MUSB20_INTR_SOF);
  if ((intr & MTK_MUSB20_INTR_VBUSERROR) != 0u) {
    st->vbus_error = 1u;
    st->error_count++;
  }
  if ((intr & MTK_MUSB20_INTR_BABBLE) != 0u) {
    st->error_count++;
    if (st->port_connected && (devctl & MTK_MUSB20_DEVCTL_SESSION) == 0u) {
      st->vbus_error = 1u;
    }
  }
  /* Never trigger fatal vbus_error solely because DEVCTL.SESSION transiently reads 0
   * without INTR_VBUSERROR; gently re-assert SESSION so hot-plugged devices keep VBUS. */
  if ((devctl & MTK_MUSB20_DEVCTL_SESSION) == 0u && !st->vbus_error) {
    m_w8(ops, MTK_MUSB20_DEVCTL, (uint8_t)(devctl | MTK_MUSB20_DEVCTL_SESSION));
  }
  if ((intr & MTK_MUSB20_INTR_CONNECT) != 0u ||
      (!st->port_connected && ((devctl & (MTK_MUSB20_DEVCTL_FSDEV | MTK_MUSB20_DEVCTL_LSDEV)) != 0u) &&
       ((devctl & MTK_MUSB20_DEVCTL_HM) != 0u))) {
    st->port_connected = 1u;
    st->connect_change = 1u;
    if ((pwr & MTK_MUSB20_POWER_HSMODE) != 0u) st->port_speed = MTK_MUSB20_SPD_HIGH;
    else if ((devctl & MTK_MUSB20_DEVCTL_LSDEV) != 0u) st->port_speed = MTK_MUSB20_SPD_LOW;
    else st->port_speed = MTK_MUSB20_SPD_FULL;
  }
  if ((intr & MTK_MUSB20_INTR_DISCONNECT) != 0u ||
      (st->port_connected && ((devctl & MTK_MUSB20_DEVCTL_HM) == 0u))) {
    if (st->port_connected) st->connect_change = 1u;
    if (st->port_enabled)   st->enable_change = 1u;
    st->port_connected = 0u;
    st->port_enabled = 0u;
    st->port_reset_done = 0u;
    st->port_speed = MTK_MUSB20_SPD_UNKNOWN;
  }
  if (intr_sig != 0u || st->port_connected != prev_conn) {
    record_host_evt(st, intr_sig, devctl, pwr, prev_conn, st->port_connected);
  }
  return 1;
}

int MtkMusb20HostPortReset(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st) {
  uint8_t pwr, devctl;
  uint32_t i;
  if (!ops_valid(ops) || !st || !st->host_active) return 0;

  /* Preserve ENSUSPEND (0x01) across host bus reset */
  pwr = m_r8(ops, MTK_MUSB20_POWER);
  if ((pwr & MTK_MUSB20_POWER_RESUME) != 0u) {
    st->last_error = 0x301u;
    return 0;
  }
  m_w8(ops, MTK_MUSB20_POWER, (uint8_t)((pwr & 0xF1u) | MTK_MUSB20_POWER_RESET));
  for (i = 0u; i < 5u; ++i) udelay(ops, 10000u);
  pwr = m_r8(ops, MTK_MUSB20_POWER);
  m_w8(ops, MTK_MUSB20_POWER, (uint8_t)((pwr & ~MTK_MUSB20_POWER_RESET) | MTK_MUSB20_POWER_ENSUSPEND));
  for (i = 0u; i < 6u; ++i) udelay(ops, 10000u);

  pwr = m_r8(ops, MTK_MUSB20_POWER);
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  if ((devctl & MTK_MUSB20_DEVCTL_HM) == 0u) {
    st->port_connected = 0u;
    st->port_enabled = 0u;
    return 0;
  }
  /* Clear any transient CONNECT/DISCONNECT/BABBLE latched during the 50 ms reset pulse */
  m_w8(ops, MTK_MUSB20_INTRUSB, (uint8_t)(MTK_MUSB20_INTR_CONNECT | MTK_MUSB20_INTR_DISCONNECT | MTK_MUSB20_INTR_BABBLE));
  st->port_connected  = 1u;
  st->port_enabled    = 1u;
  st->port_reset_done = 1u;
  st->reset_change    = 1u;
  st->ep1_tx_toggle   = 0u;
  st->ep1_rx_toggle   = 0u;
  if ((pwr & MTK_MUSB20_POWER_HSMODE) != 0u) st->port_speed = MTK_MUSB20_SPD_HIGH;
  else if ((devctl & MTK_MUSB20_DEVCTL_LSDEV) != 0u) st->port_speed = MTK_MUSB20_SPD_LOW;
  else st->port_speed = MTK_MUSB20_SPD_FULL;
  record_host_evt(st, 0u, devctl, pwr, 1u, st->port_connected);
  return 1;
}

int MtkMusb20HostRecoverSession(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st) {
  uint8_t devctl, intr;
  if (!ops_valid(ops) || !st || !st->host_active) return 0;

  /* Stock Linux musb_stage0_irq vbuserr_retry pattern:
   * Clear latched VBUSERROR/BABBLE, re-assert DEVCTL.SESSION, and verify VBUS recovered. */
  m_w8(ops, MTK_MUSB20_INTRUSB, (uint8_t)(MTK_MUSB20_INTR_VBUSERROR | MTK_MUSB20_INTR_BABBLE));
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  m_w8(ops, MTK_MUSB20_DEVCTL, (uint8_t)(devctl | MTK_MUSB20_DEVCTL_SESSION));
  udelay(ops, 20000u);

  intr   = m_r8(ops, MTK_MUSB20_INTRUSB);
  devctl = m_r8(ops, MTK_MUSB20_DEVCTL);
  if ((intr & MTK_MUSB20_INTR_VBUSERROR) != 0u) {
    m_w8(ops, MTK_MUSB20_INTRUSB, MTK_MUSB20_INTR_VBUSERROR);
  }
  if ((devctl & MTK_MUSB20_DEVCTL_SESSION) != 0u && (intr & MTK_MUSB20_INTR_VBUSERROR) == 0u) {
    st->vbus_error = 0u;
    record_host_evt(st, (uint8_t)(intr & (uint8_t)~MTK_MUSB20_INTR_SOF),
                    devctl, m_r8(ops, MTK_MUSB20_POWER), st->port_connected, st->port_connected);
    return 1;
  }
  return 0;
}

/* ==================== 4. EP0 Control & EP1 Bulk PIO Engines ==================== */

static void ep0_abort_flush(const MTK_MUSB20_HOST_OPS *ops) {
  uint32_t i;
  uint16_t csr;
  m_w8(ops, MTK_MUSB20_INDEX, 0u);
  csr = m_r16(ops, MTK_MUSB20_CSR0);
  if ((csr & MTK_MUSB20_CSR0_REQPKT) != 0u) {
    csr = (uint16_t)(csr & ~MTK_MUSB20_CSR0_REQPKT);
    m_w16(ops, MTK_MUSB20_CSR0, csr);
    csr = (uint16_t)(csr & ~MTK_MUSB20_CSR0_NAKTIMEOUT);
    m_w16(ops, MTK_MUSB20_CSR0, csr);
  }
  for (i = 0u; i < 5u; ++i) {
    csr = m_r16(ops, MTK_MUSB20_CSR0);
    if ((csr & 0x0003u) == 0u) break;
    m_w16(ops, MTK_MUSB20_CSR0, MTK_MUSB20_CSR0_FLUSHFIFO);
    (void)m_r16(ops, MTK_MUSB20_CSR0);
    udelay(ops, 10u);
  }
  m_w16(ops, MTK_MUSB20_CSR0, 0u);
  m_w16(ops, MTK_MUSB20_INTRTX, 1u);
}

static MTK_MUSB20_XFER_STATUS ep0_wait_done(const MTK_MUSB20_HOST_OPS *ops, uint16_t *out_csr) {
  uint32_t tries;
  /* Fast poll 500x10us (5ms), then yield-friendly 1000x1000us (1000ms) for slow hubs/devices */
  for (tries = 0u; tries < 1500u; ++tries) {
    uint16_t intr = m_r16(ops, MTK_MUSB20_INTRTX);
    if ((intr & 1u) != 0u) {
      uint16_t csr = m_r16(ops, MTK_MUSB20_CSR0);
      m_w16(ops, MTK_MUSB20_INTRTX, 1u);
      if (out_csr) *out_csr = csr;
      if ((csr & MTK_MUSB20_CSR0_RXSTALL) != 0u) {
        m_w16(ops, MTK_MUSB20_CSR0, (uint16_t)(csr & ~MTK_MUSB20_CSR0_RXSTALL));
        return MTK_MUSB20_ERR_STALL;
      }
      if ((csr & (MTK_MUSB20_CSR0_ERROR | MTK_MUSB20_CSR0_NAKTIMEOUT)) != 0u) {
        ep0_abort_flush(ops);
        return MTK_MUSB20_ERR_IO;
      }
      return MTK_MUSB20_OK;
    }
    if (tries >= 500u && ((tries - 500u) % 10u) == 0u) {
      if ((m_r8(ops, MTK_MUSB20_DEVCTL) & MTK_MUSB20_DEVCTL_HM) == 0u) {
        ep0_abort_flush(ops);
        return MTK_MUSB20_ERR_DETACH;
      }
    }
    udelay(ops, (tries < 500u) ? 10u : 1000u);
  }
  ep0_abort_flush(ops);
  return MTK_MUSB20_ERR_TIMEOUT;
}

MTK_MUSB20_XFER_STATUS MtkMusb20HostControlTransferEx(const MTK_MUSB20_HOST_OPS *ops,
                                                MTK_MUSB20_HOST_STATE *st,
                                                uint8_t dev_addr,
                                                uint16_t hub_route,
                                                uint8_t dev_speed,
                                                uint8_t ep0_mps,
                                                const MTK_MUSB20_SETUP_PKT *setup,
                                                uint8_t *data,
                                                uint32_t data_len,
                                                uint32_t *out_actual) {
  uint8_t setup_bytes[8];
  uint32_t i, done = 0u;
  uint16_t csr = 0u;
  int dir_in;
  MTK_MUSB20_XFER_STATUS rc;

  if (out_actual) *out_actual = 0u;
  if (!ops_valid(ops) || !st || !setup || dev_addr > 127u) return MTK_MUSB20_ERR_PARAM;
  if (!st->host_active || !st->port_connected) return MTK_MUSB20_ERR_STATE;
  if (data_len > 0u && !data) return MTK_MUSB20_ERR_PARAM;
  if (ep0_mps == 0u || ep0_mps > 64u) ep0_mps = 64u;

  dir_in = ((setup->bmRequestType & 0x80u) != 0u) ? 1 : 0;

  /* Target routing on EP0 (supports direct root and hub TT split transactions) */
  m_w8(ops, MTK_MUSB20_INDEX, 0u);
  m_w8(ops, MTK_MUSB20_TYPE0, speed_to_musb_bits(dev_speed));
  m_w8(ops, MTK_MUSB20_NAKLIMIT0, 0u);
  m_w16(ops, MTK_MUSB20_TXFUNCADDR(0u), (uint16_t)dev_addr);
  m_w16(ops, MTK_MUSB20_TXHUBADDR(0u), hub_route);
  m_w16(ops, MTK_MUSB20_INTRTX, 1u);

  /* Stage 1: SETUP (8 bytes) */
  u_copy(setup_bytes, setup, 8u);
  for (i = 0u; i < 8u; ++i) m_w8(ops, MTK_MUSB20_FIFO(0u), setup_bytes[i]);
  m_w16(ops, MTK_MUSB20_CSR0, MTK_MUSB20_CSR0_H_SETUP);
  rc = ep0_wait_done(ops, &csr);
  if (rc != MTK_MUSB20_OK) { st->error_count++; return rc; }

  /* Stage 2: Optional DATA stage */
  if (data_len > 0u) {
    if (dir_in) {
      while (done < data_len) {
        uint8_t cnt, k;
        m_w8(ops, MTK_MUSB20_INDEX, 0u);
        m_w16(ops, MTK_MUSB20_CSR0, MTK_MUSB20_CSR0_H_IN);
        rc = ep0_wait_done(ops, &csr);
        if (rc != MTK_MUSB20_OK) { st->error_count++; return rc; }
        if ((csr & MTK_MUSB20_CSR0_RXPKTRDY) == 0u) { st->error_count++; return MTK_MUSB20_ERR_IO; }
        cnt = m_r8(ops, MTK_MUSB20_COUNT0);
        for (k = 0u; k < cnt; ++k) {
          uint8_t b = m_r8(ops, MTK_MUSB20_FIFO(0u));
          if (done < data_len) data[done++] = b;
        }
        m_w16(ops, MTK_MUSB20_CSR0, (uint16_t)(csr & ~MTK_MUSB20_CSR0_RXPKTRDY));
        if (cnt < ep0_mps) break; /* short packet terminates IN data stage */
      }
    } else {
      while (done < data_len) {
        uint32_t chunk = data_len - done;
        if (chunk > ep0_mps) chunk = ep0_mps;
        m_w8(ops, MTK_MUSB20_INDEX, 0u);
        for (i = 0u; i < chunk; ++i) m_w8(ops, MTK_MUSB20_FIFO(0u), data[done + i]);
        m_w16(ops, MTK_MUSB20_CSR0, MTK_MUSB20_CSR0_H_OUT);
        rc = ep0_wait_done(ops, &csr);
        if (rc != MTK_MUSB20_OK) { st->error_count++; return rc; }
        done += chunk;
      }
    }
  }

  /* Stage 3: STATUS stage (opposite direction of DATA; IN if no DATA stage) */
  m_w8(ops, MTK_MUSB20_INDEX, 0u);
  if (data_len > 0u && dir_in) {
    m_w16(ops, MTK_MUSB20_CSR0, MTK_MUSB20_CSR0_H_STATUS_OUT);
  } else {
    m_w16(ops, MTK_MUSB20_CSR0, MTK_MUSB20_CSR0_H_STATUS_IN);
  }
  rc = ep0_wait_done(ops, &csr);
  if (rc != MTK_MUSB20_OK) { st->error_count++; return rc; }
  if ((csr & MTK_MUSB20_CSR0_RXPKTRDY) != 0u) {
    m_w16(ops, MTK_MUSB20_CSR0, (uint16_t)(csr & ~MTK_MUSB20_CSR0_RXPKTRDY));
  }

  st->ctrl_xfer_count++;
  if (out_actual) *out_actual = done;
  return MTK_MUSB20_OK;
}

MTK_MUSB20_XFER_STATUS MtkMusb20HostControlTransfer(const MTK_MUSB20_HOST_OPS *ops,
                                              MTK_MUSB20_HOST_STATE *st,
                                              uint8_t dev_addr,
                                              uint8_t dev_speed,
                                              uint8_t ep0_mps,
                                              const MTK_MUSB20_SETUP_PKT *setup,
                                              uint8_t *data,
                                              uint32_t data_len,
                                              uint32_t *out_actual) {
  return MtkMusb20HostControlTransferEx(ops, st, dev_addr, 0u, dev_speed, ep0_mps,
                                     setup, data, data_len, out_actual);
}

static void set_mtk_toggle(const MTK_MUSB20_HOST_OPS *ops, uint32_t reg, uint8_t ep, uint8_t tog) {
  uint32_t bit = ((uint32_t)(tog & 1u)) << ep;
  m_w32(ops, reg, bit | (1u << (16u + ep)));
  m_w32(ops, reg, bit);
}

static void fifo_write_burst(const MTK_MUSB20_HOST_OPS *ops, uint8_t ep, const uint8_t *src, uint32_t n) {
  uint32_t off = 0u;
  uint32_t reg = MTK_MUSB20_FIFO(ep);
  while (off + 4u <= n) {
    m_w32(ops, reg, rd_le32(src + off));
    off += 4u;
  }
  while (off < n) {
    m_w8(ops, reg, src[off++]);
  }
}

static void fifo_read_burst(const MTK_MUSB20_HOST_OPS *ops, uint8_t ep, uint8_t *dst, uint32_t dst_cap, uint32_t hw_cnt) {
  uint32_t off = 0u;
  uint32_t reg = MTK_MUSB20_FIFO(ep);
  while (off + 4u <= hw_cnt) {
    uint32_t w = m_r32(ops, reg);
    if (dst) {
      if (off + 4u <= dst_cap) {
        wr_le32(dst + off, w);
      } else {
        uint8_t tmp[4];
        uint32_t k;
        wr_le32(tmp, w);
        for (k = 0u; k < 4u && (off + k) < dst_cap; ++k) dst[off + k] = tmp[k];
      }
    }
    off += 4u;
  }
  while (off < hw_cnt) {
    uint8_t b = m_r8(ops, reg);
    if (dst && off < dst_cap) dst[off] = b;
    off++;
  }
}

static uint8_t encode_hs_split_interval(uint8_t interval_ms) {
  uint32_t uframes;
  uint8_t exp = 4u; /* 2^(4-1) = 8 uframes = 1 ms minimum for LS/FS */
  if (interval_ms == 0u) interval_ms = 8u;
  uframes = (uint32_t)interval_ms * 8u;
  while (exp < 10u && ((1u << exp) <= uframes)) {
    exp++;
  }
  return exp;
}

MTK_MUSB20_XFER_STATUS MtkMusb20HostBulkTransferEx(const MTK_MUSB20_HOST_OPS *ops,
                                             MTK_MUSB20_HOST_STATE *st,
                                             uint8_t dev_addr,
                                             uint16_t hub_route,
                                             uint8_t dev_speed,
                                             uint8_t target_ep,
                                             int is_in,
                                             uint8_t proto,
                                             uint8_t interval,
                                             uint16_t max_packet,
                                             uint8_t *io_toggle,
                                             uint8_t *buf,
                                             uint32_t len,
                                             uint32_t *out_actual) {
  const uint8_t host_ep = 1u;
  uint32_t done = 0u, tries;
  uint8_t ep_num = (uint8_t)(target_ep & 0x0Fu);
  uint8_t proto_bits = (proto == MTK_MUSB20_PROTO_INT) ? MTK_MUSB20_PROTO_INT : MTK_MUSB20_PROTO_BULK;
  uint8_t type_val = (uint8_t)(speed_to_musb_bits(dev_speed) | proto_bits | ep_num);
  uint8_t tog;
  MTK_MUSB20_XFER_STATUS rc = MTK_MUSB20_OK;

  if (out_actual) *out_actual = 0u;
  if (!ops_valid(ops) || !st || dev_addr == 0u || dev_addr > 127u || ep_num == 0u) return MTK_MUSB20_ERR_PARAM;
  if (!st->host_active || !st->port_connected) return MTK_MUSB20_ERR_STATE;
  if (len > 0u && !buf) return MTK_MUSB20_ERR_PARAM;
  if (max_packet == 0u || max_packet > 512u) max_packet = 512u;

  tog = io_toggle ? (*io_toggle & 1u) : (is_in ? st->ep1_rx_toggle : st->ep1_tx_toggle);

  m_w8(ops, MTK_MUSB20_INDEX, host_ep);
  if (!is_in) {
    /* Bulk or Interrupt OUT (Host TX on EP1) */
    uint8_t tx_iv = 0u;
    if (proto_bits == MTK_MUSB20_PROTO_INT) {
      if (st->port_speed == MTK_MUSB20_SPD_HIGH) {
        tx_iv = (dev_speed == MTK_MUSB20_SPD_HIGH)
                    ? ((interval >= 1u && interval <= 16u) ? interval : 4u)
                    : encode_hs_split_interval(interval);
      } else {
        tx_iv = interval ? interval : 1u;
      }
    }
    m_w16(ops, MTK_MUSB20_TXFUNCADDR(host_ep), (uint16_t)dev_addr);
    m_w16(ops, MTK_MUSB20_TXHUBADDR(host_ep), hub_route);
    m_w8(ops, MTK_MUSB20_TXTYPE, type_val);
    m_w8(ops, MTK_MUSB20_TXINTERVAL, tx_iv);
    m_w16(ops, MTK_MUSB20_TXMAXP, max_packet);
    m_w16(ops, MTK_MUSB20_INTRTX, (uint16_t)(1u << host_ep));

    do {
      uint32_t chunk = len - done;
      uint16_t csr = 0u;
      if (chunk > max_packet) chunk = max_packet;
      set_mtk_toggle(ops, MTK_MUSB20_TXTOG, host_ep, tog);
      if (chunk > 0u) {
        fifo_write_burst(ops, host_ep, buf + done, chunk);
      }
      m_w16(ops, MTK_MUSB20_TXCSR, MTK_MUSB20_TXCSR_H_ISSUE);

      /* Fast 2ms poll + up to 6000ms yield-friendly wait (phone MTP / NAND flash flush!) */
      for (tries = 0u; tries < 6200u; ++tries) {
        uint16_t intr = m_r16(ops, MTK_MUSB20_INTRTX);
        if ((intr & (1u << host_ep)) != 0u) {
          m_w16(ops, MTK_MUSB20_INTRTX, (uint16_t)(1u << host_ep));
          csr = m_r16(ops, MTK_MUSB20_TXCSR);
          break;
        }
        if (tries >= 200u && ((tries - 200u) % 10u) == 0u) {
          if ((m_r8(ops, MTK_MUSB20_DEVCTL) & MTK_MUSB20_DEVCTL_HM) == 0u) {
            m_w16(ops, MTK_MUSB20_TXCSR, MTK_MUSB20_TXCSR_FLUSHFIFO);
            m_w16(ops, MTK_MUSB20_TXCSR, 0u);
            st->error_count++;
            rc = MTK_MUSB20_ERR_DETACH;
            goto done_xfer;
          }
        }
        udelay(ops, (tries < 200u) ? 10u : 1000u);
      }
      if (tries >= 6200u) {
        m_w16(ops, MTK_MUSB20_TXCSR, MTK_MUSB20_TXCSR_FLUSHFIFO);
        m_w16(ops, MTK_MUSB20_TXCSR, 0u);
        st->error_count++;
        rc = MTK_MUSB20_ERR_TIMEOUT;
        goto done_xfer;
      }
      if ((csr & MTK_MUSB20_TXCSR_H_RXSTALL) != 0u) {
        m_w16(ops, MTK_MUSB20_TXCSR, 0u);
        st->error_count++;
        rc = MTK_MUSB20_ERR_STALL;
        goto done_xfer;
      }
      if ((csr & (MTK_MUSB20_TXCSR_H_ERROR | MTK_MUSB20_TXCSR_H_NAKTIMEOUT)) != 0u) {
        m_w16(ops, MTK_MUSB20_TXCSR, MTK_MUSB20_TXCSR_FLUSHFIFO);
        m_w16(ops, MTK_MUSB20_TXCSR, 0u);
        st->error_count++;
        rc = MTK_MUSB20_ERR_IO;
        goto done_xfer;
      }
      tog ^= 1u;
      done += chunk;
      st->bulk_tx_bytes += chunk;
    } while (done < len);
  } else {
    /* Bulk IN (Host RX on EP1) */
    m_w16(ops, MTK_MUSB20_RXFUNCADDR(host_ep), (uint16_t)dev_addr);
    m_w16(ops, MTK_MUSB20_RXHUBADDR(host_ep), hub_route);
    m_w8(ops, MTK_MUSB20_RXTYPE, type_val);
    m_w8(ops, MTK_MUSB20_RXINTERVAL, 0u);
    m_w16(ops, MTK_MUSB20_RXMAXP, max_packet);
    m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));

    while (done < len) {
      uint16_t csr = 0u, rxcnt = 0u;
      uint32_t take;
      set_mtk_toggle(ops, MTK_MUSB20_RXTOG, host_ep, tog);
      m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_H_REQPKT);

      for (tries = 0u; tries < 6200u; ++tries) {
        uint16_t intr = m_r16(ops, MTK_MUSB20_INTRRX);
        if ((intr & (1u << host_ep)) != 0u) {
          m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
          csr = m_r16(ops, MTK_MUSB20_RXCSR);
          break;
        }
        if (tries >= 200u && ((tries - 200u) % 10u) == 0u) {
          if ((m_r8(ops, MTK_MUSB20_DEVCTL) & MTK_MUSB20_DEVCTL_HM) == 0u) {
            m_w16(ops, MTK_MUSB20_RXCSR, 0u);
            m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_FLUSHFIFO);
            m_w16(ops, MTK_MUSB20_RXCSR, 0u);
            st->error_count++;
            rc = MTK_MUSB20_ERR_DETACH;
            goto done_xfer;
          }
        }
        udelay(ops, (tries < 200u) ? 10u : 1000u);
      }
      if (tries >= 6200u) {
        m_w16(ops, MTK_MUSB20_RXCSR, 0u);
        m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_FLUSHFIFO);
        m_w16(ops, MTK_MUSB20_RXCSR, 0u);
        st->error_count++;
        rc = MTK_MUSB20_ERR_TIMEOUT;
        goto done_xfer;
      }
      if ((csr & MTK_MUSB20_RXCSR_H_RXSTALL) != 0u) {
        m_w16(ops, MTK_MUSB20_RXCSR, 0u);
        st->error_count++;
        rc = MTK_MUSB20_ERR_STALL;
        goto done_xfer;
      }
      if ((csr & (MTK_MUSB20_RXCSR_H_ERROR | MTK_MUSB20_RXCSR_H_NAKTIMEOUT | MTK_MUSB20_RXCSR_INCOMPRX)) != 0u ||
          (csr & MTK_MUSB20_RXCSR_RXPKTRDY) == 0u) {
        m_w16(ops, MTK_MUSB20_RXCSR, 0u);
        m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_FLUSHFIFO);
        m_w16(ops, MTK_MUSB20_RXCSR, 0u);
        st->error_count++;
        rc = MTK_MUSB20_ERR_IO;
        goto done_xfer;
      }
      rxcnt = m_r16(ops, MTK_MUSB20_RXCOUNT);
      take = (done < len) ? (len - done) : 0u;
      if (rxcnt > 0u) {
        fifo_read_burst(ops, host_ep, buf + done, take, rxcnt);
        done += (rxcnt < take) ? rxcnt : take;
      }
      m_w16(ops, MTK_MUSB20_RXCSR,
            (uint16_t)((csr | MTK_MUSB20_RXCSR_CLEAR_KEEP) & ~(MTK_MUSB20_RXCSR_RXPKTRDY | MTK_MUSB20_RXCSR_H_REQPKT)));
      tog ^= 1u;
      st->bulk_rx_bytes += rxcnt;
      if (rxcnt < max_packet) break; /* short packet terminates Bulk IN */
    }
  }

done_xfer:
  if (io_toggle) *io_toggle = tog;
  else if (is_in) st->ep1_rx_toggle = tog;
  else st->ep1_tx_toggle = tog;

  m_w8(ops, MTK_MUSB20_INDEX, 0u);
  if (out_actual) *out_actual = done;
  return rc;
}

MTK_MUSB20_XFER_STATUS MtkMusb20HostBulkTransfer(const MTK_MUSB20_HOST_OPS *ops,
                                           MTK_MUSB20_HOST_STATE *st,
                                           uint8_t dev_addr,
                                           uint8_t dev_speed,
                                           uint8_t target_ep,
                                           int is_in,
                                           uint16_t max_packet,
                                           uint8_t *buf,
                                           uint32_t len,
                                           uint32_t *out_actual) {
  return MtkMusb20HostBulkTransferEx(ops, st, dev_addr, 0u, dev_speed, target_ep, is_in,
                                  MTK_MUSB20_PROTO_BULK, 0u, max_packet, NULL, buf, len, out_actual);
}

/* ==================== 4B. Async Hardware Interrupt IN Slots (EP2..EP7) ==================== */

int MtkMusb20HostIntInStart(const MTK_MUSB20_HOST_OPS *ops,
                         MTK_MUSB20_HOST_STATE *st,
                         uint8_t host_ep,
                         uint8_t dev_addr,
                         uint16_t hub_route,
                         uint8_t dev_speed,
                         uint8_t target_ep,
                         uint8_t interval,
                         uint16_t max_packet,
                         uint8_t toggle) {
  uint8_t ep_num = (uint8_t)(target_ep & 0x0Fu);
  uint8_t rxtype, rxint;
  uint16_t mps = max_packet;

  if (!ops_valid(ops) || !st || !st->host_active || !st->port_connected) return 0;
  if (host_ep < MTK_MUSB20_INT_SLOT_FIRST || host_ep > MTK_MUSB20_INT_SLOT_LAST) return 0;
  if (dev_addr == 0u || dev_addr > 127u || ep_num == 0u) return 0;
  if (mps == 0u) mps = (dev_speed == MTK_MUSB20_SPD_LOW) ? 8u : 64u;
  if (mps > 64u) mps = 64u;

  rxtype = (uint8_t)(speed_to_musb_bits(dev_speed) | MTK_MUSB20_PROTO_INT | ep_num);
  if (st->port_speed == MTK_MUSB20_SPD_HIGH) {
    /* In High-Speed root mode, Mentor MUSB ALWAYS expects RXINTERVAL as log2(uframes)+1 (1..16),
     * even for Low/Full-Speed devices behind a High-Speed USB hub TT! */
    if (dev_speed == MTK_MUSB20_SPD_HIGH) {
      rxint = (interval >= 1u && interval <= 16u) ? interval : 4u;
    } else {
      rxint = encode_hs_split_interval(interval);
    }
  } else {
    rxint = (interval >= 1u) ? interval : 8u;
  }

  m_w8(ops, MTK_MUSB20_INDEX, host_ep);
  m_w16(ops, MTK_MUSB20_RXCSR, 0u);
  m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
  m_w16(ops, MTK_MUSB20_RXFUNCADDR(host_ep), (uint16_t)dev_addr);
  m_w16(ops, MTK_MUSB20_RXHUBADDR(host_ep), hub_route);
  m_w8(ops, MTK_MUSB20_RXTYPE, rxtype);
  m_w8(ops, MTK_MUSB20_RXINTERVAL, rxint);
  m_w16(ops, MTK_MUSB20_RXMAXP, mps);
  set_mtk_toggle(ops, MTK_MUSB20_RXTOG, host_ep, (uint8_t)(toggle & 1u));
  /* Stock MusbHostInterruptIn.c: write 0x1020 (interrupt-mode DISNYET | REQPKT) */
  m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_H_INT_REQPKT);
  m_w8(ops, MTK_MUSB20_INDEX, 0u);
  return 1;
}

int MtkMusb20HostIntInReArm(const MTK_MUSB20_HOST_OPS *ops,
                         MTK_MUSB20_HOST_STATE *st,
                         uint8_t host_ep,
                         uint8_t toggle) {
  uint8_t cur_tog;
  if (!ops_valid(ops) || !st || !st->host_active || !st->port_connected) return 0;
  if (host_ep < MTK_MUSB20_INT_SLOT_FIRST || host_ep > MTK_MUSB20_INT_SLOT_LAST) return 0;

  m_w8(ops, MTK_MUSB20_INDEX, host_ep);
  m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
  cur_tog = (uint8_t)((m_r32(ops, MTK_MUSB20_RXTOG) >> host_ep) & 1u);
  if (cur_tog != (toggle & 1u)) {
    set_mtk_toggle(ops, MTK_MUSB20_RXTOG, host_ep, (uint8_t)(toggle & 1u));
  }
  m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_H_INT_REQPKT);
  m_w8(ops, MTK_MUSB20_INDEX, 0u);
  return 1;
}

MTK_MUSB20_INT_POLL_RESULT MtkMusb20HostIntInPoll(const MTK_MUSB20_HOST_OPS *ops,
                                            MTK_MUSB20_HOST_STATE *st,
                                            uint8_t host_ep,
                                            uint8_t *buf,
                                            uint16_t cap,
                                            uint16_t *out_actual) {
  uint16_t csr, cnt, i, copied = 0u;
  if (out_actual) *out_actual = 0u;
  if (!ops_valid(ops) || !st || !st->host_active) return MTK_MUSB20_INT_ERROR;
  if (host_ep < MTK_MUSB20_INT_SLOT_FIRST || host_ep > MTK_MUSB20_INT_SLOT_LAST) return MTK_MUSB20_INT_ERROR;

  m_w8(ops, MTK_MUSB20_INDEX, host_ep);
  csr = m_r16(ops, MTK_MUSB20_RXCSR);

  if ((csr & MTK_MUSB20_RXCSR_H_RXSTALL) != 0u) {
    m_w16(ops, MTK_MUSB20_RXCSR, 0u);
    m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
    m_w8(ops, MTK_MUSB20_INDEX, 0u);
    st->error_count++;
    return MTK_MUSB20_INT_STALL;
  }
  if ((csr & (MTK_MUSB20_RXCSR_H_ERROR | MTK_MUSB20_RXCSR_INCOMPRX)) != 0u) {
    record_host_evt(st, (uint8_t)(csr & 0xFFu), m_r8(ops, MTK_MUSB20_DEVCTL),
                    m_r8(ops, MTK_MUSB20_POWER), 1u, (uint8_t)(0x80u | host_ep));
    m_w16(ops, MTK_MUSB20_RXCSR, (uint16_t)(MTK_MUSB20_RXCSR_FLUSHFIFO | MTK_MUSB20_RXCSR_RXPKTRDY));
    m_w16(ops, MTK_MUSB20_RXCSR, (uint16_t)(MTK_MUSB20_RXCSR_FLUSHFIFO | MTK_MUSB20_RXCSR_RXPKTRDY));
    m_w16(ops, MTK_MUSB20_RXCSR, 0u);
    m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
    m_w8(ops, MTK_MUSB20_INDEX, 0u);
    st->error_count++;
    return MTK_MUSB20_INT_ERROR;
  }
  if ((csr & MTK_MUSB20_RXCSR_H_NAKTIMEOUT) != 0u) {
    /* Stock musb_host_rx: clear H_NAKTIMEOUT while keeping REQPKT & WZC bits (0x45) */
    m_w16(ops, MTK_MUSB20_RXCSR, (uint16_t)((csr & ~MTK_MUSB20_RXCSR_H_NAKTIMEOUT) | 0x0045u));
    m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
    m_w8(ops, MTK_MUSB20_INDEX, 0u);
    return MTK_MUSB20_INT_WAIT;
  }
  if ((csr & MTK_MUSB20_RXCSR_RXPKTRDY) == 0u) {
    m_w8(ops, MTK_MUSB20_INDEX, 0u);
    return MTK_MUSB20_INT_WAIT;
  }

  cnt = m_r16(ops, MTK_MUSB20_RXCOUNT);
  for (i = 0u; i < cnt; ++i) {
    uint8_t b = m_r8(ops, MTK_MUSB20_FIFO(host_ep));
    if (buf && copied < cap) buf[copied++] = b;
  }
  /* Stock MusbHostInterruptIn.c: W0C mask 0x4D clearing RXPKTRDY & REQPKT */
  csr = m_r16(ops, MTK_MUSB20_RXCSR);
  m_w16(ops, MTK_MUSB20_RXCSR,
        (uint16_t)((csr | MTK_MUSB20_RXCSR_CLEAR_KEEP) & ~(MTK_MUSB20_RXCSR_RXPKTRDY | MTK_MUSB20_RXCSR_H_REQPKT)));
  m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
  m_w8(ops, MTK_MUSB20_INDEX, 0u);

  st->bulk_rx_bytes += copied;
  if (out_actual) *out_actual = copied;
  return MTK_MUSB20_INT_DATA;
}

void MtkMusb20HostIntInAbort(const MTK_MUSB20_HOST_OPS *ops, uint8_t host_ep) {
  uint16_t csr;
  if (!ops_valid(ops) || host_ep < MTK_MUSB20_INT_SLOT_FIRST || host_ep > MTK_MUSB20_INT_SLOT_LAST) return;
  m_w8(ops, MTK_MUSB20_INDEX, host_ep);
  csr = m_r16(ops, MTK_MUSB20_RXCSR);
  if ((csr & MTK_MUSB20_RXCSR_H_REQPKT) != 0u) {
    m_w16(ops, MTK_MUSB20_RXCSR, (uint16_t)(csr & ~MTK_MUSB20_RXCSR_H_REQPKT));
  }
  csr = m_r16(ops, MTK_MUSB20_RXCSR);
  if ((csr & MTK_MUSB20_RXCSR_RXPKTRDY) != 0u) {
    m_w16(ops, MTK_MUSB20_RXCSR, MTK_MUSB20_RXCSR_FLUSHFIFO);
  }
  m_w16(ops, MTK_MUSB20_RXCSR, 0u);
  m_w16(ops, MTK_MUSB20_INTRRX, (uint16_t)(1u << host_ep));
  m_w8(ops, MTK_MUSB20_INDEX, 0u);
}

/* ==================== 5. USB Mass Storage BOT (BBB) & SCSI ==================== */

int MtkMusb20ParseMscConfigDesc(const uint8_t *cfg, uint32_t cfg_len, MTK_MUSB20_MSC_INFO *out_msc) {
  uint32_t pos = 0u;
  int in_msc_iface = 0;
  if (!cfg || cfg_len < 9u || !out_msc) return 0;
  u_zero(out_msc, sizeof(*out_msc));

  while (pos + 2u <= cfg_len) {
    uint8_t blen  = cfg[pos];
    uint8_t btype = cfg[pos + 1u];
    if (blen < 2u || pos + blen > cfg_len) break;

    if (btype == MTK_MUSB20_DESC_INTERFACE && blen >= 9u) {
      if (cfg[pos + 5u] == MTK_MUSB20_CLASS_MASS_STORAGE &&
          cfg[pos + 6u] == MTK_MUSB20_SUBCLASS_SCSI &&
          cfg[pos + 7u] == MTK_MUSB20_PROTO_BBB) {
        in_msc_iface = 1;
        out_msc->iface_num = cfg[pos + 2u];
      } else {
        in_msc_iface = 0;
      }
    } else if (btype == MTK_MUSB20_DESC_ENDPOINT && blen >= 7u && in_msc_iface) {
      uint8_t ep_addr = cfg[pos + 2u];
      uint8_t attrs   = (uint8_t)(cfg[pos + 3u] & 0x03u);
      uint16_t mps    = rd_le16(cfg + pos + 4u);
      if (attrs == 2u) { /* Bulk endpoint */
        if ((ep_addr & 0x80u) != 0u && out_msc->bulk_in_ep == 0u) {
          out_msc->bulk_in_ep  = (uint8_t)(ep_addr & 0x0Fu);
          out_msc->bulk_in_mps = mps;
        } else if ((ep_addr & 0x80u) == 0u && out_msc->bulk_out_ep == 0u) {
          out_msc->bulk_out_ep  = (uint8_t)(ep_addr & 0x0Fu);
          out_msc->bulk_out_mps = mps;
        }
      }
    }
    pos += blen;
  }

  return (out_msc->bulk_in_ep != 0u && out_msc->bulk_out_ep != 0u) ? 1 : 0;
}

MTK_MUSB20_XFER_STATUS MtkMusb20BotScsiCommand(const MTK_MUSB20_HOST_OPS *ops,
                                         MTK_MUSB20_HOST_STATE *st,
                                         const MTK_MUSB20_MSC_INFO *msc,
                                         uint8_t lun,
                                         const uint8_t *cdb,
                                         uint8_t cdb_len,
                                         int data_in,
                                         uint8_t *data,
                                         uint32_t data_len,
                                         uint32_t *out_actual,
                                         uint8_t *out_csw_status) {
  uint8_t cbw[MTK_MUSB20_BOT_CBW_SIZE], csw[MTK_MUSB20_BOT_CSW_SIZE];
  uint32_t tag, got = 0u;
  MTK_MUSB20_XFER_STATUS rc;

  if (out_actual) *out_actual = 0u;
  if (out_csw_status) *out_csw_status = 0xFFu;
  if (!ops_valid(ops) || !st || !msc || !cdb || cdb_len == 0u || cdb_len > 16u) return MTK_MUSB20_ERR_PARAM;

  tag = st->csw_tag_seq++;
  if (st->csw_tag_seq == 0u) st->csw_tag_seq = 1u;

  /* 1. Build 31-byte Command Block Wrapper (CBW) */
  u_zero(cbw, sizeof(cbw));
  wr_le32(cbw + 0u, MTK_MUSB20_BOT_CBW_SIGNATURE);
  wr_le32(cbw + 4u, tag);
  wr_le32(cbw + 8u, data_len);
  cbw[12] = data_in ? MTK_MUSB20_BOT_FLAG_DATA_IN : MTK_MUSB20_BOT_FLAG_DATA_OUT;
  cbw[13] = (uint8_t)(lun & 0x0Fu);
  cbw[14] = cdb_len;
  u_copy(cbw + 15u, cdb, cdb_len);

  rc = MtkMusb20HostBulkTransfer(ops, st, msc->dev_addr, st->port_speed,
                              msc->bulk_out_ep, 0, msc->bulk_out_mps,
                              cbw, MTK_MUSB20_BOT_CBW_SIZE, &got);
  if (rc != MTK_MUSB20_OK || got != MTK_MUSB20_BOT_CBW_SIZE) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_IO;

  /* 2. Optional Data Phase */
  if (data_len > 0u) {
    rc = MtkMusb20HostBulkTransfer(ops, st, msc->dev_addr, st->port_speed,
                                data_in ? msc->bulk_in_ep : msc->bulk_out_ep,
                                data_in,
                                data_in ? msc->bulk_in_mps : msc->bulk_out_mps,
                                data, data_len, &got);
    if (rc != MTK_MUSB20_OK) return rc;
    if (out_actual) *out_actual = got;
  }

  /* 3. Read 13-byte Command Status Wrapper (CSW) */
  u_zero(csw, sizeof(csw));
  rc = MtkMusb20HostBulkTransfer(ops, st, msc->dev_addr, st->port_speed,
                              msc->bulk_in_ep, 1, msc->bulk_in_mps,
                              csw, MTK_MUSB20_BOT_CSW_SIZE, &got);
  if (rc != MTK_MUSB20_OK || got != MTK_MUSB20_BOT_CSW_SIZE) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_CSW;
  if (rd_le32(csw + 0u) != MTK_MUSB20_BOT_CSW_SIGNATURE || rd_le32(csw + 4u) != tag) {
    return MTK_MUSB20_ERR_CSW;
  }
  if (out_csw_status) *out_csw_status = csw[12];
  return (csw[12] == 0u) ? MTK_MUSB20_OK : MTK_MUSB20_ERR_CSW;
}

static void copy_trimmed_ascii(char *dst, const uint8_t *src, uint32_t n) {
  uint32_t i;
  for (i = 0u; i < n; ++i) {
    uint8_t c = src[i];
    dst[i] = (c >= 0x20u && c <= 0x7Eu) ? (char)c : ' ';
  }
  dst[n] = 0;
}

MTK_MUSB20_XFER_STATUS MtkMusb20MscReadBlocks(const MTK_MUSB20_HOST_OPS *ops,
                                        MTK_MUSB20_HOST_STATE *st,
                                        const MTK_MUSB20_MSC_INFO *msc,
                                        uint32_t start_lba,
                                        uint16_t num_blocks,
                                        uint8_t *out_buf,
                                        uint32_t out_cap) {
  uint8_t cdb[10];
  uint32_t want, actual = 0u;
  uint8_t csw_st = 0xFFu;
  if (!msc || !out_buf || num_blocks == 0u || msc->block_size == 0u) return MTK_MUSB20_ERR_PARAM;
  want = (uint32_t)num_blocks * msc->block_size;
  if (want > out_cap) return MTK_MUSB20_ERR_PARAM;

  u_zero(cdb, sizeof(cdb));
  cdb[0] = MTK_MUSB20_SCSI_READ_10;
  wr_be32(cdb + 2u, start_lba);
  cdb[7] = (uint8_t)((num_blocks >> 8) & 0xFFu);
  cdb[8] = (uint8_t)(num_blocks & 0xFFu);

  return MtkMusb20BotScsiCommand(ops, st, msc, 0u, cdb, 10u, 1, out_buf, want, &actual, &csw_st);
}

MTK_MUSB20_XFER_STATUS MtkMusb20MscEnumerateAndProbe(const MTK_MUSB20_HOST_OPS *ops,
                                               MTK_MUSB20_HOST_STATE *st,
                                               MTK_MUSB20_DEVICE_DESC *out_dev,
                                               MTK_MUSB20_MSC_INFO *out_msc,
                                               uint8_t *out_lba0,
                                               uint32_t lba0_cap) {
  MTK_MUSB20_SETUP_PKT s;
  MTK_MUSB20_DEVICE_DESC dev;
  uint8_t cfg[256], inq[36], cap[8], max_lun = 0u, csw_st = 0u;
  uint8_t cdb[10];
  uint32_t got = 0u;
  uint16_t total_len;
  MTK_MUSB20_XFER_STATUS rc;

  if (!ops_valid(ops) || !st || !out_dev || !out_msc) return MTK_MUSB20_ERR_PARAM;
  u_zero(&dev, sizeof(dev));
  u_zero(out_dev, sizeof(*out_dev));
  u_zero(out_msc, sizeof(*out_msc));

  /* 1. GET_DESCRIPTOR (Device, first 8 bytes -> full 18 bytes) at addr 0 */
  u_zero(&s, sizeof(s));
  s.bmRequestType = 0x80u; s.bRequest = MTK_MUSB20_REQ_GET_DESCRIPTOR;
  s.wValue = (uint16_t)(MTK_MUSB20_DESC_DEVICE << 8); s.wLength = 18u;
  rc = MtkMusb20HostControlTransfer(ops, st, 0u, st->port_speed, 64u, &s, (uint8_t *)&dev, 18u, &got);
  if (rc != MTK_MUSB20_OK || got < 18u) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_IO;

  /* 2. SET_ADDRESS (1) */
  u_zero(&s, sizeof(s));
  s.bmRequestType = 0x00u; s.bRequest = MTK_MUSB20_REQ_SET_ADDRESS; s.wValue = 1u;
  rc = MtkMusb20HostControlTransfer(ops, st, 0u, st->port_speed, dev.bMaxPacketSize0, &s, NULL, 0u, &got);
  if (rc != MTK_MUSB20_OK) return rc;
  udelay(ops, 2000u);

  /* 3. GET_DESCRIPTOR (Configuration header 9B -> full config) at addr 1 */
  u_zero(&s, sizeof(s));
  s.bmRequestType = 0x80u; s.bRequest = MTK_MUSB20_REQ_GET_DESCRIPTOR;
  s.wValue = (uint16_t)(MTK_MUSB20_DESC_CONFIG << 8); s.wLength = 9u;
  rc = MtkMusb20HostControlTransfer(ops, st, 1u, st->port_speed, dev.bMaxPacketSize0, &s, cfg, 9u, &got);
  if (rc != MTK_MUSB20_OK || got < 9u) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_IO;
  total_len = rd_le16(cfg + 2u);
  if (total_len > sizeof(cfg)) total_len = (uint16_t)sizeof(cfg);
  s.wLength = total_len;
  rc = MtkMusb20HostControlTransfer(ops, st, 1u, st->port_speed, dev.bMaxPacketSize0, &s, cfg, total_len, &got);
  if (rc != MTK_MUSB20_OK || got < 9u) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_IO;

  if (!MtkMusb20ParseMscConfigDesc(cfg, got, out_msc)) return MTK_MUSB20_ERR_STATE;
  out_msc->dev_addr = 1u;
  *out_dev = dev;

  /* 4. SET_CONFIGURATION (config value from cfg[5]) */
  u_zero(&s, sizeof(s));
  s.bmRequestType = 0x00u; s.bRequest = MTK_MUSB20_REQ_SET_CONFIG; s.wValue = cfg[5];
  rc = MtkMusb20HostControlTransfer(ops, st, 1u, st->port_speed, dev.bMaxPacketSize0, &s, NULL, 0u, &got);
  if (rc != MTK_MUSB20_OK) return rc;

  /* 5. BOT GET_MAX_LUN (optional; STALL means single LUN 0) */
  u_zero(&s, sizeof(s));
  s.bmRequestType = 0xA1u; s.bRequest = MTK_MUSB20_REQ_BOT_GET_MAX_LUN;
  s.wIndex = out_msc->iface_num; s.wLength = 1u;
  rc = MtkMusb20HostControlTransfer(ops, st, 1u, st->port_speed, dev.bMaxPacketSize0, &s, &max_lun, 1u, &got);
  out_msc->max_lun = (rc == MTK_MUSB20_OK && got == 1u) ? max_lun : 0u;

  /* 6. SCSI INQUIRY (36 bytes) */
  u_zero(cdb, sizeof(cdb));
  cdb[0] = MTK_MUSB20_SCSI_INQUIRY; cdb[4] = 36u;
  rc = MtkMusb20BotScsiCommand(ops, st, out_msc, 0u, cdb, 6u, 1, inq, sizeof(inq), &got, &csw_st);
  if (rc != MTK_MUSB20_OK || got < 36u) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_IO;
  copy_trimmed_ascii(out_msc->vendor,   inq + 8u,  8u);
  copy_trimmed_ascii(out_msc->product,  inq + 16u, 16u);
  copy_trimmed_ascii(out_msc->revision, inq + 32u, 4u);

  /* 7. SCSI TEST UNIT READY */
  u_zero(cdb, sizeof(cdb));
  cdb[0] = MTK_MUSB20_SCSI_TEST_UNIT_READY;
  rc = MtkMusb20BotScsiCommand(ops, st, out_msc, 0u, cdb, 6u, 0, NULL, 0u, &got, &csw_st);
  if (rc != MTK_MUSB20_OK) return rc;

  /* 8. SCSI READ CAPACITY (10) -> last_lba + block_size */
  u_zero(cdb, sizeof(cdb));
  cdb[0] = MTK_MUSB20_SCSI_READ_CAPACITY_10;
  rc = MtkMusb20BotScsiCommand(ops, st, out_msc, 0u, cdb, 10u, 1, cap, sizeof(cap), &got, &csw_st);
  if (rc != MTK_MUSB20_OK || got < 8u) return (rc != MTK_MUSB20_OK) ? rc : MTK_MUSB20_ERR_IO;
  out_msc->block_count = rd_be32(cap + 0u) + 1u;
  out_msc->block_size  = rd_be32(cap + 4u);
  out_msc->ready = 1u;

  /* 9. Optional LBA 0 readback */
  if (out_lba0 && out_msc->block_size > 0u && lba0_cap >= out_msc->block_size) {
    rc = MtkMusb20MscReadBlocks(ops, st, out_msc, 0u, 1u, out_lba0, lba0_cap);
    if (rc != MTK_MUSB20_OK) return rc;
  }
  return MTK_MUSB20_OK;
}
