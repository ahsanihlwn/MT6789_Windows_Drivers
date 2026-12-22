/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding allowlisted read-only UFS GPT partition table decoder &
 * overflow-safe LBA translator. Strictly read-only: zero write helpers exist.
 */
#ifndef MTK_UFSHCI_RO_PART_POLICY_H_
#define MTK_UFSHCI_RO_PART_POLICY_H_

#include "BootInfo.h"

#define MTK_UFS_RO_POLICY_BLOCK_BYTES 4096U
#define MTK_UFS_RO_POLICY_MAX_BLOCKS  32U
#define MTK_UFS_RO_POLICY_PART_MAX    8U

typedef struct _MTK_UFSHCI_RO_PART_ENTRY {
  MTK_U32 Present;
  MTK_U32 Reserved;
  MTK_U64 FirstLba;
  MTK_U64 LastLba;
  MTK_U64 Blocks;
} MTK_UFSHCI_RO_PART_ENTRY;

typedef struct _MTK_UFSHCI_RO_PART_TABLE {
  MTK_U32 Valid;
  MTK_U32 PhysicalBlocks;
  MTK_UFSHCI_RO_PART_ENTRY Parts[MTK_UFS_RO_POLICY_PART_MAX];
} MTK_UFSHCI_RO_PART_TABLE;

/* Decode allowlisted read-only partitions from an already CRC-verified
 * primary GPT header (LBA 1, 4096 B) and primary GPT entry array (LBA 2..3,
 * 8192 B = up to 64 128-byte entries). Returns 1 if at least one allowlisted
 * partition was decoded cleanly, 0 otherwise. */
int MtkUfshciRoPartDecode(const MTK_U8 *PrimaryHeader,
                          const MTK_U8 *PrimaryArray,
                          MTK_U32 ArrayBytes,
                          MTK_U64 PhysicalBlocks,
                          MTK_UFSHCI_RO_PART_TABLE *Out);

/* Lookup allowlisted partition metadata by 1-based PartId (1..8). */
int MtkUfshciRoPartQuery(const MTK_UFSHCI_RO_PART_TABLE *Table,
                         MTK_U32 PartId,
                         MTK_UFSHCI_RO_PART_ENTRY *OutEntry,
                         const char **OutName);

/* Overflow-safe read-only relative-to-physical LBA translation. */
int MtkUfshciRoPartTranslate(const MTK_UFSHCI_RO_PART_TABLE *Table,
                             MTK_U32 PartId,
                             MTK_U64 RelLba,
                             MTK_U32 BlockCount,
                             MTK_U32 *OutPhysicalLba);

#endif /* MTK_UFSHCI_RO_PART_POLICY_H_ */
