/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MT6789 (MT6789 Gen97 MD1) Modem Core library.
 * Compiles cleanly in host C99 (ASan/UBSan), ARM64 UEFI freestanding, and
 * Windows 11 ARM64 KMDF / MbbCx 1.0 kernel mode.
 */
#ifndef MTK_GEN97MD_CORE_H_
#define MTK_GEN97MD_CORE_H_

#include <stdint.h>
#include <stddef.h>
#include "MtkModemRegs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ==================== MMIO / SMC / PMIC Hardware Operations ==================== */

typedef enum _MTK_GEN97MD_REGION {
  MTK_GEN97MD_REG_INFRACFG = 0,
  MTK_GEN97MD_REG_GPIO     = 1,
  MTK_GEN97MD_REG_SCPSYS   = 2,
  MTK_GEN97MD_REG_AP_CCIF0 = 3,
  MTK_GEN97MD_REG_MD_CCIF0 = 4,
  MTK_GEN97MD_REG_MD1_CFG  = 5,
  MTK_GEN97MD_REG_MD_RGU   = 6,
  MTK_GEN97MD_REG_DPMAIF_UL= 7,
  MTK_GEN97MD_REG_DPMAIF_AO= 8,
  MTK_GEN97MD_REG_TOPCKGEN = 9
} MTK_GEN97MD_REGION;

typedef struct _MTK_GEN97MD_SMC_RES {
  uint64_t a0;
  uint64_t a1;
  uint64_t a2;
  uint64_t a3;
} MTK_GEN97MD_SMC_RES;

typedef struct _MTK_GEN97MD_OPS {
  void *ctx;
  uint32_t (*mmio_read32)(void *ctx, MTK_GEN97MD_REGION reg, uint32_t off);
  void     (*mmio_write32)(void *ctx, MTK_GEN97MD_REGION reg, uint32_t off, uint32_t val);
  int      (*pmic_read16)(void *ctx, uint16_t reg, uint16_t *out_val);
  int      (*pmic_write16)(void *ctx, uint16_t reg, uint16_t val);
  int      (*smc_call)(void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3, MTK_GEN97MD_SMC_RES *res);
  void     (*delay_us)(void *ctx, uint32_t us);
  int      (*amms_drdi_copy)(void *ctx, uint32_t src_off, uint32_t dst_off, uint32_t len);
} MTK_GEN97MD_OPS;

/* ==================== Packed Wire Structures (Stock MT6789 Format) ==================== */

#pragma pack(push, 1)

typedef struct _MTK_CCCI_TAG_V2 {
  char     tag_name[64];
  uint32_t data_offset;
  uint32_t data_size;
  uint32_t next_tag_offset;
} MTK_CCCI_TAG_V2;

typedef struct _MTK_CCCI_TAG_V1 {
  char     tag_name[16];
  uint32_t data_offset;
  uint32_t data_size;
  uint32_t next_tag_offset;
} MTK_CCCI_TAG_V1;

typedef struct _MTK_LK_SMEM_LAYOUT {
  uint64_t base_addr;
  uint32_t ap_md1_smem_offset;
  uint32_t ap_md1_smem_size;
  uint32_t ap_md3_smem_offset;
  uint32_t ap_md3_smem_size;
  uint32_t md1_md3_smem_offset;
  uint32_t md1_md3_smem_size;
  uint32_t total_smem_size;
} MTK_LK_SMEM_LAYOUT;

/* 40-byte entry inside LK tag "nc_smem_layout" (verified live at 0xBF7F089C) */
typedef struct _MTK_LK_SMEM_REGION {
  uint64_t base_ap_view_phy;
  uint64_t base_ap_view_vir;
  uint32_t id;
  uint32_t offset;
  uint32_t size;
  uint32_t reserved;
  uint32_t flag;
  uint32_t base_md_view_phy;
} MTK_LK_SMEM_REGION;

typedef struct _MTK_GEN97MD_MKIMG_HDR {
  uint32_t magic;
  uint32_t dsize;
  char     name[32];
  uint32_t maddr;
  uint32_t mode;
  uint32_t ext_magic;
  uint32_t hdr_size;
  uint32_t hdr_version;
  uint32_t img_type;
  uint32_t img_list_end;
  uint32_t align_size;
  uint32_t dsize_extend;
  uint32_t maddr_extend;
} MTK_GEN97MD_MKIMG_HDR;

typedef struct _MTK_CCCI_HEADER {
  uint32_t data0;    /* AP/MD generic or buffer addr */
  uint32_t data1;    /* packet byte length including header */
  uint32_t channel;  /* low 16 bits = channel ID, high 16 bits = seq_num */
  uint32_t reserved; /* op/buf_idx/flags */
} MTK_CCCI_HEADER;

typedef struct _MTK_CCCI_RING_META {
  uint32_t rx_read;
  uint32_t rx_write;
  uint32_t rx_length;
  uint32_t tx_read;
  uint32_t tx_write;
  uint32_t tx_length;
} MTK_CCCI_RING_META;

typedef struct _MTK_CCCI_FEATURE_BIT {
  uint8_t val; /* bits[3:0] = support_mask, bits[7:4] = version */
} MTK_CCCI_FEATURE_BIT;

typedef struct _MTK_GEN97MD_QUERY_AP_FEATURE {
  uint32_t head_pattern; /* 0x49434343 */
  MTK_CCCI_FEATURE_BIT feature_set[MTK_CCCI_FEATURE_COUNT];
  uint32_t tail_pattern; /* 0x49434343 */
  uint8_t  reserved[152];
} MTK_GEN97MD_QUERY_AP_FEATURE;

typedef struct _MTK_GEN97MD_AP_QUERY_MD_FEATURE_V21 {
  uint32_t head_pattern; /* 0x43434349 */
  MTK_CCCI_FEATURE_BIT feature_set[MTK_CCCI_FEATURE_COUNT];
  uint32_t share_memory_support;
  uint32_t ap_runtime_data_addr;
  uint32_t ap_runtime_data_size;
  uint32_t md_runtime_data_addr;
  uint32_t md_runtime_data_size;
  uint32_t noncached_mpu_start_addr;
  uint32_t noncached_mpu_total_size;
  uint32_t cached_mpu_start_addr;
  uint32_t cached_mpu_total_size;
  uint32_t reserve_addr[12];
  uint32_t tail_pattern; /* 0x43434349 */
} MTK_GEN97MD_AP_QUERY_MD_FEATURE_V21;

typedef struct _MTK_CCCI_RT_FEATURE_HDR {
  uint8_t  feature_id;
  uint8_t  support_info;
  uint8_t  reserved[2];
  uint32_t data_len;
} MTK_CCCI_RT_FEATURE_HDR;

typedef struct _MTK_CCCI_LV_HDR {
  uint32_t op_id;
  uint32_t para_num;
} MTK_CCCI_LV_HDR;

/* MBIM 1.0 Wire Headers */
typedef struct _MTK_MBIM_MSG_HDR {
  uint32_t message_type;
  uint32_t message_length;
  uint32_t transaction_id;
} MTK_MBIM_MSG_HDR;

typedef struct _MTK_MBIM_FRAG_HDR {
  uint32_t total_fragments;
  uint32_t current_fragment;
} MTK_MBIM_FRAG_HDR;

typedef struct _MTK_MBIM_CMD_MSG {
  MTK_MBIM_MSG_HDR  hdr;
  MTK_MBIM_FRAG_HDR frag;
  uint8_t           device_service_id[16];
  uint32_t          cid;
  uint32_t          command_type; /* 0=Query, 1=Set */
  uint32_t          info_buf_len;
} MTK_MBIM_CMD_MSG;

typedef struct _MTK_MBIM_CMD_DONE {
  MTK_MBIM_MSG_HDR  hdr;
  MTK_MBIM_FRAG_HDR frag;
  uint8_t           device_service_id[16];
  uint32_t          cid;
  uint32_t          status;
  uint32_t          info_buf_len;
} MTK_MBIM_CMD_DONE;

#pragma pack(pop)

/* ==================== High-Level Modem & SIM Runtime State ==================== */

typedef enum _MTK_GEN97MD_FSM_STATE {
  MTK_GEN97MD_STATE_OFF         = 0,
  MTK_GEN97MD_STATE_POWERED     = 1,
  MTK_GEN97MD_STATE_WAIT_HS1    = 2,
  MTK_GEN97MD_STATE_WAIT_HS2    = 3,
  MTK_GEN97MD_STATE_READY       = 4,
  MTK_GEN97MD_STATE_EXCEPTION   = 5
} MTK_GEN97MD_FSM_STATE;

typedef struct _MTK_GEN97MD_PROBE_INFO {
  uint32_t tag_count;
  uint32_t tag_version; /* 1 or 2, 0 if none */
  uint32_t mkimg_magic;
  uint32_t mkimg_dsize;
  char     mkimg_name[33];
  uint32_t scpsys_pwr_status;
  uint32_t scpsys_md1_con;
  uint32_t ifrao_cg1_sta;
  uint32_t ifrao_cg3_sta;
  uint32_t ap_ccif0_rchnum;
  uint32_t ap_ccif0_busy;
  uint32_t md_ccif0_rchnum;
  uint32_t gpio_din0;
  uint8_t  sim1_hotplug_pin; /* GPIO 23 DIN */
  uint8_t  sim2_hotplug_pin; /* GPIO 24 DIN */
  uint16_t vmodem_con0;
  uint16_t vmodem_dbg0;
  uint16_t vsram_con0;
  uint16_t vsram_dbg0;
  uint16_t vsim1_con0;
  uint16_t vsim2_con0;
  uint64_t smc_check_done;
  uint64_t smc_boot_status;
  uint32_t smc_boot_sta0;
  uint32_t smc_boot_sta1;
  uint32_t smc_check_flags[3];
  uint32_t smc_ok;
} MTK_GEN97MD_PROBE_INFO;

typedef struct _MTK_GEN97MD_SIM_INFO {
  uint32_t ready_state;      /* MTK_MBIM_READY_* */
  uint32_t pin_type;         /* 0=none, 2=PIN1, 3=PIN2, 4=PUK1 */
  uint32_t pin_state;        /* 0=unlocked, 1=locked */
  uint32_t pin_attempts;
  uint32_t hw_radio_on;      /* 0 or 1 */
  uint32_t sw_radio_on;      /* 0 or 1 */
  uint32_t reg_state;        /* MTK_MBIM_REG_* */
  uint32_t data_class;       /* MTK_MBIM_DATA_CLASS_* */
  uint32_t packet_state;     /* 0=unknown, 1=attaching, 2=attached, 3=detaching, 4=detached */
  uint32_t rssi;             /* 0..31, 99=unknown */
  uint32_t error_rate;       /* 0..7, 99=unknown */
  uint32_t session_active;   /* 0=deactivated, 1=activated */
  uint8_t  sim1_tray_present;
  uint8_t  sim2_tray_present;
  uint8_t  active_slot;      /* 0=SIM1, 1=SIM2 */
  uint8_t  cpin_ready;       /* 1 once +CPIN: READY seen; promote MBIM Initialized when IMSI+ICCID ready */
  uint8_t  nvram_ready;      /* 1 once +EIND: 64 (MD1 NVRAM ready) arrives */
  uint8_t  md_boot_ready;    /* 1 once +EIND: 128 (MD1 full boot ready for EFUN) arrives */
  uint8_t  cfun_zero_seen;   /* 1 if +CFUN: 0 observed while radio requested ON (triggers self-heal) */
  uint8_t  eps_registered;   /* 1 when +CEREG reports Home (1) or Roaming (5) so CS +CREG cannot clobber LTE */
  char     imei[20];
  char     imsi[20];
  char     iccid[24];
  char     provider_id[12];  /* MCC+MNC e.g. "51010" */
  char     provider_name[32];/* e.g. carrier SPN */
  char     fw_info[32];
  char     hw_info[32];

  /* Active PDN / MBIM Connect & IP Configuration state (DPMAIF v1 data plane) */
  uint32_t pdn_cid;           /* 3GPP PDP/EPS CID (1) */
  uint32_t pdn_trans_intf_id; /* MTK +EIF transIntfId (e.g. 100 -> netif_id 0) */
  uint32_t pdn_netif_id;      /* DPMAIF CCMNI interface index (0 = ccmni0) */
  uint32_t pdn_addr_type;     /* MTK +EIF addr type (1=IPv4, 2=IPv6, 3=IPv4v6) */
  uint32_t pdn_ip_type;       /* Active MBIM_CONTEXT_IP_TYPE (1=IPv4, 2=IPv6, 3=IPv4v6) */
  uint32_t pdn_req_ip_type;   /* Host-requested MBIM_CONTEXT_IP_TYPE */
  uint32_t pdn_auth;          /* MBIM_AUTH_PROTOCOL (0=None, 1=PAP, 2=CHAP, 3=MsChapV2) */
  uint32_t pdn_mtu;           /* Carrier IPv4 MTU (default 1500) */
  uint32_t pdn_pending_txn;   /* Pending async MBIM_CID_CONNECT TransactionId */
  uint32_t pdn_pending_sess;  /* Pending SessionId (0) */
  uint32_t pdn_pending_cmd;   /* MTK_MBIM_ACT_CMD_ACTIVATE / DEACTIVATE */
  uint32_t pdn_at_stage;      /* Async AT connect/disconnect state machine stage */
  uint32_t pdn_stage_ticks;   /* 10 ms poll ticks spent in current stage */
  uint32_t pdn_last_cme_err;  /* Last +CME ERROR numeric code during PDN op */
  uint8_t  pdn_pending;       /* 1 while async MBIM_CID_CONNECT SET is in progress */
  uint8_t  pdn_eif_up;        /* 1 once +EIF: <id>, ifup observed */
  uint8_t  pdn_at_ok;         /* 1 once OK observed for current PDN AT step */
  uint8_t  pdn_at_err;        /* 1 once ERROR/+CME ERROR observed for current PDN AT step */
  uint8_t  pdn_ipv4_valid;
  uint8_t  pdn_ipv4[4];
  uint8_t  pdn_ipv4_dns_cnt;
  uint8_t  pdn_ipv4_dns[2][4];
  uint8_t  pdn_ipv6_valid;    /* Only set for global unicast IPv6 (never fe80::/10) */
  uint8_t  pdn_ipv6[16];
  uint8_t  pdn_ipv6_dns_cnt;
  uint8_t  pdn_ipv6_dns[2][16];
  uint8_t  pdn_ctx_type[16];  /* MBIM ContextType GUID */
  char     pdn_apn[64];
  char     pdn_user[64];
  char     pdn_pass[64];

  /* Async Dual-SIM Single-Active (DSSA) slot switching via AT+ESIMMAP (MBIMEx CID 7/8) */
  uint32_t slot_switch_txn;
  uint32_t slot_switch_stage;
  uint32_t slot_switch_ticks;
  uint8_t  slot_switch_pending;
  uint8_t  slot_switch_target;    /* 0=SIM1, 1=SIM2 */
  uint8_t  slot_switch_done_sent; /* 1 once COMMAND_DONE for DEVICE_SLOT_MAPPINGS sent */
  uint8_t  slot_pad;
} MTK_GEN97MD_SIM_INFO;

typedef struct _MTK_GEN97MD_STATE {
  uint32_t            fsm_state;       /* MTK_GEN97MD_FSM_STATE */
  uint32_t            power_on_done;
  uint32_t            md_released;
  uint32_t            hs1_received;
  uint32_t            hs2_received;
  uint32_t            rpc_rx_count;
  uint32_t            rpc_tx_count;
  uint32_t            fs_rx_count;
  uint32_t            fs_tx_count;
  uint32_t            at_tx_count;
  uint32_t            at_rx_count;
  uint32_t            mbim_cmd_count;
  uint32_t            mbim_open;
  uint32_t            last_error;
  uint32_t            smem_nc_md_pa;
  uint32_t            smem_nc_size;
  uint32_t            smem_c_md_pa;
  uint32_t            smem_c_size;
  uint32_t            runtime_data_md_pa;
  uint32_t            nbtr_md_pa;
  uint32_t            nbtr_size;
  uint32_t            smc_let_go_ret;
  uint32_t            smc_boot_sta0;
  uint32_t            smc_boot_sta1;
  uint32_t            smc_boot_slave;
  uint32_t            hs1_rt_bytes;
  uint32_t            hs1_feat_count;
  uint32_t            last_rch_seen;
  uint32_t            ctl_rx_count;
  uint32_t            last_ctl_data0;
  uint32_t            last_ctl_data1;
  uint32_t            last_ctl_ch;
  uint32_t            last_ctl_res;
  uint32_t            last_rpc_op;
  uint32_t            last_rpc_unhandled;
  uint32_t            last_fs_op;
  uint32_t            amms_copy_num;
  uint8_t             hs1_md_features[MTK_CCCI_FEATURE_COUNT];
  MTK_GEN97MD_SIM_INFO  sim;
} MTK_GEN97MD_STATE;

/* ==================== Core API ==================== */

void MtkGen97ModemStateInit(MTK_GEN97MD_STATE *st);

/* 1. LK ccci_tag_mem v1/v2 & md1img read-only parsers */
typedef struct _MTK_CCCI_TAG_INFO {
  char     name[64];
  uint32_t data_offset;
  uint32_t data_size;
  uint32_t next_offset;
  uint32_t val0;
  uint32_t val1;
} MTK_CCCI_TAG_INFO;

uint32_t MtkCcciTagScan(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t *out_ver);
uint32_t MtkCcciTagEnum(const uint8_t *tag_mem, uint32_t tag_mem_size,
                        MTK_CCCI_TAG_INFO *out_entries, uint32_t max_entries, uint32_t *out_ver);
int      MtkCcciTagFind(const uint8_t *tag_mem, uint32_t tag_mem_size, const char *name,
                        uint32_t *out_offset, uint32_t *out_size);
int      MtkCcciFindNcSmemUser(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t user_id,
                               MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa);
int      MtkCcciFindSmemUser(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t user_id,
                             MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa);
int      MtkGen97ModemParseMkimgHeader(const uint8_t *buf, uint32_t len, MTK_GEN97MD_MKIMG_HDR *out_hdr);

/* 2. Hardware probe & power-off / power-on / release sequence (power_flow_config = 0x12) */
int  MtkGen97ModemProbeReadOnly(const MTK_GEN97MD_OPS *ops,
                           const uint8_t *tag_mem, uint32_t tag_mem_size,
                           const uint8_t *md_img, uint32_t md_img_probe_len,
                           MTK_GEN97MD_PROBE_INFO *out_info);
int  MtkGen97ModemPowerOff(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st);
int  MtkGen97ModemPowerOnPreInit(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st);
int  MtkGen97ModemPowerCycleAndArm(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st);
void MtkGen97ModemResetCcifSramAndNbtr(const MTK_GEN97MD_OPS *ops, uint32_t nbtr_md_pa, uint32_t nbtr_size);
int  MtkGen97ModemLetMdGo(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st);

/* 2b. DPMAIF v1 hardware reset & ring bring-up (stock ccci_dpmaif.ko v1 contract) */
typedef struct _MTK_GEN97MD_DPMAIF_CFG {
  uint64_t pit_pa;
  uint32_t pit_cnt;
  uint64_t bat_pa;
  uint32_t bat_cnt;
  uint64_t frg_bat_pa;
  uint32_t frg_bat_cnt;
  uint64_t ul_drb_pa[MTK_DPMAIF_UL_QUEUE_COUNT];
  uint32_t ul_drb_cnt;
} MTK_GEN97MD_DPMAIF_CFG;

int  MtkGen97ModemDpmaifStopHw(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st);
int  MtkGen97ModemDpmaifHwReset(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st);
int  MtkGen97ModemDpmaifStart(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                              const MTK_GEN97MD_DPMAIF_CFG *cfg);

/* 2c. DPMAIF v1 runtime TX/RX ring engine (freestanding, stock ccci_dpmaif.ko v1 contract) */
#define MTK_DPMAIF_RX_REASM_CAP  2048u

typedef struct _MTK_DPMAIF_RING_STATE {
  uint8_t  *pit_va;
  uint32_t  pit_cnt;
  uint32_t  pit_rd_idx;
  uint8_t  *bat_pool_va;
  uint32_t  bat_cnt;
  uint32_t  bat_stride;
  uint8_t  *frg_pool_va;
  uint32_t  frg_cnt;
  uint32_t  frg_stride;
  uint8_t  *ul_drb_va;        /* Q0 DRB ring (ul_drb_cnt * 8 bytes) */
  uint32_t  ul_drb_cnt;       /* Power-of-two DRB entries (e.g. 256) */
  uint32_t  ul_drb_widx;      /* SW write index (always even) */
  uint32_t  ul_drb_ridx;      /* Last observed HW read index */
  uint8_t  *tx_pool_va;       /* Contiguous DMA TX buffers (tx_slots * tx_stride) */
  uint64_t  tx_pool_pa;
  uint32_t  tx_slots;         /* ul_drb_cnt / 2 */
  uint32_t  tx_stride;        /* 2048 */
  /* Stock MT6789 tx_sw_solution UL path (SMEM ID 42, 5 MiB; NULL => HW DRB fallback) */
  uint8_t  *smem_ul_va;
  uint32_t  smem_ul_md_pa;
  uint32_t  smem_ul_size;
  uint32_t  smem_ul_drb_cnt;
  uint32_t  smem_ul_data_widx;
  uint8_t   reasm_buf[MTK_DPMAIF_RX_REASM_CAP];
  uint32_t  reasm_len;
  uint8_t   reasm_netif;
  uint8_t   reasm_active;
  uint8_t   reasm_overflow;
  uint8_t   last_rx_netif;
  uint32_t  tx_pkts;
  uint32_t  tx_bytes;
  uint32_t  tx_drops;
  uint32_t  rx_pkts;
  uint32_t  rx_bytes;
  uint32_t  rx_drops;
  uint32_t  rx_pit_seen;
  uint32_t  rx_frg_seen;
} MTK_DPMAIF_RING_STATE;

typedef int (*MTK_DPMAIF_RX_EMIT_FN)(void *user_ctx, uint8_t netif_id,
                                     const uint8_t *pkt, uint32_t pkt_len);

void MtkDpmaifRingInit(MTK_DPMAIF_RING_STATE *r,
                       uint8_t *pit_va, uint32_t pit_cnt,
                       uint8_t *bat_pool_va, uint32_t bat_cnt, uint32_t bat_stride,
                       uint8_t *frg_pool_va, uint32_t frg_cnt, uint32_t frg_stride,
                       uint8_t *ul_drb_va, uint32_t ul_drb_cnt,
                       uint8_t *tx_pool_va, uint64_t tx_pool_pa, uint32_t tx_stride);
int MtkDpmaifSmemUlPrepareMem(uint8_t *smem_va, uint32_t smem_size);
int MtkDpmaifSmemUlAttach(MTK_DPMAIF_RING_STATE *r,
                          uint8_t *smem_va, uint32_t smem_md_pa, uint32_t smem_size);
void MtkDpmaifMaskDlIrq(const MTK_GEN97MD_OPS *ops);
void MtkDpmaifUnmaskDlIrq(const MTK_GEN97MD_OPS *ops);
uint32_t MtkDpmaifTxReclaim(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r);
int MtkDpmaifTxEnqueueNoKick(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r,
                             uint8_t netif_id, const uint8_t *pkt, uint32_t pkt_len);
void MtkDpmaifTxKick(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r);
int MtkDpmaifTxEnqueue(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r,
                       uint8_t netif_id, const uint8_t *pkt, uint32_t pkt_len);
uint32_t MtkDpmaifRxDrain(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r,
                          uint32_t budget, MTK_DPMAIF_RX_EMIT_FN emit_fn, void *user_ctx);
int  MtkGen97ModemQueryBootStatusEx(const MTK_GEN97MD_OPS *ops, uint64_t *out_check_done,
                               uint32_t *out_boot_sta0, uint32_t *out_boot_sta1,
                               uint32_t out_check_flags[3]);
int  MtkGen97ModemQueryBootStatus(const MTK_GEN97MD_OPS *ops, uint64_t *out_check_done, uint64_t *out_boot_status);

/* 3. CCIF0 mailbox & ccci_ringbuf transport (1:1 with ccci_ringbuf.c) */
uint32_t MtkCcciRingTotalBytes(uint32_t rx_size, uint32_t tx_size);
int      MtkCcciRingInit(uint8_t *buf, uint32_t buf_size, uint32_t rx_size, uint32_t tx_size);
int      MtkGen97ModemInitGen97Rings(uint8_t *ccism_buf, uint32_t ccism_size,
                                uint8_t *out_q_ptrs[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT],
                                uint32_t out_q_sizes[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT]);
int      MtkGen97ModemInitGen97ExpRings(uint8_t *exp_buf, uint32_t exp_size);
int      MtkCcciRingValidate(const uint8_t *buf, uint32_t buf_size);
uint32_t MtkCcciRingWriteable(const uint8_t *buf, uint32_t buf_size);
uint32_t MtkCcciRingReadable(const uint8_t *buf, uint32_t buf_size);
int      MtkCcciRingWrite(uint8_t *buf, uint32_t buf_size, const uint8_t *data, uint32_t data_len);
int      MtkCcciRingRead(uint8_t *buf, uint32_t buf_size, uint8_t *out_data, uint32_t out_cap,
                         uint32_t *out_len);

void     MtkCcifWriteSram(const MTK_GEN97MD_OPS *ops, const void *src, uint32_t len);
void     MtkCcifWriteSramAt(const MTK_GEN97MD_OPS *ops, uint32_t sram_off, const void *src, uint32_t len);
void     MtkCcifReadSram(const MTK_GEN97MD_OPS *ops, void *dst, uint32_t len);
int      MtkCcifNotifyMd(const MTK_GEN97MD_OPS *ops, uint32_t ch_num);
uint32_t MtkCcifAckRx(const MTK_GEN97MD_OPS *ops);

/* 4. HS1 / HS2 handshake, SMEM_USER_RAW_RUNTIME builder & control channel */
int MtkGen97ModemPrepareRuntimeData(const uint8_t *tag_mem, uint32_t tag_mem_size,
                               const MTK_GEN97MD_STATE *st,
                               const MTK_GEN97MD_QUERY_AP_FEATURE *md_feat,
                               uint8_t *rt_ap_buf, uint32_t rt_ap_cap,
                               uint32_t *out_rt_len, uint32_t *out_supported_cnt,
                               uint32_t trng_seed, uint64_t unix_sec);
int MtkGen97ModemProcessHs1Ex(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                         const uint8_t *tag_mem, uint32_t tag_mem_size,
                         uint8_t *rt_ap_buf, uint32_t rt_ap_cap,
                         uint32_t trng_seed, uint64_t unix_sec,
                         const uint8_t *sram_rx, uint32_t sram_rx_len,
                         uint8_t *out_sram_tx, uint32_t out_cap, uint32_t *out_len);
int MtkGen97ModemProcessHs1(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                       const uint8_t *sram_rx, uint32_t sram_rx_len,
                       uint8_t *out_sram_tx, uint32_t out_cap, uint32_t *out_len);
int MtkGen97ModemProcessControlMsg(MTK_GEN97MD_STATE *st, const MTK_CCCI_HEADER *hdr);

/* 5. In-kernel CCCI_RPC responder (stock DTBO SIM EINT / GPIO / LHIF / TRNG) */
int MtkGen97ModemHandleRpcPacket(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                            const uint8_t *req_pkt, uint32_t req_len,
                            uint8_t *resp_pkt, uint32_t resp_cap, uint32_t *out_resp_len);

/* 6. CCCI_FS LV packet parser/builder (for safe read-only + overlay mtkfsd) */
typedef struct _MTK_CCCI_LV_ARG {
  const uint8_t *data;
  uint32_t       len;
} MTK_CCCI_LV_ARG;

int MtkCcciLvParse(const uint8_t *pkt, uint32_t pkt_len,
                   MTK_CCCI_HEADER *out_hdr, uint32_t *out_op_id,
                   MTK_CCCI_LV_ARG *out_args, uint32_t max_args, uint32_t *out_argc);
int MtkCcciLvBuild(const MTK_CCCI_HEADER *hdr, uint32_t op_id,
                   const MTK_CCCI_LV_ARG *args, uint32_t argc,
                   uint8_t *out_pkt, uint32_t out_cap, uint32_t *out_len);

/* 7. 3GPP AT / SIM response parser */
int MtkGen97ModemParseAtLine(MTK_GEN97MD_STATE *st, const char *line);

/* 8. MBIM 1.0 + MBIMEx Multi-SIM (DSSA) control-plane processor (Windows MbbCx 1.0) */
uint32_t MtkMbimGetSlotState(const MTK_GEN97MD_STATE *st, uint32_t slot_index);
int MtkMbimProcessMessage(MTK_GEN97MD_STATE *st,
                          const uint8_t *req, uint32_t req_len,
                          uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len,
                          char *out_at_cmd, uint32_t out_at_cap);
int MtkMbimBuildIndicate(const MTK_GEN97MD_STATE *st, uint32_t cid,
                         uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len);
int MtkMbimBuildConnectDone(const MTK_GEN97MD_STATE *st, uint32_t txn_id,
                            uint32_t session_id, uint32_t status, uint32_t nw_err,
                            uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len);
int MtkMbimBuildSlotMappingsDone(const MTK_GEN97MD_STATE *st, uint32_t txn_id, uint32_t status,
                                 uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len);
int MtkMbimBuildSlotInfoIndicate(const MTK_GEN97MD_STATE *st, uint32_t slot_index,
                                 uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len);

#ifdef __cplusplus
}
#endif

#endif /* MTK_GEN97MD_CORE_H_ */
