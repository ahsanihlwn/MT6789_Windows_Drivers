/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_USER_SCSI_H
#define MTK_UFSHCI_USER_SCSI_H
#include "RamScsi.h"
typedef int (*MTK_UFSHCI_USER_WRITE)(void *,MTK_U64,const void *,MTK_U32);
typedef struct {MTK_UFSHCI_RAM_MEDIUM Base;MTK_UFSHCI_USER_WRITE Write;} MTK_UFSHCI_USER_MEDIUM;
int MtkUfshciUserIsWrite(MTK_U8);
MTK_UFSHCI_RAM_RESULT MtkUfshciUserScsi(const MTK_UFSHCI_USER_MEDIUM *,const MTK_U8 *,MTK_U32,void *,MTK_U32);
/* Write must be durable before returning success. It is not a queued cache. */
#endif
