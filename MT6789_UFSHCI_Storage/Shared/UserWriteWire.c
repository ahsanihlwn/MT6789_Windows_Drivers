/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Experimental userdata-only WRITE10(FUA) + bounded SYNCHRONIZE CACHE10.
 * A future transport must acknowledge a write only after BOTH commands
 * complete successfully. No native caller or writable driver exists yet.
 */
#include "UserWriteWire.h"
#include "WindowPolicy.h"
static int Range(MTK_U64 Relative,MTK_U32 Count,MTK_U32 *Physical) {
  if(!Count || Count>32 || Relative>=MTK_UFSHCI_WINDOW_BLOCKS ||
     Count>MTK_UFSHCI_WINDOW_BLOCKS-Relative) return 0;
  *Physical=MTK_UFSHCI_WINDOW_FIRST+(MTK_U32)Relative;
  return *Physical>=MTK_UFSHCI_WINDOW_FIRST && *Physical<=MTK_UFSHCI_WINDOW_LAST &&
    Count-1<=MTK_UFSHCI_WINDOW_LAST-*Physical;
}
static void Address(MTK_U8 *C,MTK_U32 Lba,MTK_U32 Count) {
  C[2]=(MTK_U8)(Lba>>24);C[3]=(MTK_U8)(Lba>>16);
  C[4]=(MTK_U8)(Lba>>8);C[5]=(MTK_U8)Lba;
  C[7]=(MTK_U8)(Count>>8);C[8]=(MTK_U8)Count;
}
int MtkUfshciUserWriteCommand(MTK_U8 *Trd,MTK_U8 *Command,MTK_U8 Tag,
  MTK_U64 CommandBus,MTK_U64 DataBus,MTK_U64 Relative,MTK_U32 Count) {
  MTK_U32 Lba;MTK_U8 Cdb[16]={0};
  if(!Range(Relative,Count,&Lba)) return 0;
  /* Reuse the independently tested descriptor/address/overflow checks. The
   * public immutable builder itself continues to reject every write opcode. */
  Cdb[0]=0x28;Address(Cdb,Lba,Count);
  if(!MtkUfshciReadCommand(Trd,Command,Cdb,Tag,CommandBus,DataBus,Count*4096)) return 0;
  Trd[3]=0x13; /* UFSHCI: interrupt + SCSI command + host-to-device direction */
  Command[1]=0x21; /* WRITE flag and ordered task attribute */
  Command[16]=0x2a;Command[17]=8; /* WRITE10 with Force Unit Access */
  return 1;
}
int MtkUfshciUserSyncCommand(MTK_U8 *Trd,MTK_U8 *Command,MTK_U8 Tag,
  MTK_U64 CommandBus,MTK_U64 Relative,MTK_U32 Count) {
  MTK_U32 Lba;MTK_U8 Cdb[16]={0};
  if(!Range(Relative,Count,&Lba) ||
     !MtkUfshciReadCommand(Trd,Command,Cdb,Tag,CommandBus,0,0)) return 0;
  Command[16]=0x35;Address(Command+16,Lba,Count);
  /* IMMED=0, no PRDT/data, and a NONZERO exact count. Never flush the whole
   * physical LUN or extend the range into flashinfo/protected partitions. */
  return 1;
}
int MtkUfshciUserWriteEnable(MTK_UFSHCI_USER_WRITE_GUARD *Guard) {
  if(!Guard || Guard->State!=MTK_UFSHCI_WRITE_DISABLED) return 0;
  Guard->State=MTK_UFSHCI_WRITE_READY;return 1;
}
int MtkUfshciUserWriteDisable(MTK_UFSHCI_USER_WRITE_GUARD *Guard) {
  if(!Guard || Guard->State==MTK_UFSHCI_WRITE_ACTIVE) return 0;
  if(Guard->State==MTK_UFSHCI_WRITE_POISONED || Guard->State==MTK_UFSHCI_WRITE_DISABLED) return 1;
  if(Guard->State!=MTK_UFSHCI_WRITE_READY) return 0;
  Guard->State=MTK_UFSHCI_WRITE_DISABLED;return 1;
}
int MtkUfshciUserCommit(MTK_UFSHCI_USER_WRITE_GUARD *Guard,MTK_U8 *Trd,MTK_U8 *Command,MTK_U8 Tag,
  MTK_U64 CommandBus,MTK_U64 DataBus,MTK_U64 Relative,MTK_U32 Count,
  MTK_UFSHCI_USER_SUBMIT Submit,void *Context) {
  if(!Guard || Guard->State!=MTK_UFSHCI_WRITE_READY || !Submit ||
     !MtkUfshciUserWriteCommand(Trd,Command,Tag,CommandBus,DataBus,Relative,Count)) return 0;
  Guard->State=MTK_UFSHCI_WRITE_ACTIVE;
  if(!Submit(Context,Tag)) goto Poison; /* No retry after uncertain completion. */
  Tag=(MTK_U8)(Tag+1);
  if(!MtkUfshciUserSyncCommand(Trd,Command,Tag,CommandBus,Relative,Count) || !Submit(Context,Tag)) goto Poison;
  Guard->State=MTK_UFSHCI_WRITE_READY;return 1; /* Only after durable completion. */
Poison:
  Guard->State=MTK_UFSHCI_WRITE_POISONED;return 0;
}
