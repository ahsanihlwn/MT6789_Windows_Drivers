/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * mtkdispctl.exe — Native ARM64 diagnostic & control CLI for MtkDispPwm.sys
 * (\\.\MtkDisplayPower, ACPI\SANI000B).
 * Zero CRT dependency (links only kernel32.lib, matches mtkbatstat.exe).
 */
#include <windows.h>
#include <winioctl.h>
#include <stdint.h>
#include "MtkDisplayPowerProtocol.h"

static HANDLE gOut = NULL;

static void PrintStr(const char *s) {
  DWORD n = 0, len = 0;
  if (!gOut || !s) return;
  while (s[len]) len++;
  WriteFile(gOut, s, len, &n, NULL);
}

static void PrintU32(uint32_t v) {
  char buf[16];
  int i = 0;
  if (v == 0U) { PrintStr("0"); return; }
  while (v > 0U && i < 15) {
    buf[i++] = (char)('0' + (v % 10U));
    v /= 10U;
  }
  while (i > 0) {
    char c[2] = { buf[--i], 0 };
    PrintStr(c);
  }
}

static void PrintHex32(uint32_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char buf[11];
  int i;
  buf[0] = '0'; buf[1] = 'x';
  for (i = 0; i < 8; ++i) {
    buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xFU];
  }
  buf[10] = 0;
  PrintStr(buf);
}

static void PrintHex16(uint16_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char buf[7];
  int i;
  buf[0] = '0'; buf[1] = 'x';
  for (i = 0; i < 4; ++i) {
    buf[2 + i] = hx[(v >> (12 - i * 4)) & 0xFU];
  }
  buf[6] = 0;
  PrintStr(buf);
}

static const char *StateName(uint32_t st) {
  switch (st) {
    case MTK_DISP_POWER_OFF: return "OFF";
    case MTK_DISP_POWER_ON:  return "ON";
    case MTK_DISP_POWER_DIM: return "DIM";
    default:                 return "UNKNOWN";
  }
}

static const char *CallerName(uint32_t tag) {
  switch (tag) {
    case MTK_DISP_CALLER_MALI_WDDM:    return "MALI_WDDM";
    case MTK_DISP_CALLER_WIN_CONSOLE:  return "WIN_CONSOLE";
    case MTK_DISP_CALLER_POWER_BUTTON: return "POWER_BUTTON";
    case MTK_DISP_CALLER_USER_IOCTL:   return "USER_IOCTL";
    case MTK_DISP_CALLER_SAFETY_EXIT:  return "SAFETY_EXIT";
    default:                           return "NONE";
  }
}

static void PrintState(const MTK_DISP_PWR_STATE *s) {
  PrintStr("MtkDispPwm v"); PrintU32(s->Version);
  PrintStr(" State="); PrintStr(StateName(s->PowerState));
  PrintStr(" Brightness="); PrintU32(s->BrightnessPermille / 10U);
  PrintStr("."); PrintU32(s->BrightnessPermille % 10U); PrintStr("%");
  PrintStr(" Duty="); PrintU32(s->EffectiveDutyRaw);
  PrintStr("/"); PrintU32(s->PeriodRaw);
  PrintStr(" ClkDiv="); PrintU32(s->ClkDivRaw);
  PrintStr(" Fault="); PrintU32(s->PwmFault);
  PrintStr(" Transitions="); PrintU32(s->PwmTransitions);
  PrintStr(" LastCaller="); PrintStr(CallerName(s->LastCallerTag));
  PrintStr("\r\n");

  PrintStr("  PWM Boot: EN="); PrintHex32(s->BootEn);
  PrintStr(" CON0="); PrintHex32(s->BootCon0);
  PrintStr(" CON1="); PrintHex32(s->BootCon1);
  PrintStr("\r\n");

  PrintStr("  PWM Live: EN="); PrintHex32(s->LastEn);
  PrintStr(" CON0="); PrintHex32(s->LastCon0);
  PrintStr(" CON1="); PrintHex32(s->LastCon1);
  PrintStr(" LastStatus="); PrintHex32((uint32_t)s->LastTransitionStatus);
  PrintStr("\r\n");

  PrintStr("  Console : Reg="); PrintU32(s->ConsoleCallbackRegistered);
  PrintStr(" State=");
  if (s->ConsoleDisplayState == 0xFFFFFFFFU) PrintStr("NONE");
  else PrintStr(StateName(s->ConsoleDisplayState));
  PrintStr(" Events="); PrintU32(s->ConsoleEventCount);
  PrintStr(" Follow="); PrintU32(s->FollowConsoleDisplayState);
  PrintStr(" LocalToggle="); PrintU32(s->PowerButtonLocalToggleFallback);
  PrintStr(" Dim="); PrintU32(s->DimPercent); PrintStr("%");
  PrintStr(" MinDuty="); PrintU32(s->MinDutyRaw);
  PrintStr("\r\n");

  PrintStr("  MaliGPU : Connected="); PrintU32(s->GpuClientConnected);
  PrintStr(" Flags="); PrintHex32(s->GpuClientFlags);
  PrintStr(" PreCb="); PrintU32(s->GpuPreCallbackCount);
  PrintStr(" PostCb="); PrintU32(s->GpuPostCallbackCount);
  PrintStr(" PwrBtnCb="); PrintU32(s->GpuPowerBtnNotifyCount);
  PrintStr(" ConsoleCb="); PrintU32(s->GpuConsoleNotifyCount);
  PrintStr("\r\n");

  PrintStr("  Buttons : VHF="); PrintU32(s->VhfStarted);
  PrintStr(" PmicBridge="); PrintU32(s->PmicBridgeConnected);
  PrintStr(" PmicOk="); PrintU32(s->PmicPollOkCount);
  PrintStr(" PmicErr="); PrintU32(s->PmicPollErrCount);
  PrintStr(" KpPolls="); PrintU32(s->KeypadPollCount);
  PrintStr(" HidErr="); PrintU32(s->HidReportErrorCount);
  PrintStr("\r\n");

  PrintStr("  KeysRaw : PMIC_TOPSTATUS="); PrintHex16(s->LastPmicTopStatus);
  PrintStr(" KP_MEM1="); PrintHex16(s->LastKeypadMem1);
  PrintStr(" Held[P="); PrintU32(s->PowerHeld);
  PrintStr(",U="); PrintU32(s->VolUpHeld);
  PrintStr(",D="); PrintU32(s->VolDownHeld);
  PrintStr("] Counts[PwrRel="); PrintU32(s->PowerReleaseCount);
  PrintStr(",VolUp="); PrintU32(s->VolUpPressCount);
  PrintStr(",VolDn="); PrintU32(s->VolDownPressCount);
  PrintStr("]\r\n");
}

static int StrEqI(const char *a, const char *b) {
  while (*a && *b) {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
    if (ca != cb) return 0;
    a++; b++;
  }
  return (*a == 0 && *b == 0);
}

static int ParseU32(const char *s, uint32_t *out) {
  uint32_t v = 0U;
  if (!s || !*s) return 0;
  while (*s) {
    if (*s < '0' || *s > '9') return 0;
    v = v * 10U + (uint32_t)(*s - '0');
    s++;
  }
  *out = v;
  return 1;
}

/* Minimal command-line tokenizer (avoids CRT / shell32) */
static int SplitArgs(char *cmd, char *argv[], int maxArgs) {
  int argc = 0;
  char *p = cmd;
  while (*p && argc < maxArgs) {
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) break;
    if (*p == '"') {
      p++;
      argv[argc++] = p;
      while (*p && *p != '"') p++;
      if (*p == '"') *p++ = 0;
    } else {
      argv[argc++] = p;
      while (*p && *p != ' ' && *p != '\t') p++;
      if (*p) *p++ = 0;
    }
  }
  return argc;
}

static void Usage(void) {
  PrintStr("Usage: mtkdispctl <command>\r\n"
           "  status                       Show display PWM, Mali protocol & button telemetry\r\n"
           "  off | on | dim               Set physical display backlight state\r\n"
           "  brightness <0..100>          Set backlight brightness percent\r\n"
           "  pulse-off [ms]               Safe self-restoring backlight-off test (250..10000 ms, default 3000)\r\n"
           "  policy console <0|1>         Follow Windows GUID_CONSOLE_DISPLAY_STATE\r\n"
           "  policy local-toggle <0|1>    Toggle backlight locally on Power button release\r\n"
           "  policy dim <1..99>           Set dim percentage\r\n"
           "  watch-buttons [sec]          Poll and print button changes for N seconds (default 10)\r\n");
}

void mainCRTStartup(void) {
  char *argv[12];
  int argc;
  HANDLE h;
  MTK_DISP_PWR_STATE st;
  DWORD ret = 0;
  UINT exitCode = 0;

  gOut = GetStdHandle(STD_OUTPUT_HANDLE);
  argc = SplitArgs(GetCommandLineA(), argv, 12);

  if (argc >= 2 && (StrEqI(argv[1], "-h") || StrEqI(argv[1], "--help") || StrEqI(argv[1], "help"))) {
    Usage();
    ExitProcess(0);
  }

  h = CreateFileW(MTK_DISP_WIN32_DEVICE_PATH,
                  GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE,
                  NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    PrintStr("ERROR: Cannot open \\\\.\\MtkDispPwm (err=");
    PrintU32(GetLastError());
    PrintStr(")\r\n");
    ExitProcess(1);
  }

  if (argc < 2 || StrEqI(argv[1], "status")) {
    if (!DeviceIoControl(h, IOCTL_MTK_DISP_GET_STATE, NULL, 0, &st, sizeof(st), &ret, NULL)) {
      PrintStr("ERROR: GET_STATE failed (err="); PrintU32(GetLastError()); PrintStr(")\r\n");
      exitCode = 2;
    } else {
      PrintState(&st);
    }
  } else if (StrEqI(argv[1], "off") || StrEqI(argv[1], "on") || StrEqI(argv[1], "dim")) {
    MTK_DISP_SET_POWER_REQ req;
    req.TargetState = StrEqI(argv[1], "off") ? MTK_DISP_POWER_OFF :
                      StrEqI(argv[1], "dim") ? MTK_DISP_POWER_DIM : MTK_DISP_POWER_ON;
    req.Flags = MTK_DISP_FLAG_FORCE_REAPPLY;
    req.CallerTag = MTK_DISP_CALLER_USER_IOCTL;
    req.Reserved = 0U;
    if (!DeviceIoControl(h, IOCTL_MTK_DISP_SET_POWER, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
      PrintStr("ERROR: SET_POWER failed (err="); PrintU32(GetLastError()); PrintStr(")\r\n");
      exitCode = 2;
    } else {
      PrintState(&st);
    }
  } else if (StrEqI(argv[1], "brightness") && argc >= 3) {
    uint32_t pct = 0U;
    MTK_DISP_SET_BRIGHTNESS_REQ req;
    if (!ParseU32(argv[2], &pct) || pct > 100U) {
      PrintStr("ERROR: brightness must be 0..100\r\n");
      exitCode = 3;
    } else {
      req.LevelPermille = pct * 10U;
      req.Flags = MTK_DISP_FLAG_NONE;
      req.CallerTag = MTK_DISP_CALLER_USER_IOCTL;
      req.Reserved = 0U;
      if (!DeviceIoControl(h, IOCTL_MTK_DISP_SET_BRIGHTNESS, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
        PrintStr("ERROR: SET_BRIGHTNESS failed (err="); PrintU32(GetLastError()); PrintStr(")\r\n");
        exitCode = 2;
      } else {
        PrintState(&st);
      }
    }
  } else if (StrEqI(argv[1], "pulse-off")) {
    MTK_DISP_PULSE_OFF_REQ req;
    uint32_t ms = 3000U;
    if (argc >= 3) (void)ParseU32(argv[2], &ms);
    req.DurationMs = ms;
    req.Reserved = 0U;
    PrintStr("Pulsing physical backlight OFF for "); PrintU32(ms); PrintStr(" ms...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_DISP_PULSE_OFF, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
      PrintStr("ERROR: PULSE_OFF failed (err="); PrintU32(GetLastError()); PrintStr(")\r\n");
      exitCode = 2;
    } else {
      PrintStr("Pulse complete (restored ON):\r\n");
      PrintState(&st);
    }
  } else if (StrEqI(argv[1], "policy") && argc >= 4) {
    MTK_DISP_POLICY_REQ req;
    uint32_t val = 0U;
    req.UpdateMask = 0U;
    req.FollowConsoleDisplayState = 1U;
    req.PowerButtonLocalToggleFallback = 0U;
    req.DimPercent = 20U;
    req.MinDutyRaw = 16U;
    req.UseWakeUsageWhenOff = 0U;
    if (!ParseU32(argv[3], &val)) {
      PrintStr("ERROR: numeric value required\r\n");
      exitCode = 3;
    } else {
      if (StrEqI(argv[2], "console")) {
        req.UpdateMask = MTK_DISP_POLICY_MASK_CONSOLE;
        req.FollowConsoleDisplayState = val;
      } else if (StrEqI(argv[2], "local-toggle")) {
        req.UpdateMask = MTK_DISP_POLICY_MASK_LOCAL_TOGGLE;
        req.PowerButtonLocalToggleFallback = val;
      } else if (StrEqI(argv[2], "dim")) {
        req.UpdateMask = MTK_DISP_POLICY_MASK_DIM_PERCENT;
        req.DimPercent = val;
      } else {
        PrintStr("ERROR: unknown policy key\r\n");
        exitCode = 3;
      }
      if (exitCode == 0) {
        if (!DeviceIoControl(h, IOCTL_MTK_DISP_SET_POLICY, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
          PrintStr("ERROR: SET_POLICY failed (err="); PrintU32(GetLastError()); PrintStr(")\r\n");
          exitCode = 2;
        } else {
          PrintState(&st);
        }
      }
    }
  } else if (StrEqI(argv[1], "watch-buttons")) {
    uint32_t sec = 10U, i;
    uint32_t lastP = 0xFFFFFFFFU, lastU = 0xFFFFFFFFU, lastD = 0xFFFFFFFFU;
    uint16_t lastPmic = 0xFFFFU, lastKp = 0xFFFFU;
    if (argc >= 3) (void)ParseU32(argv[2], &sec);
    if (sec > 120U) sec = 120U;
    PrintStr("Watching physical buttons for "); PrintU32(sec); PrintStr(" s...\r\n");
    for (i = 0; i < sec * 20U; ++i) {
      if (DeviceIoControl(h, IOCTL_MTK_DISP_GET_STATE, NULL, 0, &st, sizeof(st), &ret, NULL)) {
        if (i == 0 ||
            st.PowerReleaseCount != lastP || st.VolUpPressCount != lastU ||
            st.VolDownPressCount != lastD || st.LastPmicTopStatus != lastPmic ||
            st.LastKeypadMem1 != lastKp) {
          PrintStr("  t="); PrintU32(i * 50U); PrintStr("ms");
          PrintStr(" PMIC="); PrintHex16(st.LastPmicTopStatus);
          PrintStr(" KP="); PrintHex16(st.LastKeypadMem1);
          PrintStr(" Held[P="); PrintU32(st.PowerHeld);
          PrintStr(",U="); PrintU32(st.VolUpHeld);
          PrintStr(",D="); PrintU32(st.VolDownHeld);
          PrintStr("] Cnt[P="); PrintU32(st.PowerReleaseCount);
          PrintStr(",U="); PrintU32(st.VolUpPressCount);
          PrintStr(",D="); PrintU32(st.VolDownPressCount);
          PrintStr("] Disp="); PrintStr(StateName(st.PowerState));
          PrintStr("\r\n");
          lastP = st.PowerReleaseCount;
          lastU = st.VolUpPressCount;
          lastD = st.VolDownPressCount;
          lastPmic = st.LastPmicTopStatus;
          lastKp = st.LastKeypadMem1;
        }
      }
      Sleep(50);
    }
  } else {
    Usage();
    exitCode = 3;
  }

  CloseHandle(h);
  ExitProcess(exitCode);
}
