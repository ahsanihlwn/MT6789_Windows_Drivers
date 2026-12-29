/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding C99 ITU-T H.264 Bitstream Parser & Baseline SPS/PPS Writer.
 */
#include "MtkH264Parser.h"

typedef struct {
  const uint8_t *Data;
  size_t         BitLen;
  size_t         BitPos;
  bool           Overflow;
} H264_BS_READER;

static void BsInit(H264_BS_READER *b, const uint8_t *data, size_t bytes) {
  b->Data = data;
  b->BitLen = bytes * 8u;
  b->BitPos = 0u;
  b->Overflow = false;
}

static uint32_t BsReadBits(H264_BS_READER *b, uint32_t n) {
  if (n == 0u) return 0u;
  if (n > 32u || b->BitPos + n > b->BitLen) {
    b->Overflow = true;
    return 0u;
  }
  uint32_t val = 0u;
  for (uint32_t i = 0u; i < n; ++i) {
    size_t pos = b->BitPos++;
    uint32_t bit = (b->Data[pos >> 3] >> (7u - (pos & 7u))) & 1u;
    val = (val << 1) | bit;
  }
  return val;
}

static uint32_t BsReadUe(H264_BS_READER *b) {
  uint32_t zeros = 0u;
  while (b->BitPos < b->BitLen) {
    if (BsReadBits(b, 1u) == 1u) break;
    zeros++;
    if (zeros > 31u) {
      b->Overflow = true;
      return 0u;
    }
  }
  if (zeros == 0u) return 0u;
  uint32_t suffix = BsReadBits(b, zeros);
  return ((1u << zeros) - 1u) + suffix;
}

static int32_t BsReadSe(H264_BS_READER *b) {
  uint32_t code = BsReadUe(b);
  if (code == 0u) return 0;
  int32_t mag = (int32_t)((code + 1u) >> 1);
  return ((code & 1u) != 0u) ? mag : -mag;
}

static void SkipScalingList(H264_BS_READER *b, uint32_t size) {
  int32_t lastScale = 8;
  int32_t nextScale = 8;
  for (uint32_t j = 0u; j < size; ++j) {
    if (nextScale != 0) {
      int32_t delta = BsReadSe(b);
      nextScale = (lastScale + delta + 256) & 0xFF;
    }
    lastScale = (nextScale == 0) ? lastScale : nextScale;
    if (b->Overflow) return;
  }
}

size_t MtkH264SplitAnnexB(const uint8_t *Buf, size_t Len,
                          MTK_H264_NAL *OutNals, size_t MaxNals) {
  if (!Buf || Len < 4u || !OutNals || MaxNals == 0u) return 0u;

  size_t count = 0u;
  size_t i = 0u;
  size_t nalStart = (size_t)-1;

  while (i + 2u < Len) {
    size_t scLen = 0u;
    if (Buf[i] == 0x00u && Buf[i + 1u] == 0x00u) {
      if (Buf[i + 2u] == 0x01u) {
        scLen = 3u;
      } else if (i + 3u < Len && Buf[i + 2u] == 0x00u && Buf[i + 3u] == 0x01u) {
        scLen = 4u;
      }
    }
    if (scLen > 0u) {
      if (nalStart != (size_t)-1 && i > nalStart && count < MaxNals) {
        size_t nalEnd = i;
        while (nalEnd > nalStart && Buf[nalEnd - 1u] == 0x00u) {
          nalEnd--;
        }
        if (nalEnd > nalStart) {
          uint8_t hdr = Buf[nalStart];
          OutNals[count].Data = Buf + nalStart;
          OutNals[count].Size = nalEnd - nalStart;
          OutNals[count].StartOffset = nalStart;
          OutNals[count].NalRefIdc = (uint8_t)((hdr >> 5) & 3u);
          OutNals[count].NalUnitType = (uint8_t)(hdr & 0x1Fu);
          count++;
        }
      }
      i += scLen;
      nalStart = i;
    } else {
      i++;
    }
  }

  if (nalStart != (size_t)-1 && nalStart < Len && count < MaxNals) {
    uint8_t hdr = Buf[nalStart];
    OutNals[count].Data = Buf + nalStart;
    OutNals[count].Size = Len - nalStart;
    OutNals[count].StartOffset = nalStart;
    OutNals[count].NalRefIdc = (uint8_t)((hdr >> 5) & 3u);
    OutNals[count].NalUnitType = (uint8_t)(hdr & 0x1Fu);
    count++;
  }
  return count;
}

size_t MtkH264SplitAvcc(const uint8_t *Buf, size_t Len, uint8_t LengthSizeBytes,
                        MTK_H264_NAL *OutNals, size_t MaxNals) {
  if (!Buf || !OutNals || MaxNals == 0u ||
      (LengthSizeBytes != 1u && LengthSizeBytes != 2u && LengthSizeBytes != 4u)) {
    return 0u;
  }
  size_t pos = 0u, count = 0u;
  while (pos + LengthSizeBytes <= Len && count < MaxNals) {
    uint32_t nalLen = 0u;
    for (uint8_t b = 0u; b < LengthSizeBytes; ++b) {
      nalLen = (nalLen << 8) | Buf[pos + b];
    }
    pos += LengthSizeBytes;
    if (nalLen == 0u || nalLen > (Len - pos)) {
      return 0u; /* Not a valid AVCC length-prefixed packet */
    }
    uint8_t hdr = Buf[pos];
    OutNals[count].Data = Buf + pos;
    OutNals[count].Size = nalLen;
    OutNals[count].StartOffset = pos;
    OutNals[count].NalRefIdc = (uint8_t)((hdr >> 5) & 3u);
    OutNals[count].NalUnitType = (uint8_t)(hdr & 0x1Fu);
    count++;
    pos += nalLen;
  }
  return (pos == Len) ? count : 0u;
}

size_t MtkH264ParseAvccConfig(const uint8_t *Avcc, size_t Len,
                              MTK_H264_NAL *OutNals, size_t MaxNals,
                              uint8_t *OutNalLenSize) {
  if (!Avcc || Len < 7u || Avcc[0] != 1u || !OutNals || MaxNals == 0u) return 0u;
  uint8_t lenSize = (uint8_t)((Avcc[4] & 3u) + 1u);
  if (OutNalLenSize) *OutNalLenSize = lenSize;
  size_t pos = 5u, count = 0u;
  uint8_t numSps = (uint8_t)(Avcc[pos++] & 0x1Fu);
  for (uint8_t i = 0u; i < numSps; ++i) {
    if (pos + 2u > Len) return count;
    uint16_t sz = (uint16_t)(((uint16_t)Avcc[pos] << 8) | Avcc[pos + 1u]);
    pos += 2u;
    if (sz == 0u || pos + sz > Len) return count;
    if (count < MaxNals) {
      uint8_t hdr = Avcc[pos];
      OutNals[count].Data = Avcc + pos;
      OutNals[count].Size = sz;
      OutNals[count].StartOffset = pos;
      OutNals[count].NalRefIdc = (uint8_t)((hdr >> 5) & 3u);
      OutNals[count].NalUnitType = (uint8_t)(hdr & 0x1Fu);
      count++;
    }
    pos += sz;
  }
  if (pos >= Len) return count;
  uint8_t numPps = Avcc[pos++];
  for (uint8_t i = 0u; i < numPps; ++i) {
    if (pos + 2u > Len) return count;
    uint16_t sz = (uint16_t)(((uint16_t)Avcc[pos] << 8) | Avcc[pos + 1u]);
    pos += 2u;
    if (sz == 0u || pos + sz > Len) return count;
    if (count < MaxNals) {
      uint8_t hdr = Avcc[pos];
      OutNals[count].Data = Avcc + pos;
      OutNals[count].Size = sz;
      OutNals[count].StartOffset = pos;
      OutNals[count].NalRefIdc = (uint8_t)((hdr >> 5) & 3u);
      OutNals[count].NalUnitType = (uint8_t)(hdr & 0x1Fu);
      count++;
    }
    pos += sz;
  }
  return count;
}

size_t MtkH264EbspToRbsp(const uint8_t *Ebsp, size_t EbspLen,
                         uint8_t *RbspOut, size_t RbspCap) {
  if (!Ebsp || !RbspOut || RbspCap == 0u) return 0u;
  size_t out = 0u;
  uint32_t zeros = 0u;
  for (size_t i = 0u; i < EbspLen && out < RbspCap; ++i) {
    uint8_t c = Ebsp[i];
    if (zeros >= 2u && c == 0x03u) {
      zeros = 0u;
      continue; /* Drop emulation prevention byte */
    }
    RbspOut[out++] = c;
    zeros = (c == 0x00u) ? (zeros + 1u) : 0u;
  }
  return out;
}

bool MtkH264ParseSps(const uint8_t *NalData, size_t NalSize, MTK_H264_SPS *OutSps) {
  if (!NalData || NalSize < 5u || !OutSps) return false;
  if ((NalData[0] & 0x1Fu) != H264_NAL_SPS) return false;

  uint8_t rbsp[512];
  size_t rbspLen = MtkH264EbspToRbsp(NalData + 1u, NalSize - 1u, rbsp, sizeof(rbsp));
  if (rbspLen < 4u) return false;

  MTK_H264_SPS sps;
  for (size_t i = 0u; i < sizeof(sps); ++i) ((uint8_t *)&sps)[i] = 0u;

  H264_BS_READER bs;
  BsInit(&bs, rbsp, rbspLen);

  sps.ProfileIdc = (uint8_t)BsReadBits(&bs, 8u);
  (void)BsReadBits(&bs, 8u); /* constraint_set flags + reserved */
  sps.LevelIdc = (uint8_t)BsReadBits(&bs, 8u);
  uint32_t spsId = BsReadUe(&bs);
  if (spsId > 31u || bs.Overflow) return false;
  sps.SpsId = (uint8_t)spsId;

  sps.ChromaFormatIdc = 1u; /* Default 4:2:0 for Baseline/Main/Extended */
  if (sps.ProfileIdc == 100u || sps.ProfileIdc == 110u || sps.ProfileIdc == 122u ||
      sps.ProfileIdc == 244u || sps.ProfileIdc == 44u || sps.ProfileIdc == 83u ||
      sps.ProfileIdc == 86u || sps.ProfileIdc == 118u || sps.ProfileIdc == 128u) {
    uint32_t chroma = BsReadUe(&bs);
    if (chroma > 3u) return false;
    sps.ChromaFormatIdc = (uint8_t)chroma;
    if (chroma == 3u) {
      (void)BsReadBits(&bs, 1u); /* separate_colour_plane_flag */
    }
    uint32_t bdl = BsReadUe(&bs);
    uint32_t bdc = BsReadUe(&bs);
    if (bdl > 6u || bdc > 6u) return false;
    sps.BitDepthLumaMinus8 = (uint8_t)bdl;
    sps.BitDepthChromaMinus8 = (uint8_t)bdc;
    (void)BsReadBits(&bs, 1u); /* qpprime_y_zero_transform_bypass_flag */
    if (BsReadBits(&bs, 1u) != 0u) { /* seq_scaling_matrix_present_flag */
      uint32_t n = (chroma != 3u) ? 8u : 12u;
      for (uint32_t i = 0u; i < n; ++i) {
        if (BsReadBits(&bs, 1u) != 0u) {
          SkipScalingList(&bs, (i < 6u) ? 16u : 64u);
        }
      }
    }
  }

  uint32_t log2Fn = BsReadUe(&bs);
  uint32_t pocType = BsReadUe(&bs);
  if (log2Fn > 12u || pocType > 2u || bs.Overflow) return false;
  sps.Log2MaxFrameNumMinus4 = (uint8_t)log2Fn;
  sps.PicOrderCntType = (uint8_t)pocType;

  if (pocType == 0u) {
    uint32_t log2Poc = BsReadUe(&bs);
    if (log2Poc > 12u) return false;
    sps.Log2MaxPicOrderCntLsbMinus4 = (uint8_t)log2Poc;
  } else if (pocType == 1u) {
    sps.DeltaPicOrderAlwaysZeroFlag = (uint8_t)BsReadBits(&bs, 1u);
    (void)BsReadSe(&bs);
    (void)BsReadSe(&bs);
    uint32_t nRef = BsReadUe(&bs);
    if (nRef > 255u) return false;
    for (uint32_t i = 0u; i < nRef; ++i) (void)BsReadSe(&bs);
  }

  uint32_t maxRef = BsReadUe(&bs);
  if (maxRef > 16u) return false;
  sps.MaxNumRefFrames = (uint8_t)maxRef;
  (void)BsReadBits(&bs, 1u); /* gaps_in_frame_num_value_allowed_flag */

  sps.PicWidthInMbsMinus1 = BsReadUe(&bs);
  sps.PicHeightInMapUnitsMinus1 = BsReadUe(&bs);
  sps.FrameMbsOnlyFlag = (uint8_t)BsReadBits(&bs, 1u);
  if (!sps.FrameMbsOnlyFlag) {
    sps.MbAdaptiveFrameFieldFlag = (uint8_t)BsReadBits(&bs, 1u);
  }
  sps.Direct8x8InferenceFlag = (uint8_t)BsReadBits(&bs, 1u);

  uint32_t cropL = 0u, cropR = 0u, cropT = 0u, cropB = 0u;
  if (BsReadBits(&bs, 1u) != 0u) { /* frame_cropping_flag */
    cropL = BsReadUe(&bs);
    cropR = BsReadUe(&bs);
    cropT = BsReadUe(&bs);
    cropB = BsReadUe(&bs);
  }
  if (bs.Overflow) return false;

  /* Optional VUI parameters: extract bitstream_restriction_flag -> max_num_reorder_frames */
  if (bs.BitPos < bs.BitLen && BsReadBits(&bs, 1u) != 0u) { /* vui_parameters_present_flag */
    if (BsReadBits(&bs, 1u) != 0u) { /* aspect_ratio_info_present_flag */
      uint32_t arIdc = BsReadBits(&bs, 8u);
      if (arIdc == 255u) { (void)BsReadBits(&bs, 32u); }
    }
    if (BsReadBits(&bs, 1u) != 0u) (void)BsReadBits(&bs, 1u); /* overscan */
    if (BsReadBits(&bs, 1u) != 0u) { /* video_signal_type_present_flag */
      (void)BsReadBits(&bs, 4u);
      if (BsReadBits(&bs, 1u) != 0u) (void)BsReadBits(&bs, 24u); /* colour_description */
    }
    if (BsReadBits(&bs, 1u) != 0u) { (void)BsReadUe(&bs); (void)BsReadUe(&bs); } /* chroma_loc */
    if (BsReadBits(&bs, 1u) != 0u) { /* timing_info_present_flag */
      (void)BsReadBits(&bs, 32u); (void)BsReadBits(&bs, 32u); (void)BsReadBits(&bs, 1u);
    }
    bool nalHrd = (BsReadBits(&bs, 1u) != 0u);
    if (nalHrd) {
      uint32_t cpbM1 = BsReadUe(&bs);
      (void)BsReadBits(&bs, 8u);
      for (uint32_t i = 0u; i <= cpbM1 && !bs.Overflow && i < 32u; ++i) {
        (void)BsReadUe(&bs); (void)BsReadUe(&bs); (void)BsReadBits(&bs, 1u);
      }
      (void)BsReadBits(&bs, 20u);
    }
    bool vclHrd = (BsReadBits(&bs, 1u) != 0u);
    if (vclHrd) {
      uint32_t cpbM1 = BsReadUe(&bs);
      (void)BsReadBits(&bs, 8u);
      for (uint32_t i = 0u; i <= cpbM1 && !bs.Overflow && i < 32u; ++i) {
        (void)BsReadUe(&bs); (void)BsReadUe(&bs); (void)BsReadBits(&bs, 1u);
      }
      (void)BsReadBits(&bs, 20u);
    }
    if (nalHrd || vclHrd) (void)BsReadBits(&bs, 1u); /* low_delay_hrd_flag */
    (void)BsReadBits(&bs, 1u); /* pic_struct_present_flag */
    if (!bs.Overflow && BsReadBits(&bs, 1u) != 0u) { /* bitstream_restriction_flag */
      (void)BsReadBits(&bs, 1u); /* motion_vectors_over_pic_boundaries_flag */
      (void)BsReadUe(&bs); /* max_bytes_per_pic_denom */
      (void)BsReadUe(&bs); /* max_bits_per_mb_denom */
      (void)BsReadUe(&bs); /* log2_max_mv_length_horizontal */
      (void)BsReadUe(&bs); /* log2_max_mv_length_vertical */
      uint32_t reorder = BsReadUe(&bs);
      uint32_t buf = BsReadUe(&bs);
      if (!bs.Overflow && reorder <= 16u && buf <= 16u) {
        sps.HasVuiBitstreamRestriction = true;
        sps.MaxNumReorderFrames = (uint8_t)reorder;
        sps.MaxDecFrameBuffering = (uint8_t)buf;
      }
    }
  }

  uint32_t codedW = (sps.PicWidthInMbsMinus1 + 1u) * 16u;
  uint32_t codedH = (2u - sps.FrameMbsOnlyFlag) * (sps.PicHeightInMapUnitsMinus1 + 1u) * 16u;
  if (codedW == 0u || codedH == 0u || codedW > 4096u || codedH > 4096u) return false;

  uint32_t cropUnitX = (sps.ChromaFormatIdc == 0u) ? 1u : 2u;
  uint32_t cropUnitY = ((sps.ChromaFormatIdc == 1u) ? 2u : 1u) * (2u - sps.FrameMbsOnlyFlag);
  uint32_t subW = (cropL + cropR) * cropUnitX;
  uint32_t subH = (cropT + cropB) * cropUnitY;
  if (subW >= codedW || subH >= codedH) return false;

  sps.CodedWidth = codedW;
  sps.CodedHeight = codedH;
  sps.Width = codedW - subW;
  sps.Height = codedH - subH;
  sps.Valid = true;
  *OutSps = sps;
  return true;
}

bool MtkH264ParsePps(const uint8_t *NalData, size_t NalSize,
                     const MTK_H264_SPS *Sps, MTK_H264_PPS *OutPps) {
  if (!NalData || NalSize < 2u || !OutPps) return false;
  if ((NalData[0] & 0x1Fu) != H264_NAL_PPS) return false;

  uint8_t rbsp[256];
  size_t rbspLen = MtkH264EbspToRbsp(NalData + 1u, NalSize - 1u, rbsp, sizeof(rbsp));
  if (rbspLen < 1u) return false;

  MTK_H264_PPS pps;
  for (size_t i = 0u; i < sizeof(pps); ++i) ((uint8_t *)&pps)[i] = 0u;

  H264_BS_READER bs;
  BsInit(&bs, rbsp, rbspLen);

  uint32_t ppsId = BsReadUe(&bs);
  uint32_t spsId = BsReadUe(&bs);
  if (ppsId > 255u || spsId > 31u) return false;
  pps.PpsId = (uint8_t)ppsId;
  pps.SpsId = (uint8_t)spsId;

  pps.EntropyCodingModeFlag = (uint8_t)BsReadBits(&bs, 1u);
  pps.BottomFieldPicOrderInFramePresentFlag = (uint8_t)BsReadBits(&bs, 1u);

  uint32_t numSliceGroupsMinus1 = BsReadUe(&bs);
  if (numSliceGroupsMinus1 != 0u) return false; /* FMO not supported on HW VDEC */

  uint32_t l0 = BsReadUe(&bs);
  uint32_t l1 = BsReadUe(&bs);
  if (l0 > 31u || l1 > 31u) return false;
  pps.NumRefIdxL0DefaultActiveMinus1 = (uint8_t)l0;
  pps.NumRefIdxL1DefaultActiveMinus1 = (uint8_t)l1;

  pps.WeightedPredFlag = (uint8_t)BsReadBits(&bs, 1u);
  pps.WeightedBipredIdc = (uint8_t)BsReadBits(&bs, 2u);

  int32_t initQp = BsReadSe(&bs);
  (void)BsReadSe(&bs); /* pic_init_qs_minus26 */
  int32_t chromaQp = BsReadSe(&bs);
  if (initQp < -26 || initQp > 25 || chromaQp < -12 || chromaQp > 12) return false;
  pps.PicInitQpMinus26 = (int8_t)initQp;
  pps.ChromaQpIndexOffset = (int8_t)chromaQp;
  pps.SecondChromaQpIndexOffset = (int8_t)chromaQp;

  pps.DeblockingFilterControlPresentFlag = (uint8_t)BsReadBits(&bs, 1u);
  pps.ConstrainedIntraPredFlag = (uint8_t)BsReadBits(&bs, 1u);
  pps.RedundantPicCntPresentFlag = (uint8_t)BsReadBits(&bs, 1u);
  if (bs.Overflow) return false;

  /* Check for High-profile extensions (more_rbsp_data) */
  if (bs.BitPos + 8u < bs.BitLen) {
    /* Peek whether remaining bits are more than trailing 1-bit + zeros */
    size_t lastByte = rbspLen;
    while (lastByte > 0u && rbsp[lastByte - 1u] == 0u) lastByte--;
    if (lastByte > 0u) {
      uint8_t b = rbsp[lastByte - 1u];
      uint32_t tz = 0u;
      while (tz < 8u && ((b >> tz) & 1u) == 0u) tz++;
      size_t stopBit = (lastByte * 8u) - 1u - tz;
      if (bs.BitPos < stopBit) {
        pps.Transform8x8ModeFlag = (uint8_t)BsReadBits(&bs, 1u);
        pps.PicScalingMatrixPresentFlag = (uint8_t)BsReadBits(&bs, 1u);
        if (pps.PicScalingMatrixPresentFlag != 0u) {
          uint32_t n = 6u + ((Sps && Sps->ChromaFormatIdc != 3u) ? 2u : 6u) * pps.Transform8x8ModeFlag;
          for (uint32_t i = 0u; i < n; ++i) {
            uint8_t pres = (uint8_t)BsReadBits(&bs, 1u);
            if (i < 8u) pps.ScalingListPresent[i] = pres;
            if (pres) SkipScalingList(&bs, (i < 6u) ? 16u : 64u);
          }
        }
        int32_t c2 = BsReadSe(&bs);
        if (!bs.Overflow && c2 >= -12 && c2 <= 12) {
          pps.SecondChromaQpIndexOffset = (int8_t)c2;
        }
      }
    }
  }

  pps.Valid = true;
  *OutPps = pps;
  return true;
}

bool MtkH264ParseSliceHeader(const uint8_t *NalData, size_t NalSize,
                             const MTK_H264_SPS *Sps, const MTK_H264_PPS *Pps,
                             MTK_H264_SLICE_HDR *OutHdr) {
  if (!NalData || NalSize < 3u || !Sps || !Sps->Valid || !Pps || !Pps->Valid || !OutHdr) {
    return false;
  }
  uint8_t nalType = (uint8_t)(NalData[0] & 0x1Fu);
  if (nalType != H264_NAL_SLICE && nalType != H264_NAL_IDR_SLICE) return false;

  uint8_t rbsp[256];
  size_t copyLen = (NalSize - 1u > 256u) ? 256u : (NalSize - 1u);
  size_t rbspLen = MtkH264EbspToRbsp(NalData + 1u, copyLen, rbsp, sizeof(rbsp));
  if (rbspLen < 2u) return false;

  MTK_H264_SLICE_HDR hdr;
  for (size_t i = 0u; i < sizeof(hdr); ++i) ((uint8_t *)&hdr)[i] = 0u;
  hdr.NalRefIdc = (uint8_t)((NalData[0] >> 5) & 3u);
  hdr.NalUnitType = nalType;
  hdr.IsIdr = (nalType == H264_NAL_IDR_SLICE);

  H264_BS_READER bs;
  BsInit(&bs, rbsp, rbspLen);

  hdr.FirstMbInSlice = BsReadUe(&bs);
  uint32_t rawType = BsReadUe(&bs);
  if (rawType > 9u) return false;
  hdr.SliceType = (uint8_t)(rawType % 5u);
  if (hdr.SliceType > H264_SLICE_I) return false; /* Only I/P/B supported */

  uint32_t ppsId = BsReadUe(&bs);
  if (ppsId != Pps->PpsId) return false;
  hdr.PpsId = (uint8_t)ppsId;

  hdr.FrameNum = BsReadBits(&bs, (uint32_t)Sps->Log2MaxFrameNumMinus4 + 4u);
  if (!Sps->FrameMbsOnlyFlag) {
    hdr.FieldPicFlag = (uint8_t)BsReadBits(&bs, 1u);
    if (hdr.FieldPicFlag) {
      hdr.BottomFieldFlag = (uint8_t)BsReadBits(&bs, 1u);
    }
  }
  if (hdr.IsIdr) {
    hdr.IdrPicId = BsReadUe(&bs);
  }
  if (Sps->PicOrderCntType == 0u) {
    hdr.PicOrderCntLsb = BsReadBits(&bs, (uint32_t)Sps->Log2MaxPicOrderCntLsbMinus4 + 4u);
    hdr.PicOrderCnt = (int32_t)hdr.PicOrderCntLsb;
    if (Pps->BottomFieldPicOrderInFramePresentFlag && !hdr.FieldPicFlag) {
      hdr.DeltaPicOrderCntBottom = BsReadSe(&bs);
    }
  } else if (Sps->PicOrderCntType == 1u && !Sps->DeltaPicOrderAlwaysZeroFlag) {
    hdr.DeltaPicOrderCnt[0] = BsReadSe(&bs);
    if (Pps->BottomFieldPicOrderInFramePresentFlag && !hdr.FieldPicFlag) {
      hdr.DeltaPicOrderCnt[1] = BsReadSe(&bs);
    }
  } else if (Sps->PicOrderCntType == 2u) {
    /* ITU-T H.264 8.2.1.3: POC type 2 derives POC directly from FrameNum */
    if (hdr.IsIdr) {
      hdr.PicOrderCnt = 0;
    } else {
      hdr.PicOrderCnt = (hdr.NalRefIdc != 0u) ? (int32_t)(hdr.FrameNum * 2u)
                                              : (int32_t)(hdr.FrameNum * 2u - 1u);
    }
  }
  if (Pps->RedundantPicCntPresentFlag) {
    (void)BsReadUe(&bs);
  }
  if (hdr.SliceType == H264_SLICE_B) {
    hdr.DirectSpatialMvPredFlag = (uint8_t)BsReadBits(&bs, 1u);
  }

  hdr.NumRefIdxL0ActiveMinus1 = Pps->NumRefIdxL0DefaultActiveMinus1;
  hdr.NumRefIdxL1ActiveMinus1 = Pps->NumRefIdxL1DefaultActiveMinus1;
  if (hdr.SliceType == H264_SLICE_P || hdr.SliceType == H264_SLICE_B) {
    if (BsReadBits(&bs, 1u) != 0u) { /* num_ref_idx_active_override_flag */
      hdr.NumRefIdxL0ActiveMinus1 = (uint8_t)BsReadUe(&bs);
      if (hdr.SliceType == H264_SLICE_B) {
        hdr.NumRefIdxL1ActiveMinus1 = (uint8_t)BsReadUe(&bs);
      }
    }
  }

  /* Parse ref_pic_list_modification() */
  if (hdr.SliceType != H264_SLICE_I) {
    if (BsReadBits(&bs, 1u) != 0u) {
      for (uint32_t guard = 0u; guard < 32u; ++guard) {
        uint32_t op = BsReadUe(&bs);
        if (op == 3u || bs.Overflow) break;
        uint32_t val = BsReadUe(&bs);
        if (hdr.RefModL0Count < MTK_H264_MAX_REF_MODS) {
          hdr.RefModL0[hdr.RefModL0Count].Op = (uint8_t)op;
          hdr.RefModL0[hdr.RefModL0Count].Val = val;
          hdr.RefModL0Count++;
        }
      }
    }
    if (hdr.SliceType == H264_SLICE_B && BsReadBits(&bs, 1u) != 0u) {
      for (uint32_t guard = 0u; guard < 32u; ++guard) {
        uint32_t op = BsReadUe(&bs);
        if (op == 3u || bs.Overflow) break;
        uint32_t val = BsReadUe(&bs);
        if (hdr.RefModL1Count < MTK_H264_MAX_REF_MODS) {
          hdr.RefModL1[hdr.RefModL1Count].Op = (uint8_t)op;
          hdr.RefModL1[hdr.RefModL1Count].Val = val;
          hdr.RefModL1Count++;
        }
      }
    }
  }

  /* Parse pred_weight_table() if weighted prediction enabled; track if any non-default weight is used */
  if ((Pps->WeightedPredFlag && hdr.SliceType == H264_SLICE_P) ||
      (Pps->WeightedBipredIdc == 1u && hdr.SliceType == H264_SLICE_B)) {
    uint32_t lumaDenom = BsReadUe(&bs); /* luma_log2_weight_denom */
    uint32_t chromaDenom = 0u;
    if (Sps->ChromaFormatIdc != 0u) chromaDenom = BsReadUe(&bs);
    if (lumaDenom != 0u || chromaDenom != 0u) hdr.HasExplicitWeights = true;
    for (uint32_t i = 0u; i <= hdr.NumRefIdxL0ActiveMinus1; ++i) {
      if (BsReadBits(&bs, 1u)) {
        hdr.HasExplicitWeights = true;
        (void)BsReadSe(&bs); (void)BsReadSe(&bs);
      }
      if (Sps->ChromaFormatIdc != 0u && BsReadBits(&bs, 1u)) {
        hdr.HasExplicitWeights = true;
        (void)BsReadSe(&bs); (void)BsReadSe(&bs);
        (void)BsReadSe(&bs); (void)BsReadSe(&bs);
      }
    }
    if (hdr.SliceType == H264_SLICE_B) {
      for (uint32_t i = 0u; i <= hdr.NumRefIdxL1ActiveMinus1; ++i) {
        if (BsReadBits(&bs, 1u)) {
          hdr.HasExplicitWeights = true;
          (void)BsReadSe(&bs); (void)BsReadSe(&bs);
        }
        if (Sps->ChromaFormatIdc != 0u && BsReadBits(&bs, 1u)) {
          hdr.HasExplicitWeights = true;
          (void)BsReadSe(&bs); (void)BsReadSe(&bs);
          (void)BsReadSe(&bs); (void)BsReadSe(&bs);
        }
      }
    }
  }

  /* Parse dec_ref_pic_marking() */
  if (hdr.NalRefIdc != 0u) {
    if (hdr.IsIdr) {
      (void)BsReadBits(&bs, 2u); /* no_output_of_prior_pics + long_term_reference */
    } else if (BsReadBits(&bs, 1u) != 0u) { /* adaptive_ref_pic_marking_mode_flag */
      for (uint32_t guard = 0u; guard < 32u; ++guard) {
        uint32_t mmco = BsReadUe(&bs);
        if (mmco == 0u || bs.Overflow) break;
        uint32_t val = 0u;
        if (mmco == 1u || mmco == 3u) val = BsReadUe(&bs);
        if (mmco == 2u) val = BsReadUe(&bs);
        if (mmco == 3u || mmco == 6u) (void)BsReadUe(&bs);
        if (mmco == 4u) (void)BsReadUe(&bs);
        if (hdr.MmcoCount < MTK_H264_MAX_MMCOS) {
          hdr.Mmco[hdr.MmcoCount].Op = (uint8_t)mmco;
          hdr.Mmco[hdr.MmcoCount].Val = val;
          hdr.MmcoCount++;
        }
      }
    }
  }

  if (Pps->EntropyCodingModeFlag && hdr.SliceType != H264_SLICE_I) {
    hdr.CabacInitIdc = (uint8_t)BsReadUe(&bs);
  }
  int32_t qpDelta = BsReadSe(&bs);
  if (bs.Overflow) return false;
  hdr.SliceQpDelta = (int8_t)qpDelta;
  int32_t qp = 26 + (int32_t)Pps->PicInitQpMinus26 + qpDelta;
  if (qp < 0) qp = 0;
  if (qp > 51) qp = 51;
  hdr.SliceQp = qp;

  if (Pps->DeblockingFilterControlPresentFlag) {
    hdr.DisableDeblockingFilterIdc = (uint8_t)BsReadUe(&bs);
    if (hdr.DisableDeblockingFilterIdc != 1u) {
      hdr.SliceAlphaC0OffsetDiv2 = (int8_t)BsReadSe(&bs);
      hdr.SliceBetaOffsetDiv2 = (int8_t)BsReadSe(&bs);
    }
  }

  if (bs.Overflow) return false;
  hdr.SliceHeaderBits = (uint32_t)bs.BitPos;
  if (Pps->EntropyCodingModeFlag != 0u) {
    hdr.SliceHeaderBits = (hdr.SliceHeaderBits + 7u) & ~7u; /* CABAC byte alignment */
  }
  hdr.Valid = true;
  *OutHdr = hdr;
  return true;
}

/* ---- Minimal Bit Writer for H.264 Baseline SPS/PPS (VENC) ---- */
typedef struct {
  uint8_t *Buf;
  size_t   Cap;
  size_t   BitPos;
} H264_BS_WRITER;

static void BwPutBits(H264_BS_WRITER *w, uint32_t val, uint32_t n) {
  for (uint32_t i = 0u; i < n; ++i) {
    size_t byteIdx = w->BitPos >> 3;
    if (byteIdx >= w->Cap) return;
    if ((w->BitPos & 7u) == 0u) w->Buf[byteIdx] = 0u;
    uint32_t bit = (val >> (n - 1u - i)) & 1u;
    w->Buf[byteIdx] |= (uint8_t)(bit << (7u - (w->BitPos & 7u)));
    w->BitPos++;
  }
}

static void BwPutUe(H264_BS_WRITER *w, uint32_t val) {
  uint32_t code = val + 1u;
  uint32_t bits = 0u;
  uint32_t tmp = code;
  while (tmp > 1u) { tmp >>= 1; bits++; }
  BwPutBits(w, 0u, bits);
  BwPutBits(w, code, bits + 1u);
}

static void BwPutSe(H264_BS_WRITER *w, int32_t val) {
  uint32_t code = (val <= 0) ? (uint32_t)(-val * 2) : (uint32_t)(val * 2 - 1);
  BwPutUe(w, code);
}

static size_t BwFinishRbspToAnnexB(const H264_BS_WRITER *w, uint8_t nalHdr,
                                   uint8_t *dst, size_t cap) {
  if (cap < 6u) return 0u;
  size_t rbspBytes = (w->BitPos + 7u) >> 3;
  size_t out = 0u;
  dst[out++] = 0x00u; dst[out++] = 0x00u; dst[out++] = 0x00u; dst[out++] = 0x01u;
  dst[out++] = nalHdr;
  uint32_t zeros = 0u;
  for (size_t i = 0u; i < rbspBytes && out + 2u < cap; ++i) {
    uint8_t c = w->Buf[i];
    if (zeros >= 2u && c <= 0x03u) {
      dst[out++] = 0x03u;
      zeros = 0u;
    }
    dst[out++] = c;
    zeros = (c == 0x00u) ? (zeros + 1u) : 0u;
  }
  return out;
}

size_t MtkH264WriteBaselineSpsPps(uint32_t Width, uint32_t Height, uint8_t LevelIdc,
                                  uint8_t *OutBuf, size_t OutCap) {
  if (!OutBuf || OutCap < 32u || Width < 16u || Height < 16u || Width > 4096u || Height > 4096u) {
    return 0u;
  }
  uint32_t mbW = (Width + 15u) >> 4;
  uint32_t mbH = (Height + 15u) >> 4;
  uint32_t cropR = ((mbW * 16u) - Width) >> 1;
  uint32_t cropB = ((mbH * 16u) - Height) >> 1;

  uint8_t tmp[64];
  H264_BS_WRITER w = { tmp, sizeof(tmp), 0u };
  BwPutBits(&w, 66u, 8u);        /* Baseline profile_idc */
  BwPutBits(&w, 0xC0u, 8u);      /* constraint_set0 + set1 */
  BwPutBits(&w, LevelIdc, 8u);   /* level_idc (e.g. 40 = 4.0) */
  BwPutUe(&w, 0u);               /* sps_id = 0 */
  BwPutUe(&w, 0u);               /* log2_max_frame_num_minus4 = 0 */
  BwPutUe(&w, 0u);               /* pic_order_cnt_type = 0 */
  BwPutUe(&w, 0u);               /* log2_max_pic_order_cnt_lsb_minus4 = 0 */
  BwPutUe(&w, 1u);               /* max_num_ref_frames = 1 */
  BwPutBits(&w, 0u, 1u);         /* gaps_in_frame_num_allowed = 0 */
  BwPutUe(&w, mbW - 1u);         /* pic_width_in_mbs_minus1 */
  BwPutUe(&w, mbH - 1u);         /* pic_height_in_map_units_minus1 */
  BwPutBits(&w, 1u, 1u);         /* frame_mbs_only_flag = 1 */
  BwPutBits(&w, 1u, 1u);         /* direct_8x8_inference_flag = 1 */
  if (cropR != 0u || cropB != 0u) {
    BwPutBits(&w, 1u, 1u);
    BwPutUe(&w, 0u); BwPutUe(&w, cropR); BwPutUe(&w, 0u); BwPutUe(&w, cropB);
  } else {
    BwPutBits(&w, 0u, 1u);
  }
  BwPutBits(&w, 0u, 1u);         /* vui_parameters_present_flag = 0 */
  BwPutBits(&w, 1u, 1u);         /* rbsp_stop_one_bit */
  size_t spsLen = BwFinishRbspToAnnexB(&w, 0x67u, OutBuf, OutCap);

  w.BitPos = 0u;
  BwPutUe(&w, 0u);               /* pps_id = 0 */
  BwPutUe(&w, 0u);               /* sps_id = 0 */
  BwPutBits(&w, 0u, 1u);         /* entropy_coding_mode_flag = 0 (CAVLC) */
  BwPutBits(&w, 0u, 1u);         /* bottom_field_pic_order_present = 0 */
  BwPutUe(&w, 0u);               /* num_slice_groups_minus1 = 0 */
  BwPutUe(&w, 0u);               /* num_ref_idx_l0_default_active_minus1 = 0 */
  BwPutUe(&w, 0u);               /* num_ref_idx_l1_default_active_minus1 = 0 */
  BwPutBits(&w, 0u, 1u);         /* weighted_pred_flag = 0 */
  BwPutBits(&w, 0u, 2u);         /* weighted_bipred_idc = 0 */
  BwPutSe(&w, 0);                /* pic_init_qp_minus26 = 0 */
  BwPutSe(&w, 0);                /* pic_init_qs_minus26 = 0 */
  BwPutSe(&w, 0);                /* chroma_qp_index_offset = 0 */
  BwPutBits(&w, 1u, 1u);         /* deblocking_filter_control_present = 1 */
  BwPutBits(&w, 0u, 1u);         /* constrained_intra_pred = 0 */
  BwPutBits(&w, 0u, 1u);         /* redundant_pic_cnt_present = 0 */
  BwPutBits(&w, 1u, 1u);         /* rbsp_stop_one_bit */
  size_t ppsLen = BwFinishRbspToAnnexB(&w, 0x68u, OutBuf + spsLen, OutCap - spsLen);

  return (spsLen > 0u && ppsLen > 0u) ? (spsLen + ppsLen) : 0u;
}
