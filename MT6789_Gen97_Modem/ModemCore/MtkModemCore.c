/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MT6789 (MT6789 Gen97 MD1) Modem Core implementation.
 * Zero libc dependencies, strict bounds checks, ASan/UBSan clean.
 */
#include "MtkModemCore.h"

/* ==================== Freestanding Byte & String Helpers ==================== */

#if defined(__GNUC__) || defined(__clang__)
typedef uint64_t __attribute__((may_alias)) mtk_u64_alias;
typedef uint32_t __attribute__((may_alias)) mtk_u32_alias;
#else
typedef uint64_t mtk_u64_alias;
typedef uint32_t mtk_u32_alias;
#endif

static void m_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i = 0u;
  if (n >= 8u && (((uintptr_t)p & 7u) == 0u)) {
    mtk_u64_alias *dw = (mtk_u64_alias *)dst;
    size_t words = n >> 3;
    for (i = 0u; i < words; ++i) dw[i] = 0u;
    i = words << 3;
  }
  for (; i < n; ++i) p[i] = 0u;
}

static void m_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i = 0u;
  if (n >= 8u && ((((uintptr_t)d | (uintptr_t)s) & 7u) == 0u)) {
    mtk_u64_alias *dw = (mtk_u64_alias *)dst;
    const mtk_u64_alias *sw = (const mtk_u64_alias *)src;
    size_t words = n >> 3;
    for (i = 0u; i < words; ++i) dw[i] = sw[i];
    i = words << 3;
  } else if (n >= 4u && ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u)) {
    mtk_u32_alias *dw = (mtk_u32_alias *)dst;
    const mtk_u32_alias *sw = (const mtk_u32_alias *)src;
    size_t words = n >> 2;
    for (i = 0u; i < words; ++i) dw[i] = sw[i];
    i = words << 2;
  }
  for (; i < n; ++i) d[i] = s[i];
}

static size_t m_strlen(const char *s) {
  size_t n = 0;
  if (!s) return 0;
  while (s[n]) ++n;
  return n;
}

static int m_streq(const char *a, const char *b) {
  size_t i = 0;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    ++i;
  }
  return a[i] == b[i];
}

static int m_starts_with(const char *s, const char *prefix) {
  size_t i = 0;
  if (!s || !prefix) return 0;
  while (prefix[i]) {
    if (s[i] != prefix[i]) return 0;
    ++i;
  }
  return 1;
}

static void m_strcopy(char *dst, size_t cap, const char *src) {
  size_t i = 0;
  if (!dst || cap == 0) return;
  if (!src) { dst[0] = 0; return; }
  while (src[i] && i + 1 < cap) {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = 0;
}

static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] |
         ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
  return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4u) << 32);
}

static void wr_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t align4(uint32_t n) { return (n + 3u) & ~3u; }
static uint32_t align8(uint32_t n) { return (n + 7u) & ~7u; }

static void wr_le64(uint8_t *p, uint64_t v) {
  wr_le32(p + 0u, (uint32_t)(v & 0xFFFFFFFFu));
  wr_le32(p + 4u, (uint32_t)(v >> 32));
}

static uint32_t rd_le32_atomic(const uint8_t *p) {
  if ((((uintptr_t)p) & 3u) == 0u) {
    return *(const volatile uint32_t *)(const void *)p;
  }
  return rd_le32(p);
}

static void wr_le32_atomic(uint8_t *p, uint32_t v) {
  if ((((uintptr_t)p) & 3u) == 0u) {
    *(volatile uint32_t *)(void *)p = v;
  } else {
    wr_le32(p, v);
  }
}

static void mem_barrier_rw(void) {
#if defined(__aarch64__) || defined(_M_ARM64)
  __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__GNUC__) || defined(__clang__)
  __sync_synchronize();
#endif
}

/* ==================== State Initialization ==================== */

void MtkGen97ModemStateInit(MTK_GEN97MD_STATE *st) {
  if (!st) return;
  m_zero(st, sizeof(*st));
  st->fsm_state = MTK_GEN97MD_STATE_OFF;
  st->sim.ready_state = MTK_MBIM_READY_SIM_NOT_INSERTED;
  st->sim.reg_state = MTK_MBIM_REG_DEREGISTERED;
  st->sim.packet_state = 4u; /* detached */
  st->sim.rssi = 99u;        /* unknown */
  st->sim.error_rate = 99u;
  st->sim.hw_radio_on = 1u;
  st->sim.sw_radio_on = 1u;
  st->sim.pin_attempts = 3u;
  st->sim.pdn_cid = 1u;
  st->sim.pdn_mtu = 1500u;
  st->sim.pdn_ip_type = MTK_MBIM_IP_TYPE_IPV4;
  /* Default ContextType = MBIMContextTypeInternet: 7E5E2A7E-4E6F-7272-736B-656E7E5E2A7E */
  st->sim.pdn_ctx_type[0]  = 0x7Eu; st->sim.pdn_ctx_type[1]  = 0x5Eu;
  st->sim.pdn_ctx_type[2]  = 0x2Au; st->sim.pdn_ctx_type[3]  = 0x7Eu;
  st->sim.pdn_ctx_type[4]  = 0x4Eu; st->sim.pdn_ctx_type[5]  = 0x6Fu;
  st->sim.pdn_ctx_type[6]  = 0x72u; st->sim.pdn_ctx_type[7]  = 0x72u;
  st->sim.pdn_ctx_type[8]  = 0x73u; st->sim.pdn_ctx_type[9]  = 0x6Bu;
  st->sim.pdn_ctx_type[10] = 0x65u; st->sim.pdn_ctx_type[11] = 0x6Eu;
  st->sim.pdn_ctx_type[12] = 0x7Eu; st->sim.pdn_ctx_type[13] = 0x5Eu;
  st->sim.pdn_ctx_type[14] = 0x2Au; st->sim.pdn_ctx_type[15] = 0x7Eu;
  m_strcopy(st->sim.fw_info, sizeof(st->sim.fw_info), "MOLY.LR13.R2.MP.V79.5");
  m_strcopy(st->sim.hw_info, sizeof(st->sim.hw_info), "MT6789-MD1");
}

/* ==================== 1. LK ccci_tag_mem & md1img Parsers ==================== */

static int is_ascii_tag_name(const char *s, uint32_t max_len) {
  uint32_t i, has_char = 0;
  for (i = 0; i < max_len; ++i) {
    uint8_t c = (uint8_t)s[i];
    if (c == 0u) return has_char ? 1 : 0;
    if (c < 0x20u || c > 0x7Eu) return 0;
    has_char = 1u;
  }
  return 0; /* must be NUL-terminated */
}

static int tag_probe_version(const uint8_t *mem, uint32_t sz) {
  if (!mem || sz < sizeof(MTK_CCCI_TAG_V2)) return 0;
  /* Check v2 first (64B tag_name, used on MT6789 Gen97 LK) */
  if (is_ascii_tag_name((const char *)mem, 64u)) {
    uint32_t doff = rd_le32(mem + 64u);
    uint32_t dsz  = rd_le32(mem + 68u);
    uint32_t next = rd_le32(mem + 72u);
    if (doff < sz && dsz <= sz - doff && (next == 0u || (next >= sizeof(MTK_CCCI_TAG_V2) && next < sz))) {
      return 2;
    }
  }
  /* Fallback to v1 (16B tag_name) */
  if (is_ascii_tag_name((const char *)mem, 16u)) {
    uint32_t doff = rd_le32(mem + 16u);
    uint32_t dsz  = rd_le32(mem + 20u);
    uint32_t next = rd_le32(mem + 24u);
    if (doff < sz && dsz <= sz - doff && (next == 0u || (next >= sizeof(MTK_CCCI_TAG_V1) && next < sz))) {
      return 1;
    }
  }
  return 0;
}

uint32_t MtkCcciTagScan(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t *out_ver) {
  int ver;
  uint32_t off = 0u, count = 0u, hdr_sz, name_len;
  if (out_ver) *out_ver = 0u;
  ver = tag_probe_version(tag_mem, tag_mem_size);
  if (ver == 0) return 0u;
  if (out_ver) *out_ver = (uint32_t)ver;
  name_len = (ver == 2) ? 64u : 16u;
  hdr_sz   = (ver == 2) ? (uint32_t)sizeof(MTK_CCCI_TAG_V2) : (uint32_t)sizeof(MTK_CCCI_TAG_V1);

  while (count < 256u && off <= tag_mem_size - hdr_sz) {
    const uint8_t *p = tag_mem + off;
    uint32_t doff, dsz, next;
    if (!is_ascii_tag_name((const char *)p, name_len)) break;
    doff = rd_le32(p + name_len);
    dsz  = rd_le32(p + name_len + 4u);
    next = rd_le32(p + name_len + 8u);
    if (doff > tag_mem_size || dsz > tag_mem_size - doff) break;
    ++count;
    if (next == 0u || next <= off || next > tag_mem_size - hdr_sz) break;
    off = next;
  }
  return count;
}

int MtkCcciTagFind(const uint8_t *tag_mem, uint32_t tag_mem_size, const char *name,
                   uint32_t *out_offset, uint32_t *out_size) {
  int ver;
  uint32_t off = 0u, count = 0u, hdr_sz, name_len;
  if (!name || !tag_mem) return 0;
  ver = tag_probe_version(tag_mem, tag_mem_size);
  if (ver == 0) return 0;
  name_len = (ver == 2) ? 64u : 16u;
  hdr_sz   = (ver == 2) ? (uint32_t)sizeof(MTK_CCCI_TAG_V2) : (uint32_t)sizeof(MTK_CCCI_TAG_V1);

  while (count < 256u && off <= tag_mem_size - hdr_sz) {
    const uint8_t *p = tag_mem + off;
    uint32_t doff, dsz, next;
    if (!is_ascii_tag_name((const char *)p, name_len)) break;
    doff = rd_le32(p + name_len);
    dsz  = rd_le32(p + name_len + 4u);
    next = rd_le32(p + name_len + 8u);
    if (doff > tag_mem_size || dsz > tag_mem_size - doff) break;
    if (m_streq((const char *)p, name)) {
      if (out_offset) *out_offset = doff;
      if (out_size)   *out_size   = dsz;
      return 1;
    }
    ++count;
    if (next == 0u || next <= off || next > tag_mem_size - hdr_sz) break;
    off = next;
  }
  return 0;
}

uint32_t MtkCcciTagEnum(const uint8_t *tag_mem, uint32_t tag_mem_size,
                        MTK_CCCI_TAG_INFO *out_entries, uint32_t max_entries, uint32_t *out_ver) {
  int ver;
  uint32_t off = 0u, count = 0u, hdr_sz, name_len;
  if (out_ver) *out_ver = 0u;
  ver = tag_probe_version(tag_mem, tag_mem_size);
  if (ver == 0) return 0u;
  if (out_ver) *out_ver = (uint32_t)ver;
  name_len = (ver == 2) ? 64u : 16u;
  hdr_sz   = (ver == 2) ? (uint32_t)sizeof(MTK_CCCI_TAG_V2) : (uint32_t)sizeof(MTK_CCCI_TAG_V1);

  while (count < 256u && off <= tag_mem_size - hdr_sz) {
    const uint8_t *p = tag_mem + off;
    uint32_t doff, dsz, next;
    if (!is_ascii_tag_name((const char *)p, name_len)) break;
    doff = rd_le32(p + name_len);
    dsz  = rd_le32(p + name_len + 4u);
    next = rd_le32(p + name_len + 8u);
    if (doff > tag_mem_size || dsz > tag_mem_size - doff) break;
    if (out_entries && count < max_entries) {
      MTK_CCCI_TAG_INFO *e = &out_entries[count];
      uint32_t k;
      m_zero(e, sizeof(*e));
      for (k = 0u; k < name_len && k + 1u < sizeof(e->name); ++k) {
        e->name[k] = (char)p[k];
        if (p[k] == 0u) break;
      }
      e->data_offset = doff;
      e->data_size   = dsz;
      e->next_offset = next;
      if (dsz >= 4u && doff <= tag_mem_size - 4u) e->val0 = rd_le32(tag_mem + doff);
      if (dsz >= 8u && doff <= tag_mem_size - 8u) e->val1 = rd_le32(tag_mem + doff + 4u);
    }
    ++count;
    if (next == 0u || next <= off || next > tag_mem_size - hdr_sz) break;
    off = next;
  }
  return count;
}

static int find_smem_in_tag(const uint8_t *tag_mem, uint32_t tag_mem_size, const char *tag_name,
                            uint32_t bank_base, uint32_t user_id,
                            MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa) {
  uint32_t off = 0u, sz = 0u, count, i;
  if (!tag_mem || tag_mem_size < sizeof(MTK_LK_SMEM_REGION)) return 0;
  if (!MtkCcciTagFind(tag_mem, tag_mem_size, tag_name, &off, &sz)) return 0;
  if (off > tag_mem_size || sz > tag_mem_size - off) return 0;
  count = sz / (uint32_t)sizeof(MTK_LK_SMEM_REGION);
  for (i = 0u; i < count; ++i) {
    const uint8_t *rp = tag_mem + off + i * (uint32_t)sizeof(MTK_LK_SMEM_REGION);
    MTK_LK_SMEM_REGION reg;
    /* Byte-safe reads prevent ARM64 unaligned ldur q0 on 4-byte-aligned LK tag data */
    reg.base_ap_view_phy = rd_le64(rp + 0u);
    reg.base_ap_view_vir = rd_le64(rp + 8u);
    reg.id               = rd_le32(rp + 16u);
    reg.offset           = rd_le32(rp + 20u);
    reg.size             = rd_le32(rp + 24u);
    reg.reserved         = rd_le32(rp + 28u);
    reg.flag             = rd_le32(rp + 32u);
    reg.base_md_view_phy = rd_le32(rp + 36u);
    if (reg.id == user_id && reg.size > 0u) {
      uint32_t md_pa = (reg.base_md_view_phy >= MTK_GEN97MD_BANK4_BASE)
                           ? reg.base_md_view_phy
                           : (bank_base + reg.offset);
      if (out_reg)   *out_reg   = reg;
      if (out_md_pa) *out_md_pa = md_pa;
      return 1;
    }
  }
  return 0;
}

int MtkCcciFindNcSmemUser(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t user_id,
                          MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa) {
  return find_smem_in_tag(tag_mem, tag_mem_size, "nc_smem_layout",
                          MTK_GEN97MD_BANK4_BASE, user_id, out_reg, out_md_pa);
}

static int find_nc_smem_ext(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t user_id,
                            MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa) {
  uint32_t off = 0u, sz = 0u, count, i;
  if (!tag_mem || tag_mem_size < 16u) return 0;
  if (!MtkCcciTagFind(tag_mem, tag_mem_size, "nc_smem_info_ext", &off, &sz)) return 0;
  if (off > tag_mem_size || sz > tag_mem_size - off) return 0;
  /* Exact 16-byte entry from ccci_util_lib.ko:get_nc_smem_region_info (0x744..0x798):
   *   +0x00: offset, +0x04: param1, +0x08: size, +0x0C: id */
  count = sz / 16u;
  for (i = 0u; i < count; ++i) {
    const uint8_t *ep = tag_mem + off + i * 16u;
    uint32_t e_off = rd_le32(ep + 0u);
    uint32_t e_sz  = rd_le32(ep + 8u);
    uint32_t e_id  = rd_le32(ep + 12u);
    if (e_id == user_id && (e_off != 0u || e_sz != 0u)) {
      if (out_reg) {
        m_zero(out_reg, sizeof(*out_reg));
        out_reg->id               = e_id;
        out_reg->offset           = e_off;
        out_reg->size             = e_sz;
        out_reg->base_md_view_phy = MTK_GEN97MD_BANK4_BASE + e_off;
      }
      if (out_md_pa) *out_md_pa = MTK_GEN97MD_BANK4_BASE + e_off;
      return 1;
    }
  }
  return 0;
}

static int find_bank4_cache_layout(const uint8_t *tag_mem, uint32_t tag_mem_size,
                                   uint32_t cache_base, uint32_t user_id,
                                   MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa) {
  uint32_t off = 0u, sz = 0u, count, i;
  if (!tag_mem || tag_mem_size < 24u) return 0;
  if (!MtkCcciTagFind(tag_mem, tag_mem_size, "md1_bank4_cache_layout", &off, &sz)) return 0;
  if (off > tag_mem_size || sz > tag_mem_size - off) return 0;
  /* Exact 24-byte entry from ccci_util_lib.ko:get_md_cache_region_info (0x9fc..0xa3c):
   *   +0x00: base_ap_phy (u64), +0x08: offset (u32), +0x0C: size (u32), +0x10: id (u32), +0x14: flag (u32) */
  count = sz / 24u;
  for (i = 0u; i < count; ++i) {
    const uint8_t *ep = tag_mem + off + i * 24u;
    uint64_t e_ap  = rd_le64(ep + 0u);
    uint32_t e_off = rd_le32(ep + 8u);
    uint32_t e_sz  = rd_le32(ep + 12u);
    uint32_t e_id  = rd_le32(ep + 16u);
    uint32_t e_fl  = rd_le32(ep + 20u);
    if (e_id == user_id && (e_off != 0u || e_sz != 0u)) {
      if (out_reg) {
        m_zero(out_reg, sizeof(*out_reg));
        out_reg->base_ap_view_phy = e_ap;
        out_reg->id               = e_id;
        out_reg->offset           = e_off;
        out_reg->size             = e_sz;
        out_reg->flag             = e_fl;
        out_reg->base_md_view_phy = cache_base + e_off;
      }
      if (out_md_pa) *out_md_pa = cache_base + e_off;
      return 1;
    }
  }
  return 0;
}

int MtkCcciFindSmemUser(const uint8_t *tag_mem, uint32_t tag_mem_size, uint32_t user_id,
                        MTK_LK_SMEM_REGION *out_reg, uint32_t *out_md_pa) {
  uint32_t coff = 0u, csz = 0u, cache_off = MTK_GEN97MD_BANK4_CACHE_OFF;
  uint32_t cache_base;
  if (MtkCcciFindNcSmemUser(tag_mem, tag_mem_size, user_id, out_reg, out_md_pa)) {
    return 1;
  }
  if (find_nc_smem_ext(tag_mem, tag_mem_size, user_id, out_reg, out_md_pa)) {
    return 1;
  }
  if (tag_mem && MtkCcciTagFind(tag_mem, tag_mem_size, "md1_smem_cahce_offset", &coff, &csz) &&
      csz >= 4u && coff <= tag_mem_size - 4u) {
    cache_off = rd_le32(tag_mem + coff);
  }
  cache_base = MTK_GEN97MD_BANK4_BASE + cache_off;
  if (find_smem_in_tag(tag_mem, tag_mem_size, "c_smem_layout",
                       cache_base, user_id, out_reg, out_md_pa)) {
    return 1;
  }
  if (find_bank4_cache_layout(tag_mem, tag_mem_size, cache_base, user_id, out_reg, out_md_pa)) {
    return 1;
  }
  /* Stock ccci_md_all.ko:ccci_md_config (0x5780..0x57a8): SMEM 5/6 derive from CCB (id=1) + 2 MiB */
  if (user_id == 5u || user_id == 6u) {
    MTK_LK_SMEM_REGION ccb;
    uint32_t ccb_pa = 0u;
    if (find_bank4_cache_layout(tag_mem, tag_mem_size, cache_base, 1u, &ccb, &ccb_pa)) {
      uint32_t sub_off = (ccb.size > 0x00200000u) ? (ccb.offset + 0x00200000u) : ccb.offset;
      uint32_t sub_sz  = (ccb.size > 0x00200000u) ? (ccb.size - 0x00200000u) : 0u;
      if (out_reg) {
        m_zero(out_reg, sizeof(*out_reg));
        out_reg->id               = user_id;
        out_reg->offset           = sub_off;
        out_reg->size             = sub_sz;
        out_reg->base_md_view_phy = cache_base + sub_off;
      }
      if (out_md_pa) *out_md_pa = cache_base + sub_off;
      return 1;
    }
  }
  return 0;
}

int MtkGen97ModemParseMkimgHeader(const uint8_t *buf, uint32_t len, MTK_GEN97MD_MKIMG_HDR *out_hdr) {
  MTK_GEN97MD_MKIMG_HDR h;
  uint32_t i;
  if (!buf || len < sizeof(MTK_GEN97MD_MKIMG_HDR)) return 0;
  m_zero(&h, sizeof(h));
  h.magic = rd_le32(buf + 0u);
  if (h.magic != MTK_GEN97MD_MKIMG_MAGIC) return 0;
  h.dsize = rd_le32(buf + 4u);
  for (i = 0u; i < 32u; ++i) h.name[i] = (char)buf[8u + i];
  h.maddr        = rd_le32(buf + 40u);
  h.mode         = rd_le32(buf + 44u);
  h.ext_magic    = rd_le32(buf + 48u);
  h.hdr_size     = rd_le32(buf + 52u);
  h.hdr_version  = rd_le32(buf + 56u);
  h.img_type     = rd_le32(buf + 60u);
  h.img_list_end = rd_le32(buf + 64u);
  h.align_size   = rd_le32(buf + 68u);
  h.dsize_extend = rd_le32(buf + 72u);
  h.maddr_extend = rd_le32(buf + 76u);
  if (out_hdr) *out_hdr = h;
  return 1;
}

/* ==================== 2. Hardware Probe & Power-On Sequence ==================== */

static uint32_t r32(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_REGION reg, uint32_t off) {
  if (!ops || !ops->mmio_read32) return 0u;
  return ops->mmio_read32(ops->ctx, reg, off);
}

static void w32(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_REGION reg, uint32_t off, uint32_t val) {
  if (!ops || !ops->mmio_write32) return;
  ops->mmio_write32(ops->ctx, reg, off, val);
}

static void udelay(const MTK_GEN97MD_OPS *ops, uint32_t us) {
  if (ops && ops->delay_us && us > 0u) ops->delay_us(ops->ctx, us);
}

int MtkGen97ModemQueryBootStatusEx(const MTK_GEN97MD_OPS *ops, uint64_t *out_check_done,
                              uint32_t *out_boot_sta0, uint32_t *out_boot_sta1,
                              uint32_t out_check_flags[3]) {
  MTK_GEN97MD_SMC_RES r1, r2;
  if (!ops || !ops->smc_call) return 0;
  m_zero(&r1, sizeof(r1));
  m_zero(&r2, sizeof(r2));
  if (!ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL,
                     MTK_CCCI_SMC_MD_POWER_CONFIG, MTK_GEN97MD_PWR_CHECK_DONE, 0u, &r1)) {
    return 0;
  }
  if (!ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL,
                     MTK_CCCI_SMC_MD_POWER_CONFIG, MTK_GEN97MD_PWR_BOOT_STATUS, 0u, &r2)) {
    return 0;
  }
  /* Verified against live MT6789 EL3 ATF BL31 (0x7d34 & 0xaaf4):
   *   CHECK_DONE  returns a0 = 0 iff 4 flags at 0x1001A824..0x1001A830 all == 1; a1..a3 = flags[1..3].
   *   BOOT_STATUS returns a0 = 0 (SMC OK), a1 = boot_status_0 (sel=0), a2 = boot_status_1 (sel=1). */
  if (out_check_done) *out_check_done = r1.a0;
  if (out_boot_sta0)  *out_boot_sta0  = (uint32_t)r2.a1;
  if (out_boot_sta1)  *out_boot_sta1  = (uint32_t)r2.a2;
  if (out_check_flags) {
    out_check_flags[0] = (uint32_t)r1.a1;
    out_check_flags[1] = (uint32_t)r1.a2;
    out_check_flags[2] = (uint32_t)r1.a3;
  }
  return 1;
}

int MtkGen97ModemQueryBootStatus(const MTK_GEN97MD_OPS *ops, uint64_t *out_check_done, uint64_t *out_boot_status) {
  uint32_t sta0 = 0u, sta1 = 0u;
  if (!MtkGen97ModemQueryBootStatusEx(ops, out_check_done, &sta0, &sta1, NULL)) return 0;
  if (out_boot_status) *out_boot_status = ((uint64_t)sta1 << 32) | (uint64_t)sta0;
  return 1;
}

int MtkGen97ModemProbeReadOnly(const MTK_GEN97MD_OPS *ops,
                          const uint8_t *tag_mem, uint32_t tag_mem_size,
                          const uint8_t *md_img, uint32_t md_img_probe_len,
                          MTK_GEN97MD_PROBE_INFO *out_info) {
  MTK_GEN97MD_MKIMG_HDR mh;
  if (!out_info) return 0;
  m_zero(out_info, sizeof(*out_info));

  if (tag_mem && tag_mem_size >= sizeof(MTK_CCCI_TAG_V1)) {
    out_info->tag_count = MtkCcciTagScan(tag_mem, tag_mem_size, &out_info->tag_version);
  }
  if (md_img && md_img_probe_len >= sizeof(MTK_GEN97MD_MKIMG_HDR)) {
    if (MtkGen97ModemParseMkimgHeader(md_img, md_img_probe_len, &mh)) {
      uint32_t i;
      out_info->mkimg_magic = mh.magic;
      out_info->mkimg_dsize = mh.dsize;
      for (i = 0; i < 32u; ++i) {
        char c = mh.name[i];
        out_info->mkimg_name[i] = (c >= 0x20 && c <= 0x7E) ? c : 0;
        if (out_info->mkimg_name[i] == 0) break;
      }
      out_info->mkimg_name[32] = 0;
    } else {
      out_info->mkimg_magic = rd_le32(md_img);
    }
  }

  if (ops && ops->mmio_read32) {
    out_info->scpsys_pwr_status = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_PWR_STATUS);
    out_info->scpsys_md1_con    = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON);
    out_info->ifrao_cg1_sta     = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG1_STA);
    out_info->ifrao_cg3_sta     = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG3_STA);
    out_info->ap_ccif0_rchnum   = r32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_RCHNUM);
    out_info->ap_ccif0_busy     = r32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_BUSY);
    out_info->md_ccif0_rchnum   = r32(ops, MTK_GEN97MD_REG_MD_CCIF0, MTK_GEN97MD_CCIF_RCHNUM);
    out_info->gpio_din0         = r32(ops, MTK_GEN97MD_REG_GPIO, MTK_GEN97MD_GPIO_DIN_BASE);
    out_info->sim1_hotplug_pin  = (uint8_t)((out_info->gpio_din0 >> MTK_GEN97MD_GPIO_SIM1_HOT_PLUG) & 1u);
    out_info->sim2_hotplug_pin  = (uint8_t)((out_info->gpio_din0 >> MTK_GEN97MD_GPIO_SIM2_HOT_PLUG) & 1u);
  }

  if (ops && ops->pmic_read16) {
    (void)ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_BUCK_VMODEM_CON0,   &out_info->vmodem_con0);
    (void)ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_BUCK_VMODEM_DBG0,   &out_info->vmodem_dbg0);
    (void)ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_CON0, &out_info->vsram_con0);
    (void)ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_DBG0, &out_info->vsram_dbg0);
    (void)ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSIM1_CON0,     &out_info->vsim1_con0);
    (void)ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSIM2_CON0,     &out_info->vsim2_con0);
  }

  if (ops && ops->smc_call) {
    out_info->smc_ok = (uint32_t)MtkGen97ModemQueryBootStatusEx(
        ops, &out_info->smc_check_done, &out_info->smc_boot_sta0,
        &out_info->smc_boot_sta1, out_info->smc_check_flags);
    out_info->smc_boot_status =
        ((uint64_t)out_info->smc_boot_sta1 << 32) | (uint64_t)out_info->smc_boot_sta0;
  }
  return 1;
}

int MtkGen97ModemPowerOff(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st) {
  uint32_t v, orig, tries;
  MTK_GEN97MD_SMC_RES sres;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32 || !st) return 0;

  /* Exact MT6789 mtk-scpsys.ko:scpsys_md_power_off (0xc34..0xe64) &
   * ccci_md_all.ko:md_cd_power_off (0x3ea04..0x3ef78) order:
   *   1. Enable MD1 bus protect steps 0 & 1 on INFRACFG_AO
   *   2. Clear PWR_ON (bit 2) in SPM_MD1_PWR_CON (0x10006300)
   *   3. Poll SPM_PWR_STATUS (0x1000616C) bit 0 == 0
   *   4. Enable ext buck isolation: SPM_MD_EXT_BUCK_ISO_CON |= 0x3
   *   5. Clear PWR_RST_B | PWR_ON (bits 0 & 2, ~0x5) in SPM_MD1_PWR_CON
   *   6. Call EL3 ATF SMC flight_mode_set_by_atf(1)
   */
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_POWERON_CONFIG_EN, MTK_GEN97MD_SPM_POWERON_CONFIG_KEY);

  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_SET, MTK_GEN97MD_IFRAO_MD1_PROT_STEP0_MASK);
  for (tries = 0u; tries < 1000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1) & MTK_GEN97MD_IFRAO_MD1_PROT_STEP0_MASK) ==
        MTK_GEN97MD_IFRAO_MD1_PROT_STEP0_MASK) {
      break;
    }
    udelay(ops, 10u);
  }
  if (tries >= 1000u) {
    st->last_error = 0x111u;
    return 0;
  }

  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_SET, MTK_GEN97MD_IFRAO_MD1_PROT_STEP1_MASK);
  for (tries = 0u; tries < 1000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1_MCU) & MTK_GEN97MD_IFRAO_MD1_PROT_STEP1_MASK) ==
        MTK_GEN97MD_IFRAO_MD1_PROT_STEP1_MASK) {
      break;
    }
    udelay(ops, 10u);
  }
  if (tries >= 1000u) {
    st->last_error = 0x112u;
    return 0;
  }

  orig = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON);
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON, orig & ~MTK_GEN97MD_SCPSYS_PWR_ON);

  for (tries = 0u; tries < 2000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_PWR_STATUS) & MTK_GEN97MD_SCPSYS_MD1_STA_BIT) == 0u) {
      break;
    }
    udelay(ops, 10u);
  }
  if (tries >= 2000u) {
    st->last_error = 0x113u;
    return 0;
  }

  v = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD_EXT_BUCK_ISO_CON);
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD_EXT_BUCK_ISO_CON, v | MTK_GEN97MD_SCPSYS_MD_EXTB_ISO_MASK);

  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON, orig & ~(MTK_GEN97MD_SCPSYS_PWR_RST_B | MTK_GEN97MD_SCPSYS_PWR_ON));

  if (ops->smc_call) {
    m_zero(&sres, sizeof(sres));
    (void)ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL,
                        MTK_CCCI_SMC_MD_FLIGHT_MODE_SET, 1u, 0u, &sres);
  }

  udelay(ops, 5000u);
  st->power_on_done = 0u;
  st->md_released = 0u;
  st->fsm_state = MTK_GEN97MD_STATE_OFF;
  return 1;
}

int MtkGen97ModemPowerOnPreInit(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st) {
  uint32_t v, tries;
  MTK_GEN97MD_SMC_RES sres;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32 || !st) return 0;

  /* Step 1: Configure MT6366 vmodem = 825 mV -> 2 ms -> vsram_others = 825 mV */
  if (ops->pmic_read16 && ops->pmic_write16) {
    uint16_t regv = 0u;
    if (ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_BUCK_VMODEM_ELR0, &regv)) {
      regv = (uint16_t)((regv & ~0x007Fu) | MTK_GEN97MD_MT6366_VMODEM_825MV_SEL);
      (void)ops->pmic_write16(ops->ctx, MTK_GEN97MD_MT6366_BUCK_VMODEM_ELR0, regv);
    }
    if (ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_BUCK_VMODEM_CON0, &regv)) {
      (void)ops->pmic_write16(ops->ctx, MTK_GEN97MD_MT6366_BUCK_VMODEM_CON0, (uint16_t)(regv | 1u));
    }
    udelay(ops, 2000u);
    if (ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_ELR, &regv)) {
      regv = (uint16_t)((regv & ~0x007Fu) | MTK_GEN97MD_MT6366_VSRAM_825MV_SEL);
      (void)ops->pmic_write16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_ELR, regv);
    }
    if (ops->pmic_read16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_CON0, &regv)) {
      (void)ops->pmic_write16(ops->ctx, MTK_GEN97MD_MT6366_LDO_VSRAM_OTH_CON0, (uint16_t)(regv | 1u));
    }
    udelay(ops, 500u);
  }

  /* Step 2: SPM SRCLKEN_O1 (power_flow_config = 0x12) */
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_POWERON_CONFIG_EN, MTK_GEN97MD_SPM_POWERON_CONFIG_KEY);
  v = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_SW_FLAG_REG);
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_SW_FLAG_REG, v | MTK_GEN97MD_SRCLKEN_O1_MASK);

  /* Step 3: Clear flight mode via EL3 ATF SMC */
  if (ops->smc_call) {
    m_zero(&sres, sizeof(sres));
    (void)ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL,
                        MTK_CCCI_SMC_MD_FLIGHT_MODE_SET, 0u, 0u, &sres);
  }

  /* Step 4: Ungate INFRACFG_AO CCIF0/1/5 & DPMAIF clocks (CLR = ungate) */
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG1_CLR, MTK_GEN97MD_IFRAO_CG1_MD_MASK);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG3_CLR, MTK_GEN97MD_IFRAO_CG3_MD_MASK);

  /* Step 5: SCPSYS MT6789_POWER_DOMAIN_MD power-on (mtk-scpsys-mt6789.c exact order) */
  v = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD_EXT_BUCK_ISO_CON);
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD_EXT_BUCK_ISO_CON, v & ~MTK_GEN97MD_SCPSYS_MD_EXTB_ISO_MASK);

  v = r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON);
  v |= MTK_GEN97MD_SCPSYS_PWR_RST_B; /* PWR_RST_B before PWR_ON per scpsys MD quirk */
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON, v);
  v |= MTK_GEN97MD_SCPSYS_PWR_ON;
  w32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_MD1_PWR_CON, v);

  for (tries = 0u; tries < 1000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_SCPSYS, MTK_GEN97MD_SPM_PWR_STATUS) & MTK_GEN97MD_SCPSYS_MD1_STA_BIT) != 0u) {
      break;
    }
    udelay(ops, 10u);
  }
  if (tries >= 1000u) {
    st->last_error = 0x101u;
    return 0;
  }

  /* Step 6: Clear MD1 bus protect steps 0 and 1 on INFRACFG_AO */
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_CLR, MTK_GEN97MD_IFRAO_MD1_PROT_STEP0_MASK);
  for (tries = 0u; tries < 1000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1) & MTK_GEN97MD_IFRAO_MD1_PROT_STEP0_MASK) == 0u) {
      break;
    }
    udelay(ops, 10u);
  }
  if (tries >= 1000u) {
    st->last_error = 0x102u;
    return 0;
  }

  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_CLR, MTK_GEN97MD_IFRAO_MD1_PROT_STEP1_MASK);
  for (tries = 0u; tries < 1000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1_MCU) & MTK_GEN97MD_IFRAO_MD1_PROT_STEP1_MASK) == 0u) {
      break;
    }
    udelay(ops, 10u);
  }
  if (tries >= 1000u) {
    st->last_error = 0x103u;
    return 0;
  }

  /* Step 7: Pulse CCIF0 soft-reset (ccci_ccif.ko:ccci_reset_ccif_hw 0x150/0x154 = 0x100)
   * and put AP_CCIF0 into arbitration mode with clean SRAM/pending state */
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST2_SET, MTK_GEN97MD_IFRAO_RST2_CCIF0_BIT);
  udelay(ops, 10u);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST2_CLR, MTK_GEN97MD_IFRAO_RST2_CCIF0_BIT);
  MtkGen97ModemResetCcifSramAndNbtr(ops, st->nbtr_md_pa, st->nbtr_size);

  st->power_on_done = 1u;
  st->fsm_state = MTK_GEN97MD_STATE_POWERED;
  return 1;
}

int MtkGen97ModemPowerCycleAndArm(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st) {
  uint32_t tries;
  if (!ops || !st) return 0;

  /* Match ccci_md_all.ko:md_start_platform:
   *   1. Poll MD_CHECK_DONE briefly so LK pre-check finishes cleanly
   *   2. Power MD1 OFF first (out of LK, md1_con is already 0x0D!)
   *   3. Power MD1 ON + clear bus protect + CCIF0 soft-reset + write "nbtr" */
  if (ops->smc_call) {
    for (tries = 0u; tries < 20u; ++tries) {
      uint64_t cd = 1u;
      if (MtkGen97ModemQueryBootStatusEx(ops, &cd, NULL, NULL, NULL) && cd == 0u) {
        break;
      }
      udelay(ops, 5000u);
    }
  }
  if (!MtkGen97ModemPowerOff(ops, st)) return 0;
  return MtkGen97ModemPowerOnPreInit(ops, st);
}

void MtkGen97ModemResetCcifSramAndNbtr(const MTK_GEN97MD_OPS *ops, uint32_t nbtr_md_pa, uint32_t nbtr_size) {
  uint32_t off;
  if (!ops || !ops->mmio_write32) return;
  w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_CON, MTK_GEN97MD_CCIF_CON_ARB);
  w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_ACK, 0xFFFFFFFFu);
  for (off = 0u; off < MTK_GEN97MD_CCIF_SRAM_SIZE; off += 4u) {
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_CHDATA + off, 0u);
    w32(ops, MTK_GEN97MD_REG_MD_CCIF0, MTK_GEN97MD_CCIF_CHDATA + off, 0u);
  }
  if (nbtr_md_pa != 0u && nbtr_size != 0u) {
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_NBTR_OFF + 0u, MTK_GEN97MD_CCIF_NBTR_MAGIC);
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_NBTR_OFF + 4u, nbtr_md_pa);
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_NBTR_OFF + 8u, nbtr_size);
  }
}

int MtkGen97ModemLetMdGo(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st) {
  MTK_GEN97MD_SMC_RES sres;
  if (!ops || !ops->smc_call || !st) return 0;
  /* Ensure flight mode is cleared in EL3 before MD_KERNEL_BOOT_UP */
  m_zero(&sres, sizeof(sres));
  (void)ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL,
                      MTK_CCCI_SMC_MD_FLIGHT_MODE_SET, 0u, 0u, &sres);
  m_zero(&sres, sizeof(sres));
  if (!ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_CCCI_CONTROL,
                     MTK_CCCI_SMC_MD_POWER_CONFIG, MTK_GEN97MD_PWR_KERNEL_BOOT_UP, 0u, &sres)) {
    st->last_error = 0x104u;
    return 0;
  }
  /* Live EL3 BL31 (0xaac4): a0=0, a1=*(0x20000070), a2=*(0x20000074), a3=*(0x20000024) */
  st->smc_let_go_ret = (uint32_t)sres.a0;
  st->smc_boot_sta0  = (uint32_t)sres.a1;
  st->smc_boot_sta1  = (uint32_t)sres.a2;
  st->smc_boot_slave = (uint32_t)sres.a3;
  st->md_released = 1u;
  st->fsm_state = MTK_GEN97MD_STATE_WAIT_HS1;
  return 1;
}

/* ==================== 2b. DPMAIF v1 Hardware Reset & Ring Bring-Up ==================== */

static int dpmaif_poll_bit31_clear_ex(const MTK_GEN97MD_OPS *ops, uint32_t ao_off, uint32_t max_tries) {
  uint32_t tries;
  for (tries = 0u; tries < max_tries; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, ao_off) & 0x80000000u) == 0u) {
      return 1;
    }
    udelay(ops, 1u);
  }
  return 0;
}

static int dpmaif_poll_bit31_clear(const MTK_GEN97MD_OPS *ops, uint32_t ao_off) {
  return dpmaif_poll_bit31_clear_ex(ops, ao_off, 100000u);
}

static int dpmaif_poll_bit31_clear_fast(const MTK_GEN97MD_OPS *ops, uint32_t ao_off) {
  return dpmaif_poll_bit31_clear_ex(ops, ao_off, 2000u);
}

int MtkGen97ModemDpmaifStopHw(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st) {
  uint32_t v, tries;
  (void)st;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32) return 0;

  /* Exact stock ccci_dpmaif.ko:dpmaif_stop_hw.992 (0x2b810..0x2bdac):
   *   1. Mask & W1C all UL/DL/IP_BUSY interrupts and set PD_DL_CON3 bit 0
   *   2. Disable UL queues (clear AO_UL_CHNL_ARB0[11:8]) and wait AO_UL_STA[31:26]==1
   *   3. Disable DL normal & FRG queues and wait AO_DL_STA bit 25 == 1 */
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMSR0, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMSR0, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TISAR0, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RISAR0, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_IP_BUSY, 0xFFFFFFFFu);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, v | 1u);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0, v & ~0x00000F00u);
  for (tries = 0u; tries < 5000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_STA) >> 26) == 1u) {
      break;
    }
    udelay(ops, 10u);
  }

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ, v & ~(1u << 16));
  if (dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) {
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_INIT, 0x80000000u);
    (void)dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT);
  }
  if (dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) {
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_INIT, 0x80010000u);
    (void)dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT);
  }
  for (tries = 0u; tries < 5000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_STA) & (1u << 25)) != 0u) {
      break;
    }
    udelay(ops, 10u);
  }
  return 1;
}

int MtkGen97ModemDpmaifHwReset(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st) {
  uint32_t v, tries;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32 || !st) return 0;

  /* Exact stock ccci_dpmaif.ko:dpmaif_stop.990 + dpmaif_hw_reset_for_6789 + dpmaif_start.988:
   *   1. Gate IFRAO_CG3 DPMAIF_MAIN clock before HW reset (matches clk_disable in dpmaif_stop.990)
   *   2. Assert DPMAIF bus protect bit 5 on INFRACFG_AO +0xB84 & poll +0xB90 bit 5
   *   3. Pulse RST1 bit 6 (+0x140 -> +0x144) and RST2 bit 2 (+0x150 -> +0x154)
   *   4. Release DPMAIF bus protect bit 5 on INFRACFG_AO +0xB88
   *   5. Ungate parent TOPCKGEN CLK_CFG_13 (bit 31 PDN) + IFRAO_CG3 DPMAIF_MAIN (matches ccci_dpmaif_set_clk(1)) */
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG3_SET, MTK_GEN97MD_IFRAO_CG3_DPMAIF_MAIN_BIT);
  udelay(ops, 500u);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_SET,
      MTK_GEN97MD_IFRAO_DPMAIF_PROT_BIT);
  for (tries = 0u; tries < 1000u; ++tries) {
    if ((r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_STA1_MCU) &
         MTK_GEN97MD_IFRAO_DPMAIF_PROT_BIT) != 0u) {
      break;
    }
    udelay(ops, 1u);
  }
  if (tries >= 1000u) {
    st->last_error = 0x120u;
    /* Still release bus protect & re-enable clock before returning so bus is never left stuck */
    w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_CLR,
        MTK_GEN97MD_IFRAO_DPMAIF_PROT_BIT);
    w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG3_CLR, MTK_GEN97MD_IFRAO_CG3_DPMAIF_MAIN_BIT);
    return 0;
  }

  udelay(ops, 500u);
  v = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST1_SET);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST1_SET, v | MTK_GEN97MD_IFRAO_RST1_DPMAIF_BIT);
  udelay(ops, 500u);
  v = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST1_CLR);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST1_CLR, v | MTK_GEN97MD_IFRAO_RST1_DPMAIF_BIT);
  udelay(ops, 500u);
  v = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST2_SET);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST2_SET, v | MTK_GEN97MD_IFRAO_RST2_DPMAIF_BIT);
  udelay(ops, 500u);
  v = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST2_CLR);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_RST2_CLR, v | MTK_GEN97MD_IFRAO_RST2_DPMAIF_BIT);
  udelay(ops, 500u);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_TOPAXI_PROT_EN_MCU_CLR,
      MTK_GEN97MD_IFRAO_DPMAIF_PROT_BIT);

  /* Re-enable parent TOPCKGEN CLK_TOP_DPMAIF_MAIN_SEL (preserving Audio bits [15:0])
   * and IFRAO_CG3 DPMAIF_MAIN so DPMAIF internal FSM ticks cleanly for BAT/PIT init. */
  v = r32(ops, MTK_GEN97MD_REG_TOPCKGEN, MTK_TOPCKGEN_CLK_CFG_13);
  if (((v >> MTK_TOPCKGEN_DPMAIF_SEL_SHIFT) & 0x7u) == 0u) {
    w32(ops, MTK_GEN97MD_REG_TOPCKGEN, MTK_TOPCKGEN_CLK_CFG_13_CLR, MTK_TOPCKGEN_DPMAIF_SEL_MASK);
    w32(ops, MTK_GEN97MD_REG_TOPCKGEN, MTK_TOPCKGEN_CLK_CFG_13_SET,
        MTK_TOPCKGEN_DPMAIF_SRC_MAINPLL_D6 << MTK_TOPCKGEN_DPMAIF_SEL_SHIFT);
  }
  w32(ops, MTK_GEN97MD_REG_TOPCKGEN, MTK_TOPCKGEN_CLK_CFG_13_CLR, MTK_TOPCKGEN_DPMAIF_PDN_BIT);
  w32(ops, MTK_GEN97MD_REG_TOPCKGEN, MTK_TOPCKGEN_CLK_CFG_UPDATE1, MTK_TOPCKGEN_DPMAIF_UPD1_BIT);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_CG3_CLR, MTK_GEN97MD_IFRAO_CG3_DPMAIF_MAIN_BIT);
  udelay(ops, 100u);
  return 1;
}

static void dpmaif_set_dl_bat_base(const MTK_GEN97MD_OPS *ops, uint64_t pa) {
  uint32_t hi_sz;
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_LO, (uint32_t)(pa & 0xFFFFFFFFu));
  hi_sz = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  hi_sz = (hi_sz & 0x00FFFFFFu) | (((uint32_t)((pa >> 32) & 0xFFu)) << 24);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ, hi_sz);
}

static void dpmaif_set_dl_pit_base(const MTK_GEN97MD_OPS *ops, uint64_t pa) {
  uint32_t hi_sz;
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_BASE_LO, (uint32_t)(pa & 0xFFFFFFFFu));
  hi_sz = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_BASE_HI_SZ);
  hi_sz = (hi_sz & 0x00FFFFFFu) | (((uint32_t)((pa >> 32) & 0xFFu)) << 24);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_BASE_HI_SZ, hi_sz);
}

int MtkGen97ModemDpmaifStart(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                             const MTK_GEN97MD_DPMAIF_CFG *cfg) {
  uint32_t v, q, tries;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32 || !st || !cfg) return 0;
  if (cfg->pit_pa == 0u || cfg->pit_cnt < 16u ||
      cfg->bat_pa == 0u || cfg->bat_cnt < 16u ||
      cfg->frg_bat_pa == 0u || cfg->frg_bat_cnt < 16u ||
      cfg->ul_drb_cnt < 16u) {
    st->last_error = 0x121u;
    return 0;
  }

  /* 0. Stock ccci_dpmaif.ko:dpmaif_late_init.1003 (0x2ca3c..0x2ca84):
   *    INFRACFG_AO + 0xC00 = (v & ~0x3000) | 0x1000 */
  v = r32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_DPMAIF_BUS_CFG);
  w32(ops, MTK_GEN97MD_REG_INFRACFG, MTK_GEN97MD_IFRAO_DPMAIF_BUS_CFG, (v & ~0x3000u) | 0x1000u);

  /* 1. drv1_dpmaif_intr_hw_init (ccci_dpmaif.ko 0x349d8..0x34c70) */
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TISAR0, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMCR0, MTK_DPMAIF_UL_INT_UNMASK_V1);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMSR0, ~MTK_DPMAIF_UL_INT_UNMASK_V1);
  for (tries = 0u; tries < 10000u; ++tries) {
    uint32_t m = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2TIMR0);
    if ((MTK_DPMAIF_UL_INT_UNMASK_V1 & ~m) != 0u) break;
    udelay(ops, 1u);
  }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RISAR0, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMCR0, MTK_DPMAIF_DL_INT_UNMASK_V1);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMSR0, ~MTK_DPMAIF_DL_INT_UNMASK_V1);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, (v & 0xFFFFFF80u) | 0x3Cu);
  for (tries = 0u; tries < 10000u; ++tries) {
    uint32_t m = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMR0);
    if ((MTK_DPMAIF_DL_INT_UNMASK_V1 & ~m) != 0u) break;
    udelay(ops, 1u);
  }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_IP_BUSY, 0xFFFFFFFFu);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_IP_BUSY_MASK, 0u);

  /* 2. PD_DL global parameters (ccci_dpmaif.ko:dpmaif_start.988 0x2a37c..0x2a5a0) */
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON0);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON0, (v & 0xFFFF00FFu) | 0x00000400u);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON2);
  v = (v & ~(0x1FFu << 8)) | (13u << 8); /* BAT buf size = 13 * 128 = 1664 (0x680) */
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON2, v);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON2);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON2, v & 0xFFFFFF00u);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON0);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON0, (v & 0x0000FFFFu) | 0x00010000u);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, (v & 0xFF3FFFFFu) | 0x00800000u);

  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_MTU, MTK_DPMAIF_DL_MTU_V1);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON2);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON2, (v & 0x00FFFFFFu) | 0x06000000u);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, (v & 0xFFC0FFFFu) | 0x00030000u);

  /* 3. Normal DL BAT & PIT rings (0x2a5a4..0x2a780) */
  dpmaif_set_dl_bat_base(ops, cfg->bat_pa);
  dpmaif_set_dl_pit_base(ops, cfg->pit_pa);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ,
      (v & 0xFFFF0000u) | (cfg->bat_cnt & 0xFFFFu));

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_BASE_HI_SZ,
      (v & 0xFFFF0000u) | (cfg->pit_cnt & 0xFFFFu));

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_EN);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_EN, v | 1u);

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ, v & ~(1u << 16));

  /* drv1_dpmaif_dl_bat_init_done(0, is_frg=0) */
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x122u; return 0; }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_INIT, 0x80000001u);
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x123u; return 0; }

  /* drv1_dpmaif_dl_pit_init_done(0) */
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_PIT_INIT)) { st->last_error = 0x124u; return 0; }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_INIT, 0x80000001u);
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_PIT_INIT)) { st->last_error = 0x125u; return 0; }

  /* 4. Fragment (FRG) DL BAT ring (0x2a784..0x2a950) */
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_FRG_CON);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_FRG_CON, v | 0x10000000u);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_FRG_CON);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_FRG_CON, (v & 0xFFFF00FFu) | 0x00000F00u);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_FRG_CON);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_FRG_CON, (v & 0xFFFFFF00u) | 0x00000003u);

  dpmaif_set_dl_bat_base(ops, cfg->frg_bat_pa);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ,
      (v & 0xFFFF0000u) | (cfg->frg_bat_cnt & 0xFFFFu));
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ, v & ~(1u << 16));

  /* drv1_dpmaif_dl_bat_init_done(0, is_frg=1) */
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x126u; return 0; }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_INIT, 0x80010001u);
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x127u; return 0; }

  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, v | 0x80000000u);

  /* 5. Commit pre-populated BAT & FRG_BAT counts and enable DL queues (0x2a9f0..0x2aa28) */
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_ADD)) { st->last_error = 0x128u; return 0; }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_ADD,
      0x80010000u | ((cfg->frg_bat_cnt - 1u) & 0xFFFFu));
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_ADD)) { st->last_error = 0x129u; return 0; }

  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_ADD,
      0x80000000u | ((cfg->bat_cnt - 1u) & 0xFFFFu));
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_ADD)) { st->last_error = 0x12Au; return 0; }

  /* drv1_dpmaif_dl_all_frg_queue_en(1) */
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ, v | (1u << 16));
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x12Bu; return 0; }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_INIT, 0x80010000u);
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x12Cu; return 0; }

  /* drv1_dpmaif_dl_all_queue_en(1) */
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_BASE_HI_SZ, v | (1u << 16));
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x12Du; return 0; }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_INIT, 0x80000000u);
  if (!dpmaif_poll_bit31_clear(ops, MTK_DPMAIF_AO_DL_BAT_INIT)) { st->last_error = 0x12Eu; return 0; }

  /* 6. Enable all 4 UL DRB queues (dpmaif_tx_hw_init.904 0x26b3c..0x26ba4) */
  for (q = 0u; q < MTK_DPMAIF_UL_QUEUE_COUNT; ++q) {
    uint32_t drb_words = (cfg->ul_drb_cnt * 2u) & 0xFFFFu; /* (drb_cnt * 8) >> 2 */
    uint32_t off_lo = MTK_DPMAIF_AO_UL_CH0_BASE_LO + q * MTK_DPMAIF_AO_UL_CH_STRIDE;
    uint32_t off_hi = MTK_DPMAIF_AO_UL_CH0_BASE_HI_SZ + q * MTK_DPMAIF_AO_UL_CH_STRIDE;
    uint64_t pa = cfg->ul_drb_pa[q];
    if (pa == 0u) { st->last_error = 0x12Fu; return 0; }
    v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, off_hi);
    v = (v & 0xFFFF0000u) | drb_words;
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, off_hi, v);
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, off_lo, (uint32_t)(pa & 0xFFFFFFFFu));
    v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, off_hi);
    v = (v & 0x00FFFFFFu) | (((uint32_t)((pa >> 32) & 0xFFu)) << 24);
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, off_hi, v);
    v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0);
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0, v | (1u << q));
    v = r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0);
    w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CHNL_ARB0, v | (1u << (8u + q)));
  }
  return 1;
}

/* ==================== 2c. DPMAIF v1 Runtime TX/RX Ring Engine ==================== */

void MtkDpmaifRingInit(MTK_DPMAIF_RING_STATE *r,
                       uint8_t *pit_va, uint32_t pit_cnt,
                       uint8_t *bat_pool_va, uint32_t bat_cnt, uint32_t bat_stride,
                       uint8_t *frg_pool_va, uint32_t frg_cnt, uint32_t frg_stride,
                       uint8_t *ul_drb_va, uint32_t ul_drb_cnt,
                       uint8_t *tx_pool_va, uint64_t tx_pool_pa, uint32_t tx_stride) {
  if (!r) return;
  m_zero(r, sizeof(*r));
  r->pit_va      = pit_va;
  r->pit_cnt     = pit_cnt;
  r->bat_pool_va = bat_pool_va;
  r->bat_cnt     = bat_cnt;
  r->bat_stride  = bat_stride;
  r->frg_pool_va = frg_pool_va;
  r->frg_cnt     = frg_cnt;
  r->frg_stride  = frg_stride;
  r->ul_drb_va   = ul_drb_va;
  r->ul_drb_cnt  = ul_drb_cnt;
  r->tx_pool_va  = tx_pool_va;
  r->tx_pool_pa  = tx_pool_pa;
  r->tx_slots    = ul_drb_cnt / 2u;
  r->tx_stride   = tx_stride;
}

int MtkDpmaifSmemUlPrepareMem(uint8_t *smem_va, uint32_t smem_size) {
  uint32_t q, off = 0u;
  if (!smem_va || smem_size < MTK_DPMAIF_SMEM_UL_MIN_BYTES) return 0;

  /* Fast 32-bit zeroing (5 MiB in <2 ms under -ffreestanding) + exact stock
   * ccci_dpmaif_hif_init_v1 (0x271fc..0x273e8) 3-queue header initialization. */
  if ((((uintptr_t)smem_va) & 3u) == 0u) {
    volatile uint32_t *w = (volatile uint32_t *)(void *)smem_va;
    uint32_t words = smem_size / 4u;
    for (off = 0u; off < words; ++off) {
      w[off] = 0u;
    }
    off = words * 4u;
  }
  while (off < smem_size) {
    smem_va[off++] = 0u;
  }

  for (q = 0u; q < MTK_DPMAIF_SMEM_UL_Q_CNT; ++q) {
    uint8_t *qi = smem_va + (size_t)q * 16u;
    wr_le32_atomic(qi + 0u,  0u);                        /* rd_idx  */
    wr_le32_atomic(qi + 4u,  0u);                        /* wr_idx  */
    wr_le32_atomic(qi + 8u,  0u);                        /* rls_idx */
    wr_le32_atomic(qi + 12u, MTK_DPMAIF_SMEM_UL_DRB_CNT);/* drb_cnt = 1024 */
  }
  mem_barrier_rw();
  return 1;
}

int MtkDpmaifSmemUlAttach(MTK_DPMAIF_RING_STATE *r,
                          uint8_t *smem_va, uint32_t smem_md_pa, uint32_t smem_size) {
  if (!r || !smem_va || smem_md_pa == 0u || smem_size < MTK_DPMAIF_SMEM_UL_MIN_BYTES) {
    return 0;
  }
  r->smem_ul_va        = smem_va;
  r->smem_ul_md_pa     = smem_md_pa;
  r->smem_ul_size      = smem_size;
  r->smem_ul_drb_cnt   = MTK_DPMAIF_SMEM_UL_DRB_CNT;
  r->smem_ul_data_widx = 0u;
  r->ul_drb_widx       = 0u;
  r->ul_drb_ridx       = 0u;
  return 1;
}

void MtkDpmaifMaskDlIrq(const MTK_GEN97MD_OPS *ops) {
  uint32_t v;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32) return;
  /* Exact drv1_dpmaif_mask_dl_interrupt (0x31b84): L2RIMSR0 |= 1 and PD_DL_CON3 |= 1 */
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMSR0, 1u);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, v | 1u);
}

void MtkDpmaifUnmaskDlIrq(const MTK_GEN97MD_OPS *ops) {
  uint32_t v;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32) return;
  /* Exact drv1_dpmaif_unmask_dl_interrupt (0x31c60): L2RIMCR0 = 1 and PD_DL_CON3 &= ~1 */
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_PD_AP_L2RIMCR0, 1u);
  v = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3);
  w32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_CON3, v & ~1u);
}

uint32_t MtkDpmaifTxReclaim(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r) {
  uint32_t hw_ridx, freed;
  if (!r) return 0u;

  /* Stock MT6789 tx_sw_solution reclaim (dpmaif_smem_release_tx_buffer 0x2c1d8..0x2c428):
   * MD1 updates qinfo[0].rd_idx; AP advances qinfo[0].rls_idx = rd_idx. */
  if (r->smem_ul_va && r->smem_ul_drb_cnt >= 4u) {
    uint32_t rd_idx, rls_idx, cnt = r->smem_ul_drb_cnt;
    mem_barrier_rw();
    rd_idx  = rd_le32_atomic(r->smem_ul_va + 0u);
    rls_idx = rd_le32_atomic(r->smem_ul_va + 8u);
    if (rd_idx >= cnt || rls_idx >= cnt) return 0u;
    if (rd_idx >= rls_idx) {
      freed = rd_idx - rls_idx;
    } else {
      freed = cnt - rls_idx + rd_idx;
    }
    if (freed > 0u) {
      wr_le32_atomic(r->smem_ul_va + 8u, rd_idx);
      mem_barrier_rw();
    }
    r->ul_drb_ridx = rd_idx;
    return freed;
  }

  if (!ops || !ops->mmio_read32 || r->ul_drb_cnt < 4u) return 0u;
  /* drv1_dpmaif_ul_get_rdidx: (AO_UL + 0x60 + q*4) >> 1 & 0x7FFF */
  hw_ridx = (r32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CH0_RD_IDX) >> 1) & 0x7FFFu;
  if (hw_ridx >= r->ul_drb_cnt) hw_ridx %= r->ul_drb_cnt;
  if (hw_ridx >= r->ul_drb_ridx) {
    freed = hw_ridx - r->ul_drb_ridx;
  } else {
    freed = r->ul_drb_cnt - r->ul_drb_ridx + hw_ridx;
  }
  r->ul_drb_ridx = hw_ridx;
  return freed;
}

int MtkDpmaifTxEnqueueNoKick(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r,
                             uint8_t netif_id, const uint8_t *pkt, uint32_t pkt_len) {
  uint32_t in_flight, slot, next_widx;
  uint64_t pa;
  uint8_t *drb0, *drb1;
  uint8_t ver;

  if (!ops || !ops->mmio_read32 || !ops->mmio_write32 || !r || !pkt) return 0;
  /* MTK Gen97 LHIF/CCMNI supports netif_id 0..20; out-of-range IDs trigger MD1 LHIF assert */
  if (netif_id >= 21u) {
    r->tx_drops++;
    return 0;
  }
  if (pkt_len < 20u) {
    r->tx_drops++;
    return 0;
  }
  ver = (uint8_t)(pkt[0] & 0xF0u);
  if (ver != 0x40u && ver != 0x60u) {
    r->tx_drops++;
    return 0;
  }

  /* Primary stock MT6789 tx_sw_solution UL path (SMEM ID 42):
   * Matches dpmaif_tx_send_skb_to_smem (0x27c4c..0x27d48) +
   * dpmaif_set_skb_data_to_smem_drb (0x30c5c..0x30ed4) bit-for-bit. */
  if (r->smem_ul_va && r->smem_ul_drb_cnt >= 4u) {
    uint32_t wr_idx, rls_idx, cnt = r->smem_ul_drb_cnt, free_cnt;
    uint32_t data_idx, slot_off, data_md_pa, new_wr;
    uint8_t *qinfo = r->smem_ul_va;
    uint8_t *drb_base = r->smem_ul_va + MTK_DPMAIF_SMEM_UL_QINFO_BYTES;

    if (pkt_len > MTK_DPMAIF_SMEM_UL_SLOT_BYTES) {
      r->tx_drops++;
      return 0;
    }

    wr_idx  = rd_le32_atomic(qinfo + 4u);
    rls_idx = rd_le32_atomic(qinfo + 8u);
    if (wr_idx >= cnt || rls_idx >= cnt) {
      r->tx_drops++;
      return 0;
    }
    free_cnt = (rls_idx > wr_idx)
                   ? (rls_idx - wr_idx - 1u)
                   : (rls_idx + cnt - wr_idx - 1u);
    if (free_cnt < 2u) {
      (void)MtkDpmaifTxReclaim(ops, r);
      rls_idx = rd_le32_atomic(qinfo + 8u);
      if (rls_idx >= cnt) {
        r->tx_drops++;
        return 0;
      }
      free_cnt = (rls_idx > wr_idx)
                     ? (rls_idx - wr_idx - 1u)
                     : (rls_idx + cnt - wr_idx - 1u);
      if (free_cnt < 2u) {
        r->tx_drops++;
        return 0;
      }
    }

    data_idx   = r->smem_ul_data_widx % cnt;
    slot_off   = MTK_DPMAIF_SMEM_UL_DATA_OFF + data_idx * MTK_DPMAIF_SMEM_UL_SLOT_BYTES;
    data_md_pa = r->smem_ul_md_pa + slot_off;
    m_copy(r->smem_ul_va + slot_off, pkt, pkt_len);

    next_widx = (wr_idx + 1u) % cnt;
    drb0 = drb_base + (size_t)wr_idx * 8u;
    drb1 = drb_base + (size_t)next_widx * 8u;
    wr_le32(drb0 + 0u, 0x0005u | ((pkt_len & 0xFFFFu) << 16));
    wr_le32(drb0 + 4u, ((uint32_t)netif_id) << 16);
    wr_le32(drb1 + 0u, (pkt_len & 0xFFFFu) << 16);
    wr_le32(drb1 + 4u, data_md_pa);
    mem_barrier_rw();

    new_wr = (wr_idx + 2u) % cnt;
    wr_le32_atomic(qinfo + 4u, new_wr);

    r->smem_ul_data_widx = (data_idx + 1u) % cnt;
    r->ul_drb_widx       = new_wr;
    r->tx_pkts++;
    r->tx_bytes += pkt_len;
    return 1;
  }

  if (!r->ul_drb_va || !r->tx_pool_va || r->ul_drb_cnt < 4u || r->tx_slots == 0u) return 0;
  if (pkt_len > r->tx_stride) {
    r->tx_drops++;
    return 0;
  }

  (void)MtkDpmaifTxReclaim(ops, r);
  if (r->ul_drb_widx >= r->ul_drb_ridx) {
    in_flight = r->ul_drb_widx - r->ul_drb_ridx;
  } else {
    in_flight = r->ul_drb_cnt - r->ul_drb_ridx + r->ul_drb_widx;
  }
  /* Require 2 DRBs + 2-DRB safety margin so SW write index never catches HW read index */
  if (in_flight + 4u > r->ul_drb_cnt) {
    r->tx_drops++;
    return 0;
  }

  slot = (r->ul_drb_widx >> 1) % r->tx_slots;
  m_copy(r->tx_pool_va + (size_t)slot * r->tx_stride, pkt, pkt_len);
  pa = r->tx_pool_pa + (uint64_t)slot * (uint64_t)r->tx_stride;

  /* Legacy HW DPMAIF UL 2-DRB pair (fallback when SMEM ID 42 is absent):
   *   DRB[0] MSG:     w0 = 0x0005 | (pkt_len << 16), w1 = (netif_id << 16)
   *   DRB[1] PAYLOAD: w0 = ((pa >> 32) << 8) | (pkt_len << 16), w1 = pa[31:0] */
  drb0 = r->ul_drb_va + (size_t)r->ul_drb_widx * 8u;
  next_widx = (r->ul_drb_widx + 1u) % r->ul_drb_cnt;
  drb1 = r->ul_drb_va + (size_t)next_widx * 8u;

  wr_le32(drb0 + 0u, 0x0005u | ((pkt_len & 0xFFFFu) << 16));
  wr_le32(drb0 + 4u, ((uint32_t)netif_id) << 16);
  wr_le32(drb1 + 0u, (((uint32_t)((pa >> 32) & 0xFFu)) << 8) | ((pkt_len & 0xFFFFu) << 16));
  wr_le32(drb1 + 4u, (uint32_t)(pa & 0xFFFFFFFFu));
  mem_barrier_rw();

  /* drv1_dpmaif_ul_add_wcnt(q=0, drb_cnt * 2 = 4 words): AO_UL + 0xB0 */
  if (!dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_UL_CH0_ADD_WCNT)) {
    r->tx_drops++;
    return 0;
  }
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_UL_CH0_ADD_WCNT, 0x80000004u);
  (void)dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_UL_CH0_ADD_WCNT);

  r->ul_drb_widx = (r->ul_drb_widx + 2u) % r->ul_drb_cnt;
  r->tx_pkts++;
  r->tx_bytes += pkt_len;
  return 1;
}

void MtkDpmaifTxKick(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r) {
  if (!ops || !ops->mmio_write32 || !r || !r->smem_ul_va) return;
  mem_barrier_rw();
  /* Ring MD1 UL SMEM doorbell once per batch: PD_MD_MISC (0x1022C000) + 0x1C = 3 */
  w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_MD_DL_SW_IRQ, 3u);
}

int MtkDpmaifTxEnqueue(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r,
                       uint8_t netif_id, const uint8_t *pkt, uint32_t pkt_len) {
  if (!MtkDpmaifTxEnqueueNoKick(ops, r, netif_id, pkt, pkt_len)) return 0;
  MtkDpmaifTxKick(ops, r);
  return 1;
}

uint32_t MtkDpmaifRxDrain(const MTK_GEN97MD_OPS *ops, MTK_DPMAIF_RING_STATE *r,
                          uint32_t budget, MTK_DPMAIF_RX_EMIT_FN emit_fn, void *user_ctx) {
  uint32_t pit_widx, pit_consumed = 0u, bat_consumed = 0u, frg_consumed = 0u, emitted = 0u;
  if (!ops || !ops->mmio_read32 || !ops->mmio_write32 || !r) return 0u;
  if (!r->pit_va || !r->bat_pool_va || r->pit_cnt == 0u || r->bat_cnt == 0u) return 0u;
  if (budget == 0u) budget = r->pit_cnt;

  pit_widx = r32(ops, MTK_GEN97MD_REG_DPMAIF_UL, MTK_DPMAIF_PD_DL_PIT_WR_IDX) & 0xFFFFu;
  if (pit_widx >= r->pit_cnt) return 0u;

  mem_barrier_rw();
  while (r->pit_rd_idx != pit_widx && pit_consumed < budget) {
    const uint8_t *pit = r->pit_va + (size_t)r->pit_rd_idx * 12u;
    uint32_t w0 = rd_le32(pit + 0u);
    r->rx_pit_seen++;

    if ((w0 & 1u) != 0u) {
      /* MSG PIT (dpmaif_rx_msg_pit 0x2f19c): byte +2 = netif_id; precedes DATA PIT(s) */
      r->reasm_netif    = (uint8_t)((w0 >> 16) & 0xFFu);
      r->reasm_len      = 0u;
      r->reasm_active   = 1u;
      r->reasm_overflow = 0u;
    } else {
      /* DATA PIT (dpmaif_rx_data_collect.1079 0x2e600..0x2e8dc):
       *   bit 1 = c_bit (1=more frags, 0=final), bit 2 = is_frg,
       *   bits[15:3] = bid, bits[31:16] = dlen */
      uint32_t c_bit  = (w0 >> 1) & 1u;
      uint32_t is_frg = (w0 >> 2) & 1u;
      uint32_t bid    = (w0 >> 3) & 0x1FFFu;
      uint32_t dlen   = (w0 >> 16) & 0xFFFFu;
      const uint8_t *src = NULL;
      uint32_t src_cap = 0u;

      if (is_frg) {
        frg_consumed++;
        r->rx_frg_seen++;
        if (r->frg_pool_va && bid < r->frg_cnt) {
          src = r->frg_pool_va + (size_t)bid * r->frg_stride;
          src_cap = r->frg_stride;
        }
      } else {
        bat_consumed++;
        if (bid < r->bat_cnt) {
          src = r->bat_pool_va + (size_t)bid * r->bat_stride;
          src_cap = r->bat_stride;
        }
      }

      /* Single-PIT zero-extra-copy fast-path (99.9%+ of MTU<=1500 IP packets):
       * emit straight from BAT DMA buffer so host uses one SIMD RtlCopyMemory instead of 2 copies. */
      if (c_bit == 0u && r->reasm_len == 0u && !r->reasm_overflow) {
        if (src && dlen >= 20u && dlen <= src_cap && dlen <= MTK_DPMAIF_RX_REASM_CAP) {
          uint8_t ver = (uint8_t)(src[0] & 0xF0u);
          if (ver == 0x40u || ver == 0x60u) {
            r->last_rx_netif = r->reasm_netif;
            if (!emit_fn || emit_fn(user_ctx, r->reasm_netif, src, dlen)) {
              r->rx_pkts++;
              r->rx_bytes += dlen;
              emitted++;
            } else {
              r->rx_drops++;
            }
          } else {
            r->rx_drops++;
          }
        } else if (dlen > 0u) {
          r->rx_drops++;
        }
        r->reasm_active   = 0u;
        r->reasm_overflow = 0u;
      } else {
        if (src && dlen > 0u && dlen <= src_cap && !r->reasm_overflow) {
          if (r->reasm_len + dlen <= MTK_DPMAIF_RX_REASM_CAP) {
            m_copy(r->reasm_buf + r->reasm_len, src, dlen);
            r->reasm_len += dlen;
          } else {
            r->reasm_overflow = 1u;
          }
        } else if (dlen > 0u) {
          r->reasm_overflow = 1u;
        }

        if (c_bit == 0u) {
          if (!r->reasm_overflow && r->reasm_len >= 20u) {
            uint8_t ver = (uint8_t)(r->reasm_buf[0] & 0xF0u);
            if (ver == 0x40u || ver == 0x60u) {
              r->last_rx_netif = r->reasm_netif;
              if (!emit_fn || emit_fn(user_ctx, r->reasm_netif, r->reasm_buf, r->reasm_len)) {
                r->rx_pkts++;
                r->rx_bytes += r->reasm_len;
                emitted++;
              } else {
                r->rx_drops++;
              }
            } else {
              r->rx_drops++;
            }
          } else if (r->reasm_len > 0u || r->reasm_overflow) {
            r->rx_drops++;
          }
          r->reasm_len      = 0u;
          r->reasm_active   = 0u;
          r->reasm_overflow = 0u;
        }
      }
    }

    r->pit_rd_idx = (r->pit_rd_idx + 1u) % r->pit_cnt;
    pit_consumed++;
  }

  /* Refill hardware credits in exact stock order (dpmaifq_rx_notify_hw.1096 0x2f4d0..0x2f708):
   *   1. FRG BAT count (AO_DL_BAT_ADD = 0x80010000 | cnt)
   *   2. Normal BAT count (AO_DL_BAT_ADD = 0x80000000 | cnt)
   *   3. PIT remain count (AO_DL_PIT_ADD = 0x80000000 | cnt) */
  if (frg_consumed > 0u) {
    if (dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_DL_BAT_ADD)) {
      w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_ADD,
          0x80010000u | (frg_consumed & 0xFFFFu));
      (void)dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_DL_BAT_ADD);
    }
  }
  if (bat_consumed > 0u) {
    if (dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_DL_BAT_ADD)) {
      w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_BAT_ADD,
          0x80000000u | (bat_consumed & 0xFFFFu));
      (void)dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_DL_BAT_ADD);
    }
  }
  if (pit_consumed > 0u) {
    if (dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_DL_PIT_ADD)) {
      w32(ops, MTK_GEN97MD_REG_DPMAIF_AO, MTK_DPMAIF_AO_DL_PIT_ADD,
          0x80000000u | (pit_consumed & 0xFFFFu));
      (void)dpmaif_poll_bit31_clear_fast(ops, MTK_DPMAIF_AO_DL_PIT_ADD);
    }
  }
  return emitted;
}

/* ==================== 3. ccci_ringbuf & CCIF0 Engine ==================== */

/* Layout: [0xEE0000EE, 0xEE0000EE] (8B) | MTK_CCCI_RING_META (24B) |
 *         rx_buf[rx_size] | tx_buf[tx_size] | [0xFF0000FF, 0xFF0000FF] (8B) */
#define MTK_GEN97MD_RING_HDR_BYTES  (8u + (uint32_t)sizeof(MTK_CCCI_RING_META))
#define MTK_GEN97MD_RING_FTR_BYTES  8u
#define MTK_GEN97MD_PKT_OVH_BYTES   16u /* 8B header + 8B footer */

uint32_t MtkCcciRingTotalBytes(uint32_t rx_size, uint32_t tx_size) {
  return MTK_GEN97MD_RING_HDR_BYTES + rx_size + tx_size + MTK_GEN97MD_RING_FTR_BYTES;
}

int MtkCcciRingInit(uint8_t *buf, uint32_t buf_size, uint32_t rx_size, uint32_t tx_size) {
  uint32_t total;
  if (!buf || rx_size < 32u || tx_size < 32u || (rx_size & 7u) != 0u || (tx_size & 7u) != 0u) return 0;
  if (rx_size > 0x01000000u || tx_size > 0x01000000u) return 0;
  total = MtkCcciRingTotalBytes(rx_size, tx_size);
  if (buf_size < total) return 0;

  m_zero(buf, total);
  wr_le32(buf + 0u, MTK_CCCI_RING_GUARD_HEAD);
  wr_le32(buf + 4u, MTK_CCCI_RING_GUARD_HEAD);
  /* Stock ccci_ccif.ko:ccci_create_ringbuf (0x568..0x590):
   *   +8:  rx_read, +12: rx_write, +16: rx_length
   *   +20: tx_read, +24: tx_write, +28: tx_length */
  wr_le32(buf + 8u,  0u);
  wr_le32(buf + 12u, 0u);
  wr_le32(buf + 16u, rx_size);
  wr_le32(buf + 20u, 0u);
  wr_le32(buf + 24u, 0u);
  wr_le32(buf + 28u, tx_size);
  wr_le32(buf + total - 8u, MTK_CCCI_RING_GUARD_TAIL);
  wr_le32(buf + total - 4u, MTK_CCCI_RING_GUARD_TAIL);
  return 1;
}

static int init_gen97_ring_pool_16(uint8_t *buf, uint32_t buf_size, uint32_t min_size,
                                   const uint32_t rx_sizes[16], const uint32_t tx_sizes[16],
                                   uint8_t *out_q_ptrs[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT],
                                   uint32_t out_q_sizes[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT]) {
  uint32_t off = 0u, i;
  if (!buf || buf_size < min_size) return 0;
  m_zero(buf, min_size);
  for (i = 0u; i < 16u; ++i) {
    uint32_t total = MtkCcciRingTotalBytes(rx_sizes[i], tx_sizes[i]);
    if (off + total > buf_size) return 0;
    if (rx_sizes[i] > 0u && tx_sizes[i] > 0u) {
      if (!MtkCcciRingInit(buf + off, total, rx_sizes[i], tx_sizes[i])) return 0;
    } else {
      wr_le32(buf + off + 0u, MTK_CCCI_RING_GUARD_HEAD);
      wr_le32(buf + off + 4u, MTK_CCCI_RING_GUARD_HEAD);
      wr_le32(buf + off + total - 8u, MTK_CCCI_RING_GUARD_TAIL);
      wr_le32(buf + off + total - 4u, MTK_CCCI_RING_GUARD_TAIL);
    }
    if (i < MTK_GEN97MD_GEN97_RING_QUEUE_COUNT) {
      if (out_q_ptrs)  out_q_ptrs[i]  = buf + off;
      if (out_q_sizes) out_q_sizes[i] = total;
    }
    off += total;
  }
  return 1;
}

int MtkGen97ModemInitGen97Rings(uint8_t *ccism_buf, uint32_t ccism_size,
                           uint8_t *out_q_ptrs[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT],
                           uint32_t out_q_sizes[MTK_GEN97MD_GEN97_RING_QUEUE_COUNT]) {
  /* Exact Gen97 (md_gen=6297 >= 6295) rx/tx queue sizes from ccci_ccif.ko:md_ccif_ring_buf_init (0x3710, .rodata+0x3284/0x32c4). */
  static const uint32_t kRx[16] = {
    80u*1024u, 80u*1024u, 40u*1024u, 80u*1024u, 20u*1024u, 20u*1024u, 64u*1024u, 0u, 8u*1024u,
    0u, 0u, 0u, 0u, 0u, 0u, 0u
  };
  static const uint32_t kTx[16] = {
    128u*1024u, 40u*1024u, 8u*1024u, 40u*1024u, 20u*1024u, 20u*1024u, 64u*1024u, 0u, 8u*1024u,
    0u, 0u, 0u, 0u, 0u, 0u, 0u
  };
  return init_gen97_ring_pool_16(ccism_buf, ccism_size, MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU,
                                 kRx, kTx, out_q_ptrs, out_q_sizes);
}

int MtkGen97ModemInitGen97ExpRings(uint8_t *exp_buf, uint32_t exp_size) {
  /* Exact Gen97 SMEM_USER_CCISM_MCU_EXP (id=20) sizes from ccci_ccif.ko:md_ccif_exp_ring_buf_init (0x3514, .rodata+0x31c4). */
  static const uint32_t kExp[16] = {
    12u*1024u, 32u*1024u, 8u*1024u, 0u, 0u, 0u, 8u*1024u, 0u,
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
  };
  return init_gen97_ring_pool_16(exp_buf, exp_size, MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU_EXP,
                                 kExp, kExp, NULL, NULL);
}

int MtkCcciRingValidate(const uint8_t *buf, uint32_t buf_size) {
  uint32_t rx_len, tx_len, rx_r, rx_w, tx_r, tx_w, total;
  if (!buf || buf_size < MTK_GEN97MD_RING_HDR_BYTES + MTK_GEN97MD_RING_FTR_BYTES + 64u) return 0;
  if (rd_le32(buf + 0u) != MTK_CCCI_RING_GUARD_HEAD ||
      rd_le32(buf + 4u) != MTK_CCCI_RING_GUARD_HEAD) return 0;
  rx_r   = rd_le32(buf + 8u);
  rx_w   = rd_le32(buf + 12u);
  rx_len = rd_le32(buf + 16u);
  tx_r   = rd_le32(buf + 20u);
  tx_w   = rd_le32(buf + 24u);
  tx_len = rd_le32(buf + 28u);
  if (rx_len < 32u || tx_len < 32u || rx_len > 0x01000000u || tx_len > 0x01000000u) return 0;
  if ((rx_len & 7u) != 0u || (tx_len & 7u) != 0u) return 0;
  total = MtkCcciRingTotalBytes(rx_len, tx_len);
  if (buf_size < total) return 0;
  if (rx_r >= rx_len || rx_w >= rx_len || tx_r >= tx_len || tx_w >= tx_len) return 0;
  if (rd_le32(buf + total - 8u) != MTK_CCCI_RING_GUARD_TAIL ||
      rd_le32(buf + total - 4u) != MTK_CCCI_RING_GUARD_TAIL) return 0;
  return 1;
}

static void ring_copy_in(uint8_t *ring, uint32_t cap, uint32_t *pos, const uint8_t *src, uint32_t len) {
  uint32_t p = *pos;
  uint32_t first = cap - p;
  if (len <= first) {
    m_copy(ring + p, src, len);
    p += len;
    if (p == cap) p = 0u;
  } else {
    m_copy(ring + p, src, first);
    m_copy(ring, src + first, len - first);
    p = len - first;
  }
  *pos = p;
}

static void ring_copy_out(const uint8_t *ring, uint32_t cap, uint32_t *pos, uint8_t *dst, uint32_t len) {
  uint32_t p = *pos;
  uint32_t first = cap - p;
  if (len <= first) {
    if (dst) m_copy(dst, ring + p, len);
    p += len;
    if (p == cap) p = 0u;
  } else {
    if (dst) {
      m_copy(dst, ring + p, first);
      m_copy(dst + first, ring, len - first);
    }
    p = len - first;
  }
  *pos = p;
}

uint32_t MtkCcciRingWriteable(const uint8_t *buf, uint32_t buf_size) {
  uint32_t tx_len, tx_r, tx_w, avail;
  if (!MtkCcciRingValidate(buf, buf_size)) return 0u;
  tx_r   = rd_le32(buf + 20u);
  tx_w   = rd_le32(buf + 24u);
  tx_len = rd_le32(buf + 28u);
  avail  = (tx_w >= tx_r) ? (tx_len - (tx_w - tx_r) - 1u) : (tx_r - tx_w - 1u);
  return (avail > MTK_GEN97MD_PKT_OVH_BYTES) ? (avail - MTK_GEN97MD_PKT_OVH_BYTES) : 0u;
}

uint32_t MtkCcciRingReadable(const uint8_t *buf, uint32_t buf_size) {
  uint32_t rx_len, rx_r, rx_w;
  if (!MtkCcciRingValidate(buf, buf_size)) return 0u;
  rx_r   = rd_le32(buf + 8u);
  rx_w   = rd_le32(buf + 12u);
  rx_len = rd_le32(buf + 16u);
  return (rx_w >= rx_r) ? (rx_w - rx_r) : (rx_len - rx_r + rx_w);
}

int MtkCcciRingWrite(uint8_t *buf, uint32_t buf_size, const uint8_t *data, uint32_t data_len) {
  uint32_t rx_len, tx_len, tx_r, tx_w, aligned_len, needed, free_bytes;
  uint8_t hdr[8], ftr[8], pad[8];
  uint8_t *tx_base;
  if (!data || data_len == 0u || !MtkCcciRingValidate(buf, buf_size)) return 0;
  rx_len = rd_le32(buf + 16u);
  tx_r   = rd_le32(buf + 20u);
  tx_w   = rd_le32(buf + 24u);
  tx_len = rd_le32(buf + 28u);
  aligned_len = align8(data_len);
  needed = aligned_len + MTK_GEN97MD_PKT_OVH_BYTES;
  free_bytes = (tx_w >= tx_r) ? (tx_len - (tx_w - tx_r) - 1u) : (tx_r - tx_w - 1u);
  if (needed > free_bytes) return 0;

  wr_le32(hdr + 0u, MTK_CCCI_PKT_HEADER_MAGIC);
  wr_le32(hdr + 4u, data_len);
  wr_le32(ftr + 0u, MTK_CCCI_PKT_FOOTER_MAGIC);
  wr_le32(ftr + 4u, MTK_CCCI_PKT_FOOTER_MAGIC);
  m_zero(pad, sizeof(pad));

  tx_base = buf + MTK_GEN97MD_RING_HDR_BYTES + rx_len;
  ring_copy_in(tx_base, tx_len, &tx_w, hdr, 8u);
  ring_copy_in(tx_base, tx_len, &tx_w, data, data_len);
  if (aligned_len > data_len) {
    ring_copy_in(tx_base, tx_len, &tx_w, pad, aligned_len - data_len);
  }
  ring_copy_in(tx_base, tx_len, &tx_w, ftr, 8u);
  /* Ensure packet payload and footer hit Normal Non-Cacheable SMEM before advancing tx_write */
  mem_barrier_rw();
  wr_le32(buf + 24u, tx_w);
  mem_barrier_rw();
  return 1;
}

int MtkCcciRingRead(uint8_t *buf, uint32_t buf_size, uint8_t *out_data, uint32_t out_cap,
                    uint32_t *out_len) {
  uint32_t rx_len, rx_r, rx_w, avail, magic, pkt_len, aligned_len, needed, pos;
  uint8_t hdr[8], ftr[8];
  const uint8_t *rx_base;
  if (out_len) *out_len = 0u;
  if (!MtkCcciRingValidate(buf, buf_size)) return 0;
  rx_r   = rd_le32(buf + 8u);
  rx_w   = rd_le32(buf + 12u);
  rx_len = rd_le32(buf + 16u);
  mem_barrier_rw();
  avail  = (rx_w >= rx_r) ? (rx_w - rx_r) : (rx_len - rx_r + rx_w);
  if (avail < MTK_GEN97MD_PKT_OVH_BYTES) return 0;

  rx_base = buf + MTK_GEN97MD_RING_HDR_BYTES;
  pos = rx_r;
  ring_copy_out(rx_base, rx_len, &pos, hdr, 8u);
  magic   = rd_le32(hdr + 0u);
  pkt_len = rd_le32(hdr + 4u);
  if (magic != MTK_CCCI_PKT_HEADER_MAGIC || pkt_len == 0u || pkt_len > rx_len) return -1;
  aligned_len = align8(pkt_len);
  needed = aligned_len + MTK_GEN97MD_PKT_OVH_BYTES;
  if (needed > avail) return -1;
  if (out_data && pkt_len > out_cap) return -2;

  ring_copy_out(rx_base, rx_len, &pos, out_data, pkt_len);
  if (aligned_len > pkt_len) {
    ring_copy_out(rx_base, rx_len, &pos, NULL, aligned_len - pkt_len);
  }
  ring_copy_out(rx_base, rx_len, &pos, ftr, 8u);
  if (rd_le32(ftr + 0u) != MTK_CCCI_PKT_FOOTER_MAGIC ||
      rd_le32(ftr + 4u) != MTK_CCCI_PKT_FOOTER_MAGIC) {
    return -1;
  }

  mem_barrier_rw();
  wr_le32(buf + 8u, pos);
  mem_barrier_rw();
  if (out_len) *out_len = pkt_len;
  return 1;
}

void MtkCcifWriteSramAt(const MTK_GEN97MD_OPS *ops, uint32_t sram_off, const void *src, uint32_t len) {
  const uint8_t *p = (const uint8_t *)src;
  uint32_t off;
  if (!ops || !src || sram_off >= MTK_GEN97MD_CCIF_SRAM_SIZE) return;
  if (len > MTK_GEN97MD_CCIF_SRAM_SIZE - sram_off) len = MTK_GEN97MD_CCIF_SRAM_SIZE - sram_off;
  for (off = 0u; off + 4u <= len; off += 4u) {
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_CHDATA + sram_off + off, rd_le32(p + off));
  }
  if (off < len) {
    uint8_t tail[4] = {0, 0, 0, 0};
    m_copy(tail, p + off, len - off);
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_CHDATA + sram_off + off, rd_le32(tail));
  }
}

void MtkCcifWriteSram(const MTK_GEN97MD_OPS *ops, const void *src, uint32_t len) {
  MtkCcifWriteSramAt(ops, 0u, src, len);
}

void MtkCcifReadSram(const MTK_GEN97MD_OPS *ops, void *dst, uint32_t len) {
  uint8_t *p = (uint8_t *)dst;
  uint32_t off;
  if (!ops || !dst) return;
  if (len > MTK_GEN97MD_CCIF_SRAM_SIZE) len = MTK_GEN97MD_CCIF_SRAM_SIZE;
  for (off = 0u; off + 4u <= len; off += 4u) {
    wr_le32(p + off, r32(ops, MTK_GEN97MD_REG_MD_CCIF0, MTK_GEN97MD_CCIF_CHDATA + off));
  }
  if (off < len) {
    uint8_t tail[4];
    wr_le32(tail, r32(ops, MTK_GEN97MD_REG_MD_CCIF0, MTK_GEN97MD_CCIF_CHDATA + off));
    m_copy(p + off, tail, len - off);
  }
}

int MtkCcifNotifyMd(const MTK_GEN97MD_OPS *ops, uint32_t ch_num) {
  uint32_t bit, busy;
  if (!ops || ch_num >= 24u) return 0;
  bit = 1u << ch_num;
  busy = r32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_BUSY);
  if ((busy & bit) != 0u) return 0;
  w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_BUSY, bit);
  w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_TCHNUM, ch_num);
  return 1;
}

uint32_t MtkCcifAckRx(const MTK_GEN97MD_OPS *ops) {
  uint32_t rch;
  if (!ops) return 0u;
  rch = r32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_RCHNUM);
  if (rch != 0u) {
    w32(ops, MTK_GEN97MD_REG_AP_CCIF0, MTK_GEN97MD_CCIF_ACK, rch);
  }
  return rch;
}

/* ==================== 4. HS1 / HS2 Handshake & SMEM Runtime Data ==================== */

static int rt_append_tlv(uint8_t *buf, uint32_t cap, uint32_t *pos,
                         uint8_t feature_id, uint8_t support_info,
                         const void *payload, uint32_t data_len) {
  MTK_CCCI_RT_FEATURE_HDR hdr;
  if (!buf || !pos) return 0;
  if (*pos > cap || (uint32_t)sizeof(hdr) > cap - *pos) return 0;
  if (data_len > cap - *pos - (uint32_t)sizeof(hdr)) return 0;
  hdr.feature_id   = feature_id;
  hdr.support_info = support_info;
  hdr.reserved[0]  = 0u;
  hdr.reserved[1]  = 0u;
  hdr.data_len     = data_len;
  m_copy(buf + *pos, &hdr, sizeof(hdr));
  *pos += (uint32_t)sizeof(hdr);
  if (data_len > 0u && payload) {
    m_copy(buf + *pos, payload, data_len);
    *pos += data_len;
  }
  return 1;
}

static uint32_t rt_feature_to_smem_user(uint32_t fid) {
  /* Exact 1:1 mapping verified from ccci_md_all.ko:ccci_md_prepare_runtime_data (0x7c34..0x8258) */
  switch (fid) {
    case 2u:  return MTK_GEN97MD_SMEM_USER_CCISM_MCU;     /* 19 */
    case 3u:  return 21u;
    case 4u:  return 17u;
    case 14u: return 16u;
    case 16u: return 5u;
    case 17u: return 7u;
    case 18u: return 8u;
    case 25u: return 11u;
    case 26u: return 9u;
    case 28u: return 20u;
    case 29u: return MTK_GEN97MD_SMEM_USER_RAW_PHY_CAP;   /* 23 */
    case 30u: return 22u;
    case 31u: return 24u;
    case 33u: return 29u;
    case 35u: return 31u;
    case 36u: return 32u;
    case 45u: return MTK_GEN97MD_SMEM_USER_RAW_AMMS_POS;  /* 41 */
    case 49u: return MTK_GEN97MD_SMEM_USER_RAW_EXT42;     /* 42 */
    default:  return 0xFFFFFFFFu;
  }
}

int MtkGen97ModemPrepareRuntimeData(const uint8_t *tag_mem, uint32_t tag_mem_size,
                               const MTK_GEN97MD_STATE *st,
                               const MTK_GEN97MD_QUERY_AP_FEATURE *md_feat,
                               uint8_t *rt_ap_buf, uint32_t rt_ap_cap,
                               uint32_t *out_rt_len, uint32_t *out_supported_cnt,
                               uint32_t trng_seed, uint64_t unix_sec) {
  /* Exact MT6789 Gen97 (ap_plat_info=0x1a85 / 6789, md_generation=0x1899 / 6297)
   * ap_feature_set[64] verified from ccci_md_all.ko:ccci_md_prepare_runtime_data. */
  uint8_t ap_set[MTK_CCCI_FEATURE_COUNT];
  uint32_t i, pos = 0u, sup_cnt = 0u;
  MTK_LK_SMEM_REGION reg;
  uint32_t reg_md_pa = 0u;

  if (out_rt_len)        *out_rt_len = 0u;
  if (out_supported_cnt) *out_supported_cnt = 0u;
  if (!st || !md_feat || !rt_ap_buf || rt_ap_cap < 512u) return 0;

  m_zero(ap_set, sizeof(ap_set));
  ap_set[0]  = 2u; /* BOOT_INFO */
  ap_set[1]  = 2u; /* EXCEPTION_SHARE_MEMORY */
  ap_set[2]  = 2u; /* CCIF_SHARE_MEMORY (SMEM[19] Q0..Q8 rings!) */
  ap_set[3]  = 1u;
  ap_set[4]  = 1u;
  ap_set[5]  = 2u;
  ap_set[6]  = 2u;
  ap_set[7]  = 2u; /* TRNG */
  ap_set[8]  = 2u;
  ap_set[9]  = 2u; /* SBP / WMID */
  ap_set[10] = 2u; /* MISC_INFO */
  ap_set[11] = 2u; /* RTC_TIME */
  ap_set[12] = 2u; /* C2K_FLAGS */
  ap_set[13] = 3u; /* OPTIONAL */
  ap_set[14] = 2u;
  ap_set[15] = 1u; /* CCB disabled (optional in MD1; avoids uninitialized ccb_ctrl assert in ccci_shm_bm.c) */
  ap_set[16] = 2u;
  ap_set[17] = 2u;
  ap_set[18] = 2u;
  ap_set[19] = 2u;
  ap_set[20] = 2u; /* MAX_MTU = 3568 */
  ap_set[21] = 1u;
  ap_set[24] = 1u;
  ap_set[25] = 2u;
  ap_set[26] = 2u;
  ap_set[27] = 2u; /* MULTI_MPU */
  ap_set[28] = 2u;
  ap_set[29] = (!tag_mem ||
                MtkCcciFindSmemUser(tag_mem, tag_mem_size, MTK_GEN97MD_SMEM_USER_RAW_SIB, &reg, &reg_md_pa) ||
                MtkCcciFindSmemUser(tag_mem, tag_mem_size, MTK_GEN97MD_SMEM_USER_RAW_PHY_CAP, &reg, &reg_md_pa))
                   ? 2u : 1u;
  ap_set[30] = 2u;
  ap_set[31] = 3u; /* md_gen 0x1899 > 0x1896 */
  ap_set[32] = 3u; /* MTEE */
  ap_set[33] = (!tag_mem ||
                MtkCcciFindSmemUser(tag_mem, tag_mem_size, MTK_GEN97MD_SMEM_USER_RAW_AMMS_POS, &reg, &reg_md_pa))
                   ? 2u : 1u;
  ap_set[34] = 1u; /* UDC disabled */
  ap_set[35] = 3u; /* md_gen 0x1899 > 0x1898 */
  ap_set[36] = 2u; /* md_gen 0x1899 > 0x1898 */
  ap_set[37] = 1u;
  ap_set[38] = 3u; /* md_gen 0x1899 >= 0x1899 -> MD_MEM_INF (48B) */
  ap_set[45] = 2u; /* MT6789 (0x1a85) explicit special-case -> SMEM[41] */
  ap_set[49] = (tag_mem && MtkCcciFindSmemUser(tag_mem, tag_mem_size, MTK_GEN97MD_SMEM_USER_RAW_EXT42, &reg, &reg_md_pa))
                   ? 3u : 1u;

  m_zero(rt_ap_buf, rt_ap_cap);

  for (i = 0u; i < MTK_CCCI_FEATURE_COUNT; ++i) {
    uint8_t md_b = md_feat->feature_set[i].val;
    uint8_t ap_b = ap_set[i];
    uint8_t md_mask = (uint8_t)(md_b & 0x0Fu);
    uint8_t out_sup = 0u;
    uint8_t payload[48];
    uint32_t plen = 0u;

    /* Exact resolution jump table (ccci_md_all.ko 0x79e4..0x7a8c) */
    switch (md_mask) {
      case 0u: /* NOT_EXIST */
        out_sup = md_b;
        break;
      case 1u: /* NOT_SUPPORT */
        out_sup = 0u;
        break;
      case 2u: /* MUST_SUPPORT */
        out_sup = md_b;
        break;
      case 3u: /* OPTIONAL */
        if ((((uint32_t)(ap_b ^ md_b)) <= 0x0Fu) && ((ap_b & 0x0Eu) != 0u)) {
          out_sup = (uint8_t)((ap_b & 0xF0u) | 2u);
        } else {
          out_sup = (uint8_t)((ap_b & 0xF0u) | 1u);
        }
        break;
      case 4u: /* BACKWARD_EQ */
        if (((md_b >> 4) >= (ap_b >> 4)) && ((ap_b & 0x0Eu) != 0u)) {
          out_sup = (uint8_t)((ap_b & 0xF0u) | 2u);
        } else {
          out_sup = (uint8_t)((ap_b & 0xF0u) | 1u);
        }
        break;
      default:
        out_sup = 0u;
        break;
    }

    if ((out_sup & 0x0Fu) != 2u) {
      if (!rt_append_tlv(rt_ap_buf, rt_ap_cap, &pos, (uint8_t)i, out_sup, NULL, 0u)) return 0;
      continue;
    }

    sup_cnt++;
    m_zero(payload, sizeof(payload));

    if (i == 0u) {
      /* BOOT_INFO (16B): {0, boot_id=0 (normal), adc_type=2 (Phone), 0} */
      wr_le32(payload + 8u, 2u);
      plen = 16u;
    } else if (i == 1u) {
      /* EXCEPTION_SHARE_MEMORY (8B): {SMEM[12].md_pa, 0x10000} */
      uint32_t ex_pa = st->smem_nc_md_pa + 0x00800000u;
      if (tag_mem && MtkCcciFindSmemUser(tag_mem, tag_mem_size, 12u, &reg, &reg_md_pa)) {
        ex_pa = reg_md_pa;
      }
      wr_le32(payload + 0u, ex_pa);
      wr_le32(payload + 4u, 0x00010000u);
      plen = 8u;
    } else if (i == 5u || i == 6u || i == 8u || i == 12u || i == 19u) {
      /* 16-byte zeroed feature records (stock 0x7984, 0x7c58, 0x7cb4, 0x7df4, 0x7fb8) */
      plen = 16u;
    } else if (i == 7u) {
      /* TRNG (16B): {random_u32, 0, 0, 0} */
      wr_le32(payload + 0u, trng_seed ? trng_seed : 0x53414E49u);
      plen = 16u;
    } else if (i == 9u) {
      /* SBP / WMID (16B): {sbp_code=0, wmid=0 (use MD default RAT), 0, 0} */
      plen = 16u;
    } else if (i == 10u) {
      /* MISC_INFO (16B): {3 (MISC_32K_LESS | ...), 0, 0, 0} */
      wr_le32(payload + 0u, 3u);
      plen = 16u;
    } else if (i == 11u) {
      /* RTC_TIME (16B): {unix_sec_lo, unix_sec_hi, tz_min, tz_dst} */
      wr_le32(payload + 0u, (uint32_t)(unix_sec & 0xFFFFFFFFu));
      wr_le32(payload + 4u, (uint32_t)(unix_sec >> 32));
      plen = 16u;
    } else if (i == 13u) {
      /* EX_INFO (8B): {0, 0} */
      plen = 8u;
    } else if (i == 15u) {
      /* CCB (16B): {SMEM[4].md_pa, SMEM[4].sz, SMEM[1].md_pa, SMEM[1]+SMEM[2]+SMEM[3].sz} */
      uint32_t ccb_ctrl_pa = 0u, ccb_ctrl_sz = 0u, ccb_data_pa = 0u, ccb_data_sz = 0u;
      if (tag_mem) {
        if (MtkCcciFindSmemUser(tag_mem, tag_mem_size, 4u, &reg, &reg_md_pa)) {
          ccb_ctrl_pa = reg_md_pa;
          ccb_ctrl_sz = reg.size;
        }
        if (MtkCcciFindSmemUser(tag_mem, tag_mem_size, 1u, &reg, &reg_md_pa)) {
          ccb_data_pa = reg_md_pa;
          ccb_data_sz = reg.size;
          if (MtkCcciFindSmemUser(tag_mem, tag_mem_size, 2u, &reg, &reg_md_pa)) ccb_data_sz += reg.size;
          if (MtkCcciFindSmemUser(tag_mem, tag_mem_size, 3u, &reg, &reg_md_pa)) ccb_data_sz += reg.size;
        }
      }
      wr_le32(payload + 0u,  ccb_ctrl_pa);
      wr_le32(payload + 4u,  ccb_ctrl_sz);
      wr_le32(payload + 8u,  ccb_data_pa);
      wr_le32(payload + 12u, ccb_data_sz);
      plen = 16u;
    } else if (i == 20u) {
      /* MAX_MTU (4B): 0xDF0 (3568) */
      wr_le32(payload + 0u, 0x0DF0u);
      plen = 4u;
    } else if (i == 22u) {
      wr_le32(payload + 0u, 1u);
      plen = 4u;
    } else if (i == 27u) {
      /* MULTI_MPU (0B payload, header only!) */
      plen = 0u;
    } else if (i == 32u) {
      /* MTEE_EN (4B): 0 */
      wr_le32(payload + 0u, 0u);
      plen = 4u;
    } else if (i == 34u) {
      /* UDC (16B): {SMEM[27], SMEM[28]} */
      if (tag_mem && MtkCcciFindSmemUser(tag_mem, tag_mem_size, 27u, &reg, &reg_md_pa)) {
        wr_le32(payload + 0u, reg_md_pa);
        wr_le32(payload + 4u, reg.size);
      }
      if (tag_mem && MtkCcciFindSmemUser(tag_mem, tag_mem_size, 28u, &reg, &reg_md_pa)) {
        wr_le32(payload + 8u,  reg_md_pa);
        wr_le32(payload + 12u, reg.size);
      }
      plen = 16u;
    } else if (i == 38u) {
      /* MD_MEM_INF (48B): 3 x {u32 md_pa, u32 size, u64 ap_pa} */
      uint64_t nc_ap = 0x8E000000ULL, c_ap = 0x8C000000ULL;
      uint32_t toff = 0u, tsz = 0u;
      if (tag_mem && MtkCcciTagFind(tag_mem, tag_mem_size, "smem_layout", &toff, &tsz) &&
          tsz >= 8u && toff <= tag_mem_size - 8u) {
        nc_ap = rd_le64(tag_mem + toff);
      }
      wr_le32(payload + 0u,  0u);
      wr_le32(payload + 4u,  MTK_GEN97MD_SZ_MD_MEM_USAGE);
      wr_le64(payload + 8u,  (uint64_t)MTK_GEN97MD_PA_MD_MEM_USAGE);
      wr_le32(payload + 16u, st->smem_nc_md_pa);
      wr_le32(payload + 20u, st->smem_nc_size);
      wr_le64(payload + 24u, nc_ap);
      wr_le32(payload + 32u, st->smem_c_md_pa);
      wr_le32(payload + 36u, st->smem_c_size);
      wr_le64(payload + 40u, c_ap);
      plen = 48u;
    } else {
      uint32_t uid = rt_feature_to_smem_user(i);
      if (uid != 0xFFFFFFFFu) {
        uint32_t spa = 0u, ssz = 0u;
        int found = (tag_mem != NULL) && MtkCcciFindSmemUser(tag_mem, tag_mem_size, uid, &reg, &reg_md_pa);
        if (found) {
          spa = reg_md_pa;
          ssz = reg.size;
        } else if (i == 49u) {
          /* Stock 0x824c..0x8254: skip feature 49 record entirely if user 42 missing/zero */
          continue;
        } else if (i == 2u) {
          spa = st->smem_nc_md_pa + MTK_GEN97MD_SMEM_NC_OFF_CCISM_MCU;
          ssz = MTK_GEN97MD_SMEM_NC_SZ_CCISM_MCU;
        } else if (i == 29u &&
                   MtkCcciFindSmemUser(tag_mem, tag_mem_size, MTK_GEN97MD_SMEM_USER_RAW_SIB, &reg, &reg_md_pa)) {
          /* md_gen >= 6297 uses SIB (SMEM id=40) instead of PHY_CAP (id=23) */
          spa = reg_md_pa;
          ssz = reg.size;
        } else if (i == 33u || i == 35u) {
          /* Stock ccci_md_config (0x5654): zero-size NC entries keep non-NULL Bank4 offset = prev.end */
          spa = st->smem_nc_md_pa + 0x00800000u;
          ssz = 0u;
        } else if (i == 16u || i == 36u) {
          /* Stock ccci_md_config (0x583c): zero-size cacheable entries keep non-NULL Bank4_C offset */
          spa = st->smem_c_md_pa;
          ssz = 0u;
        }
        wr_le32(payload + 0u, spa);
        wr_le32(payload + 4u, ssz);
        plen = 8u;
      } else if (i > 49u) {
        /* Stock 0x7a94: feature_id > 49 skips writing when resolved to 2 */
        continue;
      } else {
        plen = 0u;
      }
    }

    if (!rt_append_tlv(rt_ap_buf, rt_ap_cap, &pos, (uint8_t)i, out_sup, payload, plen)) {
      return 0;
    }
  }

  mem_barrier_rw();
  if (out_rt_len)        *out_rt_len = pos;
  if (out_supported_cnt) *out_supported_cnt = sup_cnt;
  return 1;
}

int MtkGen97ModemProcessHs1Ex(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                         const uint8_t *tag_mem, uint32_t tag_mem_size,
                         uint8_t *rt_ap_buf, uint32_t rt_ap_cap,
                         uint32_t trng_seed, uint64_t unix_sec,
                         const uint8_t *sram_rx, uint32_t sram_rx_len,
                         uint8_t *out_sram_tx, uint32_t out_cap, uint32_t *out_len) {
  MTK_CCCI_HEADER rx_hdr, tx_hdr;
  MTK_GEN97MD_QUERY_AP_FEATURE md_feat;
  MTK_GEN97MD_AP_QUERY_MD_FEATURE_V21 ap_feat;
  uint32_t total_tx, i, rt_len = 0u, sup_cnt = 0u;

  if (out_len) *out_len = 0u;
  if (!st || !sram_rx || !out_sram_tx) return 0;
  if (sram_rx_len < sizeof(MTK_CCCI_HEADER) + sizeof(MTK_GEN97MD_QUERY_AP_FEATURE)) return 0;

  m_copy(&rx_hdr, sram_rx, sizeof(rx_hdr));
  m_copy(&md_feat, sram_rx + sizeof(rx_hdr), sizeof(md_feat));
  if (md_feat.head_pattern != MTK_GEN97MD_FEATURE_QUERY_PATTERN ||
      md_feat.tail_pattern != MTK_GEN97MD_FEATURE_QUERY_PATTERN) {
    st->last_error = 0x201u;
    return 0;
  }

  for (i = 0u; i < MTK_CCCI_FEATURE_COUNT; ++i) {
    st->hs1_md_features[i] = md_feat.feature_set[i].val;
  }

  /* Step 1: Populate SMEM_USER_RAW_RUNTIME (2 KiB AP->MD TLV list) BEFORE ringing H2D_SRAM! */
  if (rt_ap_buf && rt_ap_cap >= 512u) {
    if (!MtkGen97ModemPrepareRuntimeData(tag_mem, tag_mem_size, st, &md_feat,
                                    rt_ap_buf, rt_ap_cap, &rt_len, &sup_cnt,
                                    trng_seed, unix_sec)) {
      st->last_error = 0x202u;
      return 0;
    }
    st->hs1_rt_bytes   = rt_len;
    st->hs1_feat_count = sup_cnt;
  }

  total_tx = (uint32_t)(sizeof(MTK_CCCI_HEADER) + sizeof(MTK_GEN97MD_AP_QUERY_MD_FEATURE_V21));
  if (out_cap < total_tx) return 0;

  /* Exact stock ccci_ccif.ko:ccif_hif_fill_rt_header (0xb530..0xb5fc) down_header values */
  m_zero(&tx_hdr, sizeof(tx_hdr));
  tx_hdr.data0    = 0x00000000u;
  tx_hdr.data1    = total_tx; /* 0xAC (172 = 16 + 156) */
  tx_hdr.channel  = MTK_CCCI_CH_CONTROL_TX; /* 1 */
  tx_hdr.reserved = MTK_CCCI_CTL_MD_BOOT_READY_ID; /* 0x5555FFFF */

  m_zero(&ap_feat, sizeof(ap_feat));
  ap_feat.head_pattern             = MTK_GEN97MD_AP_FEATURE_QUERY_PATTERN;
  ap_feat.share_memory_support     = MTK_CCCI_SHARE_MEM_MULTI_MPU;
  ap_feat.ap_runtime_data_addr     = st->runtime_data_md_pa;
  ap_feat.ap_runtime_data_size     = MTK_CCCI_SMEM_SIZE_RUNTIME_AP;
  ap_feat.md_runtime_data_addr     = st->runtime_data_md_pa + MTK_CCCI_SMEM_SIZE_RUNTIME_AP;
  ap_feat.md_runtime_data_size     = MTK_CCCI_SMEM_SIZE_RUNTIME_MD;
  ap_feat.noncached_mpu_start_addr = st->smem_nc_md_pa;
  ap_feat.noncached_mpu_total_size = st->smem_nc_size;
  ap_feat.cached_mpu_start_addr    = st->smem_c_md_pa;
  ap_feat.cached_mpu_total_size    = st->smem_c_size;
  /* Feature [1]: support_mask=0, version=1 (0x10) per md_cd_send_runtime_data_v2 (0xa9f8) */
  ap_feat.feature_set[1].val       = (1u << 4);
  ap_feat.tail_pattern             = MTK_GEN97MD_AP_FEATURE_QUERY_PATTERN;

  m_copy(out_sram_tx, &tx_hdr, sizeof(tx_hdr));
  m_copy(out_sram_tx + sizeof(tx_hdr), &ap_feat, sizeof(ap_feat));
  if (out_len) *out_len = total_tx;

  /* Step 2: Write down_header at AP_CCIF0+0x1F0 (sram+0xF0) & ap_feat at AP_CCIF0+0x200 (sram+0x100)
   * preserving up_header/md_feat at +0x00..+0xEF and "nbtr" at +0x1F4..+0x1FF, then ring H2D_SRAM! */
  if (ops && ops->mmio_write32) {
    mem_barrier_rw();
    MtkCcifWriteSramAt(ops, MTK_GEN97MD_CCIF_H2D_SRAM_HDR_OFF, out_sram_tx, total_tx);
    mem_barrier_rw();
    (void)MtkCcifNotifyMd(ops, MTK_GEN97MD_CCIF_H2D_SRAM);
  }

  st->hs1_received = 1u;
  st->fsm_state = MTK_GEN97MD_STATE_WAIT_HS2;
  return 1;
}

int MtkGen97ModemProcessHs1(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                       const uint8_t *sram_rx, uint32_t sram_rx_len,
                       uint8_t *out_sram_tx, uint32_t out_cap, uint32_t *out_len) {
  return MtkGen97ModemProcessHs1Ex(ops, st, NULL, 0u, NULL, 0u, 0u, 0u,
                              sram_rx, sram_rx_len, out_sram_tx, out_cap, out_len);
}

int MtkGen97ModemProcessControlMsg(MTK_GEN97MD_STATE *st, const MTK_CCCI_HEADER *hdr) {
  if (!st || !hdr) return 0;
  st->ctl_rx_count++;
  st->last_ctl_data0 = hdr->data0;
  st->last_ctl_data1 = hdr->data1;
  st->last_ctl_ch    = hdr->channel;
  st->last_ctl_res   = hdr->reserved;
  if ((hdr->channel & 0xFFFFu) != MTK_CCCI_CH_CONTROL_RX) return 0;

  /* Exact stock ccci_md_all.ko:ccci_fsm_recv_control_packet (0x25d70..0x25e50):
   *   data1 == 0 (MD_INIT_START_BOOT):
   *     reserved == 0x5555FFFF -> HS1 event
   *     reserved != 0x5555FFFF -> HS2 READY event! (CCCI_EVENT_HS2) */
  if ((hdr->data1 == MTK_CCCI_CTL_MD_INIT_START_BOOT &&
       hdr->reserved != MTK_CCCI_CTL_MD_BOOT_READY_ID) ||
      hdr->data1 == MTK_CCCI_CTL_MD_BOOT_READY_ID) {
    st->hs2_received = 1u;
    st->fsm_state = MTK_GEN97MD_STATE_READY;
    return 1;
  }
  if (hdr->data1 == MTK_CCCI_CTL_MD_EX ||
      hdr->data1 == MTK_CCCI_CTL_MD_DRV_VER_ERROR ||
      hdr->data1 == MTK_CCCI_CTL_MD_EX_REC_OK ||
      hdr->data1 == MTK_CCCI_CTL_MD_EX_PASS) {
    st->fsm_state = MTK_GEN97MD_STATE_EXCEPTION;
    st->last_error = 0x2E0u | (hdr->data1 & 0x0Fu);
    return 1;
  }
  return 1;
}

/* ==================== 5. CCCI LV Codec (Shared by RPC & FS) ==================== */

int MtkCcciLvParse(const uint8_t *pkt, uint32_t pkt_len,
                   MTK_CCCI_HEADER *out_hdr, uint32_t *out_op_id,
                   MTK_CCCI_LV_ARG *out_args, uint32_t max_args, uint32_t *out_argc) {
  uint32_t op_id, para_num, pos, i;
  if (out_argc) *out_argc = 0u;
  if (!pkt || pkt_len < sizeof(MTK_CCCI_HEADER) + sizeof(MTK_CCCI_LV_HDR)) return 0;
  if (out_hdr) m_copy(out_hdr, pkt, sizeof(*out_hdr));
  op_id    = rd_le32(pkt + 16u);
  para_num = rd_le32(pkt + 20u);
  if (para_num > 16u || para_num > max_args) return 0;

  pos = 24u;
  for (i = 0u; i < para_num; ++i) {
    uint32_t alen, aligned;
    if (pos + 4u > pkt_len) return 0;
    alen = rd_le32(pkt + pos);
    pos += 4u;
    if (alen > pkt_len - pos) return 0;
    if (out_args) {
      out_args[i].data = pkt + pos;
      out_args[i].len  = alen;
    }
    aligned = align4(alen);
    if (aligned > pkt_len - pos) {
      pos = pkt_len;
    } else {
      pos += aligned;
    }
  }
  if (out_op_id) *out_op_id = op_id;
  if (out_argc)  *out_argc  = para_num;
  return 1;
}

int MtkCcciLvBuild(const MTK_CCCI_HEADER *hdr, uint32_t op_id,
                   const MTK_CCCI_LV_ARG *args, uint32_t argc,
                   uint8_t *out_pkt, uint32_t out_cap, uint32_t *out_len) {
  MTK_CCCI_HEADER h;
  uint32_t pos = 24u, i;
  if (out_len) *out_len = 0u;
  if (!hdr || !out_pkt || out_cap < 24u || argc > 16u) return 0;

  for (i = 0u; i < argc; ++i) {
    uint32_t alen = args ? args[i].len : 0u;
    uint32_t aligned = align4(alen);
    if (4u + aligned > out_cap - pos) return 0;
    wr_le32(out_pkt + pos, alen);
    pos += 4u;
    if (alen > 0u && args && args[i].data) {
      m_copy(out_pkt + pos, args[i].data, alen);
    }
    if (aligned > alen) {
      m_zero(out_pkt + pos + alen, aligned - alen);
    }
    pos += aligned;
  }

  h = *hdr;
  h.data1 = pos;
  m_copy(out_pkt, &h, sizeof(h));
  wr_le32(out_pkt + 16u, op_id);
  wr_le32(out_pkt + 20u, argc);
  if (out_len) *out_len = pos;
  return 1;
}

/* ==================== 6. Stock-Derived CCCI_RPC Responder ==================== */

static int lookup_dtbo_gpio(const char *name, uint32_t name_len, int32_t *out_pin) {
  char tmp[65];
  uint32_t n = (name_len < 64u) ? name_len : 64u;
  m_copy(tmp, name, n);
  tmp[n] = 0;

  if (m_streq(tmp, "GPIO_SIM1_HOT_PLUG")) { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM1_HOT_PLUG; return 1; }
  if (m_streq(tmp, "GPIO_SIM2_HOT_PLUG")) { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM2_HOT_PLUG; return 1; }
  if (m_streq(tmp, "GPIO_SIM1_SCLK"))     { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM1_SCLK; return 1; }
  if (m_streq(tmp, "GPIO_SIM1_SRST"))     { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM1_SRST; return 1; }
  if (m_streq(tmp, "GPIO_SIM1_SIO"))      { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM1_SIO; return 1; }
  if (m_streq(tmp, "GPIO_SIM2_SCLK"))     { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM2_SCLK; return 1; }
  if (m_streq(tmp, "GPIO_SIM2_SRST"))     { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM2_SRST; return 1; }
  if (m_streq(tmp, "GPIO_SIM2_SIO"))      { *out_pin = (int32_t)MTK_GEN97MD_GPIO_SIM2_SIO; return 1; }
  if (m_streq(tmp, "GPIO_FDD_Band_Support_Detection_1") ||
      m_streq(tmp, "GPIO_FDD_BAND_SUPPORT_DETECT_1ST_PIN")) {
    *out_pin = (int32_t)MTK_GEN97MD_GPIO_FDD_BAND_DETECT_1ST;
    return 1;
  }
  return 0;
}

static int lookup_dtbo_eint_attr(const char *name, uint32_t name_len, uint32_t type, uint32_t *out_val) {
  char tmp[65];
  uint32_t n = (name_len < 64u) ? name_len : 64u;
  int sim = 0;
  m_copy(tmp, name, n);
  tmp[n] = 0;
  if (m_streq(tmp, "MD1_SIM1_HOT_PLUG_EINT")) sim = 1;
  else if (m_streq(tmp, "MD1_SIM2_HOT_PLUG_EINT")) sim = 2;
  else return -15; /* ERR_SIM_HOT_PLUG_QUERY_STRING */

  switch (type) {
    case MTK_GEN97MD_SIM_EINT_NUM:         *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_NUM : MTK_GEN97MD_SIM2_EINT_NUM; return 0;
    case MTK_GEN97MD_SIM_EINT_DEBOUNCE:    *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_DEBOUNCE_MS : MTK_GEN97MD_SIM2_EINT_DEBOUNCE_MS; return 0;
    case MTK_GEN97MD_SIM_EINT_POLA:        *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_POLA : MTK_GEN97MD_SIM2_EINT_POLA; return 0;
    case MTK_GEN97MD_SIM_EINT_SENS:        *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_SENS : MTK_GEN97MD_SIM2_EINT_SENS; return 0;
    case MTK_GEN97MD_SIM_EINT_SOCKE:       *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_SOCKET : MTK_GEN97MD_SIM2_EINT_SOCKET; return 0;
    case MTK_GEN97MD_SIM_EINT_DEDICATEDEN: *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_DEDICATED : MTK_GEN97MD_SIM2_EINT_DEDICATED; return 0;
    case MTK_GEN97MD_SIM_EINT_SRCPIN:      *out_val = (sim == 1) ? MTK_GEN97MD_SIM1_EINT_SRCPIN : MTK_GEN97MD_SIM2_EINT_SRCPIN; return 0;
    default: return -14; /* ERR_SIM_HOT_PLUG_QUERY_TYPE */
  }
}

static uint32_t read_gpio_pin_val(const MTK_GEN97MD_OPS *ops, const MTK_GEN97MD_STATE *st, uint32_t pin) {
  if (ops && ops->mmio_read32 && pin < 192u) {
    /* Always read live hardware GPIO_DIN first (zero guesswork on SIM1_GPIO23 / SIM2_GPIO24!) */
    uint32_t din = r32(ops, MTK_GEN97MD_REG_GPIO, MTK_GEN97MD_GPIO_DIN_BASE + (pin / 32u) * 0x10u);
    return (din >> (pin % 32u)) & 1u;
  }
  if (pin == MTK_GEN97MD_GPIO_SIM1_HOT_PLUG) return st->sim.sim1_tray_present ? 0u : 1u;
  if (pin == MTK_GEN97MD_GPIO_SIM2_HOT_PLUG) return st->sim.sim2_tray_present ? 0u : 1u;
  return 0u;
}

int MtkGen97ModemHandleRpcPacket(const MTK_GEN97MD_OPS *ops, MTK_GEN97MD_STATE *st,
                            const uint8_t *req_pkt, uint32_t req_len,
                            uint8_t *resp_pkt, uint32_t resp_cap, uint32_t *out_resp_len) {
  MTK_CCCI_HEADER hdr;
  uint32_t op_id = 0u, argc = 0u;
  MTK_CCCI_LV_ARG in_args[8], out_args[4];
  uint32_t out_argc = 0u;
  uint8_t w0[4], w1[4], clkbuf[18], gpadc_out[88], amms_resp[8];

  if (!st || !MtkCcciLvParse(req_pkt, req_len, &hdr, &op_id, in_args, 8u, &argc)) {
    return 0;
  }
  /* Stock ccci_md_all.ko:port_rpc_recv_match (0x1c45c: cmp w10, #0x20):
   * Q1 multiplexes CCCI_RPC (ch 32) with ccci_ipc (ch 34), ttyC2/3/6, imsm, woa, etc.
   * NEVER treat non-RPC packets as RPC or send spurious CH_RPC_TX replies into slot 0
   * (doing so crashes MD1 ccci_rpc_data.c:380 with duplicate gpd_head in rpc_buf_table[0])! */
  if ((hdr.channel & 0xFFFFu) != MTK_CCCI_CH_RPC_RX) {
    return 0;
  }
  st->rpc_rx_count++;
  st->last_rpc_op = op_id;

  wr_le32(w0, 0u);
  wr_le32(w1, 0u);

  switch (op_id) {
    case MTK_GEN97MD_RPC_OP_GET_EINT_ATTR:
      if (argc >= 3u && in_args[0].len >= 1u && in_args[2].len >= 4u) {
        uint32_t qtype = rd_le32(in_args[2].data);
        uint32_t val = 0u;
        int rc = lookup_dtbo_eint_attr((const char *)in_args[0].data, in_args[0].len, qtype, &val);
        wr_le32(w0, (uint32_t)rc);
        wr_le32(w1, (rc == 0) ? val : (uint32_t)rc);
      } else {
        wr_le32(w0, (uint32_t)MTK_MD_FS_PARAM_ERROR);
        wr_le32(w1, (uint32_t)MTK_MD_FS_PARAM_ERROR);
      }
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_GET_GPIO_NUM:
      if (argc >= 2u && in_args[0].len >= 1u) {
        int32_t pin = MTK_MD_FS_FUNC_FAIL;
        (void)lookup_dtbo_gpio((const char *)in_args[0].data, in_args[0].len, &pin);
        wr_le32(w0, (uint32_t)pin);
        wr_le32(w1, (uint32_t)pin);
      } else {
        wr_le32(w0, (uint32_t)MTK_MD_FS_PARAM_ERROR);
        wr_le32(w1, (uint32_t)MTK_MD_FS_PARAM_ERROR);
      }
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_GET_GPIO_VAL:
      if (argc == 1u && in_args[0].len >= 4u) {
        uint32_t pin = rd_le32(in_args[0].data);
        uint32_t val = read_gpio_pin_val(ops, st, pin);
        wr_le32(w0, val);
        wr_le32(w1, val);
      } else {
        wr_le32(w0, (uint32_t)MTK_MD_FS_PARAM_ERROR);
        wr_le32(w1, (uint32_t)MTK_MD_FS_PARAM_ERROR);
      }
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_GET_GPIO_ADC: {
      /* Exact Gen97 ccci_md_all.ko:rpc_msg_handler (0x1cc7c / 0x1d260) wire contract:
       *   in[0].len == 425 (0x1A9): v2 (what@0 u16, mask@2 u16, names[10][34]@4, ids[10]@0x158, adc_cnt@0x1A5)
       *     -> out_argc=2: w0(4B)=0, gpadc_out(88B): gpio_num[10]@0, gpio_val[10]@0x28, adc_mv@0x50, adc_raw@0x54
       *   in[0].len == 157 (0x09D): v1 legacy (what@0 u8, mask@1 u8, names[3][34]@2, ids[3]@0x68, adc_cnt@0x99)
       *     -> out_argc=2: w0(4B)=0, gpadc_out(32B): gpio_num[3]@0, gpio_val[3]@0x0C, adc_mv@0x18, adc_raw@0x1C */
      uint32_t i;
      for (i = 0u; i < sizeof(gpadc_out); ++i) gpadc_out[i] = 0x0Fu;
      if (argc == 1u && in_args[0].len >= 425u) {
        const uint8_t *inb = in_args[0].data;
        uint32_t what = (uint32_t)inb[0] | ((uint32_t)inb[1] << 8);
        uint32_t mask = (uint32_t)inb[2] | ((uint32_t)inb[3] << 8);
        for (i = 0u; i < 10u; ++i) {
          if ((mask & (1u << i)) != 0u) {
            int32_t pin = (int32_t)rd_le32(inb + 0x158u + i * 4u);
            if ((what & 1u) != 0u && lookup_dtbo_gpio((const char *)(inb + 4u + i * 34u), 34u, &pin)) {
              wr_le32(gpadc_out + i * 4u, (uint32_t)pin);
            }
            if ((what & 2u) != 0u && pin >= 0) {
              wr_le32(gpadc_out + 0x28u + i * 4u, read_gpio_pin_val(ops, st, (uint32_t)pin));
            }
          }
        }
        if ((what & 0x10u) != 0u) wr_le32(gpadc_out + 0x50u, 0u);
        if ((what & 0x20u) != 0u) wr_le32(gpadc_out + 0x54u, 0u);
        wr_le32(w0, 0u);
        out_args[0].data = w0; out_args[0].len = 4u;
        out_args[1].data = gpadc_out; out_args[1].len = 88u;
        out_argc = 2u;
      } else if (argc == 1u && in_args[0].len >= 157u) {
        const uint8_t *inb = in_args[0].data;
        uint32_t what = inb[0];
        uint32_t mask = inb[1] & 0x07u;
        for (i = 0u; i < 3u; ++i) {
          if ((mask & (1u << i)) != 0u) {
            int32_t pin = (int32_t)rd_le32(inb + 0x68u + i * 4u);
            if ((what & 1u) != 0u && lookup_dtbo_gpio((const char *)(inb + 2u + i * 34u), 34u, &pin)) {
              wr_le32(gpadc_out + i * 4u, (uint32_t)pin);
            }
            if ((what & 2u) != 0u && pin >= 0) {
              wr_le32(gpadc_out + 0x0Cu + i * 4u, read_gpio_pin_val(ops, st, (uint32_t)pin));
            }
          }
        }
        if ((what & 0x10u) != 0u) wr_le32(gpadc_out + 0x18u, 0u);
        if ((what & 0x20u) != 0u) wr_le32(gpadc_out + 0x1Cu, 0u);
        wr_le32(w0, 0u);
        out_args[0].data = w0; out_args[0].len = 4u;
        out_args[1].data = gpadc_out; out_args[1].len = 32u;
        out_argc = 2u;
      } else {
        wr_le32(w0, (uint32_t)MTK_MD_FS_PARAM_ERROR);
        out_args[0].data = w0; out_args[0].len = 4u;
        out_argc = 1u;
      }
      break;
    }

    case MTK_GEN97MD_RPC_OP_GET_TDD_EINT_NUM:
      /* Stock ccci_md_all.ko:rpc_msg_handler (0x1c980): return -5 */
      wr_le32(w0, (uint32_t)-5);
      wr_le32(w1, (uint32_t)-5);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_QUERY_AP_PROPERTY: {
      /* Stock MT6789/vendor_a/bin/ccci_rpcd (0x7804..0x7890):
       * out_argc=2: out_args[0]=ret_len(4B, 0=empty), out_args[1]=NUL-terminated value string */
      static const uint8_t kEmptyProp[1] = { 0u };
      wr_le32(w0, 0u);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = kEmptyProp; out_args[1].len = 1u;
      out_argc = 2u;
      break;
    }

    case MTK_GEN97MD_RPC_OP_GET_EMI_CLK_TYPE:
    case MTK_GEN97MD_RPC_OP_SAR_TABLE_IDX:
    case MTK_GEN97MD_RPC_OP_QUERY_CARD_TYPE:
    case MTK_GEN97MD_RPC_OP_MDCAP_AAC_CTL:
      wr_le32(w0, 0u);
      wr_le32(w1, 0u);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_DSP_EMI_MPU:
      wr_le32(w0, 0u);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_argc = 1u;
      break;

    case MTK_GEN97MD_RPC_OP_DTSI_QUERY:
      /* Stock ccci_md_all.ko:rpc_msg_handler (0x1d8ec): return -2 when optional DTSI prop not present */
      wr_le32(w0, (uint32_t)MTK_MD_FS_PARAM_ERROR);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_argc = 1u;
      break;

    case MTK_GEN97MD_RPC_OP_AMMS_DRDI_CTRL: {
      /* Exact MT6789/vendor_a/bin/ccci_rpcd (0x61bc ccci_rpc_amms_drdi_ctl / 0x7b88):
       * Always replies out_argc=2: out_args[0] = ret(4B), out_args[1] = resp(8B). */
      uint32_t i;
      int32_t rc = 0;
      for (i = 0u; i < sizeof(amms_resp); ++i) amms_resp[i] = 0u;
      if (argc >= 1u && in_args[0].len >= 8u) {
        const uint8_t *inb = in_args[0].data;
        uint8_t cmd = inb[0];
        amms_resp[1] = inb[1]; /* seq */
        if (cmd == 1u) {
          /* AMMS_CMD_INIT: echo version=3 at +4, status=0 at +0, fail=0 at +5/+6 */
          st->amms_copy_num = (inb[5] <= 15u) ? (uint32_t)inb[5] : 15u;
          amms_resp[0] = 0u;
          amms_resp[4] = 3u;
        } else if (cmd == 2u) {
          /* AMMS_CMD_DRDI_COPY: copy slices {src_off, dst_off, len} from md1drdi into SMEM[41] */
          uint32_t cnt = (st->amms_copy_num > 0u && st->amms_copy_num <= 15u) ? st->amms_copy_num : 15u;
          for (i = 0u; i < cnt; ++i) {
            uint32_t off = 8u + i * 12u;
            uint32_t src_off, dst_off, len;
            if (off + 12u > in_args[0].len) break;
            src_off = rd_le32(inb + off + 0u);
            dst_off = rd_le32(inb + off + 4u);
            len     = rd_le32(inb + off + 8u);
            if (len > 0u && ops && ops->amms_drdi_copy) {
              if (!ops->amms_drdi_copy(ops->ctx, src_off, dst_off, len)) {
                amms_resp[0] = 0xFFu;
                rc = -1;
                break;
              }
            }
          }
          if (rc == 0) amms_resp[4] = (inb[4] == 1u) ? 0u : 0xFFu;
        } else {
          amms_resp[0] = 0xFFu;
          amms_resp[4] = 3u;
          amms_resp[6] = 0xFFu;
          rc = -1;
        }
      } else {
        amms_resp[0] = 0xFFu;
        rc = -1;
      }
      wr_le32(w0, (uint32_t)rc);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = amms_resp; out_args[1].len = 8u;
      out_argc = 2u;
      break;
    }

    case MTK_GEN97MD_RPC_OP_GET_RF_CLK_BUF:
      /* MT6789 clkbuf is managed by PMIC MT6366 (port_rpc.c:839 is_clk_buf_from_pmic) */
      m_zero(clkbuf, sizeof(clkbuf));
      clkbuf[0] = 4u; /* CLKBuf_Count = 4 */
      wr_le32(w0, 0u);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = clkbuf; out_args[1].len = 18u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_LHIF_MAPPING:
      wr_le32(w0, 0u);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w0; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    case MTK_GEN97MD_RPC_OP_TRNG: {
      uint32_t rnd = 0x53414E49u ^ (st->rpc_rx_count * 2654435761u);
      if (ops && ops->smc_call) {
        MTK_GEN97MD_SMC_RES sres;
        m_zero(&sres, sizeof(sres));
        if (ops->smc_call(ops->ctx, MTK_GEN97MD_MTK_SIP_KERNEL_GET_RND, 0x74726E67u, 0u, 0u, &sres)) {
          rnd = (uint32_t)sres.a0;
        }
      }
      wr_le32(w0, 0u);
      wr_le32(w1, rnd);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;
    }

    case MTK_GEN97MD_RPC_OP_IT:
      wr_le32(w0, 1u);
      wr_le32(w1, 0xA5A5u);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_args[1].data = w1; out_args[1].len = 4u;
      out_argc = 2u;
      break;

    default:
      st->last_rpc_unhandled = op_id;
      wr_le32(w0, (uint32_t)MTK_MD_FS_NO_OP);
      out_args[0].data = w0; out_args[0].len = 4u;
      out_argc = 1u;
      break;
  }

  hdr.channel = MTK_CCCI_CH_RPC_TX;
  if (!MtkCcciLvBuild(&hdr, op_id | MTK_GEN97MD_RPC_API_RESP_ID, out_args, out_argc,
                      resp_pkt, resp_cap, out_resp_len)) {
    return 0;
  }
  st->rpc_tx_count++;
  return 1;
}

/* ==================== 7. 3GPP AT / SIM Parser ==================== */

static const char *skip_ws(const char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
  return s;
}

static uint32_t parse_u32_adv(const char **pp) {
  uint32_t v = 0u;
  const char *p = skip_ws(*pp);
  while (*p >= '0' && *p <= '9') {
    v = v * 10u + (uint32_t)(*p - '0');
    ++p;
  }
  *pp = p;
  return v;
}

static int32_t parse_i32_adv(const char **pp) {
  const char *p = skip_ws(*pp);
  int neg = 0;
  int32_t v = 0;
  if (*p == '-') { neg = 1; ++p; }
  else if (*p == '+') { ++p; }
  while (*p >= '0' && *p <= '9') {
    v = v * 10 + (int32_t)(*p - '0');
    ++p;
  }
  *pp = p;
  return neg ? -v : v;
}

static uint32_t rsrp_dbm_to_mbim_rssi(int32_t rsrp_dbm) {
  /* Map 4G LTE RSRP (-128..-65 dBm) to MBIM 0..31 signal scale */
  if (rsrp_dbm <= -135 || rsrp_dbm >= 0) return 99u;
  if (rsrp_dbm <= -125) return 1u;
  if (rsrp_dbm >= -65)  return 31u;
  return (uint32_t)(1 + ((rsrp_dbm + 125) * 30) / 60);
}

static int parse_quoted_str(const char **pp, char *out, size_t cap) {
  const char *p = *pp;
  size_t i = 0;
  while (*p && *p != '"') ++p;
  if (*p != '"') return 0;
  ++p;
  while (*p && *p != '"') {
    if (i + 1 < cap) out[i++] = *p;
    ++p;
  }
  out[i] = 0;
  if (*p == '"') ++p;
  *pp = p;
  return 1;
}

static int is_all_digits(const char *s, size_t min_len, size_t max_len) {
  size_t n = 0;
  while (s[n] && s[n] != '\r' && s[n] != '\n') {
    if (s[n] < '0' || s[n] > '9') return 0;
    ++n;
  }
  return (n >= min_len && n <= max_len) ? 1 : 0;
}

static int hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  return -1;
}

static void maybe_promote_sim_ready(MTK_GEN97MD_STATE *st) {
  if (st->sim.provider_id[0] == 0 && is_all_digits(st->sim.imsi, 5u, 15u)) {
    size_t k;
    for (k = 0u; k < 5u; ++k) st->sim.provider_id[k] = st->sim.imsi[k];
    st->sim.provider_id[5] = 0;
  }
  if (st->sim.cpin_ready && st->sim.imsi[0] != 0 && st->sim.iccid[0] != 0) {
    st->sim.ready_state = MTK_MBIM_READY_INITIALIZED;
  }
}

static void set_act_data_class(MTK_GEN97MD_STATE *st, uint32_t act) {
  /* Support both 3GPP TS 27.007 AcT (0..7) and MTK +EGREG/+ECSQ eAct bitmasks (0x1000/0x2000=LTE) */
  if (act == 0x1000u || act == 0x2000u) {
    st->sim.data_class = MTK_MBIM_DATA_CLASS_LTE;
    return;
  }
  if (act >= 0x0008u && act <= 0x00FFu) {
    st->sim.data_class = MTK_MBIM_DATA_CLASS_HSDPA | MTK_MBIM_DATA_CLASS_HSUPA;
    return;
  }
  switch (act) {
    case 0u: st->sim.data_class = MTK_MBIM_DATA_CLASS_GPRS; break;
    case 2u: st->sim.data_class = MTK_MBIM_DATA_CLASS_UMTS; break;
    case 3u: st->sim.data_class = MTK_MBIM_DATA_CLASS_EDGE; break;
    case 4u: st->sim.data_class = MTK_MBIM_DATA_CLASS_HSDPA; break;
    case 5u: st->sim.data_class = MTK_MBIM_DATA_CLASS_HSUPA; break;
    case 6u: st->sim.data_class = MTK_MBIM_DATA_CLASS_HSDPA | MTK_MBIM_DATA_CLASS_HSUPA; break;
    case 7u: st->sim.data_class = MTK_MBIM_DATA_CLASS_LTE; break;
    default: break;
  }
}

/* Parse standard dotted-decimal IPv4 ("a.b.c.d") into 4 octets; rejects 0.0.0.0. */
static int parse_ipv4_str(const char *s, uint8_t out[4]) {
  uint32_t oct[4];
  uint32_t i;
  const char *p = skip_ws(s);
  if (!p || !*p) return 0;
  for (i = 0u; i < 4u; ++i) {
    uint32_t val = 0u, digs = 0u;
    while (*p >= '0' && *p <= '9') {
      val = val * 10u + (uint32_t)(*p - '0');
      if (val > 255u) return 0;
      ++digs;
      ++p;
    }
    if (digs == 0u) return 0;
    oct[i] = val;
    if (i < 3u) {
      if (*p != '.') return 0;
      ++p;
    }
  }
  /* Reject trailing dots (e.g. 16-octet dotted-decimal IPv6) or digits */
  if (*p == '.' || (*p >= '0' && *p <= '9')) return 0;
  if (oct[0] == 0u && oct[1] == 0u && oct[2] == 0u && oct[3] == 0u) return 0;
  for (i = 0u; i < 4u; ++i) out[i] = (uint8_t)oct[i];
  return 1;
}

/* Parse IPv6 in 3GPP 16-octet dotted decimal ("36.2.86.128...") or 16-byte hex ("FE:80:00:..."). */
static int parse_ipv6_str(const char *s, uint8_t out[16]) {
  const char *p = skip_ws(s);
  uint32_t i;
  if (!p || !*p) return 0;

  /* Format A: 16 dotted decimal octets (3GPP TS 27.007 +CGPADDR/+CGCONTRDP) */
  {
    const char *q = p;
    uint8_t tmp[16];
    int ok = 1;
    for (i = 0u; i < 16u; ++i) {
      uint32_t val = 0u, digs = 0u;
      while (*q >= '0' && *q <= '9') {
        val = val * 10u + (uint32_t)(*q - '0');
        if (val > 255u) { ok = 0; break; }
        ++digs; ++q;
      }
      if (!ok || digs == 0u) { ok = 0; break; }
      tmp[i] = (uint8_t)val;
      if (i < 15u) {
        if (*q != '.') { ok = 0; break; }
        ++q;
      }
    }
    if (ok && *q != '.' && !(*q >= '0' && *q <= '9')) {
      m_copy(out, tmp, 16u);
      return 1;
    }
  }

  /* Format B: 16 colon-separated hex octets ("FE:80:00:...:01", MTK +EIF) */
  {
    const char *q = p;
    uint8_t tmp[16];
    int ok = 1;
    for (i = 0u; i < 16u; ++i) {
      int h1 = hex_nibble(q[0]);
      int h0 = (h1 >= 0) ? hex_nibble(q[1]) : -1;
      if (h1 < 0 || h0 < 0) { ok = 0; break; }
      tmp[i] = (uint8_t)((h1 << 4) | h0);
      q += 2;
      if (i < 15u) {
        if (*q != ':') { ok = 0; break; }
        ++q;
      }
    }
    if (ok) {
      m_copy(out, tmp, 16u);
      return 1;
    }
  }
  return 0;
}

static int is_global_ipv6(const uint8_t a[16]) {
  uint32_t i, nz = 0u;
  for (i = 0u; i < 16u; ++i) nz |= a[i];
  if (nz == 0u) return 0;
  /* Reject link-local fe80::/10, multicast ff00::/8, loopback/interface-id-only ::/64 */
  if (a[0] == 0xFEu && (a[1] & 0xC0u) == 0x80u) return 0;
  if (a[0] == 0xFFu) return 0;
  for (i = 0u, nz = 0u; i < 8u; ++i) nz |= a[i];
  if (nz == 0u) return 0;
  return 1;
}

/* Parse a single comma-delimited token (either quoted "..." or bare unquoted up to ','). */
static int parse_csv_field(const char **pp, char *out, size_t cap) {
  const char *p = skip_ws(*pp);
  size_t k = 0u;
  if (cap > 0u) out[0] = 0;
  if (*p == 0 || *p == '\r' || *p == '\n') { *pp = p; return 0; }
  if (*p == '"') {
    ++p;
    while (*p && *p != '"' && *p != '\r' && *p != '\n') {
      if (k + 1u < cap) out[k++] = *p;
      ++p;
    }
    if (cap > 0u) out[k] = 0;
    if (*p == '"') ++p;
    p = skip_ws(p);
    if (*p == ',') ++p;
    *pp = p;
    return 1;
  }
  while (*p && *p != ',' && *p != '\r' && *p != '\n') {
    if (k + 1u < cap) out[k++] = *p;
    ++p;
  }
  /* Trim trailing spaces */
  while (k > 0u && (out[k - 1u] == ' ' || out[k - 1u] == '\t')) --k;
  if (cap > 0u) out[k] = 0;
  if (*p == ',') ++p;
  *pp = p;
  return 1;
}

int MtkGen97ModemParseAtLine(MTK_GEN97MD_STATE *st, const char *line) {
  const char *p;
  if (!st || !line) return 0;
  p = skip_ws(line);
  if (*p == 0) return 0;
  st->at_rx_count++;

  if (m_starts_with(p, "+CPIN:")) {
    p = skip_ws(p + 6);
    if (m_starts_with(p, "READY")) {
      st->sim.cpin_ready = 1u;
      st->sim.pin_type = 0u;
      st->sim.pin_state = 0u;
      if (st->sim.active_slot == 0u) st->sim.sim1_tray_present = 1u;
      else                           st->sim.sim2_tray_present = 1u;
      if (st->sim.ready_state == MTK_MBIM_READY_SIM_NOT_INSERTED) {
        st->sim.ready_state = MTK_MBIM_READY_NOT_INITIALIZED;
      }
      maybe_promote_sim_ready(st);
    } else if (m_starts_with(p, "SIM PIN")) {
      st->sim.cpin_ready = 0u;
      st->sim.ready_state = MTK_MBIM_READY_DEVICE_LOCKED;
      st->sim.pin_type = 2u; /* PIN1 */
      st->sim.pin_state = 1u;
      if (st->sim.active_slot == 0u) st->sim.sim1_tray_present = 1u;
      else                           st->sim.sim2_tray_present = 1u;
    } else if (m_starts_with(p, "SIM PUK")) {
      st->sim.cpin_ready = 0u;
      st->sim.ready_state = MTK_MBIM_READY_DEVICE_LOCKED;
      st->sim.pin_type = 4u; /* PUK1 */
      st->sim.pin_state = 1u;
      if (st->sim.active_slot == 0u) st->sim.sim1_tray_present = 1u;
      else                           st->sim.sim2_tray_present = 1u;
    } else if (m_starts_with(p, "NOT INSERTED")) {
      st->sim.cpin_ready = 0u;
      st->sim.ready_state = MTK_MBIM_READY_SIM_NOT_INSERTED;
      if (st->sim.active_slot == 0u) st->sim.sim1_tray_present = 0u;
      else                           st->sim.sim2_tray_present = 0u;
      st->sim.imsi[0] = 0;
      st->sim.iccid[0] = 0;
    }
    return 1;
  }

  if (m_starts_with(p, "+ICCID:") || m_starts_with(p, "+CCID:")) {
    size_t k = 0;
    p = skip_ws(p + (m_starts_with(p, "+ICCID:") ? 7 : 6));
    if (*p == '"') ++p;
    while (*p && *p != '"' && *p != '\r' && *p != '\n' && k + 1 < sizeof(st->sim.iccid)) {
      if ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'F') || (*p >= 'a' && *p <= 'f')) {
        st->sim.iccid[k++] = *p;
      }
      ++p;
    }
    st->sim.iccid[k] = 0;
    maybe_promote_sim_ready(st);
    return 1;
  }

  if (m_starts_with(p, "+CIMI:")) {
    size_t k = 0;
    p = skip_ws(p + 6);
    while (*p >= '0' && *p <= '9' && k + 1 < sizeof(st->sim.imsi)) {
      st->sim.imsi[k++] = *p++;
    }
    st->sim.imsi[k] = 0;
    maybe_promote_sim_ready(st);
    return 1;
  }

  if (m_starts_with(p, "+ESIMMAP:")) {
    /* MTK Gen97 SIM slot mapping: +ESIMMAP: 1 (SIM1 -> slot 0), +ESIMMAP: 2 (SIM2 -> slot 1) */
    uint32_t m;
    p += 9;
    m = parse_u32_adv(&p);
    if (m == 1u) st->sim.active_slot = 0u;
    else if (m == 2u) st->sim.active_slot = 1u;
    return 1;
  }

  if (m_starts_with(p, "+ESIMIND:")) {
    /* MTK USIM URC: +ESIMIND: 3,<slot>,"<hex_EF_SPN>","<imsi>",... */
    uint32_t kind;
    p += 9;
    kind = parse_u32_adv(&p);
    if (kind == 3u && *p == ',') {
      char spnHex[64], imsiStr[24];
      ++p;
      (void)parse_u32_adv(&p); /* app/slot */
      spnHex[0] = 0;
      imsiStr[0] = 0;
      if (*p == ',') { ++p; (void)parse_quoted_str(&p, spnHex, sizeof(spnHex)); }
      if (*p == ',') { ++p; (void)parse_quoted_str(&p, imsiStr, sizeof(imsiStr)); }
      if (spnHex[0] != 0 && spnHex[1] != 0) {
        /* EF_SPN: byte 0 = display condition, bytes 1..16 = GSM/ASCII SPN padded with 0xFF */
        size_t hi = 2u, outi = 0u;
        char decoded[32];
        while (spnHex[hi] && spnHex[hi + 1u] && outi + 1u < sizeof(decoded)) {
          int h1 = hex_nibble(spnHex[hi]);
          int h0 = hex_nibble(spnHex[hi + 1u]);
          if (h1 < 0 || h0 < 0) break;
          uint8_t ch = (uint8_t)((h1 << 4) | h0);
          if (ch == 0xFFu || ch == 0x00u) break;
          if (ch >= 0x20u && ch <= 0x7Eu) decoded[outi++] = (char)ch;
          hi += 2u;
        }
        decoded[outi] = 0;
        if (outi > 0u) {
          m_strcopy(st->sim.provider_name, sizeof(st->sim.provider_name), decoded);
        }
      }
      if (is_all_digits(imsiStr, 14u, 15u)) {
        m_strcopy(st->sim.imsi, sizeof(st->sim.imsi), imsiStr);
        maybe_promote_sim_ready(st);
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+ESIMAPP:")) {
    /* MTK USIM URC: +ESIMAPP: <app>,<slot>,"<mcc>","<mnc>" */
    char mcc[8], mnc[8];
    p += 9;
    (void)parse_u32_adv(&p);
    if (*p == ',') { ++p; (void)parse_u32_adv(&p); }
    mcc[0] = 0; mnc[0] = 0;
    if (*p == ',') { ++p; (void)parse_quoted_str(&p, mcc, sizeof(mcc)); }
    if (*p == ',') { ++p; (void)parse_quoted_str(&p, mnc, sizeof(mnc)); }
    if (mcc[0] != 0 && mnc[0] != 0) {
      size_t k = 0u, j = 0u;
      while (mcc[j] && k + 1u < sizeof(st->sim.provider_id)) st->sim.provider_id[k++] = mcc[j++];
      j = 0u;
      while (mnc[j] && k + 1u < sizeof(st->sim.provider_id)) st->sim.provider_id[k++] = mnc[j++];
      st->sim.provider_id[k] = 0;
    }
    return 1;
  }

  if (m_starts_with(p, "+CGSN:") || m_starts_with(p, "+EGMR:")) {
    char tmp[20];
    size_t k = 0;
    p = skip_ws(p + 6);
    if (*p == '"') ++p;
    while (*p >= '0' && *p <= '9' && k + 1 < sizeof(tmp)) {
      tmp[k++] = *p++;
    }
    tmp[k] = 0;
    /* Only accept a valid 14..16 digit IMEI when not already latched (preserves SIM1 IMEI
     * if a diagnostic tool manually queries SIM2 via AT+EGMR=0,10). */
    if (k >= 14u && st->sim.imei[0] == 0) {
      m_strcopy(st->sim.imei, sizeof(st->sim.imei), tmp);
    }
    return 1;
  }

  if (m_starts_with(p, "+CME ERROR:")) {
    const char *q;
    p = skip_ws(p + 11);
    q = p;
    st->sim.pdn_at_err = 1u;
    if (*q >= '0' && *q <= '9') {
      st->sim.pdn_last_cme_err = parse_u32_adv(&q);
    }
    if (m_starts_with(p, "SIM not inserted") ||
        (m_starts_with(p, "10") && !(p[2] >= '0' && p[2] <= '9'))) {
      st->sim.ready_state = MTK_MBIM_READY_SIM_NOT_INSERTED;
      if (st->sim.active_slot == 0u) st->sim.sim1_tray_present = 0u;
      else                           st->sim.sim2_tray_present = 0u;
    } else if (m_starts_with(p, "SIM PIN required") ||
               (m_starts_with(p, "11") && !(p[2] >= '0' && p[2] <= '9'))) {
      st->sim.ready_state = MTK_MBIM_READY_DEVICE_LOCKED;
      st->sim.pin_type = 2u;
      st->sim.pin_state = 1u;
      if (st->sim.active_slot == 0u) st->sim.sim1_tray_present = 1u;
      else                           st->sim.sim2_tray_present = 1u;
    }
    return 1;
  }

  if (m_streq(p, "OK")) {
    st->sim.pdn_at_ok = 1u;
    return 1;
  }

  if (m_streq(p, "ERROR")) {
    st->sim.pdn_at_err = 1u;
    return 1;
  }

  if (m_starts_with(p, "+CGATT:")) {
    uint32_t att;
    p += 7;
    att = parse_u32_adv(&p);
    st->sim.packet_state = (att == 1u) ? 2u : 4u;
    return 1;
  }

  if (m_starts_with(p, "+EIF:")) {
    /* MTK Gen97 URC: +EIF: <transIntfId>, <action>, <addrType>, <ipv4>, <ipv6>, <mtu>
     * Example: +EIF: 100, ifup, 3, 10.x.x.x, FE:80:00:...:01, 0 */
    char f_id[16], f_act[24], f_type[16], f_ip4[32], f_ip6[64], f_mtu[16];
    const char *q = p + 5;
    f_id[0] = f_act[0] = f_type[0] = f_ip4[0] = f_ip6[0] = f_mtu[0] = 0;
    (void)parse_csv_field(&q, f_id, sizeof(f_id));
    (void)parse_csv_field(&q, f_act, sizeof(f_act));
    (void)parse_csv_field(&q, f_type, sizeof(f_type));
    (void)parse_csv_field(&q, f_ip4, sizeof(f_ip4));
    (void)parse_csv_field(&q, f_ip6, sizeof(f_ip6));
    (void)parse_csv_field(&q, f_mtu, sizeof(f_mtu));
    if (m_streq(f_act, "ifup") || m_streq(f_act, "ipadd") || m_streq(f_act, "ipchg")) {
      const char *tp = f_id;
      uint32_t tid = parse_u32_adv(&tp);
      uint32_t atype;
      uint8_t v4[4], v6[16];
      tp = f_type;
      atype = parse_u32_adv(&tp);
      if (tid > 0u) {
        /* Exact MTK RIL contract (getInterfaceId): netif_id = transIntfId % 100
         * (e.g. +EIF: 100 -> 0, +EIF: 401 -> 1). */
        st->sim.pdn_trans_intf_id = tid;
        st->sim.pdn_netif_id = tid % 100u;
      }
      if (atype >= 1u && atype <= 3u) st->sim.pdn_addr_type = atype;
      st->sim.pdn_eif_up = 1u;
      if (parse_ipv4_str(f_ip4, v4)) {
        m_copy(st->sim.pdn_ipv4, v4, 4u);
        st->sim.pdn_ipv4_valid = 1u;
      }
      if (parse_ipv6_str(f_ip6, v6) && is_global_ipv6(v6)) {
        m_copy(st->sim.pdn_ipv6, v6, 16u);
        st->sim.pdn_ipv6_valid = 1u;
      }
      tp = f_mtu;
      {
        uint32_t mtu = parse_u32_adv(&tp);
        if (mtu >= 1280u && mtu <= 1500u) st->sim.pdn_mtu = mtu;
      }
    } else if (m_streq(f_act, "ifdown")) {
      st->sim.pdn_eif_up = 0u;
    }
    return 1;
  }

  if (m_starts_with(p, "+CGPADDR:")) {
    /* 3GPP TS 27.007: +CGPADDR: <cid>,"<pdp_addr_1>"[,"<pdp_addr_2>"] */
    char f_cid[16], f_a1[64], f_a2[64];
    const char *q = p + 9;
    const char *tp;
    uint32_t cid;
    uint8_t v4[4], v6[16];
    f_cid[0] = f_a1[0] = f_a2[0] = 0;
    (void)parse_csv_field(&q, f_cid, sizeof(f_cid));
    (void)parse_csv_field(&q, f_a1, sizeof(f_a1));
    (void)parse_csv_field(&q, f_a2, sizeof(f_a2));
    tp = f_cid;
    cid = parse_u32_adv(&tp);
    if (cid == st->sim.pdn_cid || st->sim.pdn_cid == 0u) {
      if (parse_ipv4_str(f_a1, v4)) {
        m_copy(st->sim.pdn_ipv4, v4, 4u);
        st->sim.pdn_ipv4_valid = 1u;
      } else if (parse_ipv6_str(f_a1, v6) && is_global_ipv6(v6)) {
        m_copy(st->sim.pdn_ipv6, v6, 16u);
        st->sim.pdn_ipv6_valid = 1u;
      }
      if (parse_ipv4_str(f_a2, v4)) {
        m_copy(st->sim.pdn_ipv4, v4, 4u);
        st->sim.pdn_ipv4_valid = 1u;
      } else if (parse_ipv6_str(f_a2, v6) && is_global_ipv6(v6)) {
        m_copy(st->sim.pdn_ipv6, v6, 16u);
        st->sim.pdn_ipv6_valid = 1u;
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+CGCONTRDP:")) {
    /* 3GPP TS 27.007: +CGCONTRDP: <cid>,<bearer_id>,"<apn>","<local_addr>","<gw>","<dns1>","<dns2>",...
     * Note: MT6789 Gen97 emits separate lines for IPv4 and IPv6 DNS. */
    char f[12][64];
    const char *q = p + 11;
    const char *tp;
    uint32_t i, cid;
    uint8_t v4[4], v6[16];
    for (i = 0u; i < 12u; ++i) {
      f[i][0] = 0;
      if (!parse_csv_field(&q, f[i], sizeof(f[i]))) break;
    }
    tp = f[0];
    cid = parse_u32_adv(&tp);
    if (cid == st->sim.pdn_cid || st->sim.pdn_cid == 0u) {
      if (parse_ipv4_str(f[3], v4)) {
        m_copy(st->sim.pdn_ipv4, v4, 4u);
        st->sim.pdn_ipv4_valid = 1u;
      }
      if (parse_ipv4_str(f[5], v4)) {
        m_copy(st->sim.pdn_ipv4_dns[0], v4, 4u);
        if (st->sim.pdn_ipv4_dns_cnt < 1u) st->sim.pdn_ipv4_dns_cnt = 1u;
      } else if (parse_ipv6_str(f[5], v6) && is_global_ipv6(v6)) {
        m_copy(st->sim.pdn_ipv6_dns[0], v6, 16u);
        if (st->sim.pdn_ipv6_dns_cnt < 1u) st->sim.pdn_ipv6_dns_cnt = 1u;
      }
      if (parse_ipv4_str(f[6], v4)) {
        m_copy(st->sim.pdn_ipv4_dns[1], v4, 4u);
        st->sim.pdn_ipv4_dns_cnt = 2u;
      } else if (parse_ipv6_str(f[6], v6) && is_global_ipv6(v6)) {
        m_copy(st->sim.pdn_ipv6_dns[1], v6, 16u);
        st->sim.pdn_ipv6_dns_cnt = 2u;
      }
      /* Optional IPv4 MTU at field index 11 (3GPP TS 27.007) */
      if (f[11][0] != 0) {
        uint32_t mtu;
        tp = f[11];
        mtu = parse_u32_adv(&tp);
        if (mtu >= 1280u && mtu <= 1500u) st->sim.pdn_mtu = mtu;
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+EPDN:")) {
    /* MTK +EPDN: <cid>, "addr", <addrType>, "<ipv4>", "<ipv6>" or "act"/"deact" */
    char f_cid[16], f_act[24], f_t[16], f_ip4[32], f_ip6[64];
    const char *q = p + 6;
    uint8_t v4[4], v6[16];
    f_cid[0] = f_act[0] = f_t[0] = f_ip4[0] = f_ip6[0] = 0;
    (void)parse_csv_field(&q, f_cid, sizeof(f_cid));
    (void)parse_csv_field(&q, f_act, sizeof(f_act));
    (void)parse_csv_field(&q, f_t, sizeof(f_t));
    (void)parse_csv_field(&q, f_ip4, sizeof(f_ip4));
    (void)parse_csv_field(&q, f_ip6, sizeof(f_ip6));
    if (m_streq(f_act, "addr")) {
      if (parse_ipv4_str(f_ip4, v4)) {
        m_copy(st->sim.pdn_ipv4, v4, 4u);
        st->sim.pdn_ipv4_valid = 1u;
      }
      if (parse_ipv6_str(f_ip6, v6) && is_global_ipv6(v6)) {
        m_copy(st->sim.pdn_ipv6, v6, 16u);
        st->sim.pdn_ipv6_valid = 1u;
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+CESQ:")) {
    /* 3GPP TS 27.007: +CESQ: <rxlev>,<ber>,<rscp>,<ecno>,<rsrq>,<rsrp>
     * LTE RSRP: 0..97 => -140 + rsrp dBm, 255 = unknown. */
    uint32_t rxlev, ber, rscp, ecno, rsrq, rsrp;
    p += 6;
    rxlev = parse_u32_adv(&p);
    ber   = (*p == ',') ? (++p, parse_u32_adv(&p)) : 99u;
    rscp  = (*p == ',') ? (++p, parse_u32_adv(&p)) : 255u;
    ecno  = (*p == ',') ? (++p, parse_u32_adv(&p)) : 255u;
    rsrq  = (*p == ',') ? (++p, parse_u32_adv(&p)) : 255u;
    rsrp  = (*p == ',') ? (++p, parse_u32_adv(&p)) : 255u;
    (void)ecno; (void)rsrq;
    if (rsrp <= 97u) {
      st->sim.rssi = rsrp_dbm_to_mbim_rssi(-140 + (int32_t)rsrp);
      st->sim.error_rate = 99u;
    } else if (rscp <= 96u) {
      st->sim.rssi = rsrp_dbm_to_mbim_rssi(-120 + (int32_t)rscp);
      st->sim.error_rate = 99u;
    } else if (rxlev <= 63u) {
      uint32_t r = rxlev / 2u;
      st->sim.rssi = (r <= 31u) ? r : 31u;
      st->sim.error_rate = (ber <= 7u || ber == 99u) ? ber : 99u;
    }
    return 1;
  }

  if (m_starts_with(p, "+ECSQ:")) {
    /* Exact AOSP MTK RIL (RmcNetworkHandler::getMdSignalStrengthByAT / updateSignalStrength):
     *   +ECSQ: <sig1>,<sig2>,<rssi_qdbm>,<rscp_qdbm>,<ecn0_qdbm>,<rsrq_qdbm>,<rsrp_qdbm>,<act>[,...]
     *   For LTE (act=0x1000/0x2000): sig1=RSRQ(0..34), sig2=RSRP(0..97), rsrp_qdbm=RSRP*4 dBm.
     *   For UMTS (act=0x0004..0x00FF): rscp_qdbm=RSCP*4 dBm.
     *   For GSM (act=1..3): sig1=rxlev, sig2=ber, rssi_qdbm=RSSI*4 dBm. */
    int32_t f[8];
    uint32_t nf = 0u, act = 0u, rssi = 99u, ber = 99u;
    p += 6;
    for (nf = 0u; nf < 8u; ++nf) {
      f[nf] = 0;
      if (nf > 0u) {
        if (*p != ',') break;
        ++p;
      }
      f[nf] = parse_i32_adv(&p);
    }
    if (nf >= 8u && f[7] > 0) {
      act = (uint32_t)f[7];
      if (act == 0x1000u || act == 0x2000u) {
        /* 4G LTE: prefer exact qdBm RSRP (f[6]/4), fallback to 3GPP RSRP index f[1] (0..97) */
        if (f[6] < -160 && f[6] > -560) {
          rssi = rsrp_dbm_to_mbim_rssi(f[6] / 4);
        } else if (f[1] >= 0 && f[1] <= 97) {
          rssi = rsrp_dbm_to_mbim_rssi(-140 + f[1]);
        }
        ber = 99u;
      } else if (act >= 0x0004u && act <= 0x00FFu) {
        /* 3G UMTS: RSCP qdBm */
        if (f[3] < -100 && f[3] > -520) {
          rssi = rsrp_dbm_to_mbim_rssi(f[3] / 4);
        }
        ber = 99u;
      } else if (act >= 1u && act <= 3u) {
        /* 2G GSM: RSSI qdBm -> TS 27.007 (dbm + 113) / 2 */
        if (f[2] < -160 && f[2] > -480) {
          int32_t v = ((f[2] / 4) + 113) / 2;
          if (v < 0) v = 0;
          if (v > 31) v = 31;
          rssi = (uint32_t)v;
        } else if (f[0] >= 0 && f[0] <= 63) {
          uint32_t r = (uint32_t)f[0] / 2u;
          rssi = (r <= 31u) ? r : 31u;
        }
        ber = (f[1] >= 0 && f[1] <= 7) ? (uint32_t)f[1] : 99u;
      }
      if (rssi <= 31u) {
        st->sim.rssi = rssi;
        st->sim.error_rate = ber;
      }
    } else if (nf >= 1u && f[0] >= 0 && (f[0] <= 31 || f[0] == 99)) {
      if (!(f[0] == 99 && st->sim.eps_registered && st->sim.rssi <= 31u)) {
        st->sim.rssi = (uint32_t)f[0];
        st->sim.error_rate = (nf >= 2u && f[1] >= 0 && f[1] <= 7) ? (uint32_t)f[1] : 99u;
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+CSQ:")) {
    uint32_t rssi, ber;
    p += 5;
    rssi = parse_u32_adv(&p);
    if (*p == ',') { ++p; ber = parse_u32_adv(&p); } else ber = 99u;
    /* Do not let legacy CS +CSQ: 99,99 clobber live LTE RSRP while EPS-registered */
    if (rssi == 99u && st->sim.eps_registered && st->sim.rssi <= 31u) {
      return 1;
    }
    st->sim.rssi = (rssi <= 31u || rssi == 99u) ? rssi : 99u;
    st->sim.error_rate = (ber <= 7u || ber == 99u) ? ber : 99u;
    return 1;
  }

  if (m_starts_with(p, "+COPS:")) {
    /* Format: +COPS: <mode>[,<format>,"<oper>"[,<AcT>]] */
    uint32_t mode, fmt = 0u, act = 0u;
    char oper[32];
    oper[0] = 0;
    p += 6;
    mode = parse_u32_adv(&p);
    (void)mode;
    if (*p == ',') {
      ++p;
      fmt = parse_u32_adv(&p);
      if (*p == ',') {
        ++p;
        if (parse_quoted_str(&p, oper, sizeof(oper))) {
          if (fmt == 2u) {
            m_strcopy(st->sim.provider_id, sizeof(st->sim.provider_id), oper);
          } else {
            m_strcopy(st->sim.provider_name, sizeof(st->sim.provider_name), oper);
          }
        }
        if (*p == ',') {
          ++p;
          act = parse_u32_adv(&p);
          set_act_data_class(st, act);
        }
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+CREG:") || m_starts_with(p, "+CEREG:") || m_starts_with(p, "+EGREG:")) {
    /* Handles both +CEREG/+CREG/+EGREG: <n>,<stat>[,<tac>,<ci>[,<AcT>]] and unsolicited <stat>[,...] */
    int is_cereg = m_starts_with(p, "+CEREG:");
    int is_egreg = m_starts_with(p, "+EGREG:");
    uint32_t v1, stat;
    p += (is_cereg || is_egreg) ? 7 : 6;
    v1 = parse_u32_adv(&p);
    if (*p == ',') {
      const char *after = skip_ws(p + 1);
      if (*after == '"') {
        /* Unsolicited: <stat>,"<tac>","<ci>",<AcT> */
        stat = v1;
      } else {
        /* Solicited: <n>,<stat>[,...] */
        ++p;
        stat = parse_u32_adv(&p);
      }
    } else {
      stat = v1;
    }
    if (*p == ',') {
      char dummy[16];
      ++p;
      if (parse_quoted_str(&p, dummy, sizeof(dummy)) && *p == ',') {
        ++p;
        if (parse_quoted_str(&p, dummy, sizeof(dummy)) && *p == ',') {
          ++p;
          set_act_data_class(st, parse_u32_adv(&p));
        }
      }
    }
    if (is_cereg || is_egreg) {
      st->sim.eps_registered = (stat == 1u || stat == 5u) ? 1u : 0u;
    } else if (st->sim.eps_registered && stat != 1u && stat != 5u) {
      /* On 4G-LTE-only operators, CS +CREG reports 0/3/4 while EPS +CEREG
       * is registered Home/Roaming; do not clobber LTE state. */
      return 1;
    }
    switch (stat) {
      case 0u: st->sim.reg_state = MTK_MBIM_REG_DEREGISTERED; break;
      case 1u: st->sim.reg_state = MTK_MBIM_REG_HOME; st->sim.packet_state = 2u; break;
      case 2u: st->sim.reg_state = MTK_MBIM_REG_SEARCHING; break;
      case 3u: st->sim.reg_state = MTK_MBIM_REG_DENIED; break;
      case 5u: st->sim.reg_state = MTK_MBIM_REG_ROAMING; st->sim.packet_state = 2u; break;
      default: st->sim.reg_state = MTK_MBIM_REG_UNKNOWN; break;
    }
    return 1;
  }

  if (m_starts_with(p, "+ESIMS:")) {
    /* MTK SIM hotplug URC: +ESIMS: <slot>,<status> (0=removed, 1=inserted) */
    uint32_t a, b;
    p += 7;
    a = parse_u32_adv(&p);
    if (*p == ',') { ++p; b = parse_u32_adv(&p); } else b = a;
    if (b == 0u) {
      st->sim.ready_state = MTK_MBIM_READY_SIM_NOT_INSERTED;
      st->sim.sim1_tray_present = 0u;
    } else if (b == 1u) {
      st->sim.sim1_tray_present = 1u;
      if (st->sim.ready_state == MTK_MBIM_READY_SIM_NOT_INSERTED) {
        st->sim.ready_state = MTK_MBIM_READY_NOT_INITIALIZED;
      }
    }
    return 1;
  }

  if (m_starts_with(p, "+EIND:")) {
    uint32_t mask;
    p += 6;
    mask = parse_u32_adv(&p);
    if ((mask & 64u) != 0u) {
      st->sim.nvram_ready = 1u;
    }
    if ((mask & 128u) != 0u) {
      st->sim.md_boot_ready = 1u;
    }
    return 1;
  }

  if (m_starts_with(p, "+CFUN:")) {
    uint32_t fun;
    p += 6;
    fun = parse_u32_adv(&p);
    if (fun == 1u) {
      st->sim.sw_radio_on = 1u;
      st->sim.cfun_zero_seen = 0u;
    } else if (fun == 0u) {
      st->sim.cfun_zero_seen = 1u;
    }
    return 1;
  }

  if (m_starts_with(p, "+EFUN:")) {
    uint32_t mask;
    p += 6;
    mask = parse_u32_adv(&p);
    st->sim.sw_radio_on = (mask != 0u) ? 1u : 0u;
    return 1;
  }

  /* Bare 15-digit IMSI line when IMSI is empty (do not confuse with IMEI) */
  if (st->sim.imsi[0] == 0 && is_all_digits(p, 14u, 15u)) {
    char tmp[20];
    size_t k = 0;
    while (*p >= '0' && *p <= '9' && k + 1 < sizeof(tmp)) tmp[k++] = *p++;
    tmp[k] = 0;
    if (!m_streq(tmp, st->sim.imei)) {
      m_strcopy(st->sim.imsi, sizeof(st->sim.imsi), tmp);
      maybe_promote_sim_ready(st);
    }
    return 1;
  }

  /* Bare 19-20 digit ICCID starting with "89" */
  if (st->sim.iccid[0] == 0 && p[0] == '8' && p[1] == '9' && is_all_digits(p, 18u, 20u)) {
    size_t k = 0;
    while (*p >= '0' && *p <= '9' && k + 1 < sizeof(st->sim.iccid)) st->sim.iccid[k++] = *p++;
    st->sim.iccid[k] = 0;
    maybe_promote_sim_ready(st);
    return 1;
  }

  return 0;
}

/* ==================== 8. MBIM 1.0 Control-Plane Codec ==================== */

/* Standard USB-IF UUID_BASIC_CONNECT: a289cc33-bcbb-8b4f-b6b0-133ec2aae6df */
static const uint8_t kUuidBasicConnect[16] = {
  0xA2, 0x89, 0xCC, 0x33, 0xBC, 0xBB, 0x8B, 0x4F,
  0xB6, 0xB0, 0x13, 0x3E, 0xC2, 0xAA, 0xE6, 0xDF
};

/* Microsoft UUID_MS_BASIC_CONNECT_EXTENSIONS: 3d01dcc5-fef5-4d05-0d3a-bef7058e9aaf */
static const uint8_t kUuidMsBasicConnectExt[16] = {
  0x3D, 0x01, 0xDC, 0xC5, 0xFE, 0xF5, 0x4D, 0x05,
  0x0D, 0x3A, 0xBE, 0xF7, 0x05, 0x8E, 0x9A, 0xAF
};

uint32_t MtkMbimGetSlotState(const MTK_GEN97MD_STATE *st, uint32_t slot_index) {
  uint8_t tray;
  if (!st || slot_index >= 2u) return MTK_MBIM_SLOT_UNKNOWN;
  tray = (slot_index == 0u) ? st->sim.sim1_tray_present : st->sim.sim2_tray_present;
  if (slot_index == (uint32_t)st->sim.active_slot) {
    if (st->sim.slot_switch_pending && !st->sim.slot_switch_done_sent) {
      return MTK_MBIM_SLOT_NOT_READY;
    }
    if (st->sim.ready_state == MTK_MBIM_READY_INITIALIZED ||
        st->sim.ready_state == MTK_MBIM_READY_DEVICE_LOCKED ||
        st->sim.cpin_ready) {
      return MTK_MBIM_SLOT_ACTIVE;
    }
    if (st->sim.ready_state == MTK_MBIM_READY_SIM_NOT_INSERTED || !tray) {
      return MTK_MBIM_SLOT_EMPTY;
    }
    return MTK_MBIM_SLOT_NOT_READY;
  }
  /* Inactive unmapped physical slot: report genuine tray presence via GPIO_RO */
  return tray ? MTK_MBIM_SLOT_OFF : MTK_MBIM_SLOT_OFF_EMPTY;
}

static uint32_t mbim_fill_slot_mappings_info(const MTK_GEN97MD_STATE *st, uint8_t *info, uint32_t info_cap) {
  if (!st || !info || info_cap < 16u) return 0u;
  /* MBIM_MS_DEVICE_SLOT_MAPPING_INFO (1 executor):
   *   [0..3]=MapCount(1), [4..7]=SlotMapList[0].Offset(12), [8..11]=Size(4), [12..15]=SlotIndex */
  wr_le32(info + 0u,  1u);
  wr_le32(info + 4u,  12u);
  wr_le32(info + 8u,  4u);
  wr_le32(info + 12u, (uint32_t)(st->sim.active_slot & 1u));
  return 16u;
}

static int uuid_eq(const uint8_t *a, const uint8_t *b) {
  uint32_t i;
  for (i = 0; i < 16u; ++i) {
    if (a[i] != b[i]) return 0;
  }
  return 1;
}

/* Encode ASCII string as UTF-16LE into MBIM DataBuffer, returning byte length. */
static uint32_t mbim_append_utf16(uint8_t *info_buf, uint32_t info_cap,
                                  uint32_t *cursor, const char *ascii,
                                  uint32_t *out_offset, uint32_t *out_bytes) {
  size_t len = m_strlen(ascii);
  uint32_t byte_len = (uint32_t)(len * 2u);
  uint32_t aligned = align4(byte_len);
  uint32_t off = *cursor;
  size_t i;

  if (len == 0u || off + aligned > info_cap) {
    *out_offset = 0u;
    *out_bytes  = 0u;
    return 0u;
  }
  for (i = 0; i < len; ++i) {
    info_buf[off + i * 2u]      = (uint8_t)ascii[i];
    info_buf[off + i * 2u + 1u] = 0u;
  }
  for (i = byte_len; i < aligned; ++i) info_buf[off + i] = 0u;
  *out_offset = off;
  *out_bytes  = byte_len;
  *cursor     = off + aligned;
  return byte_len;
}

/* Decode sanitized ASCII from a UTF-16LE string inside MBIM InformationBuffer. */
static void mbim_extract_utf16_ascii(const uint8_t *buf, uint32_t buf_len,
                                     uint32_t off, uint32_t byte_len,
                                     char *out, size_t out_cap) {
  uint32_t i, chars;
  size_t k = 0u;
  if (!out || out_cap == 0u) return;
  out[0] = 0;
  if (!buf || byte_len < 2u || off >= buf_len || byte_len > buf_len - off) return;
  chars = byte_len / 2u;
  for (i = 0u; i < chars && k + 1u < out_cap; ++i) {
    uint16_t wc = (uint16_t)buf[off + i * 2u] | ((uint16_t)buf[off + i * 2u + 1u] << 8);
    if (wc == 0u) break;
    /* Strip quotes and control chars so AT command formatting can never be injected */
    if (wc >= 0x20u && wc <= 0x7Eu && wc != '"' && wc != '\r' && wc != '\n') {
      out[k++] = (char)wc;
    }
  }
  out[k] = 0;
}

/* Fill UplinkSpeed (12..19) & DownlinkSpeed (20..27) inside MBIM_PACKET_SERVICE_INFO. */
static void mbim_fill_packet_speeds(uint32_t data_class, uint8_t *info) {
  uint32_t up = 236800u, dn = 236800u;
  if (data_class & MTK_MBIM_DATA_CLASS_LTE) {
    up = 150000000u; /* MT6789 Gen97 LTE Cat-13 UL */
    dn = 300000000u; /* MT6789 Gen97 LTE Cat-13 DL (2CA / 4G+) */
  } else if (data_class & (MTK_MBIM_DATA_CLASS_HSDPA | MTK_MBIM_DATA_CLASS_HSUPA)) {
    up = 5760000u;
    dn = 21000000u;
  } else if (data_class & MTK_MBIM_DATA_CLASS_UMTS) {
    up = 384000u;
    dn = 384000u;
  } else if (data_class & MTK_MBIM_DATA_CLASS_EDGE) {
    up = 236800u;
    dn = 236800u;
  } else if (data_class & MTK_MBIM_DATA_CLASS_GPRS) {
    up = 85600u;
    dn = 85600u;
  }
  wr_le32(info + 12u, up);
  wr_le32(info + 20u, dn);
}

/* Fill MBIM_CONNECT_INFO (36B, USB-IF MBIM 1.0 Table 10-72). */
static uint32_t mbim_fill_connect_info(const MTK_GEN97MD_STATE *st, uint32_t session_id,
                                       uint32_t nw_err, uint8_t *info, uint32_t info_cap) {
  uint32_t act_state;
  if (info_cap < 36u) return 0u;
  m_zero(info, 36u);
  if (st->sim.pdn_pending) {
    act_state = (st->sim.pdn_pending_cmd == MTK_MBIM_ACT_CMD_ACTIVATE)
                    ? MTK_MBIM_ACT_STATE_ACTIVATING
                    : MTK_MBIM_ACT_STATE_DEACTIVATING;
  } else {
    act_state = st->sim.session_active ? MTK_MBIM_ACT_STATE_ACTIVATED : MTK_MBIM_ACT_STATE_DEACTIVATED;
  }
  wr_le32(info + 0u,  session_id);
  wr_le32(info + 4u,  act_state);
  wr_le32(info + 8u,  0u); /* MBIMVoiceCallStateNone */
  wr_le32(info + 12u, st->sim.pdn_ip_type ? st->sim.pdn_ip_type : MTK_MBIM_IP_TYPE_IPV4);
  m_copy(info + 16u, st->sim.pdn_ctx_type, 16u);
  wr_le32(info + 32u, nw_err);
  return 36u;
}

/* Fill MBIM_IP_CONFIGURATION_INFO (60B fixed + DataBuffer, USB-IF MBIM 1.0 Table 10-79):
 *   IPv4AddressOffset -> MBIM_IPV4_ELEMENT (u32 OnLinkPrefixLength + u8[4] = 8B)
 *   IPv4GatewayOffset -> MBIM_IPV4_ADDRESS (u8[4] = 4B)
 *   IPv4DnsServerOffset -> MBIM_IPV4_ADDRESS[] (4B each) */
static uint32_t mbim_fill_ip_config_info(const MTK_GEN97MD_STATE *st, uint32_t session_id,
                                         uint8_t *info, uint32_t info_cap) {
  uint32_t cur = 60u;
  uint32_t v4_avail = 0u, v6_avail = 0u;
  uint32_t v4_addr_off = 0u, v4_gw_off = 0u, v4_dns_off = 0u, v4_dns_cnt = 0u;
  uint32_t v6_addr_off = 0u, v6_gw_off = 0u, v6_dns_off = 0u, v6_dns_cnt = 0u;
  uint32_t v4_mtu = 0u, v6_mtu = 0u;

  if (info_cap < 160u) return 0u;
  m_zero(info, 60u);

  if (st->sim.session_active && st->sim.pdn_ipv4_valid) {
    uint8_t gw[4];
    uint32_t v4_prefix = 30u;
    uint8_t last = st->sim.pdn_ipv4[3];
    /* Synthetic point-to-point gateway inside same subnet (never host, network, or broadcast) */
    gw[0] = st->sim.pdn_ipv4[0];
    gw[1] = st->sim.pdn_ipv4[1];
    gw[2] = st->sim.pdn_ipv4[2];
    if ((last & 3u) == 1u) {
      gw[3] = (uint8_t)(last + 1u);
      v4_prefix = 30u;
    } else if ((last & 3u) == 2u) {
      gw[3] = (uint8_t)(last - 1u);
      v4_prefix = 30u;
    } else if (last != 0u && last != 255u) {
      gw[3] = (last == 1u) ? 2u : 1u;
      v4_prefix = 24u;
    } else {
      gw[2] = (uint8_t)(st->sim.pdn_ipv4[2] ^ 1u);
      gw[3] = 1u;
      v4_prefix = 16u;
    }

    v4_addr_off = cur;
    wr_le32(info + cur + 0u, v4_prefix); /* OnLinkPrefixLength */
    m_copy(info + cur + 4u, st->sim.pdn_ipv4, 4u);
    cur += 8u;
    v4_avail |= MTK_MBIM_IP_AVAIL_ADDR;

    v4_gw_off = cur;
    m_copy(info + cur, gw, 4u);
    cur += 4u;
    v4_avail |= MTK_MBIM_IP_AVAIL_GW;

    if (st->sim.pdn_ipv4_dns_cnt > 0u) {
      uint32_t i, cnt = (st->sim.pdn_ipv4_dns_cnt > 2u) ? 2u : st->sim.pdn_ipv4_dns_cnt;
      v4_dns_off = cur;
      v4_dns_cnt = cnt;
      for (i = 0u; i < cnt; ++i) {
        m_copy(info + cur, st->sim.pdn_ipv4_dns[i], 4u);
        cur += 4u;
      }
      v4_avail |= MTK_MBIM_IP_AVAIL_DNS;
    }

    v4_mtu = (st->sim.pdn_mtu >= 1280u && st->sim.pdn_mtu <= 1500u) ? st->sim.pdn_mtu : 1500u;
    v4_avail |= MTK_MBIM_IP_AVAIL_MTU;
  }

  if (st->sim.session_active && st->sim.pdn_ipv6_valid && cur + 80u <= info_cap) {
    uint8_t gw6[16];
    m_copy(gw6, st->sim.pdn_ipv6, 16u);
    gw6[15] ^= 1u;

    v6_addr_off = cur;
    wr_le32(info + cur + 0u, 64u);
    m_copy(info + cur + 4u, st->sim.pdn_ipv6, 16u);
    cur += 20u;
    v6_avail |= MTK_MBIM_IP_AVAIL_ADDR;

    v6_gw_off = cur;
    m_copy(info + cur, gw6, 16u);
    cur += 16u;
    v6_avail |= MTK_MBIM_IP_AVAIL_GW;

    if (st->sim.pdn_ipv6_dns_cnt > 0u) {
      uint32_t i, cnt = (st->sim.pdn_ipv6_dns_cnt > 2u) ? 2u : st->sim.pdn_ipv6_dns_cnt;
      v6_dns_off = cur;
      v6_dns_cnt = cnt;
      for (i = 0u; i < cnt; ++i) {
        m_copy(info + cur, st->sim.pdn_ipv6_dns[i], 16u);
        cur += 16u;
      }
      v6_avail |= MTK_MBIM_IP_AVAIL_DNS;
    }

    v6_mtu = (st->sim.pdn_mtu >= 1280u && st->sim.pdn_mtu <= 1500u) ? st->sim.pdn_mtu : 1500u;
    v6_avail |= MTK_MBIM_IP_AVAIL_MTU;
  }

  wr_le32(info + 0u,  session_id);
  wr_le32(info + 4u,  v4_avail);
  wr_le32(info + 8u,  v6_avail);
  wr_le32(info + 12u, (v4_avail & MTK_MBIM_IP_AVAIL_ADDR) ? 1u : 0u);
  wr_le32(info + 16u, v4_addr_off);
  wr_le32(info + 20u, (v6_avail & MTK_MBIM_IP_AVAIL_ADDR) ? 1u : 0u);
  wr_le32(info + 24u, v6_addr_off);
  wr_le32(info + 28u, v4_gw_off);
  wr_le32(info + 32u, v6_gw_off);
  wr_le32(info + 36u, v4_dns_cnt);
  wr_le32(info + 40u, v4_dns_off);
  wr_le32(info + 44u, v6_dns_cnt);
  wr_le32(info + 48u, v6_dns_off);
  wr_le32(info + 52u, v4_mtu);
  wr_le32(info + 56u, v6_mtu);
  return cur;
}

int MtkMbimBuildConnectDone(const MTK_GEN97MD_STATE *st, uint32_t txn_id,
                            uint32_t session_id, uint32_t status, uint32_t nw_err,
                            uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len) {
  MTK_MBIM_CMD_DONE done;
  uint32_t info_len;
  if (out_resp_len) *out_resp_len = 0u;
  if (!st || !resp || resp_cap < sizeof(MTK_MBIM_CMD_DONE) + 36u) return 0;

  info_len = mbim_fill_connect_info(st, session_id, nw_err,
                                    resp + sizeof(MTK_MBIM_CMD_DONE),
                                    resp_cap - (uint32_t)sizeof(MTK_MBIM_CMD_DONE));
  if (info_len == 0u) return 0;

  m_zero(&done, sizeof(done));
  done.hdr.message_type     = MTK_MBIM_COMMAND_DONE;
  done.hdr.message_length   = (uint32_t)sizeof(MTK_MBIM_CMD_DONE) + info_len;
  done.hdr.transaction_id   = txn_id;
  done.frag.total_fragments = 1u;
  done.frag.current_fragment= 0u;
  m_copy(done.device_service_id, kUuidBasicConnect, 16u);
  done.cid          = MTK_MBIM_CID_CONNECT;
  done.status       = status;
  done.info_buf_len = info_len;
  m_copy(resp, &done, sizeof(done));
  if (out_resp_len) *out_resp_len = done.hdr.message_length;
  return 1;
}

int MtkMbimProcessMessage(MTK_GEN97MD_STATE *st,
                          const uint8_t *req, uint32_t req_len,
                          uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len,
                          char *out_at_cmd, uint32_t out_at_cap) {
  MTK_MBIM_MSG_HDR hdr;
  if (out_resp_len) *out_resp_len = 0u;
  if (out_at_cmd && out_at_cap > 0u) out_at_cmd[0] = 0;
  if (!st || !req || !resp || req_len < sizeof(MTK_MBIM_MSG_HDR)) return 0;

  m_copy(&hdr, req, sizeof(hdr));
  if (hdr.message_length > req_len || hdr.message_length < sizeof(MTK_MBIM_MSG_HDR)) return 0;

  if (hdr.message_type == MTK_MBIM_OPEN_MSG) {
    if (resp_cap < 16u) return 0;
    st->mbim_open = 1u;
    wr_le32(resp + 0u,  MTK_MBIM_OPEN_DONE);
    wr_le32(resp + 4u,  16u);
    wr_le32(resp + 8u,  hdr.transaction_id);
    wr_le32(resp + 12u, MTK_MBIM_STATUS_SUCCESS);
    if (out_resp_len) *out_resp_len = 16u;
    return 1;
  }

  if (hdr.message_type == MTK_MBIM_CLOSE_MSG) {
    if (resp_cap < 16u) return 0;
    st->mbim_open = 0u;
    wr_le32(resp + 0u,  MTK_MBIM_CLOSE_DONE);
    wr_le32(resp + 4u,  16u);
    wr_le32(resp + 8u,  hdr.transaction_id);
    wr_le32(resp + 12u, MTK_MBIM_STATUS_SUCCESS);
    if (out_resp_len) *out_resp_len = 16u;
    return 1;
  }

  if (hdr.message_type != MTK_MBIM_COMMAND_MSG || req_len < sizeof(MTK_MBIM_CMD_MSG)) {
    return 0;
  }

  {
    MTK_MBIM_CMD_MSG cmd;
    MTK_MBIM_CMD_DONE done;
    const uint8_t *cmd_info = req + sizeof(MTK_MBIM_CMD_MSG);
    uint8_t *info = resp + sizeof(MTK_MBIM_CMD_DONE);
    uint32_t info_cap = (resp_cap > sizeof(MTK_MBIM_CMD_DONE)) ? (resp_cap - (uint32_t)sizeof(MTK_MBIM_CMD_DONE)) : 0u;
    uint32_t info_len = 0u;
    uint32_t status = MTK_MBIM_STATUS_SUCCESS;

    m_copy(&cmd, req, sizeof(cmd));
    if (cmd.info_buf_len > req_len - sizeof(MTK_MBIM_CMD_MSG)) return 0;
    st->mbim_cmd_count++;

    m_zero(&done, sizeof(done));
    done.hdr.message_type   = MTK_MBIM_COMMAND_DONE;
    done.hdr.transaction_id = cmd.hdr.transaction_id;
    done.frag.total_fragments   = 1u;
    done.frag.current_fragment  = 0u;
    m_copy(done.device_service_id, cmd.device_service_id, 16u);
    done.cid = cmd.cid;

    if (uuid_eq(cmd.device_service_id, kUuidMsBasicConnectExt)) {
      switch (cmd.cid) {
        case MTK_MBIM_CID_MS_SYS_CAPS: {
          /* MBIM_MS_SYS_CAPS_INFO (20B): 1 executor, 2 physical SIM slots, concurrency=1, ModemId=1 */
          if (info_cap < 20u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          wr_le32(info + 0u,  1u);    /* NumberOfExecutors (DSSA) */
          wr_le32(info + 4u,  2u);    /* NumberOfSlots (SIM1 + SIM2) */
          wr_le32(info + 8u,  1u);    /* Concurrency */
          wr_le64(info + 12u, 1ULL);  /* ModemId */
          info_len = 20u;
          break;
        }

        case MTK_MBIM_CID_MS_DEVICE_CAPS_V2: {
          /* MBIM_MS_DEVICE_CAPS_INFO_V2: 68B fixed header (standard 64B + ExecutorIndex=0) + DataBuffer */
          uint32_t cur = 68u, off = 0u, sz = 0u;
          if (info_cap < 256u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          m_zero(info, 68u);
          wr_le32(info + 0u,  1u); /* MBIMDeviceTypeEmbedded */
          wr_le32(info + 4u,  1u); /* MBIMCellularClassGsm */
          wr_le32(info + 8u,  2u); /* MBIMVoiceClassSimultaneousVoiceData */
          wr_le32(info + 12u, 2u); /* MBIMSimClassSimRemovable */
          wr_le32(info + 16u, MTK_MBIM_DATA_CLASS_GPRS | MTK_MBIM_DATA_CLASS_EDGE |
                              MTK_MBIM_DATA_CLASS_UMTS | MTK_MBIM_DATA_CLASS_HSDPA |
                              MTK_MBIM_DATA_CLASS_HSUPA | MTK_MBIM_DATA_CLASS_LTE);
          wr_le32(info + 20u, 3u); /* SMS caps */
          wr_le32(info + 24u, 1u); /* Control caps: manual reg */
          wr_le32(info + 28u, 1u); /* MaxSessions */
          mbim_append_utf16(info, info_cap, &cur,
                            st->sim.imei[0] ? st->sim.imei : "000000000000000", &off, &sz);
          wr_le32(info + 40u, off); wr_le32(info + 44u, sz);
          mbim_append_utf16(info, info_cap, &cur, st->sim.fw_info, &off, &sz);
          wr_le32(info + 48u, off); wr_le32(info + 52u, sz);
          mbim_append_utf16(info, info_cap, &cur, st->sim.hw_info, &off, &sz);
          wr_le32(info + 56u, off); wr_le32(info + 60u, sz);
          wr_le32(info + 64u, 0u); /* ExecutorIndex = 0 */
          info_len = cur;
          break;
        }

        case MTK_MBIM_CID_MS_DEVICE_SLOT_MAPPINGS: {
          if (cmd.command_type == MTK_MBIM_CMD_SET) {
            uint32_t map_cnt, off, sz, target_slot;
            if (cmd.info_buf_len < 16u) {
              status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
              info_len = mbim_fill_slot_mappings_info(st, info, info_cap);
              break;
            }
            map_cnt = rd_le32(cmd_info + 0u);
            off     = rd_le32(cmd_info + 4u);
            sz      = rd_le32(cmd_info + 8u);
            if (map_cnt != 1u || sz < 4u || off > cmd.info_buf_len - 4u) {
              status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
              info_len = mbim_fill_slot_mappings_info(st, info, info_cap);
              break;
            }
            target_slot = rd_le32(cmd_info + off);
            if (target_slot >= 2u) {
              status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
              info_len = mbim_fill_slot_mappings_info(st, info, info_cap);
              break;
            }
            if (st->sim.slot_switch_pending || st->sim.pdn_pending) {
              status = MTK_MBIM_STATUS_BUSY;
              info_len = mbim_fill_slot_mappings_info(st, info, info_cap);
              break;
            }
            if (target_slot == (uint32_t)st->sim.active_slot) {
              info_len = mbim_fill_slot_mappings_info(st, info, info_cap);
              break;
            }
            /* Arm async AT+CFUN=4 -> AT+ESIMMAP=<1|2> -> LTE re-attach state machine */
            st->sim.slot_switch_pending   = 1u;
            st->sim.slot_switch_target    = (uint8_t)target_slot;
            st->sim.slot_switch_txn       = cmd.hdr.transaction_id;
            st->sim.slot_switch_stage     = 1u;
            st->sim.slot_switch_ticks     = 0u;
            st->sim.slot_switch_done_sent = 0u;
            st->sim.pdn_at_ok             = 0u;
            st->sim.pdn_at_err            = 0u;
            if (out_resp_len) *out_resp_len = 0u;
            return 1;
          }
          info_len = mbim_fill_slot_mappings_info(st, info, info_cap);
          if (info_len == 0u) status = MTK_MBIM_STATUS_FAILURE;
          break;
        }

        case MTK_MBIM_CID_MS_SLOT_INFO_STATUS: {
          uint32_t slot_idx;
          if (cmd.info_buf_len < 4u) {
            status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
            break;
          }
          slot_idx = rd_le32(cmd_info + 0u);
          if (slot_idx >= 2u) {
            status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
            break;
          }
          if (info_cap < 8u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          wr_le32(info + 0u, slot_idx);
          wr_le32(info + 4u, MtkMbimGetSlotState(st, slot_idx));
          info_len = 8u;
          break;
        }

        default:
          status = MTK_MBIM_STATUS_NO_DEVICE_SUPPORT;
          break;
      }
    } else if (!uuid_eq(cmd.device_service_id, kUuidBasicConnect)) {
      status = MTK_MBIM_STATUS_NO_DEVICE_SUPPORT;
    } else {
      switch (cmd.cid) {
        case MTK_MBIM_CID_DEVICE_CAPS: {
          /* MBIM_DEVICE_CAPS_INFO: 64B fixed header (USB-IF MBIM 1.0 Table 10-8) */
          uint32_t cur = 64u, off = 0u, sz = 0u;
          if (info_cap < 256u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          m_zero(info, 64u);
          wr_le32(info + 0u,  1u); /* MBIMDeviceTypeEmbedded */
          wr_le32(info + 4u,  1u); /* MBIMCellularClassGsm */
          wr_le32(info + 8u,  2u); /* MBIMVoiceClassSimultaneousVoiceData */
          wr_le32(info + 12u, 2u); /* MBIMSimClassSimRemovable */
          wr_le32(info + 16u, MTK_MBIM_DATA_CLASS_GPRS | MTK_MBIM_DATA_CLASS_EDGE |
                              MTK_MBIM_DATA_CLASS_UMTS | MTK_MBIM_DATA_CLASS_HSDPA |
                              MTK_MBIM_DATA_CLASS_HSUPA | MTK_MBIM_DATA_CLASS_LTE);
          wr_le32(info + 20u, 3u); /* SMS caps: PDU receive | send */
          wr_le32(info + 24u, 1u); /* Control caps: manual reg */
          wr_le32(info + 28u, 1u); /* MaxSessions */
          /* CustomDataClass = empty (32, 36) */
          mbim_append_utf16(info, info_cap, &cur,
                            st->sim.imei[0] ? st->sim.imei : "000000000000000", &off, &sz);
          wr_le32(info + 40u, off); wr_le32(info + 44u, sz);
          mbim_append_utf16(info, info_cap, &cur, st->sim.fw_info, &off, &sz);
          wr_le32(info + 48u, off); wr_le32(info + 52u, sz);
          mbim_append_utf16(info, info_cap, &cur, st->sim.hw_info, &off, &sz);
          wr_le32(info + 56u, off); wr_le32(info + 60u, sz);
          info_len = cur;
          break;
        }

        case MTK_MBIM_CID_SUBSCRIBER_READY_STATUS: {
          /* MBIM_SUBSCRIBER_READY_INFO: 28B fixed header */
          uint32_t cur = 28u, off = 0u, sz = 0u;
          if (info_cap < 160u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          m_zero(info, 28u);
          wr_le32(info + 0u, st->sim.ready_state);
          mbim_append_utf16(info, info_cap, &cur, st->sim.imsi, &off, &sz);
          wr_le32(info + 4u, off); wr_le32(info + 8u, sz);
          mbim_append_utf16(info, info_cap, &cur, st->sim.iccid, &off, &sz);
          wr_le32(info + 12u, off); wr_le32(info + 16u, sz);
          wr_le32(info + 20u, 0u); /* ReadyInfo flags */
          wr_le32(info + 24u, 0u); /* ElementCount (TelephoneNumbers) */
          info_len = cur;
          break;
        }

        case MTK_MBIM_CID_RADIO_STATE: {
          if (cmd.command_type == MTK_MBIM_CMD_SET && cmd.info_buf_len >= 4u) {
            uint32_t req_on = rd_le32(cmd_info) ? 1u : 0u;
            uint32_t prev_on = st->sim.sw_radio_on;
            st->sim.sw_radio_on = req_on;
            /* Never fire EFUN before +EIND: 128 or redundantly on WwanSvc restart
             * while LTE EL1 is actively scanning bands. */
            if (out_at_cmd && out_at_cap >= 12u && st->sim.md_boot_ready && req_on != prev_on) {
              m_strcopy(out_at_cmd, out_at_cap, req_on ? "AT+EFUN=1\r" : "AT+EFUN=0\r");
            }
          }
          if (info_cap < 8u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          wr_le32(info + 0u, st->sim.hw_radio_on);
          wr_le32(info + 4u, st->sim.sw_radio_on);
          info_len = 8u;
          break;
        }

        case MTK_MBIM_CID_PIN: {
          if (info_cap < 12u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          wr_le32(info + 0u, st->sim.pin_type);
          wr_le32(info + 4u, st->sim.pin_state);
          wr_le32(info + 8u, st->sim.pin_attempts);
          info_len = 12u;
          break;
        }

        case MTK_MBIM_CID_HOME_PROVIDER: {
          /* MBIM_PROVIDER: 36B fixed header */
          uint32_t cur = 36u, off = 0u, sz = 0u;
          if (info_cap < 160u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          m_zero(info, 36u);
          mbim_append_utf16(info, info_cap, &cur, st->sim.provider_id, &off, &sz);
          wr_le32(info + 0u, off); wr_le32(info + 4u, sz);
          wr_le32(info + 8u, (st->sim.provider_id[0] != 0) ? 2u : 0u); /* MBIM_PROVIDER_STATE_HOME */
          mbim_append_utf16(info, info_cap, &cur, st->sim.provider_name, &off, &sz);
          wr_le32(info + 12u, off); wr_le32(info + 16u, sz);
          wr_le32(info + 20u, 1u); /* GSM */
          wr_le32(info + 24u, st->sim.rssi);
          wr_le32(info + 28u, st->sim.error_rate);
          info_len = cur;
          break;
        }

        case MTK_MBIM_CID_REGISTER_STATE: {
          /* MBIM_REGISTRATION_STATE_INFO: 56B fixed header */
          uint32_t cur = 56u, off = 0u, sz = 0u;
          if (info_cap < 192u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          m_zero(info, 56u);
          wr_le32(info + 0u, 0u);                  /* NwError */
          wr_le32(info + 4u, st->sim.reg_state);   /* RegisterState */
          wr_le32(info + 8u, 1u);                  /* RegisterMode Automatic */
          wr_le32(info + 12u, st->sim.data_class); /* AvailableDataClasses */
          wr_le32(info + 16u, 1u);                 /* CurrentCellularClass GSM */
          mbim_append_utf16(info, info_cap, &cur, st->sim.provider_id, &off, &sz);
          wr_le32(info + 20u, off); wr_le32(info + 24u, sz);
          mbim_append_utf16(info, info_cap, &cur, st->sim.provider_name, &off, &sz);
          wr_le32(info + 28u, off); wr_le32(info + 32u, sz);
          /* RoamingText = empty (36, 40), RegistrationFlag = 0 (44) */
          info_len = cur;
          break;
        }

        case MTK_MBIM_CID_PACKET_SERVICE: {
          /* MBIM_PACKET_SERVICE_INFO: 32B */
          if (info_cap < 32u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          if (cmd.command_type == MTK_MBIM_CMD_SET && cmd.info_buf_len >= 4u) {
            uint32_t act = rd_le32(cmd_info); /* 0=attach, 1=detach */
            if (act == 0u) {
              if (st->sim.reg_state == MTK_MBIM_REG_HOME || st->sim.reg_state == MTK_MBIM_REG_ROAMING) {
                st->sim.packet_state = 2u;
              } else if (out_at_cmd && out_at_cap >= 12u && st->sim.md_boot_ready) {
                m_strcopy(out_at_cmd, out_at_cap, "AT+CGATT=1\r");
              }
            } else if (act == 1u) {
              st->sim.packet_state = 4u;
            }
          }
          m_zero(info, 32u);
          wr_le32(info + 0u, 0u); /* NwError */
          wr_le32(info + 4u, st->sim.packet_state);
          wr_le32(info + 8u, st->sim.data_class);
          /* UplinkSpeed (12..19) & DownlinkSpeed (20..27) per active RAT when attached */
          if (st->sim.packet_state == 2u) {
            mbim_fill_packet_speeds(st->sim.data_class, info);
          }
          info_len = 32u;
          break;
        }

        case MTK_MBIM_CID_SIGNAL_STATE: {
          /* MBIM_SIGNAL_STATE_INFO: 20B */
          if (info_cap < 20u) { status = MTK_MBIM_STATUS_FAILURE; break; }
          wr_le32(info + 0u,  st->sim.rssi);
          wr_le32(info + 4u,  st->sim.error_rate);
          wr_le32(info + 8u,  5u);  /* SignalStrengthInterval (s) */
          wr_le32(info + 12u, 2u);  /* RssiThreshold */
          wr_le32(info + 16u, 1u);  /* ErrorRateThreshold */
          info_len = 20u;
          break;
        }

        case MTK_MBIM_CID_CONNECT: {
          /* USB-IF MBIM 1.0 Tables 10-70..10-72:
           *   QUERY: returns current MBIM_CONNECT_INFO (36B).
           *   SET:   parses 60B MBIM_SET_CONNECT and arms async AT PDN state machine
           *          (returns ok=1, out_resp_len=0 -> Driver completes via MtkMbimBuildConnectDone). */
          uint32_t sess = (cmd.info_buf_len >= 4u) ? rd_le32(cmd_info + 0u) : 0u;
          if (cmd.command_type == MTK_MBIM_CMD_SET) {
            uint32_t act_cmd;
            if (cmd.info_buf_len < 60u || sess != 0u) {
              status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
              info_len = mbim_fill_connect_info(st, sess, 0u, info, info_cap);
              break;
            }
            if (st->sim.pdn_pending) {
              status = MTK_MBIM_STATUS_BUSY;
              info_len = mbim_fill_connect_info(st, sess, 0u, info, info_cap);
              break;
            }
            act_cmd = rd_le32(cmd_info + 4u);
            if (act_cmd != MTK_MBIM_ACT_CMD_DEACTIVATE && act_cmd != MTK_MBIM_ACT_CMD_ACTIVATE) {
              status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
              info_len = mbim_fill_connect_info(st, sess, 0u, info, info_cap);
              break;
            }
            if (act_cmd == MTK_MBIM_ACT_CMD_ACTIVATE) {
              mbim_extract_utf16_ascii(cmd_info, cmd.info_buf_len,
                                       rd_le32(cmd_info + 8u), rd_le32(cmd_info + 12u),
                                       st->sim.pdn_apn, sizeof(st->sim.pdn_apn));
              mbim_extract_utf16_ascii(cmd_info, cmd.info_buf_len,
                                       rd_le32(cmd_info + 16u), rd_le32(cmd_info + 20u),
                                       st->sim.pdn_user, sizeof(st->sim.pdn_user));
              mbim_extract_utf16_ascii(cmd_info, cmd.info_buf_len,
                                       rd_le32(cmd_info + 24u), rd_le32(cmd_info + 28u),
                                       st->sim.pdn_pass, sizeof(st->sim.pdn_pass));
              st->sim.pdn_auth        = rd_le32(cmd_info + 36u);
              st->sim.pdn_req_ip_type = rd_le32(cmd_info + 40u);
              m_copy(st->sim.pdn_ctx_type, cmd_info + 44u, 16u);
              st->sim.pdn_cid         = 1u;
              st->sim.pdn_ipv4_valid  = 0u;
              st->sim.pdn_ipv6_valid  = 0u;
              st->sim.pdn_ipv4_dns_cnt = 0u;
              st->sim.pdn_ipv6_dns_cnt = 0u;
              st->sim.pdn_mtu         = 1500u;
            }
            st->sim.pdn_pending      = 1u;
            st->sim.pdn_pending_cmd  = act_cmd;
            st->sim.pdn_pending_txn  = cmd.hdr.transaction_id;
            st->sim.pdn_pending_sess = sess;
            st->sim.pdn_at_stage     = 1u;
            st->sim.pdn_stage_ticks  = 0u;
            st->sim.pdn_at_ok        = 0u;
            st->sim.pdn_at_err       = 0u;
            st->sim.pdn_last_cme_err = 0u;
            if (out_resp_len) *out_resp_len = 0u;
            return 1; /* Async completion once AT PDN sequence finishes */
          }
          if (sess != 0u) {
            status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
          }
          info_len = mbim_fill_connect_info(st, sess, 0u, info, info_cap);
          if (info_len == 0u) status = MTK_MBIM_STATUS_FAILURE;
          break;
        }

        case MTK_MBIM_CID_IP_CONFIGURATION: {
          uint32_t sess = (cmd.info_buf_len >= 4u) ? rd_le32(cmd_info + 0u) : 0u;
          if (sess != 0u) {
            status = MTK_MBIM_STATUS_INVALID_PARAMETERS;
            break;
          }
          info_len = mbim_fill_ip_config_info(st, sess, info, info_cap);
          if (info_len == 0u) status = MTK_MBIM_STATUS_FAILURE;
          break;
        }

        case MTK_MBIM_CID_DEVICE_SERVICES: {
          /* MBIM_DEVICE_SERVICES_INFO (USB-IF MBIM 1.0 Table 10-108):
           *   2 services:
           *     [0] UUID_BASIC_CONNECT (10 CIDs, 68B @ off 24)
           *     [1] UUID_MS_BASIC_CONNECT_EXTENSIONS (4 Multi-SIM DSSA CIDs, 44B @ off 92) */
          uint32_t e0_off = 24u;
          uint32_t e0_sz  = 28u + 4u * 10u; /* 68B */
          uint32_t e1_off = e0_off + e0_sz; /* 92 */
          uint32_t e1_sz  = 28u + 4u * 4u;  /* 44B */
          if (info_cap < e1_off + e1_sz) { status = MTK_MBIM_STATUS_FAILURE; break; }
          m_zero(info, e1_off + e1_sz);
          wr_le32(info + 0u,  2u); /* DeviceServicesCount */
          wr_le32(info + 4u,  0u); /* MaxDssSessions */
          wr_le32(info + 8u,  e0_off);
          wr_le32(info + 12u, e0_sz);
          wr_le32(info + 16u, e1_off);
          wr_le32(info + 20u, e1_sz);

          m_copy(info + e0_off, kUuidBasicConnect, 16u);
          wr_le32(info + e0_off + 16u, 0u);  /* DssPayload */
          wr_le32(info + e0_off + 20u, 0u);  /* MaxDssInstances */
          wr_le32(info + e0_off + 24u, 10u); /* CidCount */
          wr_le32(info + e0_off + 28u, MTK_MBIM_CID_DEVICE_CAPS);
          wr_le32(info + e0_off + 32u, MTK_MBIM_CID_SUBSCRIBER_READY_STATUS);
          wr_le32(info + e0_off + 36u, MTK_MBIM_CID_RADIO_STATE);
          wr_le32(info + e0_off + 40u, MTK_MBIM_CID_PIN);
          wr_le32(info + e0_off + 44u, MTK_MBIM_CID_HOME_PROVIDER);
          wr_le32(info + e0_off + 48u, MTK_MBIM_CID_REGISTER_STATE);
          wr_le32(info + e0_off + 52u, MTK_MBIM_CID_PACKET_SERVICE);
          wr_le32(info + e0_off + 56u, MTK_MBIM_CID_SIGNAL_STATE);
          wr_le32(info + e0_off + 60u, MTK_MBIM_CID_CONNECT);
          wr_le32(info + e0_off + 64u, MTK_MBIM_CID_IP_CONFIGURATION);

          m_copy(info + e1_off, kUuidMsBasicConnectExt, 16u);
          wr_le32(info + e1_off + 16u, 0u);  /* DssPayload */
          wr_le32(info + e1_off + 20u, 0u);  /* MaxDssInstances */
          wr_le32(info + e1_off + 24u, 4u);  /* CidCount */
          wr_le32(info + e1_off + 28u, MTK_MBIM_CID_MS_SYS_CAPS);
          wr_le32(info + e1_off + 32u, MTK_MBIM_CID_MS_DEVICE_CAPS_V2);
          wr_le32(info + e1_off + 36u, MTK_MBIM_CID_MS_DEVICE_SLOT_MAPPINGS);
          wr_le32(info + e1_off + 40u, MTK_MBIM_CID_MS_SLOT_INFO_STATUS);

          info_len = e1_off + e1_sz;
          break;
        }

        case MTK_MBIM_CID_DEVICE_SERVICE_SUBSCRIBE:
          /* Accept event subscription mask cleanly */
          info_len = 0u;
          break;

        default:
          status = MTK_MBIM_STATUS_NO_DEVICE_SUPPORT;
          break;
      }
    }

    done.status           = status;
    done.info_buf_len     = info_len;
    done.hdr.message_length = (uint32_t)sizeof(MTK_MBIM_CMD_DONE) + info_len;
    if (done.hdr.message_length > resp_cap) return 0;
    m_copy(resp, &done, sizeof(done));
    if (out_resp_len) *out_resp_len = done.hdr.message_length;
    return 1;
  }
}

int MtkMbimBuildIndicate(const MTK_GEN97MD_STATE *st, uint32_t cid,
                         uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len) {
  /* MBIM_INDICATE_STATUS_MSG (USB-IF MBIM 1.0 Table 9-12):
   *   [0..11]  MessageHeader (0x80000007, total_len, txn_id=0)
   *   [12..19] FragmentHeader (1, 0)
   *   [20..35] DeviceServiceId (UUID_BASIC_CONNECT)
   *   [36..39] CID
   *   [40..43] InformationBufferLength
   *   [44..]   InformationBuffer */
  const uint32_t hdr_len = 44u;
  uint8_t *info;
  uint32_t info_cap, info_len = 0u;

  if (out_resp_len) *out_resp_len = 0u;
  if (!st || !resp || resp_cap < hdr_len + 192u) return 0;
  info = resp + hdr_len;
  info_cap = resp_cap - hdr_len;

  if (cid == MTK_MBIM_CID_SUBSCRIBER_READY_STATUS) {
    uint32_t cur = 28u, off = 0u, sz = 0u;
    m_zero(info, 28u);
    wr_le32(info + 0u, st->sim.ready_state);
    mbim_append_utf16(info, info_cap, &cur, st->sim.imsi, &off, &sz);
    wr_le32(info + 4u, off); wr_le32(info + 8u, sz);
    mbim_append_utf16(info, info_cap, &cur, st->sim.iccid, &off, &sz);
    wr_le32(info + 12u, off); wr_le32(info + 16u, sz);
    wr_le32(info + 20u, 0u);
    wr_le32(info + 24u, 0u);
    info_len = cur;
  } else if (cid == MTK_MBIM_CID_REGISTER_STATE) {
    uint32_t cur = 56u, off = 0u, sz = 0u;
    m_zero(info, 56u);
    wr_le32(info + 0u, 0u);
    wr_le32(info + 4u, st->sim.reg_state);
    wr_le32(info + 8u, 1u);
    wr_le32(info + 12u, st->sim.data_class);
    wr_le32(info + 16u, 1u);
    mbim_append_utf16(info, info_cap, &cur, st->sim.provider_id, &off, &sz);
    wr_le32(info + 20u, off); wr_le32(info + 24u, sz);
    mbim_append_utf16(info, info_cap, &cur, st->sim.provider_name, &off, &sz);
    wr_le32(info + 28u, off); wr_le32(info + 32u, sz);
    info_len = cur;
  } else if (cid == MTK_MBIM_CID_RADIO_STATE) {
    wr_le32(info + 0u, st->sim.hw_radio_on ? 1u : 0u);
    wr_le32(info + 4u, st->sim.sw_radio_on ? 1u : 0u);
    info_len = 8u;
  } else if (cid == MTK_MBIM_CID_PACKET_SERVICE) {
    m_zero(info, 32u);
    wr_le32(info + 0u, 0u);
    wr_le32(info + 4u, st->sim.packet_state);
    wr_le32(info + 8u, st->sim.data_class);
    if (st->sim.packet_state == 2u) {
      mbim_fill_packet_speeds(st->sim.data_class, info);
    }
    info_len = 32u;
  } else if (cid == MTK_MBIM_CID_SIGNAL_STATE) {
    wr_le32(info + 0u,  st->sim.rssi);
    wr_le32(info + 4u,  st->sim.error_rate);
    wr_le32(info + 8u,  5u);
    wr_le32(info + 12u, 2u);
    wr_le32(info + 16u, 1u);
    info_len = 20u;
  } else if (cid == MTK_MBIM_CID_CONNECT) {
    info_len = mbim_fill_connect_info(st, 0u, 0u, info, info_cap);
    if (info_len == 0u) return 0;
  } else if (cid == MTK_MBIM_CID_IP_CONFIGURATION) {
    info_len = mbim_fill_ip_config_info(st, 0u, info, info_cap);
    if (info_len == 0u) return 0;
  } else {
    return 0;
  }

  wr_le32(resp + 0u,  MTK_MBIM_INDICATE_STATUS_MSG);
  wr_le32(resp + 4u,  hdr_len + info_len);
  wr_le32(resp + 8u,  0u);
  wr_le32(resp + 12u, 1u);
  wr_le32(resp + 16u, 0u);
  m_copy(resp + 20u, kUuidBasicConnect, 16u);
  wr_le32(resp + 36u, cid);
  wr_le32(resp + 40u, info_len);
  if (out_resp_len) *out_resp_len = hdr_len + info_len;
  return 1;
}

int MtkMbimBuildSlotMappingsDone(const MTK_GEN97MD_STATE *st, uint32_t txn_id, uint32_t status,
                                 uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len) {
  MTK_MBIM_CMD_DONE done;
  uint32_t info_len;
  if (out_resp_len) *out_resp_len = 0u;
  if (!st || !resp || resp_cap < sizeof(MTK_MBIM_CMD_DONE) + 16u) return 0;

  info_len = mbim_fill_slot_mappings_info(st,
                                          resp + sizeof(MTK_MBIM_CMD_DONE),
                                          resp_cap - (uint32_t)sizeof(MTK_MBIM_CMD_DONE));
  if (info_len == 0u) return 0;

  m_zero(&done, sizeof(done));
  done.hdr.message_type      = MTK_MBIM_COMMAND_DONE;
  done.hdr.message_length    = (uint32_t)sizeof(MTK_MBIM_CMD_DONE) + info_len;
  done.hdr.transaction_id    = txn_id;
  done.frag.total_fragments  = 1u;
  done.frag.current_fragment = 0u;
  m_copy(done.device_service_id, kUuidMsBasicConnectExt, 16u);
  done.cid          = MTK_MBIM_CID_MS_DEVICE_SLOT_MAPPINGS;
  done.status       = status;
  done.info_buf_len = info_len;
  m_copy(resp, &done, sizeof(done));
  if (out_resp_len) *out_resp_len = done.hdr.message_length;
  return 1;
}

int MtkMbimBuildSlotInfoIndicate(const MTK_GEN97MD_STATE *st, uint32_t slot_index,
                                 uint8_t *resp, uint32_t resp_cap, uint32_t *out_resp_len) {
  const uint32_t hdr_len = 44u;
  const uint32_t info_len = 8u;
  if (out_resp_len) *out_resp_len = 0u;
  if (!st || !resp || slot_index >= 2u || resp_cap < hdr_len + info_len) return 0;

  wr_le32(resp + 0u,  MTK_MBIM_INDICATE_STATUS_MSG);
  wr_le32(resp + 4u,  hdr_len + info_len);
  wr_le32(resp + 8u,  0u);
  wr_le32(resp + 12u, 1u);
  wr_le32(resp + 16u, 0u);
  m_copy(resp + 20u, kUuidMsBasicConnectExt, 16u);
  wr_le32(resp + 36u, MTK_MBIM_CID_MS_SLOT_INFO_STATUS);
  wr_le32(resp + 40u, info_len);
  wr_le32(resp + 44u, slot_index);
  wr_le32(resp + 48u, MtkMbimGetSlotState(st, slot_index));
  if (out_resp_len) *out_resp_len = hdr_len + info_len;
  return 1;
}
