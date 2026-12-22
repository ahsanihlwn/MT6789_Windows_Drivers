/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_RAM_SCSI_H
#define MTK_UFSHCI_RAM_SCSI_H
typedef unsigned char MTK_U8;
typedef unsigned int MTK_U32;
typedef unsigned long long MTK_U64;
typedef int (*MTK_UFSHCI_RAM_READ)(void *,MTK_U64,void *,MTK_U32);
typedef struct {
  MTK_U64 Bytes;
  MTK_U32 Sector;
  MTK_UFSHCI_RAM_READ Read;
  void *Context;
} MTK_UFSHCI_RAM_MEDIUM;
typedef struct {
  MTK_U32 Transferred;
  MTK_U8 Status,Key,Asc,Ascq;
} MTK_UFSHCI_RAM_RESULT;
MTK_UFSHCI_RAM_RESULT MtkUfshciRamScsi(const MTK_UFSHCI_RAM_MEDIUM *,const MTK_U8 *,MTK_U32,
                         void *,MTK_U32);
#endif
