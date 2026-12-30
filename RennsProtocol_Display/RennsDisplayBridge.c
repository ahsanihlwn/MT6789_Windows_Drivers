/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * RennsDisplayBridge — Native ARM64 Zero-UI RennsProtocol v1 USB 2.0 Mirror Bridge
 * & Hardware Silicon Self-Test.
 *
 * Uses the exact same RennsProtocol v1 wire spec, WIC JPEG tile encoder,
 * dirty-rect coalescer, USB 2.0 20 MiB/s QoS governor, and WinUSB PnP
 * auto-arrival transport as RennsDisplay.dll (UMDF 2.33 / IddCx 1.10).
 *
 * Captures frames directly from RennsProject_arm_mali.sys hardware 2x2 bilinear
 * Valhall capture shader via MaliControl.dll so USB 2.0 HDMI mirroring works
 * even on Windows installations where Control\MiniNT disables UMDF WUDFRd.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "RennsProtocol.h"
#include "RennsCodec.h"
#include "RennsUsbTransport.h"

#define MALI_CAPTURE_FMT_ABGR8888    1u
#define MALI_CAPTURE_FLAG_ASPECT_FIT (1u << 1)

typedef struct _MALI_CAPTURED_FRAME {
  const uint8_t *Data;
  uint32_t SlotIndex;
  uint32_t Width;
  uint32_t Height;
  uint32_t Pitch;
  uint32_t PixelFormat;
  uint32_t UvOffset;
  uint64_t FrameSeq;
  uint64_t QpcTimestamp;
} MALI_CAPTURED_FRAME;

typedef void *(__cdecl *PFN_MaliCtrlOpen)(void);
typedef void  (__cdecl *PFN_MaliCtrlClose)(void *);
typedef int   (__cdecl *PFN_MaliCtrlCaptureStart)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef int   (__cdecl *PFN_MaliCtrlCaptureAcquireFrame)(void *, uint32_t, MALI_CAPTURED_FRAME *);
typedef void  (__cdecl *PFN_MaliCtrlCaptureReleaseFrame)(void *);
typedef int   (__cdecl *PFN_MaliCtrlCaptureStop)(void *);

typedef struct _MALI_CAP_API {
  HMODULE Mod;
  PFN_MaliCtrlOpen Open;
  PFN_MaliCtrlClose Close;
  PFN_MaliCtrlCaptureStart Start;
  PFN_MaliCtrlCaptureAcquireFrame Acquire;
  PFN_MaliCtrlCaptureReleaseFrame Release;
  PFN_MaliCtrlCaptureStop Stop;
} MALI_CAP_API;

static bool LoadMaliControl(MALI_CAP_API *Api) {
  static const WCHAR *kPaths[] = {
    L"MaliControl.dll",
    L"C:\\Windows\\SAN_I\\Tools\\MaliControl.dll",
    L"C:\\Program Files\\RennsProject\\RMax\\MaliControl.dll",
    L"C:\\Program Files\\RennsProject\\MaliControl.dll"
  };
  memset(Api, 0, sizeof(*Api));
  for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
    Api->Mod = LoadLibraryW(kPaths[i]);
    if (Api->Mod) break;
  }
  if (!Api->Mod) return false;
  Api->Open    = (PFN_MaliCtrlOpen)GetProcAddress(Api->Mod, "MaliCtrlOpen");
  Api->Close   = (PFN_MaliCtrlClose)GetProcAddress(Api->Mod, "MaliCtrlClose");
  Api->Start   = (PFN_MaliCtrlCaptureStart)GetProcAddress(Api->Mod, "MaliCtrlCaptureStart");
  Api->Acquire = (PFN_MaliCtrlCaptureAcquireFrame)GetProcAddress(Api->Mod, "MaliCtrlCaptureAcquireFrame");
  Api->Release = (PFN_MaliCtrlCaptureReleaseFrame)GetProcAddress(Api->Mod, "MaliCtrlCaptureReleaseFrame");
  Api->Stop    = (PFN_MaliCtrlCaptureStop)GetProcAddress(Api->Mod, "MaliCtrlCaptureStop");
  if (!Api->Open || !Api->Close || !Api->Start || !Api->Acquire || !Api->Release || !Api->Stop) {
    FreeLibrary(Api->Mod);
    memset(Api, 0, sizeof(*Api));
    return false;
  }
  return true;
}

static void CopyToBgra(uint8_t *Dst, const uint8_t *Src, uint32_t W, uint32_t H,
                       uint32_t SrcPitch, bool SwapRb) {
  const uint32_t dstPitch = W * 4u;
  for (uint32_t y = 0u; y < H; ++y) {
    const uint8_t *s = Src + (size_t)y * SrcPitch;
    uint8_t *d = Dst + (size_t)y * dstPitch;
    if (!SwapRb) {
      memcpy(d, s, dstPitch);
    } else {
      for (uint32_t x = 0u; x < W; ++x) {
        d[x * 4u + 0u] = s[x * 4u + 2u]; /* B <- R */
        d[x * 4u + 1u] = s[x * 4u + 1u]; /* G <- G */
        d[x * 4u + 2u] = s[x * 4u + 0u]; /* R <- B */
        d[x * 4u + 3u] = 0xFFu;
      }
    }
  }
}

/* Tile-level 64x64 dirty-rect detector comparing current BGRA vs previous BGRA. */
static uint32_t DetectDirtyTiles(const uint8_t *Cur, const uint8_t *Prev,
                                 uint32_t W, uint32_t H,
                                 RENNS_RECT *OutRaw, uint32_t MaxOut) {
  const uint32_t tile = 64u;
  const uint32_t pitch = W * 4u;
  uint32_t count = 0u;

  for (uint32_t ty = 0u; ty < H; ty += tile) {
    uint32_t th = (ty + tile <= H) ? tile : (H - ty);
    for (uint32_t tx = 0u; tx < W; tx += tile) {
      uint32_t tw = (tx + tile <= W) ? tile : (W - tx);
      bool dirty = false;
      for (uint32_t row = 0u; row < th && !dirty; row += 2u) {
        size_t off = (size_t)(ty + row) * pitch + (size_t)tx * 4u;
        if (memcmp(Cur + off, Prev + off, (size_t)tw * 4u) != 0) {
          dirty = true;
        }
      }
      if (dirty) {
        if (count < MaxOut) {
          OutRaw[count].Left = tx;
          OutRaw[count].Top = ty;
          OutRaw[count].Right = tx + tw;
          OutRaw[count].Bottom = ty + th;
          count++;
        } else {
          OutRaw[0].Left = 0u;
          OutRaw[0].Top = 0u;
          OutRaw[0].Right = W;
          OutRaw[0].Bottom = H;
          return 1u;
        }
      }
    }
  }
  return count;
}

static volatile LONG gStopFlag = 0;

static BOOL WINAPI OnConsoleCtrl(DWORD Type) {
  (void)Type;
  InterlockedExchange(&gStopFlag, 1);
  return TRUE;
}

static int RunSelfTest(const char *OutJpgPath, uint32_t W, uint32_t H, uint32_t TargetFrames) {
  MALI_CAP_API api;
  if (!LoadMaliControl(&api)) {
    fprintf(stderr, "ERROR: Failed to load MaliControl.dll\n");
    return 10;
  }
  void *ctx = api.Open();
  if (!ctx) {
    fprintf(stderr, "ERROR: MaliCtrlOpen failed\n");
    return 11;
  }
  int rc = api.Start(ctx, W, H, 30u, 4u, MALI_CAPTURE_FLAG_ASPECT_FIT);
  if (rc == 0) {
    fprintf(stderr, "ERROR: MaliCtrlCaptureStart(%ux%u) failed rc=%d\n", W, H, rc);
    api.Close(ctx);
    return 12;
  }

  const size_t frameBytes = (size_t)W * (size_t)H * 4u;
  const size_t encCap = 2u * 1024u * 1024u;
  uint8_t *cur = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, frameBytes);
  uint8_t *prev = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, frameBytes);
  uint8_t *enc = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, encCap);
  if (!cur || !prev || !enc) {
    api.Stop(ctx);
    api.Close(ctx);
    return 13;
  }

  RENNS_BW_GOVERNOR gov;
  RennsBwInit(&gov, RENNS_USB2_BUDGET_BPS_DEFAULT);

  uint8_t edid[128];
  RennsBuildEdid128(edid);
  uint8_t edidSum = 0u;
  for (size_t i = 0; i < 128u; ++i) edidSum = (uint8_t)(edidSum + edid[i]);

  LARGE_INTEGER freq, t0, t1;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&t0);

  uint32_t captured = 0u;
  uint32_t fullEncodes = 0u;
  uint32_t staticSkipped = 0u;
  uint32_t totalPackets = 0u;
  uint64_t totalWireBytes = 0ULL;
  size_t savedJpgBytes = 0u;
  bool jpgMagicOk = false;

  for (uint32_t f = 0u; f < TargetFrames; ++f) {
    MALI_CAPTURED_FRAME fr;
    memset(&fr, 0, sizeof(fr));
    if (api.Acquire(ctx, 500u, &fr) == 0 || !fr.Data) {
      continue;
    }
    CopyToBgra(cur, fr.Data, fr.Width, fr.Height, fr.Pitch, fr.PixelFormat == MALI_CAPTURE_FMT_ABGR8888);
    api.Release(ctx);
    captured++;

    RENNS_RECT rawDirty[RENNS_MAX_DIRTY_RECTS];
    RENNS_RECT tiles[RENNS_MAX_DIRTY_RECTS];
    uint32_t tileCount = 0u;

    if (f == 0u || (f % 10u) == 0u) {
      /* Periodic keyframe (also measures full-frame encode speed & JPEG size) */
      tiles[0].Left = 0u;
      tiles[0].Top = 0u;
      tiles[0].Right = fr.Width;
      tiles[0].Bottom = fr.Height;
      tileCount = 1u;
      fullEncodes++;
    } else {
      uint32_t rawCount = DetectDirtyTiles(cur, prev, fr.Width, fr.Height, rawDirty, RENNS_MAX_DIRTY_RECTS);
      if (rawCount == 0u) {
        staticSkipped++;
      } else {
        tileCount = RennsCoalesceDirtyRects(rawDirty, rawCount, fr.Width, fr.Height, tiles, RENNS_MAX_DIRTY_RECTS);
      }
    }

    if (tileCount > 0u && RennsBwBeginFrame(&gov, (uint32_t)GetTickCount64(), 4u)) {
      for (uint32_t ti = 0u; ti < tileCount; ++ti) {
        const RENNS_RECT *tr = &tiles[ti];
        size_t encLen = RennsEncodeTileJpegWic(cur, fr.Width * 4u, tr, gov.CurrentQuality, enc, encCap);
        if (encLen > 4u) {
          RENNS_PACKET_HDR hdr;
          uint16_t flags = (ti + 1u == tileCount) ? RENNS_FLAG_COMMIT_NOW : 0u;
          if (tr->Right - tr->Left == fr.Width && tr->Bottom - tr->Top == fr.Height) {
            flags |= RENNS_FLAG_KEYFRAME;
          }
          RennsFillHeader(&hdr, RENNS_CMD_FRAME_TILE_JPEG, f + 1u,
                          (uint16_t)tr->Left, (uint16_t)tr->Top,
                          (uint16_t)(tr->Right - tr->Left), (uint16_t)(tr->Bottom - tr->Top),
                          (uint32_t)encLen, flags, gov.CurrentQuality);
          totalPackets++;
          totalWireBytes += sizeof(hdr) + encLen;
          RennsBwRecordBytes(&gov, (uint32_t)(sizeof(hdr) + encLen), (uint32_t)GetTickCount64());

          if (f == 0u && ti == 0u) {
            jpgMagicOk = (enc[0] == 0xFFu && enc[1] == 0xD8u &&
                          enc[encLen - 2u] == 0xFFu && enc[encLen - 1u] == 0xD9u);
            if (OutJpgPath && OutJpgPath[0] != '\0') {
              FILE *fp = fopen(OutJpgPath, "wb");
              if (fp) {
                fwrite(enc, 1u, encLen, fp);
                fclose(fp);
                savedJpgBytes = encLen;
              }
            }
          }
        }
      }
    }
    memcpy(prev, cur, frameBytes);
  }

  QueryPerformanceCounter(&t1);
  double elapsedSec = (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
  double fps = (elapsedSec > 0.0) ? ((double)captured / elapsedSec) : 0.0;
  double mbps = (elapsedSec > 0.0) ? (((double)totalWireBytes * 8.0) / (elapsedSec * 1000000.0)) : 0.0;
  double avgKb = (totalPackets > 0u) ? ((double)totalWireBytes / (double)totalPackets / 1024.0) : 0.0;

  api.Stop(ctx);
  api.Close(ctx);
  HeapFree(GetProcessHeap(), 0, enc);
  HeapFree(GetProcessHeap(), 0, prev);
  HeapFree(GetProcessHeap(), 0, cur);
  FreeLibrary(api.Mod);

  printf("RENNS_BRIDGE_SELFTEST: %s\n", (captured > 0u && jpgMagicOk && edidSum == 0u) ? "PASS" : "FAIL");
  printf("  Resolution    : %ux%u\n", W, H);
  printf("  FramesCaptured: %u in %.2fs (%.1f FPS)\n", captured, elapsedSec, fps);
  printf("  FullKeyframes : %u  StaticSkipped: %u  Packets: %u\n", fullEncodes, staticSkipped, totalPackets);
  printf("  AvgPacketSize : %.1f KiB  WireRate: %.2f Mbps (USB2 Cap: 167.8 Mbps)\n", avgKb, mbps);
  printf("  SampleJpg     : %zu bytes (SOI/EOI=%s) Quality=%u EDID_Sum=0x%02X\n",
         savedJpgBytes, jpgMagicOk ? "OK" : "BAD", gov.CurrentQuality, edidSum);
  return (captured > 0u && jpgMagicOk && edidSum == 0u) ? 0 : 1;
}

static void OnUsbLinkChanged(void *Ctx, bool Connected) {
  HANDLE ev = (HANDLE)Ctx;
  if (Connected && ev) SetEvent(ev);
}

static int RunDaemon(uint32_t W, uint32_t H, uint32_t Fps) {
  SetConsoleCtrlHandler(OnConsoleCtrl, TRUE);
  HANDLE wakeEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  RENNS_USB_TRANSPORT usb;
  RennsUsbInit(&usb, OnUsbLinkChanged, wakeEv);

  MALI_CAP_API api;
  if (!LoadMaliControl(&api)) {
    RennsUsbShutdown(&usb);
    CloseHandle(wakeEv);
    return 20;
  }

  const size_t frameBytes = (size_t)W * (size_t)H * 4u;
  const size_t encCap = 2u * 1024u * 1024u;
  uint8_t *cur = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, frameBytes);
  uint8_t *prev = (uint8_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, frameBytes);
  uint8_t *enc = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, encCap);

  while (!InterlockedCompareExchange(&gStopFlag, 0, 0)) {
    if (!RennsUsbIsConnected(&usb)) {
      WaitForSingleObject(wakeEv, 500u);
      continue;
    }

    void *ctx = api.Open();
    if (!ctx || api.Start(ctx, W, H, Fps, 4u, MALI_CAPTURE_FLAG_ASPECT_FIT) == 0) {
      if (ctx) api.Close(ctx);
      Sleep(500u);
      continue;
    }

    RENNS_PACKET_HDR modeHdr;
    RennsFillHeader(&modeHdr, RENNS_CMD_MODE_SET, 0u, (uint16_t)W, (uint16_t)H,
                    (uint16_t)Fps, 0u, 0u, RENNS_FLAG_KEYFRAME, RENNS_JPEG_QUALITY_MAX);
    RennsUsbSendPacket(&usb, &modeHdr, sizeof(modeHdr), NULL, 0u, NULL);

    RENNS_BW_GOVERNOR gov;
    RennsBwInit(&gov, RENNS_USB2_BUDGET_BPS_DEFAULT);
    uint32_t seq = 0u, lastLat = 0u;
    bool needKeyframe = true;

    while (!InterlockedCompareExchange(&gStopFlag, 0, 0) && RennsUsbIsConnected(&usb)) {
      MALI_CAPTURED_FRAME fr;
      memset(&fr, 0, sizeof(fr));
      if (api.Acquire(ctx, 250u, &fr) == 0 || !fr.Data) continue;
      CopyToBgra(cur, fr.Data, fr.Width, fr.Height, fr.Pitch, fr.PixelFormat == MALI_CAPTURE_FMT_ABGR8888);
      api.Release(ctx);

      RENNS_RECT rawDirty[RENNS_MAX_DIRTY_RECTS];
      RENNS_RECT tiles[RENNS_MAX_DIRTY_RECTS];
      uint32_t tileCount = 0u;
      if (needKeyframe) {
        tiles[0].Left = 0u; tiles[0].Top = 0u; tiles[0].Right = fr.Width; tiles[0].Bottom = fr.Height;
        tileCount = 1u;
        needKeyframe = false;
      } else {
        uint32_t rawCount = DetectDirtyTiles(cur, prev, fr.Width, fr.Height, rawDirty, RENNS_MAX_DIRTY_RECTS);
        if (rawCount > 0u) {
          tileCount = RennsCoalesceDirtyRects(rawDirty, rawCount, fr.Width, fr.Height, tiles, RENNS_MAX_DIRTY_RECTS);
        }
      }

      if (tileCount > 0u && RennsBwBeginFrame(&gov, (uint32_t)GetTickCount64(), lastLat)) {
        seq++;
        for (uint32_t ti = 0u; ti < tileCount; ++ti) {
          const RENNS_RECT *tr = &tiles[ti];
          uint32_t tw = tr->Right - tr->Left;
          uint32_t th = tr->Bottom - tr->Top;
          uint16_t flags = (ti + 1u == tileCount) ? RENNS_FLAG_COMMIT_NOW : 0u;
          if (tw == fr.Width && th == fr.Height) flags |= RENNS_FLAG_KEYFRAME;

          size_t encLen = RennsEncodeTileJpegWic(cur, fr.Width * 4u, tr, gov.CurrentQuality, enc, encCap);
          if (encLen > 0u) {
            RENNS_PACKET_HDR pkt;
            RennsFillHeader(&pkt, RENNS_CMD_FRAME_TILE_JPEG, seq,
                            (uint16_t)tr->Left, (uint16_t)tr->Top,
                            (uint16_t)tw, (uint16_t)th, (uint32_t)encLen, flags, gov.CurrentQuality);
            uint32_t lat = 0u;
            (void)RennsUsbSendPacket(&usb, &pkt, sizeof(pkt), enc, (uint32_t)encLen, &lat);
            lastLat = lat;
            RennsBwRecordBytes(&gov, (uint32_t)(sizeof(pkt) + encLen), (uint32_t)GetTickCount64());
          }
        }
        memcpy(prev, cur, frameBytes);
      }
    }

    api.Stop(ctx);
    api.Close(ctx);
  }

  HeapFree(GetProcessHeap(), 0, enc);
  HeapFree(GetProcessHeap(), 0, prev);
  HeapFree(GetProcessHeap(), 0, cur);
  FreeLibrary(api.Mod);
  RennsUsbShutdown(&usb);
  CloseHandle(wakeEv);
  return 0;
}

int main(int argc, char **argv) {
  (void)CoInitializeEx(NULL, COINIT_MULTITHREADED);
  int rc = 0;
  if (argc >= 2 && strcmp(argv[1], "--selftest") == 0) {
    const char *jpg = (argc >= 3) ? argv[2] : "";
    uint32_t w = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 1920u;
    uint32_t h = (argc >= 5) ? (uint32_t)atoi(argv[4]) : 1080u;
    uint32_t n = (argc >= 6) ? (uint32_t)atoi(argv[5]) : 30u;
    rc = RunSelfTest(jpg, w, h, n);
  } else if (argc >= 2 && strcmp(argv[1], "--daemon") == 0) {
    uint32_t w = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 1920u;
    uint32_t h = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 1080u;
    uint32_t fps = (argc >= 5) ? (uint32_t)atoi(argv[4]) : 30u;
    rc = RunDaemon(w, h, fps);
  } else {
    printf("RennsDisplayBridge (RennsProtocol v1 USB 2.0 Zero-UI Bridge)\n");
    printf("  --daemon [W H FPS]                Auto-PnP USB 2.0 HDMI bridge mirror\n");
    printf("  --selftest <out.jpg> [W H FRAMES] Live Mali GPU + WIC JPEG + QoS self-test\n");
  }
  CoUninitialize();
  return rc;
}

/* Freestanding CRT-minimal entry point (zero VCRUNTIME140 dependency on ARM64). */
void * __cdecl memset(void *Dst, int Val, size_t Len) {
  volatile uint8_t *p = (volatile uint8_t *)Dst;
  uint8_t b = (uint8_t)Val;
  for (size_t i = 0; i < Len; ++i) p[i] = b;
  return Dst;
}
void * __cdecl memcpy(void *Dst, const void *Src, size_t Len) {
  volatile uint8_t *d = (volatile uint8_t *)Dst;
  const volatile uint8_t *s = (const volatile uint8_t *)Src;
  for (size_t i = 0; i < Len; ++i) d[i] = s[i];
  return Dst;
}
int __cdecl memcmp(const void *A, const void *B, size_t Len) {
  const uint8_t *a = (const uint8_t *)A;
  const uint8_t *b = (const uint8_t *)B;
  for (size_t i = 0; i < Len; ++i) {
    if (a[i] != b[i]) return (int)a[i] - (int)b[i];
  }
  return 0;
}

void __cdecl RennsBridgeEntry(void) {
  const char *cmd = GetCommandLineA();
  char buf[1024];
  char *argv[16];
  int argc = 0;
  size_t bi = 0;
  const char *p = cmd;
  while (*p && argc < 16) {
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) break;
    bool quoted = (*p == '"');
    if (quoted) p++;
    argv[argc++] = &buf[bi];
    while (*p && (quoted ? (*p != '"') : (*p != ' ' && *p != '\t'))) {
      if (bi + 1 < sizeof(buf)) buf[bi++] = *p;
      p++;
    }
    if (quoted && *p == '"') p++;
    if (bi < sizeof(buf)) buf[bi++] = '\0';
  }
  int rc = main(argc, argv);
  fflush(stdout);
  fflush(stderr);
  ExitProcess((UINT)rc);
}
