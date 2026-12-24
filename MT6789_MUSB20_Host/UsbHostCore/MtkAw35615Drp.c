/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding Awinic AW35615 (FUSB302B-compatible) Type-C CC & DRP Role Engine.
 * Zero libc dependencies, strict bounds checks, ASan/UBSan clean.
 */
#include "MtkAw35615Drp.h"

static int AwR(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st, uint8_t reg, uint8_t *val) {
  if (!io || !io->read_reg || !val) return 0;
  if (!io->read_reg(io->ctx, reg, val)) {
    if (st) st->io_err_count++;
    return 0;
  }
  return 1;
}

static int AwW(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st, uint8_t reg, uint8_t val) {
  if (!io || !io->write_reg) return 0;
  if (!io->write_reg(io->ctx, reg, val)) {
    if (st) st->io_err_count++;
    return 0;
  }
  return 1;
}

static void AwDelay(const MTK_AW35615_IO *io, uint32_t us) {
  if (io && io->delay_us && us > 0u) io->delay_us(io->ctx, us);
}

void MtkAw35615StateInit(MTK_AW35615_STATE *st) {
  uint8_t *p = (uint8_t *)st;
  uint32_t i;
  if (!st) return;
  for (i = 0u; i < (uint32_t)sizeof(*st); ++i) p[i] = 0u;
}

int MtkAw35615ProbeReadOnly(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st) {
  uint8_t id = 0u, s0 = 0u, s1a = 0u, c2 = 0u, sw0 = 0u;
  if (!io || !st) return 0;
  if (!AwR(io, st, AW35615_REG_DEVICE_ID, &id)) return 0;
  if (id == 0x00u || id == 0xFFu) return 0;

  (void)AwR(io, st, AW35615_REG_STATUS0, &s0);
  (void)AwR(io, st, AW35615_REG_STATUS1A, &s1a);
  (void)AwR(io, st, AW35615_REG_CONTROL2, &c2);
  (void)AwR(io, st, AW35615_REG_SWITCHES0, &sw0);

  st->detected       = 1u;
  st->device_id      = id;
  st->vbus_ok        = (uint8_t)((s0 >> 7) & 1u);
  st->last_togss     = (uint8_t)((s1a >> 3) & 0x07u);
  st->last_status0   = s0;
  st->last_control2  = c2;
  st->last_switches0 = sw0;
  return 1;
}

/* Measure CC termination under verified Source Rp 1.5A (180 uA):
 *   MDAC=0x25 (1.60V): COMP==1 -> Open (0)
 *   MDAC=0x09 (0.42V): COMP==1 -> Rd (2), COMP==0 -> Ra (1) */
static uint8_t AwMeasureSourceCcPin(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st, uint8_t cc_pin) {
  uint8_t sw0 = (cc_pin == 1u) ? 0xC4u : 0xC8u; /* PU_EN2|PU_EN1|MEAS_CCx */
  uint8_t s0_hi = 0u, s0_lo = 0u;

  if (!AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF)) return AW35615_TERM_OPEN;
  if (!AwW(io, st, AW35615_REG_SWITCHES0, sw0)) return AW35615_TERM_OPEN;
  AwDelay(io, 500u);
  if (!AwR(io, st, AW35615_REG_STATUS0, &s0_hi)) return AW35615_TERM_OPEN;
  if ((s0_hi & 0x20u) != 0u) return AW35615_TERM_OPEN; /* > 1.6V -> Open */

  if (!AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VRD_DEF)) return AW35615_TERM_OPEN;
  AwDelay(io, 1000u);
  if (!AwR(io, st, AW35615_REG_STATUS0, &s0_lo)) {
    (void)AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF);
    return AW35615_TERM_OPEN;
  }
  (void)AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF);
  return ((s0_lo & 0x20u) != 0u) ? AW35615_TERM_RD : AW35615_TERM_RA;
}

int MtkAw35615EnterSinkRd(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st) {
  uint8_t id = 0u, s0_cc1 = 0u, s0_cc2 = 0u, bc1, bc2, sw0;
  if (!io || !st) return 0;
  if (!AwR(io, st, AW35615_REG_DEVICE_ID, &id) || id == 0x00u || id == 0xFFu) return 0;
  st->detected  = 1u;
  st->device_id = id;

  /* Stop HW DRP toggle, clear Rp/PD TX, hold both Sink Rd pull-downs (0x03) */
  if (!AwW(io, st, AW35615_REG_SWITCHES1, 0x00u)) return 0;
  if (!AwW(io, st, AW35615_REG_CONTROL2, 0x00u)) return 0;
  if (!AwW(io, st, AW35615_REG_CONTROL0, 0x20u)) return 0; /* INT_MASK=1, HOST_CUR=0 */
  if (!AwW(io, st, AW35615_REG_MEASURE, 0x25u)) return 0;
  if (!AwW(io, st, AW35615_REG_POWER, 0x07u)) return 0;

  if (!AwW(io, st, AW35615_REG_SWITCHES0, 0x07u)) return 0; /* PDWN1|PDWN2|MEAS_CC1 */
  AwDelay(io, 300u);
  if (!AwR(io, st, AW35615_REG_STATUS0, &s0_cc1)) return 0;

  if (!AwW(io, st, AW35615_REG_SWITCHES0, 0x0Bu)) return 0; /* PDWN1|PDWN2|MEAS_CC2 */
  AwDelay(io, 300u);
  if (!AwR(io, st, AW35615_REG_STATUS0, &s0_cc2)) return 0;

  bc1 = (uint8_t)(s0_cc1 & 0x03u);
  bc2 = (uint8_t)(s0_cc2 & 0x03u);
  st->cc1_state = bc1;
  st->cc2_state = bc2;
  st->vbus_ok   = (uint8_t)(((s0_cc1 | s0_cc2) >> 7) & 1u);

  if (bc1 >= bc2 && bc1 > 0u) {
    st->active_cc = 1u;
    sw0 = 0x07u;
    st->last_status0 = s0_cc1;
  } else if (bc2 > bc1) {
    st->active_cc = 2u;
    sw0 = 0x0Bu;
    st->last_status0 = s0_cc2;
  } else {
    st->active_cc = 0u;
    sw0 = 0x03u;
    st->last_status0 = s0_cc1;
  }
  (void)AwW(io, st, AW35615_REG_SWITCHES0, sw0);

  st->role           = MTK_AW35615_ROLE_SINK;
  st->last_control2  = 0x00u;
  st->last_switches0 = sw0;
  st->last_togss     = 0u;
  return 1;
}

int MtkAw35615EnterDrpToggle(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st) {
  uint8_t id = 0u, dummy = 0u, s0 = 0u;
  if (!io || !st) return 0;
  if (!AwR(io, st, AW35615_REG_DEVICE_ID, &id) || id == 0x00u || id == 0xFFu) return 0;
  st->detected  = 1u;
  st->device_id = id;

  /* Exact Awinic TypeC.c clearState + SetStateUnattached DRP toggle sequence:
   *   - Stop toggle & PD TX
   *   - Clear SWITCHES0 so HW toggle autonomously alternates Rp / Rd on CC1/CC2
   *   - Mask all IRQs except M_TOGDONE (bit 6 = 0 -> MASKA = 0xBF), keep INT_MASK=1
   *   - Set HOST_CUR = 10b (1.5A = 0x08) in CONTROL0
   *   - POWER = 0x01 (BGR + Wake; HW toggle drives measure block automatically)
   *   - Wait 5 ms, then write CONTROL2 = 0x03 (MODE=01b DRP | TOGGLE=1) */
  if (!AwW(io, st, AW35615_REG_CONTROL2, 0x00u)) return 0;
  if (!AwW(io, st, AW35615_REG_SWITCHES1, 0x00u)) return 0;
  if (!AwW(io, st, AW35615_REG_SWITCHES0, 0x00u)) return 0;
  if (!AwW(io, st, AW35615_REG_MASK, 0xFFu)) return 0;
  if (!AwW(io, st, AW35615_REG_MASKA, 0xBFu)) return 0; /* Unmask I_TOGDONE only */
  if (!AwW(io, st, AW35615_REG_MASKB, 0xFFu)) return 0;
  if (!AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF)) return 0;
  if (!AwW(io, st, AW35615_REG_CONTROL0, AW35615_CTL0_HOST_CUR_DEF)) return 0; /* INT_MASK=1 | HOST_CUR=1.5A */
  if (!AwW(io, st, AW35615_REG_POWER, 0x01u)) return 0;

  (void)AwR(io, st, AW35615_REG_INTERRUPTA, &dummy);
  (void)AwR(io, st, AW35615_REG_INTERRUPTB, &dummy);
  (void)AwR(io, st, AW35615_REG_INTERRUPT, &dummy);
  AwDelay(io, 5000u);

  if (!AwW(io, st, AW35615_REG_CONTROL2, 0x03u)) return 0; /* MODE=DRP(01b) | TOGGLE=1 */
  (void)AwR(io, st, AW35615_REG_STATUS0, &s0);

  st->role           = MTK_AW35615_ROLE_DRP_TOGGLE;
  st->active_cc      = 0u;
  st->cc1_state      = 0u;
  st->cc2_state      = 0u;
  st->vbus_ok        = (uint8_t)((s0 >> 7) & 1u);
  st->last_togss     = 0u;
  st->last_status0   = s0;
  st->last_control2  = 0x03u;
  st->last_switches0 = 0x00u;
  return 1;
}

MTK_AW35615_DRP_EVT MtkAw35615PollDrp(const MTK_AW35615_IO *io,
                                      MTK_AW35615_STATE *st,
                                      uint8_t ext_vbus_present) {
  uint8_t s0 = 0u, s1a = 0u, inta = 0u, c2 = 0u, togss;
  if (!io || !st) return MTK_AW35615_EVT_IO_ERROR;

  if (!AwR(io, st, AW35615_REG_STATUS0, &s0)) return MTK_AW35615_EVT_IO_ERROR;
  if (!AwR(io, st, AW35615_REG_STATUS1A, &s1a)) return MTK_AW35615_EVT_IO_ERROR;
  if (!AwR(io, st, AW35615_REG_INTERRUPTA, &inta)) return MTK_AW35615_EVT_IO_ERROR;
  (void)AwR(io, st, AW35615_REG_CONTROL2, &c2);

  togss = (uint8_t)((s1a >> 3) & 0x07u);
  st->vbus_ok       = (uint8_t)((s0 >> 7) & 1u);
  st->last_togss    = togss;
  st->last_status0  = s0;
  st->last_control2 = c2;

  /* External 5V VBUS (PC or wall charger) ALWAYS takes priority as Sink! */
  if (st->vbus_ok || ext_vbus_present ||
      togss == AW35615_TOGSS_SNK1 || togss == AW35615_TOGSS_SNK2) {
    return MTK_AW35615_EVT_SINK_ATTACHED;
  }

  /* Hardware DRP stopped on Rd (Sink device / hub / OTG adapter / flash drive) */
  if (togss == AW35615_TOGSS_SRC1 || togss == AW35615_TOGSS_SRC2) {
    st->active_cc = (togss == AW35615_TOGSS_SRC1) ? 1u : 2u;
    return MTK_AW35615_EVT_SOURCE_ATTACHED;
  }

  /* Audio accessory (Ra/Ra) or toggle accidentally stopped: restart DRP toggle */
  if (togss == AW35615_TOGSS_AUDIO_ACC || (c2 & 0x01u) == 0u || (inta & 0x40u) != 0u) {
    (void)AwW(io, st, AW35615_REG_CONTROL2, 0x00u);
    AwDelay(io, 1000u);
    (void)AwW(io, st, AW35615_REG_CONTROL2, 0x03u);
    st->last_control2 = 0x03u;
  }

  return MTK_AW35615_EVT_NONE;
}

int MtkAw35615EnterSourceRp(const MTK_AW35615_IO *io,
                            MTK_AW35615_STATE *st,
                            uint8_t force_manual) {
  uint8_t id = 0u, cc1_term, cc2_term, final_sw0, s0 = 0u;
  if (!io || !st) return 0;
  if (!AwR(io, st, AW35615_REG_DEVICE_ID, &id) || id == 0x00u || id == 0xFFu) return 0;
  st->detected  = 1u;
  st->device_id = id;

  /* Exact TypeC.c SetStateAttachWaitSource glitch-free order:
   * Drive Source Rp pull-ups BEFORE clearing TOGGLE=0 so hubs never see a brief Rd drop! */
  if (!AwW(io, st, AW35615_REG_POWER, 0x07u)) return 0;
  if (!AwW(io, st, AW35615_REG_SWITCHES1, 0x00u)) return 0;
  if (!AwW(io, st, AW35615_REG_CONTROL0, AW35615_CTL0_HOST_CUR_DEF)) return 0; /* INT_MASK=1 | HOST_CUR=1.5A */
  if (!AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF)) return 0;    /* 1.60V vOpen threshold */
  if (!AwW(io, st, AW35615_REG_SWITCHES0, 0xC4u)) return 0;/* PU_EN2|PU_EN1|MEAS_CC1 */
  if (!AwW(io, st, AW35615_REG_CONTROL2, 0x00u)) return 0; /* Disable DRP toggle */

  cc1_term = AwMeasureSourceCcPin(io, st, 1u);
  cc2_term = AwMeasureSourceCcPin(io, st, 2u);
  st->cc1_state = cc1_term;
  st->cc2_state = cc2_term;

  if (cc1_term == AW35615_TERM_RD) {
    st->active_cc = 1u;
    final_sw0 = 0xC4u; /* PU_EN2|PU_EN1|MEAS_CC1 */
  } else if (cc2_term == AW35615_TERM_RD) {
    st->active_cc = 2u;
    final_sw0 = 0xC8u; /* PU_EN2|PU_EN1|MEAS_CC2 */
  } else if (force_manual) {
    st->active_cc = 0u;
    final_sw0 = 0xC4u; /* Keep both Rp pull-ups active awaiting manual device attach */
  } else {
    /* Spurious toggle (neither CC has valid Rd): caller should return to DRP toggle */
    st->active_cc = 0u;
    return 0;
  }

  /* Drop advertised Source Rp from 1.5A (180 uA) to Default USB 500 mA (80 uA)
   * BEFORE enabling 5V VBUS so USB-C phones cap charging draw <= 500 mA during
   * large data transfers instead of tripping SC89890H 1.2A BOOST OCP or drooping Vbat!
   * Under 80 uA, 5.1k Rd sits at ~0.41V (< 1.60V MDAC_VOPEN -> COMP=0 attached). */
  if (!AwW(io, st, AW35615_REG_CONTROL0, AW35615_CTL0_HOST_CUR_USB500)) return 0;
  if (!AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF)) return 0;
  if (!AwW(io, st, AW35615_REG_SWITCHES0, final_sw0)) return 0;
  AwDelay(io, 500u);
  (void)AwR(io, st, AW35615_REG_STATUS0, &s0);

  st->role           = force_manual ? MTK_AW35615_ROLE_MANUAL_SRC : MTK_AW35615_ROLE_SOURCE;
  st->vbus_ok        = (uint8_t)((s0 >> 7) & 1u);
  st->last_status0   = s0;
  st->last_control2  = 0x00u;
  st->last_switches0 = final_sw0;
  return 1;
}

int MtkAw35615CheckSourceAttached(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st) {
  uint8_t s0 = 0u, sw0 = 0u, meas = 0u, want_sw0;
  if (!io || !st) return -1;
  if (!AwR(io, st, AW35615_REG_STATUS0, &s0)) return -1;
  if ((s0 & 0x20u) != 0u) {
    /* Verify Source Rp pull-ups and 1.60V MDAC were not disturbed before reporting Open */
    want_sw0 = (st->active_cc == 2u) ? 0xC8u : 0xC4u;
    if (AwR(io, st, AW35615_REG_SWITCHES0, &sw0) && AwR(io, st, AW35615_REG_MEASURE, &meas)) {
      if ((sw0 & 0xCCu) != want_sw0 || meas != AW35615_MDAC_VOPEN_DEF) {
        (void)AwW(io, st, AW35615_REG_CONTROL0, AW35615_CTL0_HOST_CUR_USB500);
        (void)AwW(io, st, AW35615_REG_MEASURE, AW35615_MDAC_VOPEN_DEF);
        (void)AwW(io, st, AW35615_REG_SWITCHES0, want_sw0);
        AwDelay(io, 500u);
        if (!AwR(io, st, AW35615_REG_STATUS0, &s0)) return -1;
        st->last_switches0 = want_sw0;
      }
    }
  }
  st->vbus_ok      = (uint8_t)((s0 >> 7) & 1u);
  st->last_status0 = s0;
  /* Under Rp 1.5A (180uA) with MDAC=0x25 (1.60V): COMP==0 means Rd (<1.6V) still attached;
   * COMP==1 means Open (>1.6V) -> Sink unplugged! */
  return ((s0 & 0x20u) == 0u) ? 1 : 0;
}

int MtkAw35615CheckSinkAttached(const MTK_AW35615_IO *io,
                                MTK_AW35615_STATE *st,
                                uint8_t ext_vbus_present) {
  uint8_t s0 = 0u, bc;
  if (!io || !st) return -1;
  if (!AwR(io, st, AW35615_REG_STATUS0, &s0)) return -1;
  bc = (uint8_t)(s0 & 0x03u);
  st->vbus_ok      = (uint8_t)((s0 >> 7) & 1u);
  st->last_status0 = s0;
  if (st->active_cc == 1u) st->cc1_state = bc;
  else if (st->active_cc == 2u) st->cc2_state = bc;
  return (st->vbus_ok || ext_vbus_present || bc > 0u) ? 1 : 0;
}
