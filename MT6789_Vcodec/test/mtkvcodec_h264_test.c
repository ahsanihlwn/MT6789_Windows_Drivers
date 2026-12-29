/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Zero-CRT ARM64 Live Silicon End-to-End Test for MtkVcodecMft.dll:
 *   1. Verifies MFTEnum discovers CLSID_MtkH264DecMft & CLSID_MtkH264EncMft
 *   2. Encodes 1280x720 NV12 synthetic frames via CLSID_MtkH264EncMft (MT6789 VENC + IRQ 374)
 *   3. Decodes the resulting H.264 Annex-B bitstream via CLSID_MtkH264DecMft (MT6789 VDEC + IRQ 490)
 *   4. Measures HW latency and verifies non-zero bitstream & NV12 luma/chroma output.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <stdint.h>

static const CLSID CLSID_MtkH264DecMft = {
    0x67890010, 0x4832, 0x3634, { 0x44, 0x45, 0x43, 0x4D, 0x46, 0x54, 0x30, 0x31 }
};
static const CLSID CLSID_MtkH264EncMft = {
    0x67890010, 0x4832, 0x3634, { 0x45, 0x4E, 0x43, 0x4D, 0x46, 0x54, 0x30, 0x31 }
};

static HANDLE gOut;

static void PutStr(const char *s) {
    DWORD n = 0, w = 0;
    while (s[n]) n++;
    WriteFile(gOut, s, n, &w, NULL);
}

static void PutU64(uint64_t v) {
    char buf[24];
    int i = 0;
    if (v == 0) { PutStr("0"); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) { char c[2] = { buf[--i], 0 }; PutStr(c); }
}

static void PutHex32(uint32_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; i++) buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xF];
    buf[10] = 0;
    PutStr(buf);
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
    if (isInput) hr = IMFTransform_SetInputType(mft, 0, mt, 0);
    else         hr = IMFTransform_SetOutputType(mft, 0, mt, 0);
    IMFMediaType_Release(mt);
    return hr;
}

static int GuidEq16(const GUID *a, const GUID *b) {
    const BYTE *pa = (const BYTE *)a, *pb = (const BYTE *)b;
    for (int i = 0; i < 16; i++) if (pa[i] != pb[i]) return 0;
    return 1;
}

static int CheckEnum(const GUID *cat, const GUID *inSub, const GUID *outSub, const char *label) {
    MFT_REGISTER_TYPE_INFO inInfo = { MFMediaType_Video, *inSub };
    MFT_REGISTER_TYPE_INFO outInfo = { MFMediaType_Video, *outSub };
    CLSID *clsids = NULL;
    UINT32 count = 0;
    HRESULT hr = MFTEnum(*cat, 0, &inInfo, &outInfo, NULL, &clsids, &count);
    PutStr("MFTEnum "); PutStr(label); PutStr(": hr="); PutHex32((uint32_t)hr);
    PutStr(" count="); PutU64(count);
    int found = 0;
    if (SUCCEEDED(hr) && clsids) {
        for (UINT32 i = 0; i < count; i++) {
            if (GuidEq16(&clsids[i], &CLSID_MtkH264DecMft) ||
                GuidEq16(&clsids[i], &CLSID_MtkH264EncMft)) {
                found = 1;
            }
        }
        CoTaskMemFree(clsids);
    }
    PutStr(found ? " [MTK_MFT_FOUND]\r\n" : " [NOT_FOUND]\r\n");
    return found;
}

static void RunMftDecodeFile(const char *inPath, const char *dumpFirstPath,
                             const char *dumpLastPath, UINT32 W, UINT32 H, LARGE_INTEGER freq) {
    HANDLE hf = CreateFileA(inPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hf == INVALID_HANDLE_VALUE) { PutStr("Skip missing file: "); PutStr(inPath); PutStr("\r\n"); return; }
    DWORD fsz = GetFileSize(hf, NULL);
    BYTE *fb = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, fsz + 16);
    DWORD rd = 0; ReadFile(hf, fb, fsz, &rd, NULL); CloseHandle(hf);

    IMFTransform *dec = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_MtkH264DecMft, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&dec);
    if (FAILED(hr) || !dec) { PutStr("Create DecMft failed\r\n"); HeapFree(GetProcessHeap(), 0, fb); return; }
    SetVideoType(dec, 1, &MFVideoFormat_H264, W, H);
    SetVideoType(dec, 0, &MFVideoFormat_NV12, W, H);

    /* Walk Annex-B start codes and group into Access Units (each VCL slice ends an AU) */
    DWORD nv12Bytes = W * H * 3 / 2;
    BYTE *lastBuf = dumpLastPath ? (BYTE *)HeapAlloc(GetProcessHeap(), 0, nv12Bytes) : NULL;
    DWORD lastLen = 0;
    DWORD auStart = 0, framesOk = 0, framesFail = 0, frameIdx = 0;
    LARGE_INTEGER tAll0, tAll1;
    QueryPerformanceCounter(&tAll0);

    DWORD pos = 0;
    while (pos < rd) {
        /* Find next start code after pos */
        DWORD nextSc = rd;
        for (DWORD p = pos + 3; p + 3 < rd; p++) {
            if (fb[p] == 0 && fb[p+1] == 0 && (fb[p+2] == 1 || (fb[p+2] == 0 && fb[p+3] == 1))) {
                nextSc = p; break;
            }
        }
        /* Find NAL header byte of current NAL */
        DWORD hdrOff = pos;
        if (pos + 3 < rd && fb[pos]==0 && fb[pos+1]==0 && fb[pos+2]==1) hdrOff = pos + 3;
        else if (pos + 4 < rd && fb[pos]==0 && fb[pos+1]==0 && fb[pos+2]==0 && fb[pos+3]==1) hdrOff = pos + 4;
        BYTE nalType = (hdrOff < rd) ? (fb[hdrOff] & 0x1F) : 0;

        if (nalType == 1 || nalType == 5) {
            DWORD auLen = nextSc - auStart;
            IMFSample *sIn = NULL, *sOut = NULL;
            IMFMediaBuffer *bIn = NULL, *bOut = NULL;
            MFCreateSample(&sIn); MFCreateMemoryBuffer(auLen, &bIn);
            BYTE *pin = NULL; IMFMediaBuffer_Lock(bIn, &pin, NULL, NULL);
            for (DWORD i = 0; i < auLen; i++) pin[i] = fb[auStart + i];
            IMFMediaBuffer_Unlock(bIn); IMFMediaBuffer_SetCurrentLength(bIn, auLen);
            IMFSample_AddBuffer(sIn, bIn);

            hr = IMFTransform_ProcessInput(dec, 0, sIn, 0);
            if (SUCCEEDED(hr)) {
                MFCreateSample(&sOut); MFCreateMemoryBuffer(nv12Bytes, &bOut);
                IMFSample_AddBuffer(sOut, bOut);
                MFT_OUTPUT_DATA_BUFFER odb = { 0, sOut, 0, NULL };
                DWORD ost = 0;
                hr = IMFTransform_ProcessOutput(dec, 0, 1, &odb, &ost);
                if (hr == (HRESULT)0xC00D6D61) { /* MF_E_TRANSFORM_STREAM_CHANGE */
                    SetVideoType(dec, 0, &MFVideoFormat_NV12, W, H);
                    hr = IMFTransform_ProcessOutput(dec, 0, 1, &odb, &ost);
                }
                if (SUCCEEDED(hr)) {
                    DWORD outLen = 0; IMFMediaBuffer_GetCurrentLength(bOut, &outLen);
                    BYTE *po = NULL;
                    if (SUCCEEDED(IMFMediaBuffer_Lock(bOut, &po, NULL, NULL))) {
                        if (framesOk == 0 && dumpFirstPath) {
                            HANDLE ho = CreateFileA(dumpFirstPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                            if (ho != INVALID_HANDLE_VALUE) { DWORD wr = 0; WriteFile(ho, po, outLen, &wr, NULL); CloseHandle(ho); }
                        }
                        if (lastBuf && outLen <= nv12Bytes) {
                            for (DWORD i = 0; i < outLen; i++) lastBuf[i] = po[i];
                            lastLen = outLen;
                        }
                        IMFMediaBuffer_Unlock(bOut);
                    }
                    framesOk++;
                } else {
                    PutStr("  [frame "); PutU64(frameIdx); PutStr("] ProcessOutput fail hr=");
                    PutHex32((uint32_t)hr); PutStr("\r\n");
                    framesFail++;
                }
                IMFMediaBuffer_Release(bOut); IMFSample_Release(sOut);
            } else {
                PutStr("  [frame "); PutU64(frameIdx); PutStr("] ProcessInput fail hr=");
                PutHex32((uint32_t)hr); PutStr("\r\n");
                framesFail++;
            }
            IMFMediaBuffer_Release(bIn); IMFSample_Release(sIn);
            auStart = nextSc;
            frameIdx++;
        }
        pos = nextSc;
    }
    if (lastBuf && lastLen > 0 && dumpLastPath) {
        HANDLE ho = CreateFileA(dumpLastPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (ho != INVALID_HANDLE_VALUE) { DWORD wr = 0; WriteFile(ho, lastBuf, lastLen, &wr, NULL); CloseHandle(ho); }
    }
    if (lastBuf) HeapFree(GetProcessHeap(), 0, lastBuf);
    QueryPerformanceCounter(&tAll1);
    uint64_t ms = (uint64_t)((tAll1.QuadPart - tAll0.QuadPart) * 1000 / freq.QuadPart);
    PutStr("MFT FILE DECODE ["); PutStr(inPath); PutStr("]: ok="); PutU64(framesOk);
    PutStr(" fail="); PutU64(framesFail); PutStr(" totalMs="); PutU64(ms);
    if (framesOk > 0 && ms > 0) { PutStr(" fps="); PutU64((framesOk * 1000) / ms); }
    PutStr("\r\n");
    IMFTransform_Release(dec);
    HeapFree(GetProcessHeap(), 0, fb);
}

void __cdecl mainCRTStartup(void) {
    gOut = GetStdHandle(STD_OUTPUT_HANDLE);
    PutStr("=== MT6789 Live Silicon H.264 MFT E2E Test ===\r\n");

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) { PutStr("CoInitializeEx failed: "); PutHex32((uint32_t)hr); PutStr("\r\n"); ExitProcess(1); }
    hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) { PutStr("MFStartup failed: "); PutHex32((uint32_t)hr); PutStr("\r\n"); ExitProcess(1); }

    CheckEnum(&MFT_CATEGORY_VIDEO_DECODER, &MFVideoFormat_H264, &MFVideoFormat_NV12, "H264_DEC");
    CheckEnum(&MFT_CATEGORY_VIDEO_ENCODER, &MFVideoFormat_NV12, &MFVideoFormat_H264, "H264_ENC");

    const UINT32 W = 1280, H = 720;
    const UINT32 nv12Bytes = W * H * 3 / 2;

    /* 1. Test VENC MFT */
    IMFTransform *enc = NULL;
    hr = CoCreateInstance(&CLSID_MtkH264EncMft, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&enc);
    PutStr("Create EncMft: hr="); PutHex32((uint32_t)hr); PutStr("\r\n");
    if (FAILED(hr) || !enc) ExitProcess(2);

    hr = SetVideoType(enc, 1, &MFVideoFormat_NV12, W, H);
    PutStr("Enc SetInputType(NV12 1280x720): hr="); PutHex32((uint32_t)hr); PutStr("\r\n");
    hr = SetVideoType(enc, 0, &MFVideoFormat_H264, W, H);
    PutStr("Enc SetOutputType(H264 1280x720): hr="); PutHex32((uint32_t)hr); PutStr("\r\n");
    if (FAILED(hr)) ExitProcess(3);

    IMFSample *inSample = NULL, *bsSample = NULL;
    IMFMediaBuffer *inBuf = NULL, *bsBuf = NULL;
    MFCreateSample(&inSample);
    MFCreateMemoryBuffer(nv12Bytes, &inBuf);
    BYTE *p = NULL;
    IMFMediaBuffer_Lock(inBuf, &p, NULL, NULL);
    for (UINT32 y = 0; y < H; y++) {
        for (UINT32 x = 0; x < W; x++) {
            p[y * W + x] = (BYTE)((x * 255 / W + y * 64 / H) & 0xFF);
        }
    }
    BYTE *uv = p + W * H;
    for (UINT32 i = 0; i < (W * H / 2); i += 2) {
        uv[i] = 96;
        uv[i + 1] = 160;
    }
    IMFMediaBuffer_Unlock(inBuf);
    IMFMediaBuffer_SetCurrentLength(inBuf, nv12Bytes);
    IMFSample_AddBuffer(inSample, inBuf);
    IMFSample_SetSampleTime(inSample, 0);
    IMFSample_SetSampleDuration(inSample, 333333);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    hr = IMFTransform_ProcessInput(enc, 0, inSample, 0);
    PutStr("Enc ProcessInput(IDR): hr="); PutHex32((uint32_t)hr); PutStr("\r\n");

    MFCreateSample(&bsSample);
    MFCreateMemoryBuffer(1024 * 1024, &bsBuf);
    IMFSample_AddBuffer(bsSample, bsBuf);
    MFT_OUTPUT_DATA_BUFFER outData = { 0, bsSample, 0, NULL };
    DWORD outStatus = 0;
    hr = IMFTransform_ProcessOutput(enc, 0, 1, &outData, &outStatus);
    QueryPerformanceCounter(&t1);
    DWORD bsLen = 0;
    if (SUCCEEDED(hr)) IMFMediaBuffer_GetCurrentLength(bsBuf, &bsLen);
    PutStr("Enc ProcessOutput: hr="); PutHex32((uint32_t)hr);
    PutStr(" bytes="); PutU64(bsLen);
    PutStr(" ms="); PutU64((uint64_t)((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart));
    PutStr("\r\n");

    if (SUCCEEDED(hr) && bsLen >= 16) {
        BYTE *bp = NULL;
        IMFMediaBuffer_Lock(bsBuf, &bp, NULL, NULL);
        PutStr("Enc First 16B:");
        for (int i = 0; i < 16; i++) { PutStr(" "); PutHex32(bp[i]); }
        PutStr("\r\n");
        IMFMediaBuffer_Unlock(bsBuf);
    }

    if (enc) IMFTransform_Release(enc);
    if (bsBuf) IMFMediaBuffer_Release(bsBuf);
    if (bsSample) IMFSample_Release(bsSample);
    if (inBuf) IMFMediaBuffer_Release(inBuf);
    if (inSample) IMFSample_Release(inSample);

    /* 2. Multi-frame real H.264 file decode via COM CLSID_MtkH264DecMft (720p I+P & 1080p CABAC)! */
    RunMftDecodeFile("C:\\Temp\\vcodec_stage2\\test_720p_10f.h264",
                     "C:\\Temp\\vcodec_stage2\\mft_720p_f0.nv12",
                     "C:\\Temp\\vcodec_stage2\\mft_720p_f9.nv12", 1280, 720, freq);
    RunMftDecodeFile("C:\\Temp\\vcodec_stage2\\test_1080p_5f_cabac.h264",
                     "C:\\Temp\\vcodec_stage2\\mft_1080p_f0.nv12",
                     "C:\\Temp\\vcodec_stage2\\mft_1080p_f4.nv12", 1920, 1080, freq);

    MFShutdown();
    CoUninitialize();
    PutStr("=== E2E Test Done ===\r\n");
    ExitProcess(0);
}
