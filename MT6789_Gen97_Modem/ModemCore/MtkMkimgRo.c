/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MediaTek MKIMG (0x58881688 / 0x58891689) partition reader.
 * Zero __chkstk / zero heap allocations; caller supplies one 4 KiB scratch block.
 */
#include "MtkMkimgRo.h"

static uint32_t mk_rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void mk_copy(uint8_t *dst, const uint8_t *src, uint32_t n) {
  uint32_t i;
  for (i = 0u; i < n; ++i) dst[i] = src[i];
}

static int mk_streq(const char *a, const char *b) {
  uint32_t i = 0u;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    ++i;
  }
  return a[i] == b[i];
}

int MtkMkimgRoReadRange(MTK_MKIMG_READ_BLOCKS_FN read_fn,
                        void *ctx,
                        uint64_t part_bytes,
                        uint64_t byte_off,
                        uint8_t *out_buf,
                        uint32_t len,
                        uint8_t *scratch_4k) {
  uint32_t done = 0u;
  if (!read_fn || !out_buf || !scratch_4k) return 0;
  if (byte_off > part_bytes || (uint64_t)len > part_bytes - byte_off) return 0;

  while (done < len) {
    uint64_t cur = byte_off + done;
    uint64_t lba = cur / MTK_MKIMG_BLOCK_BYTES;
    uint32_t in_blk = (uint32_t)(cur % MTK_MKIMG_BLOCK_BYTES);
    uint32_t rem = len - done;

    /* Fast path: aligned multi-block read directly into out_buf (up to 32 blocks) */
    if (in_blk == 0u && rem >= MTK_MKIMG_BLOCK_BYTES) {
      uint32_t blks = rem / MTK_MKIMG_BLOCK_BYTES;
      if (blks > 32u) blks = 32u;
      if (!read_fn(ctx, lba, blks, out_buf + done)) return 0;
      done += blks * MTK_MKIMG_BLOCK_BYTES;
    } else {
      uint32_t take = MTK_MKIMG_BLOCK_BYTES - in_blk;
      if (take > rem) take = rem;
      if (!read_fn(ctx, lba, 1u, scratch_4k)) return 0;
      mk_copy(out_buf + done, scratch_4k + in_blk, take);
      done += take;
    }
  }
  return 1;
}

int MtkMkimgRoFind(MTK_MKIMG_READ_BLOCKS_FN read_fn,
                   void *ctx,
                   uint64_t part_bytes,
                   const char *target_name,
                   uint8_t *scratch_4k,
                   MTK_MKIMG_ENTRY_INFO *out_info) {
  uint64_t off = 0ULL;
  uint32_t iter;
  uint8_t hdr[512];

  if (!read_fn || !target_name || !scratch_4k || !out_info || part_bytes < 512ULL) {
    return 0;
  }

  for (iter = 0u; iter < 64u && off + 512ULL <= part_bytes; ++iter) {
    uint32_t magic, dsize, magic2, hdr_sz, align_sz, list_end, dsize_ext;
    uint64_t total_dsize, aligned_dsize, next_off;
    char name[36];
    uint32_t i;

    if (!MtkMkimgRoReadRange(read_fn, ctx, part_bytes, off, hdr, 512u, scratch_4k)) {
      return 0;
    }
    magic = mk_rd32(hdr + 0u);
    if (magic != MTK_MKIMG_MAGIC1) return 0;

    dsize = mk_rd32(hdr + 4u);
    for (i = 0u; i < 32u && hdr[8u + i] != 0u; ++i) {
      name[i] = (char)hdr[8u + i];
    }
    name[i] = 0;

    magic2    = mk_rd32(hdr + 0x30u);
    hdr_sz    = 512u;
    align_sz  = 16u;
    list_end  = 0u;
    dsize_ext = 0u;
    if (magic2 == MTK_MKIMG_MAGIC2) {
      hdr_sz    = mk_rd32(hdr + 0x34u);
      list_end  = mk_rd32(hdr + 0x40u);
      align_sz  = mk_rd32(hdr + 0x44u);
      dsize_ext = mk_rd32(hdr + 0x48u);
      if (hdr_sz < 512u || hdr_sz > 65536u) hdr_sz = 512u;
      if (align_sz == 0u || align_sz > 65536u) align_sz = 16u;
    }

    total_dsize = (uint64_t)dsize | ((uint64_t)dsize_ext << 32);
    if (total_dsize > part_bytes || off + (uint64_t)hdr_sz > part_bytes ||
        total_dsize > part_bytes - (off + (uint64_t)hdr_sz)) {
      return 0;
    }

    if (mk_streq(name, target_name)) {
      if (total_dsize > 0xFFFFFFFFULL) return 0;
      out_info->DataOffset = off + (uint64_t)hdr_sz;
      out_info->DataSize   = (uint32_t)total_dsize;
      out_info->HdrSize    = hdr_sz;
      for (i = 0u; i < sizeof(out_info->Name); ++i) {
        out_info->Name[i] = (i < sizeof(name)) ? name[i] : 0;
      }
      return 1;
    }

    if (list_end) break;
    aligned_dsize = ((total_dsize + (uint64_t)align_sz - 1ULL) / (uint64_t)align_sz) * (uint64_t)align_sz;
    next_off = off + (uint64_t)hdr_sz + aligned_dsize;
    if (next_off <= off) return 0;
    off = next_off;
  }
  return 0;
}
