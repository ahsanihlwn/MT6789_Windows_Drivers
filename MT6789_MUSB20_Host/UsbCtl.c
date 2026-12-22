/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * ARM64 user-mode OTG USB Host & Flash Drive control CLI (mtkusbctl.exe)
 * for MtkMusb20Host.sys (ACPI\SANI000A).
 *
 * Usage:
 *   mtkusbctl.exe                    -> print controller, PHY, OTG 5V, and port status
 *   mtkusbctl.exe --host-on          -> enable safety-gated 5V OTG + MUSB Host mode
 *   mtkusbctl.exe --host-on --no-vbus-> enable MUSB Host mode without 5V boost (self-powered hub)
 *   mtkusbctl.exe --host-off         -> cleanly stop Host mode & disable 5V OTG boost
 *   mtkusbctl.exe --probe-msc        -> direct BOT/SCSI flash drive probe (when HostActive=1)
 */
#include <windows.h>
#include <stdint.h>
#include "MtkUsbHostIoctl.h"

static void WriteStr(const char *s) {
  DWORD n = 0, w = 0;
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  while (s && s[n]) ++n;
  if (h && h != INVALID_HANDLE_VALUE && n > 0) WriteFile(h, s, n, &w, NULL);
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

static void WriteHex8(uint8_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char b[3] = { hx[(v >> 4) & 0xFu], hx[v & 0xFu], 0 };
  WriteStr(b);
}

static void WriteHex16(uint16_t v) {
  WriteHex8((uint8_t)(v >> 8));
  WriteHex8((uint8_t)(v & 0xFFu));
}

static int HasFlag(const char *cmd, const char *flag) {
  while (cmd && *cmd) {
    size_t j = 0;
    while (flag[j] && cmd[j] == flag[j]) ++j;
    if (flag[j] == 0) return 1;
    ++cmd;
  }
  return 0;
}

static const char *SpeedName(uint32_t sp) {
  switch (sp) {
    case 1u: return "LowSpeed(1.5M)";
    case 2u: return "FullSpeed(12M)";
    case 3u: return "HighSpeed(480M)";
    default: return "None";
  }
}

static const char *DenyName(uint32_t d) {
  switch (d) {
    case 0u: return "ALLOW";
    case 1u: return "DENY_LOW_SOC(<10%)";
    case 2u: return "DENY_LOW_VBAT(<3500mV)";
    case 3u: return "DENY_EXT_VBUS(PC/ChargerAttached)";
    case 4u: return "DENY_JEITA_FAULT";
    case 5u: return "DENY_CHG_FAULT";
    case 6u: return "DENY_QUARANTINED";
    case 7u: return "DENY_BAD_CHIP";
    default: return "DENY_OTHER";
  }
}

static const char *RoleName(uint8_t r) {
  switch (r) {
    case 1u: return "DRP_TOGGLE";
    case 2u: return "SINK(Charger/PC)";
    case 3u: return "SOURCE(Auto-OTG)";
    case 4u: return "SOURCE(Manual)";
    default: return "UNKNOWN";
  }
}

void mainCRTStartup(void) {
  HANDLE h;
  MTK_MUSB20_STATUS st;
  DWORD ret = 0;
  const char *cmd = GetCommandLineA();

  h = CreateFileA(MTK_MUSB20_USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    WriteStr("FAIL: cannot open " MTK_MUSB20_USER_DEVICE_PATH " err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    ExitProcess(1);
  }

  if (HasFlag(cmd, "--host-on")) {
    MTK_MUSB20_HOST_ENABLE_REQ req;
    req.RequestVbus5v = HasFlag(cmd, "--no-vbus") ? 0u : 1u;
    req.Reserved = 0u;
    WriteStr(req.RequestVbus5v ? "Enabling MT6789 USB Host + safety-gated 5V OTG boost...\r\n"
                               : "Enabling MT6789 USB Host (no 5V boost / self-powered hub)...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_MUSB20_HOST_ENABLE, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_MUSB20_HOST_ENABLE err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  } else if (HasFlag(cmd, "--host-off")) {
    WriteStr("Disabling MT6789 USB Host & turning OFF 5V OTG boost...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_MUSB20_HOST_DISABLE, NULL, 0, &st, sizeof(st), &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_MUSB20_HOST_DISABLE err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  } else if (HasFlag(cmd, "--auto-on")) {
    MTK_MUSB20_AUTO_OTG_REQ req = { 1u, 0u };
    WriteStr("Enabling automatic AW35615 DRP plug-and-play OTG...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_MUSB20_SET_AUTO_OTG, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_MUSB20_SET_AUTO_OTG(on) err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  } else if (HasFlag(cmd, "--auto-off")) {
    MTK_MUSB20_AUTO_OTG_REQ req = { 0u, 0u };
    WriteStr("Disabling automatic OTG (passive Sink Rd idle)...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_MUSB20_SET_AUTO_OTG, &req, sizeof(req), &st, sizeof(st), &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_MUSB20_SET_AUTO_OTG(off) err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  } else if (HasFlag(cmd, "--probe-msc")) {
    WriteStr("Probing attached USB Mass Storage drive (read-only BOT/SCSI)...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_MUSB20_PROBE_MSC, NULL, 0, &st, sizeof(st), &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_MUSB20_PROBE_MSC err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  }

  if (!DeviceIoControl(h, IOCTL_MTK_MUSB20_GET_STATUS, NULL, 0, &st, sizeof(st), &ret, NULL) ||
      ret < sizeof(st)) {
    WriteStr("FAIL: IOCTL_MTK_MUSB20_GET_STATUS err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    CloseHandle(h);
    ExitProcess(2);
  }

  WriteStr("=== MediaTek MT6789 USB2 OTG Host Controller (UCX 1.6) Status ===\r\n");
  WriteStr("Running="); WriteU32(st.Running);
  WriteStr(" MMIO="); WriteU32(st.MappedMmioCount);
  WriteStr(" IRQ="); WriteU32(st.ConnectedIrqCount);
  WriteStr(" UCX="); WriteU32(st.UcxReady);
  WriteStr(" DiagStage="); WriteU32(st.DiagStage);
  WriteStr(" LastNT="); WriteHex32(st.LastNtStatus);
  WriteStr("\r\n");

  WriteStr("OTG: HostActive="); WriteU32(st.HostActive);
  WriteStr(" Otg5V="); WriteU32(st.Otg5vActive);
  WriteStr(" Gate="); WriteStr(DenyName(st.OtgDenyReason));
  WriteStr(" SOC="); WriteU32(st.BatterySocPct); WriteStr("%");
  WriteStr(" Vbat="); WriteU32(st.BatteryVbatMv); WriteStr("mV");
  WriteStr(" Vbus="); WriteU32(st.ChargerVbusMv); WriteStr("mV\r\n");

  WriteStr("TYPE-C (AW35615): AutoOtg="); WriteU32(st.AutoOtgEnabled);
  WriteStr(" Manual="); WriteU32(st.ManualHostMode);
  WriteStr(" Proxy="); WriteU32(st.AudioProxyReady);
  WriteStr(" Det="); WriteU32(st.AwDetected);
  WriteStr(" ID=0x"); WriteHex8(st.AwDeviceId);
  WriteStr(" Role="); WriteStr(RoleName(st.AwRole));
  WriteStr(" CC="); WriteU32(st.AwActiveCc);
  WriteStr(" CC1/2="); WriteU32(st.AwCc1State); WriteStr("/"); WriteU32(st.AwCc2State);
  WriteStr(" VbusOk="); WriteU32(st.AwVbusOk);
  WriteStr("\r\n");
  WriteStr("  AW_REGS: TOGSS="); WriteU32(st.AwLastTogss);
  WriteStr(" ST0=0x"); WriteHex8(st.AwLastStatus0);
  WriteStr(" CTL2=0x"); WriteHex8(st.AwLastControl2);
  WriteStr(" SW0=0x"); WriteHex8(st.AwLastSwitches0);
  WriteStr(" IoErr="); WriteU32(st.AwIoErrCount);
  WriteStr(" AutoAtt/Det="); WriteU32(st.AutoAttachCount); WriteStr("/"); WriteU32(st.AutoDetachCount);
  WriteStr(" Drvbus(px/out/in)="); WriteU32(st.DrvbusFlags & 1u);
  WriteStr("/"); WriteU32((st.DrvbusFlags >> 1) & 1u);
  WriteStr("/"); WriteU32((st.DrvbusFlags >> 2) & 1u);
  WriteStr("\r\n");

  WriteStr("PORT: Connected="); WriteU32(st.PortConnected);
  WriteStr(" Enabled="); WriteU32(st.PortEnabled);
  WriteStr(" Speed="); WriteStr(SpeedName(st.PortSpeed));
  WriteStr(" VbusErr="); WriteU32(st.VbusError);
  WriteStr("\r\n");

  WriteStr("HW: HWVERS="); WriteHex32(st.MusbHwvers);
  WriteStr(" PWR="); WriteHex32(st.MusbPower);
  WriteStr(" DEVCTL="); WriteHex32(st.MusbDevctl);
  WriteStr(" INTR="); WriteHex32(st.MusbIntrusb);
  WriteStr(" DTM0="); WriteHex32(st.TphyDtm0);
  WriteStr(" DTM1="); WriteHex32(st.TphyDtm1);
  WriteStr("\r\n");

  WriteStr("STATS: IRQs="); WriteU32(st.IrqCount);
  WriteStr(" URBs="); WriteU32(st.UcxUrbCount);
  WriteStr(" Ctrl="); WriteU32(st.CtrlXferCount);
  WriteStr(" IntPkts="); WriteU32(st.IntInPktCount);
  WriteStr(" IntSlots="); WriteU32(st.ActiveIntSlots);
  WriteStr(" Devs="); WriteU32(st.DevCount);
  WriteStr(" BulkTx="); WriteU32(st.BulkTxBytes);
  WriteStr(" BulkRx="); WriteU32(st.BulkRxBytes);
  WriteStr(" Errs="); WriteU32(st.ErrorCount);
  WriteStr(" LastUrb="); WriteHex32(st.LastUrbStatus);
  WriteStr("\r\n");

  if (st.MscReady) {
    WriteStr("MSC_DRIVE: VID:PID="); WriteHex32(st.MscVidPid);
    WriteStr(" Vendor="); WriteStr(st.MscVendor);
    WriteStr(" Product="); WriteStr(st.MscProduct);
    WriteStr(" Blocks="); WriteU32(st.MscBlockCount);
    WriteStr(" x "); WriteU32(st.MscBlockSize);
    WriteStr("B MBR="); WriteHex32(st.MscMbrSig);
    WriteStr("\r\n");
  }

  if (HasFlag(cmd, "--diag")) {
    MTK_MUSB20_DIAG dg;
    DWORD dret = 0;
    if (DeviceIoControl(h, IOCTL_MTK_MUSB20_GET_DIAG, NULL, 0, &dg, sizeof(dg), &dret, NULL) &&
        dret >= sizeof(dg)) {
      int i, k;
      WriteStr("=== MUSB LIVE X-RAY DIAG ===\r\n");
      WriteStr("FRAME: "); WriteU32(dg.Frame1); WriteStr(" -> "); WriteU32(dg.Frame2);
      WriteStr(" (delta="); WriteU32((dg.Frame2 - dg.Frame1) & 0x7FFu); WriteStr(")\r\n");
      WriteStr("INTRTX=0x"); WriteHex16(dg.IntrTx);
      WriteStr(" INTRRX=0x"); WriteHex16(dg.IntrRx);
      WriteStr(" L1INTS="); WriteHex32(dg.L1Ints);
      WriteStr(" L1INTM="); WriteHex32(dg.L1Intm);
      WriteStr(" TM74=0x"); WriteHex16(dg.TestMode74); WriteStr("\r\n");
      WriteStr("TPHY: ACR0="); WriteHex32(dg.TphyAcr0);
      WriteStr(" ACR1="); WriteHex32(dg.TphyAcr1);
      WriteStr(" ACR5="); WriteHex32(dg.TphyAcr5);
      WriteStr(" ACR6="); WriteHex32(dg.TphyAcr6);
      WriteStr(" ACR4="); WriteHex32(dg.TphyAcr4); WriteStr("\r\n");
      WriteStr("      DTM0="); WriteHex32(dg.TphyDtm0);
      WriteStr(" DTM1="); WriteHex32(dg.TphyDtm1); WriteStr("\r\n");
      for (i = 0; i < (int)MTK_MUSB20_DIAG_SLOTS; ++i) {
        const MTK_MUSB20_SLOT_DIAG *s = &dg.Slots[i];
        if (!s->InUse && s->Pkts == 0 && s->Errs == 0 && s->HwRxCsr == 0) continue;
        WriteStr("SLOT EP"); WriteU32(s->HostEp);
        WriteStr(": use="); WriteU32(s->InUse);
        WriteStr(" dev="); WriteU32(s->DevAddr);
        WriteStr(" ep=0x"); WriteHex8(s->EpAddr);
        WriteStr(" int="); WriteU32(s->Interval);
        WriteStr(" mps="); WriteU32(s->MaxPkt);
        WriteStr(" tog="); WriteU32(s->Toggle);
        WriteStr(" arm="); WriteU32(s->Armed);
        WriteStr(" q="); WriteU32(s->QReqs);
        WriteStr(" pkts="); WriteU32(s->Pkts);
        WriteStr(" errs="); WriteU32(s->Errs);
        WriteStr(" | HW csr=0x"); WriteHex16(s->HwRxCsr);
        WriteStr(" type=0x"); WriteHex8(s->HwRxType);
        WriteStr(" iv="); WriteU32(s->HwRxInt);
        WriteStr(" maxp="); WriteU32(s->HwRxMaxp);
        WriteStr(" cnt="); WriteU32(s->HwRxCount);
        WriteStr(" fn="); WriteU32(s->HwRxFunc);
        if (s->LastPktLen > 0) {
          WriteStr(" last("); WriteU32(s->LastPktLen); WriteStr(")=");
          for (k = 0; k < 8; ++k) { WriteHex8(s->LastPkt[k]); WriteStr(" "); }
        }
        WriteStr("\r\n");
      }
      WriteStr("EVT_TRACE (total="); WriteU32(dg.EvtCount); WriteStr("):\r\n");
      for (i = 0; i < 16; ++i) {
        const MTK_MUSB20_EVT_TRACE *ev = &dg.Evts[i];
        if (ev->Intrusb == 0 && ev->Devctl == 0 && ev->Power == 0 && ev->Flags == 0) continue;
        WriteStr("  ["); WriteU32((uint32_t)i); WriteStr("] intr=0x"); WriteHex8(ev->Intrusb);
        WriteStr(" devctl=0x"); WriteHex8(ev->Devctl);
        WriteStr(" pwr=0x"); WriteHex8(ev->Power);
        WriteStr(" fl=0x"); WriteHex8(ev->Flags); WriteStr("\r\n");
      }
      WriteStr("URB_TRACE (total="); WriteU32(dg.TraceCount); WriteStr("):\r\n");
      for (i = 0; i < 12; ++i) {
        const MTK_MUSB20_URB_TRACE *t = &dg.Trace[i];
        if (t->Func == 0 && t->UsbdStatus == 0) continue;
        WriteStr("  ["); WriteU32((uint32_t)i); WriteStr("] fn=0x"); WriteHex16(t->Func);
        WriteStr(" dev="); WriteU32(t->DevAddr);
        WriteStr(" ep=0x"); WriteHex8(t->EpAddr);
        WriteStr(" len="); WriteU32(t->Len);
        WriteStr(" st="); WriteHex32(t->UsbdStatus);
        WriteStr(" sp=");
        for (k = 0; k < 8; ++k) { WriteHex8(t->Setup[k]); }
        WriteStr("\r\n");
      }
    }
  }

  CloseHandle(h);
  ExitProcess(0);
}
