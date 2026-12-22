/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * RennsProtocol v1 Dirty-Rect Coalescer, USB 2.0 Adaptive Bandwidth Governor,
 * VESA EDID 1.3 Generator, and WIC JPEG Tile Encoder.
 */
#ifndef RENNS_CODEC_H_
#define RENNS_CODEC_H_

#include "RennsProtocol.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _RENNS_RECT {
  uint32_t Left;
  uint32_t Top;
  uint32_t Right;
  uint32_t Bottom;
} RENNS_RECT;

typedef struct _RENNS_BW_GOVERNOR {
  uint32_t BudgetBytesPerSec;
  uint32_t WindowStartMs;
  uint32_t WindowBytesSent;
  uint32_t LastMeasuredBps;
  uint8_t  CurrentQuality;
  uint32_t FramesEncoded;
  uint32_t FramesDroppedCongestion;
  uint64_t TotalBytesSent;
} RENNS_BW_GOVERNOR;

/* Initialize valid 128-byte VESA EDID 1.3 block ("RennsProject HDMI", 1920x1080@60 preferred). */
void RennsBuildEdid128(uint8_t OutEdid[128]);

/* Initialize adaptive USB 2.0 bandwidth governor. */
void RennsBwInit(RENNS_BW_GOVERNOR *Gov, uint32_t BudgetBps);

/* Decide whether to encode or throttle a frame and update adaptive JPEG quality. */
bool RennsBwBeginFrame(RENNS_BW_GOVERNOR *Gov, uint32_t NowMs, uint32_t LastSendLatencyMs);

/* Record transmitted bytes after a tile or frame completes. */
void RennsBwRecordBytes(RENNS_BW_GOVERNOR *Gov, uint32_t BytesSent, uint32_t NowMs);

/* Clamp and coalesce OS dirty rects into bounded, non-overlapping tiles aligned to 8px. */
uint32_t RennsCoalesceDirtyRects(const RENNS_RECT *InRects, uint32_t InCount,
                                 uint32_t FrameW, uint32_t FrameH,
                                 RENNS_RECT *OutRects, uint32_t MaxOut);

/* Build a 32-byte RennsProtocol v1 header. */
void RennsFillHeader(RENNS_PACKET_HDR *Hdr, RENNS_CMD Cmd, uint32_t FrameSeq,
                     uint16_t X, uint16_t Y, uint16_t W, uint16_t H,
                     uint32_t PayloadBytes, uint16_t Flags, uint8_t Quality);

/* IEEE 802.3 CRC32 helper (used for handshake/control integrity & testing). */
uint32_t RennsCrc32(const uint8_t *Data, size_t Len);

/* Fast BGRA8888 -> RGB565 tile packer (zero-latency fallback for tiny cursor/text tiles <= 4 KiB). */
size_t RennsPackTileRgb565(const uint8_t *Bgra, uint32_t Pitch,
                           const RENNS_RECT *Rect, uint8_t *OutBuf, size_t OutCap);

#ifdef _WIN32
/* Encode a BGRA8888 dirty tile into a JPEG bitstream using inbox Windows WIC
 * (windowscodecs.dll). Returns encoded byte count or 0 on failure. */
size_t RennsEncodeTileJpegWic(const uint8_t *Bgra, uint32_t Pitch,
                              const RENNS_RECT *Rect, uint8_t Quality,
                              uint8_t *OutBuf, size_t OutCap);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RENNS_CODEC_H_ */
