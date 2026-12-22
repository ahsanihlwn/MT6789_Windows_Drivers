/* SPDX-License-Identifier: BSD-2-Clause-Patent; experimental bounded userdata interface. */
#ifndef MTK_UFSHCI_BUS_INTERFACE_H
#define MTK_UFSHCI_BUS_INTERFACE_H
#define MTK_UFSHCI_INTERFACE_VERSION 3
#define MTK_UFSHCI_INFO_NATIVE_USERDATA_RW 4U
static const GUID MtkUfshciWindowInterfaceGuid =
 {0xb6d47c53,0x62c9,0x4e17,{0xa1,0x3d,0x50,0x31,0x33,0x55,0x44,0x57}};
typedef struct {
  ULONG Size,Version,Flags,Ready;
  ULONGLONG Generation,Blocks;
  ULONG BlockBytes,MaximumBlocks;
} MTK_UFSHCI_WINDOW_INFO;
typedef NTSTATUS (*MTK_UFSHCI_GET_WINDOW_INFO)(PVOID,MTK_UFSHCI_WINDOW_INFO *);
typedef NTSTATUS (*MTK_UFSHCI_READ_RELATIVE_BLOCKS)(PVOID,ULONGLONG,ULONG,PVOID,ULONG);
typedef NTSTATUS (*MTK_UFSHCI_WRITE_RELATIVE_BLOCKS)(PVOID,ULONGLONG,ULONG,const VOID *,ULONG);
/* Must be callable at DISPATCH_LEVEL and perform only an atomic latch. */
typedef VOID (*MTK_UFSHCI_LATCH_WRITE_FAULT)(PVOID);
typedef struct {
  INTERFACE Header;
  MTK_UFSHCI_GET_WINDOW_INFO GetWindowInfo;
  MTK_UFSHCI_READ_RELATIVE_BLOCKS ReadRelativeBlocks;
  MTK_UFSHCI_WRITE_RELATIVE_BLOCKS WriteRelativeBlocks;
  MTK_UFSHCI_LATCH_WRITE_FAULT LatchWriteFault;
} MTK_UFSHCI_WINDOW_INTERFACE;
/* Methods require PASSIVE_LEVEL and nonpaged, caller-owned output buffers.
 * All methods are synchronous and use a provider-owned common buffer. A
 * successful write implies the exact bounded range was written and synced.
 * LatchWriteFault is the one exception: it is nonblocking and may be called
 * at DISPATCH_LEVEL to permanently fail closed after an SRB reset races a
 * write. QUERY_INTERFACE grants one reference; release exactly once, only after all
 * calls/worker threads have stopped. A reference retains allocation, not D0.
 * Calls while stopped/removing return STATUS_DEVICE_NOT_READY/DELETE_PENDING.
 * The provider AND consumer enforce relative geometry and translation. No raw
 * CDB, physical-LBA, UIC, reset, RPMB, security or vendor command is exposed.
 */
#endif
