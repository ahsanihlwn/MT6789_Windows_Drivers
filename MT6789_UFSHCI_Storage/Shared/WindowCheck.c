/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Strict current-board GPT contract and overflow-safe userdata translation.
 * No repair or write operation exists.
 */
#include "UserdataWindow.h"
static MTK_U32 L32(const MTK_U8 *P) {return P[0]|((MTK_U32)P[1]<<8)|((MTK_U32)P[2]<<16)|((MTK_U32)P[3]<<24);}
static MTK_U64 L64(const MTK_U8 *P) {return L32(P)|((MTK_U64)L32(P+4)<<32);}
static int Same(const MTK_U8 *A,const MTK_U8 *B,unsigned N) {while(N--) if(*A++!=*B++) return 0;return 1;}
static MTK_U32 Crc(const MTK_U8 *P,unsigned N,int Header) {
  MTK_U32 C=~0U;unsigned I,J;
  for(I=0;I<N;++I) {C^=(Header && I>=16 && I<20)?0:P[I];for(J=0;J<8;++J) C=(C>>1)^(0xedb88320U&-(C&1));}
  return ~C;
}
static int Name(const MTK_U8 *P,const char *S) {
  unsigned I;for(I=0;I<36;++I) {
    if(!*S) return P[I*2]==0 && P[I*2+1]==0;
    if(P[I*2]!=(MTK_U8)*S++ || P[I*2+1]) return 0;
  }
  return 0;
}
int MtkUfshciUserdataHeader(const MTK_U8 *H,MTK_U64 At,MTK_U64 *Array) {
  static const MTK_U8 Magic[8]={'E','F','I',' ','P','A','R','T'};MTK_U64 A;
  if(!H || !Array || (At!=1 && At!=MTK_UFSHCI_PHYSICAL_BLOCKS-1) || !Same(H,Magic,8) ||
     L32(H+8)!=0x10000 || L32(H+12)!=92 || L32(H+20) ||
     L64(H+24)!=At || L64(H+32)!=(At==1?MTK_UFSHCI_PHYSICAL_BLOCKS-1:1) ||
     L64(H+40)!=34 || L64(H+48)!=62506999 ||
     L32(H+80)!=62 || L32(H+84)!=128 || L32(H+88)!=0xc1e7fb66U ||
     Crc(H,92,1)!=L32(H+16)) return 0;
  A=L64(H+72);
  if((At==1 && A!=2) || (At!=1 && A!=62507000)) return 0;
  *Array=A;return 1;
}
int MtkUfshciUserdataTables(const MTK_U8 *P,const MTK_U8 *B,const MTK_U8 *PA,const MTK_U8 *BA) {
  MTK_U64 A;unsigned I,Found=0,Protected=0;
  static const char *Names[]={"flashinfo","nvcfg","nvdata","nvram","otp","persist","proinfo","protect1","protect2"};
  if(!PA || !BA || !MtkUfshciUserdataHeader(P,1,&A) ||
     !MtkUfshciUserdataHeader(B,MTK_UFSHCI_PHYSICAL_BLOCKS-1,&A) || !Same(P+56,B+56,16) ||
     !Same(PA,BA,62*128) || Crc(PA,62*128,0)!=0xc1e7fb66U) return 0;
  for(I=0;I<62;++I) {
    const MTK_U8 *E=PA+I*128;MTK_U64 First=L64(E+32),Last=L64(E+40);unsigned J;
    if(First>Last || Last>=MTK_UFSHCI_PHYSICAL_BLOCKS) return 0;
    if(Name(E+56,"userdata")) {
      if(First!=MTK_UFSHCI_USERDATA_FIRST || Last!=MTK_UFSHCI_USERDATA_LAST || Found++) return 0;
    } else if(First<=MTK_UFSHCI_USERDATA_LAST && Last>=MTK_UFSHCI_USERDATA_FIRST) return 0;
    for(J=0;J<9;++J) if(Name(E+56,Names[J])) {
      if(Protected&(1U<<J)) return 0;Protected|=1U<<J;
      if(First<=MTK_UFSHCI_USERDATA_LAST && Last>=MTK_UFSHCI_USERDATA_FIRST) return 0;
    }
  }
  return Found==1 && Protected==511;
}
int MtkUfshciUserdataTranslate(MTK_U64 Lba,MTK_U64 Count,MTK_U64 *Physical) {
  if(!Physical || !Count || Lba>=MTK_UFSHCI_USERDATA_BLOCKS || Count>MTK_UFSHCI_USERDATA_BLOCKS-Lba) return 0;
  *Physical=MTK_UFSHCI_USERDATA_FIRST+Lba;return 1;
}
