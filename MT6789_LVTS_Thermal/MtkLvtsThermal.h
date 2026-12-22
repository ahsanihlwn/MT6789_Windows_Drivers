/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_LVTS_THERMAL_H
#define MTK_LVTS_THERMAL_H

#include <stdint.h>

/* Stock LVTS controller 2 and converted GPU1/GPU2 channels. The clock is
   shared with the board's INFRA provider and queried through firmware. */
#define MTK_LVTS_BASE      0x1100B200U
#define MTK_LVTS_LENGTH    0x100U
#define MTK_LVTS_MONITOR   0x000U
#define MTK_LVTS_EDATA2    0x054U
#define MTK_LVTS_EDATA1    0x058U
#define MTK_LVTS_SAMPLE2   0x090U
#define MTK_LVTS_SAMPLE1   0x094U
#define MTK_LVTS_CLOCK     0x0E4U
#define MTK_LVTS_GATE      0x400U
#define MTK_LVTS_VALID     0x10000U
#define MT6789_GPU_PASSIVE_MC     85000
#define MT6789_GPU_RESUME_MC      83000

static inline int32_t
MtkLvtsThermalMilliC (uint32_t Golden, uint32_t Sample)
{
  uint32_t Raw = Sample & 0xFFFFU;
  if (Golden == 0 || Golden >= 0xFF || Sample == UINT32_MAX ||
      (Sample & MTK_LVTS_VALID) == 0 || Raw == 0) {
    return INT32_MIN;
  }
  uint64_t Delta = (250460ULL * Raw + 16383U) >> 14;
  return (int32_t)(Golden * 500U + 250460U) - (int32_t)Delta;
}

/* Boost cools back in below the stock hysteresis point. An invalid or
   expired sample closes the gate, and an unchanged cached sample cannot
   extend its own lifetime. */
static inline uint64_t
MT6789GpuBoostDeadline (uint64_t Previous, uint64_t Now, uint64_t SampleQpc,
                        uint64_t MaxAge, int32_t FirstMc, int32_t SecondMc)
{
  if (SampleQpc == 0 || SampleQpc > Now || Now - SampleQpc >= MaxAge ||
      MaxAge > UINT64_MAX - SampleQpc || FirstMc == INT32_MIN || SecondMc == INT32_MIN) {
    return 0;
  }
  const int32_t Ceiling = Previous > Now ? MT6789_GPU_PASSIVE_MC : MT6789_GPU_RESUME_MC;
  return FirstMc < Ceiling && SecondMc < Ceiling ? SampleQpc + MaxAge : 0;
}

#endif
