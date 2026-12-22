/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * ARM64 user-mode diagnostic & AT console CLI (mtkmdstat.exe) for MtkGen97Modem.sys.
 * Usage:
 *   mtkmdstat.exe             -> print modem, CCIF0, LK tag, and SIM telemetry
 *   mtkmdstat.exe --release   -> release MD1 CPU via EL3 ATF SMC (0xC2000505)
 *   mtkmdstat.exe --at <cmd>  -> send AT command and print buffered response
 */
#include <windows.h>
#include <stdint.h>
#include "MtkModemIoctl.h"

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

static const char *FindFlag(const char *cmd, const char *flag) {
  while (cmd && *cmd) {
    size_t j = 0;
    while (flag[j] && cmd[j] == flag[j]) ++j;
    if (flag[j] == 0) return cmd + j;
    ++cmd;
  }
  return NULL;
}

static const char *SimStateName(uint32_t s) {
  switch (s) {
    case 0u: return "NotInitialized";
    case 1u: return "Initialized";
    case 2u: return "SimNotInserted";
    case 3u: return "BadSim";
    case 4u: return "Failure";
    case 6u: return "DeviceLocked";
    default: return "Unknown";
  }
}

static void DumpWords(const char *label, const uint8_t *buf, uint32_t bytes, uint32_t maxWords) {
  uint32_t i, wc = bytes / 4u;
  if (wc > maxWords) wc = maxWords;
  WriteStr(label); WriteStr(":");
  for (i = 0u; i < wc; ++i) {
    uint32_t v = (uint32_t)buf[i * 4u] | ((uint32_t)buf[i * 4u + 1u] << 8) |
                 ((uint32_t)buf[i * 4u + 2u] << 16) | ((uint32_t)buf[i * 4u + 3u] << 24);
    if ((i % 8u) == 0u) { WriteStr("\r\n  +"); WriteHex32(i * 4u); WriteStr(": "); }
    WriteHex32(v); WriteStr(" ");
  }
  WriteStr("\r\n");
}

static void DumpAsciiRuns(const char *label, const uint8_t *buf, uint32_t bytes) {
  uint32_t i = 0u;
  WriteStr(label); WriteStr(" STRINGS:\r\n");
  while (i < bytes) {
    uint32_t start = i;
    while (i < bytes && buf[i] >= 0x20u && buf[i] <= 0x7Eu) ++i;
    if (i - start >= 4u) {
      char line[96];
      uint32_t n = i - start, k;
      if (n >= sizeof(line)) n = sizeof(line) - 1u;
      for (k = 0u; k < n; ++k) line[k] = (char)buf[start + k];
      line[n] = 0;
      WriteStr("  +"); WriteHex32(start); WriteStr(": "); WriteStr(line); WriteStr("\r\n");
    }
    if (i == start) ++i;
  }
}

void mainCRTStartup(void) {
  HANDLE h;
  MTK_GEN97MD_TELEMETRY t;
  DWORD ret = 0;
  const char *cmd = GetCommandLineA();
  const char *atArg;

  h = CreateFileA(MTK_GEN97MD_USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    WriteStr("FAIL: cannot open " MTK_GEN97MD_USER_DEVICE_PATH " err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    ExitProcess(1);
  }

  if (FindFlag(cmd, "--dump-tags")) {
    static MTK_GEN97MD_TAG_DUMP td;
    uint32_t i;
    if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_DUMP_TAGS, NULL, 0, &td, sizeof(td), &ret, NULL) &&
        ret >= sizeof(td)) {
      WriteStr("=== LK ccci_tag_mem Dump (pa="); WriteHex32(td.TagPa);
      WriteStr(" ver="); WriteU32(td.TagVersion);
      WriteStr(" tags="); WriteU32(td.TagCount);
      WriteStr(" smem="); WriteU32(td.SmemCount); WriteStr(") ===\r\n");
      for (i = 0u; i < td.TagCount && i < MTK_GEN97MD_MAX_DUMP_TAGS; ++i) {
        WriteStr("  TAG["); WriteU32(i); WriteStr("]: "); WriteStr(td.Tags[i].Name);
        WriteStr(" off="); WriteHex32(td.Tags[i].DataOffset);
        WriteStr(" sz="); WriteHex32(td.Tags[i].DataSize);
        WriteStr(" nxt="); WriteHex32(td.Tags[i].NextOffset);
        WriteStr(" v0="); WriteHex32(td.Tags[i].Val0);
        WriteStr(" v1="); WriteHex32(td.Tags[i].Val1);
        WriteStr("\r\n");
      }
      for (i = 0u; i < td.SmemCount && i < MTK_GEN97MD_MAX_DUMP_SMEM; ++i) {
        WriteStr("  NC_SMEM["); WriteU32(i); WriteStr("]: id="); WriteU32(td.Smem[i].Id);
        WriteStr(" ap="); WriteHex32((uint32_t)td.Smem[i].ApPhy);
        WriteStr(" off="); WriteHex32(td.Smem[i].Offset);
        WriteStr(" sz="); WriteHex32(td.Smem[i].Size);
        WriteStr(" md="); WriteHex32(td.Smem[i].MdPhy);
        WriteStr("\r\n");
      }
    } else {
      WriteStr("WARN: IOCTL_MTK_GEN97MD_DUMP_TAGS err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  }

  if (FindFlag(cmd, "--dump-mem")) {
    static MTK_GEN97MD_MEM_DUMP md;
    if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_DUMP_MEM, NULL, 0, &md, sizeof(md), &ret, NULL) &&
        ret >= sizeof(md)) {
      WriteStr("=== MD1 Memory Dump (ExAp="); WriteHex32(md.ExSmemApPa);
      WriteStr(" ExMd="); WriteHex32(md.ExSmemMdPa);
      WriteStr(" ExSz="); WriteHex32(md.ExSmemSize);
      WriteStr(" ApRtLen="); WriteU32(md.ApRtLen);
      WriteStr(" Remap39C="); WriteHex32(md.Reserved0); WriteStr(") ===\r\n");
      DumpWords("AP_CCIF0_SRAM", md.ApCcifSram, 512u, 128u);
      DumpWords("MD_CCIF0_SRAM", md.MdCcifSram, 512u, 128u);
      DumpWords("EX_SMEM_HEAD", md.ExSmem, 256u, 64u);
      DumpAsciiRuns("EX_SMEM", md.ExSmem, 2048u);
      DumpWords("SMEM16_HEAD", md.Smem16, 128u, 32u);
      DumpAsciiRuns("SMEM16", md.Smem16, 4096u);
      DumpWords("SMEM18_HEAD", md.Smem18, 128u, 32u);
      DumpAsciiRuns("SMEM18", md.Smem18, 4096u);
      DumpAsciiRuns("ERR_TRACE", md.ErrTrace, md.ErrTraceLen);
      DumpWords("MDSS_DBG", md.MdssDbg, 176u, 44u);
      DumpWords("NBTR_EX", md.Nbtr + 0x200u, 1536u, 384u);
      DumpWords("NBTR_HI", md.Nbtr + 0x800u, 1024u, 256u);
      DumpAsciiRuns("NBTR", md.Nbtr, 4096u);
      DumpWords("AP_RT_FULL", md.ApRt, md.ApRtLen <= 1024u ? md.ApRtLen : 1024u, 256u);
      DumpWords("MD_RT_HEAD", md.MdRt, 64u, 16u);
      WriteStr("DPMAIF_STATE: Ready="); WriteU32(md.DpmaifState[0]);
      WriteStr(" Err="); WriteHex32(md.DpmaifState[1]);
      WriteStr(" Irqs="); WriteU32(md.DpmaifState[2]);
      WriteStr(" Tisr="); WriteHex32(md.DpmaifState[3]);
      WriteStr(" Risr="); WriteHex32(md.DpmaifState[4]);
      WriteStr(" WdtIrq="); WriteU32(md.DpmaifState[5]);
      WriteStr("\r\n  AO_MD_DL[0/4]="); WriteHex32(md.DpmaifState[6]); WriteStr("/"); WriteHex32(md.DpmaifState[7]);
      WriteStr(" AO_UL[10/88]="); WriteHex32(md.DpmaifState[8]); WriteStr("/"); WriteHex32(md.DpmaifState[9]);
      WriteStr(" AO_DL[0C]="); WriteHex32(md.DpmaifState[10]);
      WriteStr(" CLK_CFG_13="); WriteHex32(md.DpmaifState[11]);
      WriteStr("\r\n");
    } else {
      WriteStr("WARN: IOCTL_MTK_GEN97MD_DUMP_MEM err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  }

  if (FindFlag(cmd, "--release")) {
    WriteStr("Releasing MT6789 MD1 via EL3 ATF SMC 0xC2000505...\r\n");
    if (!DeviceIoControl(h, IOCTL_MTK_GEN97MD_RELEASE_MODEM, NULL, 0, NULL, 0, &ret, NULL)) {
      WriteStr("WARN: IOCTL_MTK_GEN97MD_RELEASE_MODEM err=");
      WriteU32(GetLastError());
      WriteStr("\r\n");
    }
  }

  atArg = FindFlag(cmd, "--at ");
  if (atArg) {
    MTK_GEN97MD_AT_XFER req, resp;
    uint32_t k = 0u;
    int outerQuoted = 0;
    while (*atArg == ' ') ++atArg;
    if (*atArg == '"') { outerQuoted = 1; ++atArg; }
    while (*atArg && k + 2u < MTK_GEN97MD_AT_MAX_BYTES) {
      char ch = *atArg++;
      /* Allow single-quote stand-in (') for AT double-quotes (") from PowerShell */
      if (ch == '\'') ch = '"';
      req.Data[k++] = ch;
    }
    if (outerQuoted && k > 0u && req.Data[k - 1u] == '"') --k;
    req.Data[k++] = '\r';
    req.Data[k] = 0;
    req.Len = k;
    if (DeviceIoControl(h, IOCTL_MTK_GEN97MD_SEND_AT, &req, sizeof(req), &resp, sizeof(resp), &ret, NULL)) {
      WriteStr("AT_TX: "); WriteStr(req.Data); WriteStr("\r\n");
      WriteStr("AT_RX: "); WriteStr(resp.Len ? resp.Data : "(empty)"); WriteStr("\r\n");
    } else {
      WriteStr("WARN: IOCTL_MTK_GEN97MD_SEND_AT err="); WriteU32(GetLastError()); WriteStr("\r\n");
    }
  }

  if (!DeviceIoControl(h, IOCTL_MTK_GEN97MD_GET_TELEMETRY, NULL, 0, &t, sizeof(t), &ret, NULL) ||
      ret < sizeof(t)) {
    WriteStr("FAIL: IOCTL_MTK_GEN97MD_GET_TELEMETRY err=");
    WriteU32(GetLastError());
    WriteStr("\r\n");
    CloseHandle(h);
    ExitProcess(2);
  }

  WriteStr("=== MediaTek MT6789 Integrated LTE Modem (MbbCx 1.0) Status ===\r\n");
  WriteStr("Running="); WriteU32(t.Running);
  WriteStr(" MMIO="); WriteU32(t.MappedMmioCount);
  WriteStr(" IRQ="); WriteU32(t.ConnectedIrqCount);
  WriteStr(" Adapter="); WriteU32(t.AdapterCreated);
  WriteStr(" DiagStage="); WriteU32(t.DiagStage);
  WriteStr(" LastNT="); WriteHex32(t.LastNtStatus);
  WriteStr("\r\n");

  WriteStr("LK_Handoff: TagPa="); WriteHex32(t.TagPa);
  WriteStr(" TagVer="); WriteU32(t.TagVersion);
  WriteStr(" Tags="); WriteU32(t.TagCount);
  WriteStr(" MKIMG="); WriteHex32(t.MkimgMagic);
  WriteStr(" Name="); WriteStr(t.MkimgName[0] ? t.MkimgName : "(none)");
  WriteStr(" Size="); WriteU32(t.MkimgDsize);
  WriteStr("\r\n");

  WriteStr("SMEM: Rings="); WriteU32(t.RingsReady);
  WriteStr(" NBTR="); WriteHex32(t.NbtrMdPa); WriteStr("/"); WriteHex32(t.NbtrSize);
  WriteStr(" RT_AP="); WriteHex32(t.RuntimeApPa);
  WriteStr(" RT_MD="); WriteHex32(t.RuntimeMdPa);
  WriteStr(" Map="); WriteU32(t.RuntimeMapped);
  WriteStr(" CCISM_AP="); WriteHex32(t.CcismApPa);
  WriteStr(" MD="); WriteHex32(t.CcismMdPa); WriteStr("/"); WriteHex32(t.CcismSize);
  WriteStr("\r\n");

  WriteStr("GPIO_RO: Map="); WriteU32(t.GpioMapped);
  WriteStr(" SIM1_GPIO23="); WriteU32(t.Sim1GpioPin);
  WriteStr(" SIM2_GPIO24="); WriteU32(t.Sim2GpioPin);
  WriteStr("\r\n");

  WriteStr("MD1_FSM: State="); WriteU32(t.FsmState);
  WriteStr(" Released="); WriteU32(t.MdReleased);
  WriteStr(" HS1="); WriteU32(t.Hs1Received);
  WriteStr(" HS2="); WriteU32(t.Hs2Received);
  WriteStr(" RtBytes="); WriteU32(t.Hs1RtBytes);
  WriteStr(" RtFeats="); WriteU32(t.Hs1FeatCount);
  WriteStr(" LastErr="); WriteHex32(t.LastError);
  WriteStr("\r\n");

  WriteStr("MD1_BOOT: CheckDone="); WriteHex32(t.SmcCheckDone);
  WriteStr(" Flags="); WriteHex32(t.SmcCheckFlags[0]); WriteStr(",");
  WriteHex32(t.SmcCheckFlags[1]); WriteStr(","); WriteHex32(t.SmcCheckFlags[2]);
  WriteStr(" Sta0="); WriteHex32(t.SmcBootSta0);
  WriteStr(" Sta1="); WriteHex32(t.SmcBootSta1);
  WriteStr(" Slave="); WriteHex32(t.SmcBootSlave);
  WriteStr(" LetGoRet="); WriteHex32(t.SmcLetGoRet);
  WriteStr(" Cfg300="); WriteHex32(t.Md1Cfg300);
  WriteStr("\r\n");

  WriteStr("MD1_TRACE: NbtrW0/1="); WriteHex32(t.NbtrWord0); WriteStr("/"); WriteHex32(t.NbtrWord1);
  WriteStr(" MdRtW0/1="); WriteHex32(t.MdRtWord0); WriteStr("/"); WriteHex32(t.MdRtWord1);
  WriteStr(" RchSeen="); WriteHex32(t.LastRchSeen);
  WriteStr("\r\n");

  WriteStr("CCIF0: Rch="); WriteHex32(t.ApCcifRchnum);
  WriteStr(" Busy="); WriteHex32(t.ApCcifBusy);
  WriteStr(" IRQs="); WriteU32(t.IrqCount);
  WriteStr(" CTL="); WriteU32(t.CtlRxCount);
  WriteStr(" RPC="); WriteU32(t.RpcRxCount); WriteStr("/"); WriteU32(t.RpcTxCount);
  WriteStr(" FS="); WriteU32(t.FsRxCount); WriteStr("/"); WriteU32(t.FsTxCount);
  WriteStr(" AT="); WriteU32(t.AtTxCount); WriteStr("/"); WriteU32(t.AtRxCount);
  WriteStr(" MBIM="); WriteU32(t.MbimCmdCount);
  WriteStr("\r\n");

  WriteStr("CCIF_OPS: LastCtl="); WriteHex32(t.LastCtlData0); WriteStr("/"); WriteHex32(t.LastCtlData1);
  WriteStr("/ch="); WriteHex32(t.LastCtlCh); WriteStr("/res="); WriteHex32(t.LastCtlRes);
  WriteStr(" RpcOp="); WriteHex32(t.LastRpcOp);
  WriteStr(" RpcUnh="); WriteHex32(t.LastRpcUnhandled);
  WriteStr(" FsOp="); WriteHex32(t.LastFsOp);
  WriteStr("\r\n");

  WriteStr("Q_READABLE: Q0="); WriteU32(t.QReadable[0]);
  WriteStr(" Q1="); WriteU32(t.QReadable[1]);
  WriteStr(" Q2="); WriteU32(t.QReadable[2]);
  WriteStr(" Q3="); WriteU32(t.QReadable[3]);
  WriteStr(" Q4="); WriteU32(t.QReadable[4]);
  WriteStr(" Q5="); WriteU32(t.QReadable[5]);
  WriteStr(" Q6="); WriteU32(t.QReadable[6]);
  WriteStr(" Q8="); WriteU32(t.QReadable[8]);
  WriteStr("\r\n");

  if (FindFlag(cmd, "--diag")) {
    uint32_t fi;
    WriteStr("HS1_MD_FEATURES:");
    for (fi = 0u; fi < 64u; ++fi) {
      if (t.Hs1MdFeatures[fi] != 0u) {
        WriteStr(" ["); WriteU32(fi); WriteStr("]="); WriteHex32(t.Hs1MdFeatures[fi]);
      }
    }
    WriteStr("\r\n");
  }

  WriteStr("SIM: Slot=SIM"); WriteU32((uint32_t)t.ActiveSlot + 1u);
  WriteStr(" State="); WriteStr(SimStateName(t.SimReadyState));
  WriteStr(" RadioHW/SW="); WriteU32(t.HwRadioOn); WriteStr("/"); WriteU32(t.SwRadioOn);
  WriteStr(" Reg="); WriteU32(t.RegState);
  WriteStr(" Class="); WriteHex32(t.DataClass);
  WriteStr(" RSSI="); WriteU32(t.Rssi);
  WriteStr("\r\n");

  WriteStr("SIM_IDs: IMEI="); WriteStr(t.Imei[0] ? t.Imei : "(none)");
  WriteStr(" ICCID="); WriteStr(t.Iccid[0] ? t.Iccid : "(none)");
  WriteStr(" IMSI="); WriteStr(t.Imsi[0] ? t.Imsi : "(none)");
  WriteStr(" Provider="); WriteStr(t.ProviderName[0] ? t.ProviderName : "(none)");
  WriteStr(" ("); WriteStr(t.ProviderId[0] ? t.ProviderId : "-"); WriteStr(")\r\n");

  WriteStr("DPMAIF_DATA: Ready="); WriteU32(t.DpmaifReady);
  WriteStr(" Err="); WriteHex32(t.DpmaifErr);
  WriteStr(" IRQs="); WriteU32(t.DpmaifIrqCount);
  WriteStr(" TX="); WriteU32(t.DpmaifTxPkts); WriteStr("p/"); WriteU32(t.DpmaifTxBytes);
  WriteStr("B(drop="); WriteU32(t.DpmaifTxDrops); WriteStr(")");
  WriteStr(" RX="); WriteU32(t.DpmaifRxPkts); WriteStr("p/"); WriteU32(t.DpmaifRxBytes);
  WriteStr("B(drop="); WriteU32(t.DpmaifRxDrops); WriteStr(")");
  WriteStr(" PIT="); WriteU32(t.DpmaifPitRdIdx); WriteStr("/"); WriteU32(t.DpmaifPitWrIdx);
  WriteStr(" UL="); WriteU32(t.DpmaifUlRidx); WriteStr("/"); WriteU32(t.DpmaifUlWidx);
  WriteStr("\r\n");

  WriteStr("PDN: Active="); WriteU32(t.SessionActive);
  WriteStr(" EIF="); WriteU32(t.PdnTransIntfId);
  WriteStr(" NetIf="); WriteU32(t.PdnNetifId);
  WriteStr(" MTU="); WriteU32(t.PdnMtu);
  WriteStr(" IPv4=");
  if (t.PdnIpv4Valid) {
    WriteU32(t.PdnIpv4[0]); WriteStr("."); WriteU32(t.PdnIpv4[1]); WriteStr(".");
    WriteU32(t.PdnIpv4[2]); WriteStr("."); WriteU32(t.PdnIpv4[3]);
  } else {
    WriteStr("(none)");
  }
  WriteStr(" DNS=");
  if (t.PdnDns1[0] || t.PdnDns1[1] || t.PdnDns1[2] || t.PdnDns1[3]) {
    WriteU32(t.PdnDns1[0]); WriteStr("."); WriteU32(t.PdnDns1[1]); WriteStr(".");
    WriteU32(t.PdnDns1[2]); WriteStr("."); WriteU32(t.PdnDns1[3]);
    if (t.PdnDns2[0] || t.PdnDns2[1] || t.PdnDns2[2] || t.PdnDns2[3]) {
      WriteStr(",");
      WriteU32(t.PdnDns2[0]); WriteStr("."); WriteU32(t.PdnDns2[1]); WriteStr(".");
      WriteU32(t.PdnDns2[2]); WriteStr("."); WriteU32(t.PdnDns2[3]);
    }
  } else {
    WriteStr("(none)");
  }
  WriteStr("\r\n");

  CloseHandle(h);
  ExitProcess(0);
}
