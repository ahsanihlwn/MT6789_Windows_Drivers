/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding C99 MT6789 VDEC + VENC Hardware Core Implementation.
 * Zero OS/CRT dependencies; compiles identically in Windows KMDF, UEFI,
 * and host GCC/Clang ASan/UBSan test suites.
 */
#include "MtkVcodecCore.h"

static inline void VcdBarrier(const MTK_VCODEC_MMIO_OPS *Ops) {
  if (Ops && Ops->Barrier) {
    Ops->Barrier(Ops->Ctx);
  }
}

static inline uint32_t VcdR32(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VCODEC_BANK Bank,
                              uint32_t Off) {
  uint32_t v = Ops->Read32(Ops->Ctx, Bank, Off);
  VcdBarrier(Ops);
  return v;
}

static inline void VcdW32(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VCODEC_BANK Bank,
                          uint32_t Off, uint32_t Val) {
  VcdBarrier(Ops);
  Ops->Write32(Ops->Ctx, Bank, Off, Val);
  VcdBarrier(Ops);
}

bool MtkVcodecClockSet(const MTK_VCODEC_MMIO_OPS *Ops, uint32_t EngineMask, bool Enable) {
  if (!Ops || !Ops->Write32 || (EngineMask & MTK_VCODEC_ENGINE_BOTH) == 0u) {
    return false;
  }

  /* Verified active-high setclr_inv polarity (clk-common.ko + clk-mt6789-vcodec.ko):
   *   Enable  -> write mask to SET register
   *   Disable -> write mask to CLR register */
  if ((EngineMask & MTK_VCODEC_ENGINE_VDEC) != 0u) {
    if (Enable) {
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_LARB_SET,
             VDEC_GCON_LARB_MASK);
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_VDEC_SET,
             VDEC_GCON_ENG_MASK);
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_LAT_SET,
             VDEC_GCON_ENG_MASK);
    } else {
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_LAT_CLR,
             VDEC_GCON_ENG_MASK);
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_VDEC_CLR,
             VDEC_GCON_ENG_MASK);
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_LARB_CLR,
             VDEC_GCON_LARB_MASK);
    }
  }

  if ((EngineMask & MTK_VCODEC_ENGINE_VENC) != 0u) {
    /* Only touch LARB (BIT0) | VENC (BIT4) | GALS (BIT28); leave JPGENC (BIT8) untouched */
    VcdW32(Ops, MTK_VCODEC_BANK_VENC_GCON,
           Enable ? VENC_GCON_CG_SET : VENC_GCON_CG_CLR,
           VENC_GCON_VENC_MASK);
  }

  return true;
}

bool MtkVcodecConfigureLarbBypass(const MTK_VCODEC_MMIO_OPS *Ops, uint32_t EngineMask) {
  if (!Ops || !Ops->Write32 || (EngineMask & MTK_VCODEC_ENGINE_BOTH) == 0u) {
    return false;
  }

  if ((EngineMask & MTK_VCODEC_ENGINE_VDEC) != 0u) {
    for (uint32_t port = 0u; port < MTK_SMI_LARB4_VDEC_PORTS; ++port) {
      VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN,
             VDEC_OFF_SMI_LARB4 + MTK_SMI_LARB_NON_SEC_CON(port), 0u);
    }
  }

  if ((EngineMask & MTK_VCODEC_ENGINE_VENC) != 0u) {
    for (uint32_t port = 0u; port < MTK_SMI_LARB7_VENC_PORTS; ++port) {
      VcdW32(Ops, MTK_VCODEC_BANK_SMI_LARB7, MTK_SMI_LARB_NON_SEC_CON(port), 0u);
    }
  }

  return true;
}

bool MtkVdecSafeBreak(const MTK_VCODEC_MMIO_OPS *Ops) {
  if (!Ops || !Ops->Read32 || !Ops->Write32) {
    return false;
  }
  /* Authentic H264_HAL_SafeBreak (libvcodecdrv_v3a.so @ 0x830bc..0x83128):
   * Drain active SMI/AXI bus requests before asserting VLD/GCON reset. */
  uint32_t v = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_SAFE_BREAK_100);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_SAFE_BREAK_100, v | 1u);
  bool drained = false;
  for (uint32_t i = 0u; i < 50000u; ++i) {
    uint32_t st = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_SAFE_BREAK_STA_104);
    if ((st & 0x11u) == 0x11u) {
      drained = true;
      break;
    }
    if (Ops->DelayUs && (i & 0xFFu) == 0xFFu) {
      Ops->DelayUs(Ops->Ctx, 1u);
    }
  }
  return drained;
}

bool MtkVdecResetAndInitH264(const MTK_VCODEC_MMIO_OPS *Ops, bool *OutTimedOut) {
  if (!Ops || !Ops->Read32 || !Ops->Write32) {
    return false;
  }
  if (OutTimedOut) {
    *OutTimedOut = false;
  }

  /* Authentic H264_HAL_ResetHW (libvcodecdrv_v3a.so @ 0x82edc..0x83044) */
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + 0x0000u, 1u);
  (void)VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + 0x0000u);

  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_F4, 0u);
  uint32_t poll_v = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_VLD + VDEC_VLD_POLL_F4);
  if ((poll_v & 0x00008000u) != 0u) {
    /* Stock loop polls up to 50,000 iterations waiting for bit 0 == 1 */
    bool done = false;
    for (uint32_t i = 0u; i < 50000u; ++i) {
      poll_v = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_VLD + VDEC_VLD_POLL_F4);
      if ((poll_v & 1u) != 0u) {
        done = true;
        break;
      }
      if (Ops->DelayUs && (i & 0xFFu) == 0xFFu) {
        Ops->DelayUs(Ops->Ctx, 1u);
      }
    }
    if (!done && OutTimedOut) {
      *OutTimedOut = true;
    }
  }

  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_VLD + VDEC_VLD_RST_108, 0x00000101u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_84, 2u);

  uint32_t misc0 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_00);
  misc0 = (misc0 & 0xFF400000u) | 0x00801FF0u;
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_00, misc0);
  (void)VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_00);

  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_C8, 0x0000FFF7u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_CC, 0x51E30182u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_178, 0xFFFFFE60u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_84, 2u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_VLD + VDEC_VLD_RST_108, 0u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_SYS_RST_18, 1u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_EC, 1u);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_04, 0x10u);

  /* Authentic H264_HAL_InitVDecHW (libvcodecdrv_v3a.so @ 0x82e58..0x82e68) */
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_CFG_160, 0x0065FF10u);
  return true;
}

bool MtkVdecHandleIrq(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VDEC_IRQ_RESULT *OutResult) {
  if (!Ops || !Ops->Read32 || !Ops->Write32 || !OutResult) {
    return false;
  }

  OutResult->MiscIrqStatus = 0u;
  OutResult->AvcVldFin274 = 0u;
  OutResult->AvcVldPic278 = 0u;
  OutResult->AvcVldErrMask = 0u;
  OutResult->DecSuccess = false;
  OutResult->PicComplete = false;

  const uint32_t sts = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG);
  OutResult->MiscIrqStatus = sts;
  if ((sts & VDEC_IRQ_STATUS_DEC_SUCCESS) == 0u) {
    return false;
  }

  /* Authentic mtk_vcodec_dec_irq_handler (mtk-vcodec-common.ko @ 0x1838..0x18ac):
   *   1. RMW VDEC_MISC+0xA4 |= (IRQ_CFG | IRQ_CLR) = 0x11
   *   2. RMW VDEC_MISC+0xA4 &= ~IRQ_CLR            = ~0x10 */
  uint32_t v = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG,
         v | VDEC_IRQ_CFG_EN | VDEC_IRQ_CLR);
  v = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG);
  VcdW32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG,
         v & ~VDEC_IRQ_CLR);

  /* Read diagnostic finish / error registers (H264_HAL_DecPicComplete / GetErrMsg) */
  OutResult->AvcVldFin274 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_FIN_274);
  OutResult->AvcVldPic278 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_PIC_278);
  const uint32_t err280 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_ERR_280);
  const uint32_t err284 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_ERR_284);
  OutResult->AvcVldErrMask = err280 & err284;
  OutResult->DecSuccess = true;
  OutResult->PicComplete = ((OutResult->AvcVldPic278 & 0x80000000u) != 0u);
  return true;
}

bool MtkVencReset(const MTK_VCODEC_MMIO_OPS *Ops) {
  if (!Ops || !Ops->Read32 || !Ops->Write32) {
    return false;
  }
  /* Authentic H264_ResetVENC (libvcodecdrv_v3a.so @ 0xb1f72..0xb1f94) */
  VcdW32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_SW_RESET_A8, 0u);
  (void)VcdR32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_SW_RESET_A8);
  VcdW32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_SW_RESET_A8, 1u);
  (void)VcdR32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_SW_RESET_A8);
  return true;
}

bool MtkVencHandleIrq(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VENC_IRQ_RESULT *OutResult) {
  if (!Ops || !Ops->Read32 || !Ops->Write32 || !OutResult) {
    return false;
  }

  OutResult->RawStatus = 0u;
  OutResult->ClearedMask = 0u;
  OutResult->BitstreamBytes = 0u;
  OutResult->FrameDone = false;
  OutResult->SpsDone = false;
  OutResult->PpsDone = false;
  OutResult->SliceDone = false;

  const uint32_t sts = VcdR32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_IRQ_STATUS);
  OutResult->RawStatus = sts;
  if ((sts & VENC_IRQ_ALL_KNOWN_MASK) == 0u) {
    return false;
  }

  /* Authentic clean_irq_status (mtk-vcodec-common.ko @ 0x13b4..0x1474):
   * Clear each active IRQ bit individually in exact stock order */
  static const uint32_t kClearOrder[7] = {
    VENC_IRQ_SPS_DONE,   /* 0x10 */
    VENC_IRQ_PPS_DONE,   /* 0x20 */
    VENC_IRQ_DRAM,       /* 0x08 */
    VENC_IRQ_FRM_DONE,   /* 0x01 */
    VENC_IRQ_PAUSE,      /* 0x02 */
    VENC_IRQ_SWITCH,     /* 0x04 */
    VENC_IRQ_SLICE_DONE  /* 0x80 */
  };
  uint32_t cleared = 0u;
  for (size_t i = 0u; i < 7u; ++i) {
    if ((sts & kClearOrder[i]) != 0u) {
      VcdW32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_IRQ_ACK, kClearOrder[i]);
      cleared |= kClearOrder[i];
    }
  }

  OutResult->ClearedMask = cleared;
  OutResult->FrameDone = ((sts & (VENC_IRQ_FRM_DONE | VENC_IRQ_SWITCH)) != 0u);
  OutResult->SpsDone   = ((sts & VENC_IRQ_SPS_DONE) != 0u);
  OutResult->PpsDone   = ((sts & VENC_IRQ_PPS_DONE) != 0u);
  OutResult->SliceDone = ((sts & VENC_IRQ_SLICE_DONE) != 0u);
  /* Always latch VENC_SYS_BS_BYTE_CNT (+0x0098) on any VENC IRQ (MT6789 silicon
   * raises status bit 2 = 0x04 with exact encoded byte count in +0x0098). */
  OutResult->BitstreamBytes = VcdR32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_BS_BYTE_CNT);
  return true;
}

bool MtkVcodecProbeSnapshot(const MTK_VCODEC_MMIO_OPS *Ops, MTK_VCODEC_HW_SNAPSHOT *OutSnap) {
  if (!Ops || !Ops->Read32 || !OutSnap) {
    return false;
  }

  OutSnap->VdecGconVdecSta = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_VDEC_SET);
  OutSnap->VdecGconLarbSta = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_LARB_SET);
  OutSnap->VdecGconLatSta  = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_GCON + VDEC_GCON_LAT_SET);
  OutSnap->VdecMiscIrqReg  = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_MISC + VDEC_MISC_IRQ_CFG);
  OutSnap->VdecAvcVldErr270 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_ERR_270);
  OutSnap->VdecAvcVldPic278 = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN, VDEC_OFF_AVC_VLD + VDEC_AVC_VLD_PIC_278);

  OutSnap->VencGconCgCon   = VcdR32(Ops, MTK_VCODEC_BANK_VENC_GCON, VENC_GCON_CG_CON);
  OutSnap->VencIrqStatus   = VcdR32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_IRQ_STATUS);
  OutSnap->VencSwResetReg  = VcdR32(Ops, MTK_VCODEC_BANK_VENC_SYS, VENC_SYS_SW_RESET_A8);

  uint32_t l4_mask = 0u;
  for (uint32_t p = 0u; p < MTK_SMI_LARB4_VDEC_PORTS; ++p) {
    uint32_t v = VcdR32(Ops, MTK_VCODEC_BANK_VDEC_WIN,
                        VDEC_OFF_SMI_LARB4 + MTK_SMI_LARB_NON_SEC_CON(p));
    if ((v & 1u) == 0u) {
      l4_mask |= (1u << p);
    }
  }
  OutSnap->Larb4BypassMask = l4_mask;

  uint32_t l7_mask = 0u;
  for (uint32_t p = 0u; p < MTK_SMI_LARB7_VENC_PORTS; ++p) {
    uint32_t v = VcdR32(Ops, MTK_VCODEC_BANK_SMI_LARB7, MTK_SMI_LARB_NON_SEC_CON(p));
    if ((v & 1u) == 0u) {
      l7_mask |= (1u << p);
    }
  }
  OutSnap->Larb7BypassMask = l7_mask;
  return true;
}

bool MtkVcodecValidateJobDma(uint64_t PhysAddr, uint32_t ByteLength, uint32_t AlignMask) {
  if (PhysAddr == 0ULL || ByteLength == 0u) {
    return false;
  }
  if ((PhysAddr & (uint64_t)AlignMask) != 0ULL) {
    return false;
  }
  const uint64_t end = PhysAddr + (uint64_t)ByteLength;
  if (end <= PhysAddr) {
    return false;
  }
  /* Strictly require < 4 GiB physical DMA (no 32-bit truncation / M4U bypass safe) */
  if (end > 0x100000000ULL) {
    return false;
  }
  return true;
}

bool MtkVcodecValidateRegOp(uint32_t Engine, uint32_t Offset, bool IsWrite) {
  if ((Offset & 3u) != 0u) {
    return false; /* All VDEC/VENC registers are 32-bit aligned */
  }
  if (Engine == MTK_VCODEC_ENGINE_VDEC) {
    /* Allow VDEC codec sub-blocks ONLY:
     *   VLD..MISC (0x20000..0x28FFF) and UFO/CRC (0x29800..0x2A7FF).
     * Strictly FORBID SMI_LARB4 (0x2E000) and VDEC_GCON (0x2F000) from raw batches! */
    if (Offset >= VDEC_OFF_VLD && Offset < 0x29000u) {
      return true;
    }
    if (Offset >= VDEC_OFF_UFO && Offset < 0x2A800u) {
      return true;
    }
    /* Allow read-only inspection of VDEC_BASE (0x00000..0x00FFF) */
    if (!IsWrite && Offset < 0x01000u) {
      return true;
    }
    return false;
  }
  if (Engine == MTK_VCODEC_ENGINE_VENC) {
    /* Allow VENC_SYS (0x0000..0x1FFC) ONLY; VENC_GCON & SMI_LARB7 are separate banks */
    return (Offset < MTK_VCODEC_LEN_VENC_SYS);
  }
  return false;
}

bool MtkVcodecExecuteRegBatch(const MTK_VCODEC_MMIO_OPS *Ops, uint32_t Engine,
                              MTK_VCODEC_REG_OP *Batch, uint32_t Count) {
  if (!Ops || !Ops->Read32 || !Ops->Write32 || !Batch || Count == 0u ||
      Count > MTK_VCODEC_MAX_BATCH_OPS) {
    return false;
  }
  if (Engine != MTK_VCODEC_ENGINE_VDEC && Engine != MTK_VCODEC_ENGINE_VENC) {
    return false;
  }

  /* Two-pass validation: reject entire batch before touching HW if ANY op is invalid */
  for (uint32_t i = 0u; i < Count; ++i) {
    if (Batch[i].Op > MTK_VCODEC_REG_OP_POLL) {
      return false;
    }
    bool isWrite = (Batch[i].Op == MTK_VCODEC_REG_OP_WRITE ||
                    Batch[i].Op == MTK_VCODEC_REG_OP_RMW);
    if (!MtkVcodecValidateRegOp(Engine, Batch[i].Offset, isWrite)) {
      return false;
    }
  }

  const MTK_VCODEC_BANK bank = (Engine == MTK_VCODEC_ENGINE_VDEC)
                                 ? MTK_VCODEC_BANK_VDEC_WIN
                                 : MTK_VCODEC_BANK_VENC_SYS;
  for (uint32_t i = 0u; i < Count; ++i) {
    if (Batch[i].Op == MTK_VCODEC_REG_OP_WRITE) {
      VcdW32(Ops, bank, Batch[i].Offset, Batch[i].Value);
    } else if (Batch[i].Op == MTK_VCODEC_REG_OP_READ) {
      Batch[i].Value = VcdR32(Ops, bank, Batch[i].Offset);
    } else if (Batch[i].Op == MTK_VCODEC_REG_OP_RMW) {
      uint32_t cur = VcdR32(Ops, bank, Batch[i].Offset);
      uint32_t nxt = (cur & ~Batch[i].Mask) | (Batch[i].Value & Batch[i].Mask);
      VcdW32(Ops, bank, Batch[i].Offset, nxt);
      Batch[i].Value = nxt;
    } else if (Batch[i].Op == MTK_VCODEC_REG_OP_POLL) {
      uint32_t last = 0u;
      bool matched = false;
      for (uint32_t iter = 0u; iter < 4096u; ++iter) {
        last = VcdR32(Ops, bank, Batch[i].Offset);
        if ((last & Batch[i].Mask) == (Batch[i].Value & Batch[i].Mask)) {
          matched = true;
          break;
        }
        if (Ops->DelayUs && (iter & 0x3Fu) == 0x3Fu) {
          Ops->DelayUs(Ops->Ctx, 1u);
        }
      }
      Batch[i].Value = last;
      if (!matched) {
        return false;
      }
    }
  }
  return true;
}
