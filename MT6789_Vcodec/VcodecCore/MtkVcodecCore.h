/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding C99 MT6789 VDEC + VENC Hardware Core Interface.
 */
#ifndef MTK_VCODEC_CORE_H_
#define MTK_VCODEC_CORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "MtkVcodecRegs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  MTK_VCODEC_ENGINE_NONE = 0,
  MTK_VCODEC_ENGINE_VDEC = 1,
  MTK_VCODEC_ENGINE_VENC = 2,
  MTK_VCODEC_ENGINE_BOTH = 3
} MTK_VCODEC_ENGINE_MASK;

typedef struct {
  void     *Ctx;
  uint32_t (*Read32)(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Offset);
  void     (*Write32)(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Offset, uint32_t Value);
  void     (*Barrier)(void *Ctx);
  void     (*DelayUs)(void *Ctx, uint32_t Microseconds);
} MTK_VCODEC_MMIO_OPS;

typedef struct {
  uint32_t MiscIrqStatus;
  uint32_t AvcVldFin274;
  uint32_t AvcVldPic278;
  uint32_t AvcVldErrMask;
  bool     DecSuccess;
  bool     PicComplete;
} MTK_VDEC_IRQ_RESULT;

typedef struct {
  uint32_t RawStatus;
  uint32_t ClearedMask;
  uint32_t BitstreamBytes;
  bool     FrameDone;
  bool     SpsDone;
  bool     PpsDone;
  bool     SliceDone;
} MTK_VENC_IRQ_RESULT;

typedef struct {
  uint32_t VdecGconVdecSta;
  uint32_t VdecGconLarbSta;
  uint32_t VdecGconLatSta;
  uint32_t VdecMiscIrqReg;
  uint32_t VdecAvcVldErr270;
  uint32_t VdecAvcVldPic278;
  uint32_t VencGconCgCon;
  uint32_t VencIrqStatus;
  uint32_t VencSwResetReg;
  uint32_t Larb4BypassMask; /* bit p = 1 if SMI_LARB4 port p MMU_EN == 0 */
  uint32_t Larb7BypassMask; /* bit p = 1 if SMI_LARB7 port p MMU_EN == 0 */
} MTK_VCODEC_HW_SNAPSHOT;

/* Register batch ops for allowlisted hardware codec jobs */
#define MTK_VCODEC_REG_OP_READ   0u
#define MTK_VCODEC_REG_OP_WRITE  1u
#define MTK_VCODEC_REG_OP_RMW    2u /* (Read & ~Mask) | (Value & Mask) */
#define MTK_VCODEC_REG_OP_POLL   3u /* Poll (Read & Mask) == Value (up to 4096 iters) */

typedef struct {
  uint32_t Offset;
  uint32_t Value;  /* Input value for WRITE/RMW/POLL-expected, output value for READ/POLL */
  uint32_t Mask;   /* Bitmask for RMW and POLL */
  uint32_t Op;     /* MTK_VCODEC_REG_OP_* */
} MTK_VCODEC_REG_OP;

#define MTK_VCODEC_MAX_BATCH_OPS 256u

bool MtkVcodecClockSet(const MTK_VCODEC_MMIO_OPS *Ops, uint32_t EngineMask, bool Enable);
bool MtkVcodecConfigureLarbBypass(const MTK_VCODEC_MMIO_OPS *Ops, uint32_t EngineMask);

bool MtkVdecSafeBreak(const MTK_VCODEC_MMIO_OPS *Ops);
bool MtkVdecResetAndInitH264(const MTK_VCODEC_MMIO_OPS *Ops, bool *OutTimedOut);
bool MtkVdecHandleIrq(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VDEC_IRQ_RESULT *OutResult);

bool MtkVencReset(const MTK_VCODEC_MMIO_OPS *Ops);
bool MtkVencHandleIrq(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VENC_IRQ_RESULT *OutResult);

bool MtkVcodecProbeSnapshot(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VCODEC_HW_SNAPSHOT *OutSnap);

bool MtkVcodecValidateJobDma(uint64_t PhysAddr, uint32_t ByteLength, uint32_t AlignMask);
bool MtkVcodecValidateRegOp(uint32_t Engine, uint32_t Offset, bool IsWrite);
bool MtkVcodecExecuteRegBatch(const MTK_VCODEC_MMIO_OPS *Ops, uint32_t Engine,
                              MTK_VCODEC_REG_OP *Batch, uint32_t Count);

#ifdef __cplusplus
}
#endif

#endif /* MTK_VCODEC_CORE_H_ */
