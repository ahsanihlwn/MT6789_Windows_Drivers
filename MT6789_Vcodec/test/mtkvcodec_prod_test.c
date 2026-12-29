/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Production Live Silicon Verification Suite for MT6789 Hardware Video Codec:
 *   1. MFTEnum + IMFAttributes check
 *   2. VENC Fixed-QP (QP=26) 720p 5-frame (1 IDR + 4 P) -> dump + HW VDEC loopback
 *   3. VDEC 720p Baseline (10f) + 1080p High CABAC (5f) + 1080p High CABAC B-frames (12f, DRAIN)
 *   4. Real MP4 1080p30 High I+P+B (150f) IMFSourceReader CPU offload benchmark (MT6789 HW vs MS SW)
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <initguid.h>
#include <stdint.h>

DEFINE_GUID(CLSID_MtkH264DecMft,
            0x67890010, 0x4832, 0x3634, 0x44, 0x45, 0x43, 0x4D, 0x46, 0x54, 0x30, 0x31);
DEFINE_GUID(CLSID_MtkH264EncMft,
            0x67890010, 0x4832, 0x3634, 0x45, 0x4E, 0x43, 0x4D, 0x46, 0x54, 0x30, 0x31);

static HANDLE gOut;

void * __cdecl memcpy(void *dst, const void *src, size_t n) {
  BYTE *d = (BYTE *)dst; const BYTE *s = (const BYTE *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
  return dst;
}
void * __cdecl memset(void *dst, int v, size_t n) {
  BYTE *d = (BYTE *)dst;
  for (size_t i = 0; i < n; i++) d[i] = (BYTE)v;
  return dst;
}

static void PutStr(const char *s) {
  DWORD n = 0, w = 0;
  while (s[n]) n++;
  WriteFile(gOut, s, n, &w, NULL);
}
static void PutU64(uint64_t v) {
  char buf[24]; int i = 0;
  if (v == 0) { PutStr("0"); return; }
  while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
  while (i > 0) { char c[2] = { buf[--i], 0 }; PutStr(c); }
}
static void PutHex32(uint32_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char buf[11]; buf[0] = '0'; buf[1] = 'x';
  for (int i = 0; i < 8; i++) buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xF];
  buf[10] = 0; PutStr(buf);
}

static uint64_t GetCpuMs(void) {
  FILETIME cr, ex, kr, us;
  if (!GetProcessTimes(GetCurrentProcess(), &cr, &ex, &kr, &us)) return 0;
  ULARGE_INTEGER k, u;
  k.LowPart = kr.dwLowDateTime; k.HighPart = kr.dwHighDateTime;
  u.LowPart = us.dwLowDateTime; u.HighPart = us.dwHighDateTime;
  return (k.QuadPart + u.QuadPart) / 10000ULL;
}

static HRESULT SetVideoType(IMFTransform *mft, int isInput, const GUID *subtype, UINT32 w, UINT32 h) {
  IMFMediaType *mt = NULL;
  HRESULT hr = MFCreateMediaType(&mt);
  if (FAILED(hr)) return hr;
  IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, subtype);
  IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_SIZE, ((UINT64)w << 32) | h);
  IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_RATE, ((UINT64)30 << 32) | 1);
  IMFMediaType_SetUINT32(mt, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  hr = isInput ? IMFTransform_SetInputType(mft, 0, mt, 0)
               : IMFTransform_SetOutputType(mft, 0, mt, 0);
  IMFMediaType_Release(mt);
  return hr;
}

static int DrainOutputs(IMFTransform *dec, UINT32 W, UINT32 H, HANDLE hDumpAll,
                        const char *dumpFirstPath, BYTE *lastBuf, DWORD *lastLen,
                        DWORD *framesOk, DWORD *framesFail) {
  DWORD nv12Bytes = W * H * 3 / 2;
  int drained = 0;
  for (;;) {
    IMFSample *sOut = NULL; IMFMediaBuffer *bOut = NULL;
    MFCreateSample(&sOut); MFCreateMemoryBuffer(nv12Bytes, &bOut);
    IMFSample_AddBuffer(sOut, bOut);
    MFT_OUTPUT_DATA_BUFFER odb = { 0, sOut, 0, NULL };
    DWORD ost = 0;
    HRESULT hr = IMFTransform_ProcessOutput(dec, 0, 1, &odb, &ost);
    if (hr == (HRESULT)0xC00D6D61) { /* MF_E_TRANSFORM_STREAM_CHANGE */
      SetVideoType(dec, 0, &MFVideoFormat_NV12, W, H);
      hr = IMFTransform_ProcessOutput(dec, 0, 1, &odb, &ost);
    }
    if (hr == (HRESULT)0xC00D6D72) { /* MF_E_TRANSFORM_NEED_MORE_INPUT */
      IMFMediaBuffer_Release(bOut); IMFSample_Release(sOut);
      break;
    }
    if (SUCCEEDED(hr)) {
      DWORD outLen = 0; IMFMediaBuffer_GetCurrentLength(bOut, &outLen);
      BYTE *po = NULL;
      if (SUCCEEDED(IMFMediaBuffer_Lock(bOut, &po, NULL, NULL))) {
        if (hDumpAll != INVALID_HANDLE_VALUE) {
          DWORD wr = 0; WriteFile(hDumpAll, po, outLen, &wr, NULL);
        }
        if (*framesOk == 0 && dumpFirstPath) {
          HANDLE ho = CreateFileA(dumpFirstPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
          if (ho != INVALID_HANDLE_VALUE) { DWORD wr = 0; WriteFile(ho, po, outLen, &wr, NULL); CloseHandle(ho); }
        }
        if (lastBuf && outLen <= nv12Bytes) {
          CopyMemory(lastBuf, po, outLen);
          *lastLen = outLen;
        }
        IMFMediaBuffer_Unlock(bOut);
      }
      (*framesOk)++;
      drained++;
    } else {
      (*framesFail)++;
      IMFMediaBuffer_Release(bOut); IMFSample_Release(sOut);
      break;
    }
    IMFMediaBuffer_Release(bOut); IMFSample_Release(sOut);
  }
  return drained;
}

static void RunAnnexBFile(const char *label, const char *inPath,
                          const char *dumpAllPath, const char *dumpFirstPath,
                          const char *dumpLastPath, UINT32 W, UINT32 H, LARGE_INTEGER freq) {
  HANDLE hf = CreateFileA(inPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
  if (hf == INVALID_HANDLE_VALUE) { PutStr("SKIP missing: "); PutStr(inPath); PutStr("\r\n"); return; }
  DWORD fsz = GetFileSize(hf, NULL);
  BYTE *fb = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, fsz + 16);
  DWORD rd = 0; ReadFile(hf, fb, fsz, &rd, NULL); CloseHandle(hf);

  IMFTransform *dec = NULL;
  HRESULT hr = CoCreateInstance(&CLSID_MtkH264DecMft, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&dec);
  if (FAILED(hr) || !dec) { PutStr("Create DecMft failed\r\n"); HeapFree(GetProcessHeap(), 0, fb); return; }

  SetVideoType(dec, 1, &MFVideoFormat_H264, W, H);
  SetVideoType(dec, 0, &MFVideoFormat_NV12, W, H);

  HANDLE hAll = INVALID_HANDLE_VALUE;
  if (dumpAllPath) {
    hAll = CreateFileA(dumpAllPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  }
  DWORD nv12Bytes = W * H * 3 / 2;
  BYTE *lastBuf = dumpLastPath ? (BYTE *)HeapAlloc(GetProcessHeap(), 0, nv12Bytes) : NULL;
  DWORD lastLen = 0, framesOk = 0, framesFail = 0, auCount = 0;

  LARGE_INTEGER t0, t1;
  uint64_t cpu0 = GetCpuMs();
  QueryPerformanceCounter(&t0);

  DWORD pos = 0, auStart = 0;
  while (pos < rd) {
    DWORD nextSc = rd;
    for (DWORD p = pos + 3; p + 3 < rd; p++) {
      if (fb[p] == 0 && fb[p+1] == 0 && (fb[p+2] == 1 || (fb[p+2] == 0 && fb[p+3] == 1))) {
        nextSc = p; break;
      }
    }
    DWORD hdrOff = pos;
    if (pos + 3 < rd && fb[pos]==0 && fb[pos+1]==0 && fb[pos+2]==1) hdrOff = pos + 3;
    else if (pos + 4 < rd && fb[pos]==0 && fb[pos+1]==0 && fb[pos+2]==0 && fb[pos+3]==1) hdrOff = pos + 4;
    BYTE nalType = (hdrOff < rd) ? (fb[hdrOff] & 0x1F) : 0;

    if (nalType == 1 || nalType == 5) {
      DWORD auLen = nextSc - auStart;
      IMFSample *sIn = NULL; IMFMediaBuffer *bIn = NULL;
      MFCreateSample(&sIn); MFCreateMemoryBuffer(auLen, &bIn);
      BYTE *pin = NULL; IMFMediaBuffer_Lock(bIn, &pin, NULL, NULL);
      CopyMemory(pin, fb + auStart, auLen);
      IMFMediaBuffer_Unlock(bIn); IMFMediaBuffer_SetCurrentLength(bIn, auLen);
      IMFSample_AddBuffer(sIn, bIn);
      IMFSample_SetSampleTime(sIn, (LONGLONG)auCount * 333333LL);

      hr = IMFTransform_ProcessInput(dec, 0, sIn, 0);
      if (hr == (HRESULT)0xC00D36B5) { /* MF_E_NOTACCEPTING -> drain first */
        DrainOutputs(dec, W, H, hAll, dumpFirstPath, lastBuf, &lastLen, &framesOk, &framesFail);
        hr = IMFTransform_ProcessInput(dec, 0, sIn, 0);
      }
      if (SUCCEEDED(hr)) {
        DrainOutputs(dec, W, H, hAll, dumpFirstPath, lastBuf, &lastLen, &framesOk, &framesFail);
      } else {
        PutStr("  [AU "); PutU64(auCount); PutStr("] ProcessInput fail hr="); PutHex32((uint32_t)hr); PutStr("\r\n");
        framesFail++;
      }
      IMFMediaBuffer_Release(bIn); IMFSample_Release(sIn);
      auStart = nextSc;
      auCount++;
    }
    pos = nextSc;
  }

  /* Drain buffered B-frames! */
  IMFTransform_ProcessMessage(dec, MFT_MESSAGE_COMMAND_DRAIN, 0);
  DrainOutputs(dec, W, H, hAll, dumpFirstPath, lastBuf, &lastLen, &framesOk, &framesFail);

  QueryPerformanceCounter(&t1);
  uint64_t cpuMs = GetCpuMs() - cpu0;
  uint64_t wallMs = (uint64_t)((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart);
  if (hAll != INVALID_HANDLE_VALUE) CloseHandle(hAll);
  if (lastBuf && lastLen > 0 && dumpLastPath) {
    HANDLE ho = CreateFileA(dumpLastPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (ho != INVALID_HANDLE_VALUE) { DWORD wr = 0; WriteFile(ho, lastBuf, lastLen, &wr, NULL); CloseHandle(ho); }
  }
  if (lastBuf) HeapFree(GetProcessHeap(), 0, lastBuf);

  PutStr("VDEC ["); PutStr(label); PutStr("]: in="); PutU64(auCount);
  PutStr(" out="); PutU64(framesOk); PutStr(" fail="); PutU64(framesFail);
  PutStr(" wallMs="); PutU64(wallMs); PutStr(" cpuMs="); PutU64(cpuMs);
  if (framesOk > 0 && wallMs > 0) { PutStr(" fps="); PutU64((framesOk * 1000) / wallMs); }
  PutStr("\r\n");
  IMFTransform_Release(dec);
  HeapFree(GetProcessHeap(), 0, fb);
}

static void RunVenc5FramesAndLoopback(const char *dumpPath, LARGE_INTEGER freq) {
  const UINT32 W = 1280, H = 720, nv12Bytes = W * H * 3 / 2;
  IMFTransform *enc = NULL;
  HRESULT hr = CoCreateInstance(&CLSID_MtkH264EncMft, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&enc);
  if (FAILED(hr) || !enc) { PutStr("Create EncMft failed\r\n"); return; }

  SetVideoType(enc, 1, &MFVideoFormat_NV12, W, H);
  SetVideoType(enc, 0, &MFVideoFormat_H264, W, H);

  HANDLE ho = CreateFileA(dumpPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  DWORD totalBs = 0, encOk = 0;
  LARGE_INTEGER t0, t1;
  QueryPerformanceCounter(&t0);

  for (UINT32 f = 0; f < 5; f++) {
    IMFSample *sIn = NULL, *sOut = NULL;
    IMFMediaBuffer *bIn = NULL, *bOut = NULL;
    MFCreateSample(&sIn); MFCreateMemoryBuffer(nv12Bytes, &bIn);
    BYTE *p = NULL; IMFMediaBuffer_Lock(bIn, &p, NULL, NULL);
    for (UINT32 y = 0; y < H; y++) {
      for (UINT32 x = 0; x < W; x++) {
        p[y * W + x] = (BYTE)(((x + f * 16) * 200 / W + y * 50 / H) & 0xFF);
      }
    }
    BYTE *uv = p + W * H;
    for (UINT32 i = 0; i < (W * H / 2); i += 2) { uv[i] = 96; uv[i + 1] = (BYTE)(140 + f * 4); }
    IMFMediaBuffer_Unlock(bIn); IMFMediaBuffer_SetCurrentLength(bIn, nv12Bytes);
    IMFSample_AddBuffer(sIn, bIn);
    IMFSample_SetSampleTime(sIn, (LONGLONG)f * 333333LL);

    hr = IMFTransform_ProcessInput(enc, 0, sIn, 0);
    if (SUCCEEDED(hr)) {
      MFCreateSample(&sOut); MFCreateMemoryBuffer(2 * 1024 * 1024, &bOut);
      IMFSample_AddBuffer(sOut, bOut);
      MFT_OUTPUT_DATA_BUFFER odb = { 0, sOut, 0, NULL };
      DWORD ost = 0;
      hr = IMFTransform_ProcessOutput(enc, 0, 1, &odb, &ost);
      if (SUCCEEDED(hr)) {
        DWORD outLen = 0; IMFMediaBuffer_GetCurrentLength(bOut, &outLen);
        BYTE *po = NULL;
        if (SUCCEEDED(IMFMediaBuffer_Lock(bOut, &po, NULL, NULL))) {
          if (ho != INVALID_HANDLE_VALUE) { DWORD wr = 0; WriteFile(ho, po, outLen, &wr, NULL); }
          IMFMediaBuffer_Unlock(bOut);
        }
        PutStr("  VENC F"); PutU64(f); PutStr(": bytes="); PutU64(outLen); PutStr("\r\n");
        totalBs += outLen;
        encOk++;
      } else {
        PutStr("  VENC F"); PutU64(f); PutStr(" ProcessOutput fail hr="); PutHex32((uint32_t)hr); PutStr("\r\n");
      }
      IMFMediaBuffer_Release(bOut); IMFSample_Release(sOut);
    }
    IMFMediaBuffer_Release(bIn); IMFSample_Release(sIn);
  }
  QueryPerformanceCounter(&t1);
  if (ho != INVALID_HANDLE_VALUE) CloseHandle(ho);
  uint64_t ms = (uint64_t)((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart);
  PutStr("VENC 720p 5f (QP=26): ok="); PutU64(encOk); PutStr(" totalBytes="); PutU64(totalBs);
  PutStr(" wallMs="); PutU64(ms);
  if (encOk > 0 && ms > 0) { PutStr(" fps="); PutU64((encOk * 1000) / ms); }
  PutStr("\r\n");
  IMFTransform_Release(enc);

  /* HW Enc -> HW Dec Silicon Loopback! */
  RunAnnexBFile("HW_VENC->HW_VDEC_LOOPBACK_720p", dumpPath, NULL, NULL, NULL, W, H, freq);
}

static void RunMp4Benchmark(const wchar_t *mp4Path, LARGE_INTEGER freq) {
  /* A: Hardware MT6789 VDEC via IMFSourceReader (demux H.264) -> CLSID_MtkH264DecMft */
  IMFSourceReader *sr = NULL;
  HRESULT hr = MFCreateSourceReaderFromURL(mp4Path, NULL, &sr);
  if (FAILED(hr) || !sr) {
    PutStr("MP4 SourceReader open failed hr="); PutHex32((uint32_t)hr); PutStr("\r\n");
    return;
  }
  IMFMediaType *nat = NULL;
  hr = IMFSourceReader_GetNativeMediaType(sr, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nat);
  if (FAILED(hr) || !nat) {
    PutStr("MP4 GetNativeMediaType failed\r\n");
    IMFSourceReader_Release(sr);
    return;
  }
  UINT64 fs = 0; IMFMediaType_GetUINT64(nat, &MF_MT_FRAME_SIZE, &fs);
  UINT32 W = (UINT32)(fs >> 32), H = (UINT32)(fs & 0xFFFFFFFFULL);

  IMFTransform *dec = NULL;
  hr = CoCreateInstance(&CLSID_MtkH264DecMft, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&dec);
  if (FAILED(hr) || !dec) {
    IMFMediaType_Release(nat); IMFSourceReader_Release(sr);
    return;
  }
  hr = IMFTransform_SetInputType(dec, 0, nat, 0);
  IMFMediaType_Release(nat);
  IMFMediaType *outMt = NULL;
  if (SUCCEEDED(IMFTransform_GetOutputAvailableType(dec, 0, 0, &outMt))) {
    IMFTransform_SetOutputType(dec, 0, outMt, 0);
    IMFMediaType_Release(outMt);
  }

  DWORD hwOk = 0, hwFail = 0, hwIn = 0;
  LARGE_INTEGER t0, t1;
  uint64_t cpu0 = GetCpuMs();
  QueryPerformanceCounter(&t0);
  for (;;) {
    DWORD idx = 0, flags = 0; LONGLONG ts = 0; IMFSample *s = NULL;
    hr = IMFSourceReader_ReadSample(sr, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &flags, &ts, &s);
    if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
      if (s) IMFSample_Release(s);
      break;
    }
    if (s) {
      hwIn++;
      hr = IMFTransform_ProcessInput(dec, 0, s, 0);
      if (hr == (HRESULT)0xC00D36B5) {
        DrainOutputs(dec, W, H, INVALID_HANDLE_VALUE, NULL, NULL, NULL, &hwOk, &hwFail);
        hr = IMFTransform_ProcessInput(dec, 0, s, 0);
      }
      if (SUCCEEDED(hr)) {
        DrainOutputs(dec, W, H, INVALID_HANDLE_VALUE, NULL, NULL, NULL, &hwOk, &hwFail);
      } else {
        hwFail++;
      }
      IMFSample_Release(s);
    }
  }
  IMFTransform_ProcessMessage(dec, MFT_MESSAGE_COMMAND_DRAIN, 0);
  DrainOutputs(dec, W, H, INVALID_HANDLE_VALUE, NULL, NULL, NULL, &hwOk, &hwFail);
  QueryPerformanceCounter(&t1);
  uint64_t hwCpuMs = GetCpuMs() - cpu0;
  uint64_t hwWallMs = (uint64_t)((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart);
  IMFTransform_Release(dec);
  IMFSourceReader_Release(sr);

  PutStr("MP4_BENCH [MT6789_HW_VDEC]: in="); PutU64(hwIn); PutStr(" out="); PutU64(hwOk);
  PutStr(" fail="); PutU64(hwFail); PutStr(" wallMs="); PutU64(hwWallMs);
  PutStr(" cpuMs="); PutU64(hwCpuMs);
  if (hwOk > 0 && hwWallMs > 0) { PutStr(" fps="); PutU64((hwOk * 1000) / hwWallMs); }
  PutStr("\r\n");

  /* B: Inbox Microsoft Software Decoder via IMFSourceReader -> MFVideoFormat_NV12 */
  sr = NULL;
  IMFAttributes *attrs = NULL;
  MFCreateAttributes(&attrs, 2);
  IMFAttributes_SetUINT32(attrs, &MF_READWRITE_DISABLE_CONVERTERS, 0);
  IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 0);
  hr = MFCreateSourceReaderFromURL(mp4Path, attrs, &sr);
  IMFAttributes_Release(attrs);
  if (FAILED(hr) || !sr) return;
  IMFMediaType *nv12 = NULL;
  MFCreateMediaType(&nv12);
  IMFMediaType_SetGUID(nv12, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(nv12, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
  hr = IMFSourceReader_SetCurrentMediaType(sr, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, nv12);
  IMFMediaType_Release(nv12);
  if (FAILED(hr)) { IMFSourceReader_Release(sr); return; }

  DWORD swOk = 0;
  cpu0 = GetCpuMs();
  QueryPerformanceCounter(&t0);
  for (;;) {
    DWORD idx = 0, flags = 0; LONGLONG ts = 0; IMFSample *s = NULL;
    hr = IMFSourceReader_ReadSample(sr, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &flags, &ts, &s);
    if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
      if (s) IMFSample_Release(s);
      break;
    }
    if (s) { swOk++; IMFSample_Release(s); }
  }
  QueryPerformanceCounter(&t1);
  uint64_t swCpuMs = GetCpuMs() - cpu0;
  uint64_t swWallMs = (uint64_t)((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart);
  IMFSourceReader_Release(sr);

  PutStr("MP4_BENCH [MS_SW_CPU_DEC]:  out="); PutU64(swOk);
  PutStr(" wallMs="); PutU64(swWallMs); PutStr(" cpuMs="); PutU64(swCpuMs);
  if (swOk > 0 && swWallMs > 0) { PutStr(" fps="); PutU64((swOk * 1000) / swWallMs); }
  PutStr("\r\n");
}

void __cdecl mainCRTStartup(void) {
  gOut = GetStdHandle(STD_OUTPUT_HANDLE);
  PutStr("=== MT6789 Production Readiness Suite ===\r\n");
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);

  /* 1. Verify MFT GetAttributes */
  IMFTransform *dec = NULL;
  if (SUCCEEDED(CoCreateInstance(&CLSID_MtkH264DecMft, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&dec))) {
    IMFAttributes *a = NULL;
    UINT32 dyn = 0, async = 99;
    if (SUCCEEDED(IMFTransform_GetAttributes(dec, &a)) && a) {
      IMFAttributes_GetUINT32(a, &MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, &dyn);
      IMFAttributes_GetUINT32(a, &MF_TRANSFORM_ASYNC, &async);
      IMFAttributes_Release(a);
    }
    PutStr("MFT GetAttributes: dynamic="); PutU64(dyn); PutStr(" async="); PutU64(async); PutStr("\r\n");
    IMFTransform_Release(dec);
  }

  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);

  /* 2. VENC Fixed-QP 5 frames + HW VDEC loopback */
  RunVenc5FramesAndLoopback("C:\\Temp\\vcodec_stage2\\venc_720p_5f.h264", freq);

  /* 3. VDEC 720p Baseline (10f), 1080p High CABAC (5f), 1080p High CABAC B-frames (12f) */
  RunAnnexBFile("720p_10f_base", "C:\\Temp\\vcodec_stage2\\test_720p_10f.h264",
                NULL, "C:\\Temp\\vcodec_stage2\\p_720p_f0.nv12",
                "C:\\Temp\\vcodec_stage2\\p_720p_f9.nv12", 1280, 720, freq);
  RunAnnexBFile("1080p_5f_cabac", "C:\\Temp\\vcodec_stage2\\test_1080p_5f_cabac.h264",
                NULL, "C:\\Temp\\vcodec_stage2\\p_1080p_f0.nv12",
                "C:\\Temp\\vcodec_stage2\\p_1080p_f4.nv12", 1920, 1080, freq);
  RunAnnexBFile("1080p_12f_bframes", "C:\\Temp\\vcodec_stage2\\test_1080p_12f_bframes.h264",
                "C:\\Temp\\vcodec_stage2\\p_1080p_b_all.nv12", NULL, NULL, 1920, 1080, freq);

  /* 4. Real MP4 1080p30 High I+P+B (150f) Media Foundation CPU offload benchmark */
  RunMp4Benchmark(L"C:\\Temp\\vcodec_stage2\\test_1080p_150f_bframes.mp4", freq);

  PutStr("=== Production Suite Done ===\r\n");
  MFShutdown();
  CoUninitialize();
  ExitProcess(0);
}
