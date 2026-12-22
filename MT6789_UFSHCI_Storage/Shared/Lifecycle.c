/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Lifecycle.h"
int MtkUfshciRoQuiesce(MTK_UFSHCI_RO_LIFE *S,const MTK_UFSHCI_RO_MMIO *I) {
  if(S->Unsafe) return 0;
  if(!S->Swapped) return 1;
  I->Write(I->Context,0x24,0);
  /* Ordinary D0 exit: idle lists can stop without destroying the link/HCE. */
  if(!I->Read(I->Context,0x58) && !I->Read(I->Context,0x78)) {
    I->Write(I->Context,0x60,0);I->Write(I->Context,0x80,0);
    if(I->Wait(I->Context,0x60,1,0,1000) && I->Wait(I->Context,0x80,1,0,1000)) {
      S->Swapped=0;return 1;
    }
  }
  /* An outstanding/timed-out DMA requires HCE abort, then a firmware reboot.
   * If abort is unacknowledged the WDM allocation and DMA adapter MUST remain
   * allocated, independently of WDF device-object disposal. */
  S->Terminal=1;I->Write(I->Context,0x60,0);I->Write(I->Context,0x80,0);
  I->Write(I->Context,0x34,0);
  if(I->Wait(I->Context,0x34,1,0,1000)) {S->Swapped=0;return 1;}
  S->Unsafe=1;return 0;
}
int MtkUfshciRoMayFree(const MTK_UFSHCI_RO_LIFE *S) {return !S->Swapped && !S->Unsafe;}
