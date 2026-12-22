/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * ARM64 user-mode diagnostic CLI (mtkwifistat.exe) for MtkWifi6631.sys (RennsProject).
 * Usage:
 *   mtkwifistat.exe         -> print telemetry & cached BSS scan results
 *   mtkwifistat.exe --scan  -> trigger fresh hardware scan then print results
 */
#include <windows.h>
#include <stdint.h>
#include "MtkWifiIoctl.h"

static void WriteStr(const char *s) {
  DWORD n = 0, w = 0;
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  while (s[n]) ++n;
  if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, s, n, &w, NULL);
}

static void WriteU32(uint32_t v) {
  char buf[16];
  int i = 0;
  if (v == 0u) { WriteStr("0"); return; }
  while (v > 0u && i < 15) { buf[i++] = (char)('0' + (v % 10u)); v /= 10u; }
  while (i > 0) { char c[2] = { buf[--i], 0 }; WriteStr(c); }
}

static void WriteI32(int32_t v) {
  if (v < 0) { WriteStr("-"); WriteU32((uint32_t)(-v)); }
  else       { WriteU32((uint32_t)v); }
}

static void WriteHexByte(uint8_t b) {
  static const char hx[] = "0123456789ABCDEF";
  char s[3] = { hx[(b >> 4) & 0xFu], hx[b & 0xFu], 0 };
  WriteStr(s);
}

static void WriteHex32(uint32_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char b[11];
  int i;
  b[0] = '0'; b[1] = 'x';
  for (i = 0; i < 8; ++i) b[2 + i] = hx[(v >> ((7 - i) * 4)) & 0xFu];
  b[10] = 0;
  WriteStr(b);
}

static int HasArgScan(const char *cmd) {
  while (cmd && *cmd) {
    if (cmd[0] == '-' && cmd[1] == '-' && cmd[2] == 's' &&
        cmd[3] == 'c' && cmd[4] == 'a' && cmd[5] == 'n') return 1;
    ++cmd;
  }
  return 0;
}

static int ParseTxModeArg(const char *cmd, uint32_t *OutMode) {
  while (cmd && *cmd) {
    if (cmd[0] == '-' && cmd[1] == '-' && cmd[2] == 't' && cmd[3] == 'x' &&
        cmd[4] == 'm' && cmd[5] == 'o' && cmd[6] == 'd' && cmd[7] == 'e') {
      const char *p = cmd + 8;
      while (*p == ' ' || *p == '=') ++p;
      if (*p >= '0' && *p <= '9') {
        *OutMode = (uint32_t)(*p - '0');
        return 1;
      }
    }
    ++cmd;
  }
  return 0;
}

void mainCRTStartup(void) {
  HANDLE h;
  MTK_WIFI6631_TELEMETRY t;
  MTK_WIFI6631_BSS_LIST_RESP bss;
  DWORD ret = 0;
  uint32_t i, m, txMode = 0u;

  h = CreateFileA(MTK_WIFI6631_USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    WriteStr("FAIL: cannot open " MTK_WIFI6631_USER_DEVICE_PATH " err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    ExitProcess(1);
  }

  if (ParseTxModeArg(GetCommandLineA(), &txMode)) {
    WriteStr("Setting TxDataMode="); WriteU32(txMode); WriteStr("...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_WIFI6631_SET_TX_MODE, &txMode, sizeof(txMode), NULL, 0, &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_WIFI6631_SET_TX_MODE err=");
      WriteU32(GetLastError());
      WriteStr("\r\n");
    }
  }

  if (HasArgScan(GetCommandLineA())) {
    WriteStr("Triggering live MT6789+MT6631 hardware scan...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_WIFI6631_TRIGGER_SCAN, NULL, 0, NULL, 0, &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_WIFI6631_TRIGGER_SCAN err=");
      WriteU32(GetLastError());
      WriteStr("\r\n");
    }
  }

  if (!DeviceIoControl(h, IOCTL_MTK_WIFI6631_GET_TELEMETRY, NULL, 0, &t, sizeof(t), &ret, NULL) ||
      ret < sizeof(t)) {
    WriteStr("FAIL: IOCTL_MTK_WIFI6631_GET_TELEMETRY err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    CloseHandle(h);
    ExitProcess(2);
  }

  WriteStr("=== MediaTek MT6789/MT6631 Wi-Fi (RennsProject WiFiCx) Status ===\r\n");
  WriteStr("Running="); WriteU32(t.Running);
  WriteStr(" MMIO="); WriteU32(t.MappedMmioCount);
  WriteStr(" IRQ="); WriteU32(t.HasIrq);
  WriteStr(" DiagStage="); WriteU32(t.DiagStage);
  WriteStr(" LastNT="); WriteHex32(t.LastNtStatus);
  WriteStr("\r\n");

  WriteStr("Firmware: FileLoaded="); WriteU32(t.FwFileLoaded);
  WriteStr(" Bytes="); WriteU32(t.FwFileBytes);
  WriteStr(" FWDL="); WriteU32(t.FwDownloadOk);
  WriteStr(" Caps="); WriteU32(t.NicCapsOk);
  WriteStr(" ErrStage="); WriteU32(t.LastErrorStage);
  WriteStr("\r\n");

  WriteStr("Chip: HW="); WriteHex32(t.HwVersion);
  WriteStr(" FW="); WriteHex32(t.FwVersion);
  WriteStr(" Build="); WriteStr(t.FwBuild[0] ? t.FwBuild : "(none)");
  WriteStr(" MAC=");
  for (i = 0; i < 6u; ++i) {
    if (i > 0u) WriteStr(":");
    WriteHexByte(t.MacAddr[i]);
  }
  WriteStr("\r\n");

  WriteStr("WPDMA: GLO="); WriteHex32(t.WpdmaGloCfg);
  WriteStr(" INT_STA="); WriteHex32(t.WpdmaIntSta);
  WriteStr(" TxCmd="); WriteU32(t.TxCmdCount);
  WriteStr(" RxEvt="); WriteU32(t.RxEvtCount);
  WriteStr(" RxData="); WriteU32(t.RxDataCount);
  WriteStr("\r\n");

  WriteStr("WiFiCx: WdiCmd="); WriteU32(t.WdiCmdCount);
  WriteStr(" Scans="); WriteU32(t.WdiScanCount);
  WriteStr(" Ind="); WriteU32(t.WdiIndicationsSent);
  WriteStr(" LastMsg="); WriteU32(t.WdiLastMsgId);
  WriteStr(" RadioHW="); WriteU32(t.RadioHwOn);
  WriteStr(" RadioSW="); WriteU32(t.RadioSwOn);
  WriteStr(" Port="); WriteU32(t.PortCreated);
  WriteStr("\r\n");

  if (t.StructVersion >= 2u) {
    WriteStr("STA: Connected="); WriteU32(t.StaConnected);
    WriteStr(" FailStage="); WriteU32(t.ConnectFailStage);
    WriteStr(" AuthSt="); WriteU32(t.ConnectAuthStatus);
    WriteStr(" AssocSt="); WriteU32(t.ConnectAssocStatus);
    WriteStr(" AID="); WriteU32(t.StaAid);
    WriteStr(" Keys="); WriteU32(t.KeysInstalledMask);
    WriteStr(" Ch="); WriteU32(t.StaChannel);
    WriteStr(" BSSID=");
    for (i = 0; i < 6u; ++i) {
      if (i > 0u) WriteStr(":");
      WriteHexByte(t.StaBssid[i]);
    }
    WriteStr("\r\n");

    WriteStr("Data: TxData="); WriteU32(t.TxDataCount);
    WriteStr(" TxEapol="); WriteU32(t.TxEapolCount);
    WriteStr(" RxEth="); WriteU32(t.RxEthCount);
    WriteStr(" RxEapol="); WriteU32(t.RxEapolCount);
    WriteStr("\r\n");
  }
  if (t.StructVersion >= 3u) {
    WriteStr("Latency: ISR="); WriteU32(t.IsrCount);
    WriteStr(" DPC="); WriteU32(t.DpcCount);
    WriteStr(" PollHits="); WriteU32(t.PollTimerHits);
    WriteStr(" IntMsk="); WriteHex32(t.WpdmaIntMsk);
    WriteStr("\r\n");
  }
  if (t.StructVersion >= 4u) {
    WriteStr("RxBA: Add="); WriteU32(t.RxBaAddCount);
    WriteStr(" Reorder="); WriteU32(t.RxBaReorderCount);
    WriteStr(" Dup="); WriteU32(t.RxBaDupDropCount);
    WriteStr(" Timeout="); WriteU32(t.RxBaTimeoutCount);
    WriteStr(" Bar="); WriteU32(t.RxBaBarCount);
    WriteStr(" NoSn="); WriteU32(t.RxBaNoSnCount);
    WriteStr("\r\n");
  }

  if (DeviceIoControl(h, IOCTL_MTK_WIFI6631_GET_BSS_LIST, NULL, 0, &bss, sizeof(bss), &ret, NULL) &&
      ret >= sizeof(uint32_t)) {
    WriteStr("ScanBSS Count="); WriteU32(bss.Count); WriteStr("\r\n");
    for (i = 0; i < bss.Count && i < MTK_WIFI6631_MAX_BSS_SUMMARY; ++i) {
      WriteStr("  ["); WriteU32(i); WriteStr("] ch="); WriteU32(bss.Entries[i].Channel);
      WriteStr(" rssi="); WriteI32((int32_t)bss.Entries[i].RssiDbm); WriteStr("dBm ");
      WriteStr(bss.Entries[i].HasRsn ? "WPA2/RSN " : (bss.Entries[i].HasWpa ? "WPA " : (bss.Entries[i].Privacy ? "WEP " : "OPEN ")));
      for (m = 0; m < 6u; ++m) {
        if (m > 0u) WriteStr(":");
        WriteHexByte(bss.Entries[i].Bssid[m]);
      }
      WriteStr(" ssid=\""); WriteStr(bss.Entries[i].Ssid); WriteStr("\"\r\n");
    }
  }

  CloseHandle(h);
  ExitProcess(0);
}
