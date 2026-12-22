/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding C99 MT6789 Hardware JPEG Encoder Core (jpgenc@17030000).
 * Zero OS/WDK dependencies; compiles for ARM64 KMDF and host UBSan tests.
 */
#ifndef MTK_JPGENC_CORE_H_
#define MTK_JPGENC_CORE_H_

#include "MtkJpgEncRegs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  void *Ctx;
  uint32_t (*Read32)(void *Ctx, MTK_JPG_BANK Bank, uint32_t Offset);
  void (*Write32)(void *Ctx, MTK_JPG_BANK Bank, uint32_t Offset, uint32_t Value);
  void (*Barrier)(void *Ctx);
} MTK_JPG_MMIO_OPS;

typedef struct {
  uint32_t Width;
  uint32_t Height;
  uint32_t MemStride;        /* Luma memory stride in bytes (0 = auto) */
  MTK_JPG_FMT Format;
  uint8_t Quality;           /* 1..100 (mapped via stock 15-entry LUT) */
  bool EnableExif;
  uint8_t RestartInterval;   /* 0 = disabled */
  bool Use34BitDma;          /* false for < 4 GiB physical DMA on MT6789 */
  uint64_t SrcLumaPa;
  uint64_t SrcChromaPa;      /* Required for NV12/NV21 */
  uint64_t DstBitStreamPa;
  uint32_t DstBufferBytes;
  uint32_t ExifOffsetBytes;  /* Usually 0 */
} MTK_JPG_ENC_JOB;

typedef struct {
  uint32_t BlkNum;
  uint32_t ImgStride;
  uint32_t MemStride;
  uint8_t HwQualityReg;
} MTK_JPG_ENC_PLAN;

typedef struct {
  bool Done;
  bool Stalled;
  uint32_t RawStatus;
  uint32_t EncodedBytes;
} MTK_JPG_ENC_RESULT;

/* Map standard 1..100 JPEG quality to MT6789 hardware Q-table register value. */
uint8_t MtkJpgEncMapQuality(uint8_t Quality);

/* Validate job parameters and compute exact hardware block count & strides. */
bool MtkJpgEncPlanJob(const MTK_JPG_ENC_JOB *Job, MTK_JPG_ENC_PLAN *OutPlan);

/* Ungate VENC_GCON LARB+JPGENC clocks and bypass SMI_LARB7 ports 9..12 (MMU_EN=0). */
bool MtkJpgEncPrepareBus(const MTK_JPG_MMIO_OPS *Ops);

/* Hardware reset sequence (matches mtk_jpeg_enc_reset). */
bool MtkJpgEncReset(const MTK_JPG_MMIO_OPS *Ops);

/* Program all job registers and kick hardware JPEG encoding (non-blocking). */
bool MtkJpgEncSubmitJob(const MTK_JPG_MMIO_OPS *Ops, const MTK_JPG_ENC_JOB *Job);

/* Acknowledge JPEG_ENC_INT_STS and return completion status + exact byte size. */
bool MtkJpgEncHandleIrq(const MTK_JPG_MMIO_OPS *Ops, MTK_JPG_ENC_RESULT *OutResult);

#ifdef __cplusplus
}
#endif

#endif /* MTK_JPGENC_CORE_H_ */
