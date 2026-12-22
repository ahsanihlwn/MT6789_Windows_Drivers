/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * ARM64 user-mode diagnostic CLI (mtkbtstat.exe) for MtkBt6631.sys (RennsProject).
 */
#include <windows.h>
#include <stdint.h>
#include "MtkBtIoctl.h"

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

static void WriteHex32(uint32_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char b[11];
  int i;
  b[0] = '0'; b[1] = 'x';
  for (i = 0; i < 8; ++i) b[2 + i] = hx[(v >> ((7 - i) * 4)) & 0xFu];
  b[10] = 0;
  WriteStr(b);
}

void mainCRTStartup(void) {
  HANDLE h;
  MTK_BT6631_TELEMETRY t;
  DWORD ret = 0;

  h = CreateFileA(MTK_BT6631_USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    WriteStr("FAIL: cannot open " MTK_BT6631_USER_DEVICE_PATH " err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    ExitProcess(1);
  }

  if (!DeviceIoControl(h, IOCTL_MTK_BT6631_GET_TELEMETRY, NULL, 0, &t, sizeof(t), &ret, NULL) ||
      ret < sizeof(t)) {
    WriteStr("FAIL: IOCTL_MTK_BT6631_GET_TELEMETRY err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    CloseHandle(h);
    ExitProcess(2);
  }

  WriteStr("=== MediaTek MT6789/MT6631 Bluetooth (RennsProject BTHX) Status ===\r\n");
  WriteStr("Running="); WriteU32(t.Running);
  WriteStr(" VmMode="); WriteU32(t.VmMode);
  WriteStr(" WmtReady="); WriteU32(t.WmtReady);
  WriteStr(" BtFuncOn="); WriteU32(t.BtFuncOn);
  WriteStr(" BthxVerSet="); WriteU32(t.BthxVersionSet);
  WriteStr("\r\n");

  WriteStr("Hardware: MappedMMIO="); WriteU32(t.MappedMmioCount);
  WriteStr(" ChipID="); WriteHex32(t.ChipId);
  WriteStr(" HWVER="); WriteHex32(t.HwVer);
  WriteStr(" Adie="); WriteHex32(t.AdieChipId);
  WriteStr("\r\n");

  WriteStr("STP/WMT: Tx="); WriteU32(t.StpTxFrames);
  WriteStr(" Rx="); WriteU32(t.StpRxFrames);
  WriteStr(" CrcErr="); WriteU32(t.StpCrcErrors);
  WriteStr(" HdrErr="); WriteU32(t.StpHeaderErrors);
  WriteStr(" WmtCmd="); WriteU32(t.WmtCmdCount);
  WriteStr(" WmtEvt="); WriteU32(t.WmtEvtCount);
  WriteStr("\r\n");

  WriteStr("BTHX DDI: GetVer="); WriteU32(t.BthxGetVerCount);
  WriteStr(" SetVer="); WriteU32(t.BthxSetVerCount);
  WriteStr(" Caps="); WriteU32(t.BthxQueryCapsCount);
  WriteStr(" WriteHci="); WriteU32(t.BthxWriteHciCount);
  WriteStr(" ReadHci="); WriteU32(t.BthxReadHciCount);
  WriteStr("\r\n");

  WriteStr("HCI: Cmd="); WriteU32(t.HciCmdCount);
  WriteStr(" Evt="); WriteU32(t.HciEvtCount);
  WriteStr(" AclTx="); WriteU32(t.HciAclTxCount);
  WriteStr(" AclRx="); WriteU32(t.HciAclRxCount);
  WriteStr(" LastOp="); WriteHex32(t.LastHciOpcode);
  WriteStr(" RxQ="); WriteU32(t.RxQueueDepth);
  WriteStr(" Drops="); WriteU32(t.RxDrops);
  WriteStr("\r\n");

  CloseHandle(h);
  ExitProcess(0);
}
