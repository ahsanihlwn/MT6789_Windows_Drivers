/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MT6789 (MT6789) USB Host & Mass Storage (BOT/SCSI) Core Library.
 * Compiles cleanly in host GCC C99 (ASan/UBSan), ARM64 UEFI freestanding, and
 * Windows 11 ARM64 KMDF 1.33 + UCX 1.6 kernel mode.
 */
#ifndef MTK_MUSB20_HOST_CORE_H_
#define MTK_MUSB20_HOST_CORE_H_

#include <stdint.h>
#include <stddef.h>
#include "MtkUsbHostRegs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum _MTK_MUSB20_MMIO_BANK {
  MTK_MUSB20_BANK_MUSB = 0,
  MTK_MUSB20_BANK_TPHY = 1
} MTK_MUSB20_MMIO_BANK;

typedef enum _MTK_MUSB20_PORT_SPEED {
  MTK_MUSB20_SPD_UNKNOWN = 0,
  MTK_MUSB20_SPD_LOW     = 1,
  MTK_MUSB20_SPD_FULL    = 2,
  MTK_MUSB20_SPD_HIGH    = 3
} MTK_MUSB20_PORT_SPEED;

typedef enum _MTK_MUSB20_XFER_STATUS {
  MTK_MUSB20_OK          = 0,
  MTK_MUSB20_ERR_PARAM   = -1,
  MTK_MUSB20_ERR_STATE   = -2,
  MTK_MUSB20_ERR_TIMEOUT = -3,
  MTK_MUSB20_ERR_STALL   = -4,
  MTK_MUSB20_ERR_IO      = -5,
  MTK_MUSB20_ERR_DETACH  = -6,
  MTK_MUSB20_ERR_CSW     = -7
} MTK_MUSB20_XFER_STATUS;

typedef enum _MTK_MUSB20_OTG_DENY_REASON {
  MTK_MUSB20_OTG_ALLOW            = 0,
  MTK_MUSB20_OTG_DENY_LOW_SOC     = 1,
  MTK_MUSB20_OTG_DENY_LOW_VBAT    = 2,
  MTK_MUSB20_OTG_DENY_EXT_VBUS    = 3,
  MTK_MUSB20_OTG_DENY_JEITA_FAULT = 4,
  MTK_MUSB20_OTG_DENY_CHG_FAULT   = 5,
  MTK_MUSB20_OTG_DENY_QUARANTINED = 6
} MTK_MUSB20_OTG_DENY_REASON;

typedef struct _MTK_MUSB20_HOST_OPS {
  void *ctx;
  uint8_t  (*read8)(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off);
  uint16_t (*read16)(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off);
  uint32_t (*read32)(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off);
  void     (*write8)(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint8_t val);
  void     (*write16)(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint16_t val);
  void     (*write32)(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint32_t val);
  void     (*delay_us)(void *ctx, uint32_t us);
} MTK_MUSB20_HOST_OPS;

typedef struct _MTK_MUSB20_OTG_SAFETY_INPUT {
  uint32_t soc_pct;
  uint32_t vbat_mv;
  uint8_t  ext_vbus_present; /* 1 if VBUS_GD == 1 while OTG is OFF */
  uint8_t  jeita_fault;      /* 1 if COLD or HOT */
  uint8_t  charger_fault;
  uint8_t  charger_quarantined;
} MTK_MUSB20_OTG_SAFETY_INPUT;

typedef struct _MTK_MUSB20_PROBE_INFO {
  uint16_t musb_hwvers;
  uint8_t  musb_power;
  uint8_t  musb_devctl;
  uint8_t  musb_intrusb;
  uint8_t  musb_intrusbe;
  uint16_t musb_intrtxe;
  uint16_t musb_intrrxe;
  uint32_t musb_l1intm;
  uint32_t tphy_dtm0;
  uint32_t tphy_dtm1;
} MTK_MUSB20_PROBE_INFO;

#pragma pack(push, 1)
typedef struct _MTK_MUSB20_SETUP_PKT {
  uint8_t  bmRequestType;
  uint8_t  bRequest;
  uint16_t wValue;
  uint16_t wIndex;
  uint16_t wLength;
} MTK_MUSB20_SETUP_PKT;

typedef struct _MTK_MUSB20_DEVICE_DESC {
  uint8_t  bLength;
  uint8_t  bDescriptorType;
  uint16_t bcdUSB;
  uint8_t  bDeviceClass;
  uint8_t  bDeviceSubClass;
  uint8_t  bDeviceProtocol;
  uint8_t  bMaxPacketSize0;
  uint16_t idVendor;
  uint16_t idProduct;
  uint16_t bcdDevice;
  uint8_t  iManufacturer;
  uint8_t  iProduct;
  uint8_t  iSerialNumber;
  uint8_t  bNumConfigurations;
} MTK_MUSB20_DEVICE_DESC;
#pragma pack(pop)

typedef struct _MTK_MUSB20_MSC_INFO {
  uint8_t  dev_addr;
  uint8_t  iface_num;
  uint8_t  bulk_in_ep;
  uint8_t  bulk_out_ep;
  uint16_t bulk_in_mps;
  uint16_t bulk_out_mps;
  uint8_t  max_lun;
  uint8_t  ready;
  uint32_t block_count;
  uint32_t block_size;
  char     vendor[9];
  char     product[17];
  char     revision[5];
} MTK_MUSB20_MSC_INFO;

typedef struct _MTK_MUSB20_EVT_ENTRY {
  uint8_t  intrusb;
  uint8_t  devctl;
  uint8_t  power;
  uint8_t  flags; /* bit0=prev_conn, bit1=new_conn */
} MTK_MUSB20_EVT_ENTRY;

#define MTK_MUSB20_EVT_RING_LEN 16u

typedef struct _MTK_MUSB20_HOST_STATE {
  uint8_t  host_active;
  uint8_t  phy_switched;
  uint8_t  port_connected;
  uint8_t  port_enabled;
  uint8_t  port_reset_done;
  uint8_t  port_speed;       /* MTK_MUSB20_PORT_SPEED */
  uint8_t  connect_change;
  uint8_t  enable_change;
  uint8_t  reset_change;
  uint8_t  vbus_error;
  uint8_t  ep1_tx_toggle;
  uint8_t  ep1_rx_toggle;
  uint32_t phy_saved_acr0;
  uint32_t phy_saved_acr1;
  uint32_t phy_saved_acr5;
  uint32_t phy_saved_acr6;
  uint32_t phy_saved_acr4;
  uint32_t phy_saved_dtm0;
  uint32_t phy_saved_dtm1;
  uint32_t csw_tag_seq;
  uint32_t ctrl_xfer_count;
  uint32_t bulk_tx_bytes;
  uint32_t bulk_rx_bytes;
  uint32_t error_count;
  uint32_t last_error;
  uint32_t evt_count;
  MTK_MUSB20_EVT_ENTRY evt_ring[MTK_MUSB20_EVT_RING_LEN];
} MTK_MUSB20_HOST_STATE;

/* ==================== Core API ==================== */

void MtkMusb20HostStateInit(MTK_MUSB20_HOST_STATE *st);

/* 1. Electrical OTG 5V safety policy (pure function, shared by Mtk6366Battery & MtkMusb20Host) */
MTK_MUSB20_OTG_DENY_REASON MtkMusb20OtgEvaluateSafety(const MTK_MUSB20_OTG_SAFETY_INPUT *in);

/* 2. Read-only MUSB + T-PHY snapshot (ZERO register writes!) */
int MtkMusb20HostProbeReadOnly(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_PROBE_INFO *out);

/* 3. Host lifecycle (exact stock MT6789 MUSB + T-PHY ordering) */
int MtkMusb20HostStart(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st);
int MtkMusb20HostStop(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st);
int MtkMusb20HostPollEvents(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st);
int MtkMusb20HostPortReset(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st);
int MtkMusb20HostRecoverSession(const MTK_MUSB20_HOST_OPS *ops, MTK_MUSB20_HOST_STATE *st);

typedef enum _MTK_MUSB20_INT_POLL_RESULT {
  MTK_MUSB20_INT_WAIT  = 0,
  MTK_MUSB20_INT_DATA  = 1,
  MTK_MUSB20_INT_STALL = 2,
  MTK_MUSB20_INT_ERROR = 3
} MTK_MUSB20_INT_POLL_RESULT;

/* 4. Standard USB 2.0 PIO transfer engines (EP0 Control, EP1 Bulk/Int-OUT, EP2..7 Async Int-IN) */
MTK_MUSB20_XFER_STATUS MtkMusb20HostControlTransferEx(const MTK_MUSB20_HOST_OPS *ops,
                                                MTK_MUSB20_HOST_STATE *st,
                                                uint8_t dev_addr,
                                                uint16_t hub_route,
                                                uint8_t dev_speed,
                                                uint8_t ep0_mps,
                                                const MTK_MUSB20_SETUP_PKT *setup,
                                                uint8_t *data,
                                                uint32_t data_len,
                                                uint32_t *out_actual);

MTK_MUSB20_XFER_STATUS MtkMusb20HostControlTransfer(const MTK_MUSB20_HOST_OPS *ops,
                                              MTK_MUSB20_HOST_STATE *st,
                                              uint8_t dev_addr,
                                              uint8_t dev_speed,
                                              uint8_t ep0_mps,
                                              const MTK_MUSB20_SETUP_PKT *setup,
                                              uint8_t *data,
                                              uint32_t data_len,
                                              uint32_t *out_actual);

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
                                             uint32_t *out_actual);

MTK_MUSB20_XFER_STATUS MtkMusb20HostBulkTransfer(const MTK_MUSB20_HOST_OPS *ops,
                                           MTK_MUSB20_HOST_STATE *st,
                                           uint8_t dev_addr,
                                           uint8_t dev_speed,
                                           uint8_t target_ep,
                                           int is_in,
                                           uint16_t max_packet,
                                           uint8_t *buf,
                                           uint32_t len,
                                           uint32_t *out_actual);

/* Non-blocking hardware Interrupt IN slots (EP2..EP7) for HID keyboard/mouse/hub */
int MtkMusb20HostIntInStart(const MTK_MUSB20_HOST_OPS *ops,
                         MTK_MUSB20_HOST_STATE *st,
                         uint8_t host_ep,
                         uint8_t dev_addr,
                         uint16_t hub_route,
                         uint8_t dev_speed,
                         uint8_t target_ep,
                         uint8_t interval,
                         uint16_t max_packet,
                         uint8_t toggle);

int MtkMusb20HostIntInReArm(const MTK_MUSB20_HOST_OPS *ops,
                         MTK_MUSB20_HOST_STATE *st,
                         uint8_t host_ep,
                         uint8_t toggle);

MTK_MUSB20_INT_POLL_RESULT MtkMusb20HostIntInPoll(const MTK_MUSB20_HOST_OPS *ops,
                                            MTK_MUSB20_HOST_STATE *st,
                                            uint8_t host_ep,
                                            uint8_t *buf,
                                            uint16_t cap,
                                            uint16_t *out_actual);

void MtkMusb20HostIntInAbort(const MTK_MUSB20_HOST_OPS *ops, uint8_t host_ep);

/* 5. Configuration descriptor parser & Mass Storage BOT/SCSI helpers */
int MtkMusb20ParseMscConfigDesc(const uint8_t *cfg, uint32_t cfg_len, MTK_MUSB20_MSC_INFO *out_msc);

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
                                         uint8_t *out_csw_status);

MTK_MUSB20_XFER_STATUS MtkMusb20MscEnumerateAndProbe(const MTK_MUSB20_HOST_OPS *ops,
                                               MTK_MUSB20_HOST_STATE *st,
                                               MTK_MUSB20_DEVICE_DESC *out_dev,
                                               MTK_MUSB20_MSC_INFO *out_msc,
                                               uint8_t *out_lba0,
                                               uint32_t lba0_cap);

MTK_MUSB20_XFER_STATUS MtkMusb20MscReadBlocks(const MTK_MUSB20_HOST_OPS *ops,
                                        MTK_MUSB20_HOST_STATE *st,
                                        const MTK_MUSB20_MSC_INFO *msc,
                                        uint32_t start_lba,
                                        uint16_t num_blocks,
                                        uint8_t *out_buf,
                                        uint32_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* MTK_MUSB20_HOST_CORE_H_ */
