/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Freestanding MediaTek MT6789 UFSHCI Auto-Hibern8 (AH8) controller helper.
 *
 * Every register offset, bitmask, and state-machine transition is derived strictly
 * from the supplied MT6789 Linux kernel reference:
 *   - drivers/scsi/ufs/ufshci.h (CAP 0x00, AHIT 0x18, HCE 0x34, UTRLDBR 0x58, UTMRLDBR 0x78)
 *   - drivers/scsi/ufs/ufs-mediatek.h (HW_VER 0x2240, DEBUG_SEL 0x22C0, PROBE 0x22C8, B0..B3)
 *   - drivers/scsi/ufs/ufs-mediatek.c (ufs_mtk_post_link, ufs_mtk_dbg_sel,
 *     ufs_mtk_wait_idle_state, ufs_mtk_wait_link_state, ufs_mtk_auto_hibern8_disable)
 *
 * Zero invented registers; runtime-gated on CAP bit 23 (MASK_AUTO_HIBERN8_SUPPORT).
 */
#ifndef MTK_UFSHCI_AUTO_HIBERN8_H_
#define MTK_UFSHCI_AUTO_HIBERN8_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard JEDEC UFSHCI 2.1 registers (ufshci.h) */
#define MTK_UFSHCI_REG_CAP                0x0000u
#define MTK_UFSHCI_REG_VER                0x0008u
#define MTK_UFSHCI_REG_AHIT               0x0018u
#define MTK_UFSHCI_REG_HCS                0x0030u
#define MTK_UFSHCI_REG_HCE                0x0034u
#define MTK_UFSHCI_REG_UTRLDBR            0x0058u
#define MTK_UFSHCI_REG_UTMRLDBR           0x0078u

#define MTK_UFSHCI_CAP_AUTO_HIBERN8       0x00800000u /* bit 23 */
#define MTK_UFSHCI_AHIT_TIMER_MASK        0x000003FFu /* bits [9:0] */
#define MTK_UFSHCI_AHIT_SCALE_SHIFT       10u         /* bits [12:10] */
#define MTK_UFSHCI_AHIT_SCALE_1MS         3u          /* 10^3 us = 1 ms */

/* Exact MT6789 ufs_mtk_post_link value: Scale=3 (1 ms), Timer=5 -> 5 ms idle AH8 */
#define MTK_UFSHCI_MT6789_AHIT_5MS        ((MTK_UFSHCI_AHIT_SCALE_1MS << MTK_UFSHCI_AHIT_SCALE_SHIFT) | 5u)
#define MTK_UFSHCI_MT6789_AHIT_10MS       ((MTK_UFSHCI_AHIT_SCALE_1MS << MTK_UFSHCI_AHIT_SCALE_SHIFT) | 10u)

/* MediaTek vendor UFSHCI registers within 0x11270000 len 0x2300 (ufs-mediatek.h) */
#define MTK_UFSHCI_REG_MTK_HW_VER         0x2240u
#define MTK_UFSHCI_REG_DEBUG_SEL          0x22C0u
#define MTK_UFSHCI_REG_PROBE              0x22C8u
#define MTK_UFSHCI_REG_DEBUG_SEL_B0       0x22D0u
#define MTK_UFSHCI_REG_DEBUG_SEL_B1       0x22D4u
#define MTK_UFSHCI_REG_DEBUG_SEL_B2       0x22D8u
#define MTK_UFSHCI_REG_DEBUG_SEL_B3       0x22DCu

/* Vendor link & HCE state machine enums (ufs-mediatek.h) */
#define MTK_UFS_VS_LINK_UP                2u
#define MTK_UFS_VS_LINK_HIBERN8           3u
#define MTK_UFS_VS_HCE_BASE               1u
#define MTK_UFS_VS_HIB_ENTER              8u
#define MTK_UFS_VS_HIB_EXIT               13u

typedef struct {
  void     *Context;
  uint32_t (*Read32)(void *Context, uint32_t Offset);
  void     (*Write32)(void *Context, uint32_t Offset, uint32_t Value);
  void     (*DelayUs)(void *Context, uint32_t Us);
} MTK_UFSHCI_AH8_IO;

typedef struct {
  uint8_t  Probed;
  uint8_t  Supported;
  uint8_t  Enabled;
  uint8_t  Reserved;
  uint32_t CapReg;
  uint32_t HwVer;
  uint32_t ActiveAhit;
  uint32_t LastProbeReg;
  uint32_t EnableCount;
  uint32_t DisableCount;
  uint32_t ExitTimeoutCount;
} MTK_UFSHCI_AH8_STATE;

void MtkUfshciAh8Probe(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io);

/* Enable hardware Auto-Hibern8 with AhitVal (e.g. MTK_UFSHCI_MT6789_AHIT_5MS).
 * Returns 1 if AH8 is now enabled (or already enabled with AhitVal), 0 if unsupported
 * or controller not ready/idle. */
int MtkUfshciAh8Enable(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io, uint32_t AhitVal);

/* Disable hardware Auto-Hibern8 (exact ufs_mtk_auto_hibern8_disable):
 * writes 0 to AHIT (0x18), waits for host HCE state machine to exit H8 transition,
 * and waits up to 100 ms for VS_LINK_UP (2). MUST be called before stopping UTRLRSR
 * in D0Exit or issuing UIC commands. Returns 1 if link confirmed VS_LINK_UP, 0 on timeout. */
int MtkUfshciAh8Disable(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io);

/* Read current vendor link state (0..5) via ufs_mtk_dbg_sel + REG_UFS_PROBE >> 28. */
uint32_t MtkUfshciAh8ReadLinkState(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io);

#ifdef __cplusplus
}
#endif

#endif /* MTK_UFSHCI_AUTO_HIBERN8_H_ */
