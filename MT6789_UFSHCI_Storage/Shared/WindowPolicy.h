/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_WINDOW_POLICY_H
#define MTK_UFSHCI_WINDOW_POLICY_H
#include "RamScsi.h"
#include "UserdataWindow.h"
#define MTK_UFSHCI_WINDOW_FIRST ((MTK_U32)MTK_UFSHCI_USERDATA_FIRST)
#define MTK_UFSHCI_WINDOW_LAST ((MTK_U32)MTK_UFSHCI_USERDATA_LAST)
#define MTK_UFSHCI_WINDOW_BLOCKS (MTK_UFSHCI_WINDOW_LAST-MTK_UFSHCI_WINDOW_FIRST+1U)
typedef struct {MTK_U64 Bytes;MTK_U32 First,Blocks;} MTK_UFSHCI_WINDOW_VIEW;
int MtkUfshciWindowDecode(const MTK_U8 *Head,MTK_U32 HeadBytes,const MTK_U8 *Tail,MTK_U32 TailBytes,MTK_UFSHCI_WINDOW_VIEW *View);
int MtkUfshciWindowRange(const MTK_UFSHCI_WINDOW_VIEW *View,MTK_U64 Offset,MTK_U32 Bytes,
                   MTK_U32 *PhysicalLba,MTK_U32 *Blocks);
#endif
