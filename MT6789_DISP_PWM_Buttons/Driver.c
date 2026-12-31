/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * MtkDispPwm.sys — Windows 11 ARM64 KMDF 1.33 Display Power, Backlight &
 * Physical Buttons Driver with Bidirectional Mali-G57 WDDM Kernel Protocol
 * for MediaTek MT6789 - ACPI\SANI000B (\_SB.DPW0).
 *
 * Hardware ownership:
 *   - MMIO 0x1100E000 / 0x1000: MT6789 DISP_PWM0 (backlight OFF/ON/DIM/brightness)
 *   - MMIO 0x10010000 / 0x1000: MT6789 SoC Keypad (KP_MEM1 +0x04 bit 0 = Vol Up)
 *   - PMIC TOPSTATUS (0x0028): strictly read-only via Mtk6366Sc89890hBat.sys PWRAP proxy
 *     (bit 1 = Power, bit 3 = Vol Down). Zero PMIC/reset/charger writes.
 *
 * Mali GPU interoperability:
 *   - Device Interface: GUID_DEVINTERFACE_MTK_DISPLAY_POWER
 *   - Query Interface : GUID_MTK_DISPLAY_POWER_INTERFACE (MTK_DISPLAY_POWER_INTERFACE_V1)
 *   - Buffered IOCTLs : \DosDevices\MtkDispPwm (\\.\MtkDisplayPower)
 *   - Windows Console : PoRegisterPowerSettingCallback(GUID_CONSOLE_DISPLAY_STATE)
 *   - VHF HID Buttons : System Power Down (0x81) / Wake Up (0x83) / Vol+ (0xE9) / Vol- (0xEA)
 */
#include <ntddk.h>
#include <aux_klib.h>
/* Keep KMDF's const context metadata out of clang's writable .data section. */
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkwdf"
#include <wdf.h>
#include <wdmsec.h>

#include "MtkDisplayPowerProtocol.h"
#include "DispPwmCore.h"
#include "DispButtonHid.h"
#include "DispButtonVhf.h"
#include "PmicKeyClient.h"
#include "PhysicalKeyHid.h"

#define MTK_DISP_PWM_BASE     0x1100E000ULL
#define MTK_DISP_KEYPAD_BASE       0x10010000ULL
#define MTK_DISP_MMIO_LENGTH       0x1000U
#define MTK_DISP_KP_MEM1_OFFSET    0x0004U

#define MTK_DISP_BUTTON_POLL_MS          10U   /* Active key press/release debounce */
#define MTK_DISP_BUTTON_POLL_IDLE_ON_MS  35U   /* Idle when display ON (coalesced) */
#define MTK_DISP_BUTTON_POLL_IDLE_OFF_MS 120U  /* Idle when display OFF / S0ix (coalesced) */

static const GUID gMtkDispDevInterfaceGuid = MTK_DISP_DEVINTERFACE_GUID_INIT;
static const GUID gMtkDispQueryInterfaceGuid = MTK_DISP_QUERY_INTERFACE_GUID_INIT;
static const GUID gMtkDispScanoutInterfaceGuid = MTK_DISP_SCANOUT_INTERFACE_GUID_INIT;
static const GUID gConsoleDisplayStateGuid = {
  0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};

typedef struct _MTK_DISP_CONTEXT {
  WDFDEVICE            Device;
  WDFWAITLOCK          StateLock;
  WDFWAITLOCK          GpuLock;
  WDFWAITLOCK          PollLock;
  WDFTIMER             PollTimer;
  WDFTIMER             PollIdleTimer;
  WDFTIMER             RampTimer;
  WDFWORKITEM          ConsoleWorkItem;
  WDFWORKITEM          PowerBtnWorkItem;

  /* Mapped hardware registers */
  PUCHAR               PwmVa;
  PUCHAR               KeypadVa;
#ifdef MTK_DISP_VM_TEST
  /* Simulated MT6789 DISP_PWM0 registers (exact MT6789 boot baseline) & KP_MEM1 */
  uint32_t             VmPwmEn;
  uint32_t             VmPwmCommit;
  uint32_t             VmPwmCon0;
  uint32_t             VmPwmCon1;
  uint16_t             VmKpMem1;
#endif

  /* DISP_PWM0 controller core, smooth easing ramp & policy */
  MTK_DISP_PWM_CORE    Pwm;
  MTK_DISP_PWM_RAMP    Ramp;
  BOOLEAN              RampTimerArmed;
  MTK_DISP_SCANOUT_STATE ScanoutState;
  uint32_t             RequestedPowerState;
  uint32_t             FollowConsoleDisplayState;
  uint32_t             PowerButtonLocalToggleFallback;
  uint32_t             UseWakeUsageWhenOff;
  uint32_t             DimPercent;
  uint32_t             MinDutyRaw;
  uint32_t             LastCallerTag;
  NTSTATUS             LastTransitionStatus;

  /* Windows console display state callback */
  PVOID                ConsoleCallbackHandle;
  volatile LONG        PendingConsoleState;
  uint32_t             ConsoleDisplayState;
  uint32_t             ConsoleEventCount;

  /* Bidirectional Mali GPU client & rundown synchronization */
  BOOLEAN              GpuClientConnected;
  BOOLEAN              GpuUnregistering;
  uint64_t             GpuNextCookie;
  uint64_t             GpuClientCookie;
  MTK_DISP_GPU_CALLBACKS GpuCallbacks;
  ULONG                GpuActiveCallbacks;
  KEVENT               GpuDrainEvent;
  uint32_t             GpuPreCallbackCount;
  uint32_t             GpuPostCallbackCount;
  uint32_t             GpuPowerBtnNotifyCount;
  uint32_t             GpuConsoleNotifyCount;

  /* Physical buttons & VHF HID */
  MTK_DISP_VHF         Vhf;
  MT6366_PMIC_KEY_CLIENT  PmicClient;
  MTK_DISP_HID_BUTTONS      Keys;
  BOOLEAN              Running;
  uint32_t             PmicPollOkCount;
  uint32_t             PmicPollErrCount;
  uint32_t             KeypadPollCount;
  uint16_t             LastPmicTopStatus;
  uint16_t             LastKeypadMem1;
  uint32_t             PowerReleaseCount;
  uint32_t             VolUpPressCount;
  uint32_t             VolDownPressCount;
  uint32_t             HidReportErrorCount;
} MTK_DISP_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTK_DISP_CONTEXT, MtkDispContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD MtkDispDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE MtkDispPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE MtkDispReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY MtkDispD0Entry;
EVT_WDF_DEVICE_D0_EXIT MtkDispD0Exit;
EVT_WDF_TIMER MtkDispButtonPoll;
EVT_WDF_TIMER MtkDispRampTick;
EVT_WDF_WORKITEM MtkDispConsoleWorkItem;
EVT_WDF_WORKITEM MtkDispPowerBtnWorkItem;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL MtkDispIoDeviceControl;

/* Force a PE base relocation entry for ARM64 kernel image integrity */
static PVOID volatile gMtkDispRelocAnchor = (PVOID)DriverEntry;

/* ==================== Board Identity Gate ==================== */

static BOOLEAN VerifyMT6789Board(VOID) {
#ifdef MTK_DISP_VM_TEST
  return TRUE;
#else
  UCHAR buf[512];
  UCHAR sum = 0;
  ULONG len = 0, i;
  if (!NT_SUCCESS(AuxKlibInitialize())) return FALSE;
  if (!NT_SUCCESS(AuxKlibGetSystemFirmwareTable(0x41435049U, 0x50434146U, buf, sizeof(buf), &len))) {
    return FALSE;
  }
  if (len < 36UL || len > sizeof(buf)) return FALSE;
  if (buf[0] != 'F' || buf[1] != 'A' || buf[2] != 'C' || buf[3] != 'P') return FALSE;
  for (i = 0; i < len; ++i) sum = (UCHAR)(sum + buf[i]);
  if (sum != 0U) return FALSE;
  /* Accept EDK2 MT6789 ACPI firmware; refuse foreign QEMU/Bochs tables. */
  if (RtlCompareMemory(buf + 10, "EDK2  ", 6) != 6) return FALSE;
  if (RtlCompareMemory(buf + 16, "BOCHS ", 6) == 6 ||
      RtlCompareMemory(buf + 16, "BXPC  ", 6) == 6) return FALSE;
  return TRUE;
#endif
}

/* ==================== Hardware MMIO Callbacks for DispPwmCore ==================== */

static uint32_t PwmMmioRead32(void *Ctx, uint32_t Offset) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Ctx;
#ifdef MTK_DISP_VM_TEST
  if (!c) return 0xFFFFFFFFU;
  switch (Offset) {
    case MTK_DISP_PWM_EN_OFF:     return c->VmPwmEn;
    case MTK_DISP_PWM_COMMIT_OFF: return c->VmPwmCommit;
    case MTK_DISP_PWM_CON_0_OFF:  return c->VmPwmCon0;
    case MTK_DISP_PWM_CON_1_OFF:  return c->VmPwmCon1;
    default:                      return 0U;
  }
#else
  if (!c || !c->PwmVa || Offset >= MTK_DISP_MMIO_LENGTH || (Offset & 3U) != 0U) {
    return 0xFFFFFFFFU;
  }
  return READ_REGISTER_ULONG((volatile ULONG *)(c->PwmVa + Offset));
#endif
}

static void PwmMmioWrite32(void *Ctx, uint32_t Offset, uint32_t Value) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Ctx;
#ifdef MTK_DISP_VM_TEST
  if (!c) return;
  switch (Offset) {
    case MTK_DISP_PWM_EN_OFF:     c->VmPwmEn = Value; break;
    case MTK_DISP_PWM_COMMIT_OFF: c->VmPwmCommit = Value; break;
    case MTK_DISP_PWM_CON_0_OFF:  c->VmPwmCon0 = Value; break;
    case MTK_DISP_PWM_CON_1_OFF:  c->VmPwmCon1 = Value; break;
    default:                      break;
  }
#else
  if (!c || !c->PwmVa || Offset >= MTK_DISP_MMIO_LENGTH || (Offset & 3U) != 0U) {
    return;
  }
  WRITE_REGISTER_ULONG((volatile ULONG *)(c->PwmVa + Offset), Value);
#endif
}

static void PwmDelayUs(void *Ctx, uint32_t Us) {
  UNREFERENCED_PARAMETER(Ctx);
  if (Us == 0U) return;
  if (Us >= 1000U && KeGetCurrentIrql() == PASSIVE_LEVEL) {
    LARGE_INTEGER dt;
    dt.QuadPart = -((LONGLONG)Us * 10LL);
    KeDelayExecutionThread(KernelMode, FALSE, &dt);
  } else {
    KeStallExecutionProcessor(Us);
  }
}

/* ==================== Safe Mali GPU Callback Rundown Helpers ==================== */

static BOOLEAN AcquireGpuCallbacks(MTK_DISP_CONTEXT *c, MTK_DISP_GPU_CALLBACKS *OutCb) {
  BOOLEAN acquired = FALSE;
  WdfWaitLockAcquire(c->GpuLock, NULL);
  if (c->GpuClientConnected && !c->GpuUnregistering) {
    *OutCb = c->GpuCallbacks;
    c->GpuActiveCallbacks++;
    acquired = TRUE;
  }
  WdfWaitLockRelease(c->GpuLock);
  return acquired;
}

static VOID ReleaseGpuCallbacks(MTK_DISP_CONTEXT *c) {
  WdfWaitLockAcquire(c->GpuLock, NULL);
  if (c->GpuActiveCallbacks > 0UL) {
    c->GpuActiveCallbacks--;
  }
  if (c->GpuActiveCallbacks == 0UL && c->GpuUnregistering) {
    KeSetEvent(&c->GpuDrainEvent, IO_NO_INCREMENT, FALSE);
  }
  WdfWaitLockRelease(c->GpuLock);
}

static VOID UnregisterAllGpuClients(MTK_DISP_CONTEXT *c) {
  BOOLEAN needWait = FALSE;
  WdfWaitLockAcquire(c->GpuLock, NULL);
  c->GpuClientConnected = FALSE;
  c->GpuClientCookie = 0ULL;
  c->GpuUnregistering = TRUE;
  if (c->GpuActiveCallbacks > 0UL) {
    KeClearEvent(&c->GpuDrainEvent);
    needWait = TRUE;
  }
  WdfWaitLockRelease(c->GpuLock);

  if (needWait) {
    KeWaitForSingleObject(&c->GpuDrainEvent, Executive, KernelMode, FALSE, NULL);
  }

  WdfWaitLockAcquire(c->GpuLock, NULL);
  RtlZeroMemory(&c->GpuCallbacks, sizeof(c->GpuCallbacks));
  c->GpuUnregistering = FALSE;
  WdfWaitLockRelease(c->GpuLock);
}

/* ==================== Core Display Power & Brightness Transitions ==================== */

static VOID FillStateSnapshotLocked(MTK_DISP_CONTEXT *c, MTK_DISP_PWR_STATE *Out) {
  RtlZeroMemory(Out, sizeof(*Out));
  Out->Version = MTK_DISP_PWR_PROTOCOL_VERSION;
  Out->Size = sizeof(MTK_DISP_PWR_STATE);

  Out->PowerState = c->Pwm.PowerState;
  Out->BrightnessPermille = c->Pwm.BrightnessPermille;
  Out->EffectiveDutyRaw = c->Pwm.EffectiveDutyRaw;
  Out->PeriodRaw = c->Pwm.PeriodRaw;
  Out->ClkDivRaw = c->Pwm.ClkDivRaw;

  Out->BootEn = c->Pwm.BootEn;
  Out->BootCon0 = c->Pwm.BootCon0;
  Out->BootCon1 = c->Pwm.BootCon1;
  Out->LastEn = c->Pwm.LastEn;
  Out->LastCon0 = c->Pwm.LastCon0;
  Out->LastCon1 = c->Pwm.LastCon1;

  Out->PwmInitialized = c->Pwm.Initialized;
  Out->PwmFault = c->Pwm.Faulted;
  Out->PwmTransitions = c->Pwm.Transitions;
  Out->LastCallerTag = c->LastCallerTag;
  Out->LastTransitionStatus = (int32_t)c->LastTransitionStatus;

  Out->ConsoleCallbackRegistered = (c->ConsoleCallbackHandle != NULL) ? 1U : 0U;
  Out->ConsoleDisplayState = c->ConsoleDisplayState;
  Out->ConsoleEventCount = c->ConsoleEventCount;
  Out->FollowConsoleDisplayState = c->FollowConsoleDisplayState;
  Out->PowerButtonLocalToggleFallback = c->PowerButtonLocalToggleFallback;
  Out->DimPercent = c->DimPercent;
  Out->MinDutyRaw = c->MinDutyRaw;

  Out->GpuClientConnected = c->GpuClientConnected ? 1U : 0U;
  Out->GpuClientFlags = c->GpuClientConnected ? c->GpuCallbacks.Flags : 0U;
  Out->GpuPreCallbackCount = c->GpuPreCallbackCount;
  Out->GpuPostCallbackCount = c->GpuPostCallbackCount;
  Out->GpuPowerBtnNotifyCount = c->GpuPowerBtnNotifyCount;
  Out->GpuConsoleNotifyCount = c->GpuConsoleNotifyCount;

  Out->VhfStarted = c->Vhf.Started ? 1U : 0U;
  Out->PmicBridgeConnected = c->PmicClient.Connected ? 1U : 0U;
  Out->PmicPollOkCount = c->PmicPollOkCount;
  Out->PmicPollErrCount = c->PmicPollErrCount;
  Out->KeypadPollCount = c->KeypadPollCount;
  Out->LastPmicTopStatus = c->LastPmicTopStatus;
  Out->LastKeypadMem1 = c->LastKeypadMem1;
  Out->PowerHeld = (uint8_t)(c->Keys.key[0].stable && c->Keys.key[0].armed);
  Out->VolUpHeld = (uint8_t)(c->Keys.key[1].stable && c->Keys.key[1].armed);
  Out->VolDownHeld = (uint8_t)(c->Keys.key[2].stable && c->Keys.key[2].armed);
  Out->PowerReleaseCount = c->PowerReleaseCount;
  Out->VolUpPressCount = c->VolUpPressCount;
  Out->VolDownPressCount = c->VolDownPressCount;
  Out->HidReportErrorCount = c->HidReportErrorCount;
}

static NTSTATUS PwmResultToNtStatus(int Res) {
  switch (Res) {
    case MTK_DISP_PWM_RES_OK:             return STATUS_SUCCESS;
    case MTK_DISP_PWM_RES_INVALID_ARG:    return STATUS_INVALID_PARAMETER;
    case MTK_DISP_PWM_RES_BAD_BASELINE:   return STATUS_DEVICE_CONFIGURATION_ERROR;
    case MTK_DISP_PWM_RES_READBACK_ERROR: return STATUS_IO_DEVICE_ERROR;
    case MTK_DISP_PWM_RES_FAULTED:        return STATUS_DEVICE_NOT_READY;
    default:                         return STATUS_UNSUCCESSFUL;
  }
}

static int ApplyOrStartRampLocked(MTK_DISP_CONTEXT *c,
                                  uint32_t TargetPowerState,
                                  uint32_t BrightnessPermille,
                                  uint32_t Flags,
                                  BOOLEAN ForceImmediate) {
  uint64_t now;
  int res;

  if (ForceImmediate ||
      (Flags & MTK_DISP_FLAG_FORCE_REAPPLY) != 0U ||
      !c->Running ||
      c->RampTimer == NULL) {
    c->Ramp.Active = 0U;
    c->RampTimerArmed = FALSE;
    if (c->RampTimer != NULL) {
      (VOID)WdfTimerStop(c->RampTimer, FALSE);
    }
    return MtkDispPwmApply(&c->Pwm,
                           TargetPowerState,
                           BrightnessPermille,
                           c->DimPercent,
                           c->MinDutyRaw,
                           (Flags & MTK_DISP_FLAG_FORCE_REAPPLY) ? 1 : 0);
  }

  now = (uint64_t)KeQueryInterruptTime();
  res = MtkDispPwmRampBegin(&c->Pwm,
                            &c->Ramp,
                            TargetPowerState,
                            BrightnessPermille,
                            c->DimPercent,
                            c->MinDutyRaw,
                            now);
  if (res < 0) {
    return res;
  }
  if (res == 0) {
    c->RampTimerArmed = FALSE;
    (VOID)WdfTimerStop(c->RampTimer, FALSE);
    return MTK_DISP_PWM_RES_OK;
  }

  /* Ramp is active: arm 125 Hz timer only if not already pending so rapid
   * brightness slider drags never starve periodic hardware steps. */
  if (!c->RampTimerArmed) {
    c->RampTimerArmed = TRUE;
    (VOID)WdfTimerStart(c->RampTimer, WDF_REL_TIMEOUT_IN_MS(MTK_DISP_PWM_RAMP_TICK_MS));
  }
  return MTK_DISP_PWM_RES_OK;
}

VOID MtkDispRampTick(WDFTIMER Timer) {
  MTK_DISP_CONTEXT *c = MtkDispContext(WdfTimerGetParentObject(Timer));
  uint64_t now;
  int res;

  if (!c) return;

  WdfWaitLockAcquire(c->StateLock, NULL);
  c->RampTimerArmed = FALSE;
  if (!c->Running || !c->Pwm.Initialized || !c->Ramp.Active) {
    WdfWaitLockRelease(c->StateLock);
    return;
  }

  now = (uint64_t)KeQueryInterruptTime();
  res = MtkDispPwmRampStep(&c->Pwm, &c->Ramp, now);
  if (res > 0 && c->Running && c->Ramp.Active) {
    c->RampTimerArmed = TRUE;
    (VOID)WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(MTK_DISP_PWM_RAMP_TICK_MS));
  } else if (res < 0) {
    c->LastTransitionStatus = PwmResultToNtStatus(res);
  }
  WdfWaitLockRelease(c->StateLock);
}

static NTSTATUS TransitionDisplayPower(MTK_DISP_CONTEXT *c,
                                       uint32_t TargetState,
                                       uint32_t Flags,
                                       uint32_t CallerTag) {
  MTK_DISP_GPU_CALLBACKS gpuCb;
  BOOLEAN haveGpu = FALSE;
  uint32_t prevState = 0U;
  uint32_t newState = 0U;
  uint32_t effectiveState;
  int pwmRes;
  NTSTATUS st = STATUS_SUCCESS;

  if (!c || TargetState > MTK_DISP_POWER_DIM) {
    return STATUS_INVALID_PARAMETER;
  }

  WdfWaitLockAcquire(c->StateLock, NULL);
  if (!c->Pwm.Initialized) {
    WdfWaitLockRelease(c->StateLock);
    return STATUS_DEVICE_NOT_READY;
  }
  prevState = c->Pwm.PowerState;
  WdfWaitLockRelease(c->StateLock);

  /* Invoke Mali pre-transition hook outside all locks (unless caller opted out
   * or Mali itself is already driving the transition). */
  if ((Flags & MTK_DISP_FLAG_SKIP_GPU_CALLBACK) == 0U &&
      CallerTag != MTK_DISP_CALLER_MALI_WDDM &&
      KeGetCurrentIrql() == PASSIVE_LEVEL) {
    haveGpu = AcquireGpuCallbacks(c, &gpuCb);
    if (haveGpu && gpuCb.OnPreDisplayStateChange != NULL) {
      NTSTATUS preSt = gpuCb.OnPreDisplayStateChange(gpuCb.ClientContext, prevState, TargetState, CallerTag);
      InterlockedIncrement((volatile LONG *)&c->GpuPreCallbackCount);
      if (!NT_SUCCESS(preSt)) {
        ReleaseGpuCallbacks(c);
        return preSt;
      }
    }
  }

  WdfWaitLockAcquire(c->StateLock, NULL);
  /* A brightness request can run while the pre-transition hook is active.
   * Never allow WDDM visibility/power calls to re-ignite the backlight while
   * Windows console display state is explicitly OFF. */
  if (CallerTag == MTK_DISP_CALLER_MALI_WDDM &&
      TargetState != MTK_DISP_POWER_OFF &&
      c->FollowConsoleDisplayState != 0U &&
      c->ConsoleDisplayState == MTK_DISP_POWER_OFF) {
    c->LastCallerTag = CallerTag;
    c->LastTransitionStatus = STATUS_SUCCESS;
    WdfWaitLockRelease(c->StateLock);
    if (haveGpu) {
      ReleaseGpuCallbacks(c);
    }
    return STATUS_SUCCESS;
  }
  effectiveState = c->ScanoutState == MTK_DISP_SCANOUT_UNAVAILABLE ? MTK_DISP_POWER_OFF : TargetState;
  pwmRes = ApplyOrStartRampLocked(c,
                                  effectiveState,
                                  c->Pwm.BrightnessPermille,
                                  Flags,
                                  c->ScanoutState == MTK_DISP_SCANOUT_UNAVAILABLE);
  st = PwmResultToNtStatus(pwmRes);
  if (NT_SUCCESS(st)) {
    c->RequestedPowerState = TargetState;
  }
  c->LastCallerTag = CallerTag;
  c->LastTransitionStatus = st;
  newState = c->Pwm.PowerState;
  WdfWaitLockRelease(c->StateLock);

  if (haveGpu) {
    if (gpuCb.OnPostDisplayStateChange != NULL) {
      gpuCb.OnPostDisplayStateChange(gpuCb.ClientContext, prevState, newState, CallerTag, st);
      InterlockedIncrement((volatile LONG *)&c->GpuPostCallbackCount);
    }
    ReleaseGpuCallbacks(c);
  }

  return st;
}

static NTSTATUS TransitionBrightness(MTK_DISP_CONTEXT *c,
                                     uint32_t LevelPermille,
                                     uint32_t Flags,
                                     uint32_t CallerTag) {
  uint32_t targetState;
  int pwmRes;
  NTSTATUS st;

  if (!c || LevelPermille > 1000U) {
    return STATUS_INVALID_PARAMETER;
  }

  WdfWaitLockAcquire(c->StateLock, NULL);
  if (!c->Pwm.Initialized) {
    WdfWaitLockRelease(c->StateLock);
    return STATUS_DEVICE_NOT_READY;
  }

  {
    BOOLEAN displayIsOff =
        (c->ScanoutState == MTK_DISP_SCANOUT_UNAVAILABLE) ||
        (c->RequestedPowerState == MTK_DISP_POWER_OFF) ||
        (c->Pwm.PowerState == MTK_DISP_POWER_OFF) ||
        (c->FollowConsoleDisplayState != 0U && c->ConsoleDisplayState == MTK_DISP_POWER_OFF);
    uint32_t effectivePermille = LevelPermille;

    if (displayIsOff) {
      /* Never wake or re-ignite the physical backlight on a brightness update
       * while the display is OFF or fading to OFF (e.g. monitor.sys D3 / Energy
       * Saver sync). Also preserve the user's pre-sleep brightness if WDDM
       * clamped a 0% power-down brightness request up to 2% (20 permille). */
      targetState = MTK_DISP_POWER_OFF;
      if (CallerTag == MTK_DISP_CALLER_MALI_WDDM &&
          effectivePermille <= 20U &&
          c->Pwm.BrightnessPermille > 20U) {
        effectivePermille = c->Pwm.BrightnessPermille;
      }
    } else if (c->ScanoutState == MTK_DISP_SCANOUT_UNMANAGED) {
      targetState = (c->RequestedPowerState == MTK_DISP_POWER_DIM ||
                     c->Pwm.PowerState == MTK_DISP_POWER_DIM)
                        ? MTK_DISP_POWER_DIM
                        : MTK_DISP_POWER_ON;
    } else {
      targetState = c->RequestedPowerState;
    }

    pwmRes = ApplyOrStartRampLocked(c,
                                    targetState,
                                    effectivePermille,
                                    Flags,
                                    c->ScanoutState == MTK_DISP_SCANOUT_UNAVAILABLE);
    st = PwmResultToNtStatus(pwmRes);
    if (NT_SUCCESS(st) && LevelPermille != 0U &&
        !displayIsOff &&
        c->ScanoutState == MTK_DISP_SCANOUT_UNMANAGED) {
      c->RequestedPowerState = targetState;
    }
  }
  c->LastCallerTag = CallerTag;
  c->LastTransitionStatus = st;
  WdfWaitLockRelease(c->StateLock);
  return st;
}

/* ==================== Kernel Query Interface Callbacks ==================== */

static VOID MtkDispInterfaceRef(PVOID Context) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  if (c && c->Device) {
    WdfObjectReference(c->Device);
  }
}

static VOID MtkDispInterfaceDeref(PVOID Context) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  if (c && c->Device) {
    WdfObjectDereference(c->Device);
  }
}

static NTSTATUS MtkDispIfSetScanout(PVOID Context, uint32_t State) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  NTSTATUS status = STATUS_SUCCESS;
  if (!c || State > MTK_DISP_SCANOUT_READY) {
    return STATUS_INVALID_PARAMETER;
  }

  WdfWaitLockAcquire(c->StateLock, NULL);
  c->ScanoutState = (MTK_DISP_SCANOUT_STATE)State;
  if (State != MTK_DISP_SCANOUT_UNMANAGED) {
    if (!c->Running || !c->Pwm.Initialized) {
      status = STATUS_DEVICE_NOT_READY;
    } else {
      const uint32_t target = State == MTK_DISP_SCANOUT_READY ? c->RequestedPowerState : MTK_DISP_POWER_OFF;
      status = PwmResultToNtStatus(ApplyOrStartRampLocked(
          c, target, c->Pwm.BrightnessPermille, MTK_DISP_FLAG_NONE,
          State == MTK_DISP_SCANOUT_UNAVAILABLE));
      c->LastCallerTag = MTK_DISP_CALLER_MALI_WDDM;
      c->LastTransitionStatus = status;
    }
  }
  WdfWaitLockRelease(c->StateLock);
  return status;
}

static NTSTATUS MtkDispIfSetPower(PVOID Context,
                                  uint32_t TargetState,
                                  uint32_t Flags,
                                  uint32_t CallerTag) {
  return TransitionDisplayPower((MTK_DISP_CONTEXT *)Context, TargetState, Flags, CallerTag);
}

static NTSTATUS MtkDispIfSetBrightness(PVOID Context,
                                       uint32_t LevelPermille,
                                       uint32_t Flags,
                                       uint32_t CallerTag) {
  return TransitionBrightness((MTK_DISP_CONTEXT *)Context, LevelPermille, Flags, CallerTag);
}

static NTSTATUS MtkDispIfGetState(PVOID Context, MTK_DISP_PWR_STATE *OutState) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  if (!c || !OutState) return STATUS_INVALID_PARAMETER;
  WdfWaitLockAcquire(c->StateLock, NULL);
  FillStateSnapshotLocked(c, OutState);
  WdfWaitLockRelease(c->StateLock);
  return STATUS_SUCCESS;
}

static NTSTATUS MtkDispIfRegisterGpuClient(PVOID Context,
                                           const MTK_DISP_GPU_CALLBACKS *Callbacks,
                                           uint64_t *OutClientCookie) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  if (!c || !Callbacks || !OutClientCookie) return STATUS_INVALID_PARAMETER;
  if (Callbacks->Size != sizeof(MTK_DISP_GPU_CALLBACKS) ||
      Callbacks->Version != MTK_DISP_PWR_PROTOCOL_VERSION) {
    return STATUS_REVISION_MISMATCH;
  }

  WdfWaitLockAcquire(c->GpuLock, NULL);
  if (c->GpuClientConnected || c->GpuUnregistering) {
    WdfWaitLockRelease(c->GpuLock);
    return STATUS_DEVICE_BUSY;
  }
  c->GpuNextCookie++;
  if (c->GpuNextCookie == 0ULL) c->GpuNextCookie = 1ULL;
  c->GpuClientCookie = c->GpuNextCookie;
  c->GpuCallbacks = *Callbacks;
  c->GpuClientConnected = TRUE;
  *OutClientCookie = c->GpuClientCookie;
  WdfWaitLockRelease(c->GpuLock);
  return STATUS_SUCCESS;
}

static NTSTATUS MtkDispIfUnregisterGpuClient(PVOID Context, uint64_t ClientCookie) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  BOOLEAN needWait = FALSE;

  if (!c || ClientCookie == 0ULL) return STATUS_INVALID_PARAMETER;

  WdfWaitLockAcquire(c->GpuLock, NULL);
  if (!c->GpuClientConnected || c->GpuClientCookie != ClientCookie) {
    WdfWaitLockRelease(c->GpuLock);
    return STATUS_NOT_FOUND;
  }
  c->GpuClientConnected = FALSE;
  c->GpuClientCookie = 0ULL;
  c->GpuUnregistering = TRUE;
  if (c->GpuActiveCallbacks > 0UL) {
    KeClearEvent(&c->GpuDrainEvent);
    needWait = TRUE;
  }
  WdfWaitLockRelease(c->GpuLock);

  if (needWait) {
    KeWaitForSingleObject(&c->GpuDrainEvent, Executive, KernelMode, FALSE, NULL);
  }

  WdfWaitLockAcquire(c->GpuLock, NULL);
  RtlZeroMemory(&c->GpuCallbacks, sizeof(c->GpuCallbacks));
  c->GpuUnregistering = FALSE;
  WdfWaitLockRelease(c->GpuLock);
  return STATUS_SUCCESS;
}

/* ==================== Windows Console Display State Callback ==================== */

static NTSTATUS NTAPI MtkDispPowerSettingCallback(_In_ LPCGUID SettingGuid,
                                                  _In_reads_bytes_(ValueLength) PVOID Value,
                                                  _In_ ULONG ValueLength,
                                                  _Inout_opt_ PVOID Context) {
  MTK_DISP_CONTEXT *c = (MTK_DISP_CONTEXT *)Context;
  ULONG stateVal;

  if (!c || !SettingGuid || !Value || ValueLength < sizeof(ULONG)) {
    return STATUS_SUCCESS;
  }
  if (!RtlEqualMemory(SettingGuid, &gConsoleDisplayStateGuid, sizeof(GUID))) {
    return STATUS_SUCCESS;
  }

  stateVal = *(const ULONG *)Value;
  if (stateVal > MTK_DISP_POWER_DIM) {
    return STATUS_SUCCESS;
  }

  InterlockedExchange(&c->PendingConsoleState, (LONG)stateVal);
  if (c->ConsoleWorkItem != NULL) {
    WdfWorkItemEnqueue(c->ConsoleWorkItem);
  }
  return STATUS_SUCCESS;
}

VOID MtkDispConsoleWorkItem(WDFWORKITEM WorkItem) {
  MTK_DISP_CONTEXT *c = MtkDispContext(WdfWorkItemGetParentObject(WorkItem));
  LONG rawState = InterlockedExchange(&c->PendingConsoleState, -1);
  MTK_DISP_GPU_CALLBACKS gpuCb;
  BOOLEAN haveGpu = FALSE;
  BOOLEAN gpuOwnsTransitions = FALSE;
  uint32_t followConsole = 1U;

  if (rawState < 0 || rawState > (LONG)MTK_DISP_POWER_DIM) {
    return;
  }

  WdfWaitLockAcquire(c->StateLock, NULL);
  if (!c->Running) {
    WdfWaitLockRelease(c->StateLock);
    return;
  }
  c->ConsoleDisplayState = (uint32_t)rawState;
  c->ConsoleEventCount++;
  followConsole = c->FollowConsoleDisplayState;
  WdfWaitLockRelease(c->StateLock);

  /* Notify Mali GPU client of Windows console display state transition. */
  haveGpu = AcquireGpuCallbacks(c, &gpuCb);
  if (haveGpu) {
    gpuOwnsTransitions = ((gpuCb.Flags & MTK_DISP_GPU_FLAG_OWNS_POWER_TRANSITIONS) != 0U);
    if (gpuCb.OnConsoleDisplayState != NULL) {
      gpuCb.OnConsoleDisplayState(gpuCb.ClientContext, (uint32_t)rawState);
      InterlockedIncrement((volatile LONG *)&c->GpuConsoleNotifyCount);
    }
    ReleaseGpuCallbacks(c);
  }

  /* Drive physical DISP_PWM0 backlight automatically unless Mali explicitly
   * opted into exclusive transition ownership (for DIM, only delegate if Mali
   * registered OnConsoleDisplayState since WDDM SetVidPnSourceVisibility only
   * covers OFF/ON). */
  if (followConsole != 0U &&
      (!gpuOwnsTransitions ||
       ((uint32_t)rawState == MTK_DISP_POWER_DIM && gpuCb.OnConsoleDisplayState == NULL))) {
    (VOID)TransitionDisplayPower(c,
                                 (uint32_t)rawState,
                                 MTK_DISP_FLAG_NONE,
                                 MTK_DISP_CALLER_WIN_CONSOLE);
  }
}

/* ==================== Physical Button Poll & Async Notification ==================== */

VOID MtkDispPowerBtnWorkItem(WDFWORKITEM WorkItem) {
  MTK_DISP_CONTEXT *c = MtkDispContext(WdfWorkItemGetParentObject(WorkItem));
  MTK_DISP_GPU_CALLBACKS gpuCb;
  uint32_t curState;
  uint32_t localToggle;

  WdfWaitLockAcquire(c->StateLock, NULL);
  if (!c->Running) {
    WdfWaitLockRelease(c->StateLock);
    return;
  }
  curState = c->Pwm.PowerState;
  localToggle = c->PowerButtonLocalToggleFallback;
  WdfWaitLockRelease(c->StateLock);

  if (AcquireGpuCallbacks(c, &gpuCb)) {
    if (gpuCb.OnPowerButtonEvent != NULL) {
      gpuCb.OnPowerButtonEvent(gpuCb.ClientContext, MTK_DISP_PWRBTN_SHORT_RELEASE, curState);
      InterlockedIncrement((volatile LONG *)&c->GpuPowerBtnNotifyCount);
    }
    ReleaseGpuCallbacks(c);
  }

  /* Optional local backlight toggle fallback if configured by policy. */
  if (localToggle != 0U) {
    uint32_t target = (curState == MTK_DISP_POWER_OFF) ? MTK_DISP_POWER_ON : MTK_DISP_POWER_OFF;
    (VOID)TransitionDisplayPower(c, target, MTK_DISP_FLAG_NONE, MTK_DISP_CALLER_POWER_BUTTON);
  }
}

VOID MtkDispButtonPoll(WDFTIMER Timer) {
  MTK_DISP_CONTEXT *c = MtkDispContext(WdfTimerGetParentObject(Timer));
  LONGLONG nowait = 0;
  NTSTATUS st;
  uint16_t pmicTop = 0xFFFFU;
  uint16_t kpMem1 = 0xFFFFU;
  unsigned pressed = 0U;
  MTK_DISP_HID_EVENTS ev;
  UCHAR volUp = 0U, volDown = 0U;
  BOOLEAN pmicOk;

  st = WdfWaitLockAcquire(c->PollLock, &nowait);
  if (st != STATUS_SUCCESS) {
    return;
  }
  if (!c->Running
#ifndef MTK_DISP_VM_TEST
      || !c->KeypadVa
#endif
  ) {
    WdfWaitLockRelease(c->PollLock);
    return;
  }

  /* 1) Read SoC Keypad KP_MEM1 (+0x04) bit 0 = Volume Up (active-low). */
#ifdef MTK_DISP_VM_TEST
  kpMem1 = c->VmKpMem1;
#else
  kpMem1 = READ_REGISTER_USHORT((volatile USHORT *)(c->KeypadVa + MTK_DISP_KP_MEM1_OFFSET));
#endif
  c->KeypadPollCount++;
  c->LastKeypadMem1 = kpMem1;

  /* 2) Read MT6366 PMIC TOPSTATUS (0x0028) read-only via Mtk6366Battery proxy.
   *    Degrades gracefully to 0xFFFF (released) if Mtk6366Battery is unavailable. */
  pmicOk = Mt6366PmicKeyClientReadTopStatus(&c->PmicClient, &pmicTop);
  if (pmicOk) {
    c->PmicPollOkCount++;
    c->LastPmicTopStatus = pmicTop;
  } else {
    c->PmicPollErrCount++;
    pmicTop = 0xFFFFU;
  }

  /* Active-low normalization: bit 1 = Power, bit 3 = VolDown, KP bit 0 = VolUp */
  pressed = ((pmicTop & 0x0002U) ? 0U : MTK_KEY_POWER) |
            ((kpMem1 & 0x0001U)  ? 0U : MTK_KEY_VOLUP) |
            ((pmicTop & 0x0008U) ? 0U : MTK_KEY_VOLDOWN);

  ev = MtkHidButtonsSample(&c->Keys, pressed);
  volUp = (UCHAR)(c->Keys.key[1].stable && c->Keys.key[1].armed);
  volDown = (UCHAR)(c->Keys.key[2].stable && c->Keys.key[2].armed);

  if (ev.volume_up) c->VolUpPressCount++;
  if (ev.volume_down) c->VolDownPressCount++;

  if (c->Vhf.Started) {
    st = MtkDispVhfSetVolume(&c->Vhf, volUp, volDown);
    if (!NT_SUCCESS(st)) {
      c->HidReportErrorCount++;
    }

    if (ev.power_release) {
      UCHAR sysMask;
      c->PowerReleaseCount++;
      /* Standard Windows 11 Hardware Button spec emits System Power Down (0x81)
       * for both display-off and wake from S0 display-off. Optional policy bit
       * UseWakeUsageWhenOff selects System Wake Up (0x83) when PowerState==OFF. */
      sysMask = (c->UseWakeUsageWhenOff != 0U && c->Pwm.PowerState == MTK_DISP_POWER_OFF)
                    ? (UCHAR)MTK_DISP_HID_SYS_WAKE_UP
                    : (UCHAR)MTK_DISP_HID_SYS_POWER_DOWN;
      st = MtkDispVhfPulseSystem(&c->Vhf, sysMask);
      if (!NT_SUCCESS(st)) {
        c->HidReportErrorCount++;
      }
      if (c->PowerBtnWorkItem != NULL) {
        WdfWorkItemEnqueue(c->PowerBtnWorkItem);
      }
    }
  }

  if (c->Running) {
    BOOLEAN keyBusy = (pressed != 0U) ||
                      (c->Keys.key[0].stable || c->Keys.key[1].stable || c->Keys.key[2].stable) ||
                      (c->Keys.key[0].candidate || c->Keys.key[1].candidate || c->Keys.key[2].candidate) ||
                      (c->Keys.key[0].count < 5 || c->Keys.key[1].count < 5 || c->Keys.key[2].count < 5);
    if (keyBusy) {
      if (c->PollIdleTimer) (VOID)WdfTimerStop(c->PollIdleTimer, FALSE);
      WdfTimerStart(c->PollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_DISP_BUTTON_POLL_MS));
    } else {
      BOOLEAN dispOff = (c->Pwm.PowerState == MTK_DISP_POWER_OFF ||
                         c->ConsoleDisplayState == 0U);
      ULONG nextMs = dispOff ? MTK_DISP_BUTTON_POLL_IDLE_OFF_MS : MTK_DISP_BUTTON_POLL_IDLE_ON_MS;
      (VOID)WdfTimerStop(c->PollTimer, FALSE);
      if (c->PollIdleTimer) {
        WdfTimerStart(c->PollIdleTimer, WDF_REL_TIMEOUT_IN_MS(nextMs));
      } else {
        WdfTimerStart(c->PollTimer, WDF_REL_TIMEOUT_IN_MS(nextMs));
      }
    }
  }
  WdfWaitLockRelease(c->PollLock);
}

/* ==================== IOCTL Dispatch (User & Kernel Safe) ==================== */

VOID MtkDispIoDeviceControl(WDFQUEUE Queue,
                            WDFREQUEST Request,
                            size_t OutputBufferLength,
                            size_t InputBufferLength,
                            ULONG IoControlCode) {
  MTK_DISP_CONTEXT *c = MtkDispContext(WdfIoQueueGetDevice(Queue));
  NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
  size_t bytes = 0;

  switch (IoControlCode) {
    case IOCTL_MTK_DISP_GET_STATE: {
      MTK_DISP_PWR_STATE *out = NULL;
      if (OutputBufferLength < sizeof(MTK_DISP_PWR_STATE)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_DISP_PWR_STATE), (PVOID *)&out, NULL);
      if (NT_SUCCESS(st)) {
        WdfWaitLockAcquire(c->StateLock, NULL);
        FillStateSnapshotLocked(c, out);
        WdfWaitLockRelease(c->StateLock);
        bytes = sizeof(MTK_DISP_PWR_STATE);
      }
      break;
    }

    case IOCTL_MTK_DISP_SET_POWER: {
      MTK_DISP_SET_POWER_REQ *req = NULL;
      MTK_DISP_PWR_STATE *out = NULL;
      MTK_DISP_SET_POWER_REQ copy;
      if (InputBufferLength < sizeof(MTK_DISP_SET_POWER_REQ)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_DISP_SET_POWER_REQ), (PVOID *)&req, NULL);
      if (!NT_SUCCESS(st)) break;
      copy = *req; /* Copy before writing shared METHOD_BUFFERED buffer */
      if (WdfRequestGetRequestorMode(Request) == UserMode) {
        copy.CallerTag = MTK_DISP_CALLER_USER_IOCTL;
      }
      st = TransitionDisplayPower(c, copy.TargetState, copy.Flags, copy.CallerTag);
      if (NT_SUCCESS(st) && OutputBufferLength >= sizeof(MTK_DISP_PWR_STATE)) {
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_DISP_PWR_STATE), (PVOID *)&out, NULL))) {
          WdfWaitLockAcquire(c->StateLock, NULL);
          FillStateSnapshotLocked(c, out);
          WdfWaitLockRelease(c->StateLock);
          bytes = sizeof(MTK_DISP_PWR_STATE);
        }
      }
      break;
    }

    case IOCTL_MTK_DISP_SET_BRIGHTNESS: {
      MTK_DISP_SET_BRIGHTNESS_REQ *req = NULL;
      MTK_DISP_PWR_STATE *out = NULL;
      MTK_DISP_SET_BRIGHTNESS_REQ copy;
      if (InputBufferLength < sizeof(MTK_DISP_SET_BRIGHTNESS_REQ)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_DISP_SET_BRIGHTNESS_REQ), (PVOID *)&req, NULL);
      if (!NT_SUCCESS(st)) break;
      copy = *req;
      if (WdfRequestGetRequestorMode(Request) == UserMode) {
        copy.CallerTag = MTK_DISP_CALLER_USER_IOCTL;
      }
      st = TransitionBrightness(c, copy.LevelPermille, copy.Flags, copy.CallerTag);
      if (NT_SUCCESS(st) && OutputBufferLength >= sizeof(MTK_DISP_PWR_STATE)) {
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_DISP_PWR_STATE), (PVOID *)&out, NULL))) {
          WdfWaitLockAcquire(c->StateLock, NULL);
          FillStateSnapshotLocked(c, out);
          WdfWaitLockRelease(c->StateLock);
          bytes = sizeof(MTK_DISP_PWR_STATE);
        }
      }
      break;
    }

    case IOCTL_MTK_DISP_PULSE_OFF: {
      MTK_DISP_PULSE_OFF_REQ *req = NULL;
      MTK_DISP_PWR_STATE *out = NULL;
      uint32_t durationMs = 2000U;
      LARGE_INTEGER dt;
      if (InputBufferLength >= sizeof(MTK_DISP_PULSE_OFF_REQ)) {
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_DISP_PULSE_OFF_REQ), (PVOID *)&req, NULL);
        if (!NT_SUCCESS(st)) break;
        durationMs = req->DurationMs;
      }
      if (durationMs < 250U) durationMs = 250U;
      if (durationMs > 10000U) durationMs = 10000U;

      st = TransitionDisplayPower(c,
                                  MTK_DISP_POWER_OFF,
                                  MTK_DISP_FLAG_FORCE_REAPPLY,
                                  MTK_DISP_CALLER_USER_IOCTL);
      if (NT_SUCCESS(st)) {
        dt.QuadPart = -((LONGLONG)durationMs * 10000LL);
        KeDelayExecutionThread(KernelMode, FALSE, &dt);
        st = TransitionDisplayPower(c,
                                    MTK_DISP_POWER_ON,
                                    MTK_DISP_FLAG_FORCE_REAPPLY,
                                    MTK_DISP_CALLER_USER_IOCTL);
      }
      if (OutputBufferLength >= sizeof(MTK_DISP_PWR_STATE)) {
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_DISP_PWR_STATE), (PVOID *)&out, NULL))) {
          WdfWaitLockAcquire(c->StateLock, NULL);
          FillStateSnapshotLocked(c, out);
          WdfWaitLockRelease(c->StateLock);
          bytes = sizeof(MTK_DISP_PWR_STATE);
        }
      }
      break;
    }

    case IOCTL_MTK_DISP_SET_POLICY: {
      MTK_DISP_POLICY_REQ *req = NULL;
      MTK_DISP_PWR_STATE *out = NULL;
      MTK_DISP_POLICY_REQ copy;
      if (InputBufferLength < sizeof(MTK_DISP_POLICY_REQ)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_DISP_POLICY_REQ), (PVOID *)&req, NULL);
      if (!NT_SUCCESS(st)) break;
      copy = *req;
      WdfWaitLockAcquire(c->StateLock, NULL);
      if ((copy.UpdateMask & MTK_DISP_POLICY_MASK_CONSOLE) != 0U) {
        c->FollowConsoleDisplayState = copy.FollowConsoleDisplayState ? 1U : 0U;
      }
      if ((copy.UpdateMask & MTK_DISP_POLICY_MASK_LOCAL_TOGGLE) != 0U) {
        c->PowerButtonLocalToggleFallback = copy.PowerButtonLocalToggleFallback ? 1U : 0U;
      }
      if ((copy.UpdateMask & MTK_DISP_POLICY_MASK_DIM_PERCENT) != 0U &&
          copy.DimPercent >= 1U && copy.DimPercent <= 99U) {
        c->DimPercent = copy.DimPercent;
      }
      if ((copy.UpdateMask & MTK_DISP_POLICY_MASK_MIN_DUTY) != 0U &&
          copy.MinDutyRaw >= 1U && copy.MinDutyRaw <= 256U) {
        c->MinDutyRaw = copy.MinDutyRaw;
      }
      if ((copy.UpdateMask & MTK_DISP_POLICY_MASK_WAKE_USAGE) != 0U) {
        c->UseWakeUsageWhenOff = copy.UseWakeUsageWhenOff ? 1U : 0U;
      }
      WdfWaitLockRelease(c->StateLock);
      st = STATUS_SUCCESS;
      if (OutputBufferLength >= sizeof(MTK_DISP_PWR_STATE)) {
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_DISP_PWR_STATE), (PVOID *)&out, NULL))) {
          WdfWaitLockAcquire(c->StateLock, NULL);
          FillStateSnapshotLocked(c, out);
          WdfWaitLockRelease(c->StateLock);
          bytes = sizeof(MTK_DISP_PWR_STATE);
        }
      }
      break;
    }

    case IOCTL_MTK_DISP_REGISTER_GPU_CLIENT_KM: {
      MTK_DISP_REGISTER_GPU_REQ *req = NULL;
      MTK_DISP_REGISTER_GPU_RESP *resp = NULL;
      MTK_DISP_REGISTER_GPU_REQ copy;
      uint64_t cookie = 0ULL;
      if (WdfRequestGetRequestorMode(Request) != KernelMode) {
        st = STATUS_ACCESS_DENIED;
        break;
      }
      if (InputBufferLength < sizeof(MTK_DISP_REGISTER_GPU_REQ) ||
          OutputBufferLength < sizeof(MTK_DISP_REGISTER_GPU_RESP)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_DISP_REGISTER_GPU_REQ), (PVOID *)&req, NULL);
      if (!NT_SUCCESS(st)) break;
      st = WdfRequestRetrieveOutputBuffer(Request, sizeof(MTK_DISP_REGISTER_GPU_RESP), (PVOID *)&resp, NULL);
      if (!NT_SUCCESS(st)) break;
      copy = *req;
      st = MtkDispIfRegisterGpuClient(c, &copy.Callbacks, &cookie);
      if (NT_SUCCESS(st)) {
        RtlZeroMemory(resp, sizeof(*resp));
        resp->ClientCookie = cookie;
        resp->ProtocolVersion = MTK_DISP_PWR_PROTOCOL_VERSION;
        WdfWaitLockAcquire(c->StateLock, NULL);
        resp->CurrentPowerState = c->Pwm.PowerState;
        resp->CurrentBrightnessPermille = c->Pwm.BrightnessPermille;
        WdfWaitLockRelease(c->StateLock);
        bytes = sizeof(MTK_DISP_REGISTER_GPU_RESP);
      }
      break;
    }

    case IOCTL_MTK_DISP_UNREGISTER_GPU_CLIENT_KM: {
      MTK_DISP_UNREGISTER_GPU_REQ *req = NULL;
      uint64_t cookie;
      if (WdfRequestGetRequestorMode(Request) != KernelMode) {
        st = STATUS_ACCESS_DENIED;
        break;
      }
      if (InputBufferLength < sizeof(MTK_DISP_UNREGISTER_GPU_REQ)) {
        st = STATUS_BUFFER_TOO_SMALL;
        break;
      }
      st = WdfRequestRetrieveInputBuffer(Request, sizeof(MTK_DISP_UNREGISTER_GPU_REQ), (PVOID *)&req, NULL);
      if (!NT_SUCCESS(st)) break;
      cookie = req->ClientCookie;
      st = MtkDispIfUnregisterGpuClient(c, cookie);
      break;
    }

    default:
      st = STATUS_INVALID_DEVICE_REQUEST;
      break;
  }

  WdfRequestCompleteWithInformation(Request, st, bytes);
}

/* ==================== WDF PnP & Power Lifecycle ==================== */

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG cfg;
  (VOID)gMtkDispRelocAnchor;
  WDF_DRIVER_CONFIG_INIT(&cfg, MtkDispDeviceAdd);
  return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS MtkDispDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
  WDF_PNPPOWER_EVENT_CALLBACKS pnpCb;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDF_IO_QUEUE_CONFIG queueCfg;
  WDF_TIMER_CONFIG timerCfg;
  WDF_WORKITEM_CONFIG wiCfg;
  WDF_QUERY_INTERFACE_CONFIG qiCfg;
  MTK_DISPLAY_POWER_INTERFACE_V1 qiIface;
  MTK_DISP_DISPLAY_SCANOUT_INTERFACE scanoutIface;
  WDFDEVICE device;
  MTK_DISP_CONTEXT *c;
  NTSTATUS st;

  DECLARE_CONST_UNICODE_STRING(ntName, MTK_DISP_NT_DEVICE_NAME);
  DECLARE_CONST_UNICODE_STRING(dosName, MTK_DISP_DOS_DEVICE_NAME);
  DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");

  UNREFERENCED_PARAMETER(Driver);

  if (!VerifyMT6789Board()) {
    return STATUS_NOT_SUPPORTED;
  }

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCb);
  pnpCb.EvtDevicePrepareHardware = MtkDispPrepareHardware;
  pnpCb.EvtDeviceReleaseHardware = MtkDispReleaseHardware;
  pnpCb.EvtDeviceD0Entry = MtkDispD0Entry;
  pnpCb.EvtDeviceD0Exit = MtkDispD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCb);

  st = WdfDeviceInitAssignName(DeviceInit, &ntName);
  if (!NT_SUCCESS(st)) return st;

  st = WdfDeviceInitAssignSDDLString(DeviceInit, &sddl);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MTK_DISP_CONTEXT);
  attrs.ExecutionLevel = WdfExecutionLevelPassive;
  st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(st)) return st;

  c = MtkDispContext(device);
  RtlZeroMemory(c, sizeof(*c));
  c->Device = device;
  c->FollowConsoleDisplayState = 1U;
  c->PowerButtonLocalToggleFallback = 0U;
  c->DimPercent = 20U;
  c->MinDutyRaw = MTK_DISP_PWM_DEFAULT_MIN_DUTY;
  c->PendingConsoleState = -1;
  c->ConsoleDisplayState = 0xFFFFFFFFU;
  c->LastPmicTopStatus = 0xFFFFU;
  c->LastKeypadMem1 = 0xFFFFU;
  KeInitializeEvent(&c->GpuDrainEvent, NotificationEvent, TRUE);
  Mt6366PmicKeyClientInit(&c->PmicClient, WdfDriverWdmGetDriverObject(Driver));

  st = WdfDeviceCreateSymbolicLink(device, &dosName);
  if (!NT_SUCCESS(st)) return st;

  /* Publish PnP Device Interface for zero-load-order Mali WDDM discovery */
  st = WdfDeviceCreateDeviceInterface(device, &gMtkDispDevInterfaceGuid, NULL);
  if (!NT_SUCCESS(st)) return st;

  /* Publish direct kernel-mode function-table interface via IRP_MN_QUERY_INTERFACE */
  RtlZeroMemory(&qiIface, sizeof(qiIface));
  qiIface.Header.Size = sizeof(MTK_DISPLAY_POWER_INTERFACE_V1);
  qiIface.Header.Version = MTK_DISP_PWR_PROTOCOL_VERSION;
  qiIface.Header.Context = c;
  qiIface.Header.InterfaceReference = MtkDispInterfaceRef;
  qiIface.Header.InterfaceDereference = MtkDispInterfaceDeref;
  qiIface.SetDisplayPower = MtkDispIfSetPower;
  qiIface.SetBrightness = MtkDispIfSetBrightness;
  qiIface.GetState = MtkDispIfGetState;
  qiIface.RegisterGpuClient = MtkDispIfRegisterGpuClient;
  qiIface.UnregisterGpuClient = MtkDispIfUnregisterGpuClient;

  WDF_QUERY_INTERFACE_CONFIG_INIT(&qiCfg,
                                  (PINTERFACE)&qiIface,
                                  &gMtkDispQueryInterfaceGuid,
                                  NULL);
  st = WdfDeviceAddQueryInterface(device, &qiCfg);
  if (!NT_SUCCESS(st)) return st;

  RtlZeroMemory(&scanoutIface, sizeof(scanoutIface));
  scanoutIface.Header = qiIface.Header;
  scanoutIface.Header.Size = sizeof(scanoutIface);
  scanoutIface.Header.Version = MTK_DISP_SCANOUT_INTERFACE_VERSION;
  scanoutIface.SetScanout = MtkDispIfSetScanout;
  WDF_QUERY_INTERFACE_CONFIG_INIT(&qiCfg, (PINTERFACE)&scanoutIface, &gMtkDispScanoutInterfaceGuid, NULL);
  st = WdfDeviceAddQueryInterface(device, &qiCfg);
  if (!NT_SUCCESS(st)) return st;

  /* Wait locks */
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  st = WdfWaitLockCreate(&attrs, &c->StateLock);
  if (!NT_SUCCESS(st)) return st;

  st = WdfWaitLockCreate(&attrs, &c->GpuLock);
  if (!NT_SUCCESS(st)) return st;

  st = WdfWaitLockCreate(&attrs, &c->PollLock);
  if (!NT_SUCCESS(st)) return st;

  /* Parallel IOCTL queue (synchronized explicitly with StateLock/GpuLock) */
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueCfg, WdfIoQueueDispatchParallel);
  queueCfg.EvtIoDeviceControl = MtkDispIoDeviceControl;
  st = WdfIoQueueCreate(device, &queueCfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
  if (!NT_SUCCESS(st)) return st;

  /* Passive work items for async Windows Console & Power-button notifications */
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  WDF_WORKITEM_CONFIG_INIT(&wiCfg, MtkDispConsoleWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &c->ConsoleWorkItem);
  if (!NT_SUCCESS(st)) return st;

  WDF_WORKITEM_CONFIG_INIT(&wiCfg, MtkDispPowerBtnWorkItem);
  wiCfg.AutomaticSerialization = FALSE;
  st = WdfWorkItemCreate(&wiCfg, &attrs, &c->PowerBtnWorkItem);
  if (!NT_SUCCESS(st)) return st;

  /* Passive one-shot button poll timers: crisp 10 ms active, coalesced 35/120 ms idle */
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  attrs.ExecutionLevel = WdfExecutionLevelPassive;
  WDF_TIMER_CONFIG_INIT(&timerCfg, MtkDispButtonPoll);
  timerCfg.AutomaticSerialization = FALSE;
  timerCfg.TolerableDelay = 0;
  st = WdfTimerCreate(&timerCfg, &attrs, &c->PollTimer);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  attrs.ExecutionLevel = WdfExecutionLevelPassive;
  WDF_TIMER_CONFIG_INIT(&timerCfg, MtkDispButtonPoll);
  timerCfg.AutomaticSerialization = FALSE;
  timerCfg.TolerableDelay = 50;
  st = WdfTimerCreate(&timerCfg, &attrs, &c->PollIdleTimer);
  if (!NT_SUCCESS(st)) return st;

  /* Passive high-resolution one-shot backlight easing timer (125 Hz while active, 0 ticks idle) */
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  attrs.ExecutionLevel = WdfExecutionLevelPassive;
  WDF_TIMER_CONFIG_INIT(&timerCfg, MtkDispRampTick);
  timerCfg.AutomaticSerialization = FALSE;
  timerCfg.TolerableDelay = 0;
  timerCfg.UseHighResolutionTimer = TRUE;
  st = WdfTimerCreate(&timerCfg, &attrs, &c->RampTimer);
  if (!NT_SUCCESS(st)) {
    timerCfg.UseHighResolutionTimer = FALSE;
    st = WdfTimerCreate(&timerCfg, &attrs, &c->RampTimer);
  }
  return st;
}

NTSTATUS MtkDispPrepareHardware(WDFDEVICE Device,
                                WDFCMRESLIST ResourcesRaw,
                                WDFCMRESLIST ResourcesTranslated) {
  MTK_DISP_CONTEXT *c = MtkDispContext(Device);
  MTK_DISP_PWM_IO pwmIo;
  int pwmRes;
#ifndef MTK_DISP_VM_TEST
  ULONG i, count;
  PCM_PARTIAL_RESOURCE_DESCRIPTOR desc;
  PHYSICAL_ADDRESS pwmPa = {0}, kpPa = {0};
  BOOLEAN havePwm = FALSE, haveKp = FALSE;
#endif

  UNREFERENCED_PARAMETER(ResourcesRaw);

#ifdef MTK_DISP_VM_TEST
  UNREFERENCED_PARAMETER(ResourcesTranslated);
  c->VmPwmEn = 0x00000001U;
  c->VmPwmCommit = 0x00000000U;
  c->VmPwmCon0 = 0x00010000U;
  c->VmPwmCon1 = 0x03FF03FFU;
  c->VmKpMem1 = 0xFFFFU;
#else
  if (c->PwmVa != NULL || c->KeypadVa != NULL) {
    return STATUS_INVALID_DEVICE_STATE;
  }

  count = WdfCmResourceListGetCount(ResourcesTranslated);
  for (i = 0; i < count; ++i) {
    desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
    if (!desc || desc->Type != CmResourceTypeMemory) continue;
    if (desc->u.Memory.Length != MTK_DISP_MMIO_LENGTH) {
      return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if ((ULONGLONG)desc->u.Memory.Start.QuadPart == MTK_DISP_PWM_BASE && !havePwm) {
      pwmPa = desc->u.Memory.Start;
      havePwm = TRUE;
    } else if ((ULONGLONG)desc->u.Memory.Start.QuadPart == MTK_DISP_KEYPAD_BASE && !haveKp) {
      kpPa = desc->u.Memory.Start;
      haveKp = TRUE;
    } else {
      return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
  }

  if (!havePwm || !haveKp) {
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }

  c->PwmVa = (PUCHAR)MmMapIoSpaceEx(pwmPa, MTK_DISP_MMIO_LENGTH, PAGE_READWRITE | PAGE_NOCACHE);
  if (!c->PwmVa) {
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  c->KeypadVa = (PUCHAR)MmMapIoSpaceEx(kpPa, MTK_DISP_MMIO_LENGTH, PAGE_READWRITE | PAGE_NOCACHE);
  if (!c->KeypadVa) {
    MmUnmapIoSpace(c->PwmVa, MTK_DISP_MMIO_LENGTH);
    c->PwmVa = NULL;
    return STATUS_INSUFFICIENT_RESOURCES;
  }
#endif

  pwmIo.Read32 = PwmMmioRead32;
  pwmIo.Write32 = PwmMmioWrite32;
  pwmIo.DelayUs = PwmDelayUs;
  pwmIo.Ctx = c;

  WdfWaitLockAcquire(c->StateLock, NULL);
  pwmRes = MtkDispPwmInit(&c->Pwm, &pwmIo);
  c->RequestedPowerState = c->Pwm.PowerState;
  WdfWaitLockRelease(c->StateLock);

  if (pwmRes != MTK_DISP_PWM_RES_OK) {
#ifndef MTK_DISP_VM_TEST
    MmUnmapIoSpace(c->KeypadVa, MTK_DISP_MMIO_LENGTH);
    c->KeypadVa = NULL;
    MmUnmapIoSpace(c->PwmVa, MTK_DISP_MMIO_LENGTH);
    c->PwmVa = NULL;
#endif
    return PwmResultToNtStatus(pwmRes);
  }

  return STATUS_SUCCESS;
}

NTSTATUS MtkDispD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
  MTK_DISP_CONTEXT *c = MtkDispContext(Device);
  NTSTATUS st;

  UNREFERENCED_PARAMETER(PreviousState);

  if (!c->Pwm.Initialized
#ifndef MTK_DISP_VM_TEST
      || !c->PwmVa || !c->KeypadVa
#endif
  ) {
    return STATUS_INVALID_DEVICE_STATE;
  }

  MtkHidButtonsInit(&c->Keys);
  if (!c->PmicClient.Connected) {
    Mt6366PmicKeyClientInit(&c->PmicClient, WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(Device)));
  }

  if (!c->Vhf.Started) {
    st = MtkDispVhfStart(&c->Vhf, WdfDeviceWdmGetDeviceObject(Device));
    if (!NT_SUCCESS(st)) {
      return st;
    }
  }

  WdfWaitLockAcquire(c->StateLock, NULL);
  c->Running = TRUE;
  WdfWaitLockRelease(c->StateLock);

  /* Register for Windows kernel Console Display State notifications. */
  if (c->ConsoleCallbackHandle == NULL) {
    st = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
                                        &gConsoleDisplayStateGuid,
                                        MtkDispPowerSettingCallback,
                                        c,
                                        &c->ConsoleCallbackHandle);
    if (!NT_SUCCESS(st)) {
      /* Non-fatal: Mali protocol & CLI & buttons still operate cleanly! */
      c->ConsoleCallbackHandle = NULL;
    }
  }

  WdfTimerStart(c->PollTimer, WDF_REL_TIMEOUT_IN_MS(MTK_DISP_BUTTON_POLL_MS));
  return STATUS_SUCCESS;
}

NTSTATUS MtkDispD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState) {
  MTK_DISP_CONTEXT *c = MtkDispContext(Device);

  if (c->ConsoleCallbackHandle != NULL) {
    (VOID)PoUnregisterPowerSettingCallback(c->ConsoleCallbackHandle);
    c->ConsoleCallbackHandle = NULL;
  }

  /* Stop timers non-blocking first so no new poll callback queues while draining PollLock. */
  if (c->RampTimer != NULL) {
    (VOID)WdfTimerStop(c->RampTimer, FALSE);
  }
  (VOID)WdfTimerStop(c->PollTimer, FALSE);
  if (c->PollIdleTimer != NULL) {
    (VOID)WdfTimerStop(c->PollIdleTimer, FALSE);
  }

  WdfWaitLockAcquire(c->PollLock, NULL);
  WdfWaitLockAcquire(c->StateLock, NULL);
  c->Running = FALSE;
  c->Ramp.Active = 0U;
  c->RampTimerArmed = FALSE;
  WdfWaitLockRelease(c->StateLock);
  WdfWaitLockRelease(c->PollLock);

  if (c->RampTimer != NULL) {
    WdfTimerStop(c->RampTimer, TRUE);
  }
  WdfTimerStop(c->PollTimer, TRUE);
  if (c->PollIdleTimer != NULL) {
    WdfTimerStop(c->PollIdleTimer, TRUE);
  }
  if (c->ConsoleWorkItem != NULL) {
    WdfWorkItemFlush(c->ConsoleWorkItem);
  }
  if (c->PowerBtnWorkItem != NULL) {
    WdfWorkItemFlush(c->PowerBtnWorkItem);
  }

  /* Only sever Mali GPU callbacks, VHF buttons & PMIC client on final D3 teardown.
   * Transient S0ix D3 transitions must preserve the GPU/VHF contract for wake! */
  if (TargetState == WdfPowerDeviceD3Final) {
    UnregisterAllGpuClients(c);
    MtkDispVhfClose(&c->Vhf);
    Mt6366PmicKeyClientClose(&c->PmicClient);
  }

  /* A temporary low-power transition must keep the current PWM state, EXCEPT
   * if a fade-to-OFF ramp was still active when D0Exit stopped RampTimer:
   * finish snapping PWM to OFF so the backlight cannot stay lit in low power.
   * Restore the boot baseline when Windows is releasing the device. */
  if (TargetState == WdfPowerDeviceD3Final) {
    WdfWaitLockAcquire(c->StateLock, NULL);
    if (c->Pwm.Initialized) {
      if (c->ScanoutState == MTK_DISP_SCANOUT_UNMANAGED && c->Pwm.BrightnessPermille != 0U) {
        (VOID)MtkDispPwmRestoreBaseline(&c->Pwm);
      } else {
        (VOID)MtkDispPwmApply(&c->Pwm, MTK_DISP_POWER_OFF, c->Pwm.BrightnessPermille,
                              c->DimPercent, c->MinDutyRaw, 0);
      }
      c->LastCallerTag = MTK_DISP_CALLER_SAFETY_EXIT;
    }
    WdfWaitLockRelease(c->StateLock);
  } else {
    WdfWaitLockAcquire(c->StateLock, NULL);
    if (c->Pwm.Initialized &&
        (c->RequestedPowerState == MTK_DISP_POWER_OFF ||
         (c->FollowConsoleDisplayState != 0U && c->ConsoleDisplayState == MTK_DISP_POWER_OFF)) &&
        (c->Pwm.EffectiveDutyRaw != 0U || (c->Pwm.LastEn & MTK_DISP_PWM_EN_MASK) != 0U)) {
      (VOID)MtkDispPwmApply(&c->Pwm, MTK_DISP_POWER_OFF, c->Pwm.BrightnessPermille,
                            c->DimPercent, c->MinDutyRaw, 0);
    }
    WdfWaitLockRelease(c->StateLock);
  }

  return STATUS_SUCCESS;
}

NTSTATUS MtkDispReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated) {
  MTK_DISP_CONTEXT *c = MtkDispContext(Device);
  UNREFERENCED_PARAMETER(ResourcesTranslated);

  UnregisterAllGpuClients(c);
  Mt6366PmicKeyClientClose(&c->PmicClient);

  if (c->KeypadVa != NULL) {
    MmUnmapIoSpace(c->KeypadVa, MTK_DISP_MMIO_LENGTH);
    c->KeypadVa = NULL;
  }
  if (c->PwmVa != NULL) {
    MmUnmapIoSpace(c->PwmVa, MTK_DISP_MMIO_LENGTH);
    c->PwmVa = NULL;
  }
  return STATUS_SUCCESS;
}
