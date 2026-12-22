/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * RennsProtocol v1 — Open, Low-Latency USB 2.0 External Display Protocol
 * for RennsProject Indirect Display Driver (IddCx 1.10).
 *
 * Wire format is strictly little-endian, 32-byte framed packets over USB 2.0
 * High-Speed Bulk OUT (512-byte MPS), compatible with ANY standard USB 2.0 Hub
 * while reserving bandwidth headroom for USB HID keyboard/mouse and storage.
 */
#ifndef RENNS_PROTOCOL_H_
#define RENNS_PROTOCOL_H_

#include <stdint.h>
#include <stddef.h>

#define RENNS_PROTO_MAGIC               0x50444E52u /* 'RNDP' little-endian */
#define RENNS_PROTO_VERSION             1u

/* Custom WinUSB Device Interface GUID exposed via MS OS 2.0 descriptors by
 * RennsProtocol USB 2.0 HDMI bridge receivers:
 * {72656E6E-7370-4450-B001-52454E4E5301} */
#define RENNS_USB_GUID_INIT \
  { 0x72656E6Eu, 0x7370u, 0x4450u, { 0xB0u, 0x01u, 0x52u, 0x45u, 0x4Eu, 0x4Eu, 0x53u, 0x01u } }

/* Packet opcodes */
typedef enum {
  RENNS_CMD_HELLO           = 0x01u, /* Host -> Bridge: protocol version & caps */
  RENNS_CMD_MODE_SET        = 0x02u, /* Host -> Bridge: width, height, refresh Hz */
  RENNS_CMD_FRAME_TILE_JPEG = 0x10u, /* Host -> Bridge: JPEG-compressed dirty tile */
  RENNS_CMD_FRAME_TILE_RAW  = 0x11u, /* Host -> Bridge: raw RGB565/BGRA small tile */
  RENNS_CMD_FRAME_COMMIT    = 0x12u, /* Host -> Bridge: flip all tiles of FrameSeq */
  RENNS_CMD_KEEPALIVE       = 0x20u  /* Host -> Bridge: idle heartbeat */
} RENNS_CMD;

/* Tile flags */
#define RENNS_FLAG_KEYFRAME             (1u << 0) /* Full-frame refresh */
#define RENNS_FLAG_COMMIT_NOW           (1u << 1) /* Flip HDMI immediately after this tile */
#define RENNS_FLAG_SUBSAMPLE_420        (1u << 2) /* 4:2:0 JPEG tile */
#define RENNS_FLAG_RGB565               (1u << 3) /* Payload is 16bpp RGB565 (RAW tile) */

/* USB 2.0 High-Speed Bandwidth Governance (480 Mbps wire -> ~35 MB/s real bulk)
 * Keep display capped <= 20 MB/s so HID mouse/keyboard (< 0.1 MB/s) + concurrent
 * USB mass-storage transfers (~15 MB/s) stay fluid with zero input lag! */
#define RENNS_USB2_BUDGET_BPS_DEFAULT   (20u * 1024u * 1024u) /* 20 MiB/s */
#define RENNS_USB2_BUDGET_BPS_SHARED    (12u * 1024u * 1024u) /* 12 MiB/s under contention */
#define RENNS_JPEG_QUALITY_MAX          92u /* Razor-sharp desktop text */
#define RENNS_JPEG_QUALITY_MIN          68u /* Smooth motion under heavy USB contention */
#define RENNS_MAX_DIRTY_RECTS           16u

#pragma pack(push, 1)
typedef struct _RENNS_PACKET_HDR {
  uint32_t Magic;        /* RENNS_PROTO_MAGIC ('RNDP') */
  uint16_t Version;      /* RENNS_PROTO_VERSION (1) */
  uint16_t Cmd;          /* RENNS_CMD */
  uint32_t FrameSeq;     /* Monotonic presentation frame index */
  uint32_t PayloadBytes; /* Payload byte count following this 32-byte header */
  uint16_t X;            /* Tile X origin in pixels (or Mode Width for MODE_SET) */
  uint16_t Y;            /* Tile Y origin in pixels (or Mode Height for MODE_SET) */
  uint16_t Width;        /* Tile width in pixels (or RefreshHz for MODE_SET) */
  uint16_t Height;       /* Tile height in pixels */
  uint16_t Flags;        /* RENNS_FLAG_* */
  uint8_t  Quality;      /* JPEG quality used (0..100) */
  uint8_t  Reserved;
  uint32_t PayloadCrc32; /* Optional IEEE CRC32 (0 = skipped for speed) */
} RENNS_PACKET_HDR;
#pragma pack(pop)

/* Compile-time layout guarantee */
typedef char renns_hdr_size_assert[(sizeof(RENNS_PACKET_HDR) == 32u) ? 1 : -1];

#endif /* RENNS_PROTOCOL_H_ */
