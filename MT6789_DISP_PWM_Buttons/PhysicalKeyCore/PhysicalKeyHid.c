/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "PhysicalKeyHid.h"

void MtkHidButtonsInit(MTK_DISP_HID_BUTTONS *state) {
 unsigned i;if(!state)return;
 for(i=0;i<3;i++){state->key[i].candidate=0;state->key[i].stable=0;
  state->key[i].count=0;state->key[i].armed=0;}
}
MTK_DISP_HID_EVENTS MtkHidButtonsSample(MTK_DISP_HID_BUTTONS *state,unsigned pressed) {
 MTK_DISP_HID_EVENTS out={0,0,0};unsigned i;
 if(!state)return out;
 for(i=0;i<3;i++){
  MTK_DISP_HID_KEY *k=&state->key[i];unsigned sample=(pressed>>i)&1U;
  if(k->candidate!=sample){k->candidate=(unsigned char)sample;k->count=1;}
  else if(k->count<5)k->count++;
  /* Qualify press faster; require a longer stable release before rearming. */
  if(k->count<(sample?3:5))continue;
  if(!sample){
   if(k->stable&&k->armed&&i==0)out.power_release=1;
   k->stable=0;k->armed=1;
  }else if(!k->stable){
   k->stable=1;
   if(k->armed){if(i==1)out.volume_up=1;if(i==2)out.volume_down=1;}
  }
 }
 return out;
}
