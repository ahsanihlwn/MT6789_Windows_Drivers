/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Immutable, read-only SCSI medium. No write callback exists.
 */
#include "RamScsi.h"
#ifdef MTK_UFSHCI_USERDATA_WINDOW
#define MTK_UFSHCI_SERIAL "MtkUfshciUSERDATARO001"
#define MTK_UFSHCI_IDENTIFIER "MtkUfshciPORT MtkUfshciUSERDATARO001"
#define MTK_UFSHCI_PRODUCT "USERDATA WINDOW "
#define MTK_UFSHCI_REVISION "0047"
#define MTK_UFSHCI_REMOVABLE (M->Sector==512?0x80:0)
#else
#define MTK_UFSHCI_SERIAL "MtkUfshciRAMREADONLY01"
#define MTK_UFSHCI_IDENTIFIER "MtkUfshciPORT MtkUfshciRAMREADONLY01"
#define MTK_UFSHCI_PRODUCT "RAM INSTALLER RO"
#define MTK_UFSHCI_REVISION "0033"
#define MTK_UFSHCI_REMOVABLE 0x80
#endif
static void Zero(MTK_U8 *P,MTK_U32 N) {while(N--) *P++=0;}
static void Copy(MTK_U8 *D,const MTK_U8 *S,MTK_U32 N) {while(N--) *D++=*S++;}
static MTK_U32 B16(const MTK_U8 *P) {return ((MTK_U32)P[0]<<8)|P[1];}
static MTK_U32 B32(const MTK_U8 *P) {return ((MTK_U32)P[0]<<24)|((MTK_U32)P[1]<<16)|((MTK_U32)P[2]<<8)|P[3];}
static MTK_U64 B64(const MTK_U8 *P) {return ((MTK_U64)B32(P)<<32)|B32(P+4);}
static void W32(MTK_U8 *P,MTK_U32 V) {P[0]=(MTK_U8)(V>>24);P[1]=(MTK_U8)(V>>16);P[2]=(MTK_U8)(V>>8);P[3]=(MTK_U8)V;}
static void W64(MTK_U8 *P,MTK_U64 V) {W32(P,(MTK_U32)(V>>32));W32(P+4,(MTK_U32)V);}
static MTK_UFSHCI_RAM_RESULT Bad(MTK_U8 Key,MTK_U8 Asc) {
  MTK_UFSHCI_RAM_RESULT R={0,2,Key,Asc,0};return R;
}
static MTK_UFSHCI_RAM_RESULT Reply(void *Data,MTK_U32 Available,const MTK_U8 *P,
                            MTK_U32 Length,MTK_U32 Allocation) {
  MTK_UFSHCI_RAM_RESULT R={0,0,0,0,0};
  if (Length>Allocation) Length=Allocation;
  if (Length>Available) Length=Available;
  if (Length && !Data) return Bad(5,0x24);
  if (Length) Copy(Data,P,Length);
  R.Transferred=Length;return R;
}
static MTK_UFSHCI_RAM_RESULT Read(const MTK_UFSHCI_RAM_MEDIUM *M,MTK_U64 Lba,MTK_U32 Count,
                           void *Data,MTK_U32 Available) {
  MTK_U64 Blocks=M->Bytes/M->Sector,Bytes;
  MTK_UFSHCI_RAM_RESULT R={0,0,0,0,0};
  if (!Count) return R;
  if (Lba>=Blocks || Count>Blocks-Lba) return Bad(5,0x21);
  Bytes=(MTK_U64)Count*M->Sector;
  if (Bytes>Available || Bytes>131072 || !Data) return Bad(5,0x24);
  if (!M->Read(M->Context,Lba*M->Sector,Data,(MTK_U32)Bytes)) return Bad(4,0x44);
  R.Transferred=(MTK_U32)Bytes;return R;
}
MTK_UFSHCI_RAM_RESULT MtkUfshciRamScsi(const MTK_UFSHCI_RAM_MEDIUM *M,const MTK_U8 *C,MTK_U32 Cl,
                         void *Data,MTK_U32 Available) {
  MTK_U8 P[128],Page;MTK_U32 Size,Allocation;MTK_U64 Blocks;
  MTK_UFSHCI_RAM_RESULT Ok={0,0,0,0,0};
  if (!M || !M->Read || (M->Sector!=512 && M->Sector!=4096) ||
      !M->Bytes || M->Bytes%M->Sector || !C || !Cl) return Bad(5,0x24);
  Blocks=M->Bytes/M->Sector;Zero(P,sizeof(P));
  switch(C[0]) {
  case 0x00: /* TEST UNIT READY */
  case 0x1b: /* START STOP: immutable RAM has no physical power state */
  case 0x1e: /* PREVENT/ALLOW MEDIUM REMOVAL */
    if (Cl<6) return Bad(5,0x24);
    return Ok;
  case 0x35: case 0x91: /* SYNCHRONIZE CACHE: there is no write cache */
    if (Cl<(C[0]==0x35?10U:16U)) return Bad(5,0x24);
    return Ok;
  case 0x03:
    if (Cl<6 || (C[1]&1)) return Bad(5,0x24);
    P[0]=0x70;P[7]=10;return Reply(Data,Available,P,18,C[4]);
  case 0x12:
    if (Cl<6 || (C[1]&~1)) return Bad(5,0x24);
    if (C[1]&1) {
      Page=C[2];P[0]=0;P[1]=Page;
      if (Page==0) {P[3]=4;P[4]=0;P[5]=0x80;P[6]=0x83;P[7]=0xb1;Size=8;}
      else if (Page==0x80) {
        P[3]=16;Copy(P+4,(const MTK_U8 *)MTK_UFSHCI_SERIAL,16);Size=20;
      } else if (Page==0x83) {
        P[3]=28;P[4]=2;P[5]=0;P[7]=24;
        Copy(P+8,(const MTK_U8 *)MTK_UFSHCI_IDENTIFIER,24);Size=32;
      } else if (Page==0xb1) {
        /* SBC-3 VPD Page 0xB1: Block Device Characteristics (64 bytes).
         * Medium Rotation Rate = 0x0001 -> non-rotating solid-state medium (SSD). */
        P[3]=0x3c;P[4]=0x00;P[5]=0x01;Size=64;
      } else return Bad(5,0x24);
    } else {
      if (C[2]) return Bad(5,0x24);
      P[0]=0;P[1]=MTK_UFSHCI_REMOVABLE;P[2]=6;P[3]=2;P[4]=31;P[7]=2;
      Copy(P+8,(const MTK_U8 *)"MtkUfshciPORT ",8);
      Copy(P+16,(const MTK_U8 *)MTK_UFSHCI_PRODUCT,16);
      Copy(P+32,(const MTK_U8 *)MTK_UFSHCI_REVISION,4);Size=36;
    }
    return Reply(Data,Available,P,Size,B16(C+3));
  case 0x1a: case 0x5a: /* MODE SENSE(6/10), write-protected, no cache */
    if (Cl<(C[0]==0x1a?6U:10U) || C[3]) return Bad(5,0x24);
    Page=C[2]&0x3f;
    if (Page!=0 && Page!=8 && Page!=0x1c && Page!=0x3f) return Bad(5,0x24);
    Size=C[0]==0x1a?4:8;
    if (C[0]==0x1a) P[2]=0x80;else P[3]=0x80;
    if (Page==8 || Page==0x3f) {P[Size]=8;P[Size+1]=18;Size+=20;}
    if (Page==0x1c || Page==0x3f) {P[Size]=0x1c;P[Size+1]=10;Size+=12;}
    if (C[0]==0x1a) {P[0]=(MTK_U8)(Size-1);Allocation=C[4];}
    else {P[0]=(MTK_U8)((Size-2)>>8);P[1]=(MTK_U8)(Size-2);Allocation=B16(C+7);}
    return Reply(Data,Available,P,Size,Allocation);
  case 0x25:
    if (Cl<10) return Bad(5,0x24);
    W32(P,Blocks-1>0xffffffffULL?0xffffffffU:(MTK_U32)(Blocks-1));
    W32(P+4,M->Sector);return Reply(Data,Available,P,8,8);
  case 0x9e:
    if (Cl<16 || (C[1]&31)!=0x10) return Bad(5,0x24);
    W64(P,Blocks-1);W32(P+8,M->Sector);
    return Reply(Data,Available,P,32,B32(C+10));
  case 0xa0:
    if (Cl<12 || C[2]>2) return Bad(5,0x24);
    P[3]=8;return Reply(Data,Available,P,16,B32(C+6));
  case 0x08:
    if (Cl<6) return Bad(5,0x24);
    return Read(M,((MTK_U32)(C[1]&31)<<16)|B16(C+2),C[4]?C[4]:256,Data,Available);
  case 0x28:
    if (Cl<10) return Bad(5,0x24);
    return Read(M,B32(C+2),B16(C+7),Data,Available);
  case 0xa8:
    if (Cl<12) return Bad(5,0x24);
    return Read(M,B32(C+2),B32(C+6),Data,Available);
  case 0x88:
    if (Cl<16) return Bad(5,0x24);
    return Read(M,B64(C+2),B32(C+10),Data,Available);
  case 0x2f: case 0x8f: /* VERIFY without comparison cannot change RAM */
    if (Cl<(C[0]==0x2f?10U:16U) || (C[1]&6)) return Bad(5,0x24);
    {
      MTK_U64 Lba=C[0]==0x2f?B32(C+2):B64(C+2);
      MTK_U32 Count=C[0]==0x2f?B16(C+7):B32(C+10);
      if (Count && (Lba>=Blocks || Count>Blocks-Lba)) return Bad(5,0x21);
    }
    return Ok;
  case 0x04: case 0x0a: case 0x15: case 0x2a: case 0x2e:
  case 0x3b: case 0x41: case 0x42: case 0x48: case 0x55:
  case 0x89: case 0x8a: case 0x8b: case 0x8e: case 0x93:
  case 0xaa: case 0xae:
    return Bad(7,0x27); /* DATA PROTECT / WRITE PROTECTED */
  default:return Bad(5,0x20);
  }
}
