/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Separate userdata writer. The production immutable SCSI engine is unchanged.
 * No FORMAT/UNMAP/WRITE SAME/vendor/raw passthrough implementation exists.
 */
#include "UserScsi.h"
#include "WindowPolicy.h"
static MTK_UFSHCI_RAM_RESULT Bad(MTK_U8 Key,MTK_U8 Asc) {
  MTK_UFSHCI_RAM_RESULT R={0,2,Key,Asc,0};return R;
}
static MTK_U32 B16(const MTK_U8 *P) {return ((MTK_U32)P[0]<<8)|P[1];}
static MTK_U32 B32(const MTK_U8 *P) {return ((MTK_U32)P[0]<<24)|((MTK_U32)P[1]<<16)|((MTK_U32)P[2]<<8)|P[3];}
static MTK_U64 B64(const MTK_U8 *P) {return ((MTK_U64)B32(P)<<32)|B32(P+4);}
int MtkUfshciUserIsWrite(MTK_U8 Op) {return Op==0x0a || Op==0x2a || Op==0xaa || Op==0x8a;}
MTK_UFSHCI_RAM_RESULT MtkUfshciUserScsi(const MTK_UFSHCI_USER_MEDIUM *M,const MTK_U8 *C,MTK_U32 Cl,
  void *Data,MTK_U32 Available) {
  MTK_U64 Lba=0;MTK_U32 Count=0,Bytes;MTK_UFSHCI_RAM_RESULT R={0,0,0,0,0};
  if(!M || !C || !Cl || Cl>16 || M->Base.Sector!=4096 ||
     M->Base.Bytes!=(MTK_U64)MTK_UFSHCI_WINDOW_BLOCKS*4096 || !M->Base.Read) return Bad(5,0x24);
  if(!MtkUfshciUserIsWrite(C[0]) || !M->Write) {
    R=MtkUfshciRamScsi(&M->Base,C,Cl,Data,Available);
    if(M->Write && !R.Status && Data) {
      if(C[0]==0x1a && R.Transferred>2) ((MTK_U8 *)Data)[2]&=0x7f;
      if(C[0]==0x5a && R.Transferred>3) ((MTK_U8 *)Data)[3]&=0x7f;
    }
    return R;
  }
  switch(C[0]) {
    case 0x0a:
      if(Cl<6 || (C[1]&0xe0) || C[5]) return Bad(5,0x24);
      Lba=((MTK_U32)(C[1]&31)<<16)|B16(C+2);Count=C[4]?C[4]:256;break;
    case 0x2a:
      if(Cl<10 || (C[1]&~0x18U) || C[6] || C[9]) return Bad(5,0x24);
      Lba=B32(C+2);Count=B16(C+7);break;
    case 0xaa:
      if(Cl<12 || (C[1]&~0x18U) || C[10] || C[11]) return Bad(5,0x24);
      Lba=B32(C+2);Count=B32(C+6);break;
    default:
      if(Cl<16 || (C[1]&~0x18U) || C[14] || C[15]) return Bad(5,0x24);
      Lba=B64(C+2);Count=B32(C+10);break;
  }
  if(!Count) return Available?Bad(5,0x24):R;
  if(Lba>=MTK_UFSHCI_WINDOW_BLOCKS || Count>MTK_UFSHCI_WINDOW_BLOCKS-Lba) return Bad(5,0x21);
  if(Count>32 || !Data) return Bad(5,0x24);
  Bytes=Count*4096;if(Available!=Bytes) return Bad(5,0x24);
  if(!M->Write(M->Base.Context,Lba*4096,Data,Bytes)) return Bad(4,0x44);
  R.Transferred=Bytes;return R;
}
