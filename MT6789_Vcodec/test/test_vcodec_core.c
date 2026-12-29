/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host Unit Test Suite for Freestanding MT6789 Vcodec Core (MtkVcodecCore.c).
 * Compile with GCC/Clang -Wall -Wextra -Werror -fsanitize=address,undefined.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../VcodecCore/MtkVcodecCore.h"

typedef struct {
  uint32_t VdecMem[MTK_VCODEC_LEN_VDEC_WIN / 4u];
  uint32_t VencGcon[MTK_VCODEC_LEN_VENC_GCON / 4u];
  uint32_t Larb7[MTK_VCODEC_LEN_SMI_LARB7 / 4u];
  uint32_t VencSys[MTK_VCODEC_LEN_VENC_SYS / 4u];
  uint32_t VencAckLog[16];
  uint32_t VencAckCount;
  uint32_t VdecIrqWriteLog[8];
  uint32_t VdecIrqWriteCount;
  uint32_t VldPollCalls;
} MOCK_HW;

static uint32_t MockRead32(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Off) {
  MOCK_HW *hw = (MOCK_HW *)Ctx;
  assert((Off & 3u) == 0u);
  switch (Bank) {
    case MTK_VCODEC_BANK_VDEC_WIN:
      assert(Off < MTK_VCODEC_LEN_VDEC_WIN);
      if (Off == VDEC_OFF_VLD + VDEC_VLD_POLL_F4) {
        hw->VldPollCalls++;
        if (hw->VldPollCalls >= 3u) {
          hw->VdecMem[Off / 4u] |= 1u; /* Hardware finishes reset poll */
        }
      }
      return hw->VdecMem[Off / 4u];
    case MTK_VCODEC_BANK_VENC_GCON:
      assert(Off < MTK_VCODEC_LEN_VENC_GCON);
      return hw->VencGcon[Off / 4u];
    case MTK_VCODEC_BANK_SMI_LARB7:
      assert(Off < MTK_VCODEC_LEN_SMI_LARB7);
      return hw->Larb7[Off / 4u];
    case MTK_VCODEC_BANK_VENC_SYS:
      assert(Off < MTK_VCODEC_LEN_VENC_SYS);
      return hw->VencSys[Off / 4u];
    default:
      assert(0);
      return 0u;
  }
}

static void MockWrite32(void *Ctx, MTK_VCODEC_BANK Bank, uint32_t Off, uint32_t Val) {
  MOCK_HW *hw = (MOCK_HW *)Ctx;
  assert((Off & 3u) == 0u);
  switch (Bank) {
    case MTK_VCODEC_BANK_VDEC_WIN:
      assert(Off < MTK_VCODEC_LEN_VDEC_WIN);
      /* Emulate active-high setclr_inv on VDEC_GCON */
      if (Off == VDEC_OFF_GCON + VDEC_GCON_VDEC_SET) {
        hw->VdecMem[Off / 4u] |= Val;
      } else if (Off == VDEC_OFF_GCON + VDEC_GCON_VDEC_CLR) {
        hw->VdecMem[(VDEC_OFF_GCON + VDEC_GCON_VDEC_SET) / 4u] &= ~Val;
      } else if (Off == VDEC_OFF_GCON + VDEC_GCON_LARB_SET) {
        hw->VdecMem[Off / 4u] |= Val;
      } else if (Off == VDEC_OFF_GCON + VDEC_GCON_LARB_CLR) {
        hw->VdecMem[(VDEC_OFF_GCON + VDEC_GCON_LARB_SET) / 4u] &= ~Val;
      } else if (Off == VDEC_OFF_GCON + VDEC_GCON_LAT_SET) {
        hw->VdecMem[Off / 4u] |= Val;
      } else if (Off == VDEC_OFF_GCON + VDEC_GCON_LAT_CLR) {
        hw->VdecMem[(VDEC_OFF_GCON + VDEC_GCON_LAT_SET) / 4u] &= ~Val;
      } else {
        if (Off == VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG && hw->VdecIrqWriteCount < 8u) {
          hw->VdecIrqWriteLog[hw->VdecIrqWriteCount++] = Val;
        }
        hw->VdecMem[Off / 4u] = Val;
      }
      break;
    case MTK_VCODEC_BANK_VENC_GCON:
      assert(Off < MTK_VCODEC_LEN_VENC_GCON);
      /* Emulate active-high setclr_inv on VENC_GCON (SET=0x4 enables, CLR=0x8 disables) */
      if (Off == VENC_GCON_CG_SET) {
        hw->VencGcon[VENC_GCON_CG_CON / 4u] |= Val;
      } else if (Off == VENC_GCON_CG_CLR) {
        hw->VencGcon[VENC_GCON_CG_CON / 4u] &= ~Val;
      } else {
        hw->VencGcon[Off / 4u] = Val;
      }
      break;
    case MTK_VCODEC_BANK_SMI_LARB7:
      assert(Off < MTK_VCODEC_LEN_SMI_LARB7);
      hw->Larb7[Off / 4u] = Val;
      break;
    case MTK_VCODEC_BANK_VENC_SYS:
      assert(Off < MTK_VCODEC_LEN_VENC_SYS);
      if (Off == VENC_SYS_IRQ_ACK && hw->VencAckCount < 16u) {
        hw->VencAckLog[hw->VencAckCount++] = Val;
        hw->VencSys[VENC_SYS_IRQ_STATUS / 4u] &= ~Val;
      } else {
        hw->VencSys[Off / 4u] = Val;
      }
      break;
    default:
      assert(0);
      break;
  }
}

static void TestClocksAndLarbBypass(void) {
  static MOCK_HW hw;
  memset(&hw, 0, sizeof(hw));
  /* Seed JPGENC clock ON + LARB4/LARB7 MMU_EN=1 on all ports */
  hw.VencGcon[VENC_GCON_CG_CON / 4u] = VENC_GCON_CG_JPGENC_BIT;
  for (uint32_t p = 0u; p < MTK_SMI_LARB4_VDEC_PORTS; ++p) {
    hw.VdecMem[(VDEC_OFF_SMI_LARB4 + MTK_SMI_LARB_NON_SEC_CON(p)) / 4u] = 1u;
  }
  for (uint32_t p = 0u; p < 13u; ++p) {
    hw.Larb7[MTK_SMI_LARB_NON_SEC_CON(p) / 4u] = 1u;
  }

  MTK_VCODEC_MMIO_OPS ops = { &hw, MockRead32, MockWrite32, NULL, NULL };

  assert(MtkVcodecClockSet(&ops, MTK_VCODEC_ENGINE_BOTH, true));
  assert(hw.VdecMem[(VDEC_OFF_GCON + VDEC_GCON_VDEC_SET) / 4u] == VDEC_GCON_ENG_MASK);
  assert(hw.VdecMem[(VDEC_OFF_GCON + VDEC_GCON_LARB_SET) / 4u] == VDEC_GCON_LARB_MASK);
  assert(hw.VdecMem[(VDEC_OFF_GCON + VDEC_GCON_LAT_SET) / 4u]  == VDEC_GCON_ENG_MASK);
  /* Verify active-high setclr_inv enabled VENC bits while preserving JPGENC bit */
  assert(hw.VencGcon[VENC_GCON_CG_CON / 4u] == (VENC_GCON_VENC_MASK | VENC_GCON_CG_JPGENC_BIT));

  assert(MtkVcodecConfigureLarbBypass(&ops, MTK_VCODEC_ENGINE_BOTH));
  MTK_VCODEC_HW_SNAPSHOT snap;
  assert(MtkVcodecProbeSnapshot(&ops, &snap));
  assert(snap.Larb4BypassMask == 0x0FFFu);
  assert(snap.Larb7BypassMask == 0x01FFu);
  /* Verify JPGENC ports 9..12 on LARB7 were NOT touched */
  assert(hw.Larb7[MTK_SMI_LARB_NON_SEC_CON(9u) / 4u] == 1u);

  /* Gate OFF: VDEC & VENC clocks off, JPGENC bit still untouched */
  assert(MtkVcodecClockSet(&ops, MTK_VCODEC_ENGINE_BOTH, false));
  assert(hw.VdecMem[(VDEC_OFF_GCON + VDEC_GCON_VDEC_SET) / 4u] == 0u);
  assert(hw.VencGcon[VENC_GCON_CG_CON / 4u] == VENC_GCON_CG_JPGENC_BIT);
  printf("[PASS] TestClocksAndLarbBypass\n");
}

static void TestVdecResetAndIrq(void) {
  static MOCK_HW hw;
  memset(&hw, 0, sizeof(hw));
  hw.VdecMem[(VDEC_OFF_VLD + VDEC_VLD_POLL_F4) / 4u] = 0x00008000u; /* triggers poll loop */
  hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_CFG_00) / 4u] = 0xAA400005u;

  MTK_VCODEC_MMIO_OPS ops = { &hw, MockRead32, MockWrite32, NULL, NULL };
  bool timedOut = true;
  assert(MtkVdecResetAndInitH264(&ops, &timedOut));
  assert(!timedOut);
  assert(hw.VldPollCalls >= 3u);
  assert(hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_CFG_00) / 4u] == 0xAA401FF0u + 0x00800000u);
  assert(hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_CFG_160) / 4u] == 0x0065FF10u);
  assert(hw.VdecMem[(VDEC_OFF_VLD + VDEC_VLD_RST_108) / 4u] == 0u);

  /* Spurious IRQ (bit 16 = 0) must return false */
  MTK_VDEC_IRQ_RESULT ir;
  hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG) / 4u] = 0x00000001u;
  assert(!MtkVdecHandleIrq(&ops, &ir));

  /* Real VDEC decode done IRQ (bit 16 = 1) */
  hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG) / 4u] = VDEC_IRQ_STATUS_DEC_SUCCESS | 0x01u;
  hw.VdecMem[(VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_PIC_278) / 4u] = 0x80000001u;
  hw.VdecMem[(VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_ERR_280) / 4u] = 0x000000FFu;
  hw.VdecMem[(VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_ERR_284) / 4u] = 0x00000000u;
  assert(MtkVdecHandleIrq(&ops, &ir));
  assert(ir.DecSuccess && ir.PicComplete && ir.AvcVldErrMask == 0u);
  assert(hw.VdecIrqWriteCount == 2u);
  assert((hw.VdecIrqWriteLog[0] & 0x11u) == 0x11u);
  assert((hw.VdecIrqWriteLog[1] & 0x10u) == 0x00u);
  printf("[PASS] TestVdecResetAndIrq\n");
}

static void TestVencResetAndIrqOrder(void) {
  static MOCK_HW hw;
  memset(&hw, 0, sizeof(hw));
  MTK_VCODEC_MMIO_OPS ops = { &hw, MockRead32, MockWrite32, NULL, NULL };

  assert(MtkVencReset(&ops));
  assert(hw.VencSys[VENC_SYS_SW_RESET_A8 / 4u] == 1u);

  /* Simulate SPS + PPS + FRM + SLICE interrupts active simultaneously */
  hw.VencSys[VENC_SYS_IRQ_STATUS / 4u] = VENC_IRQ_FRM_DONE | VENC_IRQ_SPS_DONE |
                                         VENC_IRQ_PPS_DONE | VENC_IRQ_SLICE_DONE;
  hw.VencSys[VENC_SYS_BS_BYTE_CNT / 4u] = 12345u;

  MTK_VENC_IRQ_RESULT vr;
  assert(MtkVencHandleIrq(&ops, &vr));
  assert(vr.FrameDone && vr.SpsDone && vr.PpsDone && vr.SliceDone);
  assert(vr.BitstreamBytes == 12345u);
  /* Exact stock clean_irq_status clear order: 0x10 -> 0x20 -> 0x01 -> 0x80 */
  assert(hw.VencAckCount == 4u);
  assert(hw.VencAckLog[0] == VENC_IRQ_SPS_DONE);
  assert(hw.VencAckLog[1] == VENC_IRQ_PPS_DONE);
  assert(hw.VencAckLog[2] == VENC_IRQ_FRM_DONE);
  assert(hw.VencAckLog[3] == VENC_IRQ_SLICE_DONE);
  assert(hw.VencSys[VENC_SYS_IRQ_STATUS / 4u] == 0u);
  printf("[PASS] TestVencResetAndIrqOrder\n");
}

static void TestDmaBoundsAndBatchAllowlist(void) {
  static MOCK_HW hw;
  memset(&hw, 0, sizeof(hw));
  MTK_VCODEC_MMIO_OPS ops = { &hw, MockRead32, MockWrite32, NULL, NULL };

  /* DMA bounds checks (<4 GiB, alignment, overflow) */
  assert(MtkVcodecValidateJobDma(0x80000000ULL, 0x00400000u, 0xFFFu));
  assert(!MtkVcodecValidateJobDma(0ULL, 4096u, 0xFFFu));
  assert(!MtkVcodecValidateJobDma(0x80000004ULL, 4096u, 0xFFFu));
  assert(!MtkVcodecValidateJobDma(0xFFFFF000ULL, 8192u, 0xFFFu)); /* crosses 4 GiB */
  assert(!MtkVcodecValidateJobDma(0x100000000ULL, 4096u, 0xFFFu)); /* >= 4 GiB */

  /* Raw batch MUST reject SMI_LARB4 and VDEC_GCON writes atomically before any write */
  MTK_VCODEC_REG_OP badBatch[2] = {
    { VDEC_OFF_MISC + VDEC_MISC_CFG_160, 0xDEADBEEFu, 0u, MTK_VCODEC_REG_OP_WRITE },
    { VDEC_OFF_SMI_LARB4 + 0x380u,       0x00000001u, 0u, MTK_VCODEC_REG_OP_WRITE }
  };
  assert(!MtkVcodecExecuteRegBatch(&ops, MTK_VCODEC_ENGINE_VDEC, badBatch, 2u));
  assert(hw.VdecMem[(VDEC_OFF_MISC + VDEC_MISC_CFG_160) / 4u] == 0u); /* Atomic reject! */

  /* Valid batch inside VENC_SYS (WRITE + RMW + POLL + READ) */
  MTK_VCODEC_REG_OP goodVenc[4] = {
    { VENC_SYS_PIC_SIZE, 0x04380780u, 0u,          MTK_VCODEC_REG_OP_WRITE },
    { VENC_SYS_PIC_SIZE, 0x0000000Fu, 0x000000FFu, MTK_VCODEC_REG_OP_RMW   },
    { VENC_SYS_PIC_SIZE, 0x0000000Fu, 0x000000FFu, MTK_VCODEC_REG_OP_POLL  },
    { VENC_SYS_PIC_SIZE, 0u,          0u,          MTK_VCODEC_REG_OP_READ  }
  };
  assert(MtkVcodecExecuteRegBatch(&ops, MTK_VCODEC_ENGINE_VENC, goodVenc, 4u));
  assert(goodVenc[3].Value == 0x0438070Fu);

  /* Confirm AV1 bit 6 is explicitly ZERO in MT6789 capabilities */
  assert((MTK_VCODEC_CAP_MT6789_ALL & (1u << 6)) == 0u);
  printf("[PASS] TestDmaBoundsAndBatchAllowlist\n");
}

int main(void) {
  TestClocksAndLarbBypass();
  TestVdecResetAndIrq();
  TestVencResetAndIrqOrder();
  TestDmaBoundsAndBatchAllowlist();
  printf("ALL_MTK_VCODEC_CORE_TESTS_PASSED\n");
  return 0;
}
