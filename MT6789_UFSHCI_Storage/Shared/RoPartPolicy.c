/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Freestanding allowlisted read-only UFS GPT partition table decoder &
 * overflow-safe LBA translator. Strictly read-only: zero write helpers exist.
 */
#include "RoPartPolicy.h"

static const char *const kRoAllowlist[MTK_UFS_RO_POLICY_PART_MAX] = {
  "nvdata",
  "protect1",
  "protect2",
  "md1img_a",
  "md1img_b",
  "nvram",
  "nvcfg",
  "proinfo"
};

static MTK_U32 RdLe32(const MTK_U8 *P) {
  return (MTK_U32)P[0] | ((MTK_U32)P[1] << 8) | ((MTK_U32)P[2] << 16) | ((MTK_U32)P[3] << 24);
}

static MTK_U64 RdLe64(const MTK_U8 *P) {
  return (MTK_U64)RdLe32(P) | ((MTK_U64)RdLe32(P + 4) << 32);
}

static int MatchUtf16Name(const MTK_U8 *EntryName, const char *Ascii) {
  unsigned i;
  for (i = 0; i < 36; ++i) {
    if (!Ascii[i]) {
      return EntryName[i * 2] == 0 && EntryName[i * 2 + 1] == 0;
    }
    if (EntryName[i * 2] != (MTK_U8)Ascii[i] || EntryName[i * 2 + 1] != 0) {
      return 0;
    }
  }
  return 0;
}

int MtkUfshciRoPartDecode(const MTK_U8 *PrimaryHeader,
                          const MTK_U8 *PrimaryArray,
                          MTK_U32 ArrayBytes,
                          MTK_U64 PhysicalBlocks,
                          MTK_UFSHCI_RO_PART_TABLE *Out) {
  static const MTK_U8 kSig[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
  MTK_U32 count, esz, maxEntries, i, j, found = 0;

  if (!Out) return 0;
  for (i = 0; i < (MTK_U32)sizeof(*Out); ++i) {
    ((MTK_U8 *)Out)[i] = 0;
  }
  if (!PrimaryHeader || !PrimaryArray || ArrayBytes < 128U ||
      PhysicalBlocks < 64ULL || PhysicalBlocks > 0xFFFFFFFFULL) {
    return 0;
  }
  for (i = 0; i < 8U; ++i) {
    if (PrimaryHeader[i] != kSig[i]) return 0;
  }
  count = RdLe32(PrimaryHeader + 80);
  esz   = RdLe32(PrimaryHeader + 84);
  if (esz != 128U || count == 0U) return 0;
  maxEntries = ArrayBytes / 128U;
  if (count > maxEntries) count = maxEntries;

  for (i = 0; i < count; ++i) {
    const MTK_U8 *e = PrimaryArray + i * 128U;
    MTK_U64 first = RdLe64(e + 32);
    MTK_U64 last  = RdLe64(e + 40);
    if (first == 0ULL || first > last || last >= PhysicalBlocks) continue;

    for (j = 0; j < MTK_UFS_RO_POLICY_PART_MAX; ++j) {
      if (MatchUtf16Name(e + 56, kRoAllowlist[j])) {
        if (Out->Parts[j].Present) {
          /* Reject duplicate allowlisted partition entries */
          Out->Valid = 0;
          return 0;
        }
        Out->Parts[j].Present  = 1U;
        Out->Parts[j].FirstLba = first;
        Out->Parts[j].LastLba  = last;
        Out->Parts[j].Blocks   = (last - first) + 1ULL;
        ++found;
        break;
      }
    }
  }

  if (found == 0U) return 0;
  Out->PhysicalBlocks = (MTK_U32)PhysicalBlocks;
  Out->Valid = 1U;
  return 1;
}

int MtkUfshciRoPartQuery(const MTK_UFSHCI_RO_PART_TABLE *Table,
                         MTK_U32 PartId,
                         MTK_UFSHCI_RO_PART_ENTRY *OutEntry,
                         const char **OutName) {
  MTK_U32 idx;
  if (!Table || !Table->Valid || PartId < 1U || PartId > MTK_UFS_RO_POLICY_PART_MAX) {
    return 0;
  }
  idx = PartId - 1U;
  if (OutEntry) *OutEntry = Table->Parts[idx];
  if (OutName) *OutName = kRoAllowlist[idx];
  return Table->Parts[idx].Present ? 1 : 0;
}

int MtkUfshciRoPartTranslate(const MTK_UFSHCI_RO_PART_TABLE *Table,
                             MTK_U32 PartId,
                             MTK_U64 RelLba,
                             MTK_U32 BlockCount,
                             MTK_U32 *OutPhysicalLba) {
  const MTK_UFSHCI_RO_PART_ENTRY *e;
  MTK_U64 phys;

  if (!Table || !Table->Valid || !OutPhysicalLba ||
      PartId < 1U || PartId > MTK_UFS_RO_POLICY_PART_MAX ||
      BlockCount == 0U || BlockCount > MTK_UFS_RO_POLICY_MAX_BLOCKS) {
    return 0;
  }
  e = &Table->Parts[PartId - 1U];
  if (!e->Present || e->Blocks == 0ULL) return 0;
  if (RelLba >= e->Blocks) return 0;
  if ((MTK_U64)BlockCount > e->Blocks - RelLba) return 0;

  phys = e->FirstLba + RelLba;
  if (phys < e->FirstLba || phys > e->LastLba) return 0;
  if ((MTK_U64)BlockCount - 1ULL > e->LastLba - phys) return 0;
  if (phys + (MTK_U64)BlockCount > (MTK_U64)Table->PhysicalBlocks) return 0;

  *OutPhysicalLba = (MTK_U32)phys;
  return 1;
}
