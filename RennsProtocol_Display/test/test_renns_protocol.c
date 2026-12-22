/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host verification suite for RennsProtocol v1 framing, EDID 1.3 checksum,
 * dirty-rect coalescing, RGB565 packer, and USB 2.0 adaptive QoS governor.
 */
#include "../RennsCodec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
  /* 1. Verify valid 128-byte VESA EDID 1.3 header & checksum == 0 */
  uint8_t edid[128];
  RennsBuildEdid128(edid);
  assert(edid[0] == 0x00 && edid[1] == 0xFF && edid[7] == 0x00);
  uint8_t sum = 0u;
  for (int i = 0; i < 128; ++i) sum = (uint8_t)(sum + edid[i]);
  assert(sum == 0u);

  /* 2. Verify 32-byte RennsProtocol header layout & magic */
  RENNS_PACKET_HDR hdr;
  RennsFillHeader(&hdr, RENNS_CMD_FRAME_TILE_JPEG, 42u, 128u, 64u, 640u, 360u,
                  18432u, RENNS_FLAG_COMMIT_NOW, 88u);
  assert(sizeof(hdr) == 32u);
  assert(hdr.Magic == RENNS_PROTO_MAGIC);
  assert(hdr.Version == RENNS_PROTO_VERSION);
  assert(hdr.Cmd == RENNS_CMD_FRAME_TILE_JPEG);
  assert(hdr.FrameSeq == 42u && hdr.PayloadBytes == 18432u && hdr.Quality == 88u);

  /* 3. Verify dirty-rect alignment, adjacent merge, and >=65% full-frame collapse */
  RENNS_RECT in1[2] = { { 13, 19, 100, 90 }, { 105, 22, 200, 95 } };
  RENNS_RECT out[8];
  uint32_t n = RennsCoalesceDirtyRects(in1, 2, 1920, 1080, out, 8);
  assert(n == 1u);
  assert(out[0].Left == 8u && out[0].Top == 16u && out[0].Right == 200u && out[0].Bottom == 96u);

  RENNS_RECT big[2] = { { 0, 0, 1200, 1080 }, { 1250, 0, 1920, 1080 } };
  n = RennsCoalesceDirtyRects(big, 2, 1920, 1080, out, 8);
  assert(n == 1u && out[0].Left == 0u && out[0].Right == 1920u && out[0].Bottom == 1080u);

  /* 4. Verify USB 2.0 bandwidth governor adapts under simulated flash-drive contention */
  RENNS_BW_GOVERNOR gov;
  RennsBwInit(&gov, RENNS_USB2_BUDGET_BPS_DEFAULT);
  assert(gov.CurrentQuality == RENNS_JPEG_QUALITY_MAX);
  for (int i = 0; i < 6; ++i) {
    assert(RennsBwBeginFrame(&gov, 1000u + (uint32_t)i * 33u, 28u));
  }
  assert(gov.CurrentQuality == RENNS_JPEG_QUALITY_MIN);
  /* Verify recovery when USB bus clears */
  for (int i = 0; i < 20; ++i) {
    assert(RennsBwBeginFrame(&gov, 2000u + (uint32_t)i * 33u, 4u));
  }
  assert(gov.CurrentQuality == RENNS_JPEG_QUALITY_MAX);

  /* 5. Verify RGB565 fast tile packer */
  uint8_t bgra[4 * 4 * 4];
  memset(bgra, 0, sizeof(bgra));
  bgra[0] = 0x00; bgra[1] = 0x00; bgra[2] = 0xFF; bgra[3] = 0xFF; /* Pure red BGRA */
  uint8_t rgb565[32];
  RENNS_RECT r4 = { 0, 0, 4, 4 };
  size_t packed = RennsPackTileRgb565(bgra, 16u, &r4, rgb565, sizeof(rgb565));
  assert(packed == 32u);
  uint16_t px0 = (uint16_t)rgb565[0] | ((uint16_t)rgb565[1] << 8);
  assert(px0 == 0xF800u);

  printf("RENNS_PROTOCOL_TESTS: ALL PASS (EDID=OK, Q_adapt=%u->%u->%u, RGB565=0x%04X)\n",
         RENNS_JPEG_QUALITY_MAX, RENNS_JPEG_QUALITY_MIN, gov.CurrentQuality, px0);
  return 0;
}
