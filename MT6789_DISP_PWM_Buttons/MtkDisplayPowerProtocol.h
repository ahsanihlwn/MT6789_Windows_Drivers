/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Public Display Power, Backlight & Physical Buttons Kernel/User Protocol
 * for MediaTek MT6789 - ACPI\SANI000B (\_SB.DPW0).
 *
 * Designed for direct #include by:
 *   1. Mali-G57 WDDM Display Driver (MaliWddmNative) in kernel mode
 *      - Discover dynamically via IoRegisterPlugPlayNotification on
 *        GUID_DEVINTERFACE_MTK_DISPLAY_POWER (zero load-order dependency).
 *      - Bind via IRP_MN_QUERY_INTERFACE (GUID_MTK_DISPLAY_POWER_INTERFACE)
 *        for direct function calls, OR send buffered IOCTLs to
 *        \DosDevices\MtkDispPwm.
 *   2. User-mode diagnostic/control tools (mtkdispctl.exe) via Win32
 *      CreateFileW(MTK_DISP_WIN32_DEVICE_PATH, ...).
 *
 * Hardware ownership boundaries:
 *   - MtkDispPwm.sys owns ONLY DISP_PWM0 (0x1100E000/0x1000) and SoC Keypad
 *     (0x10010000/0x1000), and reads PMIC TOPSTATUS (0x0028) strictly
 *     read-only through Mtk6366Sc89890hBat.sys's serialized PWRAP proxy.
 *   - MaliWddmNative owns OVL0 (0x14005000), DSI0 (0x14013000), MMSYS, M4U.
 *   - Neither driver maps or touches the other's MMIO registers.
 */
#ifndef MTK_DISPLAY_POWER_PROTOCOL_H_
#define MTK_DISPLAY_POWER_PROTOCOL_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#include <wdm.h>
#elif defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#endif

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_DISP_PWR_PROTOCOL_VERSION  1U

/* Device paths */
#define MTK_DISP_NT_DEVICE_NAME         L"\\Device\\MtkDispPwm0"
#define MTK_DISP_DOS_DEVICE_NAME        L"\\DosDevices\\MtkDispPwm"
#define MTK_DISP_WIN32_DEVICE_PATH      L"\\\\.\\MtkDispPwm"

/* Device Interface GUID (for IoRegisterPlugPlayNotification / SetupDi):
 * {D15B1301-6789-4A7C-9E32-53414E49000B}
 */
#define MTK_DISP_DEVINTERFACE_GUID_INIT \
  { 0xD15B1301U, 0x6789U, 0x4A7CU, { 0x9EU, 0x32U, 0x53U, 0x41U, 0x4EU, 0x49U, 0x00U, 0x0BU } }

/* Query Interface GUID (for IRP_MN_QUERY_INTERFACE -> MTK_DISPLAY_POWER_INTERFACE_V1):
 * {D15B1301-6789-4B7D-A133-53414E49000B}
 */
#define MTK_DISP_QUERY_INTERFACE_GUID_INIT \
  { 0xD15B1301U, 0x6789U, 0x4B7DU, { 0xA1U, 0x33U, 0x53U, 0x41U, 0x4EU, 0x49U, 0x00U, 0x0BU } }

/* Optional scanout interface, independent of the display power V1 ABI. */
#define MTK_DISP_SCANOUT_INTERFACE_VERSION 1U
#define MTK_DISP_SCANOUT_INTERFACE_GUID_INIT \
  { 0x4CE41965U, 0x844FU, 0x4B4EU, { 0xBBU, 0xA1U, 0x0AU, 0xE0U, 0x3DU, 0x89U, 0x27U, 0x04U } }

typedef enum _MTK_DISP_SCANOUT_STATE {
  MTK_DISP_SCANOUT_UNMANAGED = 0U,
  MTK_DISP_SCANOUT_UNAVAILABLE = 1U,
  MTK_DISP_SCANOUT_READY = 2U
} MTK_DISP_SCANOUT_STATE;

#if defined(DEFINE_GUID)
DEFINE_GUID(GUID_DEVINTERFACE_MTK_DISPLAY_POWER,
            0xD15B1301, 0x6789, 0x4A7C, 0x9E, 0x32, 0x53, 0x41, 0x4E, 0x49, 0x00, 0x0B);
DEFINE_GUID(GUID_MTK_DISPLAY_POWER_INTERFACE,
            0xD15B1301, 0x6789, 0x4B7D, 0xA1, 0x33, 0x53, 0x41, 0x4E, 0x49, 0x00, 0x0B);
#endif

/* Display power states (deliberately matches Windows GUID_CONSOLE_DISPLAY_STATE values) */
typedef enum _MTK_DISP_POWER_STATE {
  MTK_DISP_POWER_OFF = 0U, /* Physical backlight OFF (PWM high_width=0, COMMIT, EN=0) */
  MTK_DISP_POWER_ON  = 1U, /* Physical backlight ON at active brightness */
  MTK_DISP_POWER_DIM = 2U  /* Physical backlight dimmed (DimPercent of active brightness) */
} MTK_DISP_POWER_STATE;

/* Caller tags for transition auditing */
typedef enum _MTK_DISP_CALLER_TAG {
  MTK_DISP_CALLER_UNKNOWN      = 0U,
  MTK_DISP_CALLER_MALI_WDDM    = 1U,
  MTK_DISP_CALLER_WIN_CONSOLE  = 2U,
  MTK_DISP_CALLER_POWER_BUTTON = 3U,
  MTK_DISP_CALLER_USER_IOCTL   = 4U,
  MTK_DISP_CALLER_SAFETY_EXIT  = 5U
} MTK_DISP_CALLER_TAG;

/* Power/brightness request flags */
#define MTK_DISP_FLAG_NONE               0x00000000U
#define MTK_DISP_FLAG_FORCE_REAPPLY      0x00000001U
#define MTK_DISP_FLAG_SKIP_GPU_CALLBACK  0x00000002U

/* Mali GPU client registration capability/ownership flags */
#define MTK_DISP_GPU_FLAG_NONE                   0x00000000U
/* If set, GUID_CONSOLE_DISPLAY_STATE notifies Mali (OnConsoleDisplayState)
 * and lets Mali drive SetDisplayPower(OFF/ON) in sequence with OVL0/DSI0.
 * If clear (cooperative default), MtkDispPwm drives PWM directly on console
 * state changes while invoking Mali's OnPre/OnPost callbacks around them. */
#define MTK_DISP_GPU_FLAG_OWNS_POWER_TRANSITIONS 0x00000001U
#define MTK_DISP_GPU_FLAG_SUPPORTS_DCS_SLEEP     0x00000002U
#define MTK_DISP_GPU_FLAG_SUPPORTS_BRIGHTNESS3   0x00000004U

/* Physical Power button event kinds sent to Mali GPU */
typedef enum _MTK_DISP_POWER_BTN_EVENT {
  MTK_DISP_PWRBTN_SHORT_RELEASE = 1U
} MTK_DISP_POWER_BTN_EVENT;

/* Complete read-only state & telemetry snapshot */
typedef struct _MTK_DISP_PWR_STATE {
  uint32_t Version;                  /* MTK_DISP_PWR_PROTOCOL_VERSION (1) */
  uint32_t Size;                     /* sizeof(MTK_DISP_PWR_STATE) */

  /* Display backlight state */
  uint32_t PowerState;               /* MTK_DISP_POWER_STATE */
  uint32_t BrightnessPermille;       /* 0..1000 (saved active ON brightness) */
  uint32_t EffectiveDutyRaw;         /* Currently programmed PWM high_width */
  uint32_t PeriodRaw;                /* Hardware PWM period (e.g. 0x3FF) */
  uint32_t ClkDivRaw;                /* Hardware PWM clk_div (e.g. 1) */

  /* Raw DISP_PWM0 register snapshots (boot baseline vs current) */
  uint32_t BootEn;
  uint32_t BootCon0;
  uint32_t BootCon1;
  uint32_t LastEn;
  uint32_t LastCon0;
  uint32_t LastCon1;

  /* PWM health & transition audit */
  uint32_t PwmInitialized;
  uint32_t PwmFault;
  uint32_t PwmTransitions;
  uint32_t LastCallerTag;
  int32_t  LastTransitionStatus;     /* NTSTATUS */

  /* Windows console display power policy & driver config */
  uint32_t ConsoleCallbackRegistered;
  uint32_t ConsoleDisplayState;      /* Last GUID_CONSOLE_DISPLAY_STATE (0/1/2, 0xFFFFFFFF if none yet) */
  uint32_t ConsoleEventCount;
  uint32_t FollowConsoleDisplayState;
  uint32_t PowerButtonLocalToggleFallback;
  uint32_t DimPercent;               /* 1..99, default 20 */
  uint32_t MinDutyRaw;               /* Min visible PWM high_width, default 16 */

  /* Mali GPU protocol client telemetry */
  uint32_t GpuClientConnected;
  uint32_t GpuClientFlags;
  uint32_t GpuPreCallbackCount;
  uint32_t GpuPostCallbackCount;
  uint32_t GpuPowerBtnNotifyCount;
  uint32_t GpuConsoleNotifyCount;

  /* Physical button hardware & VHF telemetry */
  uint32_t VhfStarted;
  uint32_t PmicBridgeConnected;
  uint32_t PmicPollOkCount;
  uint32_t PmicPollErrCount;
  uint32_t KeypadPollCount;
  uint16_t LastPmicTopStatus;        /* MT6366 0x0028 (bit1=PWR, bit3=VOLDN, active-low) */
  uint16_t LastKeypadMem1;           /* KP 0x10010004 (bit0=VOLUP, active-low) */
  uint8_t  PowerHeld;
  uint8_t  VolUpHeld;
  uint8_t  VolDownHeld;
  uint8_t  Reserved0;
  uint32_t PowerReleaseCount;
  uint32_t VolUpPressCount;
  uint32_t VolDownPressCount;
  uint32_t HidReportErrorCount;
} MTK_DISP_PWR_STATE;

/* Buffered IOCTL request payloads (user & kernel safe) */
typedef struct _MTK_DISP_SET_POWER_REQ {
  uint32_t TargetState;              /* MTK_DISP_POWER_STATE */
  uint32_t Flags;                    /* MTK_DISP_FLAG_* */
  uint32_t CallerTag;                /* MTK_DISP_CALLER_* */
  uint32_t Reserved;
} MTK_DISP_SET_POWER_REQ;

typedef struct _MTK_DISP_SET_BRIGHTNESS_REQ {
  uint32_t LevelPermille;            /* 0..1000 */
  uint32_t Flags;                    /* MTK_DISP_FLAG_* */
  uint32_t CallerTag;                /* MTK_DISP_CALLER_* */
  uint32_t Reserved;
} MTK_DISP_SET_BRIGHTNESS_REQ;

typedef struct _MTK_DISP_PULSE_OFF_REQ {
  uint32_t DurationMs;               /* Clamped to [250, 10000] ms */
  uint32_t Reserved;
} MTK_DISP_PULSE_OFF_REQ;

typedef struct _MTK_DISP_POLICY_REQ {
  uint32_t UpdateMask;               /* Bitmask of fields to update */
  uint32_t FollowConsoleDisplayState;
  uint32_t PowerButtonLocalToggleFallback;
  uint32_t DimPercent;               /* 1..99 */
  uint32_t MinDutyRaw;               /* 1..256 */
  uint32_t UseWakeUsageWhenOff;      /* 0=always HID 0x81 Power Down (MS default), 1=HID 0x83 when OFF */
} MTK_DISP_POLICY_REQ;

#define MTK_DISP_POLICY_MASK_CONSOLE      0x00000001U
#define MTK_DISP_POLICY_MASK_LOCAL_TOGGLE 0x00000002U
#define MTK_DISP_POLICY_MASK_DIM_PERCENT  0x00000004U
#define MTK_DISP_POLICY_MASK_MIN_DUTY     0x00000008U
/* Optional: emit System Wake Up (0x83) instead of System Power Down (0x81)
 * when Power button is released while DisplayState == OFF. Default is 0
 * (standard Microsoft Windows 11 single-button 0x81 toggle/wake). */
#define MTK_DISP_POLICY_MASK_WAKE_USAGE   0x00000010U

#if defined(CTL_CODE)
#define FILE_DEVICE_MTK_DISP               0x8056U

#define IOCTL_MTK_DISP_GET_STATE \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_DISP_SET_POWER \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_DISP_SET_BRIGHTNESS \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_DISP_PULSE_OFF \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_DISP_SET_POLICY \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* Kernel-mode ONLY IOCTLs (rejected with STATUS_ACCESS_DENIED from user mode) */
#define IOCTL_MTK_DISP_REGISTER_GPU_CLIENT_KM \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_DISP_UNREGISTER_GPU_CLIENT_KM \
  CTL_CODE(FILE_DEVICE_MTK_DISP, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#endif /* CTL_CODE */

/* ==================== Kernel-Mode Mali GPU Interface ==================== */
#ifdef _KERNEL_MODE

typedef NTSTATUS (*PFN_MTK_DISP_GPU_PRE_STATE_CHANGE)(
    _In_opt_ PVOID ClientContext,
    _In_ uint32_t CurrentState,
    _In_ uint32_t TargetState,
    _In_ uint32_t CallerTag);

typedef VOID (*PFN_MTK_DISP_GPU_POST_STATE_CHANGE)(
    _In_opt_ PVOID ClientContext,
    _In_ uint32_t PreviousState,
    _In_ uint32_t NewState,
    _In_ uint32_t CallerTag,
    _In_ NTSTATUS Result);

typedef VOID (*PFN_MTK_DISP_GPU_POWER_BUTTON_EVENT)(
    _In_opt_ PVOID ClientContext,
    _In_ uint32_t EventType,
    _In_ uint32_t CurrentDisplayState);

typedef VOID (*PFN_MTK_DISP_GPU_CONSOLE_DISPLAY_STATE)(
    _In_opt_ PVOID ClientContext,
    _In_ uint32_t ConsoleState);

typedef struct _MTK_DISP_GPU_CALLBACKS {
  uint32_t Size;                     /* Must equal sizeof(MTK_DISP_GPU_CALLBACKS) */
  uint32_t Version;                  /* Must equal MTK_DISP_PWR_PROTOCOL_VERSION */
  uint32_t Flags;                    /* MTK_DISP_GPU_FLAG_* */
  uint32_t Reserved;
  PVOID    ClientContext;
  /* All callbacks are invoked at PASSIVE_LEVEL with ZERO MtkDispPwm locks held.
   * Any callback pointer may be NULL if unused by the GPU driver. */
  PFN_MTK_DISP_GPU_PRE_STATE_CHANGE      OnPreDisplayStateChange;
  PFN_MTK_DISP_GPU_POST_STATE_CHANGE     OnPostDisplayStateChange;
  PFN_MTK_DISP_GPU_POWER_BUTTON_EVENT    OnPowerButtonEvent;
  PFN_MTK_DISP_GPU_CONSOLE_DISPLAY_STATE OnConsoleDisplayState;
} MTK_DISP_GPU_CALLBACKS;

typedef struct _MTK_DISP_REGISTER_GPU_REQ {
  MTK_DISP_GPU_CALLBACKS Callbacks;
} MTK_DISP_REGISTER_GPU_REQ;

typedef struct _MTK_DISP_REGISTER_GPU_RESP {
  uint64_t ClientCookie;
  uint32_t ProtocolVersion;
  uint32_t CurrentPowerState;
  uint32_t CurrentBrightnessPermille;
  uint32_t Reserved;
} MTK_DISP_REGISTER_GPU_RESP;

typedef struct _MTK_DISP_UNREGISTER_GPU_REQ {
  uint64_t ClientCookie;
} MTK_DISP_UNREGISTER_GPU_REQ;

typedef NTSTATUS (*PFN_MTK_DISP_SET_POWER)(
    _In_ PVOID Context,
    _In_ uint32_t TargetState,
    _In_ uint32_t Flags,
    _In_ uint32_t CallerTag);

typedef NTSTATUS (*PFN_MTK_DISP_SET_BRIGHTNESS)(
    _In_ PVOID Context,
    _In_ uint32_t LevelPermille,
    _In_ uint32_t Flags,
    _In_ uint32_t CallerTag);

typedef NTSTATUS (*PFN_MTK_DISP_GET_STATE)(
    _In_ PVOID Context,
    _Out_ MTK_DISP_PWR_STATE *OutState);

typedef NTSTATUS (*PFN_MTK_DISP_REGISTER_GPU_CLIENT)(
    _In_ PVOID Context,
    _In_ const MTK_DISP_GPU_CALLBACKS *Callbacks,
    _Out_ uint64_t *OutClientCookie);

typedef NTSTATUS (*PFN_MTK_DISP_UNREGISTER_GPU_CLIENT)(
    _In_ PVOID Context,
    _In_ uint64_t ClientCookie);

/* Standard WDM IRP_MN_QUERY_INTERFACE table for GUID_MTK_DISPLAY_POWER_INTERFACE */
typedef struct _MTK_DISPLAY_POWER_INTERFACE_V1 {
  INTERFACE                          Header;
  PFN_MTK_DISP_SET_POWER             SetDisplayPower;
  PFN_MTK_DISP_SET_BRIGHTNESS        SetBrightness;
  PFN_MTK_DISP_GET_STATE             GetState;
  PFN_MTK_DISP_REGISTER_GPU_CLIENT   RegisterGpuClient;
  PFN_MTK_DISP_UNREGISTER_GPU_CLIENT UnregisterGpuClient;
} MTK_DISPLAY_POWER_INTERFACE_V1;

/* Called at PASSIVE_LEVEL by the display owner for the associated output.
 * UNAVAILABLE blanks immediately. READY reapplies the retained power policy.
 * UNMANAGED releases the gate without lighting the outgoing scanout. */
typedef NTSTATUS (*PFN_MTK_DISP_SET_SCANOUT)(_In_ PVOID Context, _In_ uint32_t State);
typedef struct _MTK_DISP_DISPLAY_SCANOUT_INTERFACE {
  INTERFACE Header;
  PFN_MTK_DISP_SET_SCANOUT SetScanout;
} MTK_DISP_DISPLAY_SCANOUT_INTERFACE;

#endif /* _KERNEL_MODE */

#ifdef __cplusplus
}
#endif

#endif /* MTK_DISPLAY_POWER_PROTOCOL_H_ */
