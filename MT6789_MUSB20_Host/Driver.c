/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Windows 11 ARM64 KMDF 1.33 + UCX 1.6 USB2 OTG Host Controller Driver
 * for MediaTek MT6789 Platform (MediaTek MT6789 MUSB20 + Generic T-PHY v2).
 *
 * Disjoint ACPI hardware contract (ACPI\SANI000A, \_SB.USB0):
 *   - MMIO 0: 0x11200000 len 0x10000 (MT6789 MUSB20 OTG MAC)
 *   - MMIO 1: 0x11F40000 len 0x10000 (MT6789 Generic T-PHY v2)
 *   - IRQ  0: GICv3 INTID 160 (SPI 128 + 32, Level-High)
 *
 * Cross-driver safety contract:
 *   - OTG 5V VBUS boost is NEVER touched directly via I2C5; it is requested
 *     through kernel IOCTL_MTK_BAT_USB_OTG_CTRL on \Device\Mtk6366Battery0, which
 *     enforces SOC >= 10%, Vbat >= 3500mV, no external VBUS, and JEITA safety.
 *   - AW35615 Type-C CC/DRP controller (7-bit 0x22 on I2C6) is NEVER touched
 *     directly via MMIO; it is accessed through the KernelMode-only allowlisted
 *     proxy IOCTL_MTK_AUD_I2C6_AW35615_XFER on \Device\MtkAw87391AudioCtl.
 *   - Never touches GPIO (0x10005000), I2C5 (0x11017000), I2C6 (0x1101A000),
 *     or PWRAP (0x10026000).
 *   - Cleanly stops Host mode, turns OFF 5V OTG boost, and restores Sink Rd on
 *     detach, --host-off, EvtDeviceD0Exit, and EvtDeviceReleaseHardware.
 */
#include <ntddk.h>
#include <initguid.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkwdf"
#include <wdf.h>
#include <wdmsec.h>
#include <ucxclass.h>

#include "MtkUsbHostRegs.h"
#include "MtkUsbHostCore.h"
#include "MtkAw35615Drp.h"
#include "MtkUsbHostIoctl.h"
#include "MtkBatteryIoctl.h"
#include "MtkAudioAw35615Proxy.h"
#include "MtkBtDrvbusProxy.h"

#define MTK_MUSB20_POOL_TAG            'BSUM'
#define MTK_MUSB20_MUSB_PHYS_BASE      0x11200000ULL
#define MTK_MUSB20_TPHY_PHYS_BASE      0x11F40000ULL
#define MTK_MUSB20_MMIO_MIN_LEN        0x1000U
#define MTK_MUSB20_POLL_MS             4U
#define MTK_MUSB20_TYPEC_POLL_MS       250U
#define MTK_MUSB20_TYPEC_IDLE_OFF_MS   2000U
#define MTK_MUSB20_MAX_INT_SLOTS       MTK_MUSB20_INT_SLOT_COUNT

/* GUID_CONSOLE_DISPLAY_STATE (0=OFF, 1=ON, 2=DIM). */
static const GUID gUsbConsoleDisplayGuid = {
  0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};

/* USB 2.0 Hub Port Feature Selectors (USB 2.0 Table 11-17) */
#define MTK_MUSB20_FEAT_PORT_CONNECTION        0U
#define MTK_MUSB20_FEAT_PORT_ENABLE            1U
#define MTK_MUSB20_FEAT_PORT_SUSPEND           2U
#define MTK_MUSB20_FEAT_PORT_OVER_CURRENT      3U
#define MTK_MUSB20_FEAT_PORT_RESET             4U
#define MTK_MUSB20_FEAT_PORT_POWER             8U
#define MTK_MUSB20_FEAT_C_PORT_CONNECTION      16U
#define MTK_MUSB20_FEAT_C_PORT_ENABLE          17U
#define MTK_MUSB20_FEAT_C_PORT_SUSPEND         18U
#define MTK_MUSB20_FEAT_C_PORT_OVER_CURRENT    19U
#define MTK_MUSB20_FEAT_C_PORT_RESET           20U

typedef struct _MTK_MUSB20_CTRL_CTX *PMTK_MUSB20_CTRL_CTX;
typedef struct _MTK_MUSB20_DEV_CTX  *PMTK_MUSB20_DEV_CTX;
typedef struct _MTK_MUSB20_EP_CTX   *PMTK_MUSB20_EP_CTX;

typedef struct _MTK_MUSB20_CTRL_CTX {
  WDFDEVICE          Device;
  UCXCONTROLLER      UcxController;
  UCXROOTHUB         UcxRootHub;
  WDFINTERRUPT       Interrupt;
  WDFWAITLOCK        HwLock;
  WDFSPINLOCK        StateLock;
  WDFTIMER           PollTimer;
  WDFWORKITEM        PollWorkItem;
  WDFTIMER           TypecTimer;
  WDFTIMER           TypecIdleTimer;
  WDFWORKITEM        TypecWorkItem;
  PVOID              ConsoleCallback;
  volatile LONG      DisplayOff;
  WDFQUEUE           RootHubIntQueue;

  PMTK_MUSB20_EP_CTX    IntSlots[MTK_MUSB20_MAX_INT_SLOTS];
  UCHAR              IntSlotArmed[MTK_MUSB20_MAX_INT_SLOTS];
  UCHAR              IntSlotConfigured[MTK_MUSB20_MAX_INT_SLOTS];
  ULONG              IntSlotAbortMask;

  volatile UCHAR    *MusbVa;
  ULONG              MusbLen;
  volatile UCHAR    *TphyVa;
  ULONG              TphyLen;
  ULONG              MappedMmioCount;
  ULONG              ConnectedIrqCount;

  MTK_MUSB20_HOST_OPS   Ops;
  MTK_MUSB20_HOST_STATE Core;
  MTK_AW35615_IO        AwIo;
  MTK_AW35615_STATE     Aw;
  MTK_MUSB20_PROBE_INFO LastProbe;
  MTK_MUSB20_MSC_INFO   LastMsc;
  ULONG              LastMscVidPid;
  ULONG              LastMscMbrSig;

  ULONG              Running;
  ULONG              UcxReady;
  ULONG              DiagStage;
  NTSTATUS           LastNtStatus;
  ULONG              HubPortPowered;
  ULONG              Otg5vActive;
  ULONG              OtgDenyReason;
  ULONG              BatterySocPct;
  ULONG              BatteryVbatMv;
  ULONG              ChargerVbusMv;
  ULONG              NextUsbAddr;
  ULONG              AutoOtgEnabled;
  ULONG              ManualHostMode;
  ULONG              AudioProxyReady;
  UCHAR              DrvbusFlags;
  ULONG              TypecDetachDebounce;
  ULONG              TypecCooldownTicks;
  ULONG              TypecManualPollDiv;
  ULONG              VbusErrRetryCount;
  ULONG              SourceStableTicks;
  ULONG              AutoAttachCount;
  ULONG              AutoDetachCount;
  ULONG              IdleStopped;
  ULONG              TypecNeedRearm;
  ULONG              OtgLowVbatHold;

  volatile LONG      IrqCount;
  volatile LONG      UcxUrbCount;
  volatile LONG      IntInPktCount;
  volatile LONG      DevCount;
  ULONG              LastUrbStatus;
  ULONG              SlotPkts[MTK_MUSB20_MAX_INT_SLOTS];
  ULONG              SlotErrs[MTK_MUSB20_MAX_INT_SLOTS];
  ULONG              SlotLastLen[MTK_MUSB20_MAX_INT_SLOTS];
  UCHAR              SlotLastPkt[MTK_MUSB20_MAX_INT_SLOTS][8];
  ULONG              TraceCount;
  MTK_MUSB20_URB_TRACE   Trace[12];
} MTK_MUSB20_CTRL_CTX;

typedef struct _MTK_MUSB20_RH_CTX {
  PMTK_MUSB20_CTRL_CTX  Ctrl;
} MTK_MUSB20_RH_CTX, *PMTK_MUSB20_RH_CTX;

typedef struct _MTK_MUSB20_DEV_CTX {
  PMTK_MUSB20_CTRL_CTX  Ctrl;
  UCXUSBDEVICE       UcxUsbDevice;
  UCXUSBDEVICE       TtHub;
  UCHAR              UsbAddress;
  UCHAR              Speed;          /* MTK_MUSB20_PORT_SPEED */
  UCHAR              Ep0MaxPacket;
  UCHAR              TtPort;
  UCHAR              IsMultiTt;
  UCHAR              Reserved[3];
} MTK_MUSB20_DEV_CTX;

typedef struct _MTK_MUSB20_EP_CTX {
  PMTK_MUSB20_CTRL_CTX  Ctrl;
  PMTK_MUSB20_DEV_CTX   Dev;
  UCXENDPOINT        UcxEndpoint;
  WDFQUEUE           IoQueue;
  WDFQUEUE           PendingIntQueue;
  UCHAR              EndpointAddress;
  UCHAR              TransferType;   /* USB_ENDPOINT_TYPE_* */
  UCHAR              Interval;
  UCHAR              DataToggle;
  UCHAR              HwIntSlot;      /* 0 = unassigned, 2..7 = MUSB RX slot */
  UCHAR              Purging;
  USHORT             MaxPacketSize;
  BOOLEAN            IsDefault;
} MTK_MUSB20_EP_CTX;

typedef struct _MTK_MUSB20_EP_Q_CTX {
  PMTK_MUSB20_EP_CTX    Ep;
} MTK_MUSB20_EP_Q_CTX, *PMTK_MUSB20_EP_Q_CTX;

typedef enum _MTK_MUSB20_DEFERRED_OP_KIND {
  MTK_MUSB20_OP_PORT_RESET = 1,
  MTK_MUSB20_OP_SET_ADDRESS = 2,
  MTK_MUSB20_OP_CONTROLLER_RESET = 3,
  MTK_MUSB20_OP_POLL_TICK = 4
} MTK_MUSB20_DEFERRED_OP_KIND;

typedef struct _MTK_MUSB20_WORK_CTX {
  PMTK_MUSB20_CTRL_CTX    Ctrl;
  WDFREQUEST           Request;
  UCXUSBDEVICE         UcxUsbDevice;
  MTK_MUSB20_DEFERRED_OP_KIND OpKind;
} MTK_MUSB20_WORK_CTX, *PMTK_MUSB20_WORK_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_MUSB20_CTRL_CTX, GetUsbCtrlCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_MUSB20_RH_CTX,   GetUsbRhCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_MUSB20_DEV_CTX,  GetUsbDevCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_MUSB20_EP_CTX,   GetUsbEpCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_MUSB20_EP_Q_CTX, GetUsbEpQueueCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_MUSB20_WORK_CTX,     GetUsbWorkCtx)

static PMTK_MUSB20_CTRL_CTX gActiveUsbCtrl = NULL;
static WDFDEVICE         gControlDevice = NULL;
static volatile LONG     gPnpDeviceCount = 0;

static __inline PMTK_MUSB20_CTRL_CTX CtrlFromUcx(UCXCONTROLLER UcxController) {
  PMTK_MUSB20_RH_CTX rh = UcxController ? GetUsbRhCtx(UcxController) : NULL;
  return rh ? rh->Ctrl : NULL;
}

static __inline uint16_t ComputeHubRoute(PMTK_MUSB20_DEV_CTX dev) {
  if (!dev || !dev->TtHub || dev->TtPort == 0u) return 0u;
  if (dev->Speed == MTK_MUSB20_SPD_HIGH) return 0u;
  {
    PMTK_MUSB20_DEV_CTX hub = GetUsbDevCtx(dev->TtHub);
    if (!hub || hub->UsbAddress == 0u) return 0u;
    return (uint16_t)(((uint16_t)dev->TtPort << 8) |
                      ((uint16_t)hub->UsbAddress & 0x7Fu) |
                      (hub->IsMultiTt ? 0x0080u : 0x0000u));
  }
}

/* ==================== MMIO & Delay Callbacks ==================== */

static volatile UCHAR *BankPtr(PMTK_MUSB20_CTRL_CTX c, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint32_t width) {
  if (!c) return NULL;
  if (bank == MTK_MUSB20_BANK_MUSB) {
    if (!c->MusbVa || off + width > c->MusbLen) return NULL;
    return c->MusbVa + off;
  }
  if (bank == MTK_MUSB20_BANK_TPHY) {
    if (!c->TphyVa || off + width > c->TphyLen) return NULL;
    return c->TphyVa + off;
  }
  return NULL;
}

static uint8_t WinUsbRead8(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off) {
  volatile UCHAR *p = BankPtr((PMTK_MUSB20_CTRL_CTX)ctx, bank, off, 1u);
  return p ? READ_REGISTER_UCHAR((PUCHAR)p) : 0u;
}

static uint16_t WinUsbRead16(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off) {
  volatile UCHAR *p = BankPtr((PMTK_MUSB20_CTRL_CTX)ctx, bank, off, 2u);
  return p ? READ_REGISTER_USHORT((PUSHORT)p) : 0u;
}

static uint32_t WinUsbRead32(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off) {
  volatile UCHAR *p = BankPtr((PMTK_MUSB20_CTRL_CTX)ctx, bank, off, 4u);
  return p ? READ_REGISTER_ULONG((PULONG)p) : 0u;
}

static void WinUsbWrite8(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint8_t val) {
  volatile UCHAR *p = BankPtr((PMTK_MUSB20_CTRL_CTX)ctx, bank, off, 1u);
  if (p) WRITE_REGISTER_UCHAR((PUCHAR)p, val);
}

static void WinUsbWrite16(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint16_t val) {
  volatile UCHAR *p = BankPtr((PMTK_MUSB20_CTRL_CTX)ctx, bank, off, 2u);
  if (p) WRITE_REGISTER_USHORT((PUSHORT)p, val);
}

static void WinUsbWrite32(void *ctx, MTK_MUSB20_MMIO_BANK bank, uint32_t off, uint32_t val) {
  volatile UCHAR *p = BankPtr((PMTK_MUSB20_CTRL_CTX)ctx, bank, off, 4u);
  if (p) WRITE_REGISTER_ULONG((PULONG)p, val);
}

static void WinUsbDelayUs(void *ctx, uint32_t us) {
  UNREFERENCED_PARAMETER(ctx);
  if (us == 0u) return;
  if (us >= 1000u && KeGetCurrentIrql() == PASSIVE_LEVEL) {
    LARGE_INTEGER delay;
    delay.QuadPart = -(LONGLONG)us * 10LL;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    return;
  }
  while (us > 0u) {
    ULONG chunk = (us > 50u) ? 50u : us;
    KeStallExecutionProcessor(chunk);
    us -= chunk;
  }
}

/* ==================== Cancel-Safe Bounded Kernel IOCTL Helper ==================== */

#define MTK_MUSB20_IOCTL_TIMEOUT_ACTIVE_MS    750UL
#define MTK_MUSB20_IOCTL_TIMEOUT_SHUTDOWN_MS  200UL

static NTSTATUS NTAPI MtkMusb20BoundedIoctlComplete(
  PDEVICE_OBJECT DeviceObject,
  PIRP Irp,
  PVOID Context)
{
  UNREFERENCED_PARAMETER(DeviceObject);
  UNREFERENCED_PARAMETER(Irp);
  KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
  return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS SendBoundedBufferedIoctl(
  PDEVICE_OBJECT DevObj,
  PFILE_OBJECT FileObj,
  ULONG IoctlCode,
  BOOLEAN InternalIoctl,
  const void *InBuf,
  ULONG InLen,
  void *OutBuf,
  ULONG OutLen,
  ULONG TimeoutMs)
{
  PIRP irp;
  PIO_STACK_LOCATION sp;
  KEVENT ev;
  PVOID sysBuf = NULL;
  ULONG bufLen = (InLen > OutLen) ? InLen : OutLen;
  LARGE_INTEGER timeout;
  NTSTATUS st;

  if (!DevObj || DevObj->StackSize <= 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) {
    return STATUS_INVALID_DEVICE_STATE;
  }

  irp = IoAllocateIrp(DevObj->StackSize, FALSE);
  if (!irp) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  if (bufLen > 0UL) {
    sysBuf = ExAllocatePool2(POOL_FLAG_NON_PAGED, bufLen, MTK_MUSB20_POOL_TAG);
    if (!sysBuf) {
      IoFreeIrp(irp);
      return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (InBuf && InLen > 0UL) {
      RtlCopyMemory(sysBuf, InBuf, InLen);
    }
  }

  KeInitializeEvent(&ev, NotificationEvent, FALSE);

  irp->AssociatedIrp.SystemBuffer = sysBuf;
  irp->RequestorMode = KernelMode;
  irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
  irp->IoStatus.Information = 0;

  sp = IoGetNextIrpStackLocation(irp);
  sp->MajorFunction = InternalIoctl ? IRP_MJ_INTERNAL_DEVICE_CONTROL : IRP_MJ_DEVICE_CONTROL;
  sp->MinorFunction = 0;
  sp->FileObject = FileObj;
  sp->Parameters.DeviceIoControl.IoControlCode = IoctlCode;
  sp->Parameters.DeviceIoControl.InputBufferLength = InLen;
  sp->Parameters.DeviceIoControl.OutputBufferLength = OutLen;
  sp->Parameters.DeviceIoControl.Type3InputBuffer = NULL;

  IoSetCompletionRoutine(irp, MtkMusb20BoundedIoctlComplete, &ev, TRUE, TRUE, TRUE);

  st = IoCallDriver(DevObj, irp);
  if (st == STATUS_PENDING) {
    timeout.QuadPart = -(LONGLONG)TimeoutMs * 10000LL;
    st = KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, &timeout);
    if (st == STATUS_TIMEOUT) {
      /* Target driver (e.g. Mtk6366Battery0 in D3Final) pended the IRP in a stopped
       * power-managed KMDF queue. Cancel and wait for completion before freeing. */
      (VOID)IoCancelIrp(irp);
      (VOID)KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
      st = NT_SUCCESS(irp->IoStatus.Status) ? irp->IoStatus.Status : STATUS_IO_TIMEOUT;
    } else {
      st = irp->IoStatus.Status;
    }
  } else {
    st = irp->IoStatus.Status;
  }

  if (NT_SUCCESS(st) && OutBuf && OutLen > 0UL && sysBuf) {
    ULONG copyLen = (irp->IoStatus.Information > 0 && irp->IoStatus.Information < OutLen)
                      ? (ULONG)irp->IoStatus.Information
                      : OutLen;
    RtlCopyMemory(OutBuf, sysBuf, copyLen);
  }

  IoFreeIrp(irp);
  if (sysBuf) {
    ExFreePoolWithTag(sysBuf, MTK_MUSB20_POOL_TAG);
  }
  return st;
}

/* ==================== Safe Kernel Bridge to Mtk6366Sc89890hBat.sys ==================== */

static NTSTATUS CallBatteryOtgIoctl(PMTK_MUSB20_CTRL_CTX c, uint32_t op, MTK_BAT_USB_OTG_RESP *outResp) {
  UNICODE_STRING devName;
  PFILE_OBJECT fileObj = NULL;
  PDEVICE_OBJECT devObj = NULL;
  MTK_BAT_USB_OTG_REQ req;
  MTK_BAT_USB_OTG_RESP resp;
  ULONG timeoutMs = (c && c->Running == 0u) ? MTK_MUSB20_IOCTL_TIMEOUT_SHUTDOWN_MS : MTK_MUSB20_IOCTL_TIMEOUT_ACTIVE_MS;
  NTSTATUS st;

  if (outResp) RtlZeroMemory(outResp, sizeof(*outResp));
  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;

  RtlInitUnicodeString(&devName, L"\\Device\\Mtk6366Battery0");
  st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
  if (!NT_SUCCESS(st)) {
    RtlInitUnicodeString(&devName, MTK_BAT_DOS_DEVICE_NAME);
    st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
    if (!NT_SUCCESS(st)) return st;
  }

  RtlZeroMemory(&req, sizeof(req));
  RtlZeroMemory(&resp, sizeof(resp));
  req.Op = op;

  st = SendBoundedBufferedIoctl(devObj, fileObj, IOCTL_MTK_BAT_USB_OTG_CTRL, FALSE,
                                &req, sizeof(req), &resp, sizeof(resp), timeoutMs);
  ObDereferenceObject(fileObj);

  if (NT_SUCCESS(st) && outResp) {
    *outResp = resp;
  }
  return st;
}

static void SyncBatteryTelemetryLocked(PMTK_MUSB20_CTRL_CTX c, const MTK_BAT_USB_OTG_RESP *r) {
  if (!c || !r) return;
  WdfSpinLockAcquire(c->StateLock);
  c->Otg5vActive   = r->OtgActive;
  c->OtgDenyReason = r->DenyReason;
  c->BatterySocPct = r->SocPercent;
  c->BatteryVbatMv = r->VbatMv;
  c->ChargerVbusMv = r->VbusMv;
  WdfSpinLockRelease(c->StateLock);
}

/* ==================== Safe Kernel Bridge to Mtk6366Aw87391Audio.sys (AW35615 I2C6 0x22) ==================== */

static NTSTATUS CallAudioAw35615Xfer(PMTK_MUSB20_CTRL_CTX c, const MTK_AUD_AW35615_REQ *req, MTK_AUD_AW35615_RESP *outResp) {
  UNICODE_STRING devName;
  PFILE_OBJECT fileObj = NULL;
  PDEVICE_OBJECT devObj = NULL;
  MTK_AUD_AW35615_REQ localReq;
  MTK_AUD_AW35615_RESP resp;
  ULONG timeoutMs = (c && c->Running == 0u) ? MTK_MUSB20_IOCTL_TIMEOUT_SHUTDOWN_MS : MTK_MUSB20_IOCTL_TIMEOUT_ACTIVE_MS;
  NTSTATUS st;

  if (outResp) RtlZeroMemory(outResp, sizeof(*outResp));
  if (!req || KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;

  RtlInitUnicodeString(&devName, MTK_AUD_NT_DEVICE_NAME);
  st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
  if (!NT_SUCCESS(st)) {
    RtlInitUnicodeString(&devName, MTK_AUD_DOS_DEVICE_NAME);
    st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
    if (!NT_SUCCESS(st)) return st;
  }

  localReq = *req;
  RtlZeroMemory(&resp, sizeof(resp));

  st = SendBoundedBufferedIoctl(devObj, fileObj, IOCTL_MTK_AUD_I2C6_AW35615_XFER, FALSE,
                                &localReq, sizeof(localReq), &resp, sizeof(resp), timeoutMs);
  ObDereferenceObject(fileObj);

  if (NT_SUCCESS(st) && outResp) {
    *outResp = resp;
  }
  return st;
}

static int Aw35615ProxyReadReg(void *ctx, uint8_t reg, uint8_t *val) {
  PMTK_MUSB20_CTRL_CTX c = (PMTK_MUSB20_CTRL_CTX)ctx;
  MTK_AUD_AW35615_REQ req;
  MTK_AUD_AW35615_RESP resp;
  NTSTATUS st;
  if (!val) return 0;
  RtlZeroMemory(&req, sizeof(req));
  req.IsWrite = 0u;
  req.Reg     = reg;
  req.Len     = 1u;
  st = CallAudioAw35615Xfer(c, &req, &resp);
  if (NT_SUCCESS(st) && resp.StatusOk && resp.Len >= 1u) {
    *val = resp.Data[0];
    if (c) c->AudioProxyReady = 1u;
    return 1;
  }
  if (c && st == STATUS_OBJECT_NAME_NOT_FOUND) c->AudioProxyReady = 0u;
  return 0;
}

static int Aw35615ProxyWriteReg(void *ctx, uint8_t reg, uint8_t val) {
  PMTK_MUSB20_CTRL_CTX c = (PMTK_MUSB20_CTRL_CTX)ctx;
  MTK_AUD_AW35615_REQ req;
  MTK_AUD_AW35615_RESP resp;
  NTSTATUS st;
  RtlZeroMemory(&req, sizeof(req));
  req.IsWrite = 1u;
  req.Reg     = reg;
  req.Len     = 1u;
  req.Data[0] = val;
  st = CallAudioAw35615Xfer(c, &req, &resp);
  if (NT_SUCCESS(st) && resp.StatusOk) {
    if (c) c->AudioProxyReady = 1u;
    return 1;
  }
  if (c && st == STATUS_OBJECT_NAME_NOT_FOUND) c->AudioProxyReady = 0u;
  return 0;
}

/* ==================== Safe Kernel Bridge to MtkBt6631.sys (GPIO 86 DRVBUS) ==================== */

static NTSTATUS CallBtUsbDrvbus(PMTK_MUSB20_CTRL_CTX c, uint32_t op, MTK_BT6631_USB_DRVBUS_RESP *outResp) {
  UNICODE_STRING devName;
  PFILE_OBJECT fileObj = NULL;
  PDEVICE_OBJECT devObj = NULL;
  MTK_BT6631_USB_DRVBUS_REQ req;
  MTK_BT6631_USB_DRVBUS_RESP resp;
  ULONG timeoutMs = (c && c->Running == 0u) ? MTK_MUSB20_IOCTL_TIMEOUT_SHUTDOWN_MS : MTK_MUSB20_IOCTL_TIMEOUT_ACTIVE_MS;
  NTSTATUS st;

  if (outResp) RtlZeroMemory(outResp, sizeof(*outResp));
  if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;

  RtlInitUnicodeString(&devName, MTK_BT6631_NT_DEVICE_NAME);
  st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
  if (!NT_SUCCESS(st)) {
    RtlInitUnicodeString(&devName, MTK_BT6631_DOS_DEVICE_NAME);
    st = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
    if (!NT_SUCCESS(st)) {
      if (c) c->DrvbusFlags &= ~0x01u;
      return st;
    }
  }

  req.Op = op;
  RtlZeroMemory(&resp, sizeof(resp));

  /* InternalDeviceIoControl = TRUE -> MtkBt6631CtlIoInternalDeviceControl (KernelMode-only) */
  st = SendBoundedBufferedIoctl(devObj, fileObj, IOCTL_MTK_BT6631_USB_DRVBUS_CTRL, TRUE,
                                &req, sizeof(req), &resp, sizeof(resp), timeoutMs);
  ObDereferenceObject(fileObj);

  if (NT_SUCCESS(st) && resp.Ok) {
    if (c) {
      c->DrvbusFlags = (UCHAR)(0x01u |
                               (resp.DoutVal ? 0x02u : 0x00u) |
                               (resp.DinVal  ? 0x04u : 0x00u));
    }
    if (outResp) *outResp = resp;
  }
  return st;
}

/* ==================== Root Hub Port Change Notification ==================== */

static BOOLEAN HasPortChangeBits(const MTK_MUSB20_HOST_STATE *st) {
  return (st->connect_change || st->enable_change || st->reset_change) ? TRUE : FALSE;
}

static VOID CompletePendingRootHubInterrupt(PMTK_MUSB20_CTRL_CTX c) {
  WDFREQUEST req = NULL;
  NTSTATUS st;
  BOOLEAN notify = FALSE;

  if (!c || !c->RootHubIntQueue) return;

  WdfSpinLockAcquire(c->StateLock);
  notify = HasPortChangeBits(&c->Core);
  WdfSpinLockRelease(c->StateLock);

  if (!notify) return;

  st = WdfIoQueueRetrieveNextRequest(c->RootHubIntQueue, &req);
  if (NT_SUCCESS(st) && req) {
    WDF_REQUEST_PARAMETERS params;
    PURB urb;
    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(req, &params);
    urb = (PURB)params.Parameters.Others.Arg1;
    if (urb) {
      struct _URB_BULK_OR_INTERRUPT_TRANSFER *xfer = &urb->UrbBulkOrInterruptTransfer;
      PUCHAR buf = (PUCHAR)xfer->TransferBuffer;
      if (!buf && xfer->TransferBufferMDL) {
        buf = (PUCHAR)MmGetSystemAddressForMdlSafe(xfer->TransferBufferMDL,
                                                  NormalPagePriority | MdlMappingNoExecute);
      }
      if (buf && xfer->TransferBufferLength >= 1u) {
        RtlZeroMemory(buf, xfer->TransferBufferLength);
        buf[0] = 0x02u; /* Bit 1 = Root Hub Port 1 status changed */
        xfer->TransferBufferLength = 1u;
      }
      urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    }
    WdfRequestComplete(req, STATUS_SUCCESS);
  }
  if (c->UcxRootHub) {
    UcxRootHubPortChanged(c->UcxRootHub);
  }
}

static PUCHAR ResolveUrbBuffer(PVOID buf, PMDL mdl, ULONG len) {
  if (len == 0u) return NULL;
  if (buf) return (PUCHAR)buf;
  if (mdl) {
    return (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
  }
  return NULL;
}

static void RecordUrbTrace(PMTK_MUSB20_CTRL_CTX c, uint16_t func, uint8_t devAddr, uint8_t epAddr,
                           uint32_t len, uint32_t status, const UCHAR *setup8) {
  ULONG slot;
  if (!c) return;
  WdfSpinLockAcquire(c->StateLock);
  slot = c->TraceCount % 12u;
  c->TraceCount++;
  c->Trace[slot].Func       = func;
  c->Trace[slot].DevAddr    = devAddr;
  c->Trace[slot].EpAddr     = epAddr;
  c->Trace[slot].Len        = len;
  c->Trace[slot].UsbdStatus = status;
  if (setup8) RtlCopyMemory(c->Trace[slot].Setup, setup8, 8u);
  else RtlZeroMemory(c->Trace[slot].Setup, 8u);
  WdfSpinLockRelease(c->StateLock);
}

typedef struct _MTK_MUSB20_PENDING_COMP {
  WDFREQUEST Request;
  NTSTATUS   Status;
} MTK_MUSB20_PENDING_COMP;

static void DrainAllPendingIntUrbsLocked(PMTK_MUSB20_CTRL_CTX c,
                                         MTK_MUSB20_PENDING_COMP *comps,
                                         ULONG *compCount,
                                         ULONG maxComp) {
  ULONG idx;
  if (!c || !comps || !compCount) return;
  for (idx = 0u; idx < MTK_MUSB20_MAX_INT_SLOTS; ++idx) {
    PMTK_MUSB20_EP_CTX ep = NULL;
    UCXENDPOINT ucxEpRef = NULL;
    WDFQUEUE pendingQ = NULL;

    WdfSpinLockAcquire(c->StateLock);
    ep = c->IntSlots[idx];
    if (ep && ep->UcxEndpoint) {
      ucxEpRef = ep->UcxEndpoint;
      WdfObjectReference(ucxEpRef);
      pendingQ = ep->PendingIntQueue;
    }
    WdfSpinLockRelease(c->StateLock);

    if (ucxEpRef && pendingQ) {
      WDFREQUEST req = NULL;
      while (*compCount < maxComp && NT_SUCCESS(WdfIoQueueRetrieveNextRequest(pendingQ, &req)) && req) {
        WDF_REQUEST_PARAMETERS params;
        PURB urb;
        WDF_REQUEST_PARAMETERS_INIT(&params);
        WdfRequestGetParameters(req, &params);
        urb = (PURB)params.Parameters.Others.Arg1;
        if (urb) {
          urb->UrbBulkOrInterruptTransfer.TransferBufferLength = 0u;
          urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
        }
        comps[*compCount].Request = req;
        comps[*compCount].Status  = STATUS_DEVICE_NOT_CONNECTED;
        (*compCount)++;
      }
    }
    if (ucxEpRef) WdfObjectDereference(ucxEpRef);
  }
}

static void SafeHostDisableLocked(PMTK_MUSB20_CTRL_CTX c,
                                  MTK_MUSB20_PENDING_COMP *comps,
                                  ULONG *compCount,
                                  ULONG maxComp);

static BOOLEAN HandleVbusErrorLocked(PMTK_MUSB20_CTRL_CTX c,
                                     MTK_MUSB20_PENDING_COMP *comps,
                                     ULONG *compCount,
                                     ULONG maxComp) {
  MTK_BAT_USB_OTG_RESP batResp;
  NTSTATUS bst;
  if (!c) return FALSE;
  c->Core.vbus_error = 0u;
  c->SourceStableTicks = 0u;

  /* Stock Linux musb vbuserr_retry pattern: allow up to 3 transient inrush/babble
   * session recoveries so RGB keyboards, hubs/mice, and phones never drop on hot-plug. */
  if (c->VbusErrRetryCount < 3u) {
    c->VbusErrRetryCount++;
    WinUsbDelayUs(c, 50000u); /* 50 ms capacitive inrush settle */
    bst = CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_STATUS, &batResp);
    if (NT_SUCCESS(bst)) {
      SyncBatteryTelemetryLocked(c, &batResp);
      if (batResp.OtgActive) {
        if (MtkMusb20HostRecoverSession(&c->Ops, &c->Core)) {
          return FALSE;
        }
      } else if (batResp.StatusOk && batResp.DenyReason == MTK_BAT_OTG_ALLOW) {
        (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_HIGH, NULL);
        bst = CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_ENABLE_5V, &batResp);
        if (NT_SUCCESS(bst)) {
          SyncBatteryTelemetryLocked(c, &batResp);
          if (batResp.StatusOk && batResp.DenyReason == MTK_BAT_OTG_ALLOW) {
            WinUsbDelayUs(c, 35000u);
            if (MtkMusb20HostRecoverSession(&c->Ops, &c->Core)) {
              return FALSE;
            }
          }
        }
      }
    }
  }

  /* Retries exhausted or hard battery safety deny: full Host + 5V + DRVBUS teardown */
  c->Core.vbus_error = 1u;
  SafeHostDisableLocked(c, comps, compCount, maxComp);
  return TRUE;
}

static VOID ServiceInterruptSlotsLocked(PMTK_MUSB20_CTRL_CTX c, MTK_MUSB20_PENDING_COMP *comps, ULONG *compCount) {
  ULONG idx, abortMask = 0u;
  ULONG maxComp = MTK_MUSB20_MAX_INT_SLOTS * 2u;

  WdfSpinLockAcquire(c->StateLock);
  abortMask = c->IntSlotAbortMask;
  c->IntSlotAbortMask = 0u;
  WdfSpinLockRelease(c->StateLock);

  for (idx = 0u; idx < MTK_MUSB20_MAX_INT_SLOTS; ++idx) {
    uint8_t hostEp = (uint8_t)(MTK_MUSB20_INT_SLOT_FIRST + idx);
    PMTK_MUSB20_EP_CTX ep = NULL;
    UCXENDPOINT ucxEpRef = NULL;
    WDFQUEUE pendingQ = NULL;
    UCHAR purging = 0u;

    if ((abortMask & (1u << idx)) != 0u && c->IntSlotArmed[idx]) {
      MtkMusb20HostIntInAbort(&c->Ops, hostEp);
      c->IntSlotArmed[idx] = 0u;
      c->IntSlotConfigured[idx] = 0u;
    }

    WdfSpinLockAcquire(c->StateLock);
    ep = c->IntSlots[idx];
    if (ep && ep->UcxEndpoint) {
      ucxEpRef = ep->UcxEndpoint;
      WdfObjectReference(ucxEpRef);
      pendingQ = ep->PendingIntQueue;
      purging  = ep->Purging;
    }
    WdfSpinLockRelease(c->StateLock);

    if (!ucxEpRef || !pendingQ) {
      if (c->IntSlotArmed[idx]) {
        MtkMusb20HostIntInAbort(&c->Ops, hostEp);
        c->IntSlotArmed[idx] = 0u;
      }
      c->IntSlotConfigured[idx] = 0u;
      if (ucxEpRef) WdfObjectDereference(ucxEpRef);
      continue;
    }

    if (purging || !c->Core.host_active || !c->Core.port_connected) {
      if (c->IntSlotArmed[idx]) {
        MtkMusb20HostIntInAbort(&c->Ops, hostEp);
        c->IntSlotArmed[idx] = 0u;
      }
      c->IntSlotConfigured[idx] = 0u;
      if (!c->Core.port_connected || !c->Core.host_active) {
        WDFREQUEST req = NULL;
        while (*compCount < maxComp && NT_SUCCESS(WdfIoQueueRetrieveNextRequest(pendingQ, &req)) && req) {
          WDF_REQUEST_PARAMETERS params;
          PURB urb;
          WDF_REQUEST_PARAMETERS_INIT(&params);
          WdfRequestGetParameters(req, &params);
          urb = (PURB)params.Parameters.Others.Arg1;
          if (urb) {
            urb->UrbBulkOrInterruptTransfer.TransferBufferLength = 0u;
            urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
          }
          comps[*compCount].Request = req;
          comps[*compCount].Status  = STATUS_DEVICE_NOT_CONNECTED;
          (*compCount)++;
        }
      }
      WdfObjectDereference(ucxEpRef);
      continue;
    }

    {
      ULONG qReqs = 0u;
      (void)WdfIoQueueGetState(pendingQ, &qReqs, NULL);
      if (qReqs == 0u) {
        if (c->IntSlotArmed[idx]) {
          MtkMusb20HostIntInAbort(&c->Ops, hostEp);
          c->IntSlotArmed[idx] = 0u;
          c->IntSlotConfigured[idx] = 0u;
        }
      } else if (!c->IntSlotArmed[idx]) {
        PMTK_MUSB20_DEV_CTX dev = ep->Dev;
        if (dev && dev->UsbAddress != 0u) {
          int ok = c->IntSlotConfigured[idx]
                     ? MtkMusb20HostIntInReArm(&c->Ops, &c->Core, hostEp, ep->DataToggle)
                     : MtkMusb20HostIntInStart(&c->Ops, &c->Core, hostEp,
                                            dev->UsbAddress, ComputeHubRoute(dev),
                                            dev->Speed ? dev->Speed : c->Core.port_speed,
                                            (uint8_t)(ep->EndpointAddress & 0x0Fu),
                                            ep->Interval, ep->MaxPacketSize, ep->DataToggle);
          if (ok) {
            c->IntSlotArmed[idx] = 1u;
            c->IntSlotConfigured[idx] = 1u;
          }
        }
      } else {
        uint8_t pkt[64];
        uint16_t got = 0u;
        MTK_MUSB20_INT_POLL_RESULT res = MtkMusb20HostIntInPoll(&c->Ops, &c->Core, hostEp, pkt, sizeof(pkt), &got);
        if (res != MTK_MUSB20_INT_WAIT) {
          WDFREQUEST req = NULL;
          c->IntSlotArmed[idx] = 0u;
          if (res == MTK_MUSB20_INT_ERROR) {
            (void)MtkMusb20HostPollEvents(&c->Ops, &c->Core);
          }
          if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(pendingQ, &req)) && req) {
            WDF_REQUEST_PARAMETERS params;
            PURB urb;
            NTSTATUS cst = STATUS_UNSUCCESSFUL;
            WDF_REQUEST_PARAMETERS_INIT(&params);
            WdfRequestGetParameters(req, &params);
            urb = (PURB)params.Parameters.Others.Arg1;
            if (res == MTK_MUSB20_INT_DATA) {
              ep->DataToggle ^= 1u;
              InterlockedIncrement(&c->IntInPktCount);
              c->SlotPkts[idx]++;
              c->SlotLastLen[idx] = got;
              RtlZeroMemory(c->SlotLastPkt[idx], 8u);
              RtlCopyMemory(c->SlotLastPkt[idx], pkt, (got < 8u) ? got : 8u);
              if (urb) {
                struct _URB_BULK_OR_INTERRUPT_TRANSFER *bt = &urb->UrbBulkOrInterruptTransfer;
                PUCHAR dst = ResolveUrbBuffer(bt->TransferBuffer, bt->TransferBufferMDL, bt->TransferBufferLength);
                ULONG copyLen = (got < bt->TransferBufferLength) ? got : bt->TransferBufferLength;
                if (dst && copyLen > 0u) RtlCopyMemory(dst, pkt, copyLen);
                bt->TransferBufferLength = copyLen;
                urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
                c->LastUrbStatus = USBD_STATUS_SUCCESS;
              }
              cst = STATUS_SUCCESS;
            } else if (!c->Core.port_connected || !c->Core.host_active) {
              c->IntSlotConfigured[idx] = 0u;
              if (urb) {
                urb->UrbBulkOrInterruptTransfer.TransferBufferLength = 0u;
                urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
                c->LastUrbStatus = USBD_STATUS_DEVICE_GONE;
              }
              cst = STATUS_DEVICE_NOT_CONNECTED;
            } else {
              c->SlotErrs[idx]++;
              c->IntSlotConfigured[idx] = 0u;
              if (urb) {
                urb->UrbBulkOrInterruptTransfer.TransferBufferLength = 0u;
                urb->UrbHeader.Status = (res == MTK_MUSB20_INT_STALL) ? USBD_STATUS_STALL_PID : USBD_STATUS_XACT_ERROR;
                c->LastUrbStatus = urb->UrbHeader.Status;
              }
              cst = STATUS_UNSUCCESSFUL;
            }
            if (*compCount < maxComp) {
              comps[*compCount].Request = req;
              comps[*compCount].Status  = cst;
              (*compCount)++;
            } else {
              WdfRequestComplete(req, cst);
            }
          }
          /* Immediately re-arm if another Interrupt IN URB is already waiting and port connected */
          if (res == MTK_MUSB20_INT_DATA && c->Core.port_connected && qReqs > 1u &&
              ep->Dev && ep->Dev->UsbAddress != 0u) {
            if (MtkMusb20HostIntInReArm(&c->Ops, &c->Core, hostEp, ep->DataToggle)) {
              c->IntSlotArmed[idx] = 1u;
            }
          }
        }
      }
    }

    WdfObjectDereference(ucxEpRef);
  }
}

static VOID NTAPI EvtPollWorkItem(WDFWORKITEM WorkItem) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(WdfWorkItemGetParentObject(WorkItem));
  MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
  ULONG compCount = 0u, i;
  BOOLEAN portChanged = FALSE;

  if (!c) return;

  WdfWaitLockAcquire(c->HwLock, NULL);
  if (c->Running && c->Core.host_active) {
    (void)MtkMusb20HostPollEvents(&c->Ops, &c->Core);
    if (c->Core.vbus_error && c->Otg5vActive) {
      (void)HandleVbusErrorLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
    }
    ServiceInterruptSlotsLocked(c, comps, &compCount);
    portChanged = HasPortChangeBits(&c->Core);
    if (c->Running && c->Core.host_active && c->MusbVa) {
      WinUsbWrite32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM, MTK_MUSB20_L1_HOST_IRQ_MASK);
    }
  }
  WdfWaitLockRelease(c->HwLock);

  for (i = 0u; i < compCount; ++i) {
    WdfRequestComplete(comps[i].Request, comps[i].Status);
  }
  if (portChanged) CompletePendingRootHubInterrupt(c);
}

/* ==================== Passive Deferred Workitem Dispatcher ==================== */

static USBD_STATUS MapCoreStatusToUsbd(MTK_MUSB20_XFER_STATUS st);

static VOID NTAPI EvtDeferredWorkItem(WDFWORKITEM WorkItem) {
  PMTK_MUSB20_WORK_CTX w = GetUsbWorkCtx(WorkItem);
  PMTK_MUSB20_CTRL_CTX c = w->Ctrl;
  WDFREQUEST req = w->Request;

  if (!c) {
    WdfObjectDelete(WorkItem);
    return;
  }

  if (w->OpKind == MTK_MUSB20_OP_PORT_RESET) {
    WDF_REQUEST_PARAMETERS params;
    PURB urb = NULL;
    if (req) {
      WDF_REQUEST_PARAMETERS_INIT(&params);
      WdfRequestGetParameters(req, &params);
      urb = (PURB)params.Parameters.Others.Arg1;
    }

    WdfWaitLockAcquire(c->HwLock, NULL);
    if (c->Core.host_active) {
      (void)MtkMusb20HostPortReset(&c->Ops, &c->Core);
    }
    WdfWaitLockRelease(c->HwLock);

    if (urb) urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    if (req) WdfRequestComplete(req, STATUS_SUCCESS);
    CompletePendingRootHubInterrupt(c);
  } else if (w->OpKind == MTK_MUSB20_OP_SET_ADDRESS) {
    WDF_REQUEST_PARAMETERS params;
    PUSBDEVICE_ADDRESS addrReq = NULL;
    NTSTATUS compSt = STATUS_UNSUCCESSFUL;

    if (req) {
      WDF_REQUEST_PARAMETERS_INIT(&params);
      WdfRequestGetParameters(req, &params);
      addrReq = (PUSBDEVICE_ADDRESS)params.Parameters.Others.Arg1;
    }

    if (addrReq && w->UcxUsbDevice) {
      PMTK_MUSB20_DEV_CTX devCtx = GetUsbDevCtx(w->UcxUsbDevice);
      UCHAR newAddr;
      MTK_MUSB20_SETUP_PKT setAddr;
      MTK_MUSB20_XFER_STATUS xst;

      WdfWaitLockAcquire(c->HwLock, NULL);
      if (c->Core.host_active) {
        uint16_t hubRoute = ComputeHubRoute(devCtx);
        uint8_t  devSpd   = devCtx->Speed ? devCtx->Speed : c->Core.port_speed;
        uint8_t  ep0Mps   = devCtx->Ep0MaxPacket ? devCtx->Ep0MaxPacket : 64u;
        ULONG    attempt;

        newAddr = (UCHAR)((c->NextUsbAddr >= 1u && c->NextUsbAddr <= 126u) ? c->NextUsbAddr : 1u);
        c->NextUsbAddr = (newAddr >= 126u) ? 1u : (newAddr + 1u);

        RtlZeroMemory(&setAddr, sizeof(setAddr));
        setAddr.bmRequestType = 0x00u;
        setAddr.bRequest      = 5u; /* USB_REQUEST_SET_ADDRESS */
        setAddr.wValue        = newAddr;
        setAddr.wIndex        = 0u;
        setAddr.wLength       = 0u;

        xst = MTK_MUSB20_ERR_IO;
        for (attempt = 0u; attempt < 2u; ++attempt) {
          xst = MtkMusb20HostControlTransferEx(&c->Ops, &c->Core, 0u,
                                               hubRoute, devSpd, ep0Mps,
                                               &setAddr, NULL, 0u, NULL);
          if (xst == MTK_MUSB20_OK || xst == MTK_MUSB20_ERR_DETACH) break;
          WinUsbDelayUs(c, 15000u); /* 15 ms post-reset recovery for slow hubs/phones */
        }
        RecordUrbTrace(c, 0x0005u, newAddr, (UCHAR)devSpd, (ULONG)hubRoute,
                       MapCoreStatusToUsbd(xst), (const UCHAR *)&setAddr);
        if (xst == MTK_MUSB20_OK) {
          WinUsbDelayUs(c, 3000u); /* USB 2.0 >= 2 ms SetAddress recovery interval */
          devCtx->UsbAddress = newAddr;
          addrReq->Address   = newAddr;
          compSt = STATUS_SUCCESS;
        }
      }
      WdfWaitLockRelease(c->HwLock);
    }
    if (req) WdfRequestComplete(req, compSt);
  } else if (w->OpKind == MTK_MUSB20_OP_CONTROLLER_RESET) {
    UCX_CONTROLLER_RESET_COMPLETE_INFO info;
    WdfWaitLockAcquire(c->HwLock, NULL);
    if (c->Core.host_active) {
      (void)MtkMusb20HostStop(&c->Ops, &c->Core);
      if (MtkMusb20HostStart(&c->Ops, &c->Core) != 0) {
        WinUsbWrite32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM, MTK_MUSB20_L1_HOST_IRQ_MASK);
      }
    }
    WdfWaitLockRelease(c->HwLock);
    UCX_CONTROLLER_RESET_COMPLETE_INFO_INIT(&info, UcxControllerStateLost, FALSE);
    if (c->UcxController) UcxControllerResetComplete(c->UcxController, &info);
  } else if (w->OpKind == MTK_MUSB20_OP_POLL_TICK) {
    int changed = 0;
    MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
    ULONG compCount = 0u, ci;
    WdfWaitLockAcquire(c->HwLock, NULL);
    if (c->Running && c->Core.host_active) {
      changed = MtkMusb20HostPollEvents(&c->Ops, &c->Core);
      (void)MtkMusb20HostProbeReadOnly(&c->Ops, &c->LastProbe);
      if (c->Core.vbus_error && c->Otg5vActive) {
        if (HandleVbusErrorLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u)) {
          changed = 1;
        }
      }
    }
    WdfWaitLockRelease(c->HwLock);
    for (ci = 0u; ci < compCount; ++ci) WdfRequestComplete(comps[ci].Request, comps[ci].Status);
    if (changed) CompletePendingRootHubInterrupt(c);
  }

  WdfObjectDelete(WorkItem);
}

static NTSTATUS EnqueueDeferredWork(PMTK_MUSB20_CTRL_CTX c, MTK_MUSB20_DEFERRED_OP_KIND kind,
                                    WDFREQUEST req, UCXUSBDEVICE usbDev) {
  WDF_WORKITEM_CONFIG wcfg;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDFWORKITEM item = NULL;
  PMTK_MUSB20_WORK_CTX w;
  NTSTATUS st;

  WDF_WORKITEM_CONFIG_INIT(&wcfg, EvtDeferredWorkItem);
  wcfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_WORK_CTX);
  attrs.ParentObject = c->Device;
  st = WdfWorkItemCreate(&wcfg, &attrs, &item);
  if (!NT_SUCCESS(st)) return st;

  w = GetUsbWorkCtx(item);
  w->Ctrl         = c;
  w->Request      = req;
  w->UcxUsbDevice = usbDev;
  w->OpKind       = kind;
  WdfWorkItemEnqueue(item);
  return STATUS_SUCCESS;
}

/* ==================== Interrupt & Poll Timer ==================== */

static BOOLEAN NTAPI EvtUsbIsr(WDFINTERRUPT Interrupt, ULONG MessageID) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(WdfInterruptGetDevice(Interrupt));
  uint32_t mask, l1s;
  UNREFERENCED_PARAMETER(MessageID);
  if (!c || !c->Running || !c->Core.host_active || !c->MusbVa) {
    return FALSE; /* Passive mode: do NOT claim/touch MUSB IRQ registers! */
  }
  /* Only check L1 bits explicitly unmasked in MTK_MUSB20_L1_HOST_IRQ_MASK (RX + USBCOM).
   * Never trigger on static status bits (0x780: DPDM/VBUSVALID/IDDIG/DRVVBUS).
   * Mask L1INTM before returning TRUE so level-triggered GICv3 INTID 160 cannot storm;
   * EvtPollWorkItem re-arms L1INTM after draining RX/USBCOM interrupts. */
  mask = WinUsbRead32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM) & MTK_MUSB20_L1_HOST_IRQ_MASK;
  if (mask == 0u) return FALSE;
  l1s = WinUsbRead32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTS) & mask;
  if (l1s == 0u) return FALSE;
  WinUsbWrite32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM, 0u);
  InterlockedIncrement(&c->IrqCount);
  WdfInterruptQueueDpcForIsr(Interrupt);
  return TRUE;
}

static VOID NTAPI EvtUsbDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx((WDFDEVICE)AssociatedObject);
  UNREFERENCED_PARAMETER(Interrupt);
  if (c && c->Running && c->Core.host_active && c->PollWorkItem) {
    WdfWorkItemEnqueue(c->PollWorkItem);
  }
}

static VOID NTAPI EvtUsbPollTimer(WDFTIMER Timer) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(WdfTimerGetParentObject(Timer));
  if (c && c->Running && c->Core.host_active && c->PollWorkItem) {
    WdfWorkItemEnqueue(c->PollWorkItem);
  }
}

static NTSTATUS NTAPI OnUsbPowerSetting(
  _In_ LPCGUID SettingGuid,
  _In_reads_bytes_(ValueLength) PVOID Value,
  _In_ ULONG ValueLength,
  _Inout_opt_ PVOID Ctx)
{
  PMTK_MUSB20_CTRL_CTX c = (PMTK_MUSB20_CTRL_CTX)Ctx;
  ULONG val;
  LONG next;
  if (!c || !SettingGuid || !Value || ValueLength < sizeof(ULONG)) return STATUS_SUCCESS;
  val = *(const ULONG *)Value;
  if (RtlEqualMemory(SettingGuid, &gUsbConsoleDisplayGuid, sizeof(GUID))) {
    next = (val == 0U) ? 1 : 0;
    if (InterlockedExchange(&c->DisplayOff, next) != next && next == 0 && c->Running && c->TypecWorkItem) {
      if (c->TypecIdleTimer) (VOID)WdfTimerStop(c->TypecIdleTimer, FALSE);
      WdfWorkItemEnqueue(c->TypecWorkItem);
    }
  }
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtTypecTimer(WDFTIMER Timer) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(WdfTimerGetParentObject(Timer));
  if (c && c->Running && c->TypecWorkItem) {
    WdfWorkItemEnqueue(c->TypecWorkItem);
  }
}

static VOID NTAPI EvtTypecWorkItem(WDFWORKITEM WorkItem) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(WdfWorkItemGetParentObject(WorkItem));
  MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
  ULONG compCount = 0u, i;
  BOOLEAN portChanged = FALSE;
  MTK_BAT_USB_OTG_RESP batResp;
  BOOLEAN haveBat = FALSE;
  uint8_t extVbus = 0u;

  if (!c) return;
  RtlZeroMemory(&batResp, sizeof(batResp));

  WdfWaitLockAcquire(c->HwLock, NULL);
  if (!c->Running) {
    WdfWaitLockRelease(c->HwLock);
    return;
  }

  /* In manual CLI --host-on mode, monitor Battery brownout/thermal cutoff once per second
   * without auto-detaching on open CC (supports non-compliant cables). */
  if (c->ManualHostMode) {
    c->TypecManualPollDiv++;
    if (c->TypecManualPollDiv >= 4u) {
      c->TypecManualPollDiv = 0u;
      if (NT_SUCCESS(CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_STATUS, &batResp))) {
        ULONG prevOtg5v = c->Otg5vActive;
        SyncBatteryTelemetryLocked(c, &batResp);
        if (prevOtg5v && !batResp.OtgActive && c->Core.host_active) {
          SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
          c->ManualHostMode = 0u;
          portChanged = TRUE;
        }
      }
    }
    WdfWaitLockRelease(c->HwLock);
    for (i = 0u; i < compCount; ++i) WdfRequestComplete(comps[i].Request, comps[i].Status);
    if (portChanged) CompletePendingRootHubInterrupt(c);
    goto RearmTimer;
  }

  /* Query Battery safety/VBUS snapshot first (GOLDEN 0.1.0.23).
   * CRITICAL: Save prevOtg5v BEFORE SyncBatteryTelemetryLocked overwrites c->Otg5vActive,
   * otherwise !batResp.OtgActive && c->Otg5vActive below can NEVER trigger when Battery
   * cuts 5V boost on OCP or Vbat droop! */
  {
    ULONG prevOtg5v = c->Otg5vActive;
    if (NT_SUCCESS(CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_STATUS, &batResp))) {
      haveBat = TRUE;
      SyncBatteryTelemetryLocked(c, &batResp);
      if (!batResp.OtgActive && !prevOtg5v &&
          (batResp.VbusGd || batResp.VbusMv >= 4000u)) {
        extVbus = 1u;
      }
    }
  }
  if (!c->Running) {
    WdfWaitLockRelease(c->HwLock);
    return;
  }

  /* Step 1: Lazy AW35615 probe via Audio I2C6 proxy (handles PnP startup order gracefully) */
  if (!c->Aw.detected) {
    if (MtkAw35615ProbeReadOnly(&c->AwIo, &c->Aw)) {
      if (extVbus || c->Aw.vbus_ok || !c->AutoOtgEnabled) {
        (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
      } else {
        (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
      }
      c->TypecDetachDebounce = 0u;
    }
    WdfWaitLockRelease(c->HwLock);
    goto RearmTimer;
  }

  /* Step 2: Post-OTG VBUS discharge cooldown & low-Vbat anti-loop hysteresis.
   * When Battery denies OTG due to Vbat droop (<3500 mV) or low SOC, stay in
   * passive Sink Rd until either external charger VBUS attaches (clear hold
   * immediately to charge) OR battery recovers >= 3700 mV and >= 12% SOC so
   * resting Vbat rebound never oscillates AutoAtt/Det every second. */
  if (c->OtgLowVbatHold && extVbus) {
    c->OtgLowVbatHold = 0u;
    c->TypecCooldownTicks = 0u;
  }
  if (c->TypecCooldownTicks > 0u) {
    c->TypecCooldownTicks--;
    if (c->TypecCooldownTicks == 0u) {
      if (c->OtgLowVbatHold) {
        if (haveBat && batResp.StatusOk && batResp.VbatMv >= 3700u && batResp.SocPercent >= 12u) {
          c->OtgLowVbatHold = 0u;
          if (c->AutoOtgEnabled && !extVbus && !c->Core.host_active) {
            (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
          }
        } else {
          /* Still low Vbat/SOC: keep passive Sink Rd and recheck every 2 s */
          c->OtgDenyReason = (haveBat && batResp.SocPercent < 12u)
                               ? MTK_BAT_OTG_DENY_LOW_SOC
                               : MTK_BAT_OTG_DENY_LOW_VBAT;
          c->TypecCooldownTicks = 8u;
        }
      } else if (c->AutoOtgEnabled && !extVbus && !c->Core.host_active) {
        (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
      }
    }
    WdfWaitLockRelease(c->HwLock);
    goto RearmTimer;
  }

  /* Step 3: If Auto-OTG disabled by user, stay passive Sink Rd */
  if (!c->AutoOtgEnabled) {
    if (c->Aw.role == MTK_AW35615_ROLE_DRP_TOGGLE) {
      (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
    }
    WdfWaitLockRelease(c->HwLock);
    goto RearmTimer;
  }

  /* Step 4: Autonomous AW35615 DRP state machine */
  if (c->Aw.role == MTK_AW35615_ROLE_DRP_TOGGLE || c->Aw.role == MTK_AW35615_ROLE_UNKNOWN) {
    MTK_AW35615_DRP_EVT ev;
    if (c->TypecNeedRearm) {
      if (MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw)) {
        c->TypecNeedRearm = 0u;
      } else {
        WdfWaitLockRelease(c->HwLock);
        goto RearmTimer;
      }
    }
    ev = MtkAw35615PollDrp(&c->AwIo, &c->Aw, extVbus);
    if (ev == MTK_AW35615_EVT_IO_ERROR) {
      c->TypecNeedRearm = 1u;
    } else if (ev == MTK_AW35615_EVT_SINK_ATTACHED) {
      (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
      c->TypecDetachDebounce = 0u;
    } else if (ev == MTK_AW35615_EVT_SOURCE_ATTACHED) {
      /* Sink Rd detected (USB-C hub / OTG adapter / flash drive / keyboard / mouse)! */
      if (haveBat && batResp.StatusOk && batResp.DenyReason == MTK_BAT_OTG_ALLOW && !extVbus) {
        if (MtkAw35615EnterSourceRp(&c->AwIo, &c->Aw, 0u)) {
          MTK_BAT_USB_OTG_RESP enResp;
          NTSTATUS enSt;
          /* Exact stock sc8989x_set_otg(1) order: assert GPIO 86 DRVBUS HIGH before REG03 OTG=1 */
          (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_HIGH, NULL);
          enSt = CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_ENABLE_5V, &enResp);
          if (NT_SUCCESS(enSt)) {
            SyncBatteryTelemetryLocked(c, &enResp);
          }
          if (NT_SUCCESS(enSt) && enResp.StatusOk && enResp.DenyReason == MTK_BAT_OTG_ALLOW) {
            WinUsbDelayUs(c, 35000u); /* 35 ms VBUS & hub power-on settle */
            if (MtkMusb20HostStart(&c->Ops, &c->Core) != 0) {
              c->NextUsbAddr = 1u;
              WinUsbDelayUs(c, 50000u); /* 50 ms settle for downstream pull-up */
              (void)MtkMusb20HostPollEvents(&c->Ops, &c->Core);
              WinUsbWrite32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM, MTK_MUSB20_L1_HOST_IRQ_MASK);
              if (c->PollTimer) WdfTimerStart(c->PollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_MUSB20_POLL_MS));
              c->TypecDetachDebounce = 0u;
              c->VbusErrRetryCount   = 0u;
              c->SourceStableTicks   = 0u;
              c->AutoAttachCount++;
              portChanged = TRUE;
            } else {
              SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
              (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
              c->TypecCooldownTicks = 2u;
            }
          } else {
            /* Battery denied 5V boost -> immediately lower GPIO 86 DRVBUS.
             * On low-Vbat / low-SOC denial, enter Sink Rd with 10s hysteresis
             * hold instead of immediately re-toggling DRP every second. */
            (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_LOW, NULL);
            if (NT_SUCCESS(enSt) &&
                (enResp.DenyReason == MTK_BAT_OTG_DENY_LOW_VBAT ||
                 enResp.DenyReason == MTK_BAT_OTG_DENY_LOW_SOC)) {
              c->OtgLowVbatHold = 1u;
              c->TypecCooldownTicks = 40u; /* 10 s backoff in passive Sink Rd */
              (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
            } else {
              (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
            }
          }
        } else {
          /* Spurious toggle (no stable Rd confirmed) -> resume DRP toggle */
          (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
        }
      } else {
        /* Battery gate blocked (low SOC/Vbat or ext VBUS appeared) */
        if (extVbus) {
          (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
        } else if (haveBat &&
                   (batResp.DenyReason == MTK_BAT_OTG_DENY_LOW_VBAT ||
                    batResp.DenyReason == MTK_BAT_OTG_DENY_LOW_SOC)) {
          c->OtgLowVbatHold = 1u;
          c->TypecCooldownTicks = 40u; /* 10 s backoff in passive Sink Rd */
          (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
        } else {
          (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
        }
      }
    }
  } else if (c->Aw.role == MTK_AW35615_ROLE_SOURCE) {
    /* Active Auto-OTG Host: verify Battery still supplies 5V and Sink Rd still attached.
     * In ROLE_SOURCE we ALWAYS require batResp.OtgActive == 1; if SC89890H dropped 5V
     * boost (transient OCP / Vbat dip), either recover 5V cleanly when Battery allows
     * OR tear down back to Sink Rd + cooldown -> DRP so HostActive=1/Otg5V=0 never wedges! */
    BOOLEAN recoveredOtg = FALSE;
    if (c->Core.host_active && haveBat && !batResp.OtgActive &&
        batResp.StatusOk && batResp.DenyReason == MTK_BAT_OTG_ALLOW && c->VbusErrRetryCount < 3u) {
      MTK_BAT_USB_OTG_RESP reResp;
      c->VbusErrRetryCount++;
      c->SourceStableTicks = 0u;
      (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_HIGH, NULL);
      if (NT_SUCCESS(CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_ENABLE_5V, &reResp))) {
        SyncBatteryTelemetryLocked(c, &reResp);
        if (reResp.StatusOk && reResp.DenyReason == MTK_BAT_OTG_ALLOW) {
          WinUsbDelayUs(c, 35000u);
          if (MtkMusb20HostRecoverSession(&c->Ops, &c->Core)) {
            recoveredOtg = TRUE;
          }
        }
      }
    }

    if (!recoveredOtg && (!c->Core.host_active || (haveBat && !batResp.OtgActive))) {
      SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
      (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
      if (haveBat &&
          (batResp.DenyReason == MTK_BAT_OTG_DENY_LOW_VBAT ||
           batResp.DenyReason == MTK_BAT_OTG_DENY_LOW_SOC ||
           batResp.VbatMv < 3550u)) {
        c->OtgLowVbatHold = 1u;
        c->TypecCooldownTicks = 40u; /* 10 s anti-loop hold until Vbat >= 3700 mV */
      } else {
        c->TypecCooldownTicks = 4u; /* 1.0s VBUS discharge + Vbat recovery before DRP */
      }
      c->VbusErrRetryCount  = 0u;
      c->SourceStableTicks  = 0u;
      c->AutoDetachCount++;
      portChanged = TRUE;
    } else {
      int att;
      ULONG detachThresh;
      if (c->Core.host_active && c->Otg5vActive && !c->Core.vbus_error) {
        c->SourceStableTicks++;
        if (c->SourceStableTicks >= 8u) { /* 2 s continuous stable OTG -> clear retry budget */
          c->VbusErrRetryCount = 0u;
          c->SourceStableTicks = 8u;
        }
      }
      att = MtkAw35615CheckSourceAttached(&c->AwIo, &c->Aw);
      /* Active USB device tolerates up to 2.0 s of CC noise/phone DRP glitch;
       * disconnected/idle port detaches cleanly after 750 ms. */
      detachThresh = c->Core.port_connected ? 8u : 3u;
      if (att == 1) {
        c->TypecDetachDebounce = 0u;
      } else if (att == 0) {
        c->TypecDetachDebounce++;
        if (c->TypecDetachDebounce >= detachThresh) {
          /* Confirmed physical unplug: clean Host & 5V teardown */
          SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
          (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
          c->TypecDetachDebounce = 0u;
          c->TypecCooldownTicks  = 3u; /* 750 ms VBUS discharge before DRP */
          c->VbusErrRetryCount   = 0u;
          c->SourceStableTicks   = 0u;
          c->AutoDetachCount++;
          portChanged = TRUE;
        }
      }
    }
  } else if (c->Aw.role == MTK_AW35615_ROLE_SINK) {
    /* Wall charger or PC attached: stay strictly hands-off until unplugged (~500 ms) */
    int att = MtkAw35615CheckSinkAttached(&c->AwIo, &c->Aw, extVbus);
    if (att == 1) {
      c->TypecDetachDebounce = 0u;
    } else if (att == 0) {
      c->TypecDetachDebounce++;
      if (c->TypecDetachDebounce >= 2u) {
        c->TypecDetachDebounce = 0u;
        (void)MtkAw35615EnterDrpToggle(&c->AwIo, &c->Aw);
      }
    }
  }

  WdfWaitLockRelease(c->HwLock);

  for (i = 0u; i < compCount; ++i) {
    WdfRequestComplete(comps[i].Request, comps[i].Status);
  }
  if (portChanged) CompletePendingRootHubInterrupt(c);

RearmTimer:
  /* Adaptive one-shot Type-C DRP timer: 250 ms active / Display ON (or before AW35615
   * is detected / while cooldown ticks count down), or coalesced 2000 ms (0.5 Hz) when
   * Display OFF / LPE and idle. Always stop opposite timer to avoid overlap. */
  if (c->Running) {
    BOOLEAN lowPwr = (InterlockedCompareExchange(&c->DisplayOff, 0, 0) != 0) ? TRUE : FALSE;
    if (lowPwr && c->Aw.detected && !c->Core.host_active && !c->Otg5vActive &&
        !c->ManualHostMode && c->TypecCooldownTicks == 0u && c->TypecIdleTimer) {
      if (c->TypecTimer) (VOID)WdfTimerStop(c->TypecTimer, FALSE);
      WdfTimerStart(c->TypecIdleTimer, WDF_REL_TIMEOUT_IN_MS(MTK_MUSB20_TYPEC_IDLE_OFF_MS));
    } else if (c->TypecTimer) {
      if (c->TypecIdleTimer) (VOID)WdfTimerStop(c->TypecIdleTimer, FALSE);
      WdfTimerStart(c->TypecTimer, WDF_REL_TIMEOUT_IN_MS(MTK_MUSB20_TYPEC_POLL_MS));
    }
  }
}

/* ==================== UCX 1.6 Endpoint Callbacks & URB Queue ==================== */

static USBD_STATUS MapCoreStatusToUsbd(MTK_MUSB20_XFER_STATUS st) {
  switch (st) {
    case MTK_MUSB20_OK:          return USBD_STATUS_SUCCESS;
    case MTK_MUSB20_ERR_STALL:   return USBD_STATUS_STALL_PID;
    case MTK_MUSB20_ERR_TIMEOUT: return USBD_STATUS_TIMEOUT;
    case MTK_MUSB20_ERR_DETACH:  return USBD_STATUS_DEVICE_GONE;
    default:                  return USBD_STATUS_XACT_ERROR;
  }
}

static NTSTATUS MapCoreStatusToNt(MTK_MUSB20_XFER_STATUS st) {
  switch (st) {
    case MTK_MUSB20_OK:          return STATUS_SUCCESS;
    case MTK_MUSB20_ERR_DETACH:  return STATUS_DEVICE_NOT_CONNECTED;
    case MTK_MUSB20_ERR_TIMEOUT: return STATUS_IO_TIMEOUT;
    default:                  return STATUS_UNSUCCESSFUL;
  }
}

static UCHAR AssignIntSlotLocked(PMTK_MUSB20_CTRL_CTX c, PMTK_MUSB20_EP_CTX ep) {
  ULONG i;
  if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
    return ep->HwIntSlot;
  }
  for (i = 0u; i < MTK_MUSB20_MAX_INT_SLOTS; ++i) {
    if (c->IntSlots[i] == NULL) {
      c->IntSlots[i] = ep;
      c->IntSlotArmed[i] = 0u;
      c->IntSlotConfigured[i] = 0u;
      ep->HwIntSlot = (UCHAR)(MTK_MUSB20_INT_SLOT_FIRST + i);
      return ep->HwIntSlot;
    }
  }
  return 0u;
}

static VOID NTAPI EvtEndpointIoInternalDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                                     size_t OutputBufferLength,
                                                     size_t InputBufferLength,
                                                     ULONG IoControlCode) {
  PMTK_MUSB20_EP_Q_CTX qctx = GetUsbEpQueueCtx(Queue);
  PMTK_MUSB20_EP_CTX ep = qctx ? qctx->Ep : NULL;
  PMTK_MUSB20_CTRL_CTX c = ep ? ep->Ctrl : NULL;
  PMTK_MUSB20_DEV_CTX dev = ep ? ep->Dev : NULL;
  WDF_REQUEST_PARAMETERS params;
  PURB urb;
  NTSTATUS ntSt = STATUS_SUCCESS;

  UNREFERENCED_PARAMETER(OutputBufferLength);
  UNREFERENCED_PARAMETER(InputBufferLength);

  if (!ep || !c || !dev) {
    WdfRequestComplete(Request, STATUS_INVALID_DEVICE_STATE);
    return;
  }

  if (IoControlCode != IOCTL_INTERNAL_USB_SUBMIT_URB) {
    WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
    return;
  }

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (!urb) {
    WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
    return;
  }

  InterlockedIncrement(&c->UcxUrbCount);

  /* Non-blocking Async Interrupt IN path (USB keyboard, mouse, hub status):
   * forward URB to endpoint's manual PendingIntQueue and arm dedicated EP2..EP7 HW slot! */
  if (urb->UrbHeader.Function == URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER &&
      ep->TransferType == USB_ENDPOINT_TYPE_INTERRUPT &&
      ep->PendingIntQueue != NULL &&
      (((ep->EndpointAddress & 0x80u) != 0u) ||
       ((urb->UrbBulkOrInterruptTransfer.TransferFlags & USBD_TRANSFER_DIRECTION_IN) != 0u))) {
    NTSTATUS fwdSt;
    UCHAR slot = 0u;

    WdfWaitLockAcquire(c->HwLock, NULL);
    if (!c->Running || !c->Core.host_active || !c->Core.port_connected || ep->Purging) {
      WdfWaitLockRelease(c->HwLock);
      urb->UrbBulkOrInterruptTransfer.TransferBufferLength = 0u;
      urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
      WdfRequestComplete(Request, STATUS_DEVICE_NOT_CONNECTED);
      return;
    }

    WdfSpinLockAcquire(c->StateLock);
    slot = AssignIntSlotLocked(c, ep);
    WdfSpinLockRelease(c->StateLock);

    if (slot == 0u) {
      WdfWaitLockRelease(c->HwLock);
      urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
      WdfRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
      return;
    }

    fwdSt = WdfRequestForwardToIoQueue(Request, ep->PendingIntQueue);
    if (NT_SUCCESS(fwdSt)) {
      ULONG idx = (ULONG)(slot - MTK_MUSB20_INT_SLOT_FIRST);
      if (!c->IntSlotArmed[idx] && dev->UsbAddress != 0u) {
        int ok = c->IntSlotConfigured[idx]
                   ? MtkMusb20HostIntInReArm(&c->Ops, &c->Core, slot, ep->DataToggle)
                   : MtkMusb20HostIntInStart(&c->Ops, &c->Core, slot,
                                          dev->UsbAddress, ComputeHubRoute(dev),
                                          dev->Speed ? dev->Speed : c->Core.port_speed,
                                          (uint8_t)(ep->EndpointAddress & 0x0Fu),
                                          ep->Interval, ep->MaxPacketSize, ep->DataToggle);
        if (ok) {
          c->IntSlotArmed[idx] = 1u;
          c->IntSlotConfigured[idx] = 1u;
        }
      }
      WdfWaitLockRelease(c->HwLock);
      return;
    }
    WdfWaitLockRelease(c->HwLock);
    WdfRequestComplete(Request, fwdSt);
    return;
  }

  WdfWaitLockAcquire(c->HwLock, NULL);

  if (!c->Running || !c->Core.host_active || !c->Core.port_connected) {
    urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
    ntSt = STATUS_DEVICE_NOT_CONNECTED;
  } else if (urb->UrbHeader.Function == URB_FUNCTION_CONTROL_TRANSFER ||
             urb->UrbHeader.Function == URB_FUNCTION_CONTROL_TRANSFER_EX) {
    struct _URB_CONTROL_TRANSFER *ct = &urb->UrbControlTransfer;
    const UCHAR *sp = (urb->UrbHeader.Function == URB_FUNCTION_CONTROL_TRANSFER_EX)
                          ? urb->UrbControlTransferEx.SetupPacket
                          : ct->SetupPacket;
    MTK_MUSB20_SETUP_PKT setup;
    PUCHAR dataBuf;
    uint32_t actual = 0u;
    MTK_MUSB20_XFER_STATUS xst;

    setup.bmRequestType = sp[0];
    setup.bRequest      = sp[1];
    setup.wValue        = (uint16_t)sp[2] | ((uint16_t)sp[3] << 8);
    setup.wIndex        = (uint16_t)sp[4] | ((uint16_t)sp[5] << 8);
    setup.wLength       = (uint16_t)sp[6] | ((uint16_t)sp[7] << 8);

    dataBuf = ResolveUrbBuffer(ct->TransferBuffer, ct->TransferBufferMDL, ct->TransferBufferLength);
    if (ct->TransferBufferLength > 0u && !dataBuf) {
      urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
      ntSt = STATUS_INSUFFICIENT_RESOURCES;
    } else {
      uint32_t reqLen = (ct->TransferBufferLength < setup.wLength)
                            ? ct->TransferBufferLength
                            : setup.wLength;
      xst = MtkMusb20HostControlTransferEx(&c->Ops, &c->Core,
                                        dev->UsbAddress,
                                        ComputeHubRoute(dev),
                                        dev->Speed ? dev->Speed : c->Core.port_speed,
                                        dev->Ep0MaxPacket ? dev->Ep0MaxPacket : 64u,
                                        &setup, dataBuf, reqLen, &actual);
      ct->TransferBufferLength = actual;
      urb->UrbHeader.Status    = MapCoreStatusToUsbd(xst);
      c->LastUrbStatus         = urb->UrbHeader.Status;
      RecordUrbTrace(c, urb->UrbHeader.Function, dev->UsbAddress, ep->EndpointAddress,
                     actual, urb->UrbHeader.Status, sp);
      ntSt                     = MapCoreStatusToNt(xst);
    }
  } else if (urb->UrbHeader.Function == URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER) {
    struct _URB_BULK_OR_INTERRUPT_TRANSFER *bt = &urb->UrbBulkOrInterruptTransfer;
    PUCHAR dataBuf = ResolveUrbBuffer(bt->TransferBuffer, bt->TransferBufferMDL, bt->TransferBufferLength);
    if (bt->TransferBufferLength > 0u && !dataBuf) {
      urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
      ntSt = STATUS_INSUFFICIENT_RESOURCES;
    } else {
      int isIn = ((ep->EndpointAddress & 0x80u) != 0u) ||
                 ((bt->TransferFlags & USBD_TRANSFER_DIRECTION_IN) != 0u);
      uint8_t proto = (ep->TransferType == USB_ENDPOINT_TYPE_INTERRUPT)
                          ? MTK_MUSB20_PROTO_INT
                          : MTK_MUSB20_PROTO_BULK;
      uint16_t mps = ep->MaxPacketSize ? ep->MaxPacketSize : 512u;
      uint32_t totalLen = bt->TransferBufferLength;
      uint32_t totalActual = 0u;
      MTK_MUSB20_XFER_STATUS xst = MTK_MUSB20_OK;

      /* 3-Tier USB 2.0 QoS Chunked Scheduler:
       * Slice large Bulk transfers into 16 KiB (~0.5 ms HS) quanta and release HwLock
       * between slices so Priority-1 HID Interrupt IN (EP2..EP11) re-arms and
       * Priority-2 RennsProtocol Display bursts are never starved by flash-drive I/O! */
      do {
        uint32_t rem = totalLen - totalActual;
        uint32_t sliceLen = rem;
        uint32_t sliceActual = 0u;
        if (proto == MTK_MUSB20_PROTO_BULK && sliceLen > MTK_MUSB20_QOS_BULK_SLICE_BYTES) {
          /* Keep slice aligned to endpoint MaxPacketSize so we never inject a false short packet */
          sliceLen = (MTK_MUSB20_QOS_BULK_SLICE_BYTES / mps) * mps;
          if (sliceLen == 0u) sliceLen = mps;
        }

        xst = MtkMusb20HostBulkTransferEx(&c->Ops, &c->Core,
                                       dev->UsbAddress,
                                       ComputeHubRoute(dev),
                                       dev->Speed ? dev->Speed : c->Core.port_speed,
                                       (uint8_t)(ep->EndpointAddress & 0x0Fu),
                                       isIn,
                                       proto,
                                       ep->Interval,
                                       mps,
                                       &ep->DataToggle,
                                       dataBuf ? (dataBuf + totalActual) : NULL,
                                       sliceLen,
                                       &sliceActual);
        totalActual += sliceActual;
        if (xst != MTK_MUSB20_OK) break;
        if (isIn && sliceActual < sliceLen) break; /* Short packet terminates Bulk IN */
        if (totalActual >= totalLen) break;

        /* Release HwLock briefly between 16 KiB slices to let HID/Display preempt */
        WdfWaitLockRelease(c->HwLock);
        WdfWaitLockAcquire(c->HwLock, NULL);
        if (!c->Running || !c->Core.host_active || !c->Core.port_connected || ep->Purging) {
          xst = MTK_MUSB20_ERR_DETACH;
          break;
        }
      } while (totalActual < totalLen);

      bt->TransferBufferLength = totalActual;
      urb->UrbHeader.Status    = MapCoreStatusToUsbd(xst);
      c->LastUrbStatus         = urb->UrbHeader.Status;
      RecordUrbTrace(c, urb->UrbHeader.Function, dev->UsbAddress, ep->EndpointAddress,
                     totalActual, urb->UrbHeader.Status, NULL);
      ntSt                     = MapCoreStatusToNt(xst);
    }
  } else if (urb->UrbHeader.Function == URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL ||
             urb->UrbHeader.Function == URB_FUNCTION_SYNC_RESET_PIPE ||
             urb->UrbHeader.Function == URB_FUNCTION_SYNC_CLEAR_STALL ||
             urb->UrbHeader.Function == URB_FUNCTION_RESET_PIPE) {
    ep->DataToggle = 0u;
    c->Core.ep1_tx_toggle = 0u;
    c->Core.ep1_rx_toggle = 0u;
    if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
      ULONG idx = (ULONG)(ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST);
      MtkMusb20HostIntInAbort(&c->Ops, ep->HwIntSlot);
      c->IntSlotArmed[idx] = 0u;
      c->IntSlotConfigured[idx] = 0u;
    }
    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    ntSt = STATUS_SUCCESS;
  } else {
    urb->UrbHeader.Status = USBD_STATUS_NOT_SUPPORTED;
    c->LastUrbStatus      = urb->UrbHeader.Status;
    RecordUrbTrace(c, urb->UrbHeader.Function, dev->UsbAddress, ep->EndpointAddress,
                   0u, urb->UrbHeader.Status, NULL);
    ntSt = STATUS_NOT_SUPPORTED;
  }

  WdfWaitLockRelease(c->HwLock);
  WdfRequestComplete(Request, ntSt);
}

static VOID NTAPI EvtEndpointCleanup(WDFOBJECT Object) {
  PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx((UCXENDPOINT)Object);
  PMTK_MUSB20_CTRL_CTX c = ep ? ep->Ctrl : NULL;
  if (ep && c) {
    WdfSpinLockAcquire(c->StateLock);
    ep->Purging = 1u;
    if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
      ULONG idx = (ULONG)(ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST);
      if (c->IntSlots[idx] == ep) c->IntSlots[idx] = NULL;
      c->IntSlotAbortMask |= (1u << idx);
      ep->HwIntSlot = 0u;
    }
    WdfSpinLockRelease(c->StateLock);
  }
}

static VOID CancelPendingIntQueue(WDFQUEUE PendingIntQueue) {
  WDFREQUEST req = NULL;
  if (!PendingIntQueue) return;
  while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(PendingIntQueue, &req)) && req) {
    WDF_REQUEST_PARAMETERS params;
    PURB urb;
    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(req, &params);
    urb = (PURB)params.Parameters.Others.Arg1;
    if (urb) {
      urb->UrbBulkOrInterruptTransfer.TransferBufferLength = 0u;
      urb->UrbHeader.Status = USBD_STATUS_CANCELED;
    }
    WdfRequestComplete(req, STATUS_CANCELLED);
    req = NULL;
  }
}

static VOID NTAPI EvtEndpointPurgeQueueComplete(WDFQUEUE Queue, WDFCONTEXT Context) {
  UCXENDPOINT ucxEp = (UCXENDPOINT)Context;
  UNREFERENCED_PARAMETER(Queue);
  if (ucxEp) {
    UcxEndpointPurgeComplete(ucxEp);
  }
}

static VOID NTAPI EvtEndpointAbortQueueComplete(WDFQUEUE Queue, WDFCONTEXT Context) {
  UCXENDPOINT ucxEp = (UCXENDPOINT)Context;
  /* Per UCX contract: EvtEndpointAbort cancels in-flight/queued transfers but
   * MUST leave the endpoint queue RUNNING (UCX does not call EvtEndpointStart
   * after EvtEndpointAbort). Restart the queue before completing abort! */
  if (Queue) {
    WdfIoQueueStart(Queue);
  }
  if (ucxEp) {
    UcxEndpointAbortComplete(ucxEp);
  }
}

static VOID NTAPI EvtEndpointPurge(UCXCONTROLLER UcxController, UCXENDPOINT UcxEndpoint) {
  PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(UcxEndpoint);
  UNREFERENCED_PARAMETER(UcxController);
  if (ep) {
    if (ep->Ctrl) {
      WdfSpinLockAcquire(ep->Ctrl->StateLock);
      ep->Purging = 1u;
      if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
        ep->Ctrl->IntSlotAbortMask |= (1u << (ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST));
      }
      WdfSpinLockRelease(ep->Ctrl->StateLock);
    }
    if (ep->PendingIntQueue) {
      CancelPendingIntQueue(ep->PendingIntQueue);
      WdfIoQueuePurge(ep->PendingIntQueue, NULL, NULL);
    }
    if (ep->IoQueue) {
      WdfIoQueuePurge(ep->IoQueue, EvtEndpointPurgeQueueComplete, UcxEndpoint);
      return;
    }
  }
  UcxEndpointPurgeComplete(UcxEndpoint);
}

static VOID NTAPI EvtEndpointStart(UCXCONTROLLER UcxController, UCXENDPOINT UcxEndpoint) {
  PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(UcxEndpoint);
  UNREFERENCED_PARAMETER(UcxController);
  if (ep) {
    if (ep->Ctrl) {
      WdfSpinLockAcquire(ep->Ctrl->StateLock);
      ep->Purging = 0u;
      WdfSpinLockRelease(ep->Ctrl->StateLock);
    }
    if (ep->PendingIntQueue) WdfIoQueueStart(ep->PendingIntQueue);
    if (ep->IoQueue) WdfIoQueueStart(ep->IoQueue);
  }
}

static VOID NTAPI EvtEndpointAbort(UCXCONTROLLER UcxController, UCXENDPOINT UcxEndpoint) {
  PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(UcxEndpoint);
  UNREFERENCED_PARAMETER(UcxController);
  if (ep) {
    if (ep->Ctrl) {
      WdfSpinLockAcquire(ep->Ctrl->StateLock);
      if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
        ep->Ctrl->IntSlotAbortMask |= (1u << (ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST));
      }
      WdfSpinLockRelease(ep->Ctrl->StateLock);
    }
    /* Drain queued Interrupt IN requests while keeping PendingIntQueue started */
    if (ep->PendingIntQueue) {
      CancelPendingIntQueue(ep->PendingIntQueue);
    }
    /* Purge IoQueue asynchronously and immediately restart it in callback before UcxEndpointAbortComplete */
    if (ep->IoQueue) {
      WdfIoQueuePurge(ep->IoQueue, EvtEndpointAbortQueueComplete, UcxEndpoint);
      return;
    }
  }
  UcxEndpointAbortComplete(UcxEndpoint);
}

static VOID NTAPI EvtEndpointOkToCancelTransfers(UCXENDPOINT UcxEndpoint) {
  UNREFERENCED_PARAMETER(UcxEndpoint);
}

static VOID NTAPI EvtEndpointReset(UCXCONTROLLER UcxController, UCXENDPOINT UcxEndpoint, WDFREQUEST Request) {
  PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(UcxEndpoint);
  UNREFERENCED_PARAMETER(UcxController);
  if (ep && ep->Ctrl) {
    WdfSpinLockAcquire(ep->Ctrl->StateLock);
    ep->DataToggle = 0u;
    if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
      ULONG idx = (ULONG)(ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST);
      ep->Ctrl->IntSlotAbortMask |= (1u << idx);
      ep->Ctrl->IntSlotConfigured[idx] = 0u;
    }
    if (ep->EndpointAddress & 0x80u) ep->Ctrl->Core.ep1_rx_toggle = 0u;
    else ep->Ctrl->Core.ep1_tx_toggle = 0u;
    WdfSpinLockRelease(ep->Ctrl->StateLock);
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtDefaultEndpointUpdate(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PDEFAULT_ENDPOINT_UPDATE upd;
  UNREFERENCED_PARAMETER(UcxController);

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  upd = (PDEFAULT_ENDPOINT_UPDATE)params.Parameters.Others.Arg1;
  if (upd && upd->DefaultEndpoint && upd->MaxPacketSize > 0u) {
    PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(upd->DefaultEndpoint);
    if (ep) {
      ep->MaxPacketSize = (USHORT)upd->MaxPacketSize;
      if (ep->Dev) ep->Dev->Ep0MaxPacket = (UCHAR)upd->MaxPacketSize;
    }
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static NTSTATUS CreateEndpointQueue(PMTK_MUSB20_CTRL_CTX c, PMTK_MUSB20_EP_CTX ep, UCXENDPOINT ucxEp) {
  WDF_IO_QUEUE_CONFIG qcfg;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDFQUEUE queue = NULL;
  PMTK_MUSB20_EP_Q_CTX qctx;
  NTSTATUS st;

  WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchSequential);
  qcfg.EvtIoInternalDeviceControl = EvtEndpointIoInternalDeviceControl;

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_EP_Q_CTX);
  attrs.ParentObject   = ucxEp;
  attrs.ExecutionLevel = WdfExecutionLevelPassive;

  st = WdfIoQueueCreate(c->Device, &qcfg, &attrs, &queue);
  if (!NT_SUCCESS(st)) return st;

  qctx = GetUsbEpQueueCtx(queue);
  qctx->Ep = ep;
  ep->IoQueue = queue;
  UcxEndpointSetWdfIoQueue(ucxEp, queue);
  return STATUS_SUCCESS;
}

/* ==================== UCX 1.6 USB Device Callbacks ==================== */

static VOID NTAPI EvtUsbDeviceEndpointsConfigure(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  WDF_REQUEST_PARAMETERS params;
  PENDPOINTS_CONFIGURE cfg = NULL;
  ULONG i;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  cfg = (PENDPOINTS_CONFIGURE)params.Parameters.Others.Arg1;

  if (c) {
    WdfSpinLockAcquire(c->StateLock);
    c->Core.ep1_tx_toggle = 0u;
    c->Core.ep1_rx_toggle = 0u;
    if (cfg && cfg->EndpointsToEnable) {
      for (i = 0u; i < cfg->EndpointsToEnableCount; ++i) {
        if (cfg->EndpointsToEnable[i]) {
          PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(cfg->EndpointsToEnable[i]);
          if (ep) {
            ep->DataToggle = 0u;
            ep->Purging = 0u;
            if (ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
              ULONG idx = (ULONG)(ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST);
              c->IntSlotConfigured[idx] = 0u;
            }
          }
        }
      }
    }
    if (cfg && cfg->EndpointsToDisable) {
      for (i = 0u; i < cfg->EndpointsToDisableCount; ++i) {
        if (cfg->EndpointsToDisable[i]) {
          PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(cfg->EndpointsToDisable[i]);
          if (ep && ep->HwIntSlot >= MTK_MUSB20_INT_SLOT_FIRST && ep->HwIntSlot <= MTK_MUSB20_INT_SLOT_LAST) {
            ULONG idx = (ULONG)(ep->HwIntSlot - MTK_MUSB20_INT_SLOT_FIRST);
            if (c->IntSlots[idx] == ep) c->IntSlots[idx] = NULL;
            c->IntSlotAbortMask |= (1u << idx);
            ep->HwIntSlot = 0u;
          }
        }
      }
    }
    WdfSpinLockRelease(c->StateLock);
    if (cfg && cfg->EndpointsToEnable) {
      for (i = 0u; i < cfg->EndpointsToEnableCount; ++i) {
        if (cfg->EndpointsToEnable[i]) {
          PMTK_MUSB20_EP_CTX ep = GetUsbEpCtx(cfg->EndpointsToEnable[i]);
          if (ep) {
            if (ep->PendingIntQueue) WdfIoQueueStart(ep->PendingIntQueue);
            if (ep->IoQueue) WdfIoQueueStart(ep->IoQueue);
          }
        }
      }
    }
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtUsbDeviceEnable(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  UNREFERENCED_PARAMETER(UcxController);
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtUsbDeviceDisable(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  WDF_REQUEST_PARAMETERS params;
  PUSBDEVICE_DISABLE dis = NULL;
  ULONG i;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  dis = (PUSBDEVICE_DISABLE)params.Parameters.Others.Arg1;
  if (c && dis && dis->UsbDevice) {
    PMTK_MUSB20_DEV_CTX dev = GetUsbDevCtx(dis->UsbDevice);
    if (dev) {
      WdfSpinLockAcquire(c->StateLock);
      for (i = 0u; i < MTK_MUSB20_MAX_INT_SLOTS; ++i) {
        if (c->IntSlots[i] && c->IntSlots[i]->Dev == dev) {
          c->IntSlots[i]->HwIntSlot = 0u;
          c->IntSlots[i] = NULL;
          c->IntSlotAbortMask |= (1u << i);
          c->IntSlotConfigured[i] = 0u;
        }
      }
      dev->UsbAddress = 0u;
      WdfSpinLockRelease(c->StateLock);
    }
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtUsbDeviceReset(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  WDF_REQUEST_PARAMETERS params;
  PUSBDEVICE_RESET rst;
  ULONG i;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  rst = (PUSBDEVICE_RESET)params.Parameters.Others.Arg1;
  if (rst && rst->UsbDevice) {
    PMTK_MUSB20_DEV_CTX dev = GetUsbDevCtx(rst->UsbDevice);
    if (dev) {
      if (c) {
        WdfSpinLockAcquire(c->StateLock);
        for (i = 0u; i < MTK_MUSB20_MAX_INT_SLOTS; ++i) {
          if (c->IntSlots[i] && c->IntSlots[i]->Dev == dev) {
            c->IntSlotAbortMask |= (1u << i);
            c->IntSlotConfigured[i] = 0u;
          }
        }
        dev->UsbAddress = 0u;
        WdfSpinLockRelease(c->StateLock);
      } else {
        dev->UsbAddress = 0u;
      }
    }
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtUsbDeviceAddress(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  WDF_REQUEST_PARAMETERS params;
  PUSBDEVICE_ADDRESS addrReq;
  NTSTATUS st;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  addrReq = (PUSBDEVICE_ADDRESS)params.Parameters.Others.Arg1;
  if (!c || !addrReq || !addrReq->UsbDevice) {
    WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
    return;
  }

  st = EnqueueDeferredWork(c, MTK_MUSB20_OP_SET_ADDRESS, Request, addrReq->UsbDevice);
  if (!NT_SUCCESS(st)) {
    WdfRequestComplete(Request, st);
  }
}

static VOID NTAPI EvtUsbDeviceUpdate(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PUSBDEVICE_UPDATE upd;
  UNREFERENCED_PARAMETER(UcxController);

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  upd = (PUSBDEVICE_UPDATE)params.Parameters.Others.Arg1;
  if (upd && upd->UsbDevice && upd->Flags.UpdateDeviceDescriptor && upd->DeviceDescriptor) {
    PMTK_MUSB20_DEV_CTX dev = GetUsbDevCtx(upd->UsbDevice);
    if (dev && upd->DeviceDescriptor->bMaxPacketSize0 > 0u) {
      dev->Ep0MaxPacket = upd->DeviceDescriptor->bMaxPacketSize0;
    }
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtUsbDeviceHubInfo(UCXCONTROLLER UcxController, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PUSBDEVICE_HUB_INFO hinfo;
  UNREFERENCED_PARAMETER(UcxController);
  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  hinfo = (PUSBDEVICE_HUB_INFO)params.Parameters.Others.Arg1;
  if (hinfo && hinfo->UsbDevice) {
    PMTK_MUSB20_DEV_CTX dev = GetUsbDevCtx(hinfo->UsbDevice);
    if (dev) dev->IsMultiTt = (hinfo->NumberOfTTs > 1u) ? 1u : 0u;
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static NTSTATUS NTAPI EvtUsbDeviceDefaultEndpointAdd(UCXCONTROLLER UcxController,
                                                     UCXUSBDEVICE UcxUsbDevice,
                                                     ULONG MaxPacketSize,
                                                     PUCXENDPOINT_INIT UcxEndpointInit) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  PMTK_MUSB20_DEV_CTX dev = GetUsbDevCtx(UcxUsbDevice);
  UCX_DEFAULT_ENDPOINT_EVENT_CALLBACKS cbs;
  WDF_OBJECT_ATTRIBUTES attrs;
  UCXENDPOINT ucxEp = NULL;
  PMTK_MUSB20_EP_CTX ep;
  NTSTATUS st;

  UCX_DEFAULT_ENDPOINT_EVENT_CALLBACKS_INIT(&cbs,
                                            EvtEndpointPurge,
                                            EvtEndpointStart,
                                            EvtEndpointAbort,
                                            EvtEndpointOkToCancelTransfers,
                                            EvtDefaultEndpointUpdate);
  UcxDefaultEndpointInitSetEventCallbacks(UcxEndpointInit, &cbs);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_EP_CTX);
  st = UcxEndpointCreate(UcxUsbDevice, &UcxEndpointInit, &attrs, &ucxEp);
  if (!NT_SUCCESS(st)) return st;

  ep = GetUsbEpCtx(ucxEp);
  RtlZeroMemory(ep, sizeof(*ep));
  ep->Ctrl            = c;
  ep->Dev             = dev;
  ep->UcxEndpoint     = ucxEp;
  ep->EndpointAddress = 0u;
  ep->TransferType    = USB_ENDPOINT_TYPE_CONTROL;
  ep->MaxPacketSize   = (USHORT)(MaxPacketSize ? MaxPacketSize : 64u);
  ep->IsDefault       = TRUE;
  if (dev) dev->Ep0MaxPacket = (UCHAR)ep->MaxPacketSize;

  return CreateEndpointQueue(c, ep, ucxEp);
}

static NTSTATUS NTAPI EvtUsbDeviceEndpointAdd(UCXCONTROLLER UcxController,
                                              UCXUSBDEVICE UcxUsbDevice,
                                              PUSB_ENDPOINT_DESCRIPTOR UsbEndpointDescriptor,
                                              ULONG UsbEndpointDescriptorBufferLength,
                                              PUSB_SUPERSPEED_ENDPOINT_COMPANION_DESCRIPTOR SuperSpeedCompanion,
                                              PUCXENDPOINT_INIT UcxEndpointInit) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  PMTK_MUSB20_DEV_CTX dev = GetUsbDevCtx(UcxUsbDevice);
  UCX_ENDPOINT_EVENT_CALLBACKS cbs;
  WDF_OBJECT_ATTRIBUTES attrs;
  UCXENDPOINT ucxEp = NULL;
  PMTK_MUSB20_EP_CTX ep;
  NTSTATUS st;

  UNREFERENCED_PARAMETER(SuperSpeedCompanion);
  if (!UsbEndpointDescriptor || UsbEndpointDescriptorBufferLength < sizeof(USB_ENDPOINT_DESCRIPTOR)) {
    return STATUS_INVALID_PARAMETER;
  }

  UCX_ENDPOINT_EVENT_CALLBACKS_INIT(&cbs,
                                    EvtEndpointPurge,
                                    EvtEndpointStart,
                                    EvtEndpointAbort,
                                    EvtEndpointReset,
                                    EvtEndpointOkToCancelTransfers,
                                    NULL, NULL, NULL);
  UcxEndpointInitSetEventCallbacks(UcxEndpointInit, &cbs);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_EP_CTX);
  attrs.EvtCleanupCallback = EvtEndpointCleanup;
  st = UcxEndpointCreate(UcxUsbDevice, &UcxEndpointInit, &attrs, &ucxEp);
  if (!NT_SUCCESS(st)) return st;

  ep = GetUsbEpCtx(ucxEp);
  RtlZeroMemory(ep, sizeof(*ep));
  ep->Ctrl            = c;
  ep->Dev             = dev;
  ep->UcxEndpoint     = ucxEp;
  ep->EndpointAddress = UsbEndpointDescriptor->bEndpointAddress;
  ep->TransferType    = (UCHAR)(UsbEndpointDescriptor->bmAttributes & USB_ENDPOINT_TYPE_MASK);
  ep->Interval        = UsbEndpointDescriptor->bInterval;
  ep->MaxPacketSize   = (USHORT)(UsbEndpointDescriptor->wMaxPacketSize & 0x07FFu);
  ep->IsDefault       = FALSE;

  if (ep->TransferType == USB_ENDPOINT_TYPE_INTERRUPT && (ep->EndpointAddress & 0x80u) != 0u) {
    WDF_IO_QUEUE_CONFIG pqCfg;
    WDF_OBJECT_ATTRIBUTES pqAttrs;
    WDF_IO_QUEUE_CONFIG_INIT(&pqCfg, WdfIoQueueDispatchManual);
    WDF_OBJECT_ATTRIBUTES_INIT(&pqAttrs);
    pqAttrs.ParentObject = ucxEp;
    st = WdfIoQueueCreate(c->Device, &pqCfg, &pqAttrs, &ep->PendingIntQueue);
    if (!NT_SUCCESS(st)) return st;
  }

  return CreateEndpointQueue(c, ep, ucxEp);
}

/* ==================== UCX 1.6 Root Hub Callbacks ==================== */

static VOID NTAPI EvtRootHubGetInfo(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PROOTHUB_INFO info;
  UNREFERENCED_PARAMETER(UcxRootHub);

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  info = (PROOTHUB_INFO)params.Parameters.Others.Arg1;
  if (!info || info->Size < sizeof(ROOTHUB_INFO)) {
    WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
    return;
  }

  info->ControllerType   = ControllerTypeXhci;
  info->NumberOf20Ports  = 1u;
  info->NumberOf30Ports  = 0u;
  info->MaxU1ExitLatency = 0u;
  info->MaxU2ExitLatency = 0u;
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubGet20PortInfo(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PROOTHUB_20PORTS_INFO info;
  UNREFERENCED_PARAMETER(UcxRootHub);

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  info = (PROOTHUB_20PORTS_INFO)params.Parameters.Others.Arg1;
  if (!info || info->NumberOfPorts < 1u || !info->PortInfoArray || !info->PortInfoArray[0]) {
    WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
    return;
  }

  RtlZeroMemory(info->PortInfoArray[0], sizeof(ROOTHUB_20PORT_INFO));
  info->PortInfoArray[0]->PortNumber               = 1u;
  info->PortInfoArray[0]->MinorRevision            = 0u;
  info->PortInfoArray[0]->HubDepth                 = 0u;
  info->PortInfoArray[0]->Removable                = TriStateTrue;
  info->PortInfoArray[0]->IntegratedHubImplemented = TriStateFalse;
  info->PortInfoArray[0]->DebugCapable             = TriStateFalse;
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubGet30PortInfo(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  UNREFERENCED_PARAMETER(UcxRootHub);
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubGetHubStatus(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PURB urb;
  UNREFERENCED_PARAMETER(UcxRootHub);

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (urb) {
    struct _URB_CONTROL_TRANSFER *ct = &urb->UrbControlTransfer;
    PUCHAR buf = ResolveUrbBuffer(ct->TransferBuffer, ct->TransferBufferMDL, ct->TransferBufferLength);
    if (buf && ct->TransferBufferLength >= sizeof(USB_HUB_STATUS_AND_CHANGE)) {
      RtlZeroMemory(buf, sizeof(USB_HUB_STATUS_AND_CHANGE));
      ct->TransferBufferLength = sizeof(USB_HUB_STATUS_AND_CHANGE);
    }
    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubSetHubFeature(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PURB urb;
  UNREFERENCED_PARAMETER(UcxRootHub);
  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (urb) urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubClearHubFeature(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  EvtRootHubSetHubFeature(UcxRootHub, Request);
}

static VOID NTAPI EvtRootHubGetPortErrorCount(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  WDF_REQUEST_PARAMETERS params;
  PURB urb;
  UNREFERENCED_PARAMETER(UcxRootHub);
  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (urb) {
    struct _URB_CONTROL_TRANSFER *ct = &urb->UrbControlTransfer;
    PUCHAR buf = ResolveUrbBuffer(ct->TransferBuffer, ct->TransferBufferMDL, ct->TransferBufferLength);
    if (buf && ct->TransferBufferLength >= 2u) {
      buf[0] = 0u; buf[1] = 0u;
      ct->TransferBufferLength = 2u;
    }
    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubGetPortStatus(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  PMTK_MUSB20_RH_CTX rh = GetUsbRhCtx(UcxRootHub);
  PMTK_MUSB20_CTRL_CTX c = rh ? rh->Ctrl : NULL;
  WDF_REQUEST_PARAMETERS params;
  PURB urb;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (c && urb) {
    struct _URB_CONTROL_TRANSFER *ct = &urb->UrbControlTransfer;
    PUCHAR buf = ResolveUrbBuffer(ct->TransferBuffer, ct->TransferBufferMDL, ct->TransferBufferLength);
    if (buf && ct->TransferBufferLength >= sizeof(USB_PORT_STATUS_AND_CHANGE)) {
      USB_PORT_STATUS_AND_CHANGE psc;
      RtlZeroMemory(&psc, sizeof(psc));

      WdfSpinLockAcquire(c->StateLock);
      if (c->HubPortPowered || c->Core.host_active) {
        psc.PortStatus.Usb20PortStatus.PortPower = 1u;
      }
      if (c->Core.host_active && c->Core.port_connected) {
        psc.PortStatus.Usb20PortStatus.CurrentConnectStatus = 1u;
        if (c->Core.port_enabled) {
          psc.PortStatus.Usb20PortStatus.PortEnabledDisabled = 1u;
        }
        if (c->Core.port_speed == MTK_MUSB20_SPD_HIGH) {
          psc.PortStatus.Usb20PortStatus.HighSpeedDeviceAttached = 1u;
        } else if (c->Core.port_speed == MTK_MUSB20_SPD_LOW) {
          psc.PortStatus.Usb20PortStatus.LowSpeedDeviceAttached = 1u;
        }
      }
      if (c->Core.vbus_error) {
        psc.PortStatus.Usb20PortStatus.OverCurrent = 1u;
      }
      if (c->Core.connect_change) psc.PortChange.Usb20PortChange.ConnectStatusChange = 1u;
      if (c->Core.enable_change)  psc.PortChange.Usb20PortChange.PortEnableDisableChange = 1u;
      if (c->Core.reset_change)   psc.PortChange.Usb20PortChange.ResetChange = 1u;
      WdfSpinLockRelease(c->StateLock);

      RtlCopyMemory(buf, &psc, sizeof(psc));
      ct->TransferBufferLength = sizeof(psc);
    }
    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubSetPortFeature(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  PMTK_MUSB20_RH_CTX rh = GetUsbRhCtx(UcxRootHub);
  PMTK_MUSB20_CTRL_CTX c = rh ? rh->Ctrl : NULL;
  WDF_REQUEST_PARAMETERS params;
  PURB urb;
  uint16_t feat = 0u;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (!c || !urb) {
    WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
    return;
  }

  feat = (uint16_t)urb->UrbControlTransfer.SetupPacket[2] |
         ((uint16_t)urb->UrbControlTransfer.SetupPacket[3] << 8);

  if (feat == MTK_MUSB20_FEAT_PORT_POWER) {
    WdfSpinLockAcquire(c->StateLock);
    c->HubPortPowered = 1u;
    WdfSpinLockRelease(c->StateLock);
    /* Passive safety: USBHUB3 power-on does NOT force 5V OTG boost or touch MUSB! */
    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    WdfRequestComplete(Request, STATUS_SUCCESS);
    return;
  }
  if (feat == MTK_MUSB20_FEAT_PORT_RESET) {
    NTSTATUS st = EnqueueDeferredWork(c, MTK_MUSB20_OP_PORT_RESET, Request, NULL);
    if (!NT_SUCCESS(st)) {
      urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
      WdfRequestComplete(Request, st);
    }
    return;
  }

  urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubClearPortFeature(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  PMTK_MUSB20_RH_CTX rh = GetUsbRhCtx(UcxRootHub);
  PMTK_MUSB20_CTRL_CTX c = rh ? rh->Ctrl : NULL;
  WDF_REQUEST_PARAMETERS params;
  PURB urb;
  uint16_t feat = 0u;

  WDF_REQUEST_PARAMETERS_INIT(&params);
  WdfRequestGetParameters(Request, &params);
  urb = (PURB)params.Parameters.Others.Arg1;
  if (c && urb) {
    feat = (uint16_t)urb->UrbControlTransfer.SetupPacket[2] |
           ((uint16_t)urb->UrbControlTransfer.SetupPacket[3] << 8);
    WdfSpinLockAcquire(c->StateLock);
    if (feat == MTK_MUSB20_FEAT_C_PORT_CONNECTION) c->Core.connect_change = 0u;
    else if (feat == MTK_MUSB20_FEAT_C_PORT_ENABLE) c->Core.enable_change = 0u;
    else if (feat == MTK_MUSB20_FEAT_C_PORT_RESET)  c->Core.reset_change  = 0u;
    else if (feat == MTK_MUSB20_FEAT_PORT_ENABLE)   c->Core.port_enabled  = 0u;
    else if (feat == MTK_MUSB20_FEAT_PORT_POWER)    c->HubPortPowered     = 0u;
    WdfSpinLockRelease(c->StateLock);
    urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
  }
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID NTAPI EvtRootHubInterruptTx(UCXROOTHUB UcxRootHub, WDFREQUEST Request) {
  PMTK_MUSB20_RH_CTX rh = GetUsbRhCtx(UcxRootHub);
  PMTK_MUSB20_CTRL_CTX c = rh ? rh->Ctrl : NULL;
  BOOLEAN immediate = FALSE;

  if (!c) {
    WdfRequestComplete(Request, STATUS_INVALID_DEVICE_STATE);
    return;
  }

  WdfSpinLockAcquire(c->StateLock);
  immediate = HasPortChangeBits(&c->Core);
  WdfSpinLockRelease(c->StateLock);

  if (immediate) {
    WDF_REQUEST_PARAMETERS params;
    PURB urb;
    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);
    urb = (PURB)params.Parameters.Others.Arg1;
    if (urb) {
      struct _URB_BULK_OR_INTERRUPT_TRANSFER *xfer = &urb->UrbBulkOrInterruptTransfer;
      PUCHAR buf = ResolveUrbBuffer(xfer->TransferBuffer, xfer->TransferBufferMDL, xfer->TransferBufferLength);
      if (buf && xfer->TransferBufferLength >= 1u) {
        RtlZeroMemory(buf, xfer->TransferBufferLength);
        buf[0] = 0x02u;
        xfer->TransferBufferLength = 1u;
      }
      urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    }
    WdfRequestComplete(Request, STATUS_SUCCESS);
    return;
  }

  {
    NTSTATUS st = WdfRequestForwardToIoQueue(Request, c->RootHubIntQueue);
    if (!NT_SUCCESS(st)) {
      WdfRequestComplete(Request, st);
    }
  }
}

/* ==================== UCX 1.6 Controller Callbacks ==================== */

static NTSTATUS NTAPI EvtControllerQueryUsbCapability(UCXCONTROLLER UcxController,
                                                      PGUID CapabilityType,
                                                      ULONG OutputBufferLength,
                                                      PVOID OutputBuffer,
                                                      PULONG ResultLength) {
  UNREFERENCED_PARAMETER(UcxController);
  UNREFERENCED_PARAMETER(OutputBufferLength);
  UNREFERENCED_PARAMETER(OutputBuffer);
  if (ResultLength) *ResultLength = 0u;
  if (CapabilityType &&
      IsEqualGUID(CapabilityType, &GUID_USB_CAPABILITY_DEVICE_CONNECTION_HIGH_SPEED_COMPATIBLE)) {
    return STATUS_SUCCESS;
  }
  return STATUS_NOT_SUPPORTED;
}

static NTSTATUS NTAPI EvtControllerGetCurrentFrameNumber(UCXCONTROLLER UcxController, PULONG FrameNumber) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  if (!FrameNumber) return STATUS_INVALID_PARAMETER;
  if (c && c->Running && c->Core.host_active && c->MusbVa) {
    *FrameNumber = (ULONG)(WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_FRAME) & 0x07FFu);
  } else {
    *FrameNumber = 0u;
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtControllerUsbDeviceAdd(UCXCONTROLLER UcxController,
                                                PUCXUSBDEVICE_INFO UcxUsbDeviceInfo,
                                                PUCXUSBDEVICE_INIT UsbDeviceInit) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  UCX_USBDEVICE_EVENT_CALLBACKS cbs;
  WDF_OBJECT_ATTRIBUTES attrs;
  UCXUSBDEVICE usbDev = NULL;
  PMTK_MUSB20_DEV_CTX dev;
  NTSTATUS st;

  UCX_USBDEVICE_EVENT_CALLBACKS_INIT(&cbs,
                                     EvtUsbDeviceEndpointsConfigure,
                                     EvtUsbDeviceEnable,
                                     EvtUsbDeviceDisable,
                                     EvtUsbDeviceReset,
                                     EvtUsbDeviceAddress,
                                     EvtUsbDeviceUpdate,
                                     EvtUsbDeviceHubInfo,
                                     EvtUsbDeviceDefaultEndpointAdd,
                                     EvtUsbDeviceEndpointAdd);
  UcxUsbDeviceInitSetEventCallbacks(UsbDeviceInit, &cbs);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_DEV_CTX);
  st = UcxUsbDeviceCreate(UcxController, &UsbDeviceInit, &attrs, &usbDev);
  if (!NT_SUCCESS(st)) return st;

  dev = GetUsbDevCtx(usbDev);
  RtlZeroMemory(dev, sizeof(*dev));
  dev->Ctrl         = c;
  dev->UcxUsbDevice = usbDev;
  dev->UsbAddress   = 0u;
  dev->Ep0MaxPacket = 64u;
  if (UcxUsbDeviceInfo) {
    dev->TtHub = UcxUsbDeviceInfo->TtHub;
    if (UcxUsbDeviceInfo->TtHub &&
        UcxUsbDeviceInfo->PortPath.TTHubDepth > 0u &&
        UcxUsbDeviceInfo->PortPath.TTHubDepth < UcxUsbDeviceInfo->PortPath.PortPathDepth &&
        UcxUsbDeviceInfo->PortPath.TTHubDepth < MAX_USB_DEVICE_DEPTH) {
      dev->TtPort = (UCHAR)UcxUsbDeviceInfo->PortPath.PortPath[UcxUsbDeviceInfo->PortPath.TTHubDepth];
    }
    if (UcxUsbDeviceInfo->DeviceSpeed == UsbHighSpeed) dev->Speed = MTK_MUSB20_SPD_HIGH;
    else if (UcxUsbDeviceInfo->DeviceSpeed == UsbFullSpeed) dev->Speed = MTK_MUSB20_SPD_FULL;
    else if (UcxUsbDeviceInfo->DeviceSpeed == UsbLowSpeed) {
      dev->Speed = MTK_MUSB20_SPD_LOW;
      dev->Ep0MaxPacket = 8u;
    } else {
      dev->Speed = c ? c->Core.port_speed : MTK_MUSB20_SPD_HIGH;
    }
  }
  if (c) InterlockedIncrement(&c->DevCount);
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtControllerReset(UCXCONTROLLER UcxController) {
  PMTK_MUSB20_CTRL_CTX c = CtrlFromUcx(UcxController);
  if (!c || !NT_SUCCESS(EnqueueDeferredWork(c, MTK_MUSB20_OP_CONTROLLER_RESET, NULL, NULL))) {
    UCX_CONTROLLER_RESET_COMPLETE_INFO info;
    UCX_CONTROLLER_RESET_COMPLETE_INFO_INIT(&info, UcxControllerStateLost, FALSE);
    UcxControllerResetComplete(UcxController, &info);
  }
}

/* ==================== Control Device (\\.\MtkMusb20Host) IOCTLs ==================== */

static void FillStatusStruct(PMTK_MUSB20_CTRL_CTX c, MTK_MUSB20_STATUS *out) {
  MTK_MUSB20_PROBE_INFO p;
  RtlZeroMemory(out, sizeof(*out));
  out->StructVersion = MTK_MUSB20_STATUS_VERSION;
  out->StructSize    = sizeof(*out);
  if (!c) return;

  RtlZeroMemory(&p, sizeof(p));
  if (c->Running && c->MusbVa && c->TphyVa) {
    (void)MtkMusb20HostProbeReadOnly(&c->Ops, &p);
    c->LastProbe = p;
  } else {
    p = c->LastProbe;
  }

  WdfSpinLockAcquire(c->StateLock);
  out->Running           = c->Running;
  out->MappedMmioCount   = c->MappedMmioCount;
  out->ConnectedIrqCount = c->ConnectedIrqCount;
  out->UcxReady          = c->UcxReady;
  out->DiagStage         = c->DiagStage;
  out->LastNtStatus      = (uint32_t)c->LastNtStatus;

  out->HostActive        = c->Core.host_active;
  out->Otg5vActive       = c->Otg5vActive;
  out->OtgDenyReason     = c->OtgDenyReason;
  out->BatterySocPct     = c->BatterySocPct;
  out->BatteryVbatMv     = c->BatteryVbatMv;
  out->ChargerVbusMv     = c->ChargerVbusMv;

  out->PortConnected     = c->Core.port_connected;
  out->PortEnabled       = c->Core.port_enabled;
  out->PortSpeed         = c->Core.port_speed;
  out->VbusError         = c->Core.vbus_error;

  out->MusbHwvers        = p.musb_hwvers;
  out->MusbPower         = p.musb_power;
  out->MusbDevctl        = p.musb_devctl;
  out->MusbIntrusb       = p.musb_intrusb;
  out->TphyDtm0          = p.tphy_dtm0;
  out->TphyDtm1          = p.tphy_dtm1;

  out->IrqCount          = (uint32_t)c->IrqCount;
  out->UcxUrbCount       = (uint32_t)c->UcxUrbCount;
  out->CtrlXferCount     = c->Core.ctrl_xfer_count;
  out->BulkTxBytes       = c->Core.bulk_tx_bytes;
  out->BulkRxBytes       = c->Core.bulk_rx_bytes;
  out->ErrorCount        = c->Core.error_count;

  out->MscReady          = c->LastMsc.ready;
  out->MscVidPid         = c->LastMscVidPid;
  out->MscBlockCount     = c->LastMsc.block_count;
  out->MscBlockSize      = c->LastMsc.block_size;
  out->MscMbrSig         = c->LastMscMbrSig;
  RtlCopyMemory(out->MscVendor,  c->LastMsc.vendor,  sizeof(c->LastMsc.vendor));
  RtlCopyMemory(out->MscProduct, c->LastMsc.product, sizeof(c->LastMsc.product));

  out->IntInPktCount     = (uint32_t)c->IntInPktCount;
  out->DevCount          = (uint32_t)c->DevCount;
  out->LastUrbStatus     = c->LastUrbStatus;
  {
    ULONG i, act = 0u;
    for (i = 0u; i < MTK_MUSB20_MAX_INT_SLOTS; ++i) {
      if (c->IntSlots[i] != NULL) act++;
    }
    out->ActiveIntSlots = act;
  }

  out->AutoOtgEnabled    = c->AutoOtgEnabled;
  out->ManualHostMode    = c->ManualHostMode;
  out->AudioProxyReady   = c->AudioProxyReady;
  out->AwDetected        = c->Aw.detected;
  out->AwDeviceId        = c->Aw.device_id;
  out->AwRole            = c->Aw.role;
  out->AwActiveCc        = c->Aw.active_cc;
  out->AwCc1State        = c->Aw.cc1_state;
  out->AwCc2State        = c->Aw.cc2_state;
  out->AwVbusOk          = c->Aw.vbus_ok;
  out->AwLastTogss       = c->Aw.last_togss;
  out->AwLastStatus0     = c->Aw.last_status0;
  out->AwLastControl2    = c->Aw.last_control2;
  out->AwLastSwitches0   = c->Aw.last_switches0;
  out->DrvbusFlags       = c->DrvbusFlags;
  out->AwIoErrCount      = c->Aw.io_err_count;
  out->AutoAttachCount   = c->AutoAttachCount;
  out->AutoDetachCount   = c->AutoDetachCount;
  WdfSpinLockRelease(c->StateLock);
}

static void SafeHostDisableLocked(PMTK_MUSB20_CTRL_CTX c,
                                  MTK_MUSB20_PENDING_COMP *comps,
                                  ULONG *compCount,
                                  ULONG maxComp) {
  MTK_BAT_USB_OTG_RESP r;
  ULONG i;
  if (!c) return;
  if (c->PollTimer) WdfTimerStop(c->PollTimer, FALSE);
  for (i = 0u; i < MTK_MUSB20_MAX_INT_SLOTS; ++i) {
    c->IntSlotArmed[i] = 0u;
    c->IntSlotConfigured[i] = 0u;
  }
  if (c->Core.host_active || c->Core.phy_switched) {
    (void)MtkMusb20HostStop(&c->Ops, &c->Core);
  }
  DrainAllPendingIntUrbsLocked(c, comps, compCount, maxComp);
  /* Exact stock sc8989x_set_otg(0) order: lower GPIO 86 DRVBUS LOW before REG03 OTG=0.
   * During shutdown/teardown (Running == 0) skip cross-driver Battery/BT IOCTLs if
   * OTG 5V and Host were already idle — Mtk6366Sc89890hBat's own D0Exit independently
   * cuts SC89890H boost, and its power-managed queue may already be stopped in D3Final. */
  if (c->Running != 0u || c->Otg5vActive != 0u || c->Core.host_active != 0u || c->ManualHostMode != 0u) {
    (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_LOW, NULL);
    if (NT_SUCCESS(CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_DISABLE_5V, &r))) {
      SyncBatteryTelemetryLocked(c, &r);
    } else {
      c->Otg5vActive = 0u;
    }
  } else {
    c->Otg5vActive = 0u;
  }
  RtlZeroMemory(&c->LastMsc, sizeof(c->LastMsc));
  c->LastMscVidPid = 0u;
  c->LastMscMbrSig = 0u;
}

static VOID NTAPI EvtControlIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                            size_t OutputBufferLength,
                                            size_t InputBufferLength,
                                            ULONG IoControlCode) {
  PMTK_MUSB20_CTRL_CTX c = gActiveUsbCtrl;
  PVOID inBuf = NULL, outBuf = NULL;
  size_t inLen = 0, outLen = 0;
  NTSTATUS st = STATUS_SUCCESS;
  size_t info = 0;

  UNREFERENCED_PARAMETER(Queue);
  UNREFERENCED_PARAMETER(InputBufferLength);
  UNREFERENCED_PARAMETER(OutputBufferLength);

  if (!c) {
    WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
    return;
  }

  if (IoControlCode == IOCTL_MTK_MUSB20_GET_STATUS) {
    MTK_BAT_USB_OTG_RESP batResp;
    st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_MUSB20_STATUS), &outBuf, &outLen);
    if (NT_SUCCESS(st)) {
      if (NT_SUCCESS(CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_STATUS, &batResp))) {
        SyncBatteryTelemetryLocked(c, &batResp);
      }
      (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_QUERY, NULL);
      WdfWaitLockAcquire(c->HwLock, NULL);
      FillStatusStruct(c, (MTK_MUSB20_STATUS *)outBuf);
      WdfWaitLockRelease(c->HwLock);
      info = sizeof(MTK_MUSB20_STATUS);
    }
    WdfRequestCompleteWithInformation(Request, st, info);
    return;
  }

  if (IoControlCode == IOCTL_MTK_MUSB20_HOST_ENABLE) {
    uint32_t reqVbus = 1u;
    MTK_BAT_USB_OTG_RESP batResp;
    MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
    ULONG compCount = 0u, ci;
    if (NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_MUSB20_HOST_ENABLE_REQ), &inBuf, &inLen))) {
      reqVbus = ((const MTK_MUSB20_HOST_ENABLE_REQ *)inBuf)->RequestVbus5v;
    }

    WdfWaitLockAcquire(c->HwLock, NULL);
    if (!c->Running || !c->MusbVa || !c->TphyVa) {
      st = STATUS_DEVICE_NOT_READY;
    } else {
      c->ManualHostMode = 1u;
      c->TypecCooldownTicks = 0u;
      /* Best-effort AW35615 Source Rp 1.5A so passive USB-C hubs wake up under manual --host-on too */
      (void)MtkAw35615EnterSourceRp(&c->AwIo, &c->Aw, 1u);

      if (reqVbus) {
        (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_HIGH, NULL);
        st = CallBatteryOtgIoctl(c, MTK_BAT_OTG_OP_ENABLE_5V, &batResp);
        if (!NT_SUCCESS(st)) {
          (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_LOW, NULL);
          c->OtgDenyReason = MTK_BAT_OTG_DENY_QUARANTINED;
          c->LastNtStatus  = st;
        } else {
          SyncBatteryTelemetryLocked(c, &batResp);
          if (!batResp.StatusOk || batResp.DenyReason != MTK_BAT_OTG_ALLOW) {
            (void)CallBtUsbDrvbus(c, MTK_BT6631_DRVBUS_OP_LOW, NULL);
            st = STATUS_ACCESS_DENIED;
          } else {
            WinUsbDelayUs(c, 35000u); /* 35 ms VBUS boost settle */
          }
        }
      }
      if (NT_SUCCESS(st)) {
        if (MtkMusb20HostStart(&c->Ops, &c->Core) != 0) {
          c->NextUsbAddr = 1u;
          c->VbusErrRetryCount = 0u;
          c->SourceStableTicks = 0u;
          WinUsbDelayUs(c, 50000u); /* 50 ms settle for device pull-up detection */
          (void)MtkMusb20HostPollEvents(&c->Ops, &c->Core);
          WinUsbWrite32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM, MTK_MUSB20_L1_HOST_IRQ_MASK);
          if (c->PollTimer) WdfTimerStart(c->PollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_MUSB20_POLL_MS));
        } else {
          SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
          c->ManualHostMode = 0u;
          (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
          c->TypecCooldownTicks = 2u;
          st = STATUS_IO_DEVICE_ERROR;
        }
      } else {
        c->ManualHostMode = 0u;
        (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
        c->TypecCooldownTicks = 2u;
      }
    }
    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_MUSB20_STATUS), &outBuf, &outLen))) {
      FillStatusStruct(c, (MTK_MUSB20_STATUS *)outBuf);
      info = sizeof(MTK_MUSB20_STATUS);
    }
    WdfWaitLockRelease(c->HwLock);

    for (ci = 0u; ci < compCount; ++ci) WdfRequestComplete(comps[ci].Request, comps[ci].Status);
    if (NT_SUCCESS(st)) CompletePendingRootHubInterrupt(c);
    WdfRequestCompleteWithInformation(Request, st, info);
    return;
  }

  if (IoControlCode == IOCTL_MTK_MUSB20_HOST_DISABLE) {
    MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
    ULONG compCount = 0u, ci;
    WdfWaitLockAcquire(c->HwLock, NULL);
    c->ManualHostMode = 0u;
    SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
    if (c->Aw.detected) {
      (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
      c->TypecCooldownTicks = c->AutoOtgEnabled ? 2u : 0u;
    }
    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_MUSB20_STATUS), &outBuf, &outLen))) {
      FillStatusStruct(c, (MTK_MUSB20_STATUS *)outBuf);
      info = sizeof(MTK_MUSB20_STATUS);
    }
    WdfWaitLockRelease(c->HwLock);
    for (ci = 0u; ci < compCount; ++ci) WdfRequestComplete(comps[ci].Request, comps[ci].Status);
    CompletePendingRootHubInterrupt(c);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, info);
    return;
  }

  if (IoControlCode == IOCTL_MTK_MUSB20_SET_AUTO_OTG) {
    uint32_t enable = 1u;
    MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
    ULONG compCount = 0u, ci;
    if (NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_MUSB20_AUTO_OTG_REQ), &inBuf, &inLen))) {
      enable = ((const MTK_MUSB20_AUTO_OTG_REQ *)inBuf)->Enable ? 1u : 0u;
    }
    WdfWaitLockAcquire(c->HwLock, NULL);
    c->AutoOtgEnabled = enable;
    if (!enable && !c->ManualHostMode) {
      if (c->Core.host_active) {
        SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
      }
      if (c->Aw.detected) {
        (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
      }
      c->TypecCooldownTicks = 0u;
    } else if (enable && !c->ManualHostMode && !c->Core.host_active) {
      c->TypecCooldownTicks = 0u;
      if (c->TypecWorkItem) WdfWorkItemEnqueue(c->TypecWorkItem);
    }
    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_MUSB20_STATUS), &outBuf, &outLen))) {
      FillStatusStruct(c, (MTK_MUSB20_STATUS *)outBuf);
      info = sizeof(MTK_MUSB20_STATUS);
    }
    WdfWaitLockRelease(c->HwLock);
    for (ci = 0u; ci < compCount; ++ci) WdfRequestComplete(comps[ci].Request, comps[ci].Status);
    if (compCount > 0u) CompletePendingRootHubInterrupt(c);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, info);
    return;
  }

  if (IoControlCode == IOCTL_MTK_MUSB20_PROBE_MSC) {
    MTK_MUSB20_DEVICE_DESC dd;
    MTK_MUSB20_MSC_INFO msc;
    uint8_t lba0[512];
    MTK_MUSB20_XFER_STATUS xst;

    RtlZeroMemory(&dd, sizeof(dd));
    RtlZeroMemory(&msc, sizeof(msc));
    RtlZeroMemory(lba0, sizeof(lba0));

    WdfWaitLockAcquire(c->HwLock, NULL);
    if (!c->Running || !c->Core.host_active) {
      st = STATUS_INVALID_DEVICE_STATE;
    } else {
      xst = MtkMusb20MscEnumerateAndProbe(&c->Ops, &c->Core, &dd, &msc, lba0, sizeof(lba0));
      if (xst == MTK_MUSB20_OK) {
        c->LastMsc       = msc;
        c->LastMscVidPid = ((uint32_t)dd.idVendor << 16) | (uint32_t)dd.idProduct;
        c->LastMscMbrSig = (uint32_t)lba0[510] | ((uint32_t)lba0[511] << 8);
        st = STATUS_SUCCESS;
      } else {
        st = MapCoreStatusToNt(xst);
      }
    }
    if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_MUSB20_STATUS), &outBuf, &outLen))) {
      FillStatusStruct(c, (MTK_MUSB20_STATUS *)outBuf);
      info = sizeof(MTK_MUSB20_STATUS);
    }
    WdfWaitLockRelease(c->HwLock);
    WdfRequestCompleteWithInformation(Request, st, info);
    return;
  }

  if (IoControlCode == IOCTL_MTK_MUSB20_GET_DIAG) {
    st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_MUSB20_DIAG), &outBuf, &outLen);
    if (NT_SUCCESS(st)) {
      MTK_MUSB20_DIAG *dg = (MTK_MUSB20_DIAG *)outBuf;
      ULONG idx;
      RtlZeroMemory(dg, sizeof(*dg));
      WdfWaitLockAcquire(c->HwLock, NULL);
      if (c->Running && c->MusbVa) {
        dg->Frame1     = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_FRAME);
        WinUsbDelayUs(c, 5000u);
        dg->Frame2     = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_FRAME);
        dg->IntrTx     = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_INTRTX);
        dg->IntrRx     = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_INTRRX);
        dg->L1Ints     = WinUsbRead32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTS);
        dg->L1Intm     = WinUsbRead32(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_L1INTM);
        dg->TestMode74 = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_MTK_TESTMODE);
        dg->MusbPowerDevctl = (uint16_t)WinUsbRead8(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_POWER) |
                              ((uint16_t)WinUsbRead8(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_DEVCTL) << 8);
        if (c->TphyVa) {
          dg->TphyAcr0 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_USBPHYACR0);
          dg->TphyAcr1 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_USBPHYACR1);
          dg->TphyAcr5 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_USBPHYACR5);
          dg->TphyAcr6 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_USBPHYACR6);
          dg->TphyAcr4 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_U2PHYACR4);
          dg->TphyDtm0 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_U2PHYDTM0);
          dg->TphyDtm1 = WinUsbRead32(c, MTK_MUSB20_BANK_TPHY, MTK_MUSB20_TPHY_U2PHYDTM1);
        }

        for (idx = 0u; idx < MTK_MUSB20_MAX_INT_SLOTS; ++idx) {
          uint8_t hostEp = (uint8_t)(MTK_MUSB20_INT_SLOT_FIRST + idx);
          MTK_MUSB20_SLOT_DIAG *sd = &dg->Slots[idx];
          PMTK_MUSB20_EP_CTX ep = NULL;
          UCXENDPOINT ref = NULL;
          sd->HostEp = hostEp;

          WinUsbWrite8(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_INDEX, hostEp);
          sd->HwRxCsr   = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_RXCSR);
          sd->HwRxType  = WinUsbRead8(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_RXTYPE);
          sd->HwRxInt   = WinUsbRead8(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_RXINTERVAL);
          sd->HwRxMaxp  = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_RXMAXP);
          sd->HwRxCount = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_RXCOUNT);
          sd->HwRxFunc  = WinUsbRead16(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_RXFUNCADDR(hostEp));

          WdfSpinLockAcquire(c->StateLock);
          ep = c->IntSlots[idx];
          if (ep && ep->UcxEndpoint) {
            ref = ep->UcxEndpoint;
            WdfObjectReference(ref);
            sd->InUse    = 1u;
            sd->DevAddr  = ep->Dev ? ep->Dev->UsbAddress : 0u;
            sd->EpAddr   = ep->EndpointAddress;
            sd->Interval = ep->Interval;
            sd->Toggle   = ep->DataToggle;
            sd->Purging  = ep->Purging;
            sd->MaxPkt   = ep->MaxPacketSize;
          }
          sd->Armed      = c->IntSlotArmed[idx];
          sd->Pkts       = c->SlotPkts[idx];
          sd->Errs       = c->SlotErrs[idx];
          sd->LastPktLen = c->SlotLastLen[idx];
          RtlCopyMemory(sd->LastPkt, c->SlotLastPkt[idx], 8u);
          WdfSpinLockRelease(c->StateLock);

          if (ref) {
            if (ep->PendingIntQueue) {
              ULONG q = 0u;
              (void)WdfIoQueueGetState(ep->PendingIntQueue, &q, NULL);
              sd->QReqs = q;
            }
            WdfObjectDereference(ref);
          }
        }
        WinUsbWrite8(c, MTK_MUSB20_BANK_MUSB, MTK_MUSB20_INDEX, 0u);
      }
      WdfSpinLockAcquire(c->StateLock);
      dg->TraceCount = c->TraceCount;
      RtlCopyMemory(dg->Trace, c->Trace, sizeof(dg->Trace));
      dg->EvtCount   = c->Core.evt_count;
      RtlCopyMemory(dg->Evts, c->Core.evt_ring, sizeof(dg->Evts));
      WdfSpinLockRelease(c->StateLock);
      WdfWaitLockRelease(c->HwLock);
      info = sizeof(MTK_MUSB20_DIAG);
    }
    WdfRequestCompleteWithInformation(Request, st, info);
    return;
  }

  WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
}

static NTSTATUS CreateControlDevice(WDFDRIVER Driver) {
  PWDFDEVICE_INIT init;
  WDF_IO_QUEUE_CONFIG qcfg;
  WDFDEVICE ctrl = NULL;
  UNICODE_STRING ntName, dosName;
  NTSTATUS st;

  if (gControlDevice) return STATUS_SUCCESS;

  init = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
  if (!init) return STATUS_INSUFFICIENT_RESOURCES;

  WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
  RtlInitUnicodeString(&ntName, MTK_MUSB20_NT_DEVICE_NAME);
  st = WdfDeviceInitAssignName(init, &ntName);
  if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }

  st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &ctrl);
  if (!NT_SUCCESS(st)) return st;

  RtlInitUnicodeString(&dosName, MTK_MUSB20_DOS_DEVICE_NAME);
  st = WdfDeviceCreateSymbolicLink(ctrl, &dosName);
  if (!NT_SUCCESS(st)) { WdfObjectDelete(ctrl); return st; }

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchSequential);
  qcfg.EvtIoDeviceControl = EvtControlIoDeviceControl;
  st = WdfIoQueueCreate(ctrl, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
  if (!NT_SUCCESS(st)) { WdfObjectDelete(ctrl); return st; }

  WdfControlFinishInitializing(ctrl);
  gControlDevice = ctrl;
  return STATUS_SUCCESS;
}

/* ==================== PnP & Power Lifecycle ==================== */

static NTSTATUS NTAPI EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw,
                                               WDFCMRESLIST ResourcesTranslated) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(Device);
  ULONG count, i;
  UNREFERENCED_PARAMETER(ResourcesRaw);

  c->DiagStage = 10u;
  count = WdfCmResourceListGetCount(ResourcesTranslated);
  for (i = 0u; i < count; ++i) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
    if (!desc) continue;
    if (desc->Type == CmResourceTypeMemory) {
      ULONGLONG pa = (ULONGLONG)desc->u.Memory.Start.QuadPart;
      ULONG len    = desc->u.Memory.Length;
      if (pa == MTK_MUSB20_MUSB_PHYS_BASE && len >= MTK_MUSB20_MMIO_MIN_LEN && !c->MusbVa) {
        c->MusbVa = (volatile UCHAR *)MmMapIoSpaceEx(desc->u.Memory.Start, len,
                                                     PAGE_READWRITE | PAGE_NOCACHE);
        if (c->MusbVa) { c->MusbLen = len; c->MappedMmioCount++; }
      } else if (pa == MTK_MUSB20_TPHY_PHYS_BASE && len >= MTK_MUSB20_MMIO_MIN_LEN && !c->TphyVa) {
        c->TphyVa = (volatile UCHAR *)MmMapIoSpaceEx(desc->u.Memory.Start, len,
                                                     PAGE_READWRITE | PAGE_NOCACHE);
        if (c->TphyVa) { c->TphyLen = len; c->MappedMmioCount++; }
      }
    } else if (desc->Type == CmResourceTypeInterrupt) {
      c->ConnectedIrqCount++;
    }
  }

  if (!c->MusbVa || !c->TphyVa) {
    c->LastNtStatus = STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }

  /* Passive read-only hardware probe ONLY (zero MUSB/T-PHY/VBUS writes on boot!) */
  (void)MtkMusb20HostProbeReadOnly(&c->Ops, &c->LastProbe);
  c->Running   = 1u;
  c->DiagStage = 20u;
  c->LastNtStatus = STATUS_SUCCESS;
  gActiveUsbCtrl = c;
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceSelfManagedIoInit(WDFDEVICE Device) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(Device);
  if (c && !c->IdleStopped) {
    /* Hold an S0 power reference so UCX/USBHUB3 S0-Idle never transitions this
     * controller to D2/D3 and stops TypecTimer (ACPI\SANI000A has no _PRW wake
     * GPE wired to AW35615 CC attach). System S5 shutdown/restart still cleanly
     * runs EvtDeviceD0Exit -> SafeHostDisableLocked. */
    NTSTATUS st = WdfDeviceStopIdle(Device, FALSE);
    if (NT_SUCCESS(st)) {
      c->IdleStopped = 1u;
    }
  }
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtDeviceSelfManagedIoCleanup(WDFDEVICE Device) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(Device);
  if (c && c->IdleStopped) {
    c->IdleStopped = 0u;
    WdfDeviceResumeIdle(Device);
  }
}

static NTSTATUS NTAPI EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(Device);
  UNREFERENCED_PARAMETER(PreviousState);
  c->Running = 1u;
  InterlockedExchange(&c->DisplayOff, 0);
  if (!c->ConsoleCallback) {
    (VOID)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
                                         &gUsbConsoleDisplayGuid, OnUsbPowerSetting, c, &c->ConsoleCallback);
  }
  if (c->TypecWorkItem) {
    WdfWorkItemEnqueue(c->TypecWorkItem);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(Device);
  MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
  ULONG compCount = 0u, ci;
  BOOLEAN isShutdown = (TargetState == WdfPowerDeviceD3Final) ? TRUE : FALSE;

  /* Signal Running=0 and stop timers non-blocking BEFORE waiting for HwLock so any
   * in-flight EvtTypecWorkItem exits immediately after its bounded IOCTL completes. */
  InterlockedExchange((volatile LONG *)&c->Running, 0);
  if (c->ConsoleCallback) {
    (VOID)PoUnregisterPowerSettingCallback(c->ConsoleCallback);
    c->ConsoleCallback = NULL;
  }
  if (c->TypecTimer)     WdfTimerStop(c->TypecTimer, FALSE);
  if (c->TypecIdleTimer) WdfTimerStop(c->TypecIdleTimer, FALSE);
  if (c->PollTimer)      WdfTimerStop(c->PollTimer, FALSE);

  WdfWaitLockAcquire(c->HwLock, NULL);
  c->Running = 0u;
  SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
  c->ManualHostMode = 0u;
  if (c->Aw.detected && (!isShutdown || c->Aw.role != MTK_AW35615_ROLE_SINK)) {
    (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
  }
  WdfWaitLockRelease(c->HwLock);

  if (c->TypecTimer)     WdfTimerStop(c->TypecTimer, TRUE);
  if (c->TypecIdleTimer) WdfTimerStop(c->TypecIdleTimer, TRUE);
  if (c->PollTimer)      WdfTimerStop(c->PollTimer, TRUE);

  for (ci = 0u; ci < compCount; ++ci) WdfRequestComplete(comps[ci].Request, comps[ci].Status);
  /* Complete any pending USBHUB3 RootHub interrupt IRP so PnP remove/restart never hangs */
  if (c->RootHubIntQueue) {
    WDFREQUEST rhReq = NULL;
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->RootHubIntQueue, &rhReq)) && rhReq) {
      WdfRequestComplete(rhReq, STATUS_CANCELLED);
    }
  }
  if (c->TypecWorkItem) WdfWorkItemFlush(c->TypecWorkItem);
  if (c->PollWorkItem)  WdfWorkItemFlush(c->PollWorkItem);
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx(Device);
  MTK_MUSB20_PENDING_COMP comps[MTK_MUSB20_MAX_INT_SLOTS * 2u];
  ULONG compCount = 0u, ci;
  UNREFERENCED_PARAMETER(ResourcesTranslated);

  InterlockedExchange((volatile LONG *)&c->Running, 0);
  if (c->TypecTimer)     WdfTimerStop(c->TypecTimer, FALSE);
  if (c->TypecIdleTimer) WdfTimerStop(c->TypecIdleTimer, FALSE);
  if (c->PollTimer)      WdfTimerStop(c->PollTimer, FALSE);

  WdfWaitLockAcquire(c->HwLock, NULL);
  c->Running = 0u;
  SafeHostDisableLocked(c, comps, &compCount, MTK_MUSB20_MAX_INT_SLOTS * 2u);
  c->ManualHostMode = 0u;
  if (c->Aw.detected && c->Aw.role != MTK_AW35615_ROLE_SINK) {
    (void)MtkAw35615EnterSinkRd(&c->AwIo, &c->Aw);
  }
  WdfWaitLockRelease(c->HwLock);

  if (c->TypecTimer)     WdfTimerStop(c->TypecTimer, TRUE);
  if (c->TypecIdleTimer) WdfTimerStop(c->TypecIdleTimer, TRUE);
  if (c->PollTimer)      WdfTimerStop(c->PollTimer, TRUE);

  for (ci = 0u; ci < compCount; ++ci) WdfRequestComplete(comps[ci].Request, comps[ci].Status);
  if (c->TypecWorkItem) WdfWorkItemFlush(c->TypecWorkItem);
  if (c->PollWorkItem)  WdfWorkItemFlush(c->PollWorkItem);

  if (gActiveUsbCtrl == c) gActiveUsbCtrl = NULL;
  if (c->MusbVa) { MmUnmapIoSpace((PVOID)c->MusbVa, c->MusbLen); c->MusbVa = NULL; c->MusbLen = 0u; }
  if (c->TphyVa) { MmUnmapIoSpace((PVOID)c->TphyVa, c->TphyLen); c->TphyVa = NULL; c->TphyLen = 0u; }
  c->MappedMmioCount = 0u;
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtPnpDeviceCleanup(WDFOBJECT Object) {
  PMTK_MUSB20_CTRL_CTX c = GetUsbCtrlCtx((WDFDEVICE)Object);
  if (gActiveUsbCtrl == c) gActiveUsbCtrl = NULL;
  if (InterlockedDecrement(&gPnpDeviceCount) <= 0 && gControlDevice) {
    WDFDEVICE ctrl = gControlDevice;
    gControlDevice = NULL;
    WdfObjectDelete(ctrl);
  }
}

/* ==================== DriverEntry & EvtDriverDeviceAdd ==================== */

static NTSTATUS NTAPI EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDF_INTERRUPT_CONFIG icfg;
  WDF_TIMER_CONFIG tcfg;
  WDF_IO_QUEUE_CONFIG qcfg;
  UCX_CONTROLLER_CONFIG ucxCfg;
  UCX_ROOTHUB_CONFIG rhCfg;
  WDFDEVICE device = NULL;
  UCXCONTROLLER ucxCtrl = NULL;
  UCXROOTHUB ucxRh = NULL;
  PMTK_MUSB20_CTRL_CTX c;
  PMTK_MUSB20_RH_CTX rhCtx;
  NTSTATUS st;

  st = UcxInitializeDeviceInit(DeviceInit);
  if (!NT_SUCCESS(st)) return st;

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDevicePrepareHardware      = EvtDevicePrepareHardware;
  pnp.EvtDeviceReleaseHardware      = EvtDeviceReleaseHardware;
  pnp.EvtDeviceD0Entry              = EvtDeviceD0Entry;
  pnp.EvtDeviceD0Exit               = EvtDeviceD0Exit;
  pnp.EvtDeviceSelfManagedIoInit    = EvtDeviceSelfManagedIoInit;
  pnp.EvtDeviceSelfManagedIoCleanup = EvtDeviceSelfManagedIoCleanup;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_CTRL_CTX);
  attrs.EvtCleanupCallback = EvtPnpDeviceCleanup;
  st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(st)) return st;
  InterlockedIncrement(&gPnpDeviceCount);

  c = GetUsbCtrlCtx(device);
  RtlZeroMemory(c, sizeof(*c));
  c->Device         = device;
  c->NextUsbAddr    = 1u;
  c->AutoOtgEnabled = 1u; /* Autonomous AW35615 DRP plug-and-play OTG ON by default */
  MtkMusb20HostStateInit(&c->Core);
  MtkAw35615StateInit(&c->Aw);

  c->Ops.ctx      = c;
  c->Ops.read8    = WinUsbRead8;
  c->Ops.read16   = WinUsbRead16;
  c->Ops.read32   = WinUsbRead32;
  c->Ops.write8   = WinUsbWrite8;
  c->Ops.write16  = WinUsbWrite16;
  c->Ops.write32  = WinUsbWrite32;
  c->Ops.delay_us = WinUsbDelayUs;

  c->AwIo.ctx       = c;
  c->AwIo.read_reg  = Aw35615ProxyReadReg;
  c->AwIo.write_reg = Aw35615ProxyWriteReg;
  c->AwIo.delay_us  = WinUsbDelayUs;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfWaitLockCreate(&attrs, &c->HwLock);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfSpinLockCreate(&attrs, &c->StateLock);
  if (!NT_SUCCESS(st)) return st;

  WDF_INTERRUPT_CONFIG_INIT(&icfg, EvtUsbIsr, EvtUsbDpc);
  st = WdfInterruptCreate(device, &icfg, WDF_NO_OBJECT_ATTRIBUTES, &c->Interrupt);
  if (!NT_SUCCESS(st)) return st;

  WDF_TIMER_CONFIG_INIT_PERIODIC(&tcfg, EvtUsbPollTimer, MTK_MUSB20_POLL_MS);
  tcfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject   = device;
  attrs.ExecutionLevel = WdfExecutionLevelDispatch;
  st = WdfTimerCreate(&tcfg, &attrs, &c->PollTimer);
  if (!NT_SUCCESS(st)) return st;

  {
    WDF_WORKITEM_CONFIG wcfg;
    WDF_WORKITEM_CONFIG_INIT(&wcfg, EvtPollWorkItem);
    wcfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    st = WdfWorkItemCreate(&wcfg, &attrs, &c->PollWorkItem);
    if (!NT_SUCCESS(st)) return st;
  }

  WDF_TIMER_CONFIG_INIT(&tcfg, EvtTypecTimer);
  tcfg.AutomaticSerialization = FALSE;
  tcfg.TolerableDelay = 30;
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject   = device;
  attrs.ExecutionLevel = WdfExecutionLevelDispatch;
  st = WdfTimerCreate(&tcfg, &attrs, &c->TypecTimer);
  if (!NT_SUCCESS(st)) return st;

  WDF_TIMER_CONFIG_INIT(&tcfg, EvtTypecTimer);
  tcfg.AutomaticSerialization = FALSE;
  tcfg.TolerableDelay = 250;
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject   = device;
  attrs.ExecutionLevel = WdfExecutionLevelDispatch;
  st = WdfTimerCreate(&tcfg, &attrs, &c->TypecIdleTimer);
  if (!NT_SUCCESS(st)) return st;

  {
    WDF_WORKITEM_CONFIG wcfg;
    WDF_WORKITEM_CONFIG_INIT(&wcfg, EvtTypecWorkItem);
    wcfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    st = WdfWorkItemCreate(&wcfg, &attrs, &c->TypecWorkItem);
    if (!NT_SUCCESS(st)) return st;
  }

  WDF_IO_QUEUE_CONFIG_INIT(&qcfg, WdfIoQueueDispatchManual);
  st = WdfIoQueueCreate(device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &c->RootHubIntQueue);
  if (!NT_SUCCESS(st)) return st;

  UCX_CONTROLLER_CONFIG_INIT(&ucxCfg, "MediaTek MT6789 MUSB20 OTG Host");
  UCX_CONTROLLER_CONFIG_SET_ACPI_INFO(&ucxCfg, "SANI", "000A", "0001");
  ucxCfg.EvtControllerQueryUsbCapability    = EvtControllerQueryUsbCapability;
  ucxCfg.EvtControllerGetCurrentFrameNumber = EvtControllerGetCurrentFrameNumber;
  ucxCfg.EvtControllerUsbDeviceAdd          = EvtControllerUsbDeviceAdd;
  ucxCfg.EvtControllerReset                 = EvtControllerReset;

  /* Attach lightweight pointer context (MTK_MUSB20_RH_CTX) to UCXCONTROLLER so
   * CtrlFromUcx(UcxController) resolves cleanly to the WDFDEVICE's MTK_MUSB20_CTRL_CTX. */
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_RH_CTX);
  st = UcxControllerCreate(device, &ucxCfg, &attrs, &ucxCtrl);
  if (!NT_SUCCESS(st)) {
    c->DiagStage = 5u;
    c->LastNtStatus = st;
    return st;
  }
  GetUsbRhCtx(ucxCtrl)->Ctrl = c;
  c->UcxController = ucxCtrl;

  UCX_ROOTHUB_CONFIG_INIT(&rhCfg,
                          EvtRootHubClearHubFeature,
                          EvtRootHubClearPortFeature,
                          EvtRootHubGetHubStatus,
                          EvtRootHubGetPortStatus,
                          EvtRootHubSetHubFeature,
                          EvtRootHubSetPortFeature,
                          EvtRootHubGetPortErrorCount,
                          EvtRootHubInterruptTx,
                          EvtRootHubGetInfo,
                          EvtRootHubGet20PortInfo,
                          EvtRootHubGet30PortInfo);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_MUSB20_RH_CTX);
  st = UcxRootHubCreate(ucxCtrl, &rhCfg, &attrs, &ucxRh);
  if (!NT_SUCCESS(st)) {
    c->DiagStage = 6u;
    c->LastNtStatus = st;
    return st;
  }
  rhCtx = GetUsbRhCtx(ucxRh);
  rhCtx->Ctrl    = c;
  c->UcxRootHub  = ucxRh;
  c->UcxReady    = 1u;
  c->DiagStage   = 8u;

  (void)CreateControlDevice(Driver);
  return STATUS_SUCCESS;
}

static VOID NTAPI EvtDriverUnload(WDFDRIVER Driver) {
  UNREFERENCED_PARAMETER(Driver);
  if (gControlDevice) {
    WDFDEVICE ctrl = gControlDevice;
    gControlDevice = NULL;
    WdfObjectDelete(ctrl);
  }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG cfg;
  WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
  cfg.EvtDriverUnload = EvtDriverUnload;
  cfg.DriverPoolTag   = MTK_MUSB20_POOL_TAG;
  return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
