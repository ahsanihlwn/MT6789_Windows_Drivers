/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host unit & UBSan verification suite for MT6789 MtkJpgEncCore.
 */
#include "../JpgEncCore/MtkJpgEncCore.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  uint32_t VencGcon[0x100];
  uint32_t Larb7[0x200];
  uint32_t JpgEnc[0x200];
  uint32_t ResetLowSeen;
  uint32_t ResetHighSeen;
  uint32_t Barriers;
} MOCK_JPG_HW;

static uint32_t MockRead32(void *Ctx, MTK_JPG_BANK Bank, uint32_t Off) {
  MOCK_JPG_HW *hw = (MOCK_JPG_HW *)Ctx;
  const uint32_t idx = Off >> 2;
  if (Bank == MTK_JPG_BANK_VENC_GCON && idx < 0x100u) return hw->VencGcon[idx];
  if (Bank == MTK_JPG_BANK_SMI_LARB7 && idx < 0x200u) return hw->Larb7[idx];
  if (Bank == MTK_JPG_BANK_JPGENC && idx < 0x200u) return hw->JpgEnc[idx];
  return 0u;
}

static void MockWrite32(void *Ctx, MTK_JPG_BANK Bank, uint32_t Off, uint32_t Val) {
  MOCK_JPG_HW *hw = (MOCK_JPG_HW *)Ctx;
  const uint32_t idx = Off >> 2;
  if (Bank == MTK_JPG_BANK_VENC_GCON && idx < 0x100u) {
    hw->VencGcon[idx] = Val;
  } else if (Bank == MTK_JPG_BANK_SMI_LARB7 && idx < 0x200u) {
    hw->Larb7[idx] = Val;
  } else if (Bank == MTK_JPG_BANK_JPGENC && idx < 0x200u) {
    if (Off == JPEG_ENC_RSTB) {
      if (Val == 0u) hw->ResetLowSeen++;
      if (Val == 1u) hw->ResetHighSeen++;
    }
    if (Off == JPEG_ENC_INT_STS) {
      hw->JpgEnc[idx] &= ~Val;
      return;
    }
    hw->JpgEnc[idx] = Val;
  }
}

static void MockBarrier(void *Ctx) {
  ((MOCK_JPG_HW *)Ctx)->Barriers++;
}

int main(void) {
  /* 1. Quality LUT verification against stock mtk_jpeg.ko table */
  assert(MtkJpgEncMapQuality(10u) == 12u);
  assert(MtkJpgEncMapQuality(24u) == 12u);
  assert(MtkJpgEncMapQuality(38u) == 0u);
  assert(MtkJpgEncMapQuality(72u) == 15u);
  assert(MtkJpgEncMapQuality(85u) == 2u);
  assert(MtkJpgEncMapQuality(90u) == 7u);
  assert(MtkJpgEncMapQuality(95u) == 3u);
  assert(MtkJpgEncMapQuality(97u) == 16u);
  assert(MtkJpgEncMapQuality(100u) == 16u);

  /* 2. Bus prepare (VENC_GCON CG_CLR + SMI_LARB7 ports 9..12 bypass) */
  MOCK_JPG_HW hw;
  memset(&hw, 0, sizeof(hw));
  for (uint32_t p = 9u; p <= 12u; ++p) {
    hw.Larb7[MTK_LARB_NON_SEC_CON(p) >> 2] = 0x1u; /* simulate IOMMU enabled */
  }
  MTK_JPG_MMIO_OPS ops = { &hw, MockRead32, MockWrite32, MockBarrier };
  assert(MtkJpgEncPrepareBus(&ops));
  assert(hw.VencGcon[MTK_VENC_GCON_CG_CLR >> 2] == (MTK_VENC_CG_LARB_BIT | MTK_VENC_CG_JPGENC_BIT));
  for (uint32_t p = 9u; p <= 12u; ++p) {
    assert(hw.Larb7[MTK_LARB_NON_SEC_CON(p) >> 2] == 0u);
  }

  /* 3. Submit 1920x1200 NV12 Q=85 job (direct 32-bit DMA) */
  MTK_JPG_ENC_JOB job = {0};
  job.Width = 1920u;
  job.Height = 1200u;
  job.Format = MTK_JPG_FMT_NV12;
  job.Quality = 85u;
  job.SrcLumaPa = 0x80000000ULL;
  job.SrcChromaPa = 0x80232800ULL;
  job.DstBitStreamPa = 0x81000000ULL;
  job.DstBufferBytes = 512u * 1024u;
  assert(MtkJpgEncSubmitJob(&ops, &job));
  assert(hw.ResetLowSeen == 1u && hw.ResetHighSeen == 1u);
  assert(hw.JpgEnc[JPEG_ENC_IMG_SIZE >> 2] == ((1920u << 16) | 1200u));
  /* 1920/16 = 120, 1200/16 = 75 -> 120 * 75 * 6 - 1 = 53999 */
  assert(hw.JpgEnc[JPEG_ENC_BLK_NUM >> 2] == 53999u);
  assert(hw.JpgEnc[JPEG_ENC_IMG_STRIDE >> 2] == 1920u);
  assert(hw.JpgEnc[JPEG_ENC_MEM_STRIDE >> 2] == 1920u);
  assert(hw.JpgEnc[JPEG_ENC_QUALITY >> 2] == 2u);
  assert(hw.JpgEnc[JPEG_ENC_SRC_LUMA_ADDR >> 2] == 0x80000000u);
  assert(hw.JpgEnc[JPEG_ENC_SRC_CHROMA_ADDR >> 2] == 0x80232800u);
  assert(hw.JpgEnc[JPEG_ENC_DST_ADDR0 >> 2] == 0x81000000u);
  assert(hw.JpgEnc[JPEG_ENC_STALL_ADDR0 >> 2] == 0x81080000u);
  assert(hw.JpgEnc[JPEG_ENC_CTRL >> 2] == ((2u << 3) | JPEG_ENC_CTRL_INT_EN_BIT | JPEG_ENC_CTRL_ENABLE_BIT));

  /* 4. IRQ DONE & bitstream byte length */
  hw.JpgEnc[JPEG_ENC_INT_STS >> 2] = JPEG_ENC_INT_DONE;
  hw.JpgEnc[JPEG_ENC_DMA_ADDR0 >> 2] = 0x81000000u + 142857u;
  MTK_JPG_ENC_RESULT res = {0};
  assert(MtkJpgEncHandleIrq(&ops, &res));
  assert(res.Done && !res.Stalled && res.EncodedBytes == 142857u);
  assert(hw.JpgEnc[JPEG_ENC_INT_STS >> 2] == 0u);

  /* 5. YUYV 1280x720 + EXIF + restart + 34-bit DMA check */
  MTK_JPG_ENC_JOB job2 = {0};
  job2.Width = 1280u;
  job2.Height = 720u;
  job2.Format = MTK_JPG_FMT_YUYV;
  job2.Quality = 90u;
  job2.EnableExif = true;
  job2.RestartInterval = 16u;
  job2.Use34BitDma = true;
  job2.SrcLumaPa = 0x180000000ULL;
  job2.DstBitStreamPa = 0x182000004ULL;
  job2.DstBufferBytes = 256u * 1024u;
  assert(MtkJpgEncSubmitJob(&ops, &job2));
  assert(hw.JpgEnc[JPEG_ENC_IMG_STRIDE >> 2] == 2560u);
  assert(hw.JpgEnc[JPEG_ENC_SRC_LUMA_ADDR_EXT >> 2] == 1u);
  assert(hw.JpgEnc[JPEG_ENC_DST_ADDR0_EXT >> 2] == 1u);
  assert(hw.JpgEnc[JPEG_ENC_BYTE_OFFSET_MASK >> 2] == 4u);
  assert(hw.JpgEnc[JPEG_ENC_RST_MCU_NUM >> 2] == 16u);

  /* 6. Reject >4 GiB PA when Use34BitDma == false and reject missing chroma for NV12 */
  MTK_JPG_ENC_JOB bad = job;
  bad.SrcLumaPa = 0x180000000ULL;
  assert(!MtkJpgEncSubmitJob(&ops, &bad));
  bad = job;
  bad.SrcChromaPa = 0ULL;
  assert(!MtkJpgEncSubmitJob(&ops, &bad));

  printf("MTK_JPGENC_CORE_TESTS: ALL PASS (barriers=%u)\n", hw.Barriers);
  return 0;
}
