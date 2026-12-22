/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MT6789 DISP_PWM0 (0x1100E000) backlight controller core
 * with perceptual gamma-2.0 mapping and cubic ease-out ramp engine.
 */
#include "DispPwmCore.h"

static void PwmCommitPulse(const MTK_DISP_PWM_IO *Io) {
  uint32_t v = Io->Read32(Io->Ctx, MTK_DISP_PWM_COMMIT_OFF);
  Io->Write32(Io->Ctx, MTK_DISP_PWM_COMMIT_OFF, v | MTK_DISP_PWM_COMMIT_MASK);
  v = Io->Read32(Io->Ctx, MTK_DISP_PWM_COMMIT_OFF);
  Io->Write32(Io->Ctx, MTK_DISP_PWM_COMMIT_OFF, v & ~MTK_DISP_PWM_COMMIT_MASK);
}

static void PwmRefreshSnapshot(MTK_DISP_PWM_CORE *Core) {
  Core->LastEn = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_EN_OFF);
  Core->LastCon0 = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_CON_0_OFF);
  Core->LastCon1 = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_CON_1_OFF);
}

static uint32_t PwmISqrtRounded(uint64_t Value) {
  uint64_t root = 0ULL;
  uint64_t bit = 1ULL << 30; /* sufficient for Value <= 1,000,000 */
  while (bit > Value) {
    bit >>= 2;
  }
  while (bit != 0ULL) {
    if (Value >= root + bit) {
      Value -= root + bit;
      root = (root >> 1) + bit;
    } else {
      root >>= 1;
    }
    bit >>= 2;
  }
  /* Round to nearest integer: remainder > root means (root + 0.5)^2 < original */
  if (Value > root) {
    root++;
  }
  return (uint32_t)root;
}

uint32_t MtkDispPwmCalcEffectivePermille(uint32_t BrightnessPermille,
                                         uint32_t PowerState,
                                         uint32_t DimPercent) {
  uint32_t eff;
  if (PowerState == 0U || BrightnessPermille == 0U) {
    return 0U;
  }
  if (BrightnessPermille > 1000U) BrightnessPermille = 1000U;
  if (DimPercent < 1U) DimPercent = 1U;
  if (DimPercent > 99U) DimPercent = 99U;

  if (PowerState == 2U) { /* DIM */
    eff = (uint32_t)(((uint64_t)BrightnessPermille * (uint64_t)DimPercent + 50ULL) / 100ULL);
    if (eff == 0U) eff = 1U;
  } else { /* ON */
    eff = BrightnessPermille;
  }
  return eff;
}

uint32_t MtkDispPwmPerceptualToDuty(uint32_t PeriodRaw,
                                    uint32_t PerceptualPermille,
                                    uint32_t MinDutyRaw,
                                    int AllowBelowMin) {
  uint32_t floorDuty;
  uint64_t span;
  uint64_t sq;
  uint32_t duty;

  if (PeriodRaw == 0U || PerceptualPermille == 0U) {
    return 0U;
  }
  if (PerceptualPermille >= 1000U) {
    return PeriodRaw;
  }

  if (MinDutyRaw < 1U) MinDutyRaw = 1U;
  if (MinDutyRaw > PeriodRaw) MinDutyRaw = PeriodRaw;

  floorDuty = AllowBelowMin ? 1U : MinDutyRaw;
  span = (uint64_t)(PeriodRaw - floorDuty);
  sq = (uint64_t)PerceptualPermille * (uint64_t)PerceptualPermille; /* 1 .. 998,001 */
  duty = floorDuty + (uint32_t)((span * sq + 500000ULL) / 1000000ULL);
  if (duty < floorDuty) duty = floorDuty;
  if (duty > PeriodRaw) duty = PeriodRaw;
  return duty;
}

uint32_t MtkDispPwmDutyToPermille(uint32_t PeriodRaw,
                                  uint32_t DutyRaw,
                                  uint32_t MinDutyRaw) {
  uint64_t span;
  uint64_t scaled;
  uint32_t permille;

  if (PeriodRaw == 0U || DutyRaw == 0U) {
    return 0U;
  }
  if (DutyRaw >= PeriodRaw) {
    return 1000U;
  }
  if (MinDutyRaw < 1U) MinDutyRaw = 1U;
  if (MinDutyRaw > PeriodRaw) MinDutyRaw = PeriodRaw;

  if (DutyRaw <= MinDutyRaw) {
    /* Map [1..MinDutyRaw] smoothly into [1..20] permille so recovery is continuous */
    permille = (uint32_t)(((uint64_t)DutyRaw * 20ULL + (MinDutyRaw / 2ULL)) / MinDutyRaw);
    if (permille == 0U) permille = 1U;
    if (permille > 20U) permille = 20U;
    return permille;
  }

  span = (uint64_t)(PeriodRaw - MinDutyRaw);
  scaled = (((uint64_t)(DutyRaw - MinDutyRaw) * 1000000ULL) + (span / 2ULL)) / span;
  if (scaled > 1000000ULL) scaled = 1000000ULL;
  permille = PwmISqrtRounded(scaled);
  if (permille == 0U) permille = 1U;
  if (permille > 1000U) permille = 1000U;
  return permille;
}

uint32_t MtkDispPwmCalcDuty(uint32_t PeriodRaw,
                            uint32_t BrightnessPermille,
                            uint32_t PowerState,
                            uint32_t DimPercent,
                            uint32_t MinDutyRaw) {
  uint32_t eff = MtkDispPwmCalcEffectivePermille(BrightnessPermille, PowerState, DimPercent);
  return MtkDispPwmPerceptualToDuty(PeriodRaw, eff, MinDutyRaw, 0);
}

uint32_t MtkDispPwmEaseOutCubic(uint32_t ElapsedMs, uint32_t DurationMs) {
  uint64_t p, inv, inv3;
  if (DurationMs == 0U || ElapsedMs >= DurationMs) {
    return 1000U;
  }
  p = ((uint64_t)ElapsedMs * 1000ULL) / (uint64_t)DurationMs;
  if (p >= 1000ULL) {
    return 1000U;
  }
  inv = 1000ULL - p;
  inv3 = (inv * inv * inv + 500000ULL) / 1000000ULL;
  if (inv3 > 1000ULL) inv3 = 1000ULL;
  return (uint32_t)(1000ULL - inv3);
}

uint32_t MtkDispPwmCalcRampDurationMs(uint32_t FromPerceptual,
                                      uint32_t ToPerceptual,
                                      uint32_t FromPowerState,
                                      uint32_t ToPowerState) {
  uint32_t delta;
  if (ToPowerState == 0U) {
    return MTK_DISP_PWM_RAMP_OFF_MS;
  }
  if (FromPowerState == 0U) {
    return MTK_DISP_PWM_RAMP_WAKE_MS;
  }
  if (ToPowerState == 2U && FromPowerState == 1U) {
    return MTK_DISP_PWM_RAMP_DIM_MS;
  }
  delta = (ToPerceptual >= FromPerceptual) ?
          (ToPerceptual - FromPerceptual) : (FromPerceptual - ToPerceptual);
  if (delta <= 60U) {
    return MTK_DISP_PWM_RAMP_MIN_MS;
  }
  if (delta >= 500U) {
    return MTK_DISP_PWM_RAMP_MAX_MS;
  }
  return MTK_DISP_PWM_RAMP_MIN_MS +
         (uint32_t)(((uint64_t)(delta - 60U) *
                     (uint64_t)(MTK_DISP_PWM_RAMP_MAX_MS - MTK_DISP_PWM_RAMP_MIN_MS)) / 440ULL);
}

int MtkDispPwmInit(MTK_DISP_PWM_CORE *Core, const MTK_DISP_PWM_IO *Io) {
  uint32_t period, hw, clkDiv, en, con0, con1;
  if (!Core || !Io || !Io->Read32 || !Io->Write32 || !Io->DelayUs) {
    return MTK_DISP_PWM_RES_INVALID_ARG;
  }

  Core->Io = *Io;
  Core->Initialized = 0U;
  Core->Faulted = 0U;
  Core->Transitions = 0U;

  en = Io->Read32(Io->Ctx, MTK_DISP_PWM_EN_OFF);
  con0 = Io->Read32(Io->Ctx, MTK_DISP_PWM_CON_0_OFF);
  con1 = Io->Read32(Io->Ctx, MTK_DISP_PWM_CON_1_OFF);

  /* Reject dead/unclocked/bus-faulted MMIO (0xFFFFFFFF or period == 0). */
  if (en == 0xFFFFFFFFU || con0 == 0xFFFFFFFFU || con1 == 0xFFFFFFFFU) {
    Core->Faulted = 1U;
    return MTK_DISP_PWM_RES_BAD_BASELINE;
  }

  period = con1 & MTK_DISP_PWM_CON1_PER_MASK;
  hw = (con1 & MTK_DISP_PWM_CON1_HW_MASK) >> MTK_DISP_PWM_CON1_HW_SHIFT;
  clkDiv = (con0 & MTK_DISP_PWM_CON0_DIV_MASK) >> MTK_DISP_PWM_CON0_DIV_SHIFT;

  if (period == 0U || period > 0x0FFFU || hw > 0x1FFFU) {
    Core->Faulted = 1U;
    return MTK_DISP_PWM_RES_BAD_BASELINE;
  }

  Core->BootEn = en;
  Core->BootCon0 = con0;
  Core->BootCon1 = con1;
  Core->LastEn = en;
  Core->LastCon0 = con0;
  Core->LastCon1 = con1;
  Core->PeriodRaw = period;
  Core->ClkDivRaw = clkDiv;
  Core->EffectiveDutyRaw = ((en & MTK_DISP_PWM_EN_MASK) != 0U) ? hw : 0U;

  if ((en & MTK_DISP_PWM_EN_MASK) != 0U && hw > 0U) {
    uint32_t clampedHw = (hw > period) ? period : hw;
    Core->PowerState = 1U; /* ON */
    Core->BrightnessPermille =
        MtkDispPwmDutyToPermille(period, clampedHw, MTK_DISP_PWM_DEFAULT_MIN_DUTY);
  } else {
    Core->PowerState = 0U; /* OFF */
    Core->BrightnessPermille = 1000U; /* Default wake brightness if booted dark */
  }

  Core->Initialized = 1U;
  return MTK_DISP_PWM_RES_OK;
}

int MtkDispPwmWriteDutyRaw(MTK_DISP_PWM_CORE *Core, uint32_t DutyRaw, int ForceWrite) {
  uint32_t en, con0, con1;
  uint32_t rbEn, rbCon1, rbHw;

  if (!Core || !Core->Initialized) return MTK_DISP_PWM_RES_INVALID_ARG;
  if (Core->Faulted) return MTK_DISP_PWM_RES_FAULTED;
  if (DutyRaw > Core->PeriodRaw) DutyRaw = Core->PeriodRaw;

  if (!ForceWrite && Core->EffectiveDutyRaw == DutyRaw) {
    PwmRefreshSnapshot(Core);
    rbHw = (Core->LastCon1 & MTK_DISP_PWM_CON1_HW_MASK) >> MTK_DISP_PWM_CON1_HW_SHIFT;
    if (!!(Core->LastEn & MTK_DISP_PWM_EN_MASK) == !!DutyRaw && rbHw == DutyRaw) {
      return MTK_DISP_PWM_RES_OK;
    }
  }

  if (DutyRaw == 0U) {
    /* Stock MT6789 PWM OFF sequence (pwm-mtk-disp.ko + active cycle drain):
     * 1) Set CON_1 high_width = 0 while preserving period and reserved bits.
     * 2) Pulse COMMIT (1 -> 0) so shadow high_width=0 latches into live counter.
     * 3) Wait >= 3 PWM periods (150 us) so output pin settles solidly LOW (0V).
     * 4) Clear DISP_PWM_EN bit 0.
     * 5) Readback verify EN==0 and high_width==0.
     */
    con1 = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_CON_1_OFF);
    con1 = (con1 & MTK_DISP_PWM_CON1_PRESERVE) | (Core->PeriodRaw & MTK_DISP_PWM_CON1_PER_MASK);
    Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_CON_1_OFF, con1);
    PwmCommitPulse(&Core->Io);

    Core->Io.DelayUs(Core->Io.Ctx, MTK_DISP_PWM_OFF_SETTLE_US);

    en = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_EN_OFF);
    Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_EN_OFF, en & ~MTK_DISP_PWM_EN_MASK);

    PwmRefreshSnapshot(Core);
    rbEn = Core->LastEn;
    rbCon1 = Core->LastCon1;
    rbHw = (rbCon1 & MTK_DISP_PWM_CON1_HW_MASK) >> MTK_DISP_PWM_CON1_HW_SHIFT;
    if ((rbEn & MTK_DISP_PWM_EN_MASK) != 0U || rbHw != 0U) {
      Core->Faulted = 1U;
      return MTK_DISP_PWM_RES_READBACK_ERROR;
    }

    Core->EffectiveDutyRaw = 0U;
    Core->Transitions++;
    return MTK_DISP_PWM_RES_OK;
  }

  /* Stock MT6789 PWM ON / DIM / Brightness sequence:
   * 1) Program CON_0 clk_div (preserving reserved bits).
   * 2) Program CON_1 high_width & period (preserving reserved bits).
   * 3) Pulse COMMIT (1 -> 0).
   * 4) Set DISP_PWM_EN bit 0 (and pulse COMMIT once more if transitioning 0 -> 1).
   * 5) Readback verify EN==1 and high_width==DutyRaw.
   */
  con0 = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_CON_0_OFF);
  con0 = (con0 & MTK_DISP_PWM_CON0_PRESERVE) |
         ((Core->ClkDivRaw << MTK_DISP_PWM_CON0_DIV_SHIFT) & MTK_DISP_PWM_CON0_DIV_MASK);
  Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_CON_0_OFF, con0);

  con1 = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_CON_1_OFF);
  con1 = (con1 & MTK_DISP_PWM_CON1_PRESERVE) |
         ((DutyRaw << MTK_DISP_PWM_CON1_HW_SHIFT) & MTK_DISP_PWM_CON1_HW_MASK) |
         (Core->PeriodRaw & MTK_DISP_PWM_CON1_PER_MASK);
  Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_CON_1_OFF, con1);
  PwmCommitPulse(&Core->Io);

  en = Core->Io.Read32(Core->Io.Ctx, MTK_DISP_PWM_EN_OFF);
  if ((en & MTK_DISP_PWM_EN_MASK) == 0U) {
    Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_EN_OFF, en | MTK_DISP_PWM_EN_MASK);
    PwmCommitPulse(&Core->Io);
  }

  PwmRefreshSnapshot(Core);
  rbEn = Core->LastEn;
  rbCon1 = Core->LastCon1;
  rbHw = (rbCon1 & MTK_DISP_PWM_CON1_HW_MASK) >> MTK_DISP_PWM_CON1_HW_SHIFT;
  if ((rbEn & MTK_DISP_PWM_EN_MASK) == 0U || rbHw != DutyRaw) {
    Core->Faulted = 1U;
    return MTK_DISP_PWM_RES_READBACK_ERROR;
  }

  Core->EffectiveDutyRaw = DutyRaw;
  Core->Transitions++;
  return MTK_DISP_PWM_RES_OK;
}

int MtkDispPwmApply(MTK_DISP_PWM_CORE *Core,
                    uint32_t TargetPowerState,
                    uint32_t BrightnessPermille,
                    uint32_t DimPercent,
                    uint32_t MinDutyRaw,
                    int ForceReapply) {
  uint32_t targetDuty;
  int res;

  if (!Core || !Core->Initialized) return MTK_DISP_PWM_RES_INVALID_ARG;
  if (Core->Faulted) return MTK_DISP_PWM_RES_FAULTED;
  if (TargetPowerState > 2U) return MTK_DISP_PWM_RES_INVALID_ARG;

  if (BrightnessPermille > 1000U) BrightnessPermille = 1000U;
  if (BrightnessPermille == 0U) TargetPowerState = 0U;

  targetDuty = MtkDispPwmCalcDuty(Core->PeriodRaw,
                                  (TargetPowerState == 0U) ? 0U : BrightnessPermille,
                                  TargetPowerState,
                                  DimPercent,
                                  MinDutyRaw);

  res = MtkDispPwmWriteDutyRaw(Core, targetDuty, ForceReapply);
  if (res != MTK_DISP_PWM_RES_OK) {
    return res;
  }

  Core->PowerState = TargetPowerState;
  Core->BrightnessPermille = BrightnessPermille;
  return MTK_DISP_PWM_RES_OK;
}

int MtkDispPwmRampBegin(MTK_DISP_PWM_CORE *Core,
                        MTK_DISP_PWM_RAMP *Ramp,
                        uint32_t TargetPowerState,
                        uint32_t BrightnessPermille,
                        uint32_t DimPercent,
                        uint32_t MinDutyRaw,
                        uint64_t Now100ns) {
  uint32_t prevPowerState;
  uint32_t curPerceptual;
  uint32_t targetPerceptual;
  uint32_t targetDuty;
  uint32_t durationMs;
  int res;

  if (!Core || !Ramp || !Core->Initialized) return MTK_DISP_PWM_RES_INVALID_ARG;
  if (Core->Faulted) return MTK_DISP_PWM_RES_FAULTED;
  if (TargetPowerState > 2U) return MTK_DISP_PWM_RES_INVALID_ARG;

  if (BrightnessPermille > 1000U) BrightnessPermille = 1000U;
  if (BrightnessPermille == 0U) TargetPowerState = 0U;

  prevPowerState = (Core->EffectiveDutyRaw == 0U) ? 0U : Core->PowerState;

  /* Continuous retargeting: if a ramp is already animating, evaluate its live
   * perceptual position right now so dragging the slider never snaps or stutters. */
  if (Ramp->Active && Ramp->DurationMs > 0U) {
    uint64_t elapsed100ns = (Now100ns >= Ramp->StartTime100ns) ?
                            (Now100ns - Ramp->StartTime100ns) : 0ULL;
    uint32_t elapsedMs = (uint32_t)(elapsed100ns / 10000ULL);
    uint32_t eased = MtkDispPwmEaseOutCubic(elapsedMs, Ramp->DurationMs);
    if (Ramp->TargetPerceptual >= Ramp->StartPerceptual) {
      curPerceptual = Ramp->StartPerceptual +
          (uint32_t)(((uint64_t)(Ramp->TargetPerceptual - Ramp->StartPerceptual) * eased + 500ULL) / 1000ULL);
    } else {
      curPerceptual = Ramp->StartPerceptual -
          (uint32_t)(((uint64_t)(Ramp->StartPerceptual - Ramp->TargetPerceptual) * eased + 500ULL) / 1000ULL);
    }
  } else if (Core->EffectiveDutyRaw == 0U) {
    curPerceptual = 0U;
  } else {
    curPerceptual = MtkDispPwmDutyToPermille(Core->PeriodRaw, Core->EffectiveDutyRaw, MinDutyRaw);
  }

  targetPerceptual = MtkDispPwmCalcEffectivePermille(BrightnessPermille, TargetPowerState, DimPercent);
  targetDuty = MtkDispPwmPerceptualToDuty(Core->PeriodRaw, targetPerceptual, MinDutyRaw, 0);

  /* Update logical target state immediately so GetBrightness/Quick Settings never snaps back */
  Core->BrightnessPermille = BrightnessPermille;

  /* Already at exact hardware duty and power state -> no ramp needed */
  if (Core->EffectiveDutyRaw == targetDuty &&
      ((targetDuty == 0U) == ((Core->LastEn & MTK_DISP_PWM_EN_MASK) == 0U))) {
    Ramp->Active = 0U;
    Ramp->CurrentPerceptual = targetPerceptual;
    Ramp->TargetPerceptual = targetPerceptual;
    Ramp->TargetPowerState = TargetPowerState;
    Ramp->TargetBrightnessPermille = BrightnessPermille;
    Ramp->TargetDutyRaw = targetDuty;
    Core->PowerState = TargetPowerState;
    return 0;
  }

  /* Tiny 1-tick delta -> commit immediately with zero timer overhead */
  if (curPerceptual == targetPerceptual ||
      (targetDuty > Core->EffectiveDutyRaw ? (targetDuty - Core->EffectiveDutyRaw) :
                                             (Core->EffectiveDutyRaw - targetDuty)) <= 1U) {
    Ramp->Active = 0U;
    res = MtkDispPwmWriteDutyRaw(Core, targetDuty, 0);
    if (res != MTK_DISP_PWM_RES_OK) return res;
    Core->PowerState = TargetPowerState;
    Ramp->CurrentPerceptual = targetPerceptual;
    Ramp->TargetPerceptual = targetPerceptual;
    Ramp->TargetDutyRaw = targetDuty;
    return 0;
  }

  durationMs = MtkDispPwmCalcRampDurationMs(curPerceptual, targetPerceptual,
                                            prevPowerState, TargetPowerState);

  Ramp->Active = 1U;
  Ramp->StartPerceptual = curPerceptual;
  Ramp->CurrentPerceptual = curPerceptual;
  Ramp->TargetPerceptual = targetPerceptual;
  Ramp->TargetPowerState = TargetPowerState;
  Ramp->TargetBrightnessPermille = BrightnessPermille;
  Ramp->TargetDutyRaw = targetDuty;
  Ramp->MinDutyRaw = MinDutyRaw;
  Ramp->AllowBelowMin = (TargetPowerState == 0U || prevPowerState == 0U ||
                         Core->EffectiveDutyRaw < MinDutyRaw) ? 1U : 0U;
  Ramp->DurationMs = durationMs;
  Ramp->StartTime100ns = Now100ns;
  Ramp->StepsApplied = 0U;

  /* Keep logical PowerState reflecting ON/DIM while fading in; keep OFF once fully off */
  if (TargetPowerState != 0U) {
    Core->PowerState = TargetPowerState;
  }

  return 1;
}

int MtkDispPwmRampStep(MTK_DISP_PWM_CORE *Core,
                       MTK_DISP_PWM_RAMP *Ramp,
                       uint64_t Now100ns) {
  uint64_t elapsed100ns;
  uint32_t elapsedMs;
  uint32_t eased;
  uint32_t curPerceptual;
  uint32_t stepDuty;
  int finished;
  int res;

  if (!Core || !Ramp || !Core->Initialized) return MTK_DISP_PWM_RES_INVALID_ARG;
  if (!Ramp->Active) return 0;
  if (Core->Faulted) {
    Ramp->Active = 0U;
    return MTK_DISP_PWM_RES_FAULTED;
  }

  elapsed100ns = (Now100ns >= Ramp->StartTime100ns) ?
                 (Now100ns - Ramp->StartTime100ns) : 0ULL;
  elapsedMs = (uint32_t)(elapsed100ns / 10000ULL);
  finished = (Ramp->DurationMs == 0U || elapsedMs >= Ramp->DurationMs) ? 1 : 0;

  if (finished) {
    curPerceptual = Ramp->TargetPerceptual;
    stepDuty = Ramp->TargetDutyRaw;
  } else {
    eased = MtkDispPwmEaseOutCubic(elapsedMs, Ramp->DurationMs);
    if (Ramp->TargetPerceptual >= Ramp->StartPerceptual) {
      curPerceptual = Ramp->StartPerceptual +
          (uint32_t)(((uint64_t)(Ramp->TargetPerceptual - Ramp->StartPerceptual) * eased + 500ULL) / 1000ULL);
    } else {
      curPerceptual = Ramp->StartPerceptual -
          (uint32_t)(((uint64_t)(Ramp->StartPerceptual - Ramp->TargetPerceptual) * eased + 500ULL) / 1000ULL);
    }
    stepDuty = MtkDispPwmPerceptualToDuty(Core->PeriodRaw, curPerceptual,
                                          Ramp->MinDutyRaw, (int)Ramp->AllowBelowMin);
    /* During fade-to-OFF, never disable EN early before the final frame */
    if (Ramp->TargetDutyRaw == 0U && stepDuty == 0U) {
      stepDuty = 1U;
    }
    /* During wake-from-OFF, start softly at >= 1 */
    if (Ramp->TargetDutyRaw > 0U && stepDuty == 0U) {
      stepDuty = 1U;
    }
  }

  res = MtkDispPwmWriteDutyRaw(Core, stepDuty, 0);
  if (res != MTK_DISP_PWM_RES_OK) {
    Ramp->Active = 0U;
    return res;
  }

  Ramp->CurrentPerceptual = curPerceptual;
  Ramp->StepsApplied++;

  if (finished) {
    Ramp->Active = 0U;
    Core->PowerState = Ramp->TargetPowerState;
    return 0;
  }
  return 1;
}

int MtkDispPwmRestoreBaseline(MTK_DISP_PWM_CORE *Core) {
  uint32_t rbEn, rbCon1, targetHw;
  if (!Core || !Core->Initialized) return MTK_DISP_PWM_RES_INVALID_ARG;

  /* Safety restore: even if previously faulted, try to put boot baseline back ON
   * so driver unload/D0Exit never traps the tablet on a dark screen. */
  Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_CON_0_OFF, Core->BootCon0);
  Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_CON_1_OFF, Core->BootCon1);
  PwmCommitPulse(&Core->Io);
  Core->Io.Write32(Core->Io.Ctx, MTK_DISP_PWM_EN_OFF, Core->BootEn | MTK_DISP_PWM_EN_MASK);
  PwmCommitPulse(&Core->Io);

  PwmRefreshSnapshot(Core);
  rbEn = Core->LastEn;
  rbCon1 = Core->LastCon1;
  targetHw = (Core->BootCon1 & MTK_DISP_PWM_CON1_HW_MASK) >> MTK_DISP_PWM_CON1_HW_SHIFT;
  if ((rbEn & MTK_DISP_PWM_EN_MASK) == 0U ||
      ((rbCon1 & MTK_DISP_PWM_CON1_HW_MASK) >> MTK_DISP_PWM_CON1_HW_SHIFT) != targetHw) {
    return MTK_DISP_PWM_RES_READBACK_ERROR;
  }
  Core->PowerState = 1U;
  Core->EffectiveDutyRaw = targetHw;
  Core->Faulted = 0U;
  return MTK_DISP_PWM_RES_OK;
}
