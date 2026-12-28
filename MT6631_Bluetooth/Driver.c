/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Windows 11 ARM64 Bluetooth Extensible Transport (bthxddi.h) KMDF 1.33 Driver
 * for MediaTek MT6789 Platform (MediaTek MT6789 ConnSys + BTIF).
 *
 * Production mode (!MTK_BT6631_VM_TEST):
 *   - Installs as Lower Filter under Microsoft inbox bthmini.sys + bthport.sys
 *     on ACPI\SANI0006 (\_SB.WCN0).
 *   - Verifies MT6789 ACPI FACP before touching any MMIO.
 *   - Maps ONLY ConnSys + BTIF MMIO windows from _CRS (strictly disjoint from
 *     MtkBattery.sys PWRAP 0x10026000 & I2C5 0x11017000).
 *   - Creates a separate KMDF Control Device (\.\MT6789Bluetooth) for mtkbtstat.exe.
 *
 * VM-Test mode (MTK_BT6631_VM_TEST):
 *   - Binds to ROOT\MT6789BTVM in ARM64 WinPE VM (which omits inbox bthmini.sys).
 *   - Exercises the EXACT same 5 IOCTL_BTHX_* handlers, MtkStp CRC-16/ARC TX/RX
 *     framing, MtkWmt bootstrap sequence, and manual READ_HCI queue against an
 *     in-driver virtual MT6789 ConnSys/BT 5.2 controller (MtkBt6631SimHci).
 */
#include <ntddk.h>
#include <initguid.h>
#include <aux_klib.h>
/* Keep KMDF const context metadata out of clang writable .data section (avoids LNK4078). */
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkwdf"
#include <wdf.h>
#include <wdmsec.h>
#include <bthxddi.h>

#include "MtkConnSysRegs.h"
#include "MtkConnSysHw.h"
#include "MtkBtif.h"
#include "MtkStp.h"
#include "MtkWmt.h"
#include "MtkBtIoctl.h"
#ifdef MTK_BT6631_VM_TEST
#include "MtkBt6631SimHci.h"
#endif

#define MTK_BT6631_HCI_RX_SLOTS       32u
#define MTK_BT6631_HCI_MAX_PKT_BYTES  1040u
#define MTK_BT6631_POLL_MS            2u
#define MTK_BT6631_IDLE_ON_POLL_MS    50u
#define MTK_BT6631_IDLE_OFF_POLL_MS   500u

/* GUID_CONSOLE_DISPLAY_STATE (0=OFF, 1=ON, 2=DIM). */
static const GUID gBtConsoleDisplayGuid = {
  0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};

/* System Device Class GUID {4d36e97d-e325-11ce-bfc1-08002be10318} for VM FDO SDDL */
static const GUID gMtkBt6631VmClassGuid = {
  0x4d36e97d, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
};

typedef struct _MTK_BT6631_HCI_RX_SLOT {
  UCHAR  Type; /* HciPacketEvent=4 or HciPacketAclData=2 */
  ULONG  Len;
  UCHAR  Data[MTK_BT6631_HCI_MAX_PKT_BYTES];
} MTK_BT6631_HCI_RX_SLOT;

typedef struct _MTK_BT6631_HCI_RX_RING {
  MTK_BT6631_HCI_RX_SLOT Slots[MTK_BT6631_HCI_RX_SLOTS];
  ULONG           Head;
  ULONG           Tail;
  ULONG           Count;
} MTK_BT6631_HCI_RX_RING;

typedef struct _MTK_BT6631_REQ_CTX {
  PVOID     InBuf;
  size_t    InLen;
  PVOID     OutBuf;
  size_t    OutLen;
  WDFMEMORY InMem;
  WDFMEMORY OutMem;
  BOOLEAN   Captured;
} MTK_BT6631_REQ_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_BT6631_REQ_CTX, MtkBt6631ReqCtx)

typedef struct _MTK_BT6631_DEV_CTX {
  WDFDEVICE              Device;
  WDFDEVICE              ControlDevice;
  WDFQUEUE               PendingEventQueue;
  WDFQUEUE               PendingAclQueue;
  WDFTIMER               RxPollTimer;
  WDFTIMER               RxIdleTimer;
  WDFSPINLOCK            RxLock;
  WDFSPINLOCK            TxLock;

  PVOID                  ConsoleCallback;
  volatile LONG          DisplayOff;
  ULONGLONG              LastActivityMs;

  BOOLEAN                HardwareReady;
  BOOLEAN                Running;
  BOOLEAN                BthxVersionSet;
  BOOLEAN                WmtReady;
  BOOLEAN                BtFuncOn;

  /* Mapped ConnSys / BTIF MMIO windows (production mode only) */
  PUCHAR                 BankVa[MTK_CONNSYS_REG_BANK_COUNT];
  ULONG                  MappedMmioCount;
  ULONG                  ChipId;
  ULONG                  HwVer;
  ULONG                  AdieChipId;

  /* STP + WMT protocol state (protected by TxLock) */
  UCHAR                  StpTxSeq;
  MTK_STP_PARSER         StpRxParser;
  BOOLEAN                WmtEvtValid;
  UCHAR                  WmtLastEvtOp;
  UCHAR                  WmtLastEvtStatus;
  UCHAR                  TxH4Buf[MTK_BT6631_HCI_MAX_PKT_BYTES + 1u];
  UCHAR                  TxWireBuf[MTK_BT6631_HCI_MAX_PKT_BYTES + MTK_STP_OVERHEAD + 8u];

  /* Separate HCI Event and ACL RX rings (protected by RxLock) */
  MTK_BT6631_HCI_RX_RING        EventRx;
  MTK_BT6631_HCI_RX_RING        AclRx;

  /* Telemetry counters */
  ULONG                  StpTxFrames;
  ULONG                  WmtCmdCount;
  ULONG                  WmtEvtCount;
  ULONG                  BthxGetVerCount;
  ULONG                  BthxSetVerCount;
  ULONG                  BthxQueryCapsCount;
  ULONG                  BthxWriteHciCount;
  ULONG                  BthxReadHciCount;
  ULONG                  HciCmdCount;
  ULONG                  HciEvtCount;
  ULONG                  HciAclTxCount;
  ULONG                  HciAclRxCount;
  ULONG                  LastHciOpcode;
  ULONG                  LastOtherIoctl;
  ULONG                  OtherIoctlCount;
  ULONG                  RxDrops;

#ifdef MTK_BT6631_VM_TEST
  MTK_BT6631_SIM_CONTROLLER  Sim;
#endif
} MTK_BT6631_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_BT6631_DEV_CTX, MtkBt6631DevCtx)

typedef struct _MTK_BT6631_CTL_CTX {
  MTK_BT6631_DEV_CTX *Parent;
} MTK_BT6631_CTL_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_BT6631_CTL_CTX, MtkBt6631CtlCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD MtkBt6631DeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE MtkBt6631PrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE MtkBt6631ReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY MtkBt6631D0Entry;
EVT_WDF_DEVICE_D0_EXIT MtkBt6631D0Exit;
EVT_WDF_IO_IN_CALLER_CONTEXT MtkBt6631IoInCallerContext;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL MtkBt6631IoDeviceControl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL MtkBt6631IoInternalDeviceControl;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL MtkBt6631CtlIoDeviceControl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL MtkBt6631CtlIoInternalDeviceControl;
EVT_WDF_TIMER MtkBt6631RxPollTimer;

/* Force a relocation entry for ARM64 PE image integrity */
static PVOID volatile gMtkBt6631RelocAnchor = (PVOID)DriverEntry;

static VOID WriteDiagDword(WDFDRIVER Driver, PCWSTR Name, ULONG Val) {
  WDFKEY key = NULL;
  UNICODE_STRING uName;
  if (!Driver || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
    return;
  }
  RtlInitUnicodeString(&uName, Name);
  (void)WdfRegistryAssignULong(key, &uName, Val);
  WdfRegistryClose(key);
}

static VOID FlushDiagBreadcrumbs(MTK_BT6631_DEV_CTX *d, ULONG Stage) {
  WDFDRIVER drv;
  if (!d || !d->Device || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  drv = WdfDeviceGetDriver(d->Device);
  WriteDiagDword(drv, L"DiagStage", Stage);
  WriteDiagDword(drv, L"DiagMmioCount", d->MappedMmioCount);
  WriteDiagDword(drv, L"DiagChipId", d->ChipId);
  WriteDiagDword(drv, L"DiagHwVer", d->HwVer);
  WriteDiagDword(drv, L"DiagAdie", d->AdieChipId);
  WriteDiagDword(drv, L"DiagWmtReady", d->WmtReady ? 1u : 0u);
  WriteDiagDword(drv, L"DiagBtFuncOn", d->BtFuncOn ? 1u : 0u);
  WriteDiagDword(drv, L"DiagGetVer", d->BthxGetVerCount);
  WriteDiagDword(drv, L"DiagSetVer", d->BthxSetVerCount);
  WriteDiagDword(drv, L"DiagQueryCaps", d->BthxQueryCapsCount);
  WriteDiagDword(drv, L"DiagWriteHci", d->BthxWriteHciCount);
  WriteDiagDword(drv, L"DiagReadHci", d->BthxReadHciCount);
  WriteDiagDword(drv, L"DiagHciCmd", d->HciCmdCount);
  WriteDiagDword(drv, L"DiagHciEvt", d->HciEvtCount);
  WriteDiagDword(drv, L"DiagLastOpcode", d->LastHciOpcode);
  WriteDiagDword(drv, L"DiagLastOtherIoctl", d->LastOtherIoctl);
  WriteDiagDword(drv, L"DiagOtherIoctlCnt", d->OtherIoctlCount);
  WriteDiagDword(drv, L"DiagStpTx", d->StpTxFrames);
  WriteDiagDword(drv, L"DiagStpRx", d->StpRxParser.FramesOk);
}

/* ==================== Board Verification & MMIO Helpers ==================== */

static BOOLEAN VerifyMT6789Board(VOID) {
#ifdef MTK_BT6631_VM_TEST
  return TRUE;
#else
  UCHAR buf[512];
  UCHAR sum = 0;
  ULONG len = 0, i;
  if (!NT_SUCCESS(AuxKlibInitialize())) return FALSE;
  if (!NT_SUCCESS(AuxKlibGetSystemFirmwareTable(0x41435049U, 0x50434146U, buf, sizeof(buf), &len))) {
    return FALSE;
  }
  if (len < 36U || len > sizeof(buf)) return FALSE;
  if (RtlCompareMemory(buf, "FACP", 4) != 4) return FALSE;
  for (i = 0; i < len; ++i) sum = (UCHAR)(sum + buf[i]);
  return sum == 0U;
#endif
}

static bool HwRead32(void *Ctx, MTK_CONNSYS_REG_BANK Bank, uint32_t Off, uint32_t *Val) {
  MTK_BT6631_DEV_CTX *d = (MTK_BT6631_DEV_CTX *)Ctx;
  if (!d || Bank >= MTK_CONNSYS_REG_BANK_COUNT || !d->BankVa[Bank] || Off >= MTK_BT6631_MMIO_PAGE_SIZE || (Off & 3u)) {
    return false;
  }
  *Val = READ_REGISTER_ULONG((volatile ULONG *)(d->BankVa[Bank] + Off));
  return true;
}

static bool HwWrite32(void *Ctx, MTK_CONNSYS_REG_BANK Bank, uint32_t Off, uint32_t Val) {
  MTK_BT6631_DEV_CTX *d = (MTK_BT6631_DEV_CTX *)Ctx;
  if (!d || Bank >= MTK_CONNSYS_REG_BANK_COUNT || !d->BankVa[Bank] || Off >= MTK_BT6631_MMIO_PAGE_SIZE || (Off & 3u)) {
    return false;
  }
  WRITE_REGISTER_ULONG((volatile ULONG *)(d->BankVa[Bank] + Off), Val);
  return true;
}

static void HwDelayUs(void *Ctx, uint32_t Us) {
  UNREFERENCED_PARAMETER(Ctx);
  if (Us > 0u) {
    KeStallExecutionProcessor((Us > 5000u) ? 5000u : Us);
  }
}

static void MakeHwOps(MTK_BT6631_DEV_CTX *d, MTK_CONNSYS_IO_OPS *ops) {
  RtlZeroMemory(ops, sizeof(*ops));
  ops->Context = d;
  ops->Read32  = HwRead32;
  ops->Write32 = HwWrite32;
  ops->DelayUs = HwDelayUs;
}

/* ==================== HCI RX Delivery (Ring <-> Pending READ_HCI) ==================== */

static NTSTATUS FillReadHciRequest(WDFREQUEST Req, UCHAR PktType, const UCHAR *Data, ULONG Len) {
  MTK_BT6631_REQ_CTX *rctx = MtkBt6631ReqCtx(Req);
  PBTHX_HCI_READ_WRITE_CONTEXT outCtx;
  ULONG need;

  if (!rctx || !rctx->Captured || !rctx->OutBuf) {
    return STATUS_INVALID_USER_BUFFER;
  }
  need = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + Len;
  if (rctx->OutLen < need) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  outCtx = (PBTHX_HCI_READ_WRITE_CONTEXT)rctx->OutBuf;
  outCtx->DataLen = Len;
  outCtx->Type    = PktType;
  if (Len > 0u && Data) {
    RtlCopyMemory(outCtx->Data, Data, Len);
  }
  WdfRequestCompleteWithInformation(Req, STATUS_SUCCESS, need);
  return STATUS_SUCCESS;
}

static void EnqueueHciRxPacket(MTK_BT6631_DEV_CTX *d, UCHAR PktType, const UCHAR *Payload, ULONG Len) {
  MTK_BT6631_HCI_RX_RING *ring;
  if (!d || Len > MTK_BT6631_HCI_MAX_PKT_BYTES) {
    return;
  }

  WdfSpinLockAcquire(d->RxLock);
  if (PktType == HciPacketEvent) {
    ++d->HciEvtCount;
    ring = &d->EventRx;
  } else if (PktType == HciPacketAclData) {
    ++d->HciAclRxCount;
    ring = &d->AclRx;
  } else {
    WdfSpinLockRelease(d->RxLock);
    return;
  }

  if (ring->Count < MTK_BT6631_HCI_RX_SLOTS) {
    MTK_BT6631_HCI_RX_SLOT *slot = &ring->Slots[ring->Tail];
    slot->Type = PktType;
    slot->Len  = Len;
    if (Len > 0u && Payload) RtlCopyMemory(slot->Data, Payload, Len);
    ring->Tail = (ring->Tail + 1u) % MTK_BT6631_HCI_RX_SLOTS;
    ++ring->Count;
  } else {
    ++d->RxDrops;
  }
  WdfSpinLockRelease(d->RxLock);
}

static void FlushSingleQueue(MTK_BT6631_DEV_CTX *d, MTK_BT6631_HCI_RX_RING *Ring, WDFQUEUE Queue) {
  for (;;) {
    MTK_BT6631_HCI_RX_SLOT localSlot;
    WDFREQUEST pending = NULL;
    BOOLEAN haveBoth = FALSE;

    WdfSpinLockAcquire(d->RxLock);
    if (Ring->Count > 0u) {
      if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Queue, &pending))) {
        localSlot = Ring->Slots[Ring->Head];
        Ring->Head = (Ring->Head + 1u) % MTK_BT6631_HCI_RX_SLOTS;
        --Ring->Count;
        haveBoth = TRUE;
      }
    }
    WdfSpinLockRelease(d->RxLock);

    if (!haveBoth) {
      break;
    }
    {
      NTSTATUS cst = FillReadHciRequest(pending, localSlot.Type, localSlot.Data, localSlot.Len);
      if (!NT_SUCCESS(cst)) {
        WdfRequestComplete(pending, cst);
      }
    }
  }
}

/* Complete any queued HCI RX packets against pending READ_HCI requests WITH ZERO LOCKS HELD. */
static void FlushPendingReads(MTK_BT6631_DEV_CTX *d) {
  FlushSingleQueue(d, &d->EventRx, d->PendingEventQueue);
  FlushSingleQueue(d, &d->AclRx, d->PendingAclQueue);
}

static void OnStpRxPacket(void *Ctx, uint8_t Ch, const uint8_t *Data, uint16_t Len, uint8_t Seq, uint8_t Ack) {
  MTK_BT6631_DEV_CTX *d = (MTK_BT6631_DEV_CTX *)Ctx;
  UNREFERENCED_PARAMETER(Seq);
  UNREFERENCED_PARAMETER(Ack);
  if (!d || !Data || Len == 0u) return;

  if (Ch == MTK_STP_CH_WMT) {
    ++d->WmtEvtCount;
    if (Len >= 5u && Data[0] == MTK_WMT_PKT_EVT) {
      d->WmtLastEvtOp     = Data[1];
      d->WmtLastEvtStatus = Data[4];
      d->WmtEvtValid      = TRUE;
    }
  } else if (Ch == MTK_STP_CH_BT) {
    UCHAR h4 = Data[0];
    if (Len >= 2u && (h4 == HciPacketEvent || h4 == HciPacketAclData)) {
      EnqueueHciRxPacket(d, h4, Data + 1u, (ULONG)(Len - 1u));
    }
  }
}

/* ==================== STP TX/RX Wire Transport ==================== */

static BOOLEAN DrainRxWire(MTK_BT6631_DEV_CTX *d) {
  BOOLEAN gotAny = FALSE;
#ifdef MTK_BT6631_VM_TEST
  UCHAR buf[512];
  size_t n;
  while ((n = MtkBt6631SimDrainRxWire(&d->Sim, buf, sizeof(buf))) > 0u) {
    MtkStpParserFeed(&d->StpRxParser, buf, n);
    gotAny = TRUE;
  }
#else
  if (d->BankVa[MTK_CONNSYS_REG_BTIF]) {
    MTK_CONNSYS_IO_OPS ops;
    UCHAR buf[256];
    ULONG iter;
    MakeHwOps(d, &ops);
    /* Non-blocking drain (MaxIdlePolls=0: zero stall when RX FIFO is empty) */
    for (iter = 0; iter < 8u; ++iter) {
      size_t got = 0;
      if (MtkBt6631ifRxBytes(&ops, buf, sizeof(buf), 0u, &got) != MTK_CONNSYS_OK || got == 0u) {
        break;
      }
      MtkStpParserFeed(&d->StpRxParser, buf, got);
      gotAny = TRUE;
    }
  }
#endif
  if (gotAny) {
    d->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
  }
  return gotAny;
}

/* Caller MUST hold d->TxLock. */
static NTSTATUS TransmitStpPacketLocked(MTK_BT6631_DEV_CTX *d, uint8_t Ch, const uint8_t *Payload, uint16_t Len) {
  size_t wireLen;

  if (!d || Len > MTK_BT6631_HCI_MAX_PKT_BYTES + 1u) {
    return STATUS_INVALID_PARAMETER;
  }

#ifdef MTK_BT6631_VM_TEST
  wireLen = MtkStpEncodeFrame(MTK_STP_MODE_MAND_BTIF, true, Ch, d->StpTxSeq, 0u,
                              Payload, Len, d->TxWireBuf, sizeof(d->TxWireBuf));
  d->StpTxSeq = (UCHAR)((d->StpTxSeq + 1u) & 0x07u);
#else
  /* Native-verified MediaTek MT6789 BTIF Mandatory STP wire format: seq=0, csum=0, crc=0x0000 */
  wireLen = MtkStpEncodeFrame(MTK_STP_MODE_MAND_BTIF, false, Ch, 0u, 0u,
                              Payload, Len, d->TxWireBuf, sizeof(d->TxWireBuf));
#endif
  if (wireLen == 0u) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  ++d->StpTxFrames;

#ifdef MTK_BT6631_VM_TEST
  MtkBt6631SimFeedTxWire(&d->Sim, d->TxWireBuf, wireLen);
  DrainRxWire(d);
  return STATUS_SUCCESS;
#else
  if (!d->BankVa[MTK_CONNSYS_REG_BTIF]) {
    return STATUS_DEVICE_NOT_READY;
  }
  {
    MTK_CONNSYS_IO_OPS ops;
    size_t sent = 0;
    MakeHwOps(d, &ops);
    if (MtkBt6631ifTxBytes(&ops, d->TxWireBuf, wireLen, 200u, &sent) != MTK_CONNSYS_OK || sent != wireLen) {
      return STATUS_IO_TIMEOUT;
    }
    DrainRxWire(d);
    return STATUS_SUCCESS;
  }
#endif
}

/* Caller MUST NOT hold d->TxLock (runs at PASSIVE_LEVEL). */
static BOOLEAN SendWmtAndExpectOk(MTK_BT6631_DEV_CTX *d, const uint8_t *Cmd, size_t CmdLen, uint8_t ExpectedOp, ULONG WaitMs) {
  ULONG tries;
  LARGE_INTEGER delay;
  NTSTATUS st;
  delay.QuadPart = -100000LL; /* 10 ms relative */

  WdfSpinLockAcquire(d->TxLock);
  d->WmtEvtValid = FALSE;
  ++d->WmtCmdCount;
  st = TransmitStpPacketLocked(d, MTK_STP_CH_WMT, Cmd, (uint16_t)CmdLen);
  WdfSpinLockRelease(d->TxLock);
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }
  for (tries = 0; tries < (WaitMs / 10u) + 5u; ++tries) {
    BOOLEAN done = FALSE;
    BOOLEAN ok = FALSE;
    WdfSpinLockAcquire(d->TxLock);
    DrainRxWire(d);
    if (d->WmtEvtValid && d->WmtLastEvtOp == ExpectedOp) {
      done = TRUE;
      ok = (d->WmtLastEvtStatus == 0u);
    }
    WdfSpinLockRelease(d->TxLock);
    if (done) {
      return ok;
    }
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
      KeDelayExecutionThread(KernelMode, FALSE, &delay);
    } else {
      KeStallExecutionProcessor(200u);
    }
  }
  return FALSE;
}

static BOOLEAN RunWmtBootstrap(MTK_BT6631_DEV_CTX *d) {
  uint8_t cmd[24];
  size_t len;

  len = MtkWmtBuildResetCmd(cmd, sizeof(cmd));
  if (!SendWmtAndExpectOk(d, cmd, len, MTK_WMT_OP_RESET, 500u)) return FALSE;

#ifdef MTK_BT6631_VM_TEST
  len = MtkWmtBuildSetStpBtifCmd(cmd, sizeof(cmd));
  if (!SendWmtAndExpectOk(d, cmd, len, MTK_WMT_OP_STP_CON, 500u)) return FALSE;
#endif

  len = MtkWmtBuildCoClockCmd(cmd, sizeof(cmd));
  if (!SendWmtAndExpectOk(d, cmd, len, MTK_WMT_OP_CO_CLOCK, 500u)) return FALSE;

  d->WmtReady = TRUE;

  len = MtkWmtBuildFuncCtrlCmd(MTK_WMT_DRV_BT, true, cmd, sizeof(cmd));
  if (!SendWmtAndExpectOk(d, cmd, len, MTK_WMT_OP_FUNC_CTRL, 2000u)) return FALSE;

  d->BtFuncOn = TRUE;
  return TRUE;
}

/* ==================== METHOD_NEITHER Caller-Context Capture ==================== */

static BOOLEAN IsBthxIoctl(ULONG Code) {
  return (Code == IOCTL_BTHX_GET_VERSION ||
          Code == IOCTL_BTHX_SET_VERSION ||
          Code == IOCTL_BTHX_QUERY_CAPABILITIES ||
          Code == IOCTL_BTHX_WRITE_HCI ||
          Code == IOCTL_BTHX_READ_HCI);
}

VOID MtkBt6631IoInCallerContext(WDFDEVICE Device, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  ULONG code;
  NTSTATUS st = STATUS_SUCCESS;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);

  if ((params.Type == WdfRequestTypeDeviceControl ||
       params.Type == WdfRequestTypeDeviceControlInternal) &&
      IsBthxIoctl(params.Parameters.DeviceIoControl.IoControlCode)) {
    MTK_BT6631_REQ_CTX *rctx = MtkBt6631ReqCtx(Request);
    size_t inLen  = params.Parameters.DeviceIoControl.InputBufferLength;
    size_t outLen = params.Parameters.DeviceIoControl.OutputBufferLength;
    code = params.Parameters.DeviceIoControl.IoControlCode;
    UNREFERENCED_PARAMETER(code);

    RtlZeroMemory(rctx, sizeof(*rctx));

    if (WdfRequestGetRequestorMode(Request) == KernelMode) {
      PIRP irp = WdfRequestWdmGetIrp(Request);
      PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
      rctx->InBuf  = sp->Parameters.DeviceIoControl.Type3InputBuffer;
      if (rctx->InBuf == NULL && inLen > 0u) {
        rctx->InBuf = irp->AssociatedIrp.SystemBuffer;
      }
      rctx->InLen  = inLen;
      if (irp->UserBuffer != NULL) {
        rctx->OutBuf = irp->UserBuffer;
      } else if (irp->MdlAddress != NULL) {
        rctx->OutBuf = MmGetSystemAddressForMdlSafe(irp->MdlAddress, NormalPagePriority);
      } else if (outLen > 0u) {
        rctx->OutBuf = irp->AssociatedIrp.SystemBuffer;
      }
      rctx->OutLen   = outLen;
      rctx->Captured = TRUE;
    } else {
      PVOID unsafeIn = NULL, unsafeOut = NULL;
      if (inLen > 0u) {
        st = WdfRequestRetrieveUnsafeUserInputBuffer(Request, inLen, &unsafeIn, NULL);
        if (NT_SUCCESS(st)) {
          st = WdfRequestProbeAndLockUserBufferForRead(Request, unsafeIn, inLen, &rctx->InMem);
          if (NT_SUCCESS(st)) {
            rctx->InBuf = WdfMemoryGetBuffer(rctx->InMem, &rctx->InLen);
          }
        }
      }
      if (NT_SUCCESS(st) && outLen > 0u) {
        st = WdfRequestRetrieveUnsafeUserOutputBuffer(Request, outLen, &unsafeOut, NULL);
        if (NT_SUCCESS(st)) {
          st = WdfRequestProbeAndLockUserBufferForWrite(Request, unsafeOut, outLen, &rctx->OutMem);
          if (NT_SUCCESS(st)) {
            rctx->OutBuf = WdfMemoryGetBuffer(rctx->OutMem, &rctx->OutLen);
          }
        }
      }
      if (!NT_SUCCESS(st)) {
        WdfRequestComplete(Request, st);
        return;
      }
      rctx->Captured = TRUE;
    }
  }

  st = WdfDeviceEnqueueRequest(Device, Request);
  if (!NT_SUCCESS(st)) {
    WdfRequestComplete(Request, st);
  }
}

/* ==================== BTHX & Telemetry IOCTL Handlers ==================== */

static void FillTelemetry(MTK_BT6631_DEV_CTX *d, MTK_BT6631_TELEMETRY *t) {
  RtlZeroMemory(t, sizeof(*t));
  t->StructSize = sizeof(*t);
  t->Running    = d->Running ? 1u : 0u;
#ifdef MTK_BT6631_VM_TEST
  t->VmMode     = 1u;
#else
  t->VmMode     = 0u;
#endif
  t->BthxVersionSet     = d->BthxVersionSet ? 1u : 0u;
  t->WmtReady           = d->WmtReady ? 1u : 0u;
  t->BtFuncOn           = d->BtFuncOn ? 1u : 0u;
  t->MappedMmioCount    = d->MappedMmioCount;
  t->ChipId             = d->ChipId;
  t->HwVer              = d->HwVer;
  t->AdieChipId         = d->AdieChipId;
  t->StpTxFrames        = d->StpTxFrames;
  t->StpRxFrames        = d->StpRxParser.FramesOk;
  t->StpCrcErrors       = d->StpRxParser.CrcErrors;
  t->StpHeaderErrors    = d->StpRxParser.HeaderErrors;
  t->WmtCmdCount        = d->WmtCmdCount;
  t->WmtEvtCount        = d->WmtEvtCount;
  t->BthxGetVerCount    = d->BthxGetVerCount;
  t->BthxSetVerCount    = d->BthxSetVerCount;
  t->BthxQueryCapsCount = d->BthxQueryCapsCount;
  t->BthxWriteHciCount  = d->BthxWriteHciCount;
  t->BthxReadHciCount   = d->BthxReadHciCount;
  t->HciCmdCount        = d->HciCmdCount;
  t->HciEvtCount        = d->HciEvtCount;
  t->HciAclTxCount      = d->HciAclTxCount;
  t->HciAclRxCount      = d->HciAclRxCount;
  t->LastHciOpcode      = d->LastHciOpcode;
  t->RxQueueDepth       = d->EventRx.Count + d->AclRx.Count;
  t->RxDrops            = d->RxDrops;
}

static void HandleBthxRequest(MTK_BT6631_DEV_CTX *d, WDFREQUEST Request, ULONG Code) {
  MTK_BT6631_REQ_CTX *rctx = MtkBt6631ReqCtx(Request);

  if (!rctx || !rctx->Captured) {
    WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
    return;
  }

  switch (Code) {
    case IOCTL_BTHX_GET_VERSION:
    {
      if (!rctx->OutBuf || rctx->OutLen < sizeof(BTHX_VERSION)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
      }
      ((PBTHX_VERSION)rctx->OutBuf)->Version = BTHX_DDI_VERSION_1;
      ++d->BthxGetVerCount;
      WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(BTHX_VERSION));
      return;
    }

    case IOCTL_BTHX_SET_VERSION:
    {
      PBTHX_VERSION ver;
      if (!rctx->InBuf || rctx->InLen < sizeof(BTHX_VERSION)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
      }
      ver = (PBTHX_VERSION)rctx->InBuf;
      if (ver->Version != BTHX_DDI_VERSION_1) {
        WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
        return;
      }
      d->BthxVersionSet = TRUE;
      ++d->BthxSetVerCount;
      WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
      return;
    }

    case IOCTL_BTHX_QUERY_CAPABILITIES:
    {
      PBTHX_CAPABILITIES caps;
      if (!rctx->OutBuf || rctx->OutLen < sizeof(BTHX_CAPABILITIES)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
      }
      caps = (PBTHX_CAPABILITIES)rctx->OutBuf;
      RtlZeroMemory(caps, sizeof(*caps));
      caps->MaxAclTransferInSize = 1024u;
      caps->ScoSupport           = ScoSupportHCIBypass;
      caps->MaxScoChannels       = 1u;
      caps->IsDeviceIdleCapable  = FALSE;
      caps->IsDeviceWakeCapable  = FALSE;
      ++d->BthxQueryCapsCount;
      WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(BTHX_CAPABILITIES));
      return;
    }

    case IOCTL_BTHX_WRITE_HCI:
    {
      PBTHX_HCI_READ_WRITE_CONTEXT rw;
      ULONG need;
      NTSTATUS st;

      if (!rctx->InBuf || rctx->InLen < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
      }
      rw = (PBTHX_HCI_READ_WRITE_CONTEXT)rctx->InBuf;
      if (rw->DataLen == 0u || rw->DataLen > MTK_BT6631_HCI_MAX_PKT_BYTES) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
      }
      need = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + rw->DataLen;
      if (rctx->InLen < need) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
      }
      if (rw->Type != HciPacketCommand && rw->Type != HciPacketAclData) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
      }

      WdfSpinLockAcquire(d->TxLock);
      d->TxH4Buf[0] = rw->Type;
      RtlCopyMemory(d->TxH4Buf + 1u, rw->Data, rw->DataLen);
      ++d->BthxWriteHciCount;
      if (rw->Type == HciPacketCommand) {
        ++d->HciCmdCount;
        if (rw->DataLen >= 2u) {
          d->LastHciOpcode = (ULONG)rw->Data[0] | ((ULONG)rw->Data[1] << 8);
        }
      } else {
        ++d->HciAclTxCount;
      }
      d->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
      st = TransmitStpPacketLocked(d, MTK_STP_CH_BT, d->TxH4Buf, (uint16_t)(rw->DataLen + 1u));
      WdfSpinLockRelease(d->TxLock);

      /* Snap back immediately to 2 ms active poll on outgoing HCI traffic */
      if (d->Running && d->RxPollTimer) {
        if (d->RxIdleTimer) (VOID)WdfTimerStop(d->RxIdleTimer, FALSE);
        WdfTimerStart(d->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_BT6631_POLL_MS));
      }

      /* Complete any HCI events/ACL that arrived without holding TxLock */
      FlushPendingReads(d);

      if (!NT_SUCCESS(st)) {
        WdfRequestComplete(Request, st);
        return;
      }
      if (rctx->OutBuf && rctx->OutLen >= sizeof(ULONG)) {
        *(PULONG)rctx->OutBuf = rw->DataLen;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
      } else {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, rw->DataLen);
      }
      return;
    }

    case IOCTL_BTHX_READ_HCI:
    {
      MTK_BT6631_HCI_RX_SLOT localSlot;
      MTK_BT6631_HCI_RX_RING *ring = &d->EventRx;
      WDFQUEUE targetQueue = d->PendingEventQueue;
      UCHAR reqType = 0u;
      BOOLEAN havePkt = FALSE;
      NTSTATUS st;

      if (!rctx->OutBuf || rctx->OutLen < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + 4u) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
      }

      /*
       * Per Microsoft BthX DDI (IOCTL_BTHX_READ_HCI):
       * InputBuffer points to a UCHAR / BTHX_HCI_PACKET_TYPE specifying whether
       * bthmini is reading HciPacketEvent (0x04) or HciPacketAclData (0x02).
       */
      if (rctx->InBuf && rctx->InLen >= sizeof(UCHAR)) {
        reqType = *(const UCHAR *)rctx->InBuf;
      } else {
        UCHAR outHint = ((PBTHX_HCI_READ_WRITE_CONTEXT)rctx->OutBuf)->Type;
        if (outHint == HciPacketEvent || outHint == HciPacketAclData) {
          reqType = outHint;
        }
      }

      if (reqType == HciPacketAclData) {
        ring = &d->AclRx;
        targetQueue = d->PendingAclQueue;
      } else if (reqType == HciPacketEvent) {
        ring = &d->EventRx;
        targetQueue = d->PendingEventQueue;
      } else if (reqType != 0u) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
      }

      WdfSpinLockAcquire(d->RxLock);
      ++d->BthxReadHciCount;
      if (reqType == 0u && d->EventRx.Count == 0u && d->AclRx.Count > 0u) {
        ring = &d->AclRx;
      }
      if (ring->Count > 0u) {
        localSlot = ring->Slots[ring->Head];
        ring->Head = (ring->Head + 1u) % MTK_BT6631_HCI_RX_SLOTS;
        --ring->Count;
        havePkt = TRUE;
      } else {
        st = WdfRequestForwardToIoQueue(Request, targetQueue);
        WdfSpinLockRelease(d->RxLock);
        if (!NT_SUCCESS(st)) {
          WdfRequestComplete(Request, st);
        }
        return;
      }
      WdfSpinLockRelease(d->RxLock);

      if (havePkt) {
        st = FillReadHciRequest(Request, localSlot.Type, localSlot.Data, localSlot.Len);
        if (!NT_SUCCESS(st)) {
          WdfRequestComplete(Request, st);
        }
      }
      return;
    }

    default:
      WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
      return;
  }
}

static void HandleDiagIoctl(MTK_BT6631_DEV_CTX *d, WDFREQUEST Request, ULONG Code) {
  if (Code == IOCTL_MTK_BT6631_GET_TELEMETRY) {
    MTK_BT6631_TELEMETRY *out = NULL;
    size_t len = 0;
    NTSTATUS st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_BT6631_TELEMETRY), (PVOID *)&out, &len);
    if (!NT_SUCCESS(st)) {
      WdfRequestComplete(Request, st);
      return;
    }
    FillTelemetry(d, out);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(MTK_BT6631_TELEMETRY));
    return;
  }
  if (Code == IOCTL_MTK_BT6631_RUN_WMT_CHECK) {
    BOOLEAN ok = RunWmtBootstrap(d);
    WdfRequestCompleteWithInformation(Request, ok ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR, 0);
    return;
  }
  WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
}

VOID MtkBt6631IoDeviceControl(
  WDFQUEUE Queue, WDFREQUEST Request,
  size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
  WDFDEVICE dev = WdfIoQueueGetDevice(Queue);
  MTK_BT6631_DEV_CTX *d = MtkBt6631DevCtx(dev);
  UNREFERENCED_PARAMETER(OutputBufferLength);
  UNREFERENCED_PARAMETER(InputBufferLength);

  if (IsBthxIoctl(IoControlCode)) {
    HandleBthxRequest(d, Request, IoControlCode);
    return;
  }
  if (IoControlCode == IOCTL_MTK_BT6631_GET_TELEMETRY || IoControlCode == IOCTL_MTK_BT6631_RUN_WMT_CHECK) {
    HandleDiagIoctl(d, Request, IoControlCode);
    return;
  }

#ifndef MTK_BT6631_VM_TEST
  /* Production Lower Filter: pass non-BTHX IOCTLs cleanly down to PDO */
  {
    WDF_REQUEST_SEND_OPTIONS opt;
    d->LastOtherIoctl = IoControlCode;
    ++d->OtherIoctlCount;
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    WdfRequestFormatRequestUsingCurrentType(Request);
    if (!WdfRequestSend(Request, WdfDeviceGetIoTarget(dev), &opt)) {
      WdfRequestComplete(Request, WdfRequestGetStatus(Request));
    }
    return;
  }
#else
  WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
#endif
}

VOID MtkBt6631IoInternalDeviceControl(
  WDFQUEUE Queue, WDFREQUEST Request,
  size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
  MtkBt6631IoDeviceControl(Queue, Request, OutputBufferLength, InputBufferLength, IoControlCode);
}

VOID MtkBt6631CtlIoDeviceControl(
  WDFQUEUE Queue, WDFREQUEST Request,
  size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
  MTK_BT6631_CTL_CTX *ctl = MtkBt6631CtlCtx(WdfIoQueueGetDevice(Queue));
  UNREFERENCED_PARAMETER(OutputBufferLength);
  UNREFERENCED_PARAMETER(InputBufferLength);
  if (!ctl || !ctl->Parent) {
    WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
    return;
  }
  HandleDiagIoctl(ctl->Parent, Request, IoControlCode);
}

static BOOLEAN IsAllowedCameraGpioPin(uint32_t Pin) {
  switch (Pin) {
    case 16u:  /* Front RST */
    case 17u:  /* Front PDN */
    case 19u:  /* Rear PDN */
    case 20u:  /* Rear RST */
    case 126u: /* Front MCLK (CMMCLK0) */
    case 128u: /* Rear MCLK (CMMCLK2) */
    case 156u: /* VCAMAF */
    case 157u: /* VCAMA */
    case 158u: /* VCAMD */
    case 159u: /* VCAMIO */
      return TRUE;
    default:
      return FALSE;
  }
}

static BOOLEAN HandleCamGpioCtrlLocked(
  MTK_BT6631_DEV_CTX *d,
  const MTK_BT6631_CAM_GPIO_REQ *reqIn,
  MTK_BT6631_CAM_GPIO_RESP *resp)
{
  MTK_BT6631_CAM_GPIO_REQ reqCopy;
  const MTK_BT6631_CAM_GPIO_REQ *req = &reqCopy;
  uint32_t reg, val, shift, bit;
  if (!reqIn || !resp) return FALSE;
  reqCopy = *reqIn; /* METHOD_BUFFERED aliases input & output SystemBuffer! */
  RtlZeroMemory(resp, sizeof(*resp));
  /* Allow camera GPIO/SPM proxy even when Bluetooth is idle in D3: GPIO/SPM MMIO
   * remains mapped from PrepareHardware through ReleaseHardware. */
  if (!d || !d->HardwareReady || !d->BankVa[MTK_CONNSYS_REG_GPIO] || !d->BankVa[MTK_CONNSYS_REG_SPM]) {
    return FALSE;
  }

  if (req->Op == MTK_BT6631_CAM_OP_QUERY_CAM_PWR) {
    uint32_t sta1 = 0, sta2 = 0, con = 0;
    (void)HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS, &sta1);
    (void)HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS_2ND, &sta2);
    (void)HwRead32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, &con);
    if (req->Value != 0u && (((sta1 & (1u << 23)) == 0u) || ((sta2 & (1u << 23)) == 0u))) {
      uint32_t polls;
      con |= (1u << 2); (void)HwWrite32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, con);
      con |= (1u << 3); (void)HwWrite32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, con);
      for (polls = 0; polls < 1000u; ++polls) {
        (void)HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS, &sta1);
        (void)HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS_2ND, &sta2);
        if ((sta1 & (1u << 23)) && (sta2 & (1u << 23))) break;
        KeStallExecutionProcessor(10u);
      }
      KeStallExecutionProcessor(100u);
      con &= ~(1u << 4); (void)HwWrite32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, con);
      con &= ~(1u << 1); (void)HwWrite32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, con);
      con |=  (1u << 0); (void)HwWrite32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, con);
      con &= ~(1u << 8); (void)HwWrite32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, con);
      for (polls = 0; polls < 1000u; ++polls) {
        (void)HwRead32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, &con);
        if ((con & (1u << 12)) == 0u) break;
        KeStallExecutionProcessor(10u);
      }
      if (d->BankVa[MTK_CONNSYS_REG_INFRACFG_AO]) {
        (void)HwWrite32(d, MTK_CONNSYS_REG_INFRACFG_AO, 0x02D8u, 0x00000005u);
      }
      (void)HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS, &sta1);
      (void)HwRead32(d, MTK_CONNSYS_REG_SPM, 0x035Cu, &con);
    }
    resp->Ok = 1u;
    resp->PwrStatus = sta1;
    resp->CamPwrCon = con;
    return TRUE;
  }

  if (!IsAllowedCameraGpioPin(req->Pin)) {
    return FALSE;
  }

  if (req->Op == MTK_BT6631_CAM_OP_SET_MODE) {
    if (req->Pin != 126u && req->Pin != 128u) return FALSE;
    if (req->Value > 1u) return FALSE;
    reg = 0x0300u + (req->Pin / 8u) * 0x10u;
    shift = (req->Pin % 8u) * 4u;
    if (!HwRead32(d, MTK_CONNSYS_REG_GPIO, reg, &val)) return FALSE;
    val = (val & ~(0xFu << shift)) | ((req->Value & 0x7u) << shift);
    if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, reg, val)) return FALSE;
    resp->Ok = 1u;
    resp->PinReadback = val;
    return TRUE;
  }

  if (req->Op == MTK_BT6631_CAM_OP_SET_OUTPUT) {
    /* Set Mode 0 first */
    reg = 0x0300u + (req->Pin / 8u) * 0x10u;
    shift = (req->Pin % 8u) * 4u;
    if (!HwRead32(d, MTK_CONNSYS_REG_GPIO, reg, &val)) return FALSE;
    val &= ~(0xFu << shift);
    if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, reg, val)) return FALSE;

    /* Set DOUT value */
    reg = 0x0100u + (req->Pin / 32u) * 0x10u;
    bit = 1u << (req->Pin % 32u);
    if (!HwRead32(d, MTK_CONNSYS_REG_GPIO, reg, &val)) return FALSE;
    val = req->Value ? (val | bit) : (val & ~bit);
    if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, reg, val)) return FALSE;

    /* Set DIR = output (1) */
    reg = 0x0000u + (req->Pin / 32u) * 0x10u;
    if (!HwRead32(d, MTK_CONNSYS_REG_GPIO, reg, &val)) return FALSE;
    val |= bit;
    if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, reg, val)) return FALSE;

    resp->Ok = 1u;
    resp->PinReadback = req->Value ? 1u : 0u;
    return TRUE;
  }

  return FALSE;
}

/* Strictly allowlisted USB OTG DRVBUS (GPIO 86, sc,drvbus-gpio) proxy.
 * Uses atomic DOUT_SET (0x124) / DOUT_CLR (0x128) & DIR_SET (0x024) bit 22. */
static BOOLEAN HandleUsbDrvbusCtrlLocked(
  MTK_BT6631_DEV_CTX *d,
  const MTK_BT6631_USB_DRVBUS_REQ *reqIn,
  MTK_BT6631_USB_DRVBUS_RESP *resp)
{
  uint32_t op;
  uint32_t modeReg = 0, dirReg = 0, doutReg = 0, dinReg = 0;
  const uint32_t bit = (1u << 22); /* GPIO 86 = bank 2, bit 22 */
  if (!reqIn || !resp) return FALSE;
  op = reqIn->Op; /* Copy before overwriting shared METHOD_BUFFERED buffer */
  RtlZeroMemory(resp, sizeof(*resp));
  /* Allow USB DRVBUS GPIO 86 proxy even when Bluetooth is idle in D3. */
  if (!d || !d->HardwareReady || !d->BankVa[MTK_CONNSYS_REG_GPIO]) return FALSE;

  if (op == MTK_BT6631_DRVBUS_OP_LOW || op == MTK_BT6631_DRVBUS_OP_HIGH) {
    /* Ensure GPIO 86 Mode 0 (GPIO) in reg 0x3A0 bits [27:24] */
    if (!HwRead32(d, MTK_CONNSYS_REG_GPIO, 0x03A0u, &modeReg)) return FALSE;
    if (((modeReg >> 24) & 0xFu) != 0u) {
      modeReg &= ~(0xFu << 24);
      if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, 0x03A0u, modeReg)) return FALSE;
    }
    /* Atomic DOUT_SET (0x124) / DOUT_CLR (0x128) before/with DIR_SET (0x024) */
    if (op == MTK_BT6631_DRVBUS_OP_HIGH) {
      if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, 0x0124u, bit)) return FALSE;
    } else {
      if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, 0x0128u, bit)) return FALSE;
    }
    if (!HwWrite32(d, MTK_CONNSYS_REG_GPIO, 0x0024u, bit)) return FALSE;
  } else if (op != MTK_BT6631_DRVBUS_OP_QUERY) {
    return FALSE;
  }

  (void)HwRead32(d, MTK_CONNSYS_REG_GPIO, 0x03A0u, &modeReg);
  (void)HwRead32(d, MTK_CONNSYS_REG_GPIO, 0x0020u, &dirReg);
  (void)HwRead32(d, MTK_CONNSYS_REG_GPIO, 0x0120u, &doutReg);
  (void)HwRead32(d, MTK_CONNSYS_REG_GPIO, 0x0220u, &dinReg);
  resp->Ok      = 1u;
  resp->ModeVal = (modeReg >> 24) & 0xFu;
  resp->DirVal  = (dirReg & bit) ? 1u : 0u;
  resp->DoutVal = (doutReg & bit) ? 1u : 0u;
  resp->DinVal  = (dinReg & bit) ? 1u : 0u;
  return TRUE;
}

VOID MtkBt6631CtlIoInternalDeviceControl(
  WDFQUEUE Queue, WDFREQUEST Request,
  size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
  MTK_BT6631_CTL_CTX *ctl = MtkBt6631CtlCtx(WdfIoQueueGetDevice(Queue));
  if (WdfRequestGetRequestorMode(Request) != KernelMode) {
    WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
    return;
  }
  if (!ctl || !ctl->Parent) {
    WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
    return;
  }

  if (IoControlCode == IOCTL_MTK_BT6631_CAM_GPIO_CTRL) {
    MTK_BT6631_CAM_GPIO_REQ *req = NULL;
    MTK_BT6631_CAM_GPIO_RESP *resp = NULL;
    NTSTATUS st;
    BOOLEAN ok;
    st = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
    if (!NT_SUCCESS(st)) { WdfRequestComplete(Request, st); return; }
    st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*resp), (PVOID *)&resp, NULL);
    if (!NT_SUCCESS(st)) { WdfRequestComplete(Request, st); return; }
    WdfSpinLockAcquire(ctl->Parent->TxLock);
    ok = HandleCamGpioCtrlLocked(ctl->Parent, req, resp);
    WdfSpinLockRelease(ctl->Parent->TxLock);
    if (!ok) {
      WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
      return;
    }
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(*resp));
    return;
  }

  if (IoControlCode == IOCTL_MTK_BT6631_USB_DRVBUS_CTRL) {
    MTK_BT6631_USB_DRVBUS_REQ *req = NULL;
    MTK_BT6631_USB_DRVBUS_RESP *resp = NULL;
    NTSTATUS st;
    BOOLEAN ok;
    st = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
    if (!NT_SUCCESS(st)) { WdfRequestComplete(Request, st); return; }
    st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*resp), (PVOID *)&resp, NULL);
    if (!NT_SUCCESS(st)) { WdfRequestComplete(Request, st); return; }
    WdfSpinLockAcquire(ctl->Parent->TxLock);
    ok = HandleUsbDrvbusCtrlLocked(ctl->Parent, req, resp);
    WdfSpinLockRelease(ctl->Parent->TxLock);
    if (!ok) {
      WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
      return;
    }
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(*resp));
    return;
  }

  if (IoControlCode != IOCTL_MTK_BT6631_GET_DISPLAY_POWER) {
    WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
    return;
  }
  if (InputBufferLength != 0) {
    WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
    return;
  }
  MTK_BT6631_DISPLAY_POWER_STATUS *out;
  const BOOLEAN includeGce = OutputBufferLength >= sizeof(*out);
  const size_t responseBytes = includeGce ? sizeof(*out) : MTK_BT6631_DISPLAY_POWER_V1_SIZE;
  NTSTATUS st = WdfRequestRetrieveOutputBuffer(Request, responseBytes, (PVOID *)&out, NULL);
  if (!NT_SUCCESS(st)) {
    WdfRequestComplete(Request, st);
    return;
  }

  MTK_BT6631_DEV_CTX *d = ctl->Parent;
  uint32_t state, state2, gates = 0;
  WdfSpinLockAcquire(d->TxLock);
  /* Allow Mali GPU display-power SPM query even when Bluetooth is idle in D3:
   * SPM & INFRACFG_AO MMIO stay mapped from PrepareHardware through ReleaseHardware. */
  BOOLEAN ready = d->HardwareReady && HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS, &state) &&
                  HwRead32(d, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS_2ND, &state2) &&
                  (!includeGce || HwRead32(d, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_CG0_STA, &gates));
  WdfSpinLockRelease(d->TxLock);
  if (!ready || state == MAXULONG || state2 == MAXULONG || gates == MAXULONG) {
    WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
    return;
  }

  const uint32_t mask = MTK_BT6631_DISPLAY_POWER_DISP | MTK_BT6631_DISPLAY_POWER_OTHER_MM;
  const MTK_BT6631_DISPLAY_POWER_STATUS snapshot = {(uint32_t)responseBytes,
      includeGce ? MTK_BT6631_DISPLAY_POWER_VERSION : 1u, state & mask, state2 & mask, gates & MTK_BT6631_DISPLAY_GCE_GATES};
  RtlCopyMemory(out, &snapshot, responseBytes);
  WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, responseBytes);
}

static NTSTATUS ConfigureDisplayPowerQueue(WDFDEVICE Device) {
  WDF_IO_QUEUE_CONFIG config;
  WDFQUEUE queue;
  WDF_IO_QUEUE_CONFIG_INIT(&config, WdfIoQueueDispatchParallel);
  config.PowerManaged = WdfFalse;
  config.EvtIoInternalDeviceControl = MtkBt6631CtlIoInternalDeviceControl;
  NTSTATUS st = WdfIoQueueCreate(Device, &config, WDF_NO_OBJECT_ATTRIBUTES, &queue);
  if (!NT_SUCCESS(st)) {
    return st;
  }
  st = WdfDeviceConfigureRequestDispatching(Device, queue, WdfRequestTypeDeviceControlInternal);
  if (!NT_SUCCESS(st)) WdfObjectDelete(queue);
  return st;
}

static NTSTATUS NTAPI OnBtPowerSetting(
  _In_ LPCGUID SettingGuid,
  _In_reads_bytes_(ValueLength) PVOID Value,
  _In_ ULONG ValueLength,
  _Inout_opt_ PVOID Ctx)
{
  MTK_BT6631_DEV_CTX *d = (MTK_BT6631_DEV_CTX *)Ctx;
  ULONG val;
  LONG next;
  if (!d || !SettingGuid || !Value || ValueLength < sizeof(ULONG)) return STATUS_SUCCESS;
  val = *(const ULONG *)Value;
  if (RtlEqualMemory(SettingGuid, &gBtConsoleDisplayGuid, sizeof(GUID))) {
    next = (val == 0U) ? 1 : 0;
    if (InterlockedExchange(&d->DisplayOff, next) != next && next == 0 && d->Running && d->RxPollTimer) {
      d->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
      if (d->RxIdleTimer) (VOID)WdfTimerStop(d->RxIdleTimer, FALSE);
      WdfTimerStart(d->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_BT6631_POLL_MS));
    }
  }
  return STATUS_SUCCESS;
}

VOID MtkBt6631RxPollTimer(WDFTIMER Timer) {
  MTK_BT6631_DEV_CTX *d = MtkBt6631DevCtx(WdfTimerGetParentObject(Timer));
  BOOLEAN gotRx = FALSE;
  ULONGLONG nowMs;
  if (!d || !d->Running) return;
  WdfSpinLockAcquire(d->TxLock);
  gotRx = DrainRxWire(d);
  WdfSpinLockRelease(d->TxLock);
  FlushPendingReads(d);
  if (d->Running) {
    BOOLEAN dispOff = (InterlockedCompareExchange(&d->DisplayOff, 0, 0) != 0) ? TRUE : FALSE;
    nowMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
    if (gotRx || (nowMs - d->LastActivityMs) < 1000ULL || !d->RxIdleTimer) {
      if (d->RxIdleTimer) (VOID)WdfTimerStop(d->RxIdleTimer, FALSE);
      WdfTimerStart(d->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_BT6631_POLL_MS));
    } else if (dispOff) {
      if (d->RxPollTimer) (VOID)WdfTimerStop(d->RxPollTimer, FALSE);
      WdfTimerStart(d->RxIdleTimer, WDF_REL_TIMEOUT_IN_MS(MTK_BT6631_IDLE_OFF_POLL_MS));
    } else {
      if (d->RxPollTimer) (VOID)WdfTimerStop(d->RxPollTimer, FALSE);
      WdfTimerStart(d->RxIdleTimer, WDF_REL_TIMEOUT_IN_MS(MTK_BT6631_IDLE_ON_POLL_MS));
    }
  }
}

/* ==================== PnP / Power Lifecycle ==================== */

#ifndef MTK_BT6631_VM_TEST
static MTK_CONNSYS_REG_BANK MatchBankByPhys(ULONGLONG Pa) {
  switch (Pa) {
    case MTK_BT6631_PA_BTIF:             return MTK_CONNSYS_REG_BTIF;
    case MTK_BT6631_PA_CONSYS_MCU:       return MTK_CONNSYS_REG_CONSYS_MCU;
    case MTK_BT6631_PA_MCU_TOP_MISC_OFF: return MTK_CONNSYS_REG_MCU_TOP_MISC_OFF;
    case MTK_BT6631_PA_CONSYS_CHIPID:    return MTK_CONNSYS_REG_CONSYS_CHIPID;
    case MTK_BT6631_PA_CONSYS_MEM_PDN:   return MTK_CONNSYS_REG_CONSYS_MEM_PDN;
    case MTK_BT6631_PA_MCU_TOP_MISC_ON:  return MTK_CONNSYS_REG_MCU_TOP_MISC_ON;
    case MTK_BT6631_PA_CONSYS_RF_SPI:    return MTK_CONNSYS_REG_CONSYS_RF_SPI;
    case MTK_BT6631_PA_INFRACFG_AO:      return MTK_CONNSYS_REG_INFRACFG_AO;
    case MTK_BT6631_PA_SPM:              return MTK_CONNSYS_REG_SPM;
    case MTK_BT6631_PA_TOPRGU:           return MTK_CONNSYS_REG_TOPRGU;
    case MTK_BT6631_PA_GPIO:             return MTK_CONNSYS_REG_GPIO;
    case MTK_BT6631_PA_IOCFG_CONNSYS:    return MTK_CONNSYS_REG_IOCFG_CONNSYS;
    default:                      return MTK_CONNSYS_REG_BANK_COUNT;
  }
}
#endif

NTSTATUS MtkBt6631PrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated) {
  MTK_BT6631_DEV_CTX *d = MtkBt6631DevCtx(Device);
  WDFDRIVER drv = WdfDeviceGetDriver(Device);
  UNREFERENCED_PARAMETER(Raw);

  WriteDiagDword(drv, L"DiagStage", 3u);
  if (!VerifyMT6789Board()) {
    WriteDiagDword(drv, L"DiagStage", 0xE001u);
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }
  WriteDiagDword(drv, L"DiagStage", 4u);

#ifdef MTK_BT6631_VM_TEST
  MtkStpParserInit(&d->StpRxParser, MTK_STP_MODE_MAND_BTIF, true, OnStpRxPacket, d);
#else
  /* Native-verified MediaTek MT6789 BTIF Mandatory STP wire format: crc=0x0000 */
  MtkStpParserInit(&d->StpRxParser, MTK_STP_MODE_MAND_BTIF, false, OnStpRxPacket, d);
#endif
  d->StpTxSeq = 0u;

#ifdef MTK_BT6631_VM_TEST
  UNREFERENCED_PARAMETER(Translated);
  MtkBt6631SimInit(&d->Sim);
  d->ChipId          = MTK_BT6631_CONSYS_EXPECT_CHIPID;
  d->HwVer           = MTK_BT6631_CONSYS_EXPECT_HWVER;
  d->AdieChipId      = MTK_BT6631_ADIE_MT6631;
  d->MappedMmioCount = 0u;
  return STATUS_SUCCESS;
#else
  {
    ULONG i, count = WdfCmResourceListGetCount(Translated);
    for (i = 0; i < count; ++i) {
      PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(Translated, i);
      if (!desc || desc->Type != CmResourceTypeMemory) continue;
      /* Hard guard: NEVER map PWRAP (0x10026000) or I2C5 (0x11017000) owned by BAT0 */
      if (desc->u.Memory.Start.QuadPart == MTK_BT6631_PA_PWRAP ||
          desc->u.Memory.Start.QuadPart == 0x11017000ULL) {
        return STATUS_ACCESS_DENIED;
      }
      if (desc->u.Memory.Length == MTK_BT6631_MMIO_PAGE_SIZE) {
        MTK_CONNSYS_REG_BANK bank = MatchBankByPhys((ULONGLONG)desc->u.Memory.Start.QuadPart);
        if (bank < MTK_CONNSYS_REG_BANK_COUNT && d->BankVa[bank] == NULL) {
          d->BankVa[bank] = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, MTK_BT6631_MMIO_PAGE_SIZE,
                                                   PAGE_READWRITE | PAGE_NOCACHE);
          if (!d->BankVa[bank]) return STATUS_INSUFFICIENT_RESOURCES;
          ++d->MappedMmioCount;
        }
      }
    }
    if (!d->BankVa[MTK_CONNSYS_REG_BTIF] || !d->BankVa[MTK_CONNSYS_REG_CONSYS_MCU] ||
        !d->BankVa[MTK_CONNSYS_REG_INFRACFG_AO] || !d->BankVa[MTK_CONNSYS_REG_SPM]) {
      return STATUS_RESOURCE_TYPE_NOT_FOUND;
    }
    {
      MTK_CONNSYS_IO_OPS ops;
      MTK_CONNSYS_PROBE_INFO info;
      uint32_t idleReg = 0u;
      uint32_t adieSel = 0u;
      RtlZeroMemory(&info, sizeof(info));
      MakeHwOps(d, &ops);
      if (MtkConnSysReadStatusSnapshot(&ops, &info) == MTK_CONNSYS_OK) {
        d->ChipId = info.ChipId;
        d->HwVer  = info.HwVer;
      }
      (void)MtkConnSysClockGateBtif(&ops, true);
      (void)MtkBt6631ifInitPio(&ops, false);

      /* Detect UEFI CONNSYS.EFI --arm-bt-handoff state (ConnSys+BT already running at 0x1D1E) */
      if (info.PwrStatusOn && info.ChipId == MTK_BT6631_CONSYS_EXPECT_CHIPID &&
          HwRead32(d, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_IDLE_STATUS, &idleReg) &&
          idleReg == MTK_BT6631_CONSYS_IDLE_MAGIC) {
        if (HwRead32(d, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_ADIE_SEL, &adieSel)) {
          d->AdieChipId = ((adieSel & (1u << 8)) != 0u) ? MTK_BT6631_ADIE_MT6631 : MTK_BT6631_ADIE_MT6635;
        }
        (void)MtkBt6631ifWakeupConnSys(&ops);
        DrainRxWire(d);
        d->WmtReady = TRUE;
        d->BtFuncOn = TRUE;
      }
      WriteDiagDword(drv, L"DiagIdleReg", idleReg);
      WriteDiagDword(drv, L"DiagPwrOn", info.PwrStatusOn ? 1u : 0u);
      FlushDiagBreadcrumbs(d, 6u);
    }
    d->HardwareReady = TRUE;
    return STATUS_SUCCESS;
  }
#endif
}

NTSTATUS MtkBt6631D0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
  MTK_BT6631_DEV_CTX *d = MtkBt6631DevCtx(Device);
  UNREFERENCED_PARAMETER(PreviousState);

  WdfSpinLockAcquire(d->TxLock);
  d->Running = TRUE;
  d->LastActivityMs = (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
  WdfSpinLockRelease(d->TxLock);

  InterlockedExchange(&d->DisplayOff, 0);
  if (!d->ConsoleCallback) {
    (VOID)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
                                         &gBtConsoleDisplayGuid, OnBtPowerSetting, d, &d->ConsoleCallback);
  }

  FlushDiagBreadcrumbs(d, 7u);
#ifdef MTK_BT6631_VM_TEST
  (void)RunWmtBootstrap(d);
#else
  WdfTimerStart(d->RxPollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_BT6631_POLL_MS));
#endif
  return STATUS_SUCCESS;
}

NTSTATUS MtkBt6631D0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState) {
  MTK_BT6631_DEV_CTX *d = MtkBt6631DevCtx(Device);
  UNREFERENCED_PARAMETER(TargetState);

  if (d->ConsoleCallback) {
    (VOID)PoUnregisterPowerSettingCallback(d->ConsoleCallback);
    d->ConsoleCallback = NULL;
  }

  WdfSpinLockAcquire(d->TxLock);
  d->Running = FALSE;
  WdfSpinLockRelease(d->TxLock);
  WdfTimerStop(d->RxPollTimer, TRUE);
  if (d->RxIdleTimer) WdfTimerStop(d->RxIdleTimer, TRUE);
  FlushDiagBreadcrumbs(d, 98u);
  return STATUS_SUCCESS;
}

NTSTATUS MtkBt6631ReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated) {
  MTK_BT6631_DEV_CTX *d = MtkBt6631DevCtx(Device);
  ULONG i;
  UNREFERENCED_PARAMETER(Translated);

#ifdef MTK_BT6631_DISPLAY_POWER_PROVIDER
  WdfSpinLockAcquire(d->TxLock);
#endif
  d->HardwareReady = FALSE;
  d->Running = FALSE;
#ifdef MTK_BT6631_DISPLAY_POWER_PROVIDER
  WdfSpinLockRelease(d->TxLock);
#endif
  WdfTimerStop(d->RxPollTimer, TRUE);
  if (d->RxIdleTimer) WdfTimerStop(d->RxIdleTimer, TRUE);
  FlushDiagBreadcrumbs(d, 99u);

  if (d->ControlDevice) {
    WdfObjectDelete(d->ControlDevice);
    d->ControlDevice = NULL;
  }

  for (i = 0; i < MTK_CONNSYS_REG_BANK_COUNT; ++i) {
    if (d->BankVa[i]) {
      MmUnmapIoSpace(d->BankVa[i], MTK_BT6631_MMIO_PAGE_SIZE);
      d->BankVa[i] = NULL;
    }
  }
  d->MappedMmioCount = 0u;
  return STATUS_SUCCESS;
}

NTSTATUS MtkBt6631DeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDF_OBJECT_ATTRIBUTES reqAttrs;
  WDF_IO_QUEUE_CONFIG qcfg;
  WDF_TIMER_CONFIG tcfg;
  WDFDEVICE device;
  MTK_BT6631_DEV_CTX *d;
  NTSTATUS st;

#ifdef MTK_BT6631_VM_TEST
  {
    DECLARE_CONST_UNICODE_STRING(devName, MTK_BT6631_NT_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(sddlVm, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;WD)");
    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BLUETOOTH);
    WdfDeviceInitSetDeviceClass(DeviceInit, &gMtkBt6631VmClassGuid);
    st = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceInitAssignSDDLString(DeviceInit, &sddlVm);
    if (!NT_SUCCESS(st)) return st;
  }
#else
  WdfFdoInitSetFilter(DeviceInit);
#endif

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&reqAttrs, MTK_BT6631_REQ_CTX);
  WdfDeviceInitSetRequestAttributes(DeviceInit, &reqAttrs);
  WdfDeviceInitSetIoInCallerContextCallback(DeviceInit, MtkBt6631IoInCallerContext);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDevicePrepareHardware = MtkBt6631PrepareHardware;
  pnp.EvtDeviceReleaseHardware = MtkBt6631ReleaseHardware;
  pnp.EvtDeviceD0Entry         = MtkBt6631D0Entry;
  pnp.EvtDeviceD0Exit          = MtkBt6631D0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_BT6631_DEV_CTX);
  st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(st)) return st;

  d = MtkBt6631DevCtx(device);
  RtlZeroMemory(d, sizeof(*d));
  d->Device = device;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfSpinLockCreate(&attrs, &d->RxLock);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfSpinLockCreate(&attrs, &d->TxLock);
  if (!NT_SUCCESS(st)) return st;

  /* Dispatch-level adaptive RX timers: 2 ms active burst, coalesced 50/500 ms idle */
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject   = device;
  attrs.ExecutionLevel = WdfExecutionLevelDispatch;
  WDF_TIMER_CONFIG_INIT(&tcfg, MtkBt6631RxPollTimer);
  tcfg.AutomaticSerialization = FALSE;
  st = WdfTimerCreate(&tcfg, &attrs, &d->RxPollTimer);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject   = device;
  attrs.ExecutionLevel = WdfExecutionLevelDispatch;
  WDF_TIMER_CONFIG_INIT(&tcfg, MtkBt6631RxPollTimer);
  tcfg.AutomaticSerialization = FALSE;
  tcfg.TolerableDelay = 100;
  st = WdfTimerCreate(&tcfg, &attrs, &d->RxIdleTimer);
  if (!NT_SUCCESS(st)) return st;

  /* Parallel default queue so WRITE_HCI and READ_HCI never block each other */
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchParallel);
  qcfg.EvtIoDeviceControl         = MtkBt6631IoDeviceControl;
  qcfg.EvtIoInternalDeviceControl = MtkBt6631IoInternalDeviceControl;
  st = WdfIoQueueCreate(device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
  if (!NT_SUCCESS(st)) return st;

  /* Separate manual queues for pending HCI Event (0x04) and ACL (0x02) READ_HCI requests */
  WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchManual);
  st = WdfIoQueueCreate(device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &d->PendingEventQueue);
  if (!NT_SUCCESS(st)) return st;

  WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchManual);
  st = WdfIoQueueCreate(device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &d->PendingAclQueue);
  if (!NT_SUCCESS(st)) return st;

#ifdef MTK_BT6631_VM_TEST
  {
    UNICODE_STRING dosLink;
    RtlInitUnicodeString(&dosLink, MTK_BT6631_DOS_DEVICE_NAME);
    st = WdfDeviceCreateSymbolicLink(device, &dosLink);
    if (!NT_SUCCESS(st)) return st;
  }
  UNREFERENCED_PARAMETER(Driver);
#else
  /* Separate KMDF Control Device for mtkbtstat.exe telemetry without disturbing bthmini FDO */
  {
    PWDFDEVICE_INIT ctlInit;
    DECLARE_CONST_UNICODE_STRING(ctlName, MTK_BT6631_NT_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(ctlLink, MTK_BT6631_DOS_DEVICE_NAME);
    ctlInit = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (ctlInit != NULL) {
      WdfDeviceInitSetDeviceType(ctlInit, FILE_DEVICE_BLUETOOTH);
      if (NT_SUCCESS(WdfDeviceInitAssignName(ctlInit, &ctlName))) {
        WDF_OBJECT_ATTRIBUTES ctlAttrs;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&ctlAttrs, MTK_BT6631_CTL_CTX);
        if (NT_SUCCESS(WdfDeviceCreate(&ctlInit, &ctlAttrs, &d->ControlDevice))) {
          MtkBt6631CtlCtx(d->ControlDevice)->Parent = d;
          WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchSequential);
          qcfg.PowerManaged = WdfFalse;
          qcfg.EvtIoDeviceControl = MtkBt6631CtlIoDeviceControl;
          if (NT_SUCCESS(WdfIoQueueCreate(d->ControlDevice, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, NULL)) &&
              NT_SUCCESS(WdfDeviceCreateSymbolicLink(d->ControlDevice, &ctlLink))) {
            (void)ConfigureDisplayPowerQueue(d->ControlDevice);
            WdfControlFinishInitializing(d->ControlDevice);
          } else {
            WdfObjectDelete(d->ControlDevice);
            d->ControlDevice = NULL;
          }
        }
      } else {
        WdfDeviceInitFree(ctlInit);
      }
    }
  }
#endif

  WriteDiagDword(Driver, L"DiagStage", 2u);
  return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG config;
  WDFDRIVER drv = NULL;
  NTSTATUS st;
  if (gMtkBt6631RelocAnchor != (PVOID)DriverEntry) return STATUS_IMAGE_CHECKSUM_MISMATCH;
  WDF_DRIVER_CONFIG_INIT(&config, MtkBt6631DeviceAdd);
  st = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &drv);
  if (NT_SUCCESS(st)) {
    WriteDiagDword(drv, L"DiagStage", 1u);
  }
  return st;
}
