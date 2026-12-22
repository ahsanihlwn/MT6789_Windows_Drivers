/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 ISP 6s Camera Subsystem Core Driver Logic (Freestanding C99).
 * Implements:
 *   - Camera I2C2/4/8 PIO (verified live on silicon via CAMPROBE v3)
 *   - Board Sensor Power Sequencing via allowlisted GPIO proxy (0 mW idle)
 *   - MIPI CSI-2 4-Lane D-PHY + SENINF + CAM_MUX (verbatim from libcam.halsensor.so)
 *   - CAMSV2/3 Direct Physical RAW10 DMA Engine (verbatim from libimageio_plat_drv.so)
 *   - Sensor table loading for SK Hynix HI1333 (Rear) & Samsung S5K4HAYX (Front)
 */
#include "MtkCamCore.h"
#include "Hi1333SensorTables.h"
#include "S5k4hayxSensorTables.h"

static __inline uint32_t R32(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off) {
  return ops->mmio_read32(ops->ctx, bank, off);
}
static __inline void W32(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off, uint32_t val) {
  ops->mmio_write32(ops->ctx, bank, off, val);
}
static __inline void U32(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off, uint32_t mask, uint32_t val) {
  W32(ops, bank, off, (R32(ops, bank, off) & ~mask) | (val & mask));
}
static __inline uint16_t R16(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off) {
  return ops->mmio_read16(ops->ctx, bank, off);
}
static __inline void W16(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off, uint16_t val) {
  ops->mmio_write16(ops->ctx, bank, off, val);
}
static __inline uint8_t R8(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off) {
  return ops->mmio_read8(ops->ctx, bank, off);
}
static __inline void W8(const MTK_CAM_OPS *ops, uint32_t bank, uint32_t off, uint8_t val) {
  ops->mmio_write8(ops->ctx, bank, off, val);
}
static __inline void DelayUs(const MTK_CAM_OPS *ops, uint32_t us) {
  if (ops && ops->delay_us && us > 0u) ops->delay_us(ops->ctx, us);
}

/* ==================== Subsystem Init ==================== */

int MtkCamInitSubsystem(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st) {
  uint32_t port;
  uint32_t pwr = 0u, con = 0u;
  if (!ops || !st) return 0;

  /* Ensure SCPSYS POWER_DOMAIN_CAM (bit 23) is ON via allowlisted BT proxy */
  if (ops->query_cam_pwr) {
    if (!ops->query_cam_pwr(ops->ctx, 1u, &pwr, &con)) {
      return 0;
    }
    st->last_pwr_status = pwr;
    st->last_cam_pwr_con = con;
    if ((pwr & (1u << 23)) == 0u || (con & (1u << 12)) != 0u) {
      return 0;
    }
  }

  /* Ungate IMP_IIC_WRAP_S (I2C2/4/8) and CAMSYS_MAIN clock gates */
  W32(ops, MTK_CAM_REG_IMP_IIC_WRAP_S, MTK_CAM_IMP_S_CG_CLR, MTK_CAM_IMP_S_I2C248_MASK);
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_CG_CLR, 0xFFFFFFFFu);

  /* Configure SMI_LARB13/14 exact stock MT6789 OSTDL/MISC (mtk-smi.ko) & bypass IOMMU (MMU_EN=0) */
  {
    static const uint8_t kLarb13Ostdl[12] = { 2u, 12u, 12u, 1u, 1u, 1u, 6u, 6u, 6u, 18u, 6u, 1u };
    static const uint8_t kLarb14Ostdl[6]  = { 1u, 1u, 1u, 1u, 18u, 6u };
    W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB13_OFF + 0x0024u, 0x00370256u);
    W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB13_OFF + 0x0040u, 0x00000001u);
    W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB14_OFF + 0x0024u, 0x00370256u);
    W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB14_OFF + 0x0040u, 0x00000001u);
    for (port = 0u; port < 12u; ++port) {
      W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB13_OFF + 0x0200u + port * 4u, kLarb13Ostdl[port]);
    }
    for (port = 0u; port < 6u; ++port) {
      W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB14_OFF + 0x0200u + port * 4u, kLarb14Ostdl[port]);
    }
    for (port = 0u; port < 16u; ++port) {
      W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB13_OFF + 0x0380u + port * 4u, 0u);
      W32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_LARB14_OFF + 0x0380u + port * 4u, 0u);
    }
  }

  /* Initialize Camera I2C4 (Front) and I2C8 (Rear) with live-verified MT6789 400 kHz timing */
  MtkCamI2cInitController(ops, MTK_CAM_REG_I2C4);
  MtkCamI2cInitController(ops, MTK_CAM_REG_I2C8);

  /* Default resolved CAMSV cam_mux indices (overridden dynamically on first frame) */
  st->camsv_cam_mux_id[0] = 5u; /* CAMSV2 */
  st->camsv_cam_mux_id[1] = 6u; /* CAMSV3 */
  return 1;
}

/* ==================== MT6789 Camera I2C PIO (Verified Live on I2C4 & I2C8) ==================== */

void MtkCamI2cInitController(const MTK_CAM_OPS *ops, uint32_t i2c_bank) {
  W16(ops, i2c_bank, MTK_CAM_I2C_SOFTRESET, 1u);
  DelayUs(ops, 50u);
  W16(ops, i2c_bank, MTK_CAM_I2C_SOFTRESET, 0u);
  DelayUs(ops, 50u);
  W16(ops, i2c_bank, MTK_CAM_I2C_IRQ_MASK, 0u);
  W16(ops, i2c_bank, MTK_CAM_I2C_IRQ_STATUS, 0xFFFFu);
  W16(ops, i2c_bank, MTK_CAM_I2C_FIFO_CLEAR, 1u);
  /* Exact live timing measured on MT6789 I2C6 & live-verified on I2C4/I2C8 in CAMPROBE v3 */
  W16(ops, i2c_bank, MTK_CAM_I2C_IO_CONFIG, 0x0003u);
  W16(ops, i2c_bank, MTK_CAM_I2C_CLOCK_DIV, 0x0001u);
  W16(ops, i2c_bank, MTK_CAM_I2C_TIMING,    0x0020u);
  W16(ops, i2c_bank, MTK_CAM_I2C_LTIMING,   0x0020u);
  W16(ops, i2c_bank, MTK_CAM_I2C_EXT_CONF,  0x1801u);
  W16(ops, i2c_bank, MTK_CAM_I2C_DELAY_LEN, 0x0002u);
  W16(ops, i2c_bank, MTK_CAM_I2C_HS,        0x0000u);
  W16(ops, i2c_bank, MTK_CAM_I2C_CONTROL,   0x0028u); /* ACKERR_DET_EN | CLK_EXT_EN */
}

static int I2cWaitDone(const MTK_CAM_OPS *ops, uint32_t i2c_bank) {
  uint32_t polls;
  for (polls = 0u; polls < 4000u; ++polls) {
    uint16_t sta = R16(ops, i2c_bank, MTK_CAM_I2C_IRQ_STATUS);
    if ((sta & MTK_CAM_I2C_IRQ_ALL) != 0u) {
      W16(ops, i2c_bank, MTK_CAM_I2C_IRQ_STATUS, 0xFFFFu);
      return ((sta & MTK_CAM_I2C_DONE_BIT) != 0u && (sta & MTK_CAM_I2C_ERR_BITS) == 0u) ? 1 : 0;
    }
    DelayUs(ops, 5u);
  }
  W16(ops, i2c_bank, MTK_CAM_I2C_SOFTRESET, 1u);
  DelayUs(ops, 10u);
  W16(ops, i2c_bank, MTK_CAM_I2C_SOFTRESET, 0u);
  return 0;
}

int MtkCamI2cReadReg16(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t i2c_bank,
                       uint8_t addr7, uint16_t reg, uint8_t read_len, uint8_t *out_buf) {
  uint8_t i;
  if (!ops || !out_buf || read_len == 0u || read_len > 4u) return 0;
  W16(ops, i2c_bank, MTK_CAM_I2C_IRQ_STATUS, 0xFFFFu);
  W16(ops, i2c_bank, MTK_CAM_I2C_FIFO_CLEAR, 1u);
  /* 0x007A = TRANSFER_LEN_CHANGE(0x40) | ACKERR_DET(0x20) | DIR_CHANGE(0x10) | CLK_EXT(0x08) | RS(0x02) */
  W16(ops, i2c_bank, MTK_CAM_I2C_CONTROL, (read_len == 2u) ? 0x003Au : 0x007Au);
  W16(ops, i2c_bank, MTK_CAM_I2C_SLAVE_ADDR1, (uint16_t)((uint16_t)addr7 << 1));
  W16(ops, i2c_bank, MTK_CAM_I2C_WRITE_LEN, 2u);
  W16(ops, i2c_bank, MTK_CAM_I2C_READ_LEN, read_len);
  W16(ops, i2c_bank, MTK_CAM_I2C_TRANSACTIONS, 2u);
  W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(reg >> 8));
  W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(reg & 0xFFu));
  W16(ops, i2c_bank, MTK_CAM_I2C_START, 1u);
  if (!I2cWaitDone(ops, i2c_bank)) {
    if (st) st->i2c_tx_err++;
    return 0;
  }
  for (i = 0u; i < read_len; ++i) {
    out_buf[i] = R8(ops, i2c_bank, MTK_CAM_I2C_DATA);
  }
  if (st) st->i2c_tx_ok++;
  return 1;
}

int MtkCamI2cWriteOp(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t i2c_bank,
                     uint8_t addr7, const CAM_SENSOR_REG_OP *op) {
  if (!ops || !op) return 0;
  if (op->len == 0u) {
    DelayUs(ops, (uint32_t)op->val);
    return 1;
  }
  if (op->len != 3u && op->len != 4u) return 0;

  W16(ops, i2c_bank, MTK_CAM_I2C_IRQ_STATUS, 0xFFFFu);
  W16(ops, i2c_bank, MTK_CAM_I2C_FIFO_CLEAR, 1u);
  W16(ops, i2c_bank, MTK_CAM_I2C_CONTROL, 0x0028u); /* Pure write, ACKERR_DET | CLK_EXT */
  W16(ops, i2c_bank, MTK_CAM_I2C_SLAVE_ADDR1, (uint16_t)((uint16_t)addr7 << 1));
  W16(ops, i2c_bank, MTK_CAM_I2C_WRITE_LEN, op->len);
  W16(ops, i2c_bank, MTK_CAM_I2C_TRANSACTIONS, 1u);
  W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(op->reg >> 8));
  W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(op->reg & 0xFFu));
  if (op->len == 4u) {
    W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(op->val >> 8));
    W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(op->val & 0xFFu));
  } else {
    W8(ops, i2c_bank, MTK_CAM_I2C_DATA, (uint8_t)(op->val & 0xFFu));
  }
  W16(ops, i2c_bank, MTK_CAM_I2C_START, 1u);
  if (!I2cWaitDone(ops, i2c_bank)) {
    if (st) st->i2c_tx_err++;
    return 0;
  }
  if (st) st->i2c_tx_ok++;
  return 1;
}

int MtkCamI2cWriteTable(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t i2c_bank,
                        uint8_t addr7, const CAM_SENSOR_REG_OP *tbl, uint32_t count) {
  uint32_t i;
  for (i = 0u; i < count; ++i) {
    if (!MtkCamI2cWriteOp(ops, st, i2c_bank, addr7, &tbl[i])) {
      /* Single retry after bus settle for long MCU patch streams */
      DelayUs(ops, 100u);
      MtkCamI2cInitController(ops, i2c_bank);
      if (!MtkCamI2cWriteOp(ops, st, i2c_bank, addr7, &tbl[i])) {
        return 0;
      }
    }
  }
  return 1;
}

/* ==================== Sensor Power Sequencing & Probing ==================== */

int MtkCamPowerOnSlot(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot) {
  const CAM_SENSOR_PROFILE *prof;
  if (!ops || !st || slot >= CAM_SENSOR_SLOT_COUNT || !ops->gpio_set_output || !ops->gpio_set_mode) {
    return 0;
  }
  if (st->slot_powered[slot]) return 1;
  prof = &gCameraSensorProfiles[slot];

  /* Hold sensor RST & PDN low before raising LDO rails */
  if (!ops->gpio_set_output(ops->ctx, prof->gpio_rst, 0u)) return 0;
  if (!ops->gpio_set_output(ops->ctx, prof->gpio_pdn, 0u)) return 0;

  if (st->rail_refcount == 0u) {
    if (!ops->gpio_set_output(ops->ctx, CAM_BOARD_GPIO_VCAMIO, 1u)) return 0;
    DelayUs(ops, 3000u);
    if (!ops->gpio_set_output(ops->ctx, CAM_BOARD_GPIO_VCAMA, 1u)) return 0;
    DelayUs(ops, 3000u);
    if (!ops->gpio_set_output(ops->ctx, CAM_BOARD_GPIO_VCAMD, 1u)) return 0;
    DelayUs(ops, 3000u);
  }
  st->rail_refcount++;

  /* Enable 24 MHz CMMCLK (Mode 1), wait 5ms, then release RST=1 */
  if (!ops->gpio_set_mode(ops->ctx, prof->gpio_mclk, 1u)) return 0;
  DelayUs(ops, 5000u);
  if (!ops->gpio_set_output(ops->ctx, prof->gpio_rst, 1u)) return 0;
  DelayUs(ops, 8000u);

  MtkCamI2cInitController(ops, prof->i2c_region_idx);
  st->slot_powered[slot] = 1u;
  return 1;
}

int MtkCamPowerOffSlot(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot) {
  const CAM_SENSOR_PROFILE *prof;
  if (!ops || !st || slot >= CAM_SENSOR_SLOT_COUNT || !ops->gpio_set_output || !ops->gpio_set_mode) {
    return 0;
  }
  if (!st->slot_powered[slot]) return 1;
  prof = &gCameraSensorProfiles[slot];

  /* Send sensor stream-off before cutting clocks/rails */
  if (st->slot_streaming[slot]) {
    CAM_SENSOR_REG_OP off_op = { prof->stream_reg, prof->stream_off_val, prof->stream_op_len };
    (void)MtkCamI2cWriteOp(ops, st, prof->i2c_region_idx, prof->i2c_addr7, &off_op);
    st->slot_streaming[slot] = 0u;
    DelayUs(ops, 2000u);
  }

  (void)ops->gpio_set_output(ops->ctx, prof->gpio_rst, 0u);
  (void)ops->gpio_set_output(ops->ctx, prof->gpio_pdn, 0u);
  (void)ops->gpio_set_mode(ops->ctx, prof->gpio_mclk, 0u);
  (void)ops->gpio_set_output(ops->ctx, prof->gpio_mclk, 0u);
  DelayUs(ops, 2000u);

  if (st->rail_refcount > 0u) st->rail_refcount--;
  if (st->rail_refcount == 0u) {
    (void)ops->gpio_set_output(ops->ctx, CAM_BOARD_GPIO_VCAMD, 0u);
    DelayUs(ops, 2000u);
    (void)ops->gpio_set_output(ops->ctx, CAM_BOARD_GPIO_VCAMA, 0u);
    DelayUs(ops, 2000u);
    (void)ops->gpio_set_output(ops->ctx, CAM_BOARD_GPIO_VCAMIO, 0u);
    DelayUs(ops, 2000u);
  }
  st->slot_powered[slot] = 0u;
  return 1;
}

int MtkCamProbeSlot(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot, uint16_t *out_chip_id) {
  const CAM_SENSOR_PROFILE *prof;
  uint8_t d[2] = { 0u, 0u };
  uint16_t id = 0u;
  int was_powered;
  int ok;
  if (!ops || !st || slot >= CAM_SENSOR_SLOT_COUNT) return 0;
  prof = &gCameraSensorProfiles[slot];
  was_powered = (st->slot_powered[slot] != 0u);

  if (!was_powered && !MtkCamPowerOnSlot(ops, st, slot)) return 0;
  ok = MtkCamI2cReadReg16(ops, st, prof->i2c_region_idx, prof->i2c_addr7, prof->chip_id_reg, 2u, d);
  if (ok) {
    id = prof->chip_id_le ? (uint16_t)(((uint16_t)d[1] << 8) | d[0])
                          : (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
    st->slot_chip_id[slot] = id;
    st->slot_present[slot] = (id == prof->chip_id_expect) ? 1u : 0u;
  }
  if (!was_powered) {
    (void)MtkCamPowerOffSlot(ops, st, slot);
  }
  if (out_chip_id) *out_chip_id = id;
  return (ok && id == prof->chip_id_expect) ? 1 : 0;
}

/* ==================== MIPI CSI-2 4-Lane D-PHY + SENINF (libcam.halsensor.so) ==================== */

static void PhyAPowerOn(const MTK_CAM_OPS *ops, uint32_t phya_off, int on) {
  /* Exact SeninfDrvImp::hal_csirx_phyA_power_on (6ca14..6caf8) */
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x20u, 0x003F0000u, 0u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x00u, 0x00000003u, 0u);
  DelayUs(ops, 200u);
  if (on) {
    U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x00u, 0x00000001u, 0x00000001u);
    DelayUs(ops, 30u);
    U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x00u, 0x00000002u, 0x00000002u);
    DelayUs(ops, 5u);
    U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x20u, 0x003F0000u, 0x003F0000u);
    DelayUs(ops, 5u);
  }
}

static void PhyAInitOne(const MTK_CAM_OPS *ops, uint32_t phya_off) {
  /* Exact SeninfDrvImp::hal_csirx_phyA_init (6ec7c..6ee44) */
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x04u, 0x00070F77u, 0x00020844u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x08u, 0x77031F1Fu, 0x44001010u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x0Cu, 0x00001F1Fu, 0x00001010u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x10u, 0x00001F1Fu, 0x00001010u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x14u, 0x0000FF7Fu, 0x00000077u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x24u, 0xFFFF0000u, 0x30030000u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0xF0u, 0x00030000u, 0x00020000u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x00u, 0x00600000u, 0x00000000u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x18u, 0x3F3F3F3Fu, 0x00090909u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_off + 0x1Cu, 0x3F3F3F3Fu, 0x00090909u);
}

static void ConfigureCsi4LaneDphy(const MTK_CAM_OPS *ops, uint32_t csi_port,
                                  uint32_t seninf_idx, uint32_t seninf_mux,
                                  uint32_t data_rate_mbps, uint32_t dt) {
  uint32_t phya_a = (csi_port == 0u) ? MTK_MIPI_CSI0_PHYA_A : MTK_MIPI_CSI1_PHYA_A;
  uint32_t phya_b = (csi_port == 0u) ? MTK_MIPI_CSI0_PHYA_B : MTK_MIPI_CSI1_PHYA_B;
  uint32_t dphy   = (csi_port == 0u) ? MTK_MIPI_CSI0_DPHY   : MTK_MIPI_CSI1_DPHY;
  uint32_t sen_ctl  = MTK_SENINF_CTRL_OFF(seninf_idx);
  uint32_t sen_csi2 = MTK_SENINF_CSI2_OFF(seninf_idx);
  uint32_t sen_mux  = MTK_SENINF_MUX_OFF(seninf_mux);
  uint32_t top_off  = MTK_CAMSYS_SENINF_TOP + ((csi_port == 0u) ? 0x60u : 0x64u);
  uint32_t low_rate_bit = (data_rate_mbps <= 800u) ? 0x20000000u : 0u;
  uint32_t i;

  /* 1. PhyA init (both A and B for 4-lane D-PHY) */
  PhyAInitOne(ops, phya_a);
  PhyAInitOne(ops, phya_b);

  /* 2. D-PHY timing init (MT6789 SeninfDrvImp_platform::hal_csirx_dphy_init: HS_SETTLE=0x20, CLK=0x17, TRAIL=0x02) */
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, dphy + 0x10u, 0x00FF0000u, 0u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, dphy + 0x14u, 0x00FF0000u, 0u);
  for (i = 0u; i < 4u; ++i) {
    U32(ops, MTK_CAM_REG_MIPI_RX_ANA, dphy + 0x20u + i * 4u, 0x20FFFFFFu, 0x00201702u | low_rate_bit);
  }

  /* 3. PhyA 4-lane D-PHY mode setting (hal_csirx_phyA_setting 6f2b4..6f468) */
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_a + 0x00u, 0x00107700u, 0x00004700u); /* Clock lane on A */
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_b + 0x00u, 0x00107700u, 0x00000700u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_a + 0x14u, 0x0000FF7Fu, 0x00000054u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, phya_b + 0x14u, 0x0000FF7Fu, 0x00000054u);
  PhyAPowerOn(ops, phya_a, 1);
  PhyAPowerOn(ops, phya_b, 1);

  /* 4. D-PHY 4-lane mapping & enable (preserve bit 31 = 0x80403102 verified live on CSI1) */
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, dphy + 0x04u, 0x80777707u, 0x80403102u);
  U32(ops, MTK_CAM_REG_MIPI_RX_ANA, dphy + 0x00u, 0x00000F03u, 0x00000F01u);

  /* 5. SENINF_TOP + SENINF_N + SENINF_CSI2 (hal_csirx_seninf_*_setting)
   *    Explicitly clear TM_EN (sen_ctl+0x20) & TG_TM_EN so SENINF_1 never stays in test-model mode! */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_TG_OFF(0u) + 0x08u, 1u, 0u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_ctl + 0x20u, 1u, 0u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, top_off, 0x00000303u, 0x00000001u); /* D-PHY enabled, 4-lane */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_ctl + 0x10u, 1u, 1u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_ctl + 0x00u, 1u, 1u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_csi2 + 0xE0u, 0x00020000u, 0x00020000u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_csi2 + 0x10u, 0x00000100u, 0x00000100u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_csi2 + 0x04u, 0x00000001u, 0x00000000u); /* D-PHY */
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_csi2 + 0x00u, 0x0000000Fu);             /* 4 data lanes */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_csi2 + 0x08u, 0x000007FFu, 0x00000000u);

  /* 6. SENINF_TOP_MUX (route SENINF_N -> SENINF_MUX_M) + SENINF_MUX (src=8 CSI2, 1-pix) */
  {
    /* SENINF_TOP + 0x10 (MUX0..3) / +0x14 (MUX4..7): 4-bit field at (mux%4)*8 */
    uint32_t top_mux_reg = MTK_CAMSYS_SENINF_TOP + 0x10u + (seninf_mux / 4u) * 4u;
    uint32_t sh = (seninf_mux % 4u) * 8u;
    U32(ops, MTK_CAM_REG_CAMSYS_MAIN, top_mux_reg, 0xFu << sh, (seninf_idx & 0xFu) << sh);
  }
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_mux + 0x04u, 0x0000030Fu, 0x00000008u); /* src=8 CSI2, pix_mode=0 */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_mux + 0x08u, 0x00030000u, 0x00000000u); /* H/V pol 0 */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_mux + 0x00u, 0x00000006u, 0x00000006u); /* reset pulse */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_mux + 0x00u, 0x00000007u, 0x00000001u); /* MUX enable */

  /* 7. SENINF_CAM_MUX (0x1A004400): route seninf_mux to CAMSV cam_mux channels 3..10 */
  {
    uint32_t cm;
    uint32_t cm_base = MTK_CAMSYS_SENINF_CAM_MUX;
    for (cm = 3u; cm <= 10u; ++cm) {
      uint32_t ctrl_reg = cm_base + (cm / 4u) * 4u;
      uint32_t sh = (cm % 4u) * 8u;
      U32(ops, MTK_CAM_REG_CAMSYS_MAIN, ctrl_reg, 0xFu << sh, (seninf_mux & 0xFu) << sh);
      /* VC=0, DT=dt (0x2B RAW10), VC_EN=1, DT_EN=1 */
      W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_OPT(cm),
          ((dt & 0x3Fu) << 16) | (0u << 8) | 0x03u);
      /* Enable CHK size monitor (bit 0) */
      U32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_CHK_CTL(cm), 0x01u, 0x01u);
    }
    U32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_EN, 0x07F8u, 0x07F8u); /* Enable cm 3..10 */
    W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_IRQ_STATUS, 0xFFFFFFFFu);
  }
}

/* ==================== CAMSV2/3 RAW10 Direct Physical DMA (libimageio_plat_drv.so) ==================== */

static void ConfigureCamSvDma(const MTK_CAM_OPS *ops, uint32_t camsv_idx,
                              uint32_t dma_phys_addr, uint32_t width, uint32_t height,
                              uint32_t stride_bytes, uint32_t packed10) {
  uint32_t b = camsv_idx * MTK_CAMSV_STRIDE;

  /* 1. SW Reset CAMSV (CAMSV_TOP_CTRL::_config ff254..ff2c0) */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_VF_CON, 0u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MODULE_EN, 0u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SW_CTL, 0x00000001u);
  DelayUs(ops, 50u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SW_CTL, 0x00000004u);
  DelayUs(ops, 50u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SW_CTL, 0x00000000u);
  DelayUs(ops, 20u);

  /* 2. Module clocks & format (verbatim from CAMSV_TOP_CTRL::_config in libimageio_plat_drv.so):
   *    FMT_SEL=1 (RAW10), PAK[4:0]=0x09 (RAW10 packed, 0x08=RAW8, 0x0A=RAW12), 0x2D0[20:16]=0x0E */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_CLK_EN, 0x00008005u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_FMT_SEL, 0x00000001u); /* RAW10 */
  U32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_PAK, 0x0000001Fu, packed10 ? 0x00000009u : 0x00000000u);
  U32(ops, MTK_CAM_REG_CAMSV, b + 0x02D0u, 0x001F0000u, 0x000E0000u);
  U32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_DB_SUB_SEL, 0x80u, 0u);
  U32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MISC, 0x01u, 0u);
  U32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SPARE_7B0, 0x80000000u, 0u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SPARE_7C4, 0xFFFFFFFFu);
  /* Exact CAMSV_TOP_CTRL::_config (100110): 0x61000000 ONLY; bit 31 (0x80000000) is UFO compressed mode! */
  U32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_SPFUN, 0xE1000000u, 0x61000000u);

  /* 3. TG Grab Window & Mode (true 1-pixel mode: bit 1 DBL_DATA_BUS=0, bit 13 DBL_DATA_BUS1=0) */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_PATH_CFG, 0x00000000u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_SEN_GRAB_PXL, ((width & 0xFFFFu) << 16));
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_SEN_GRAB_LIN, ((height & 0xFFFFu) << 16));
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_SEN_MODE, 0x00010001u); /* TIME_STP | CMOS_EN (1-pix) */

  /* 4. IMGO DMA Base, XSIZE/YSIZE/STRIDE & exact per-CAMSV FIFO thresholds (DMAO_CAMSV_B::_config)
   *    BusSizeCal() table @ 0x46a80: RAW 1-pix -> BUS_SIZE=1 (0x08010000, NOT 4-pix 0x080F0000!) */
  {
    uint32_t active_xbytes = packed10 ? (((width + 3u) / 4u) * 5u) : (width * 2u);
    if (active_xbytes == 0u || active_xbytes > stride_bytes) active_xbytes = stride_bytes;
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_BASE_ADDR, dma_phys_addr);
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_OFST_ADDR, 0u);
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_XSIZE, active_xbytes - 1u);
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_YSIZE, height - 1u);
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_STRIDE, (stride_bytes & 0xFFFFu) | 0x08010000u);
    /* Exact DMAO_CAMSV_B::_config (10197c..1019cc) for CAMSV2..7 (0x1A092000+, 128-word FIFO!).
     * 0x80000500/0x80000300 are ONLY for CAMSV0/CAMSV1 (512/320-word FIFOs). */
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_CON,  0x80000080u);
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_CON2, 0x00400030u);
    W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_CON3, 0x00200010u);
  }
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_CROP, 0u);

  /* 5. FBC & Interrupt Enable (verbatim 0x00031871 from CAMSV_TOP_CTRL::_config); FH_EN=0 */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_FBC_IMGO_CTL1, 0x00008C00u); /* FBC_EN | DB_EN | LOCK_EN */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_FH_EN, 0x00000000u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_INT_EN, 0x00031871u);
  (void)R32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_INT_STATUS); /* Clear stale status */

  /* 6. Enable TG + PAK + IMGO & latch double buffer (DB_EN 0 -> 1) */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MODULE_EN, 0x10000015u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MODULE_EN, 0x50000015u);

  /* 7. Enable ViewFinder (VFDATA_EN = 1); frame buffers are enqueued per capture via FBC_INC */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_VF_CON, 0x00000001u);
}

int MtkCamStartTestPattern(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t camsv_idx,
                           uint32_t dma_phys_addr, uint32_t width, uint32_t height,
                           uint32_t dma_stride_bytes) {
  uint32_t cm;
  uint32_t sen_ctl = MTK_SENINF_CTRL_OFF(0u);
  uint32_t sen_tg  = MTK_SENINF_TG_OFF(0u);
  uint32_t sen_mux = MTK_SENINF_MUX_OFF(0u);
  uint32_t cm_base = MTK_CAMSYS_SENINF_CAM_MUX;
  if (!ops || !st || camsv_idx > 1u || dma_phys_addr == 0u) return 0;

  /* Exact SeninfDrvImp::setTestModel (6e1c0..6e440) on SENINF1_TG (color bars) */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_mux + 0x04u, 0x0000030Fu, 0x00000001u); /* src=1 TestModel, 1-pix */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_mux + 0x00u, 0x00000007u, 0x00000001u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_ctl + 0x20u, 0x00000001u, 0x00000001u); /* TM_EN */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_ctl + 0x00u, 0x00000001u, 0x00000001u);

  /* Program SENINF_TG test pattern size (width x height) + color bar pattern (0xC0, verbatim setTestModel) */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_tg + 0x08u, 0x000001F0u, 0x000000C0u); /* Color bar */
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_tg + 0x0Cu, ((height & 0xFFFFu) << 16) | (width & 0xFFFFu));
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_tg + 0x10u, 0x000000FFu, 0x00000007u); /* TM_CLK */
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_tg + 0x18u, 0x00640064u);              /* TM_DUMMY */
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, sen_tg + 0x08u, 0x00000001u, 0x00000001u); /* TG_TM_EN */

  /* Route MUX_0 to all CAM_MUX 0..12 (matching setTestModel) */
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_CTRL_0, 0u);
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_CTRL_1, 0u);
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_CTRL_2, 0u);
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_CTRL_3, 0u);
  for (cm = 0u; cm <= 12u; ++cm) {
    W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_OPT(cm), 0x00000000u); /* Bypass VC/DT for TM */
    U32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_CHK_CTL(cm), 0x01u, 0x01u);
  }
  W32(ops, MTK_CAM_REG_CAMSYS_MAIN, cm_base + MTK_CAM_MUX_EN, 0x00001FFFu);

  ConfigureCamSvDma(ops, camsv_idx, dma_phys_addr, width, height, dma_stride_bytes, 1u);
  return 1;
}

int MtkCamStartSensorStream(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot,
                            uint32_t dma_phys_addr, uint32_t dma_stride_bytes,
                            uint32_t *out_width, uint32_t *out_height) {
  const CAM_SENSOR_PROFILE *prof;
  uint16_t chip_id = 0u;
  if (!ops || !st || slot >= CAM_SENSOR_SLOT_COUNT || dma_phys_addr == 0u) return 0;
  prof = &gCameraSensorProfiles[slot];

  /* 1. Power ON sensor & verify live Chip ID over I2C */
  if (!MtkCamPowerOnSlot(ops, st, slot)) return 0;
  if (!MtkCamProbeSlot(ops, st, slot, &chip_id)) {
    (void)MtkCamPowerOffSlot(ops, st, slot);
    return 0;
  }

  /* 2. Program MIPI CSI-2 4-Lane D-PHY + SENINF + CAM_MUX BEFORE sensor stream-on */
  ConfigureCsi4LaneDphy(ops, prof->csi_port, prof->seninf_idx, prof->seninf_mux_idx,
                        prof->mipi_data_rate_mbps, MTK_CSI2_DT_RAW10);

  /* 3. Program CAMSV2/3 RAW10 DMA BEFORE sensor stream-on */
  ConfigureCamSvDma(ops, prof->camsv_idx, dma_phys_addr, prof->preview_width,
                    prof->preview_height, dma_stride_bytes, 1u);

  /* 4. Load verbatim stock sensor init + preview tables (ends with sensor STREAM ON!) */
  if (slot == CAM_SENSOR_SLOT_REAR) {
    if (!MtkCamI2cWriteTable(ops, st, prof->i2c_region_idx, prof->i2c_addr7,
                             gHi1333InitNormal, GHI1333INITNORMAL_COUNT)) {
      (void)MtkCamPowerOffSlot(ops, st, slot);
      return 0;
    }
    if (!MtkCamI2cWriteTable(ops, st, prof->i2c_region_idx, prof->i2c_addr7,
                             gHi1333Preview2104x1560, GHI1333PREVIEW2104X1560_COUNT)) {
      (void)MtkCamPowerOffSlot(ops, st, slot);
      return 0;
    }
    /* HI1333 defaults to 1.0x gain (0x0076=0x0000), which looks pitch black indoors;
     * start at 6.0x analog gain (0x0077=0x50) + full 30fps exposure (3344 lines). */
    (void)MtkCamSetSensorExposureGain(ops, st, slot, 3344u, 96u);
  } else {
    if (!MtkCamI2cWriteTable(ops, st, prof->i2c_region_idx, prof->i2c_addr7,
                             gS5k4hayxInit, GS5K4HAYXINIT_COUNT)) {
      (void)MtkCamPowerOffSlot(ops, st, slot);
      return 0;
    }
    if (!MtkCamI2cWriteTable(ops, st, prof->i2c_region_idx, prof->i2c_addr7,
                             gS5k4hayxPreview3264x2448, GS5K4HAYXPREVIEW3264X2448_COUNT)) {
      (void)MtkCamPowerOffSlot(ops, st, slot);
      return 0;
    }
  }

  st->slot_streaming[slot] = 1u;
  if (out_width)  *out_width  = prof->preview_width;
  if (out_height) *out_height = prof->preview_height;
  return 1;
}

int MtkCamSetSensorExposureGain(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot,
                                uint16_t shutter_lines, uint16_t gain_x16) {
  const CAM_SENSOR_PROFILE *prof;
  if (!ops || !st || slot >= CAM_SENSOR_SLOT_COUNT) return 0;
  prof = &gCameraSensorProfiles[slot];
  if (gain_x16 < 16u) gain_x16 = 16u;
  if (gain_x16 > 240u) gain_x16 = 240u;

  if (slot == CAM_SENSOR_SLOT_REAR) {
    /* Verbatim HI1333 stock imgsensor_isp6s.ko (feature_control 1bdf8, 1c764, 1c790):
     *   0x0073 (8-bit) = 0, 0x0074 (16-bit BE) = shutter [16..3344]
     *   0x0077 (8-bit) = analog_gain_reg = gain_x16 - 16 (0x00=1x .. 0xE0=15x) */
    uint16_t reg_gain = (uint16_t)(gain_x16 - 16u);
    CAM_SENSOR_REG_OP ops_hi[3];
    if (shutter_lines < 16u) shutter_lines = 16u;
    if (shutter_lines > 3344u) shutter_lines = 3344u;
    ops_hi[0].reg = 0x0073u; ops_hi[0].val = 0x0000u;       ops_hi[0].len = 3u;
    ops_hi[1].reg = 0x0074u; ops_hi[1].val = shutter_lines; ops_hi[1].len = 4u;
    ops_hi[2].reg = 0x0077u; ops_hi[2].val = reg_gain;      ops_hi[2].len = 3u;
    return MtkCamI2cWriteTable(ops, st, prof->i2c_region_idx, prof->i2c_addr7, ops_hi, 3u);
  } else {
    /* Verbatim S5K4HAYX stock imgsensor_isp6s.ko (feature_control 1e578..1e5c8):
     *   0x0202/0x0203 (8-bit) = shutter [16..2520]
     *   0x0204/0x0205 (8-bit) = gain_x32 = gain_x16 * 2 (0x0020=1x .. 0x01E0=15x) */
    uint16_t reg_gain = (uint16_t)(gain_x16 * 2u);
    CAM_SENSOR_REG_OP ops_s5k[4];
    if (shutter_lines < 16u) shutter_lines = 16u;
    if (shutter_lines > 2520u) shutter_lines = 2520u;
    ops_s5k[0].reg = 0x0202u; ops_s5k[0].val = (uint16_t)(shutter_lines >> 8);   ops_s5k[0].len = 3u;
    ops_s5k[1].reg = 0x0203u; ops_s5k[1].val = (uint16_t)(shutter_lines & 0xFFu); ops_s5k[1].len = 3u;
    ops_s5k[2].reg = 0x0204u; ops_s5k[2].val = (uint16_t)(reg_gain >> 8);        ops_s5k[2].len = 3u;
    ops_s5k[3].reg = 0x0205u; ops_s5k[3].val = (uint16_t)(reg_gain & 0xFFu);     ops_s5k[3].len = 3u;
    return MtkCamI2cWriteTable(ops, st, prof->i2c_region_idx, prof->i2c_addr7, ops_s5k, 4u);
  }
}

void MtkCamEnqueueFrame(const MTK_CAM_OPS *ops, uint32_t camsv_idx, uint32_t dma_phys_addr) {
  uint32_t b;
  if (!ops || camsv_idx > 1u || dma_phys_addr == 0u) return;
  b = camsv_idx * MTK_CAMSV_STRIDE;
  /* Update base addr + enqueue 1 frame buffer into FBC */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_IMGO_BASE_ADDR, dma_phys_addr);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_FBC_INC, 0x00000001u);
}

int MtkCamWaitFrameDone(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t camsv_idx,
                        uint32_t timeout_ms) {
  uint32_t b = camsv_idx * MTK_CAMSV_STRIDE;
  uint32_t elapsed_us = 0u;
  uint32_t max_us = timeout_ms * 1000u;
  uint32_t acc_int = 0u;
  uint32_t cm;
  if (!ops || !st || camsv_idx > 1u) return 0;

  /* Wait for CAMSV2 PASS1_DONE / IMGO_DONE (bits 11-12: 0x1800) or SW_PASS1_DONE (bit 16: 0x10000).
   * Check immediately first (zero sleep if ping-pong frame already finished), then yield 1ms per tick. */
  while (elapsed_us <= max_us) {
    uint32_t sta = R32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_INT_STATUS);
    acc_int |= sta;
    if ((sta & 0x00011800u) != 0u) {
      st->frames_captured++;
      st->last_int_status = acc_int;
      st->last_tg_frmsize = R32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_FRMSIZE_ST);
      st->last_camsv_ctl  = R32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MODULE_EN);
      for (cm = 3u; cm <= 10u; ++cm) {
        uint32_t v = R32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_SENINF_CAM_MUX + MTK_CAM_MUX_CHK_RES(cm));
        if (v != 0u) {
          st->last_cam_mux_chk = v;
          st->camsv_cam_mux_id[camsv_idx] = cm;
          break;
        }
      }
      return 1;
    }
    DelayUs(ops, 1000u);
    elapsed_us += 1000u;
  }

  /* Capture diagnostic registers on timeout */
  st->frames_timeout++;
  st->last_int_status = acc_int;
  st->last_tg_frmsize = R32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_FRMSIZE_ST);
  st->last_camsv_ctl  = R32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MODULE_EN);
  st->last_cam_mux_chk = 0u;
  for (cm = 3u; cm <= 10u; ++cm) {
    uint32_t v = R32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_CAMSYS_SENINF_CAM_MUX + MTK_CAM_MUX_CHK_RES(cm));
    if (v != 0u) {
      st->last_cam_mux_chk = v;
      st->camsv_cam_mux_id[camsv_idx] = cm;
      break;
    }
  }
  if (st->last_cam_mux_chk == 0u) {
    uint32_t irq0 = R32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_CSI2_OFF(0u) + 0x18u) & 0xFFFFu;
    uint32_t irq2 = R32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_CSI2_OFF(2u) + 0x18u) & 0xFFFFu;
    st->last_cam_mux_chk = irq0 | (irq2 << 16);
  }
  return 0;
}

int MtkCamCaptureSingleFrame(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t camsv_idx,
                             uint32_t dma_phys_addr, uint32_t timeout_ms) {
  if (!ops || !st || camsv_idx > 1u || dma_phys_addr == 0u) return 0;
  MtkCamEnqueueFrame(ops, camsv_idx, dma_phys_addr);
  return MtkCamWaitFrameDone(ops, st, camsv_idx, timeout_ms);
}

void MtkCamStopStream(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot) {
  const CAM_SENSOR_PROFILE *prof;
  uint32_t b;
  if (!ops || !st || slot >= CAM_SENSOR_SLOT_COUNT) return;
  prof = &gCameraSensorProfiles[slot];
  b = prof->camsv_idx * MTK_CAMSV_STRIDE;

  /* Stop CAMSV VF + DMA + SW_RST + SENINF_TG/CTRL test model */
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_TG_VF_CON, 0u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_MODULE_EN, 0u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_FBC_IMGO_CTL1, 0u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SW_CTL, 0x00000001u);
  DelayUs(ops, 50u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SW_CTL, 0x00000004u);
  DelayUs(ops, 50u);
  W32(ops, MTK_CAM_REG_CAMSV, b + MTK_CAMSV_SW_CTL, 0x00000000u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_TG_OFF(0u) + 0x08u, 1u, 0u);
  U32(ops, MTK_CAM_REG_CAMSYS_MAIN, MTK_SENINF_CTRL_OFF(0u) + 0x20u, 1u, 0u);

  /* Power down PhyA */
  if (prof->csi_port == 0u) {
    PhyAPowerOn(ops, MTK_MIPI_CSI0_PHYA_A, 0);
    PhyAPowerOn(ops, MTK_MIPI_CSI0_PHYA_B, 0);
  } else {
    PhyAPowerOn(ops, MTK_MIPI_CSI1_PHYA_A, 0);
    PhyAPowerOn(ops, MTK_MIPI_CSI1_PHYA_B, 0);
  }

  (void)MtkCamPowerOffSlot(ops, st, slot);
}
