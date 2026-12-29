/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Live MT6789 silicon register-level diagnostic for VENC + VDEC jobs.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include "MtkVcodecIoctl.h"
#include "VcodecCore/MtkVcodecCore.h"
#include "H264Core/MtkH264Parser.h"
#include "H264Core/MtkH264Prog.h"

static HANDLE gOut;
static void PutS(const char *s) { DWORD n=0,w=0; while(s[n]) n++; WriteFile(gOut,s,n,&w,NULL); }
static void PutHex(uint32_t v) {
    static const char h[]="0123456789ABCDEF"; char b[11]="0x00000000";
    for(int i=0;i<8;i++) b[2+i]=h[(v>>(28-i*4))&0xF];
    PutS(b);
}
static void PutU(uint64_t v) {
    char b[24]; int i=0; if(!v){PutS("0");return;}
    while(v&&i<23){b[i++]=(char)('0'+(v%10));v/=10;}
    while(i>0){char c[2]={b[--i],0};PutS(c);}
}

static void ZZero(void *p, size_t n){ uint8_t *b=(uint8_t*)p; while(n--) *b++=0; }
static void ZCopy(void *d, const void *s, size_t n){ uint8_t *a=(uint8_t*)d; const uint8_t *b=(const uint8_t*)s; while(n--) *a++=*b++; }
static void *ZAlloc(size_t n){ return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
static void ZFree(void *p){ if(p) HeapFree(GetProcessHeap(), 0, p); }

static int AllocSlot(HANDLE h, uint32_t bytes, uint32_t *id, uint32_t *pa) {
    MTK_VCODEC_BUF_ALLOC_IN in = { bytes };
    MTK_VCODEC_BUF_ALLOC_OUT out; ZZero(&out, sizeof(out));
    DWORD ret = 0;
    if (!DeviceIoControl(h, IOCTL_MTK_VCODEC_BUF_ALLOC, &in, sizeof(in), &out, sizeof(out), &ret, NULL)) return 0;
    *id = out.SlotId; *pa = (uint32_t)out.PhysAddr;
    return (*pa != 0);
}

static int XferSlot(HANDLE h, uint32_t id, uint32_t dir, uint32_t off, void *buf, uint32_t len) {
    size_t tot = offsetof(MTK_VCODEC_BUF_XFER, Data) + len;
    MTK_VCODEC_BUF_XFER *x = (MTK_VCODEC_BUF_XFER *)ZAlloc(tot);
    x->SlotId = id; x->Direction = dir; x->Offset = off; x->ByteLength = len;
    if (dir == MTK_VCODEC_DMA_DIR_TO_DEVICE) ZCopy(x->Data, buf, len);
    DWORD ret = 0;
    DWORD inSz = (dir == MTK_VCODEC_DMA_DIR_TO_DEVICE) ? (DWORD)tot : (DWORD)offsetof(MTK_VCODEC_BUF_XFER, Data);
    DWORD outSz = (dir == MTK_VCODEC_DMA_DIR_FROM_DEVICE) ? (DWORD)tot : (DWORD)offsetof(MTK_VCODEC_BUF_XFER, Data);
    BOOL ok = DeviceIoControl(h, IOCTL_MTK_VCODEC_BUF_TRANSFER, x, inSz, x, outSz, &ret, NULL);
    if (ok && dir == MTK_VCODEC_DMA_DIR_FROM_DEVICE) ZCopy(buf, x->Data, len);
    ZFree(x);
    return ok ? 1 : 0;
}

static uint32_t ReadReg(HANDLE h, uint32_t eng, uint32_t off) {
    size_t sz = offsetof(MTK_VCODEC_JOB_REQ, Ops) + sizeof(MTK_VCODEC_REG_OP_IO);
    MTK_VCODEC_JOB_REQ *r = (MTK_VCODEC_JOB_REQ *)ZAlloc(sz);
    r->Engine = eng; r->Flags = 0; r->OpCount = 1;
    r->Ops[0].Offset = off; r->Ops[0].Op = MTK_VCODEC_REG_OP_READ;
    DWORD ret = 0;
    DeviceIoControl(h, IOCTL_MTK_VCODEC_EXEC_JOB, r, (DWORD)sz, r, (DWORD)sz, &ret, NULL);
    uint32_t v = r->Ops[0].Value;
    ZFree(r);
    return v;
}

void __cdecl mainCRTStartup(void) {
    gOut = GetStdHandle(STD_OUTPUT_HANDLE);
    PutS("=== MT6789 VENC + VDEC Silicon Register Diag ===\r\n");

    HANDLE h = CreateFileW(L"\\\\.\\MtkVcodec", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { PutS("Open failed err="); PutU(GetLastError()); PutS("\r\n"); ExitProcess(1); }

    /* 1. Test 1280x720 VENC IDR */
    const uint32_t W = 1280, H = 720, ySz = W*H, nv12Sz = ySz + ySz/2;
    uint32_t sSrc=0,pSrc=0, sRec=0,pRec=0, sRef=0,pRef=0, sBs=0,pBs=0, sW0=0,pW0=0, sW1=0,pW1=0;
    AllocSlot(h, nv12Sz, &sSrc, &pSrc);
    AllocSlot(h, nv12Sz, &sRec, &pRec);
    AllocSlot(h, nv12Sz, &sRef, &pRef);
    AllocSlot(h, 2048*1024, &sBs, &pBs);
    AllocSlot(h, 512*1024, &sW0, &pW0);
    AllocSlot(h, 512*1024, &sW1, &pW1);
    PutS("Slots PA: src="); PutHex(pSrc); PutS(" rec="); PutHex(pRec); PutS(" bs="); PutHex(pBs); PutS("\r\n");

    uint8_t *img = (uint8_t *)ZAlloc(nv12Sz);
    for (uint32_t y = 0; y < H; y++) {
        for (uint32_t x = 0; x < W; x++) {
            img[y * W + x] = (uint8_t)(32 + ((x * 192) / W));
        }
    }
    for (uint32_t i = ySz; i < nv12Sz; i++) img[i] = 128;
    int wrOk = XferSlot(h, sSrc, MTK_VCODEC_DMA_DIR_TO_DEVICE, 0, img, nv12Sz);
    PutS("SlotWrite NV12 ("); PutU(nv12Sz); PutS(" B): ok="); PutU(wrOk); PutS(" err="); PutU(GetLastError()); PutS("\r\n");

    MTK_H264_VENC_FRAME_PARAMS ep; ZZero(&ep, sizeof(ep));
    ep.Width=W; ep.Height=H; ep.StrideY=W; ep.Qp=26; ep.IsIdr=true;
    ep.SrcYPa=pSrc; ep.SrcUvPa=pSrc+ySz;
    ep.RecYPa=pRec; ep.RecUvPa=pRec+ySz;
    ep.RefYPa=pRef; ep.RefUvPa=pRef+ySz;
    ep.Mv0Pa=pW0; ep.Mv1Pa=pW0+256*1024;
    ep.RcCodePa=pW1; ep.RcInfoPa=pW1+256*1024;
    ep.BsOutPa=pBs; ep.BsOutBytes=2048*1024;

    MTK_VCODEC_REG_OP *ops = (MTK_VCODEC_REG_OP *)ZAlloc(256 * sizeof(MTK_VCODEC_REG_OP));
    uint32_t n = MtkH264BuildVencBatch(&ep, ops, 256);
    size_t reqSz = offsetof(MTK_VCODEC_JOB_REQ, Ops) + n * sizeof(MTK_VCODEC_REG_OP_IO);
    MTK_VCODEC_JOB_REQ *req = (MTK_VCODEC_JOB_REQ *)ZAlloc(reqSz);
    req->Engine = MTK_VCODEC_ENGINE_VENC;
    req->Flags = MTK_VCODEC_JOB_FLAG_WAIT_IRQ | MTK_VCODEC_JOB_FLAG_RESET_FIRST;
    req->TimeoutMs = 500;
    req->OpCount = n;
    for (uint32_t i = 0; i < n; i++) {
        req->Ops[i].Offset = ops[i].Offset; req->Ops[i].Value = ops[i].Value;
        req->Ops[i].Mask = ops[i].Mask; req->Ops[i].Op = ops[i].Op;
    }
    DWORD ret = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_MTK_VCODEC_EXEC_JOB, req, (DWORD)reqSz, req, (DWORD)reqSz, &ret, NULL);
    PutS("VENC EXEC: ok="); PutU(ok); PutS(" err="); PutU(GetLastError());
    PutS(" waitSt="); PutU(req->IrqWaitStatus);
    PutS(" irqRaw="); PutHex(req->IrqRawStatus);
    PutS(" bsReg98="); PutHex(req->BitstreamOrPicReg); PutS("\r\n");

    /* Dump VENC status/counter regs 0x98..0xFC */
    PutS("VENC regs:");
    static const uint32_t vregs[] = {0x58,0x5C,0x64,0x68,0x98,0x9C,0xA0,0xA4,0xA8,0xAC,0xB0,0xB4,0xB8,0xBC,0xC0,0xC4,0xC8,0xCC,0xD0,0xEC};
    for (int i = 0; i < 20; i++) {
        uint32_t v = ReadReg(h, MTK_VCODEC_ENGINE_VENC, vregs[i]);
        if (v != 0) { PutS(" ["); PutHex(vregs[i]); PutS("]="); PutHex(v); }
    }
    PutS("\r\n");

    /* Read first 64 bytes of BsSlot to see if HW actually wrote H.264 bitstream! */
    uint8_t bsHead[64]; ZZero(bsHead, sizeof(bsHead));
    XferSlot(h, sBs, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, bsHead, 64);
    PutS("BsSlot[0..31]:");
    for (int i = 0; i < 32; i++) { PutS(" "); PutHex(bsHead[i]); }
    PutS("\r\n");

    /* Also check if RecSlot got reconstructed Y pixels! */
    uint8_t recHead[32]; ZZero(recHead, sizeof(recHead));
    XferSlot(h, sRec, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, recHead, 32);
    PutS("RecSlot[0..15]:");
    for (int i = 0; i < 16; i++) { PutS(" "); PutHex(recHead[i]); }
    PutS("\r\n");

    /* Count non-zero bytes in BsSlot (first 64 KiB) */
    uint8_t *bsScan = (uint8_t *)ZAlloc(65536);
    XferSlot(h, sBs, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, bsScan, 65536);
    uint32_t lastNz = 0;
    for (uint32_t i = 0; i < 65536; i++) if (bsScan[i]) lastNz = i + 1;
    PutS("BsSlot non-zero span (in 64KiB): "); PutU(lastNz); PutS(" bytes\r\n");

    /* Save VENC HW 45KB frame before HW SPS/PPS overwrites BsSlot! */
    uint32_t encFrameBytes = req->BitstreamOrPicReg;
    uint8_t *encFrameBuf = (uint8_t *)ZAlloc(encFrameBytes ? encFrameBytes : 64);
    if (encFrameBytes > 0 && encFrameBytes <= 2048*1024) {
        XferSlot(h, sBs, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, encFrameBuf, encFrameBytes);
    }

    /* Also test VENC HW SPS (trig=1) & HW PPS (trig=2) to see exact silicon header format! */
    uint8_t hwSps[64], hwPps[64]; uint32_t hwSpsLen = 0, hwPpsLen = 0;
    ZZero(hwSps, sizeof(hwSps)); ZZero(hwPps, sizeof(hwPps));
    for (uint32_t trig = 1; trig <= 2; trig++) {
        ops[n - 1].Value = trig;
        for (uint32_t i = 0; i < n; i++) req->Ops[i].Value = ops[i].Value;
        req->Flags = MTK_VCODEC_JOB_FLAG_WAIT_IRQ | MTK_VCODEC_JOB_FLAG_RESET_FIRST;
        BOOL hok = DeviceIoControl(h, IOCTL_MTK_VCODEC_EXEC_JOB, req, (DWORD)reqSz, req, (DWORD)reqSz, &ret, NULL);
        uint8_t hdrB[64]; ZZero(hdrB, sizeof(hdrB));
        XferSlot(h, sBs, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, hdrB, 64);
        if (trig == 1) { hwSpsLen = req->BitstreamOrPicReg; ZCopy(hwSps, hdrB, hwSpsLen < 64 ? hwSpsLen : 64); }
        else           { hwPpsLen = req->BitstreamOrPicReg; ZCopy(hwPps, hdrB, hwPpsLen < 64 ? hwPpsLen : 64); }
        PutS(trig == 1 ? "VENC HW SPS: " : "VENC HW PPS: ");
        PutS("ok="); PutU(hok); PutS(" wait="); PutU(req->IrqWaitStatus);
        PutS(" irq="); PutHex(req->IrqRawStatus); PutS(" bytes="); PutU(req->BitstreamOrPicReg);
        PutS(" data:");
        uint32_t show = req->BitstreamOrPicReg < 24 ? req->BitstreamOrPicReg : 24;
        for (uint32_t i = 0; i < show; i++) { PutS(" "); PutHex(hdrB[i]); }
        PutS("\r\n");
    }

    /* 2. Feed VENC's REAL 1280x720 HW SPS + HW PPS + 45KB HW Frame into VDEC! */
    MTK_H264_NAL nSps[4], nPps[4], nSl[4];
    MTK_H264_SPS sps; MTK_H264_PPS pps; MTK_H264_SLICE_HDR sl;
    ZZero(&sps, sizeof(sps)); ZZero(&pps, sizeof(pps)); ZZero(&sl, sizeof(sl));
    size_t c1 = MtkH264SplitAnnexB(hwSps, hwSpsLen, nSps, 4);
    size_t c2 = MtkH264SplitAnnexB(hwPps, hwPpsLen, nPps, 4);
    size_t c3 = MtkH264SplitAnnexB(encFrameBuf, encFrameBytes, nSl, 4);
    int s1 = (c1 > 0) ? MtkH264ParseSps(nSps[0].Data, nSps[0].Size, &sps) : 0;
    int s2 = (c2 > 0) ? MtkH264ParsePps(nPps[0].Data, nPps[0].Size, &sps, &pps) : 0;
    int s3 = (c3 > 0) ? MtkH264ParseSliceHeader(nSl[0].Data, nSl[0].Size, &sps, &pps, &sl) : 0;
    PutS("REAL VENC->VDEC parse: sps="); PutU(s1); PutS(" pps="); PutU(s2); PutS(" sl="); PutU(s3);
    PutS(" W="); PutU(sps.Width); PutS(" H="); PutU(sps.Height);
    PutS(" slType="); PutU(sl.SliceType); PutS(" qp="); PutU((uint32_t)sl.SliceQp);
    PutS(" slBits="); PutU(sl.SliceHeaderBits); PutS(" nalOff="); PutU((uint32_t)nSl[0].StartOffset); PutS("\r\n");

    if (s1 && s2 && s3) {
        /* Write the full Annex-B frame (starting with 00 00 00 01 41/65 ...) into BsSlot */
        uint32_t bsAlign = (encFrameBytes + 255u) & ~255u;
        uint8_t *bsPad = (uint8_t *)ZAlloc(bsAlign);
        ZCopy(bsPad, encFrameBuf, encFrameBytes);
        XferSlot(h, sBs, MTK_VCODEC_DMA_DIR_TO_DEVICE, 0, bsPad, bsAlign);
        ZFree(bsPad);

        /* Clear RecSlot first so we can verify real VDEC DMA output! */
        uint8_t *clearBuf = (uint8_t *)ZAlloc(nv12Sz);
        XferSlot(h, sRec, MTK_VCODEC_DMA_DIR_TO_DEVICE, 0, clearBuf, nv12Sz);
        ZFree(clearBuf);

        MTK_H264_VDEC_FRAME_PARAMS dp; ZZero(&dp, sizeof(dp));
        dp.Sps = &sps; dp.Pps = &pps; dp.Slice = &sl;
        dp.BsPa = pBs; dp.BsSize = bsAlign;
        dp.BsStartBitOffset = ((uint32_t)nSl[0].StartOffset + 1u) * 8u + sl.SliceHeaderBits;
        dp.DstYPa = pRec; dp.DstCPa = pRec + ySz; dp.DstTotalSize = nv12Sz;
        dp.MvBufPa = pW0; dp.PredBuf0Pa = pW1; dp.PredBuf1Pa = pW1 + 256*1024;
        MTK_H264_REF_PIC dummyRef; ZZero(&dummyRef, sizeof(dummyRef));
        dummyRef.RefYPa = pRef; dummyRef.RefCPa = pRef + ySz;
        dp.RefListL0 = &dummyRef; dp.RefListL0Count = 1;

        uint32_t dn = MtkH264BuildVdecBatch(&dp, ops, 256);
        size_t dSz = offsetof(MTK_VCODEC_JOB_REQ, Ops) + dn * sizeof(MTK_VCODEC_REG_OP_IO);
        MTK_VCODEC_JOB_REQ *dreq = (MTK_VCODEC_JOB_REQ *)ZAlloc(dSz);
        dreq->Engine = MTK_VCODEC_ENGINE_VDEC;
        /* Run WITHOUT WAIT_IRQ first so Driver 0.1.0.5 timeout reset doesn't wipe post-decode regs! */
        dreq->Flags = MTK_VCODEC_JOB_FLAG_RESET_FIRST;
        dreq->TimeoutMs = 500; dreq->OpCount = dn;
        for (uint32_t i = 0; i < dn; i++) {
            dreq->Ops[i].Offset = ops[i].Offset; dreq->Ops[i].Value = ops[i].Value;
            dreq->Ops[i].Mask = ops[i].Mask; dreq->Ops[i].Op = ops[i].Op;
        }
        BOOL dok = DeviceIoControl(h, IOCTL_MTK_VCODEC_EXEC_JOB, dreq, (DWORD)dSz, dreq, (DWORD)dSz, &ret, NULL);
        Sleep(100);
        uint32_t peek0 = 0;
        for (uint32_t i = 0; i < dn; i++) {
            if (dreq->Ops[i].Op == MTK_VCODEC_REG_OP_READ && dreq->Ops[i].Offset == VDEC_OFF_AVC_VLD) {
                peek0 = dreq->Ops[i].Value;
            }
        }
        PutS("VDEC 720p EXEC (ops="); PutU(dn); PutS("): ok="); PutU(dok); PutS(" err="); PutU(GetLastError());
        PutS(" preStartPEEK0="); PutHex(peek0); PutS("\r\n");
        PutS("VDEC LIVE +100ms: MISC_A4="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_MISC+0xA4));
        PutS(" ERR270="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x270));
        PutS(" FIN274="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x274));
        PutS(" PIC278="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x278));
        PutS(" ERR284="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x284));
        PutS("\r\nVDEC VLD regs: VLD_E8="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_VLD+0xE8));
        PutS(" VLD_B0(rp)="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_VLD+0xB0));
        PutS(" VLD_F4="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_VLD+0xF4));
        PutS(" AVC_00(peek)="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x00));
        PutS(" MISC_84="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_MISC+0x84));
        PutS("\r\n");
        uint8_t *decY = (uint8_t *)ZAlloc(ySz);
        XferSlot(h, sRec, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, decY, ySz);
        uint64_t nz = 0, sumY = 0;
        for (uint32_t i = 0; i < ySz; i++) { if (decY[i]) nz++; sumY += decY[i]; }
        PutS("VDEC 720p DstY stats: nonZero="); PutU(nz); PutS("/"); PutU(ySz);
        PutS(" avgY="); PutU(sumY / ySz); PutS("\r\n");
        /* Clean SafeBreak + Reset after inspection */
        MTK_VCODEC_RESET_IN rin = { 1u }; MTK_VCODEC_RESET_OUT rout = { 0u, 0u };
        DeviceIoControl(h, IOCTL_MTK_VCODEC_RESET_ENGINE, &rin, sizeof(rin), &rout, sizeof(rout), &ret, NULL);
        ZFree(decY);
        ZFree(dreq);
    }

    /* 3. REAL ffmpeg libx264 1280x720 Baseline QP=26 IDR -> MT6789 VDEC Hardware Decode + GSIV 490 IRQ! */
    HANDLE hf = CreateFileA("C:\\Temp\\vcodec_stage2\\test_720p_baseline.h264",
                            GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD fsz = GetFileSize(hf, NULL);
        if (fsz > 32 && fsz < 1024*1024) {
            uint8_t *fb = (uint8_t *)ZAlloc(fsz);
            DWORD rd = 0;
            ReadFile(hf, fb, fsz, &rd, NULL);
            MTK_H264_NAL fnals[16];
            size_t nc = MtkH264SplitAnnexB(fb, rd, fnals, 16);
            MTK_H264_SPS fsps; MTK_H264_PPS fpps; MTK_H264_SLICE_HDR fsl;
            ZZero(&fsps, sizeof(fsps)); ZZero(&fpps, sizeof(fpps)); ZZero(&fsl, sizeof(fsl));
            const MTK_H264_NAL *fslNal = NULL;
            for (size_t i = 0; i < nc; i++) {
                if (fnals[i].NalUnitType == H264_NAL_SPS) MtkH264ParseSps(fnals[i].Data, fnals[i].Size, &fsps);
                else if (fnals[i].NalUnitType == H264_NAL_PPS) MtkH264ParsePps(fnals[i].Data, fnals[i].Size, &fsps, &fpps);
                else if (fnals[i].NalUnitType == H264_NAL_IDR_SLICE || fnals[i].NalUnitType == H264_NAL_SLICE) fslNal = &fnals[i];
            }
            int fslOk = (fslNal && fsps.Valid && fpps.Valid) ? MtkH264ParseSliceHeader(fslNal->Data, fslNal->Size, &fsps, &fpps, &fsl) : 0;
            PutS("=== FFMPEG libx264 720p BASELINE -> MT6789 VDEC ===\r\n");
            PutS("Parse: sps="); PutU(fsps.Valid); PutS(" pps="); PutU(fpps.Valid); PutS(" sl="); PutU(fslOk);
            PutS(" W="); PutU(fsps.Width); PutS(" H="); PutU(fsps.Height);
            PutS(" slType="); PutU(fsl.SliceType); PutS(" qp="); PutU((uint32_t)fsl.SliceQp);
            PutS(" slBits="); PutU(fsl.SliceHeaderBits); PutS(" nalSz="); PutU(fslNal ? (uint32_t)fslNal->Size : 0); PutS("\r\n");
            if (fslOk && fslNal) {
                uint32_t bsz = ((uint32_t)fslNal->Size + 4u + 511u) & ~255u;
                uint8_t *bpad = (uint8_t *)ZAlloc(bsz);
                bpad[0]=0; bpad[1]=0; bpad[2]=0; bpad[3]=1;
                ZCopy(bpad + 4, fslNal->Data, fslNal->Size);
                XferSlot(h, sBs, MTK_VCODEC_DMA_DIR_TO_DEVICE, 0, bpad, bsz);
                ZFree(bpad);

                uint8_t *clr = (uint8_t *)ZAlloc(nv12Sz);
                XferSlot(h, sRec, MTK_VCODEC_DMA_DIR_TO_DEVICE, 0, clr, nv12Sz);
                ZFree(clr);

                MTK_H264_VDEC_FRAME_PARAMS fp2; ZZero(&fp2, sizeof(fp2));
                fp2.Sps = &fsps; fp2.Pps = &fpps; fp2.Slice = &fsl;
                fp2.BsPa = pBs; fp2.BsSize = bsz;
                fp2.BsStartBitOffset = 40u + fsl.SliceHeaderBits;
                fp2.DstYPa = pRec; fp2.DstCPa = pRec + ySz; fp2.DstTotalSize = nv12Sz;
                fp2.MvBufPa = pW0; fp2.PredBuf0Pa = pW1; fp2.PredBuf1Pa = pW1 + 256*1024;

                uint32_t dn2 = MtkH264BuildVdecBatch(&fp2, ops, 256);
                size_t dSz2 = offsetof(MTK_VCODEC_JOB_REQ, Ops) + dn2 * sizeof(MTK_VCODEC_REG_OP_IO);
                MTK_VCODEC_JOB_REQ *dr2 = (MTK_VCODEC_JOB_REQ *)ZAlloc(dSz2);
                dr2->Engine = MTK_VCODEC_ENGINE_VDEC;
                dr2->Flags = MTK_VCODEC_JOB_FLAG_WAIT_IRQ | MTK_VCODEC_JOB_FLAG_RESET_FIRST;
                dr2->TimeoutMs = 500; dr2->OpCount = dn2;
                for (uint32_t i = 0; i < dn2; i++) {
                    dr2->Ops[i].Offset = ops[i].Offset; dr2->Ops[i].Value = ops[i].Value;
                    dr2->Ops[i].Mask = ops[i].Mask; dr2->Ops[i].Op = ops[i].Op;
                }
                DWORD t0 = GetTickCount();
                BOOL ok2 = DeviceIoControl(h, IOCTL_MTK_VCODEC_EXEC_JOB, dr2, (DWORD)dSz2, dr2, (DWORD)dSz2, &ret, NULL);
                DWORD dt = GetTickCount() - t0;
                uint32_t pk2 = 0;
                for (uint32_t i = 0; i < dn2; i++) {
                    if (dr2->Ops[i].Op == MTK_VCODEC_REG_OP_READ && dr2->Ops[i].Offset == VDEC_OFF_AVC_VLD) pk2 = dr2->Ops[i].Value;
                }
                PutS("FFMPEG VDEC EXEC: ok="); PutU(ok2); PutS(" waitSt="); PutU(dr2->IrqWaitStatus);
                PutS(" irqRaw="); PutHex(dr2->IrqRawStatus); PutS(" pic278="); PutHex(dr2->BitstreamOrPicReg);
                PutS(" ms="); PutU(dt); PutS(" peek0="); PutHex(pk2); PutS("\r\n");
                PutS("FFMPEG VDEC post: MISC_A4="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_MISC+0xA4));
                PutS(" ERR270="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x270));
                PutS(" FIN274="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x274));
                PutS(" PIC278="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x278));
                PutS(" ERR284="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_AVC_VLD+0x284));
                PutS(" VLD_E8="); PutHex(ReadReg(h, MTK_VCODEC_ENGINE_VDEC, VDEC_OFF_VLD+0xE8));
                PutS("\r\n");
                uint8_t *dy2 = (uint8_t *)ZAlloc(ySz);
                XferSlot(h, sRec, MTK_VCODEC_DMA_DIR_FROM_DEVICE, 0, dy2, ySz);
                uint64_t nz2 = 0, sum2 = 0;
                for (uint32_t i = 0; i < ySz; i++) { if (dy2[i]) nz2++; sum2 += dy2[i]; }
                PutS("FFMPEG VDEC DstY: nonZero="); PutU(nz2); PutS("/"); PutU(ySz);
                PutS(" avgY="); PutU(sum2 / ySz); PutS(" first16:");
                for (int i = 0; i < 16; i++) { PutS(" "); PutHex(dy2[i]); }
                PutS("\r\n");
                ZFree(dy2);
                ZFree(dr2);
            }
            ZFree(fb);
        }
        CloseHandle(hf);
    }
    ZFree(encFrameBuf);

    ZFree(bsScan); ZFree(req); ZFree(ops); ZFree(img);
    CloseHandle(h);
    ExitProcess(0);
}
