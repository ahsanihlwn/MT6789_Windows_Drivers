/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MT6789 DISP_PWM0 (0x1100E000) backlight controller core.
 * Derived directly from stock MT6789 pwm-mtk-disp.ko (mt6799_pwm_data),
 * leds-mtk-pwm.ko, dtbo.img fragment@15, and observed live MT6789 registers.
 *
 * Includes perceptual gamma-2.0 brightness mapping and integer cubic ease-out
 * ramp state machine so all display adapters (Mali WDDM, MSBDA, or Windows
 * console power transitions) receive smooth, hardware-level backlight easing.
 */
#ifndef MTK_DISP_PWM_CORE_H_
#define MTK_DISP_PWM_CORE_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MT6789 DISP_PWM0 register offsets (base 0x1100E000, size 0x1000) */
#define MTK_DISP_PWM_EN_OFF         0x00U
#define MTK_DISP_PWM_COMMIT_OFF     0x0CU
#define MTK_DISP_PWM_CON_0_OFF      0x18U
#define MTK_DISP_PWM_CON_1_OFF      0x1CU

#define MTK_DISP_PWM_EN_MASK        0x00000001U
#define MTK_DISP_PWM_COMMIT_MASK    0x00000001U
#define MTK_DISP_PWM_CON0_DIV_SHIFT 16U
#define MTK_DISP_PWM_CON0_DIV_MASK  0x03FF0000U /* bits [25:16], preserve & 0xFC00FFFF */
#define MTK_DISP_PWM_CON0_PRESERVE  0xFC00FFFFU

#define MTK_DISP_PWM_CON1_PER_MASK  0x00000FFFU /* bits [11:0] period */
#define MTK_DISP_PWM_CON1_HW_SHIFT  16U
#define MTK_DISP_PWM_CON1_HW_MASK   0x1FFF0000U /* bits [28:16] high_width */
#define MTK_DISP_PWM_CON1_PRESERVE  0xE000F000U

/* Wait >= 3 PWM periods (3 * 39.4 us = 118 us -> 150 us) after high_width=0 + COMMIT
 * before clearing DISP_PWM_EN so the hardware output pin finishes its cycle and
 * settles solidly at 0V LOW instead of freezing mid-HIGH. */
#define MTK_DISP_PWM_OFF_SETTLE_US  150U

/* Default smooth easing timings (125 Hz / 8 ms step, cubic ease-out in perceptual space) */
#define MTK_DISP_PWM_DEFAULT_MIN_DUTY 10U
#define MTK_DISP_PWM_RAMP_TICK_MS     8U
#define MTK_DISP_PWM_RAMP_MIN_MS      100U
#define MTK_DISP_PWM_RAMP_MAX_MS      280U
#define MTK_DISP_PWM_RAMP_DIM_MS      320U
#define MTK_DISP_PWM_RAMP_OFF_MS      180U
#define MTK_DISP_PWM_RAMP_WAKE_MS     220U

typedef enum _MTK_DISP_PWM_RESULT {
  MTK_DISP_PWM_RES_OK             = 0,
  MTK_DISP_PWM_RES_INVALID_ARG    = -1,
  MTK_DISP_PWM_RES_BAD_BASELINE   = -2,
  MTK_DISP_PWM_RES_READBACK_ERROR = -3,
  MTK_DISP_PWM_RES_FAULTED        = -4
} MTK_DISP_PWM_RESULT;

typedef struct _MTK_DISP_PWM_IO {
  uint32_t (*Read32)(void *Ctx, uint32_t Offset);
  void     (*Write32)(void *Ctx, uint32_t Offset, uint32_t Value);
  void     (*DelayUs)(void *Ctx, uint32_t Us);
  void     *Ctx;
} MTK_DISP_PWM_IO;

typedef struct _MTK_DISP_PWM_CORE {
  MTK_DISP_PWM_IO Io;
  uint32_t Initialized;
  uint32_t Faulted;

  /* Captured boot hardware baseline */
  uint32_t BootEn;
  uint32_t BootCon0;
  uint32_t BootCon1;
  uint32_t PeriodRaw;
  uint32_t ClkDivRaw;

  /* Current logical & hardware state */
  uint32_t PowerState;          /* 0=OFF, 1=ON, 2=DIM */
  uint32_t BrightnessPermille;  /* Requested level, including explicit zero. */
  uint32_t EffectiveDutyRaw;    /* Programmed high_width */
  uint32_t LastEn;
  uint32_t LastCon0;
  uint32_t LastCon1;
  uint32_t Transitions;
} MTK_DISP_PWM_CORE;

/* Perceptual ease-out ramp state (all coordinates in 0..1000 perceptual permille) */
typedef struct _MTK_DISP_PWM_RAMP {
  uint32_t Active;
  uint32_t StartPerceptual;     /* 0..1000 */
  uint32_t CurrentPerceptual;   /* 0..1000 live eased position */
  uint32_t TargetPerceptual;    /* 0..1000 */
  uint32_t TargetPowerState;    /* 0=OFF, 1=ON, 2=DIM */
  uint32_t TargetBrightnessPermille;
  uint32_t TargetDutyRaw;
  uint32_t MinDutyRaw;
  uint32_t AllowBelowMin;       /* 1 when fading to/from OFF (steps cleanly down to 1 -> 0) */
  uint32_t DurationMs;
  uint64_t StartTime100ns;
  uint32_t StepsApplied;
} MTK_DISP_PWM_RAMP;

int MtkDispPwmInit(MTK_DISP_PWM_CORE *Core, const MTK_DISP_PWM_IO *Io);

/* Perceptual gamma-2.0 forward & inverse mapping */
uint32_t MtkDispPwmCalcEffectivePermille(uint32_t BrightnessPermille,
                                         uint32_t PowerState,
                                         uint32_t DimPercent);

uint32_t MtkDispPwmPerceptualToDuty(uint32_t PeriodRaw,
                                    uint32_t PerceptualPermille,
                                    uint32_t MinDutyRaw,
                                    int AllowBelowMin);

uint32_t MtkDispPwmDutyToPermille(uint32_t PeriodRaw,
                                  uint32_t DutyRaw,
                                  uint32_t MinDutyRaw);

uint32_t MtkDispPwmCalcDuty(uint32_t PeriodRaw,
                            uint32_t BrightnessPermille,
                            uint32_t PowerState,
                            uint32_t DimPercent,
                            uint32_t MinDutyRaw);

/* Cubic ease-out curve: maps progress [0..1000] -> eased [0..1000] */
uint32_t MtkDispPwmEaseOutCubic(uint32_t ElapsedMs, uint32_t DurationMs);

/* Adaptive duration selector (ms) for brightness drag/jump/DIM/OFF/wake */
uint32_t MtkDispPwmCalcRampDurationMs(uint32_t FromPerceptual,
                                      uint32_t ToPerceptual,
                                      uint32_t FromPowerState,
                                      uint32_t ToPowerState);

/* Low-level hardware duty write (0 executes full MT6789 OFF sequence; >0 enables/updates) */
int MtkDispPwmWriteDutyRaw(MTK_DISP_PWM_CORE *Core, uint32_t DutyRaw, int ForceWrite);

/* Immediate target apply (used for FORCE_REAPPLY, SetScanout(UNAVAILABLE), D0Exit) */
int MtkDispPwmApply(MTK_DISP_PWM_CORE *Core,
                    uint32_t TargetPowerState,
                    uint32_t BrightnessPermille,
                    uint32_t DimPercent,
                    uint32_t MinDutyRaw,
                    int ForceReapply);

/* Smooth retargetable ramp API:
 * - MtkDispPwmRampBegin updates logical target immediately & arms/retargets ramp.
 *   Returns 1 if ramp is active (caller should schedule timer), 0 if already at target, <0 on error.
 * - MtkDispPwmRampStep advances hardware duty for Now100ns.
 *   Returns 1 if still active (re-arm timer), 0 if finished, <0 on error. */
int MtkDispPwmRampBegin(MTK_DISP_PWM_CORE *Core,
                        MTK_DISP_PWM_RAMP *Ramp,
                        uint32_t TargetPowerState,
                        uint32_t BrightnessPermille,
                        uint32_t DimPercent,
                        uint32_t MinDutyRaw,
                        uint64_t Now100ns);

int MtkDispPwmRampStep(MTK_DISP_PWM_CORE *Core,
                       MTK_DISP_PWM_RAMP *Ramp,
                       uint64_t Now100ns);

int MtkDispPwmRestoreBaseline(MTK_DISP_PWM_CORE *Core);

#ifdef __cplusplus
}
#endif

#endif /* MTK_DISP_PWM_CORE_H_ */
