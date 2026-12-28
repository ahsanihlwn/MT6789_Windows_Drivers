/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Freestanding MediaTek MT6789 UFSHCI Auto-Hibern8 (AH8) implementation.
 * Matches drivers/scsi/ufs/ufs-mediatek.c (MT6789 kernel reference).
 */
#include "UfsAutoHibern8.h"

static void SelectDebugProbe(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io) {
  if (State->HwVer == 0u) {
    State->HwVer = Io->Read32(Io->Context, MTK_UFSHCI_REG_MTK_HW_VER);
  }
  if (((State->HwVer >> 16) & 0xFFu) >= 0x36u) {
    Io->Write32(Io->Context, MTK_UFSHCI_REG_DEBUG_SEL,    0x00820820u);
    Io->Write32(Io->Context, MTK_UFSHCI_REG_DEBUG_SEL_B0, 0x00000000u);
    Io->Write32(Io->Context, MTK_UFSHCI_REG_DEBUG_SEL_B1, 0x55555555u);
    Io->Write32(Io->Context, MTK_UFSHCI_REG_DEBUG_SEL_B2, 0xAAAAAAAAu);
    Io->Write32(Io->Context, MTK_UFSHCI_REG_DEBUG_SEL_B3, 0xFFFFFFFFu);
  } else {
    Io->Write32(Io->Context, MTK_UFSHCI_REG_DEBUG_SEL, 0x00000020u);
  }
}

void MtkUfshciAh8Probe(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io) {
  uint32_t cap;
  if (!State || !Io || !Io->Read32) return;
  cap = Io->Read32(Io->Context, MTK_UFSHCI_REG_CAP);
  State->CapReg    = cap;
  State->HwVer     = Io->Read32(Io->Context, MTK_UFSHCI_REG_MTK_HW_VER);
  State->Probed    = 1u;
  State->Supported = ((cap != 0xFFFFFFFFu) && ((cap & MTK_UFSHCI_CAP_AUTO_HIBERN8) != 0u)) ? 1u : 0u;
  State->ActiveAhit = State->Supported ? Io->Read32(Io->Context, MTK_UFSHCI_REG_AHIT) : 0u;
  State->Enabled   = (State->Supported && State->ActiveAhit != 0u) ? 1u : 0u;
}

uint32_t MtkUfshciAh8ReadLinkState(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io) {
  uint32_t val;
  if (!State || !Io || !Io->Read32 || !Io->Write32) return 0u;
  SelectDebugProbe(State, Io);
  val = Io->Read32(Io->Context, MTK_UFSHCI_REG_PROBE);
  State->LastProbeReg = val;
  return (val >> 28) & 0xFu;
}

int MtkUfshciAh8Enable(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io, uint32_t AhitVal) {
  uint32_t hce, dbr, tmr;
  if (!State || !Io || !Io->Read32 || !Io->Write32 || AhitVal == 0u) return 0;
  if (!State->Probed) {
    MtkUfshciAh8Probe(State, Io);
  }
  if (!State->Supported) return 0;

  /* Validate bounded JEDEC AHIT encoding: Timer in [1..1023], Scale in [0..5] */
  if ((AhitVal & MTK_UFSHCI_AHIT_TIMER_MASK) == 0u ||
      ((AhitVal >> MTK_UFSHCI_AHIT_SCALE_SHIFT) & 0x7u) > 5u ||
      (AhitVal & ~0x1FFFu) != 0u) {
    return 0;
  }

  /* Only enable when HCE==1 and both doorbells are idle */
  hce = Io->Read32(Io->Context, MTK_UFSHCI_REG_HCE);
  dbr = Io->Read32(Io->Context, MTK_UFSHCI_REG_UTRLDBR);
  tmr = Io->Read32(Io->Context, MTK_UFSHCI_REG_UTMRLDBR);
  if ((hce & 1u) == 0u || dbr != 0u || tmr != 0u) {
    return 0;
  }

  if (State->Enabled && State->ActiveAhit == AhitVal) {
    return 1;
  }

  Io->Write32(Io->Context, MTK_UFSHCI_REG_AHIT, AhitVal);
  State->ActiveAhit = Io->Read32(Io->Context, MTK_UFSHCI_REG_AHIT);
  if ((State->ActiveAhit & 0x1FFFu) != AhitVal) {
    /* Hardware ignored or rejected AHIT write -> fall back safely to disabled */
    Io->Write32(Io->Context, MTK_UFSHCI_REG_AHIT, 0u);
    State->ActiveAhit = 0u;
    State->Enabled = 0u;
    return 0;
  }

  State->Enabled = 1u;
  State->EnableCount++;
  return 1;
}

int MtkUfshciAh8Disable(MTK_UFSHCI_AH8_STATE *State, const MTK_UFSHCI_AH8_IO *Io) {
  uint32_t i;
  uint8_t waitIdle = 0u;
  uint32_t probeVal = 0u;
  if (!State || !Io || !Io->Read32 || !Io->Write32) return 0;
  if (!State->Probed) {
    MtkUfshciAh8Probe(State, Io);
  }
  if (!State->Supported) {
    State->Enabled = 0u;
    State->ActiveAhit = 0u;
    return 1;
  }

  /* 1. Clear AHIT (0x18) = 0 */
  Io->Write32(Io->Context, MTK_UFSHCI_REG_AHIT, 0u);
  State->ActiveAhit = 0u;
  State->Enabled = 0u;
  State->DisableCount++;

  /* 2. Exact ufs_mtk_wait_idle_state(hba, 5 ms): wait if HCE SM is mid-Hibern8 */
  if (Io->DelayUs) Io->DelayUs(Io->Context, 10u);
  for (i = 0u; i < 100u; ++i) {
    uint32_t sm;
    SelectDebugProbe(State, Io);
    probeVal = Io->Read32(Io->Context, MTK_UFSHCI_REG_PROBE);
    State->LastProbeReg = probeVal;
    sm = probeVal & 0x1Fu;
    if (sm >= MTK_UFS_VS_HIB_ENTER && sm <= MTK_UFS_VS_HIB_EXIT) {
      waitIdle = 1u;
      if (Io->DelayUs) Io->DelayUs(Io->Context, 50u);
      continue;
    }
    if (!waitIdle || sm == MTK_UFS_VS_HCE_BASE) {
      break;
    }
    if (Io->DelayUs) Io->DelayUs(Io->Context, 50u);
  }

  /* 3. Exact ufs_mtk_wait_link_state(hba, VS_LINK_UP, 100 ms) */
  for (i = 0u; i < 500u; ++i) {
    SelectDebugProbe(State, Io);
    probeVal = Io->Read32(Io->Context, MTK_UFSHCI_REG_PROBE);
    State->LastProbeReg = probeVal;
    if (((probeVal >> 28) & 0xFu) == MTK_UFS_VS_LINK_UP) {
      return 1;
    }
    if (Io->DelayUs) Io->DelayUs(Io->Context, 200u);
  }

  State->ExitTimeoutCount++;
  return 0;
}
