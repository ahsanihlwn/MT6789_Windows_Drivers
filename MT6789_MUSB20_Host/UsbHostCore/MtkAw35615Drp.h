/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding Awinic AW35615 (FUSB302B-compatible) Type-C CC & DRP Role Engine.
 * Register contract verified from shipped aw35615_whole.ko & Awinic TypeC.c:
 *   - 7-bit I2C address 0x22 on MT6789 I2C6 (0x1101A000), accessed via
 *     KernelMode allowlisted proxy IOCTL_MTK_AUD_I2C6_AW35615_XFER.
 *   - Supports automatic Dual-Role Port (DRP) hardware toggling (CONTROL2=0x03),
 *     Source Rp 1.5A advertisement (HOST_CUR=10b, SWITCHES0=0xC4/0xC8),
 *     Source Rd/Ra/Open decoding (MDAC 0x25 = 1.6V, 0x09 = 0.42V),
 *     and safe Sink Rd restoration (SWITCHES0=0x03/0x07/0x0B).
 */
#ifndef MTK_AW35615_DRP_H_
#define MTK_AW35615_DRP_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* AW35615 / FUSB302B register addresses */
#define AW35615_REG_DEVICE_ID   0x01u
#define AW35615_REG_SWITCHES0   0x02u
#define AW35615_REG_SWITCHES1   0x03u
#define AW35615_REG_MEASURE     0x04u
#define AW35615_REG_CONTROL0    0x06u
#define AW35615_REG_CONTROL1    0x07u
#define AW35615_REG_CONTROL2    0x08u
#define AW35615_REG_CONTROL3    0x09u
#define AW35615_REG_MASK        0x0Au
#define AW35615_REG_POWER       0x0Bu
#define AW35615_REG_RESET       0x0Cu
#define AW35615_REG_MASKA       0x0Eu
#define AW35615_REG_MASKB       0x0Fu
#define AW35615_REG_STATUS0A    0x3Cu
#define AW35615_REG_STATUS1A    0x3Du
#define AW35615_REG_INTERRUPTA  0x3Eu
#define AW35615_REG_INTERRUPTB  0x3Fu
#define AW35615_REG_STATUS0     0x40u
#define AW35615_REG_STATUS1     0x41u
#define AW35615_REG_INTERRUPT   0x42u

/* STATUS1A.TOGSS [5:3] hardware toggle results */
#define AW35615_TOGSS_RUNNING   0x00u
#define AW35615_TOGSS_SRC1      0x01u /* Rd detected on CC1 -> Host/Source */
#define AW35615_TOGSS_SRC2      0x02u /* Rd detected on CC2 -> Host/Source */
#define AW35615_TOGSS_SNK1      0x05u /* Rp detected on CC1 -> Sink/Charger */
#define AW35615_TOGSS_SNK2      0x06u /* Rp detected on CC2 -> Sink/Charger */
#define AW35615_TOGSS_AUDIO_ACC 0x07u /* Ra on both CC1 & CC2 */

/* Source CC termination decode (under verified silicon Rp 1.5A / 180 uA):
 *   CONTROL0 = 0x28 (INT_MASK=1 | HOST_CUR=10b = 180 uA / 1.5A; used for DRP & Rd/Ra sense)
 *   CONTROL0 = 0x24 (INT_MASK=1 | HOST_CUR=01b = 80 uA / Default USB 500 mA; advertised once
 *                    Source role is locked so USB-C phones stay safely under SC89890H 1.2A OCP!)
 *   MDAC 0x25 = 1.60 V (vOpen: works for both 180uA Rd ~0.92V and 80uA Rd ~0.41V),
 *   MDAC 0x09 = 0.42 V (vRd vs vRa under 180 uA). */
#define AW35615_CTL0_HOST_CUR_DEF    0x28u
#define AW35615_CTL0_HOST_CUR_USB500 0x24u
#define AW35615_MDAC_VOPEN_DEF       0x25u
#define AW35615_MDAC_VRD_DEF         0x09u

#define AW35615_TERM_OPEN       0u
#define AW35615_TERM_RA         1u
#define AW35615_TERM_RD         2u

typedef enum _MTK_AW35615_ROLE {
  MTK_AW35615_ROLE_UNKNOWN    = 0u,
  MTK_AW35615_ROLE_DRP_TOGGLE = 1u,
  MTK_AW35615_ROLE_SINK       = 2u,
  MTK_AW35615_ROLE_SOURCE     = 3u,
  MTK_AW35615_ROLE_MANUAL_SRC = 4u
} MTK_AW35615_ROLE;

typedef enum _MTK_AW35615_DRP_EVT {
  MTK_AW35615_EVT_NONE            = 0u,
  MTK_AW35615_EVT_SINK_ATTACHED   = 1u,
  MTK_AW35615_EVT_SOURCE_ATTACHED = 2u,
  MTK_AW35615_EVT_IO_ERROR        = 3u
} MTK_AW35615_DRP_EVT;

typedef struct _MTK_AW35615_IO {
  void *ctx;
  int  (*read_reg)(void *ctx, uint8_t reg, uint8_t *val);
  int  (*write_reg)(void *ctx, uint8_t reg, uint8_t val);
  void (*delay_us)(void *ctx, uint32_t us);
} MTK_AW35615_IO;

typedef struct _MTK_AW35615_STATE {
  uint8_t  detected;
  uint8_t  device_id;
  uint8_t  role;           /* MTK_AW35615_ROLE */
  uint8_t  active_cc;      /* 0=none, 1=CC1, 2=CC2 */
  uint8_t  cc1_state;      /* Sink: BC_LVL 0..3; Source: 0=Open,1=Ra,2=Rd */
  uint8_t  cc2_state;
  uint8_t  vbus_ok;        /* STATUS0 bit 7 */
  uint8_t  last_togss;     /* STATUS1A [5:3] */
  uint8_t  last_status0;
  uint8_t  last_control2;
  uint8_t  last_switches0;
  uint8_t  reserved;
  uint32_t io_err_count;
} MTK_AW35615_STATE;

void MtkAw35615StateInit(MTK_AW35615_STATE *st);

/* Read-only probe (zero register writes) */
int MtkAw35615ProbeReadOnly(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st);

/* Enter Sink Rd mode (for charger/PC or passive/auto-off idle) */
int MtkAw35615EnterSinkRd(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st);

/* Enter autonomous hardware DRP toggle mode (MODE=01b, TOGGLE=1, HOST_CUR=1.5A) */
int MtkAw35615EnterDrpToggle(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st);

/* Poll hardware DRP toggle result; never turns on VBUS itself */
MTK_AW35615_DRP_EVT MtkAw35615PollDrp(const MTK_AW35615_IO *io,
                                      MTK_AW35615_STATE *st,
                                      uint8_t ext_vbus_present);

/* Enter Source Rp 1.5A mode and verify Rd termination on CC1/CC2.
 * If force_manual == 0 and neither CC pin has Rd (==2), returns 0 (spurious). */
int MtkAw35615EnterSourceRp(const MTK_AW35615_IO *io,
                            MTK_AW35615_STATE *st,
                            uint8_t force_manual);

/* While in Source Rp 1.5A mode, check if Sink Rd is still attached (1=attached, 0=open, -1=io err) */
int MtkAw35615CheckSourceAttached(const MTK_AW35615_IO *io, MTK_AW35615_STATE *st);

/* While in Sink Rd mode, check if Charger/PC is still attached (1=attached, 0=detached, -1=io err) */
int MtkAw35615CheckSinkAttached(const MTK_AW35615_IO *io,
                                MTK_AW35615_STATE *st,
                                uint8_t ext_vbus_present);

#ifdef __cplusplus
}
#endif

#endif /* MTK_AW35615_DRP_H_ */
