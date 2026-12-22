/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * RennsProtocol v1 Codec, Dirty-Rect Coalescer, EDID 1.3 & USB 2.0 QoS Governor.
 */
#include "RennsCodec.h"
#include <string.h>

void RennsBuildEdid128(uint8_t OutEdid[128]) {
  static const uint8_t kBaseEdid[128] = {
    /* Header (0..7) */
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
    /* Manufacturer 'RNP' (R=18, N=14, P=16 -> 0x49D0 big-endian), Product 0x0001, Serial */
    0x49, 0xD0, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
    /* Week 1, Year 2026 (36), EDID 1.3 */
    0x01, 0x24, 0x01, 0x03,
    /* Digital input, 53cm x 30cm (24" 16:9), gamma 2.2 (120), DPMS/RGB/Preferred timing */
    0x80, 0x35, 0x1E, 0x78, 0x2A,
    /* Standard sRGB chromaticity */
    0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54,
    /* Established timings: 640x480@60, 800x600@60, 1024x768@60 */
    0x21, 0x08, 0x00,
    /* Standard timings: 1920x1080@60, 1600x900@60, 1280x720@60, 1920x1200@60 */
    0xD1, 0xC0, 0xA9, 0xC0, 0x81, 0xC0, 0xD1, 0x00,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    /* Detailed Timing Descriptor 1: 1920x1080 @ 60.00 Hz (148.50 MHz pixel clock) */
    0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40,
    0x58, 0x2C, 0x45, 0x00, 0x13, 0x2A, 0x21, 0x00, 0x00, 0x1E,
    /* Detailed Timing Descriptor 2: 1280x720 @ 60.00 Hz (74.25 MHz pixel clock) */
    0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20,
    0x6E, 0x28, 0x55, 0x00, 0x13, 0x2A, 0x21, 0x00, 0x00, 0x1E,
    /* Monitor Name Descriptor: "Renns HDMI" */
    0x00, 0x00, 0x00, 0xFC, 0x00, 'R', 'e', 'n', 'n', 's', ' ', 'H', 'D', 'M', 'I', 0x0A, 0x20, 0x20,
    /* Monitor Range Limits: 30..60 Hz V, 30..85 kHz H, max 170 MHz */
    0x00, 0x00, 0x00, 0xFD, 0x00, 0x1E, 0x3C, 0x1E, 0x55, 0x11, 0x00, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    /* Extension flag = 0, Checksum computed below */
    0x00, 0x00
  };
  uint8_t sum = 0u;
  memcpy(OutEdid, kBaseEdid, 128u);
  for (size_t i = 0; i < 127u; ++i) {
    sum = (uint8_t)(sum + OutEdid[i]);
  }
  OutEdid[127] = (uint8_t)(0u - sum);
}

void RennsBwInit(RENNS_BW_GOVERNOR *Gov, uint32_t BudgetBps) {
  if (!Gov) return;
  memset(Gov, 0, sizeof(*Gov));
  Gov->BudgetBytesPerSec = BudgetBps ? BudgetBps : RENNS_USB2_BUDGET_BPS_DEFAULT;
  Gov->CurrentQuality = RENNS_JPEG_QUALITY_MAX;
}

bool RennsBwBeginFrame(RENNS_BW_GOVERNOR *Gov, uint32_t NowMs, uint32_t LastSendLatencyMs) {
  if (!Gov) return true;
  if (Gov->WindowStartMs == 0u) {
    Gov->WindowStartMs = NowMs;
  }
  uint32_t elapsed = NowMs - Gov->WindowStartMs;
  if (elapsed >= 500u) {
    Gov->LastMeasuredBps = (uint32_t)(((uint64_t)Gov->WindowBytesSent * 1000ULL) / elapsed);
    Gov->WindowStartMs = NowMs;
    Gov->WindowBytesSent = 0u;
  }

  /* If USB 2.0 hub is shared with a fast flash-drive transfer, bulk latency climbs > 18 ms.
   * Smoothly step JPEG quality down to keep FPS fluid without ever starving HID/Storage;
   * recover back to Q=92 (razor-sharp desktop text) as soon as bus clears! */
  if (LastSendLatencyMs > 22u || Gov->WindowBytesSent > (Gov->BudgetBytesPerSec / 2u)) {
    if (Gov->CurrentQuality > RENNS_JPEG_QUALITY_MIN + 4u) {
      Gov->CurrentQuality -= 4u;
    } else {
      Gov->CurrentQuality = RENNS_JPEG_QUALITY_MIN;
    }
    if (Gov->WindowBytesSent > ((Gov->BudgetBytesPerSec * 3u) / 4u)) {
      Gov->FramesDroppedCongestion++;
      return false;
    }
  } else if (LastSendLatencyMs < 10u && Gov->CurrentQuality < RENNS_JPEG_QUALITY_MAX) {
    uint8_t next = (uint8_t)(Gov->CurrentQuality + 2u);
    Gov->CurrentQuality = (next > RENNS_JPEG_QUALITY_MAX) ? RENNS_JPEG_QUALITY_MAX : next;
  }

  Gov->FramesEncoded++;
  return true;
}

void RennsBwRecordBytes(RENNS_BW_GOVERNOR *Gov, uint32_t BytesSent, uint32_t NowMs) {
  if (!Gov) return;
  if (Gov->WindowStartMs == 0u) Gov->WindowStartMs = NowMs;
  Gov->WindowBytesSent += BytesSent;
  Gov->TotalBytesSent += BytesSent;
}

uint32_t RennsCoalesceDirtyRects(const RENNS_RECT *InRects, uint32_t InCount,
                                 uint32_t FrameW, uint32_t FrameH,
                                 RENNS_RECT *OutRects, uint32_t MaxOut) {
  if (!OutRects || MaxOut == 0u || FrameW == 0u || FrameH == 0u) return 0u;
  if (!InRects || InCount == 0u) {
    OutRects[0].Left = 0u;
    OutRects[0].Top = 0u;
    OutRects[0].Right = FrameW;
    OutRects[0].Bottom = FrameH;
    return 1u;
  }

  uint32_t count = 0u;
  uint64_t dirtyArea = 0ULL;
  const uint64_t fullArea = (uint64_t)FrameW * (uint64_t)FrameH;

  for (uint32_t i = 0u; i < InCount; ++i) {
    uint32_t l = InRects[i].Left & ~7u;
    uint32_t t = InRects[i].Top & ~7u;
    uint32_t r = (InRects[i].Right + 7u) & ~7u;
    uint32_t b = (InRects[i].Bottom + 7u) & ~7u;
    if (r > FrameW) r = FrameW;
    if (b > FrameH) b = FrameH;
    if (l >= r || t >= b) continue;

    /* Merge with an existing overlapping/adjacent rect if possible */
    bool merged = false;
    for (uint32_t j = 0u; j < count; ++j) {
      if (l <= OutRects[j].Right + 16u && r + 16u >= OutRects[j].Left &&
          t <= OutRects[j].Bottom + 16u && b + 16u >= OutRects[j].Top) {
        if (l < OutRects[j].Left) OutRects[j].Left = l;
        if (t < OutRects[j].Top) OutRects[j].Top = t;
        if (r > OutRects[j].Right) OutRects[j].Right = r;
        if (b > OutRects[j].Bottom) OutRects[j].Bottom = b;
        merged = true;
        break;
      }
    }
    if (!merged) {
      if (count < MaxOut) {
        OutRects[count].Left = l;
        OutRects[count].Top = t;
        OutRects[count].Right = r;
        OutRects[count].Bottom = b;
        count++;
      } else {
        /* Merge overflow into bounding box of all rects */
        if (l < OutRects[0].Left) OutRects[0].Left = l;
        if (t < OutRects[0].Top) OutRects[0].Top = t;
        if (r > OutRects[0].Right) OutRects[0].Right = r;
        if (b > OutRects[0].Bottom) OutRects[0].Bottom = b;
        for (uint32_t j = 1u; j < count; ++j) {
          if (OutRects[j].Left < OutRects[0].Left) OutRects[0].Left = OutRects[j].Left;
          if (OutRects[j].Top < OutRects[0].Top) OutRects[0].Top = OutRects[j].Top;
          if (OutRects[j].Right > OutRects[0].Right) OutRects[0].Right = OutRects[j].Right;
          if (OutRects[j].Bottom > OutRects[0].Bottom) OutRects[0].Bottom = OutRects[j].Bottom;
        }
        count = 1u;
      }
    }
  }

  for (uint32_t j = 0u; j < count; ++j) {
    dirtyArea += (uint64_t)(OutRects[j].Right - OutRects[j].Left) *
                 (uint64_t)(OutRects[j].Bottom - OutRects[j].Top);
  }
  /* If dirty regions exceed 65% of screen, emit one clean full-screen keyframe tile */
  if (count > 1u && dirtyArea * 100ULL >= fullArea * 65ULL) {
    OutRects[0].Left = 0u;
    OutRects[0].Top = 0u;
    OutRects[0].Right = FrameW;
    OutRects[0].Bottom = FrameH;
    return 1u;
  }
  return count;
}

void RennsFillHeader(RENNS_PACKET_HDR *Hdr, RENNS_CMD Cmd, uint32_t FrameSeq,
                     uint16_t X, uint16_t Y, uint16_t W, uint16_t H,
                     uint32_t PayloadBytes, uint16_t Flags, uint8_t Quality) {
  if (!Hdr) return;
  memset(Hdr, 0, sizeof(*Hdr));
  Hdr->Magic = RENNS_PROTO_MAGIC;
  Hdr->Version = RENNS_PROTO_VERSION;
  Hdr->Cmd = (uint16_t)Cmd;
  Hdr->FrameSeq = FrameSeq;
  Hdr->PayloadBytes = PayloadBytes;
  Hdr->X = X;
  Hdr->Y = Y;
  Hdr->Width = W;
  Hdr->Height = H;
  Hdr->Flags = Flags;
  Hdr->Quality = Quality;
}

uint32_t RennsCrc32(const uint8_t *Data, size_t Len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < Len; ++i) {
    crc ^= Data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return ~crc;
}

size_t RennsPackTileRgb565(const uint8_t *Bgra, uint32_t Pitch,
                           const RENNS_RECT *Rect, uint8_t *OutBuf, size_t OutCap) {
  if (!Bgra || !Rect || !OutBuf || Rect->Right <= Rect->Left || Rect->Bottom <= Rect->Top) {
    return 0u;
  }
  const uint32_t w = Rect->Right - Rect->Left;
  const uint32_t h = Rect->Bottom - Rect->Top;
  const size_t need = (size_t)w * (size_t)h * 2u;
  if (OutCap < need) return 0u;

  uint16_t *dst = (uint16_t *)OutBuf;
  for (uint32_t y = 0u; y < h; ++y) {
    const uint8_t *row = Bgra + (size_t)(Rect->Top + y) * Pitch + (size_t)Rect->Left * 4u;
    for (uint32_t x = 0u; x < w; ++x) {
      uint16_t b = (uint16_t)(row[x * 4u + 0u] >> 3);
      uint16_t g = (uint16_t)(row[x * 4u + 1u] >> 2);
      uint16_t r = (uint16_t)(row[x * 4u + 2u] >> 3);
      dst[y * w + x] = (uint16_t)((r << 11) | (g << 5) | b);
    }
  }
  return need;
}

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#include <objbase.h>

size_t RennsEncodeTileJpegWic(const uint8_t *Bgra, uint32_t Pitch,
                              const RENNS_RECT *Rect, uint8_t Quality,
                              uint8_t *OutBuf, size_t OutCap) {
  if (!Bgra || !Rect || !OutBuf || OutCap < 256u ||
      Rect->Right <= Rect->Left || Rect->Bottom <= Rect->Top) {
    return 0u;
  }
  const uint32_t w = Rect->Right - Rect->Left;
  const uint32_t h = Rect->Bottom - Rect->Top;
  const uint32_t bgrStride = w * 3u;
  const size_t bgrBytes = (size_t)bgrStride * (size_t)h;

  uint8_t *bgr = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, bgrBytes);
  if (!bgr) return 0u;

  for (uint32_t y = 0u; y < h; ++y) {
    const uint8_t *src = Bgra + (size_t)(Rect->Top + y) * Pitch + (size_t)Rect->Left * 4u;
    uint8_t *dst = bgr + (size_t)y * bgrStride;
    for (uint32_t x = 0u; x < w; ++x) {
      dst[x * 3u + 0u] = src[x * 4u + 0u];
      dst[x * 3u + 1u] = src[x * 4u + 1u];
      dst[x * 3u + 2u] = src[x * 4u + 2u];
    }
  }

  IWICImagingFactory *factory = NULL;
  IStream *memStream = NULL;
  IWICBitmapEncoder *encoder = NULL;
  IWICBitmapFrameEncode *frame = NULL;
  IPropertyBag2 *props = NULL;
  size_t encoded = 0u;

  HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory);
  if (SUCCEEDED(hr)) {
    hr = CreateStreamOnHGlobal(NULL, TRUE, &memStream);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatJpeg, NULL, &encoder);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapEncoder_Initialize(encoder, memStream, WICBitmapEncoderNoCache);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapEncoder_CreateNewFrame(encoder, &frame, &props);
  }
  if (SUCCEEDED(hr) && props) {
    PROPBAG2 opt;
    VARIANT val;
    memset(&opt, 0, sizeof(opt));
    VariantInit(&val);
    opt.pstrName = (LPOLESTR)L"ImageQuality";
    val.vt = VT_R4;
    val.fltVal = ((float)Quality) / 100.0f;
    (void)IPropertyBag2_Write(props, 1, &opt, &val);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapFrameEncode_Initialize(frame, props);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapFrameEncode_SetSize(frame, w, h);
  }
  if (SUCCEEDED(hr)) {
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    hr = IWICBitmapFrameEncode_SetPixelFormat(frame, &fmt);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapFrameEncode_WritePixels(frame, h, bgrStride, (UINT)bgrBytes, bgr);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapFrameEncode_Commit(frame);
  }
  if (SUCCEEDED(hr)) {
    hr = IWICBitmapEncoder_Commit(encoder);
  }
  if (SUCCEEDED(hr)) {
    HGLOBAL hg = NULL;
    if (SUCCEEDED(GetHGlobalFromStream(memStream, &hg)) && hg) {
      STATSTG st;
      memset(&st, 0, sizeof(st));
      if (SUCCEEDED(IStream_Stat(memStream, &st, STATFLAG_NONAME)) &&
          st.cbSize.QuadPart > 0 && st.cbSize.QuadPart <= (ULONGLONG)OutCap) {
        void *ptr = GlobalLock(hg);
        if (ptr) {
          encoded = (size_t)st.cbSize.QuadPart;
          memcpy(OutBuf, ptr, encoded);
          GlobalUnlock(hg);
        }
      }
    }
  }

  if (props) IPropertyBag2_Release(props);
  if (frame) IWICBitmapFrameEncode_Release(frame);
  if (encoder) IWICBitmapEncoder_Release(encoder);
  if (memStream) IStream_Release(memStream);
  if (factory) IWICImagingFactory_Release(factory);
  HeapFree(GetProcessHeap(), 0, bgr);
  return encoded;
}
#endif
