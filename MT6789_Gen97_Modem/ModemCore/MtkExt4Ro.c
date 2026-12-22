/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding strictly READ-ONLY ext4 filesystem reader for MT6789 UFS
 * nvdata / protect1 / protect2 modem partitions.
 * Supports 4096-byte ext4 blocks, 32-bit/64-bit group descriptors, extent
 * trees (depth 0..4, initialized & unwritten extents), legacy direct/indirect
 * blocks, multi-block linear/HTree directories, and an in-RAM LRU block cache.
 * Zero write paths exist anywhere in this module.
 */
#include "MtkExt4Ro.h"

#define EXT4_SUPER_MAGIC          0xEF53U
#define EXT4_EXTENT_MAGIC         0xF30AU
#define EXT4_EXTENTS_FL           0x00080000U
#define EXT4_INCOMPAT_64BIT       0x00000080U
#define EXT4_INCOMPAT_INLINE_DATA 0x00008000U
#define EXT4_INCOMPAT_ENCRYPT     0x00010000U

#define EXT4_S_IFMT               0xF000U
#define EXT4_S_IFDIR              0x4000U
#define EXT4_S_IFREG              0x8000U

#define EXT4_FT_REG_FILE          1U
#define EXT4_FT_DIR               2U

#define EXT4_ROOT_INO             2U

static uint16_t rd16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void mem_zero(void *dst, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  size_t i;
  for (i = 0; i < n; ++i) d[i] = 0;
}

static void mem_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  for (i = 0; i < n; ++i) d[i] = s[i];
}

static char to_lower_ascii(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int str_eq_len(const char *a, uint32_t alen, const char *b, uint32_t blen, int ci) {
  uint32_t i;
  if (alen != blen) return 0;
  for (i = 0; i < alen; ++i) {
    char ca = ci ? to_lower_ascii(a[i]) : a[i];
    char cb = ci ? to_lower_ascii(b[i]) : b[i];
    if (ca != cb) return 0;
  }
  return 1;
}

/* Fetch a single 4096-byte filesystem block through the LRU cache. */
static const uint8_t *GetBlock(MTK_EXT4_RO_FS *fs, uint64_t blk) {
  uint32_t i, victim = 0u, bestLru = 0xFFFFFFFFu;
  if (!fs || !fs->ReadBlocks || blk >= fs->PartitionBlocks) return NULL;
  for (i = 0u; i < MTK_EXT4_RO_CACHE_SLOTS; ++i) {
    if (fs->Cache[i].Valid && fs->Cache[i].Block == blk) {
      fs->Cache[i].Lru = ++fs->CacheTick;
      return fs->Cache[i].Data;
    }
    if (!fs->Cache[i].Valid) {
      victim = i;
      bestLru = 0u;
    } else if (fs->Cache[i].Lru < bestLru) {
      bestLru = fs->Cache[i].Lru;
      victim = i;
    }
  }
  if (!fs->ReadBlocks(fs->Ctx, blk, 1u, fs->Cache[victim].Data)) {
    return NULL;
  }
  fs->Cache[victim].Block = blk;
  fs->Cache[victim].Lru   = ++fs->CacheTick;
  fs->Cache[victim].Valid = 1;
  return fs->Cache[victim].Data;
}

static int ReadRawBytes(MTK_EXT4_RO_FS *fs, uint64_t byte_off, uint8_t *out, uint32_t len) {
  uint32_t done = 0u;
  if (!fs || !out) return 0;
  if (byte_off > fs->PartitionBytes || (uint64_t)len > fs->PartitionBytes - byte_off) return 0;
  while (done < len) {
    uint64_t cur = byte_off + done;
    uint64_t blk = cur / MTK_EXT4_RO_BLOCK_BYTES;
    uint32_t in_blk = (uint32_t)(cur % MTK_EXT4_RO_BLOCK_BYTES);
    uint32_t take = MTK_EXT4_RO_BLOCK_BYTES - in_blk;
    const uint8_t *bdata;
    if (take > len - done) take = len - done;
    bdata = GetBlock(fs, blk);
    if (!bdata) return 0;
    mem_copy(out + done, bdata + in_blk, take);
    done += take;
  }
  return 1;
}

int MtkExt4RoMount(MTK_EXT4_RO_FS *fs,
                   MTK_EXT4_READ_BLOCKS_FN read_fn,
                   void *ctx,
                   uint64_t partition_bytes) {
  const uint8_t *b0;
  const uint8_t *sb;
  uint16_t magic;
  uint32_t log_bsize, bsize, isize, dsize;
  uint64_t blk_cnt;

  if (!fs || !read_fn || partition_bytes < (uint64_t)MTK_EXT4_RO_BLOCK_BYTES * 2ULL) {
    return 0;
  }
  mem_zero(fs, sizeof(*fs));
  fs->ReadBlocks      = read_fn;
  fs->Ctx             = ctx;
  fs->PartitionBytes  = partition_bytes;
  fs->PartitionBlocks = partition_bytes / MTK_EXT4_RO_BLOCK_BYTES;

  b0 = GetBlock(fs, 0ULL);
  if (!b0) return 0;
  sb = b0 + 1024u;

  magic = rd16(sb + 0x38u);
  if (magic != EXT4_SUPER_MAGIC) return 0;

  log_bsize = rd32(sb + 0x18u);
  if (log_bsize > 6u) return 0;
  bsize = 1024u << log_bsize;
  if (bsize != MTK_EXT4_RO_BLOCK_BYTES) return 0; /* MT6789 UFS nvdata/protect1/2 are 4 KiB blocks */

  fs->InodesCount    = rd32(sb + 0x00u);
  fs->BlocksPerGroup = rd32(sb + 0x20u);
  fs->InodesPerGroup = rd32(sb + 0x28u);
  fs->Incompat       = rd32(sb + 0x60u);
  if (fs->Incompat & EXT4_INCOMPAT_ENCRYPT) return 0;

  blk_cnt = (uint64_t)rd32(sb + 0x04u);
  if (fs->Incompat & EXT4_INCOMPAT_64BIT) {
    blk_cnt |= ((uint64_t)rd32(sb + 0x150u) << 32);
  }
  isize = rd16(sb + 0x58u);
  if (isize == 0u) isize = 128u;
  if (isize < 128u || isize > 1024u) return 0;

  dsize = 32u;
  if (fs->Incompat & EXT4_INCOMPAT_64BIT) {
    uint16_t raw_ds = rd16(sb + 0xFEu);
    if (raw_ds >= 64u && raw_ds <= 128u) dsize = raw_ds;
  }

  if (fs->InodesCount == 0u || fs->BlocksPerGroup == 0u || fs->InodesPerGroup == 0u ||
      blk_cnt == 0ULL || blk_cnt > fs->PartitionBlocks) {
    return 0;
  }

  fs->BlockSize     = bsize;
  fs->BlocksCount   = blk_cnt;
  fs->InodeSize     = isize;
  fs->DescSize      = dsize;
  fs->GroupCount    = (uint32_t)((blk_cnt + fs->BlocksPerGroup - 1ULL) / fs->BlocksPerGroup);
  fs->GdtByteOffset = (uint64_t)bsize; /* For 4 KiB blocks, GDT immediately follows block 0 */
  fs->Mounted       = 1;
  return 1;
}

typedef struct _EXT4_RAW_INODE {
  uint16_t Mode;
  uint32_t Flags;
  uint64_t Size;
  uint8_t  IBlock[60];
} EXT4_RAW_INODE;

static int LoadInode(MTK_EXT4_RO_FS *fs, uint32_t ino, EXT4_RAW_INODE *out) {
  uint32_t grp, idx;
  uint8_t gd[128];
  uint8_t raw[256];
  uint64_t itable, ino_off;
  uint32_t read_len;

  if (!fs || !fs->Mounted || !out || ino == 0u || ino > fs->InodesCount) return 0;
  grp = (ino - 1u) / fs->InodesPerGroup;
  idx = (ino - 1u) % fs->InodesPerGroup;
  if (grp >= fs->GroupCount) return 0;

  if (!ReadRawBytes(fs, fs->GdtByteOffset + (uint64_t)grp * fs->DescSize, gd, fs->DescSize)) {
    return 0;
  }
  itable = (uint64_t)rd32(gd + 8u);
  if (fs->DescSize >= 64u) {
    itable |= ((uint64_t)rd32(gd + 40u) << 32);
  }
  if (itable >= fs->BlocksCount) return 0;

  ino_off = itable * (uint64_t)fs->BlockSize + (uint64_t)idx * (uint64_t)fs->InodeSize;
  read_len = (fs->InodeSize < sizeof(raw)) ? fs->InodeSize : (uint32_t)sizeof(raw);
  if (read_len < 128u) return 0;
  if (!ReadRawBytes(fs, ino_off, raw, read_len)) return 0;

  out->Mode  = rd16(raw + 0x00u);
  out->Flags = rd32(raw + 0x20u);
  out->Size  = (uint64_t)rd32(raw + 0x04u);
  if ((out->Mode & EXT4_S_IFMT) == EXT4_S_IFREG) {
    out->Size |= ((uint64_t)rd32(raw + 0x6Cu) << 32);
  }
  mem_copy(out->IBlock, raw + 0x28u, 60u);
  return 1;
}

int MtkExt4RoStatInode(MTK_EXT4_RO_FS *fs, uint32_t ino, MTK_EXT4_STAT *out) {
  EXT4_RAW_INODE ri;
  if (!out || !LoadInode(fs, ino, &ri)) return 0;
  out->Ino   = ino;
  out->Size  = ri.Size;
  out->IsDir = ((ri.Mode & EXT4_S_IFMT) == EXT4_S_IFDIR) ? 1 : 0;
  out->IsReg = ((ri.Mode & EXT4_S_IFMT) == EXT4_S_IFREG) ? 1 : 0;
  return 1;
}

/* Map logical file block `lblk` to physical block `*out_pblk` (0 = hole/sparse).
 * Returns 1 on success, 0 on corrupt metadata / I/O error. */
static int MapExtentBlock(MTK_EXT4_RO_FS *fs,
                          const uint8_t *node,
                          uint32_t node_bytes,
                          uint32_t lblk,
                          uint32_t depth_guard,
                          uint64_t *out_pblk) {
  uint16_t magic, entries, depth;
  uint32_t i;

  *out_pblk = 0ULL;
  if (depth_guard > 5u || node_bytes < 12u) return 0;
  magic   = rd16(node + 0u);
  entries = rd16(node + 2u);
  depth   = rd16(node + 6u);
  if (magic != EXT4_EXTENT_MAGIC) return 0;
  if (12u + (uint32_t)entries * 12u > node_bytes) return 0;

  if (depth == 0u) {
    for (i = 0u; i < entries; ++i) {
      const uint8_t *ee = node + 12u + i * 12u;
      uint32_t ee_block = rd32(ee + 0u);
      uint16_t ee_len   = rd16(ee + 4u);
      uint16_t ee_hi    = rd16(ee + 6u);
      uint32_t ee_lo    = rd32(ee + 8u);
      int uninit        = (ee_len > 32768u) ? 1 : 0;
      uint32_t length   = uninit ? (uint32_t)(ee_len - 32768u) : (uint32_t)ee_len;
      if (lblk >= ee_block && lblk < ee_block + length) {
        if (uninit) {
          *out_pblk = 0ULL;
          return 1;
        }
        *out_pblk = ((uint64_t)ee_lo | ((uint64_t)ee_hi << 32)) + (uint64_t)(lblk - ee_block);
        return (*out_pblk < fs->BlocksCount) ? 1 : 0;
      }
    }
    *out_pblk = 0ULL; /* sparse hole */
    return 1;
  }

  /* Internal index node: pick last entry with ei_block <= lblk */
  {
    int chosen = -1;
    for (i = 0u; i < entries; ++i) {
      const uint8_t *ei = node + 12u + i * 12u;
      uint32_t ei_block = rd32(ei + 0u);
      if (ei_block <= lblk) {
        chosen = (int)i;
      } else {
        break;
      }
    }
    if (chosen < 0) {
      *out_pblk = 0ULL;
      return 1;
    }
    {
      const uint8_t *ei = node + 12u + (uint32_t)chosen * 12u;
      uint64_t leaf = (uint64_t)rd32(ei + 4u) | ((uint64_t)rd16(ei + 8u) << 32);
      const uint8_t *leaf_data;
      if (leaf == 0ULL || leaf >= fs->BlocksCount) return 0;
      leaf_data = GetBlock(fs, leaf);
      if (!leaf_data) return 0;
      return MapExtentBlock(fs, leaf_data, MTK_EXT4_RO_BLOCK_BYTES, lblk, depth_guard + 1u, out_pblk);
    }
  }
}

static int MapIndirectBlock(MTK_EXT4_RO_FS *fs, const EXT4_RAW_INODE *ri, uint32_t lblk, uint64_t *out_pblk) {
  const uint32_t ptrs = MTK_EXT4_RO_BLOCK_BYTES / 4u; /* 1024 */
  *out_pblk = 0ULL;
  if (lblk < 12u) {
    *out_pblk = (uint64_t)rd32(ri->IBlock + lblk * 4u);
    return (*out_pblk < fs->BlocksCount) ? 1 : 0;
  }
  lblk -= 12u;
  if (lblk < ptrs) {
    uint64_t ind = (uint64_t)rd32(ri->IBlock + 12u * 4u);
    const uint8_t *b;
    if (ind == 0ULL) return 1;
    b = GetBlock(fs, ind);
    if (!b) return 0;
    *out_pblk = (uint64_t)rd32(b + lblk * 4u);
    return (*out_pblk < fs->BlocksCount) ? 1 : 0;
  }
  lblk -= ptrs;
  if (lblk < ptrs * ptrs) {
    uint64_t dind = (uint64_t)rd32(ri->IBlock + 13u * 4u);
    uint64_t ind;
    const uint8_t *b;
    if (dind == 0ULL) return 1;
    b = GetBlock(fs, dind);
    if (!b) return 0;
    ind = (uint64_t)rd32(b + (lblk / ptrs) * 4u);
    if (ind == 0ULL) return 1;
    b = GetBlock(fs, ind);
    if (!b) return 0;
    *out_pblk = (uint64_t)rd32(b + (lblk % ptrs) * 4u);
    return (*out_pblk < fs->BlocksCount) ? 1 : 0;
  }
  return 0;
}

static int ReadInodeRange(MTK_EXT4_RO_FS *fs,
                          const EXT4_RAW_INODE *ri,
                          uint64_t offset,
                          uint8_t *buf,
                          uint32_t len,
                          uint32_t *out_got) {
  uint32_t done = 0u;
  uint64_t avail;

  *out_got = 0u;
  if (!fs || !ri || !buf) return 0;
  if (offset >= ri->Size || len == 0u) return 1;
  avail = ri->Size - offset;
  if ((uint64_t)len > avail) len = (uint32_t)avail;

  while (done < len) {
    uint64_t cur = offset + done;
    uint32_t lblk = (uint32_t)(cur / MTK_EXT4_RO_BLOCK_BYTES);
    uint32_t in_blk = (uint32_t)(cur % MTK_EXT4_RO_BLOCK_BYTES);
    uint32_t take = MTK_EXT4_RO_BLOCK_BYTES - in_blk;
    uint64_t pblk = 0ULL;
    if (take > len - done) take = len - done;

    if (ri->Flags & EXT4_EXTENTS_FL) {
      if (!MapExtentBlock(fs, ri->IBlock, 60u, lblk, 0u, &pblk)) return 0;
    } else {
      if (!MapIndirectBlock(fs, ri, lblk, &pblk)) return 0;
    }

    if (pblk == 0ULL) {
      mem_zero(buf + done, take);
    } else {
      const uint8_t *bdata = GetBlock(fs, pblk);
      if (!bdata) return 0;
      mem_copy(buf + done, bdata + in_blk, take);
    }
    done += take;
  }

  *out_got = done;
  return 1;
}

int MtkExt4RoReadFile(MTK_EXT4_RO_FS *fs,
                      uint32_t ino,
                      uint64_t offset,
                      uint8_t *buf,
                      uint32_t len,
                      uint32_t *out_got) {
  EXT4_RAW_INODE ri;
  if (!out_got) return 0;
  *out_got = 0u;
  if (!LoadInode(fs, ino, &ri)) return 0;
  if ((ri.Mode & EXT4_S_IFMT) != EXT4_S_IFREG) return 0;
  return ReadInodeRange(fs, &ri, offset, buf, len, out_got);
}

int MtkExt4RoListDir(MTK_EXT4_RO_FS *fs,
                     uint32_t dir_ino,
                     MTK_EXT4_DIR_CB cb,
                     void *cb_ctx) {
  EXT4_RAW_INODE ri;
  uint64_t pos = 0ULL;

  if (!fs || !fs->Mounted || !cb) return 0;
  if (!LoadInode(fs, dir_ino, &ri)) return 0;
  if ((ri.Mode & EXT4_S_IFMT) != EXT4_S_IFDIR) return 0;

  while (pos < ri.Size) {
    uint32_t lblk = (uint32_t)(pos / MTK_EXT4_RO_BLOCK_BYTES);
    uint64_t pblk = 0ULL;
    uint32_t blk_valid = MTK_EXT4_RO_BLOCK_BYTES;
    uint32_t off = 0u;
    const uint8_t *bdata;

    if (ri.Size - pos < (uint64_t)blk_valid) blk_valid = (uint32_t)(ri.Size - pos);
    if (blk_valid < 8u) break;

    if (ri.Flags & EXT4_EXTENTS_FL) {
      if (!MapExtentBlock(fs, ri.IBlock, 60u, lblk, 0u, &pblk)) return 0;
    } else {
      if (!MapIndirectBlock(fs, &ri, lblk, &pblk)) return 0;
    }
    if (pblk == 0ULL) {
      pos += blk_valid;
      continue;
    }
    bdata = GetBlock(fs, pblk);
    if (!bdata) return 0;

    while (off + 8u <= blk_valid) {
      uint32_t d_ino   = rd32(bdata + off + 0u);
      uint16_t rec_len = rd16(bdata + off + 4u);
      uint8_t  nlen    = bdata[off + 6u];
      uint8_t  ftype   = bdata[off + 7u];
      if (rec_len < 8u || off + rec_len > blk_valid) break;

      if (d_ino != 0u && nlen > 0u && (uint32_t)8u + nlen <= rec_len) {
        char name[256];
        uint32_t tick_before;
        int is_dir = 0;
        mem_copy(name, bdata + off + 8u, nlen);
        name[nlen] = 0;
        if (!(nlen == 1u && name[0] == '.') &&
            !(nlen == 2u && name[0] == '.' && name[1] == '.')) {
          tick_before = fs->CacheTick;
          if (ftype == EXT4_FT_DIR) {
            is_dir = 1;
          } else if (ftype == 0u) {
            MTK_EXT4_STAT st;
            if (MtkExt4RoStatInode(fs, d_ino, &st)) is_dir = st.IsDir;
          }
          if (!cb(cb_ctx, name, d_ino, is_dir)) {
            return 1;
          }
          /* Re-acquire block pointer if callback evicted LRU slots. */
          if (fs->CacheTick != tick_before) {
            bdata = GetBlock(fs, pblk);
            if (!bdata) return 0;
          }
        }
      }
      off += rec_len;
    }
    pos += blk_valid;
  }
  return 1;
}

typedef struct _DIR_FIND_CTX {
  const char *Target;
  uint32_t    TargetLen;
  uint32_t    ExactIno;
  uint32_t    CiIno;
} DIR_FIND_CTX;

static int DirFindCb(void *vctx, const char *name, uint32_t ino, int is_dir) {
  DIR_FIND_CTX *c = (DIR_FIND_CTX *)vctx;
  uint32_t nlen = 0u;
  (void)is_dir;
  while (name[nlen]) ++nlen;
  if (str_eq_len(name, nlen, c->Target, c->TargetLen, 0)) {
    c->ExactIno = ino;
    return 0; /* exact match: stop immediately */
  }
  if (c->CiIno == 0u && str_eq_len(name, nlen, c->Target, c->TargetLen, 1)) {
    c->CiIno = ino;
  }
  return 1;
}

int MtkExt4RoLookup(MTK_EXT4_RO_FS *fs, const char *path, MTK_EXT4_STAT *out) {
  uint32_t cur_ino = EXT4_ROOT_INO;
  const char *p = path;

  if (!fs || !fs->Mounted || !path || !out) return 0;

  while (*p) {
    const char *seg;
    uint32_t seglen = 0u;
    DIR_FIND_CTX fc;

    while (*p == '/' || *p == '\\') ++p;
    if (!*p) break;
    seg = p;
    while (*p && *p != '/' && *p != '\\') { ++p; ++seglen; }
    if (seglen == 1u && seg[0] == '.') continue;
    if (seglen == 2u && seg[0] == '.' && seg[1] == '.') return 0; /* deny traversal */

    fc.Target    = seg;
    fc.TargetLen = seglen;
    fc.ExactIno  = 0u;
    fc.CiIno     = 0u;
    if (!MtkExt4RoListDir(fs, cur_ino, DirFindCb, &fc)) return 0;
    cur_ino = fc.ExactIno ? fc.ExactIno : fc.CiIno;
    if (cur_ino == 0u) return 0;
  }

  return MtkExt4RoStatInode(fs, cur_ino, out);
}
