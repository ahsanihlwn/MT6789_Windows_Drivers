/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_RO_LIFECYCLE_H
#define MTK_UFSHCI_RO_LIFECYCLE_H
typedef struct { unsigned Swapped,Terminal,Unsafe; } MTK_UFSHCI_RO_LIFE;
typedef struct {
  void *Context;
  unsigned (*Read)(void *,unsigned);
  void (*Write)(void *,unsigned,unsigned);
  int (*Wait)(void *,unsigned,unsigned,unsigned,unsigned);
} MTK_UFSHCI_RO_MMIO;
/* No callbacks survive this synchronous call. No media commands or resets. */
int MtkUfshciRoQuiesce(MTK_UFSHCI_RO_LIFE *State,const MTK_UFSHCI_RO_MMIO *Io);
int MtkUfshciRoMayFree(const MTK_UFSHCI_RO_LIFE *State);
#endif
