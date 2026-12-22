/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * UFSHCI2.0 UTRD/UPIU/PRDT layout, checked against EDK II UfsPassThruHci.h.
 * No generic raw command entry point: writing/security/query opcodes fail.
 */
#include "ReadWire.h"
static void Le32(MTK_U8 *P,MTK_U32 V) {MTK_U32 I;for (I=0;I<4;++I) P[I]=(MTK_U8)(V>>(I*8));}
static void Be32(MTK_U8 *P,MTK_U32 V) {MTK_U32 I;for (I=0;I<4;++I) P[I]=(MTK_U8)(V>>((3-I)*8));}
int MtkUfshciReadCommand(MTK_U8 Trd[32],MTK_U8 Command[MTK_UFSHCI_CMD_BYTES],
  const MTK_U8 Cdb[16],MTK_U8 Tag,MTK_U64 CommandBus,MTK_U64 DataBus,MTK_U32 Bytes) {
  MTK_U32 I,Blocks;
  if (!Trd || !Command || !Cdb || !CommandBus || (CommandBus&127) || (DataBus&3) || Bytes>131072 ||
      CommandBus>~(MTK_U64)0-MTK_UFSHCI_CMD_BYTES || (Bytes && (!DataBus || DataBus>~(MTK_U64)0-Bytes))) return 0;
  switch (Cdb[0]) {
    case 0x00:if (Bytes) return 0;break; // TEST UNIT READY
    case 0x12:if (Bytes<36 || Bytes!=Cdb[4]) return 0;break; // INQUIRY
    case 0x25:if (Bytes!=8) return 0;break; // READ CAPACITY10
    case 0x28:
      Blocks=((MTK_U32)Cdb[7]<<8)|Cdb[8];
      if (!Blocks || !Bytes || Bytes%512 || Bytes/Blocks<512 || Bytes%Blocks) return 0;
      break; // READ10; application additionally validates the actual block size.
    default:return 0;
  }
  for (I=0;I<32;++I) Trd[I]=0;
  for (I=0;I<MTK_UFSHCI_CMD_BYTES;++I) Command[I]=0;
  Le32(Trd,0x11000000U|(Bytes ? 0x04000000U : 0));
  Le32(Trd+8,15);Le32(Trd+16,(MTK_U32)CommandBus);Le32(Trd+20,(MTK_U32)(CommandBus>>32));
  Le32(Trd+24,(MTK_UFSHCI_RESPONSE_OFFSET/4U)<<16|16U); // response64bytes
  Le32(Trd+28,64U<<16|(Bytes ? 1U : 0U)); // PRDT byte offset256
  Command[0]=1;Command[1]=Bytes ? 0x41 : 1;Command[2]=2;Command[3]=Tag;
  Be32(Command+12,Bytes);for (I=0;I<16;++I) Command[16+I]=Cdb[I];
  if (Bytes) {
    Le32(Command+256,(MTK_U32)DataBus);Le32(Command+260,(MTK_U32)(DataBus>>32));
    Le32(Command+268,Bytes-1);
  }
  return 1;
}
int MtkUfshciReadResponse(const MTK_U8 T[32],const MTK_U8 R[64],MTK_U8 Tag,MTK_U8 *Key) {
  MTK_U32 Segment,Sense,Code;
  if(Key) *Key=0xff;
  if(!T || !R || (T[8]&15)!=0 || R[0]!=0x21 || R[2]!=2 || R[3]!=Tag ||
     (R[4]&15) || R[6] || R[8] || (R[1]&0x60) || R[12] || R[13] || R[14] || R[15]) return 0;
  Segment=((MTK_U32)R[10]<<8)|R[11];Sense=((MTK_U32)R[32]<<8)|R[33];
  if(Segment>32 || (Segment && Segment<2) || Sense>30 ||
     (Sense && (Segment<2 || Sense>Segment-2))) return 0;
  if(!R[7]) return Sense==0 ? 1 : 0;
  if(R[7]!=2 || Sense<8) return 0; /* CHECK CONDITION with a bounded sense header */
  Code=R[34]&0x7f;
  if(R[41]>Sense-8) return 0; /* additional sense length must fit actual data */
  if(Code==0x70 || Code==0x71) Code=R[36]&15;
  else if(Code==0x72 || Code==0x73) Code=R[35]&15;
  else return 0;
  if(Key) *Key=(MTK_U8)Code;
  return Code==6 ? -1 : 0;
}
