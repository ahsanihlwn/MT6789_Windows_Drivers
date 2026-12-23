/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 ISP 6s Camera Subsystem Core (I2C, D-PHY, SENINF, CAMSV DMA, Bayer Demosaic).
 */
#ifndef MTK_CAM_CORE_H_
#define MTK_CAM_CORE_H_

#include <stdint.h>
#include "MtkCamRegs.h"
#include "CameraSensorProfiles.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  void *ctx;
  uint32_t (*mmio_read32)(void *ctx, uint32_t bank, uint32_t off);
  void     (*mmio_write32)(void *ctx, uint32_t bank, uint32_t off, uint32_t val);
  uint16_t (*mmio_read16)(void *ctx, uint32_t bank, uint32_t off);
  void     (*mmio_write16)(void *ctx, uint32_t bank, uint32_t off, uint16_t val);
  uint8_t  (*mmio_read8)(void *ctx, uint32_t bank, uint32_t off);
  void     (*mmio_write8)(void *ctx, uint32_t bank, uint32_t off, uint8_t val);
  void     (*delay_us)(void *ctx, uint32_t us);
  int      (*gpio_set_output)(void *ctx, uint32_t pin, uint32_t high);
  int      (*gpio_set_mode)(void *ctx, uint32_t pin, uint32_t mode);
  int      (*query_cam_pwr)(void *ctx, uint32_t ensure_on, uint32_t *pwr_sta, uint32_t *cam_con);
} MTK_CAM_OPS;

typedef struct {
  uint32_t rail_refcount;
  uint32_t slot_powered[CAM_SENSOR_SLOT_COUNT];
  uint32_t slot_streaming[CAM_SENSOR_SLOT_COUNT];
  uint16_t slot_chip_id[CAM_SENSOR_SLOT_COUNT];
  uint32_t slot_present[CAM_SENSOR_SLOT_COUNT];
  uint32_t i2c_tx_ok;
  uint32_t i2c_tx_err;
  uint32_t frames_captured;
  uint32_t frames_timeout;
  uint32_t last_int_status;
  uint32_t last_tg_frmsize;
  uint32_t last_camsv_ctl;
  uint32_t last_cam_mux_chk;
  uint32_t last_pwr_status;
  uint32_t last_cam_pwr_con;
  uint32_t camsv_cam_mux_id[2]; /* Resolved cam_mux index for CAMSV2 [0] & CAMSV3 [1] */
} MTK_CAM_STATE;

/* Subsystem init & I2C PIO */
int  MtkCamInitSubsystem(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st);
void MtkCamI2cInitController(const MTK_CAM_OPS *ops, uint32_t i2c_bank);
int  MtkCamI2cReadReg16(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t i2c_bank,
                        uint8_t addr7, uint16_t reg, uint8_t read_len, uint8_t *out_buf);
int  MtkCamI2cWriteOp(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t i2c_bank,
                      uint8_t addr7, const CAM_SENSOR_REG_OP *op);
int  MtkCamI2cWriteTable(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t i2c_bank,
                         uint8_t addr7, const CAM_SENSOR_REG_OP *tbl, uint32_t count);

/* Sensor power & probing (zero fake IDs) */
int  MtkCamPowerOnSlot(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot);
int  MtkCamPowerOffSlot(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot);
int  MtkCamProbeSlot(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot, uint16_t *out_chip_id);

/* CSI-2 D-PHY + SENINF + CAMSV2/3 RAW10 DMA pipeline */
int  MtkCamStartSensorStream(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot,
                             uint32_t dma_phys_addr, uint32_t dma_stride_bytes,
                             uint32_t *out_width, uint32_t *out_height);
int  MtkCamStartTestPattern(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t camsv_idx,
                            uint32_t dma_phys_addr, uint32_t width, uint32_t height,
                            uint32_t dma_stride_bytes);
void MtkCamEnqueueFrame(const MTK_CAM_OPS *ops, uint32_t camsv_idx, uint32_t dma_phys_addr);
int  MtkCamWaitFrameDone(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t camsv_idx,
                         uint32_t timeout_ms);
int  MtkCamCaptureSingleFrame(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t camsv_idx,
                              uint32_t dma_phys_addr, uint32_t timeout_ms);
int  MtkCamSetSensorExposureGain(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot,
                                 uint16_t shutter_lines, uint16_t gain_x16);
void MtkCamStopStream(const MTK_CAM_OPS *ops, MTK_CAM_STATE *st, uint32_t slot);

/* L1-cached row bounce buffer + precomputed X-step LUT (avoids uncached byte-load penalty) */
typedef struct {
  uint8_t  row0[4608];
  uint8_t  row1[4608];
  uint16_t sx_grp[1920];
  uint8_t  sx_sub[1920];
  uint32_t gain_r_q8;
  uint32_t gain_g_q8;
  uint32_t gain_b_q8;
  uint32_t avg_g;
  uint8_t  gains_valid;
} MTK_CAM_DEMOSAIC_SCRATCH;

/* Pure integer Bayer RAW10 (packed MTISP 5B/4px OR unpacked 16-bit) -> NV12 / YUY2 */
void MtkBayerRaw10PackedToNv12Ex(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                                 uint32_t bayer_order, uint32_t packed10,
                                 uint8_t *dst_nv12, uint32_t dst_w, uint32_t dst_h,
                                 MTK_CAM_DEMOSAIC_SCRATCH *scratch, uint32_t *out_avg_g);
void MtkBayerRaw10PackedToYuy2Ex(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                                 uint32_t bayer_order, uint32_t packed10,
                                 uint8_t *dst_yuy2, uint32_t dst_w, uint32_t dst_h,
                                 MTK_CAM_DEMOSAIC_SCRATCH *scratch, uint32_t *out_avg_g);
void MtkBayerRaw10PackedToNv12(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                               uint32_t bayer_order, uint32_t packed10,
                               uint8_t *dst_nv12, uint32_t dst_w, uint32_t dst_h);
void MtkBayerRaw10PackedToYuy2(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                               uint32_t bayer_order, uint32_t packed10,
                               uint8_t *dst_yuy2, uint32_t dst_w, uint32_t dst_h);

#ifdef __cplusplus
}
#endif

#endif /* MTK_CAM_CORE_H_ */
