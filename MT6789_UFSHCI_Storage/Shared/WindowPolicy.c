/* SPDX-License-Identifier: BSD-2-Clause-Patent; shared EFI/Windows GPT guard. */
#include "WindowPolicy.h"
int MtkUfshciWindowDecode(const MTK_U8 *H,MTK_U32 Hn,const MTK_U8 *T,MTK_U32 Tn,MTK_UFSHCI_WINDOW_VIEW *V) {
  if(!H || !T || !V || Hn!=16384 || Tn!=32768 ||
     !MtkUfshciUserdataTables(H+4096,T+7*4096,H+8192,T)) return 0;
  V->First=MTK_UFSHCI_WINDOW_FIRST;V->Blocks=MTK_UFSHCI_WINDOW_BLOCKS;V->Bytes=(MTK_U64)MTK_UFSHCI_WINDOW_BLOCKS*4096;return 1;
}
int MtkUfshciWindowRange(const MTK_UFSHCI_WINDOW_VIEW *V,MTK_U64 O,MTK_U32 N,MTK_U32 *L,MTK_U32 *B) {
  MTK_U64 Physical;
  if(!V || !L || !B || V->First!=MTK_UFSHCI_WINDOW_FIRST || V->Blocks!=MTK_UFSHCI_WINDOW_BLOCKS ||
     V->Bytes!=(MTK_U64)MTK_UFSHCI_WINDOW_BLOCKS*4096 || !N || N>131072 || (O&4095) || (N&4095) ||
     O>=V->Bytes || N>V->Bytes-O || !MtkUfshciUserdataTranslate(O/4096,N/4096,&Physical)) return 0;
  *L=(MTK_U32)Physical;*B=N/4096;return 1;
}
