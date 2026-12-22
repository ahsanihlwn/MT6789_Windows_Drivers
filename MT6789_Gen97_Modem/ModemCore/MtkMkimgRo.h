/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding MediaTek MKIMG (0x58881688 / 0x58891689) partition reader.
 * Dynamically locates sub-images such as "md1drdi" directly inside md1img_a/b
 * on physical UFS (matching stock Android ccci_rpcd:ccci_prepare_drdi_info).
 */
#ifndef MTK_MKIMG_RO_H_
#define MTK_MKIMG_RO_H_

#include <stdint.h>

#define MTK_MKIMG_MAGIC1      0x58881688U
#define MTK_MKIMG_MAGIC2      0x58891689U
#define MTK_MKIMG_BLOCK_BYTES 4096U

/* Block-reader callback: reads `count` 4096-byte blocks from `lba` into `buf`.
 * Returns 1 on success, 0 on failure. */
typedef int (*MTK_MKIMG_READ_BLOCKS_FN)(void *ctx, uint64_t lba, uint32_t count, void *buf);

typedef struct _MTK_MKIMG_ENTRY_INFO {
  uint64_t DataOffset;
  uint32_t DataSize;
  uint32_t HdrSize;
  char     Name[36];
} MTK_MKIMG_ENTRY_INFO;

/* Walk the MKIMG chain in a partition of `part_bytes` and locate entry `name`.
 * `scratch_4k` MUST point to a caller-provided 4096-byte buffer (keeps stack
 * usage minimal for ARM64 kernel mode with zero __chkstk). */
int MtkMkimgRoFind(MTK_MKIMG_READ_BLOCKS_FN read_fn,
                   void *ctx,
                   uint64_t part_bytes,
                   const char *target_name,
                   uint8_t *scratch_4k,
                   MTK_MKIMG_ENTRY_INFO *out_info);

/* Read `len` bytes from `byte_off` in the partition into `out_buf` using
 * `scratch_4k` for unaligned head/tail blocks. */
int MtkMkimgRoReadRange(MTK_MKIMG_READ_BLOCKS_FN read_fn,
                        void *ctx,
                        uint64_t part_bytes,
                        uint64_t byte_off,
                        uint8_t *out_buf,
                        uint32_t len,
                        uint8_t *scratch_4k);

#endif /* MTK_MKIMG_RO_H_ */
