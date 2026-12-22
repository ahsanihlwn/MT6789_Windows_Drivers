/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * mtkcamstat.exe — Freestanding ARM64 Diagnostic & Live Frame Capture Utility
 * for MT6789 ISP 6s Camera Subsystem (\Device\MtkIsp6sCamSys).
 */
#include <windows.h>
#include <stdint.h>
#include "MtkCamIoctl.h"

static void OutStr(const char *s) {
  DWORD n = 0, w = 0;
  while (s[n]) n++;
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}

static void OutU32(uint32_t v) {
  char buf[16];
  int i = 0;
  if (v == 0) { OutStr("0"); return; }
  while (v > 0 && i < 15) { buf[i++] = (char)('0' + (v % 10u)); v /= 10u; }
  while (i > 0) { char c[2] = { buf[--i], 0 }; OutStr(c); }
}

static void OutHex(uint32_t v, int digits) {
  static const char hx[] = "0123456789ABCDEF";
  char buf[12];
  int i;
  buf[0] = '0'; buf[1] = 'x';
  for (i = 0; i < digits; ++i) {
    buf[2 + i] = hx[(v >> ((digits - 1 - i) * 4)) & 0xFu];
  }
  buf[2 + digits] = 0;
  OutStr(buf);
}

static int StrEq(const char *a, const char *b) {
  while (*a && *b) { if (*a != *b) return 0; a++; b++; }
  return (*a == 0 && *b == 0);
}

static uint8_t ClampU8(int32_t v) {
  if (v < 0) return 0u;
  if (v > 255) return 255u;
  return (uint8_t)v;
}

/* Convert NV12 frame -> binary PPM (P6) for immediate visual inspection */
static int SaveNv12AsPpm(const char *path, const uint8_t *nv12, uint32_t w, uint32_t h) {
  HANDLE hf = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  uint8_t *rgb;
  uint32_t y, x;
  char hdr[64];
  int hlen = 0;
  DWORD wr = 0;
  const uint8_t *yPlane = nv12;
  const uint8_t *uvPlane = nv12 + (size_t)w * h;

  if (hf == INVALID_HANDLE_VALUE) return 0;
  rgb = (uint8_t *)VirtualAlloc(NULL, (size_t)w * h * 3u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!rgb) { CloseHandle(hf); return 0; }

  for (y = 0; y < h; ++y) {
    const uint8_t *yr = yPlane + (size_t)y * w;
    const uint8_t *uvr = uvPlane + (size_t)(y >> 1) * w;
    uint8_t *dst = rgb + (size_t)y * w * 3u;
    for (x = 0; x < w; ++x) {
      int32_t c = (int32_t)yr[x] - 16;
      int32_t d = (int32_t)uvr[(x & ~1u)] - 128;
      int32_t e = (int32_t)uvr[(x & ~1u) + 1u] - 128;
      dst[x * 3u + 0u] = ClampU8((298 * c + 409 * e + 128) >> 8);
      dst[x * 3u + 1u] = ClampU8((298 * c - 100 * d - 208 * e + 128) >> 8);
      dst[x * 3u + 2u] = ClampU8((298 * c + 516 * d + 128) >> 8);
    }
  }

  /* Format "P6\n<w> <h>\n255\n" without CRT sprintf */
  hdr[hlen++] = 'P'; hdr[hlen++] = '6'; hdr[hlen++] = '\n';
  {
    char tmp[16]; int t = 0; uint32_t v = w;
    if (v == 0) tmp[t++] = '0'; else while (v) { tmp[t++] = (char)('0' + v % 10u); v /= 10u; }
    while (t > 0) hdr[hlen++] = tmp[--t];
  }
  hdr[hlen++] = ' ';
  {
    char tmp[16]; int t = 0; uint32_t v = h;
    if (v == 0) tmp[t++] = '0'; else while (v) { tmp[t++] = (char)('0' + v % 10u); v /= 10u; }
    while (t > 0) hdr[hlen++] = tmp[--t];
  }
  hdr[hlen++] = '\n'; hdr[hlen++] = '2'; hdr[hlen++] = '5'; hdr[hlen++] = '5'; hdr[hlen++] = '\n';

  WriteFile(hf, hdr, (DWORD)hlen, &wr, NULL);
  WriteFile(hf, rgb, (DWORD)((size_t)w * h * 3u), &wr, NULL);
  VirtualFree(rgb, 0, MEM_RELEASE);
  CloseHandle(hf);
  return 1;
}

static int ParseArgs(char **argv, int maxArgs) {
  char *cmd = GetCommandLineA();
  int argc = 0;
  while (*cmd && argc < maxArgs) {
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    if (!*cmd) break;
    if (*cmd == '"') {
      cmd++;
      argv[argc++] = cmd;
      while (*cmd && *cmd != '"') cmd++;
      if (*cmd == '"') *cmd++ = 0;
    } else {
      argv[argc++] = cmd;
      while (*cmd && *cmd != ' ' && *cmd != '\t') cmd++;
      if (*cmd) *cmd++ = 0;
    }
  }
  return argc;
}

void mainCRTStartup(void) {
  char *argv[8];
  int argc = ParseArgs(argv, 8);
  HANDLE h = CreateFileA(MTK_CAM_USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  DWORD ret = 0;

  if (h == INVALID_HANDLE_VALUE) {
    OutStr("ERR: Cannot open " MTK_CAM_USER_DEVICE_PATH " (GetLastError=");
    OutU32(GetLastError());
    OutStr(")\r\n");
    ExitProcess(1);
  }

  if (argc <= 1 || StrEq(argv[1], "--status")) {
    MTK_CAM_STATUS_INFO st;
    if (!DeviceIoControl(h, IOCTL_MTK_CAM_GET_STATUS, NULL, 0, &st, sizeof(st), &ret, NULL)) {
      OutStr("ERR: GET_STATUS failed err="); OutU32(GetLastError()); OutStr("\r\n");
      CloseHandle(h); ExitProcess(2);
    }
    OutStr("MTK_CAM_STATUS HwReady="); OutU32(st.HwReady);
    OutStr(" Facp="); OutU32(st.FacpVerified);
    OutStr(" BtProxy="); OutU32(st.BtProxyReachable);
    OutStr(" Mmio="); OutU32(st.MappedMmioCount);
    OutStr(" DmaPA="); OutHex(st.DmaPhysAddr, 8);
    OutStr(" DmaMB="); OutU32(st.DmaSizeBytes / (1024u * 1024u));
    OutStr(" PwrSta="); OutHex(st.PwrStatus, 8);
    OutStr(" CamCon="); OutHex(st.CamPwrCon, 8);
    OutStr(" CgCon="); OutHex(st.CamsysCgCon, 8);
    OutStr(" ImpS="); OutHex(st.ImpIicWrapSCgSta, 4);
    OutStr(" ProxyNT="); OutHex(st.LastProxyOpenNt, 8); OutStr("/"); OutHex(st.LastProxyCallNt, 8);
    OutStr("\r\n  Rear(HI1333)="); OutU32(st.SlotPresent[0]); OutStr(" id="); OutHex(st.SlotChipId[0], 4);
    OutStr(" Front(S5K4HAYX)="); OutU32(st.SlotPresent[1]); OutStr(" id="); OutHex(st.SlotChipId[1], 4);
    OutStr(" I2cOk/Err="); OutU32(st.I2cTxOk); OutStr("/"); OutU32(st.I2cTxErr);
    OutStr(" Cap/Tmo="); OutU32(st.FramesCaptured); OutStr("/"); OutU32(st.FramesTimeout);
    OutStr(" AvOk/Fail="); OutU32(st.AvStreamFramesDelivered); OutStr("/"); OutU32(st.AvStreamFramesFailed);
    OutStr(" LastInt="); OutHex(st.LastIntStatus, 8);
    OutStr(" TgFrm="); OutHex(st.LastTgFrmSize, 8);
    OutStr(" CamMuxChk="); OutHex(st.LastCamMuxChk, 8);
    OutStr("\r\n");
  } else if (StrEq(argv[1], "--probe")) {
    MTK_CAM_PROBE_RESULT pr;
    if (!DeviceIoControl(h, IOCTL_MTK_CAM_PROBE_SENSORS, NULL, 0, &pr, sizeof(pr), &ret, NULL)) {
      OutStr("ERR: PROBE_SENSORS failed err="); OutU32(GetLastError()); OutStr("\r\n");
      CloseHandle(h); ExitProcess(3);
    }
    OutStr("MTK_CAM_PROBE RearOk="); OutU32(pr.RearOk);
    OutStr(" RearID="); OutHex(pr.RearChipId, 4);
    OutStr("(exp="); OutHex(pr.RearExpected, 4); OutStr(")");
    OutStr(" FrontOk="); OutU32(pr.FrontOk);
    OutStr(" FrontID="); OutHex(pr.FrontChipId, 4);
    OutStr("(exp="); OutHex(pr.FrontExpected, 4); OutStr(")");
    OutStr(" I2cOk/Err="); OutU32(pr.I2cTxOk); OutStr("/"); OutU32(pr.I2cTxErr);
    OutStr(" PwrSta="); OutHex(pr.PwrStatus, 8);
    OutStr(" CamCon="); OutHex(pr.CamPwrCon, 8);
    OutStr("\r\n");
  } else if (StrEq(argv[1], "--debug")) {
    MTK_CAM_DEBUG_REGS_INFO dr;
    int i;
    if (!DeviceIoControl(h, IOCTL_MTK_CAM_DEBUG_REGS, NULL, 0, &dr, sizeof(dr), &ret, NULL)) {
      OutStr("ERR: DEBUG_REGS failed err="); OutU32(GetLastError()); OutStr("\r\n");
      CloseHandle(h); ExitProcess(4);
    }
    OutStr("MTK_CAM_REGS CG="); OutHex(dr.CamsysCgCon, 8);
    OutStr(" LARB13_0="); OutHex(dr.Larb13NonSec0, 8);
    OutStr(" TOP_MUX0="); OutHex(dr.SeninfTopMuxCtrl0, 8);
    OutStr(" CAM_MUX_EN="); OutHex(dr.SeninfCamMuxEn, 8);
    OutStr("\r\n  CAMSV2 Mod="); OutHex(dr.Camsv2ModEn, 8);
    OutStr(" Int="); OutHex(dr.Camsv2IntSta, 8);
    OutStr(" TgFrm="); OutHex(dr.Camsv2TgFrmSize, 8);
    OutStr(" Fbc2="); OutHex(dr.Camsv2FbcCtl2, 8);
    OutStr("\r\n  CAMSV3 Mod="); OutHex(dr.Camsv3ModEn, 8);
    OutStr(" Int="); OutHex(dr.Camsv3IntSta, 8);
    OutStr(" TgFrm="); OutHex(dr.Camsv3TgFrmSize, 8);
    OutStr(" Fbc2="); OutHex(dr.Camsv3FbcCtl2, 8);
    OutStr("\r\n  CSI0_DPHY="); OutHex(dr.Csi0DphySta, 8);
    OutStr(" CSI1_DPHY="); OutHex(dr.Csi1DphySta, 8);
    OutStr(" MUX_CHK[3..10]=");
    for (i = 0; i < 8; ++i) { OutHex(dr.SeninfCamMuxChk[i], 8); OutStr(" "); }
    OutStr("\r\n");
  } else if (StrEq(argv[1], "--test-pattern") || StrEq(argv[1], "--capture")) {
    MTK_CAM_CAPTURE_REQ req;
    const char *outPath = NULL;
    uint32_t outW = 640u, outH = 480u;
    uint32_t payloadBytes = outW * outH * 3u / 2u;
    uint32_t bufSize = (uint32_t)sizeof(MTK_CAM_CAPTURE_RESP) + payloadBytes;
    uint8_t *buf;
    MTK_CAM_CAPTURE_RESP *resp;

    req.OutWidth = outW;
    req.OutHeight = outH;
    req.Format = MTK_CAM_FMT_NV12;
    req.TimeoutMs = 1500u;
    req.WarmupFrames = 2u;

    if (StrEq(argv[1], "--test-pattern")) {
      req.Mode = MTK_CAM_MODE_TEST_PATTERN;
      req.WarmupFrames = 1u;
      if (argc >= 3) outPath = argv[2];
    } else {
      if (argc >= 3 && StrEq(argv[2], "front")) {
        req.Mode = MTK_CAM_MODE_FRONT;
      } else {
        req.Mode = MTK_CAM_MODE_REAR;
      }
      if (argc >= 4) outPath = argv[3];
    }

    buf = (uint8_t *)VirtualAlloc(NULL, bufSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { OutStr("ERR: OOM\r\n"); CloseHandle(h); ExitProcess(5); }

    if (!DeviceIoControl(h, IOCTL_MTK_CAM_CAPTURE_FRAME, &req, sizeof(req), buf, bufSize, &ret, NULL)) {
      OutStr("ERR: CAPTURE_FRAME failed err="); OutU32(GetLastError()); OutStr("\r\n");
      VirtualFree(buf, 0, MEM_RELEASE); CloseHandle(h); ExitProcess(6);
    }

    resp = (MTK_CAM_CAPTURE_RESP *)buf;
    OutStr("MTK_CAM_CAPTURE Ok="); OutU32(resp->CaptureOk);
    OutStr(" Mode="); OutU32(resp->Mode);
    OutStr(" Src="); OutU32(resp->SrcWidth); OutStr("x"); OutU32(resp->SrcHeight);
    OutStr(" Dst="); OutU32(resp->DstWidth); OutStr("x"); OutU32(resp->DstHeight);
    OutStr(" Int="); OutHex(resp->LastIntStatus, 8);
    OutStr(" TgFrm="); OutHex(resp->LastTgFrmSize, 8);
    OutStr(" MuxChk="); OutHex(resp->LastCamMuxChk, 8);
    OutStr(" RawNZ="); OutU32(resp->RawNonZeroBytes); OutStr("/"); OutU32(resp->RawSampleBytes);
    OutStr(" Raw=["); OutU32(resp->RawMin); OutStr(".."); OutU32(resp->RawMax);
    OutStr(" avg="); OutU32(resp->RawAvg); OutStr("]");
    OutStr(" Y=["); OutU32(resp->YMin); OutStr(".."); OutU32(resp->YMax);
    OutStr(" avg="); OutU32(resp->YAvg); OutStr("]\r\n");

    if (outPath && resp->PayloadBytes == payloadBytes) {
      if (SaveNv12AsPpm(outPath, (const uint8_t *)(resp + 1), resp->DstWidth, resp->DstHeight)) {
        OutStr("SAVED_PPM="); OutStr(outPath); OutStr("\r\n");
      } else {
        OutStr("ERR: SaveNv12AsPpm failed\r\n");
      }
    }
    VirtualFree(buf, 0, MEM_RELEASE);
  } else {
    OutStr("Usage: mtkcamstat.exe [--status | --probe | --debug | --test-pattern [out.ppm] | --capture rear|front [out.ppm]]\r\n");
  }

  CloseHandle(h);
  ExitProcess(0);
}
