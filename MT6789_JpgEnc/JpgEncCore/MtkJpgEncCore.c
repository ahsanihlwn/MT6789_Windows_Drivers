/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding C99 MT6789 Hardware JPEG Encoder Core (jpgenc@17030000).
 */
#include "MtkJpgEncCore.h"

/* Authentic 15-entry quality LUT extracted from stock mtk_jpeg.ko (.rodata @ 0x1a50) */
typedef struct {
  uint8_t Threshold;
  uint8_t HwReg;
} MTK_JPG_QUAL_ENTRY;

static const MTK_JPG_QUAL_ENTRY kQualityLut[] = {
  { 24u, 12u }, { 30u,  4u }, { 34u,  8u }, { 38u,  0u }, { 44u, 14u },
  { 52u, 10u }, { 60u,  1u }, { 66u,  5u }, { 72u, 15u }, { 78u,  6u },
  { 82u, 11u }, { 85u,  2u }, { 90u,  7u }, { 95u,  3u }, { 97u, 16u }
};

static inline void JpgBarrier(const MTK_JPG_MMIO_OPS *Ops) {
  if (Ops && Ops->Barrier) {
    Ops->Barrier(Ops->Ctx);
  }
}

static inline void JpgWrite(const MTK_JPG_MMIO_OPS *Ops, MTK_JPG_BANK Bank,
                            uint32_t Off, uint32_t Val) {
  JpgBarrier(Ops);
  Ops->Write32(Ops->Ctx, Bank, Off, Val);
}

static inline uint32_t JpgRead(const MTK_JPG_MMIO_OPS *Ops, MTK_JPG_BANK Bank,
                               uint32_t Off) {
  uint32_t v = Ops->Read32(Ops->Ctx, Bank, Off);
  JpgBarrier(Ops);
  return v;
}

uint8_t MtkJpgEncMapQuality(uint8_t Quality) {
  /* Matches mtk_jpeg_set_enc_params branch cascade: highest entry with Threshold <= Quality */
  uint8_t hw = 12u; /* fallback when Quality < 24 */
  for (size_t i = 0; i < sizeof(kQualityLut) / sizeof(kQualityLut[0]); ++i) {
    if (Quality >= kQualityLut[i].Threshold) {
      hw = kQualityLut[i].HwReg;
    } else {
      break;
    }
  }
  return hw;
}

bool MtkJpgEncPlanJob(const MTK_JPG_ENC_JOB *Job, MTK_JPG_ENC_PLAN *OutPlan) {
  if (!Job || !OutPlan) {
    return false;
  }
  if (Job->Width < 16u || Job->Width > 8192u || Job->Height < 16u || Job->Height > 8192u) {
    return false;
  }
  if ((Job->Width & 1u) != 0u || (Job->Height & 1u) != 0u) {
    return false;
  }
  if (Job->SrcLumaPa == 0ULL || Job->DstBitStreamPa == 0ULL || Job->DstBufferBytes < 4096u) {
    return false;
  }
  if (!Job->Use34BitDma) {
    if ((Job->SrcLumaPa >> 32) != 0ULL ||
        (Job->DstBitStreamPa >> 32) != 0ULL ||
        ((Job->DstBitStreamPa + (uint64_t)Job->DstBufferBytes) >> 32) != 0ULL) {
      return false;
    }
  } else {
    if ((Job->SrcLumaPa >> 34) != 0ULL || (Job->DstBitStreamPa >> 34) != 0ULL) {
      return false;
    }
  }

  uint32_t blk_num = 0u;
  uint32_t img_stride = 0u;
  uint32_t mem_stride = 0u;

  if (Job->Format == MTK_JPG_FMT_NV12 || Job->Format == MTK_JPG_FMT_NV21) {
    if (Job->SrcChromaPa == 0ULL) {
      return false;
    }
    if (!Job->Use34BitDma && (Job->SrcChromaPa >> 32) != 0ULL) {
      return false;
    }
    const uint32_t w_mcu = (Job->Width + 15u) >> 4;
    const uint32_t h_mcu = (Job->Height + 15u) >> 4;
    blk_num = (w_mcu * h_mcu * 6u) - 1u;
    img_stride = (Job->Width + 15u) & ~15u;
    mem_stride = (Job->MemStride >= img_stride) ? Job->MemStride : img_stride;
  } else if (Job->Format == MTK_JPG_FMT_YUYV || Job->Format == MTK_JPG_FMT_YVYU) {
    const uint32_t w_blk = ((Job->Width + 15u) >> 2) & ~3u;
    const uint32_t h_blk = (Job->Height + 7u) >> 3;
    blk_num = (w_blk * h_blk) - 1u;
    img_stride = ((Job->Width * 2u) + 31u) & ~31u;
    mem_stride = img_stride;
  } else {
    return false;
  }

  OutPlan->BlkNum = blk_num;
  OutPlan->ImgStride = img_stride;
  OutPlan->MemStride = mem_stride;
  OutPlan->HwQualityReg = MtkJpgEncMapQuality(Job->Quality);
  return true;
}

bool MtkJpgEncPrepareBus(const MTK_JPG_MMIO_OPS *Ops) {
  if (!Ops || !Ops->Read32 || !Ops->Write32) {
    return false;
  }
  /* Ungate LARB7 + JPGENC clocks in VENC_GCON (SET_CLR_INV: write 1 to CLR) */
  JpgWrite(Ops, MTK_JPG_BANK_VENC_GCON, MTK_VENC_GCON_CG_CLR,
           MTK_VENC_CG_LARB_BIT | MTK_VENC_CG_JPGENC_BIT);

  /* Bypass SMI_LARB7 IOMMU (MMU_EN=0) on all 4 JPEG encoder DMA ports */
  static const uint32_t kPorts[4] = {
    MTK_L7_PORT_JPGENC_Y_RDMA,
    MTK_L7_PORT_JPGENC_C_RDMA,
    MTK_L7_PORT_JPGENC_Q_TABLE,
    MTK_L7_PORT_JPGENC_BSDMA
  };
  for (size_t i = 0; i < 4u; ++i) {
    JpgWrite(Ops, MTK_JPG_BANK_SMI_LARB7, MTK_LARB_NON_SEC_CON(kPorts[i]), 0u);
  }
  return true;
}

bool MtkJpgEncReset(const MTK_JPG_MMIO_OPS *Ops) {
  if (!Ops || !Ops->Write32) {
    return false;
  }
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_RSTB, 0u);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_RSTB, 1u);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_PASS2_RST, 0u);
  return true;
}

bool MtkJpgEncSubmitJob(const MTK_JPG_MMIO_OPS *Ops, const MTK_JPG_ENC_JOB *Job) {
  if (!Ops || !Ops->Read32 || !Ops->Write32 || !Job) {
    return false;
  }
  MTK_JPG_ENC_PLAN plan;
  if (!MtkJpgEncPlanJob(Job, &plan)) {
    return false;
  }

  /* 1. Reset block cleanly */
  MtkJpgEncReset(Ops);

  /* 2. Program dimensions, block count, strides, quality, format, restart */
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_IMG_SIZE,
           ((Job->Width & 0xFFFFu) << 16) | (Job->Height & 0xFFFFu));
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_BLK_NUM, plan.BlkNum);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_IMG_STRIDE, plan.ImgStride);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_MEM_STRIDE, plan.MemStride);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_QUALITY, plan.HwQualityReg);

  uint32_t ctrl = JpgRead(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_CTRL);
  ctrl &= ~JPEG_ENC_CTRL_PARAM_MASK;
  ctrl |= (((uint32_t)Job->Format & 3u) << JPEG_ENC_CTRL_FMT_SHIFT);
  if (Job->EnableExif) {
    ctrl |= JPEG_ENC_CTRL_EXIF_BIT;
  }
  if (Job->RestartInterval != 0u) {
    ctrl |= JPEG_ENC_CTRL_RESTART_EN_BIT;
  }
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_CTRL, ctrl);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_RST_MCU_NUM, Job->RestartInterval);

  /* 3. Program source DMA pointers */
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_SRC_LUMA_ADDR, (uint32_t)Job->SrcLumaPa);
  if (Job->Use34BitDma) {
    JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_SRC_LUMA_ADDR_EXT,
             (uint32_t)(Job->SrcLumaPa >> 32));
  }
  if (Job->Format == MTK_JPG_FMT_NV12 || Job->Format == MTK_JPG_FMT_NV21) {
    JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_SRC_CHROMA_ADDR, (uint32_t)Job->SrcChromaPa);
    if (Job->Use34BitDma) {
      JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_SRC_CHROMA_ADDR_EXT,
               (uint32_t)(Job->SrcChromaPa >> 32));
    }
  }

  /* 4. Program destination bitstream ring pointers (16B-aligned hardware base) */
  const uint64_t dst_start = Job->DstBitStreamPa + (uint64_t)Job->ExifOffsetBytes;
  const uint64_t dst_end = Job->DstBitStreamPa + (uint64_t)Job->DstBufferBytes;
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_OFFSET_ADDR, Job->ExifOffsetBytes & ~0xFu);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_BYTE_OFFSET_MASK, (uint32_t)(dst_start & 0xFu));
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_DST_ADDR0, (uint32_t)(dst_start & ~0xFULL));
  if (Job->Use34BitDma) {
    JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_DST_ADDR0_EXT, (uint32_t)(dst_start >> 32));
  }
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_STALL_ADDR0, (uint32_t)(dst_end & ~0xFULL));
  if (Job->Use34BitDma) {
    JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_STALL_ADDR0_EXT, (uint32_t)(dst_end >> 32));
  }

  /* 5. Kick encode (JPEG_ENC_CTRL |= INT_EN | ENABLE) */
  ctrl = JpgRead(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_CTRL);
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_CTRL,
           ctrl | JPEG_ENC_CTRL_INT_EN_BIT | JPEG_ENC_CTRL_ENABLE_BIT);
  return true;
}

bool MtkJpgEncHandleIrq(const MTK_JPG_MMIO_OPS *Ops, MTK_JPG_ENC_RESULT *OutResult) {
  if (!Ops || !Ops->Read32 || !Ops->Write32 || !OutResult) {
    return false;
  }
  const uint32_t sts = JpgRead(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_INT_STS);
  OutResult->RawStatus = sts;
  OutResult->Done = false;
  OutResult->Stalled = false;
  OutResult->EncodedBytes = 0u;

  if ((sts & JPEG_ENC_INT_ALL_MASK) == 0u) {
    return false;
  }

  /* Clear latched interrupt status bits */
  JpgWrite(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_INT_STS, sts);

  if ((sts & JPEG_ENC_INT_STALL) != 0u) {
    OutResult->Stalled = true;
    return true;
  }
  if ((sts & (JPEG_ENC_INT_DONE | JPEG_ENC_INT_DONE_EXT)) != 0u) {
    const uint32_t dma_pos = JpgRead(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_DMA_ADDR0);
    const uint32_t dst_base = JpgRead(Ops, MTK_JPG_BANK_JPGENC, JPEG_ENC_DST_ADDR0);
    OutResult->Done = true;
    OutResult->EncodedBytes = (dma_pos >= dst_base) ? (dma_pos - dst_base) : 0u;
    return true;
  }
  return true;
}
