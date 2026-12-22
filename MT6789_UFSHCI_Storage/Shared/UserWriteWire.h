/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_USER_WRITE_WIRE_H
#define MTK_UFSHCI_USER_WRITE_WIRE_H
#include "ReadWire.h"
/* No raw CDB or physical LBA is accepted. These builders are NOT installed or
 * used by the immutable R43/R47/R50/R51 transports. The caller must validate
 * both outer GPTs and own the controller before any future use. */
int MtkUfshciUserWriteCommand(MTK_U8 *,MTK_U8 *,MTK_U8,MTK_U64,MTK_U64,MTK_U64,MTK_U32);
int MtkUfshciUserSyncCommand(MTK_U8 *,MTK_U8 *,MTK_U8,MTK_U64,MTK_U64,MTK_U32);
typedef int (*MTK_UFSHCI_USER_SUBMIT)(void *,MTK_U8);
enum {MTK_UFSHCI_WRITE_DISABLED=0,MTK_UFSHCI_WRITE_READY=1,MTK_UFSHCI_WRITE_ACTIVE=2,MTK_UFSHCI_WRITE_POISONED=3};
typedef struct {MTK_U32 State;} MTK_UFSHCI_USER_WRITE_GUARD;
int MtkUfshciUserWriteEnable(MTK_UFSHCI_USER_WRITE_GUARD *);
int MtkUfshciUserWriteDisable(MTK_UFSHCI_USER_WRITE_GUARD *);
int MtkUfshciUserCommit(MTK_UFSHCI_USER_WRITE_GUARD *,MTK_U8 *,MTK_U8 *,MTK_U8,MTK_U64,MTK_U64,MTK_U64,MTK_U32,MTK_UFSHCI_USER_SUBMIT,void *);
/* The owner serializes guard use with its D0/transport lock and enables it
 * only after controller, physical geometry, BOTH GPTs and protected ranges
 * have passed. Zero-initialized means DISABLED. POISONED cannot be cleared by
 * this API; owner must not reinitialize an existing guard to clear a failure. */
/* Submit may report failure only after DMA has completed, been safely aborted,
 * or the backing allocation has been quarantined until reboot. A failure after
 * submitting WRITE leaves durability uncertain: the owner must block further
 * writes until it has recovered the device, not report later writes as durable. */
#endif
