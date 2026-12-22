/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Shared strictly READ-ONLY allowlisted UFS GPT partition IOCTL contract.
 * Exposes read-only access ONLY to modem/NVRAM/firmware partitions
 * (nvdata, protect1, protect2, md1img_a/b, nvram, nvcfg, proinfo) so Windows
 * modem drivers read device-native IMEI, RF calibration, and DRDI directly
 * from physical UFS storage just like Android — with ZERO write path.
 */
#ifndef MTK_UFS_RO_IOCTL_H_
#define MTK_UFS_RO_IOCTL_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif
#include <stdint.h>

#define MTK_UFS_RO_NT_DEVICE_NAME   L"\\Device\\MtkUfshciRoPart"
#define MTK_UFS_RO_DOS_DEVICE_NAME  L"\\DosDevices\\MtkUfshciRoPart"
#define MTK_UFS_RO_KM_OPEN_PATH     L"\\??\\MtkUfshciRoPart"
#define MTK_UFS_RO_USER_DEVICE_PATH "\\\\.\\MtkUfshciRoPart"

#define FILE_DEVICE_MTK_UFS_RO      0x805AU

/* Strictly FILE_READ_ACCESS; zero write IOCTLs exist. */
#define IOCTL_MTK_UFS_RO_QUERY_PART \
  CTL_CODE(FILE_DEVICE_MTK_UFS_RO, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_UFS_RO_READ_BLOCKS \
  CTL_CODE(FILE_DEVICE_MTK_UFS_RO, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS)

#define MTK_UFS_RO_ABI_VERSION      1U
#define MTK_UFS_RO_BLOCK_BYTES      4096U
#define MTK_UFS_RO_MAX_READ_BLOCKS  32U

/* Allowlisted read-only UFS LU2 GPT partition IDs (1-based). */
#define MTK_UFS_RO_PART_NVDATA      1U
#define MTK_UFS_RO_PART_PROTECT1    2U
#define MTK_UFS_RO_PART_PROTECT2    3U
#define MTK_UFS_RO_PART_MD1IMG_A    4U
#define MTK_UFS_RO_PART_MD1IMG_B    5U
#define MTK_UFS_RO_PART_NVRAM       6U
#define MTK_UFS_RO_PART_NVCFG       7U
#define MTK_UFS_RO_PART_PROINFO     8U
#define MTK_UFS_RO_PART_COUNT       8U

typedef struct _MTK_UFS_RO_QUERY_REQ {
  uint32_t PartId;
} MTK_UFS_RO_QUERY_REQ;

typedef struct _MTK_UFS_RO_PART_INFO {
  uint32_t Version;
  uint32_t PartId;
  uint32_t Present;
  uint32_t BlockBytes;
  uint64_t FirstLba;
  uint64_t BlockCount;
  uint64_t PartitionBytes;
  char     Name[16];
} MTK_UFS_RO_PART_INFO;

typedef struct _MTK_UFS_RO_READ_REQ {
  uint32_t PartId;
  uint32_t BlockCount;
  uint64_t RelLba;
} MTK_UFS_RO_READ_REQ;

#endif /* MTK_UFS_RO_IOCTL_H_ */
