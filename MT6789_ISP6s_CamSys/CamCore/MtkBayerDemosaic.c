/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * High-Speed Pure-Integer MTISP Packed RAW10 -> NV12 / YUY2 Demosaic Pipeline.
 * Uses L1-cached 64-bit burst row copying (eliminates uncached DMA byte-load stalls),
 * precomputed X-step LUT (zero inner-loop division), 4:2:0 sparse chroma computation,
 * black-level subtraction, gray-world AWB, sRGB gamma LUT, and live AE green luma export.
 * Zero floating-point operations (100% kernel-mode ARM64 safe).
 */
#include <stddef.h>
#include "MtkCamCore.h"

/* 256-entry approximate sRGB gamma LUT (linear 0..255 -> gamma 2.2 0..255) */
static const uint8_t kGammaLut[256] = {
    0, 14, 21, 26, 31, 35, 39, 43, 46, 49, 52, 55, 58, 60, 63, 65,
   68, 70, 72, 74, 77, 79, 81, 83, 85, 86, 88, 90, 92, 94, 95, 97,
   99,100,102,104,105,107,108,110,111,113,114,115,117,118,120,121,
  122,124,125,126,128,129,130,131,133,134,135,136,137,139,140,141,
  142,143,144,146,147,148,149,150,151,152,153,154,155,156,157,158,
  159,160,161,162,163,164,165,166,167,168,169,170,171,172,173,174,
  175,176,177,178,179,179,180,181,182,183,184,185,186,186,187,188,
  189,190,191,191,192,193,194,195,196,196,197,198,199,200,200,201,
  202,203,203,204,205,206,206,207,208,209,209,210,211,212,212,213,
  214,214,215,216,217,217,218,219,219,220,221,221,222,223,223,224,
  225,225,226,227,227,228,229,229,230,231,231,232,232,233,234,234,
  235,236,236,237,237,238,239,239,240,240,241,242,242,243,243,244,
  244,245,246,246,247,247,248,248,249,250,250,251,251,252,252,253,
  253,254,254,255,255,255,255,255,255,255,255,255,255,255,255,255,
  255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
  255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255
};

/* 128-bit pair burst copy (ldp/stp on ARM64) from Normal-NC DMA row into L1-cached scratch */
static void CopyDmaRowFast(uint8_t *dst, const uint8_t *src, uint32_t len) {
  uint64_t *d64 = (uint64_t *)dst;
  const uint64_t *s64 = (const uint64_t *)src;
  uint32_t q = len >> 3;
  uint32_t i = 0u;
  for (; i + 3u < q; i += 4u) {
    uint64_t v0 = s64[i];
    uint64_t v1 = s64[i + 1u];
    uint64_t v2 = s64[i + 2u];
    uint64_t v3 = s64[i + 3u];
    d64[i]      = v0;
    d64[i + 1u] = v1;
    d64[i + 2u] = v2;
    d64[i + 3u] = v3;
  }
  for (; i < q; ++i) {
    d64[i] = s64[i];
  }
  for (i = q << 3; i < len; ++i) {
    dst[i] = src[i];
  }
}

/* Fast packed MTISP RAW10 pair read at EVEN pixel index (sub=0 -> pix 0,1; sub=1 -> pix 2,3).
 * Only reads 3 contiguous L1-cached bytes per row! */
static __inline void SamplePackedPairFast(const uint8_t *row, uint32_t grp, uint8_t sub,
                                          uint32_t *p0, uint32_t *p1) {
  if (sub == 0u) {
    uint32_t b0 = row[grp];
    uint32_t b1 = row[grp + 1u];
    uint32_t b2 = row[grp + 2u];
    *p0 = b0 | ((b1 & 0x03u) << 8);
    *p1 = (b1 >> 2) | ((b2 & 0x0Fu) << 6);
  } else {
    uint32_t b2 = row[grp + 2u];
    uint32_t b3 = row[grp + 3u];
    uint32_t b4 = row[grp + 4u];
    *p0 = (b2 >> 4) | ((b3 & 0x3Fu) << 4);
    *p1 = (b3 >> 6) | (b4 << 2);
  }
}

static __inline uint32_t SampleRaw10(const uint8_t *row, uint32_t x, uint32_t packed10) {
  if (packed10) {
    uint32_t grp = (x >> 2) * 5u;
    switch (x & 3u) {
      case 0u: return (uint32_t)row[grp + 0u] | (((uint32_t)row[grp + 1u] & 0x03u) << 8);
      case 1u: return ((uint32_t)row[grp + 1u] >> 2) | (((uint32_t)row[grp + 2u] & 0x0Fu) << 6);
      case 2u: return ((uint32_t)row[grp + 2u] >> 4) | (((uint32_t)row[grp + 3u] & 0x3Fu) << 4);
      default: return ((uint32_t)row[grp + 3u] >> 6) | ((uint32_t)row[grp + 4u] << 2);
    }
  }
  return ((uint32_t)row[x * 2u] | ((uint32_t)row[x * 2u + 1u] << 8)) & 0x3FFu;
}

static __inline void MapBayerQuad(uint32_t p00, uint32_t p01, uint32_t p10, uint32_t p11,
                                  uint32_t bayer_order,
                                  uint32_t *out_r, uint32_t *out_g, uint32_t *out_b) {
  switch (bayer_order) {
    case CAM_BAYER_GRBG: *out_r = p01; *out_g = (p00 + p11) >> 1; *out_b = p10; break;
    case CAM_BAYER_RGGB: *out_r = p00; *out_g = (p01 + p10) >> 1; *out_b = p11; break;
    case CAM_BAYER_GBRG: *out_r = p10; *out_g = (p00 + p11) >> 1; *out_b = p01; break;
    case CAM_BAYER_BGGR:
    default:             *out_r = p11; *out_g = (p01 + p10) >> 1; *out_b = p00; break;
  }
}

static __inline void SampleBayerQuad(const uint8_t *r0, const uint8_t *r1, uint32_t qx,
                                     uint32_t bayer_order, uint32_t packed10,
                                     uint32_t *out_r, uint32_t *out_g, uint32_t *out_b) {
  uint32_t p00 = SampleRaw10(r0, qx,      packed10);
  uint32_t p01 = SampleRaw10(r0, qx + 1u, packed10);
  uint32_t p10 = SampleRaw10(r1, qx,      packed10);
  uint32_t p11 = SampleRaw10(r1, qx + 1u, packed10);
  MapBayerQuad(p00, p01, p10, p11, bayer_order, out_r, out_g, out_b);
}

static __inline uint8_t ClampU8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

static void ComputeGainsFromSums(uint64_t sum_r, uint64_t sum_g, uint64_t sum_b, uint32_t cnt,
                                 uint32_t *gain_r_q8, uint32_t *gain_g_q8, uint32_t *gain_b_q8,
                                 uint32_t *out_avg_g) {
  if (cnt == 0u) {
    *gain_r_q8 = 256u; *gain_g_q8 = 256u; *gain_b_q8 = 256u;
    if (out_avg_g) *out_avg_g = 200u;
    return;
  }
  {
    uint32_t avg_g = (uint32_t)(sum_g / cnt);
    uint32_t avg_r = (uint32_t)(sum_r / cnt);
    uint32_t avg_b = (uint32_t)(sum_b / cnt);
    uint32_t base_q8 = (avg_g > 6u) ? ((250u * 256u) / avg_g) : 512u;
    if (out_avg_g) *out_avg_g = avg_g;
    if (base_q8 < 180u) base_q8 = 180u;
    if (base_q8 > 1152u) base_q8 = 1152u;
    uint32_t gr = (avg_r > 8u) ? ((base_q8 * avg_g) / avg_r) : base_q8;
    uint32_t gb = (avg_b > 8u) ? ((base_q8 * avg_g) / avg_b) : base_q8;
    if (gr < (base_q8 * 6u) / 10u) gr = (base_q8 * 6u) / 10u;
    if (gr > (base_q8 * 22u) / 10u) gr = (base_q8 * 22u) / 10u;
    if (gb < (base_q8 * 6u) / 10u) gb = (base_q8 * 6u) / 10u;
    if (gb > (base_q8 * 22u) / 10u) gb = (base_q8 * 22u) / 10u;
    *gain_r_q8 = gr;
    *gain_g_q8 = base_q8;
    *gain_b_q8 = gb;
  }
}

/* Fast sparse 20x20 grid AWB + digital trim + export raw average green (0..959) for HW AE/AG */
static void ComputeAutoGains(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                             uint32_t bayer_order, uint32_t packed10,
                             uint32_t *gain_r_q8, uint32_t *gain_g_q8, uint32_t *gain_b_q8,
                             uint32_t *out_avg_g) {
  uint64_t sum_r = 1u, sum_g = 1u, sum_b = 1u;
  uint32_t cnt = 0u;
  uint32_t y, x;
  uint32_t step_y = (src_h / 20u) & ~1u;
  uint32_t step_x = (src_w / 20u) & ~1u;
  if (step_y < 2u) step_y = 2u;
  if (step_x < 2u) step_x = 2u;

  for (y = step_y; y + 1u < src_h - step_y; y += step_y) {
    const uint8_t *r0 = raw10 + (size_t)y * src_stride;
    const uint8_t *r1 = r0 + src_stride;
    for (x = step_x; x + 1u < src_w - step_x; x += step_x) {
      uint32_t r, g, b;
      SampleBayerQuad(r0, r1, x, bayer_order, packed10, &r, &g, &b);
      r = (r > 64u) ? (r - 64u) : 0u;
      g = (g > 64u) ? (g - 64u) : 0u;
      b = (b > 64u) ? (b - 64u) : 0u;
      sum_r += r; sum_g += g; sum_b += b;
      cnt++;
    }
  }
  ComputeGainsFromSums(sum_r, sum_g, sum_b, cnt, gain_r_q8, gain_g_q8, gain_b_q8, out_avg_g);
}

void MtkBayerRaw10PackedToNv12Ex(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                                 uint32_t bayer_order, uint32_t packed10,
                                 uint8_t *dst_nv12, uint32_t dst_w, uint32_t dst_h,
                                 MTK_CAM_DEMOSAIC_SCRATCH *scratch, uint32_t *out_avg_g) {
  uint32_t gr, gg, gb;
  uint8_t *dst_y = dst_nv12;
  uint8_t *dst_uv = dst_nv12 + (size_t)dst_w * dst_h;
  uint32_t active_bytes = packed10 ? (((src_w + 3u) / 4u) * 5u) : (src_w * 2u);
  uint32_t use_fast = (scratch != NULL && packed10 != 0u && dst_w <= 1920u &&
                       active_bytes <= sizeof(scratch->row0)) ? 1u : 0u;
  uint32_t prev_sy = 0xFFFFFFFFu;
  uint32_t dy, dx;
  if (!raw10 || !dst_nv12 || src_w < 4u || src_h < 4u || dst_w < 2u || dst_h < 2u) return;

  if (use_fast && scratch->gains_valid) {
    gr = scratch->gain_r_q8;
    gg = scratch->gain_g_q8;
    gb = scratch->gain_b_q8;
  } else {
    ComputeAutoGains(raw10, src_w, src_h, src_stride, bayer_order, packed10, &gr, &gg, &gb, out_avg_g);
    if (use_fast) {
      scratch->gain_r_q8 = gr;
      scratch->gain_g_q8 = gg;
      scratch->gain_b_q8 = gb;
      scratch->avg_g = out_avg_g ? *out_avg_g : 200u;
      scratch->gains_valid = 1u;
    }
  }

  if (use_fast) {
    uint64_t sum_r = 1u, sum_g = 1u, sum_b = 1u;
    uint32_t stat_cnt = 0u;
    /* Precompute X group byte offsets once per frame (ZERO divisions in pixel loop!) */
    for (dx = 0u; dx < dst_w; ++dx) {
      uint32_t sx = ((dx * (src_w - 2u)) / dst_w) & ~1u;
      scratch->sx_grp[dx] = (uint16_t)((sx >> 2) * 5u);
      scratch->sx_sub[dx] = (uint8_t)((sx & 2u) ? 1u : 0u);
    }

    for (dy = 0u; dy < dst_h; ++dy) {
      uint32_t sy = ((dy * (src_h - 2u)) / dst_h) & ~1u;
      const uint8_t *r0 = scratch->row0;
      const uint8_t *r1 = scratch->row1;
      uint8_t *y_row = dst_y + (size_t)dy * dst_w;
      uint8_t *uv_row = ((dy & 1u) == 0u) ? (dst_uv + (size_t)(dy >> 1) * dst_w) : NULL;
      uint32_t sample_row = ((dy & 31u) == 16u) ? 1u : 0u;

      if (sy != prev_sy) {
        const uint8_t *src0 = raw10 + (size_t)sy * src_stride;
        CopyDmaRowFast(scratch->row0, src0, active_bytes);
        CopyDmaRowFast(scratch->row1, src0 + src_stride, active_bytes);
        prev_sy = sy;
      }

      if (uv_row) {
        /* Even output row: emit Y for all pixels, U/V only on even dx */
        for (dx = 0u; dx < dst_w; ++dx) {
          uint32_t grp = scratch->sx_grp[dx];
          uint8_t  sub = scratch->sx_sub[dx];
          uint32_t p00, p01, p10, p11, rv, gv, bv;
          uint8_t r8, g8, b8;
          SamplePackedPairFast(r0, grp, sub, &p00, &p01);
          SamplePackedPairFast(r1, grp, sub, &p10, &p11);
          MapBayerQuad(p00, p01, p10, p11, bayer_order, &rv, &gv, &bv);
          rv = (rv > 64u) ? (rv - 64u) : 0u;
          gv = (gv > 64u) ? (gv - 64u) : 0u;
          bv = (bv > 64u) ? (bv - 64u) : 0u;
          if (sample_row && ((dx & 31u) == 16u)) {
            sum_r += rv; sum_g += gv; sum_b += bv; stat_cnt++;
          }
          rv = (rv * gr) >> 10; if (rv > 255u) rv = 255u;
          gv = (gv * gg) >> 10; if (gv > 255u) gv = 255u;
          bv = (bv * gb) >> 10; if (bv > 255u) bv = 255u;
          r8 = kGammaLut[rv]; g8 = kGammaLut[gv]; b8 = kGammaLut[bv];
          y_row[dx] = (uint8_t)(((66u * r8 + 129u * g8 + 25u * b8 + 128u) >> 8) + 16u);
          if ((dx & 1u) == 0u) {
            int32_t ui = ((-38 * (int32_t)r8 - 74 * (int32_t)g8 + 112 * (int32_t)b8 + 128) >> 8) + 128;
            int32_t vi = ((112 * (int32_t)r8 - 94 * (int32_t)g8 -  18 * (int32_t)b8 + 128) >> 8) + 128;
            uv_row[dx]      = ClampU8(ui);
            uv_row[dx + 1u] = ClampU8(vi);
          }
        }
      } else {
        /* Odd output row: Y only (zero chroma computation!) */
        for (dx = 0u; dx < dst_w; ++dx) {
          uint32_t grp = scratch->sx_grp[dx];
          uint8_t  sub = scratch->sx_sub[dx];
          uint32_t p00, p01, p10, p11, rv, gv, bv;
          uint8_t r8, g8, b8;
          SamplePackedPairFast(r0, grp, sub, &p00, &p01);
          SamplePackedPairFast(r1, grp, sub, &p10, &p11);
          MapBayerQuad(p00, p01, p10, p11, bayer_order, &rv, &gv, &bv);
          rv = (rv > 64u) ? (rv - 64u) : 0u;
          gv = (gv > 64u) ? (gv - 64u) : 0u;
          bv = (bv > 64u) ? (bv - 64u) : 0u;
          rv = (rv * gr) >> 10; if (rv > 255u) rv = 255u;
          gv = (gv * gg) >> 10; if (gv > 255u) gv = 255u;
          bv = (bv * gb) >> 10; if (bv > 255u) bv = 255u;
          r8 = kGammaLut[rv]; g8 = kGammaLut[gv]; b8 = kGammaLut[bv];
          y_row[dx] = (uint8_t)(((66u * r8 + 129u * g8 + 25u * b8 + 128u) >> 8) + 16u);
        }
      }
    }
    if (stat_cnt > 0u) {
      uint32_t ngr, ngg, ngb, navg = 200u;
      ComputeGainsFromSums(sum_r, sum_g, sum_b, stat_cnt, &ngr, &ngg, &ngb, &navg);
      /* Smooth 1-frame feedback (75% prev + 25% new) eliminates flicker and extra DMA reads */
      scratch->gain_r_q8 = (scratch->gain_r_q8 * 3u + ngr) >> 2;
      scratch->gain_g_q8 = (scratch->gain_g_q8 * 3u + ngg) >> 2;
      scratch->gain_b_q8 = (scratch->gain_b_q8 * 3u + ngb) >> 2;
      scratch->avg_g     = navg;
      if (out_avg_g) *out_avg_g = navg;
    } else if (out_avg_g) {
      *out_avg_g = scratch->avg_g;
    }
    return;
  }

  /* Fallback path (no scratch or unpacked 16-bit) */
  for (dy = 0u; dy < dst_h; ++dy) {
    uint32_t sy = ((dy * (src_h - 2u)) / dst_h) & ~1u;
    const uint8_t *r0 = raw10 + (size_t)sy * src_stride;
    const uint8_t *r1 = r0 + src_stride;
    uint8_t *y_row = dst_y + (size_t)dy * dst_w;
    uint8_t *uv_row = ((dy & 1u) == 0u) ? (dst_uv + (size_t)(dy >> 1) * dst_w) : NULL;

    for (dx = 0u; dx < dst_w; ++dx) {
      uint32_t sx = ((dx * (src_w - 2u)) / dst_w) & ~1u;
      uint32_t rv, gv, bv;
      uint8_t r8, g8, b8;
      SampleBayerQuad(r0, r1, sx, bayer_order, packed10, &rv, &gv, &bv);
      rv = (rv > 64u) ? (rv - 64u) : 0u;
      gv = (gv > 64u) ? (gv - 64u) : 0u;
      bv = (bv > 64u) ? (bv - 64u) : 0u;
      rv = (rv * gr) >> 10; if (rv > 255u) rv = 255u;
      gv = (gv * gg) >> 10; if (gv > 255u) gv = 255u;
      bv = (bv * gb) >> 10; if (bv > 255u) bv = 255u;
      r8 = kGammaLut[rv]; g8 = kGammaLut[gv]; b8 = kGammaLut[bv];
      y_row[dx] = (uint8_t)(((66u * r8 + 129u * g8 + 25u * b8 + 128u) >> 8) + 16u);
      if (uv_row && ((dx & 1u) == 0u)) {
        int32_t ui = ((-38 * (int32_t)r8 - 74 * (int32_t)g8 + 112 * (int32_t)b8 + 128) >> 8) + 128;
        int32_t vi = ((112 * (int32_t)r8 - 94 * (int32_t)g8 -  18 * (int32_t)b8 + 128) >> 8) + 128;
        uv_row[dx]      = ClampU8(ui);
        uv_row[dx + 1u] = ClampU8(vi);
      }
    }
  }
}

void MtkBayerRaw10PackedToYuy2Ex(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                                 uint32_t bayer_order, uint32_t packed10,
                                 uint8_t *dst_yuy2, uint32_t dst_w, uint32_t dst_h,
                                 MTK_CAM_DEMOSAIC_SCRATCH *scratch, uint32_t *out_avg_g) {
  uint32_t gr, gg, gb;
  uint32_t active_bytes = packed10 ? (((src_w + 3u) / 4u) * 5u) : (src_w * 2u);
  uint32_t use_fast = (scratch != NULL && packed10 != 0u && dst_w <= 1920u &&
                       active_bytes <= sizeof(scratch->row0)) ? 1u : 0u;
  uint32_t prev_sy = 0xFFFFFFFFu;
  uint32_t dy, dx;
  if (!raw10 || !dst_yuy2 || src_w < 4u || src_h < 4u || dst_w < 2u || dst_h < 2u) return;

  ComputeAutoGains(raw10, src_w, src_h, src_stride, bayer_order, packed10, &gr, &gg, &gb, out_avg_g);

  if (use_fast) {
    for (dx = 0u; dx < dst_w; ++dx) {
      uint32_t sx = ((dx * (src_w - 2u)) / dst_w) & ~1u;
      scratch->sx_grp[dx] = (uint16_t)((sx >> 2) * 5u);
      scratch->sx_sub[dx] = (uint8_t)((sx & 2u) ? 1u : 0u);
    }
  }

  for (dy = 0u; dy < dst_h; ++dy) {
    uint32_t sy = ((dy * (src_h - 2u)) / dst_h) & ~1u;
    const uint8_t *r0;
    const uint8_t *r1;
    uint8_t *row = dst_yuy2 + (size_t)dy * dst_w * 2u;

    if (use_fast) {
      if (sy != prev_sy) {
        const uint8_t *src0 = raw10 + (size_t)sy * src_stride;
        CopyDmaRowFast(scratch->row0, src0, active_bytes);
        CopyDmaRowFast(scratch->row1, src0 + src_stride, active_bytes);
        prev_sy = sy;
      }
      r0 = scratch->row0;
      r1 = scratch->row1;
    } else {
      r0 = raw10 + (size_t)sy * src_stride;
      r1 = r0 + src_stride;
    }

    for (dx = 0u; dx + 1u < dst_w; dx += 2u) {
      uint32_t r0v, g0v, b0v, r1v, g1v, b1v;
      uint8_t r8a, g8a, b8a, r8b, g8b, b8b;
      if (use_fast) {
        uint32_t p00, p01, p10, p11;
        SamplePackedPairFast(r0, scratch->sx_grp[dx],      scratch->sx_sub[dx],      &p00, &p01);
        SamplePackedPairFast(r1, scratch->sx_grp[dx],      scratch->sx_sub[dx],      &p10, &p11);
        MapBayerQuad(p00, p01, p10, p11, bayer_order, &r0v, &g0v, &b0v);
        SamplePackedPairFast(r0, scratch->sx_grp[dx + 1u], scratch->sx_sub[dx + 1u], &p00, &p01);
        SamplePackedPairFast(r1, scratch->sx_grp[dx + 1u], scratch->sx_sub[dx + 1u], &p10, &p11);
        MapBayerQuad(p00, p01, p10, p11, bayer_order, &r1v, &g1v, &b1v);
      } else {
        uint32_t sx0 = ((dx * (src_w - 2u)) / dst_w) & ~1u;
        uint32_t sx1 = (((dx + 1u) * (src_w - 2u)) / dst_w) & ~1u;
        SampleBayerQuad(r0, r1, sx0, bayer_order, packed10, &r0v, &g0v, &b0v);
        SampleBayerQuad(r0, r1, sx1, bayer_order, packed10, &r1v, &g1v, &b1v);
      }
      r0v = (r0v > 64u) ? (r0v - 64u) : 0u; g0v = (g0v > 64u) ? (g0v - 64u) : 0u; b0v = (b0v > 64u) ? (b0v - 64u) : 0u;
      r1v = (r1v > 64u) ? (r1v - 64u) : 0u; g1v = (g1v > 64u) ? (g1v - 64u) : 0u; b1v = (b1v > 64u) ? (b1v - 64u) : 0u;
      r0v = (r0v * gr) >> 10; if (r0v > 255u) r0v = 255u;
      g0v = (g0v * gg) >> 10; if (g0v > 255u) g0v = 255u;
      b0v = (b0v * gb) >> 10; if (b0v > 255u) b0v = 255u;
      r1v = (r1v * gr) >> 10; if (r1v > 255u) r1v = 255u;
      g1v = (g1v * gg) >> 10; if (g1v > 255u) g1v = 255u;
      b1v = (b1v * gb) >> 10; if (b1v > 255u) b1v = 255u;
      r8a = kGammaLut[r0v]; g8a = kGammaLut[g0v]; b8a = kGammaLut[b0v];
      r8b = kGammaLut[r1v]; g8b = kGammaLut[g1v]; b8b = kGammaLut[b1v];
      row[dx * 2u + 0u] = (uint8_t)(((66u * r8a + 129u * g8a + 25u * b8a + 128u) >> 8) + 16u);
      row[dx * 2u + 1u] = ClampU8(((-38 * (int32_t)r8a - 74 * (int32_t)g8a + 112 * (int32_t)b8a + 128) >> 8) + 128);
      row[dx * 2u + 2u] = (uint8_t)(((66u * r8b + 129u * g8b + 25u * b8b + 128u) >> 8) + 16u);
      row[dx * 2u + 3u] = ClampU8(((112 * (int32_t)r8a - 94 * (int32_t)g8a -  18 * (int32_t)b8a + 128) >> 8) + 128);
    }
  }
}

void MtkBayerRaw10PackedToNv12(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                               uint32_t bayer_order, uint32_t packed10,
                               uint8_t *dst_nv12, uint32_t dst_w, uint32_t dst_h) {
  MtkBayerRaw10PackedToNv12Ex(raw10, src_w, src_h, src_stride, bayer_order, packed10,
                              dst_nv12, dst_w, dst_h, NULL, NULL);
}

void MtkBayerRaw10PackedToYuy2(const uint8_t *raw10, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                               uint32_t bayer_order, uint32_t packed10,
                               uint8_t *dst_yuy2, uint32_t dst_w, uint32_t dst_h) {
  MtkBayerRaw10PackedToYuy2Ex(raw10, src_w, src_h, src_stride, bayer_order, packed10,
                              dst_yuy2, dst_w, dst_h, NULL, NULL);
}
