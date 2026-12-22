/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_UFS_READ_WIRE_H
#define MTK_UFSHCI_UFS_READ_WIRE_H
#include "BootInfo.h"
#define MTK_UFSHCI_CMD_BYTES 272
#define MTK_UFSHCI_RESPONSE_OFFSET 128
/* Only a fixed allow-list of non-writing SCSI commands, always on user LUN2. */
int MtkUfshciReadCommand(MTK_U8 Trd[32],MTK_U8 Command[MTK_UFSHCI_CMD_BYTES],
  const MTK_U8 Cdb[16],MTK_U8 Tag,MTK_U64 CommandBus,MTK_U64 DataBus,MTK_U32 Bytes);
/* 1 = exact GOOD; 0 = failed/malformed/short; -1 = validated unit attention. */
int MtkUfshciReadResponse(const MTK_U8 Trd[32],const MTK_U8 Response[64],
  MTK_U8 Tag,MTK_U8 *SenseKey);
#endif
