/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding strictly READ-ONLY ext4 filesystem reader for MT6789 UFS
 * nvdata / protect1 / protect2 modem partitions.
 * Zero write paths exist anywhere in this module.
 */
#ifndef MTK_EXT4_RO_H_
#define MTK_EXT4_RO_H_

#include <stdint.h>
#include <stddef.h>

#define MTK_EXT4_RO_BLOCK_BYTES 4096U
#define MTK_EXT4_RO_CACHE_SLOTS 64U

/* Block-reader callback: reads `count` 4096-byte blocks starting at `lba`
 * (relative to partition start) into `buf`. Returns 1 on success, 0 on error. */
typedef int (*MTK_EXT4_READ_BLOCKS_FN)(void *ctx, uint64_t lba, uint32_t count, void *buf);

typedef struct _MTK_EXT4_CACHE_SLOT {
  uint64_t Block;
  uint32_t Lru;
  int      Valid;
  uint8_t  Data[MTK_EXT4_RO_BLOCK_BYTES];
} MTK_EXT4_CACHE_SLOT;

typedef struct _MTK_EXT4_RO_FS {
  MTK_EXT4_READ_BLOCKS_FN ReadBlocks;
  void     *Ctx;
  uint64_t  PartitionBytes;
  uint64_t  PartitionBlocks;
  uint32_t  BlockSize;
  uint32_t  InodesCount;
  uint64_t  BlocksCount;
  uint32_t  BlocksPerGroup;
  uint32_t  InodesPerGroup;
  uint32_t  GroupCount;
  uint32_t  InodeSize;
  uint32_t  DescSize;
  uint32_t  Incompat;
  uint64_t  GdtByteOffset;
  int       Mounted;
  uint32_t  CacheTick;
  MTK_EXT4_CACHE_SLOT Cache[MTK_EXT4_RO_CACHE_SLOTS];
} MTK_EXT4_RO_FS;

typedef struct _MTK_EXT4_STAT {
  uint32_t Ino;
  uint64_t Size;
  int      IsDir;
  int      IsReg;
} MTK_EXT4_STAT;

/* Directory entry callback: return 1 to continue, 0 to stop early. */
typedef int (*MTK_EXT4_DIR_CB)(void *ctx, const char *name, uint32_t ino, int is_dir);

/* Mount and validate an ext4 volume (strictly read-only). */
int MtkExt4RoMount(MTK_EXT4_RO_FS *fs,
                   MTK_EXT4_READ_BLOCKS_FN read_fn,
                   void *ctx,
                   uint64_t partition_bytes);

/* Stat an inode directly. */
int MtkExt4RoStatInode(MTK_EXT4_RO_FS *fs, uint32_t ino, MTK_EXT4_STAT *out);

/* Resolve a slash/backslash-separated path (e.g. "md/NVRAM/NVD_IMEI/LD0B_001")
 * starting from root inode 2. Tries exact match first, then ASCII
 * case-insensitive fallback. Returns 1 if found, 0 if not found. */
int MtkExt4RoLookup(MTK_EXT4_RO_FS *fs, const char *path, MTK_EXT4_STAT *out);

/* Read up to `len` bytes from regular file `ino` starting at `offset`.
 * Returns 1 on success (with `*out_got` bytes read), 0 on I/O or format error. */
int MtkExt4RoReadFile(MTK_EXT4_RO_FS *fs,
                      uint32_t ino,
                      uint64_t offset,
                      uint8_t *buf,
                      uint32_t len,
                      uint32_t *out_got);

/* Iterate directory entries (excluding "." and "..") of directory inode `dir_ino`.
 * Returns 1 on success, 0 on error. */
int MtkExt4RoListDir(MTK_EXT4_RO_FS *fs,
                     uint32_t dir_ino,
                     MTK_EXT4_DIR_CB cb,
                     void *cb_ctx);

#endif /* MTK_EXT4_RO_H_ */
