/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_USERDATA_WINDOW_H
#define MTK_UFSHCI_USERDATA_WINDOW_H
#include "BootInfo.h"
#define MTK_UFSHCI_USERDATA_FIRST 2717696ULL
#define MTK_UFSHCI_USERDATA_LAST 62502903ULL
#define MTK_UFSHCI_USERDATA_BLOCKS (MTK_UFSHCI_USERDATA_LAST-MTK_UFSHCI_USERDATA_FIRST+1)
#define MTK_UFSHCI_PHYSICAL_BLOCKS 62507008ULL
int MtkUfshciUserdataHeader(const MTK_U8 *Header,MTK_U64 At,MTK_U64 *ArrayLba);
int MtkUfshciUserdataTables(const MTK_U8 *Primary,const MTK_U8 *Backup,
                      const MTK_U8 *PrimaryArray,const MTK_U8 *BackupArray);
int MtkUfshciUserdataTranslate(MTK_U64 Lba,MTK_U64 Count,MTK_U64 *Physical);
#endif
