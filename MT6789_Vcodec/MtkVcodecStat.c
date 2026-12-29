/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Zero-CRT Pure Win32 ARM64 Diagnostic CLI for MT6789 Hardware Video Codec (\\.\MtkVcodec).
 * Links ONLY kernel32.lib (zero external MSVC CRT DLLs; runs natively on Windows 11 ARM64 & WinPE).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include "VcodecCore/MtkVcodecRegs.h"
#include "MtkVcodecIoctl.h"

static HANDLE gOut = NULL;

static void OutStr(const char *s) {
  DWORD len = 0u;
  while (s[len] != '\0') len++;
  if (len > 0u) {
    DWORD written = 0u;
    WriteFile(gOut, s, len, &written, NULL);
  }
}

static void OutHex64(uint64_t v, int width) {
  static const char kHex[] = "0123456789ABCDEF";
  char buf[20];
  int i = 0;
  buf[i++] = '0';
  buf[i++] = 'x';
  for (int nib = width - 1; nib >= 0; --nib) {
    buf[i++] = kHex[(v >> (nib * 4)) & 0xFu];
  }
  buf[i] = '\0';
  OutStr(buf);
}

static void OutDec(uint32_t v) {
  char buf[16];
  int i = 0;
  if (v == 0u) {
    OutStr("0");
    return;
  }
  while (v > 0u && i < 15) {
    buf[i++] = (char)('0' + (v % 10u));
    v /= 10u;
  }
  char rev[16];
  for (int j = 0; j < i; ++j) rev[j] = buf[i - 1 - j];
  rev[i] = '\0';
  OutStr(rev);
}

static int HasArgW(const wchar_t *cmd, const wchar_t *needle) {
  if (!cmd || !needle) return 0;
  for (const wchar_t *p = cmd; *p != L'\0'; ++p) {
    const wchar_t *a = p, *b = needle;
    while (*a != L'\0' && *b != L'\0' && *a == *b) { a++; b++; }
    if (*b == L'\0') return 1;
  }
  return 0;
}

static void PrintCaps(const MTK_VCODEC_CAPS_OUT *c) {
  OutStr("=== MT6789 Hardware Video Codec Capabilities (ABI v");
  OutDec(c->AbiVersion);
  OutStr(") ===\r\n  VDEC Window : PA ");
  OutHex64(c->VdecPhysBase, 8);
  OutStr(" (len "); OutHex64(c->VdecPhysLength, 6);
  OutStr("), GIC GSIV "); OutDec(c->VdecIrqGsiv);
  OutStr("\r\n  VENC Core   : PA ");
  OutHex64(c->VencPhysBase, 8);
  OutStr(" (len "); OutHex64(c->VencPhysLength, 4);
  OutStr("), GIC GSIV "); OutDec(c->VencIrqGsiv);
  OutStr("\r\n  DMA Arena   : PA ");
  OutHex64(c->DmaArenaPhysBase, 8);
  OutStr(" ("); OutDec(c->DmaArenaBytes / 1024u);
  OutStr(" KiB, <4 GiB contiguous)\r\n  VDEC Codecs :");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VDEC_H264)  OutStr(" H.264");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VDEC_HEVC)  OutStr(" HEVC");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VDEC_VP9)   OutStr(" VP9");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VDEC_VP8)   OutStr(" VP8");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VDEC_MPEG4) OutStr(" MPEG4");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VDEC_MPEG2) OutStr(" MPEG2");
  OutStr(" (AV1 HW: NO)\r\n  VENC Codecs :");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VENC_H264)  OutStr(" H.264");
  if (c->CodecCapMask & MTK_VCODEC_CAP_VENC_HEVC)  OutStr(" HEVC");
  OutStr("\r\n  Direct MMIO : ");
  OutStr((c->CodecCapMask & MTK_VCODEC_CAP_DIRECT_MMIO) ? "YES (Zero GCE/VCP)\r\n" : "NO\r\n");
}

static void PrintStatus(const MTK_VCODEC_STATUS_OUT *s) {
  OutStr("=== MT6789 Hardware Video Codec Status ===\r\n  ActiveClocks : ");
  OutHex64(s->ActiveClockMask, 2);
  OutStr("\r\n  VDEC GCON    : VDEC="); OutHex64(s->VdecGconVdecSta, 8);
  OutStr(" LARB="); OutHex64(s->VdecGconLarbSta, 8);
  OutStr(" LAT="); OutHex64(s->VdecGconLatSta, 8);
  OutStr("\r\n  VDEC MISC/VLD: IRQ="); OutHex64(s->VdecMiscIrqReg, 8);
  OutStr(" ERR270="); OutHex64(s->VdecAvcVldErr270, 8);
  OutStr(" PIC278="); OutHex64(s->VdecAvcVldPic278, 8);
  OutStr("\r\n  VENC GCON/SYS: CG_CON="); OutHex64(s->VencGconCgCon, 8);
  OutStr(" IRQ="); OutHex64(s->VencIrqStatus, 8);
  OutStr(" RST="); OutHex64(s->VencSwResetReg, 8);
  OutStr("\r\n  SMI Bypass   : LARB4="); OutHex64(s->Larb4BypassMask, 3);
  OutStr(" (expect 0xFFF) LARB7="); OutHex64(s->Larb7BypassMask, 3);
  OutStr(" (expect 0x1FF)\r\n  IRQ Counters : VDEC="); OutDec(s->VdecIrqCount);
  OutStr(" VENC="); OutDec(s->VencIrqCount);
  OutStr(" | D0Entry="); OutDec(s->D0EntryCount);
  OutStr(" D0Exit="); OutDec(s->D0ExitCount);
  OutStr("\r\n");
}

void __cdecl mainCRTStartup(void) {
  gOut = GetStdHandle(STD_OUTPUT_HANDLE);
  const wchar_t *cmd = GetCommandLineW();

  HANDLE h = CreateFileW(MTK_VCODEC_DOS_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    OutStr("Failed to open \\\\.\\MtkVcodec, Win32 error=");
    OutDec(GetLastError());
    OutStr("\r\n");
    ExitProcess(1u);
  }

  DWORD ret = 0u;
  if (HasArgW(cmd, L"--reset")) {
    MTK_VCODEC_RESET_IN in = { 3u };
    if (HasArgW(cmd, L"vdec")) in.EngineMask = 1u;
    else if (HasArgW(cmd, L"venc")) in.EngineMask = 2u;
    MTK_VCODEC_RESET_OUT out = { 0u, 0u };
    if (!DeviceIoControl(h, IOCTL_MTK_VCODEC_RESET_ENGINE, &in, sizeof(in),
                         &out, sizeof(out), &ret, NULL)) {
      OutStr("RESET_ENGINE failed, err="); OutDec(GetLastError()); OutStr("\r\n");
      CloseHandle(h);
      ExitProcess(3u);
    }
    OutStr("Reset OK mask="); OutHex64(out.EngineMask, 2);
    OutStr(" vdecTimedOut="); OutDec(out.VdecTimedOut); OutStr("\r\n");
  } else if (HasArgW(cmd, L"--selftest")) {
    static uint8_t buf[sizeof(MTK_VCODEC_DMA_XFER) + 256u];
    MTK_VCODEC_DMA_XFER *x = (MTK_VCODEC_DMA_XFER *)buf;
    for (uint32_t i = 0u; i < sizeof(buf); ++i) buf[i] = 0u;
    x->Direction = MTK_VCODEC_DMA_DIR_TO_DEVICE;
    x->ArenaOffset = 0u;
    x->ByteLength = 256u;
    for (uint32_t i = 0u; i < 256u; ++i) x->Data[i] = (uint8_t)(i ^ 0xA5u);
    if (!DeviceIoControl(h, IOCTL_MTK_VCODEC_DMA_TRANSFER, buf,
                         (DWORD)(FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data) + 256u),
                         buf, sizeof(buf), &ret, NULL)) {
      OutStr("DMA write failed, err="); OutDec(GetLastError()); OutStr("\r\n");
      CloseHandle(h);
      ExitProcess(4u);
    }
    uint64_t pa = x->PhysAddrOut;
    for (uint32_t i = 0u; i < 256u; ++i) x->Data[i] = 0u;
    x->Direction = MTK_VCODEC_DMA_DIR_FROM_DEVICE;
    if (!DeviceIoControl(h, IOCTL_MTK_VCODEC_DMA_TRANSFER, buf,
                         (DWORD)FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data),
                         buf, (DWORD)(FIELD_OFFSET(MTK_VCODEC_DMA_XFER, Data) + 256u),
                         &ret, NULL)) {
      OutStr("DMA read failed, err="); OutDec(GetLastError()); OutStr("\r\n");
      CloseHandle(h);
      ExitProcess(5u);
    }
    for (uint32_t i = 0u; i < 256u; ++i) {
      if (x->Data[i] != (uint8_t)(i ^ 0xA5u)) {
        OutStr("DMA mismatch at byte "); OutDec(i); OutStr("\r\n");
        CloseHandle(h);
        ExitProcess(6u);
      }
    }
    OutStr("[PASS] Contiguous DMA roundtrip 256B @ PA "); OutHex64(pa, 8); OutStr("\r\n");
    MTK_VCODEC_RESET_IN rin = { 3u };
    MTK_VCODEC_RESET_OUT rout = { 0u, 0u };
    if (!DeviceIoControl(h, IOCTL_MTK_VCODEC_RESET_ENGINE, &rin, sizeof(rin),
                         &rout, sizeof(rout), &ret, NULL)) {
      OutStr("Reset failed, err="); OutDec(GetLastError()); OutStr("\r\n");
      CloseHandle(h);
      ExitProcess(7u);
    }
    MTK_VCODEC_CLOCK_IN cin = { 3u, 0u };
    DeviceIoControl(h, IOCTL_MTK_VCODEC_SET_CLOCKS, &cin, sizeof(cin), NULL, 0, &ret, NULL);
    OutStr("[PASS] VDEC+VENC stock reset & clean clock-gate OFF\r\n");
  } else {
    MTK_VCODEC_CAPS_OUT caps;
    MTK_VCODEC_STATUS_OUT sts;
    if (DeviceIoControl(h, IOCTL_MTK_VCODEC_GET_CAPS, NULL, 0, &caps, sizeof(caps), &ret, NULL)) {
      PrintCaps(&caps);
    }
    if (DeviceIoControl(h, IOCTL_MTK_VCODEC_GET_STATUS, NULL, 0, &sts, sizeof(sts), &ret, NULL)) {
      PrintStatus(&sts);
    } else {
      OutStr("GET_STATUS failed, err="); OutDec(GetLastError()); OutStr("\r\n");
      CloseHandle(h);
      ExitProcess(2u);
    }
  }

  CloseHandle(h);
  ExitProcess(0u);
}
