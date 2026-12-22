/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * RennsDisplay — Native Windows 11 ARM64 UMDF 2.33 + IddCx 1.10
 * Zero-App Plug-and-Play USB 2.0 External Display Driver (RennsProtocol v1).
 *
 * Provider: RennsProject
 * HardwareID: Root\RennsDisplay
 *
 * Behavior:
 *   - Automatically watches USB PnP arrival/removal of any RennsProtocol USB 2.0
 *     HDMI bridge behind ANY standard USB 2.0 Hub (zero user app required).
 *   - Exposes a native Windows secondary display (1920x1080@60, 1600x900@60,
 *     1280x720@60, 1920x1200@60) directly in Windows Display Settings (Win+P).
 *   - Encodes OS-reported dirty rectangles via inbox WIC JPEG + adaptive USB 2.0
 *     bandwidth governance (20 MiB/s cap, 16 KiB packets matching MT6789 MUSB20 QoS)
 *     so USB mouse/keyboard and flash-drive transfers stay smooth concurrently.
 */
#define UMDF_VERSION_MAJOR 2
#define UMDF_VERSION_MINOR 33
#define IDDCX_VERSION_MAJOR 1
#define IDDCX_VERSION_MINOR 10

#include <windows.h>
#if defined(__clang__) && defined(__cplusplus)
/* WDK 26100 UMDF wdfdevice.h:569 forward-declares `enum _WDF_REQUEST_TYPE : int;`
 * while wdfrequest.h:36 defines `typedef enum _WDF_REQUEST_TYPE { ... }` without `: int`.
 * Match the underlying type on wdfrequest.h's enum definition so Clang C++ compiles
 * unmodified WDK headers identically to MSVC. */
#ifndef WDF_EXTERN_C
  #define WDF_EXTERN_C       extern "C"
  #define WDF_EXTERN_C_START extern "C" {
  #define WDF_EXTERN_C_END   }
#endif
WDF_EXTERN_C_START
#ifndef _Dispatch_type_
  #include <driverspecs.h>
#endif
#if defined(UMDF_DRIVER)
  #undef UMDF_DRIVER
#endif
#define UMDF_DRIVER (2)
#include <winioctl.h>
#include <ntstatus.h>
#include "WudfWdm.h"
#define WdfFunctions WdfFunctions_02033
typedef VOID (*WDFFUNC)(VOID);
extern const WDFFUNC *WdfFunctions;
#include "wdftypes.h"
#include "wdfglobals.h"
#include "wdffuncenum.h"
#include "wdfstatus.h"
#include "wdfassert.h"
#include "wdfverifier.h"
#include "wdfobject.h"
#include "wdfsync.h"
#include "wdfcore.h"
#include "wdfdriver.h"
#include "WdfQueryInterface.h"
#include "wdfmemory.h"
#include "wdfchildlist.h"
#include "wdffileobject.h"
#include "wdfdevice.h"
#include "wdfcollection.h"
#include "wdftimer.h"
#include "wdfworkitem.h"
#include "wdfinterrupt.h"
#include "wdfresource.h"
#define _WDF_REQUEST_TYPE _WDF_REQUEST_TYPE : int
#include "wdfrequest.h"
#undef _WDF_REQUEST_TYPE
WDF_EXTERN_C_END
#endif
#include <wdf.h>
#include <IddCx.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <objbase.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern "C" {
#include "RennsProtocol.h"
#include "RennsCodec.h"
#include "RennsUsbTransport.h"
}

#define RENNS_REG_PARAMS_PATH L"SYSTEM\\CurrentControlSet\\Services\\RennsDisplay\\Parameters"

typedef struct _RENNS_MODE_DEF {
  UINT Width;
  UINT Height;
  UINT VSyncHz;
} RENNS_MODE_DEF;

static const RENNS_MODE_DEF kSupportedModes[] = {
  { 1920u, 1080u, 60u }, /* Preferred (index 0) */
  { 1280u,  720u, 60u },
  { 1600u,  900u, 60u },
  { 1920u, 1200u, 60u }
};

typedef struct _RENNS_MONITOR_CTX {
  struct _RENNS_ADAPTER_CTX *AdapterCtx;
  IDDCX_SWAPCHAIN SwapChain;
  HANDLE          NextSurfaceEvent;
  HANDLE          StopEvent;
  HANDLE          WorkerThread;
  LUID            RenderLuid;
  UINT            ActiveW;
  UINT            ActiveH;
  UINT            ActiveHz;
} RENNS_MONITOR_CTX;

typedef struct _RENNS_ADAPTER_CTX {
  WDFDEVICE          WdfDevice;
  IDDCX_ADAPTER      Adapter;
  IDDCX_MONITOR      Monitor;
  CRITICAL_SECTION   MonitorLock;
  bool               MonitorArrived;
  bool               ForceVirtualMonitor;
  RENNS_USB_TRANSPORT Usb;
  uint8_t            Edid[128];
} RENNS_ADAPTER_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RENNS_ADAPTER_CTX, GetRennsAdapterCtx)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RENNS_MONITOR_CTX, GetRennsMonitorCtx)

/* ==================== Registry Config & Telemetry Helpers ==================== */

static DWORD ReadParamDword(WDFDEVICE Device, const WCHAR *Name, DWORD DefaultVal) {
  HKEY hk = NULL;
  DWORD val = DefaultVal;
  DWORD sz = sizeof(val);
  DWORD type = 0;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, RENNS_REG_PARAMS_PATH, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
    if (RegQueryValueExW(hk, Name, NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
      RegCloseKey(hk);
      return val;
    }
    RegCloseKey(hk);
  }
  if (Device != NULL) {
    WDFKEY wdfKey = NULL;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &wdfKey))) {
      UNICODE_STRING uName;
      RtlInitUnicodeString(&uName, Name);
      ULONG uVal = DefaultVal;
      if (NT_SUCCESS(WdfRegistryQueryULong(wdfKey, &uName, &uVal))) {
        val = (DWORD)uVal;
      }
      WdfRegistryClose(wdfKey);
    }
  }
  return val;
}

static void WriteParamDword(WDFDEVICE Device, const WCHAR *Name, DWORD Value) {
  /* Primary: UMDF Device Parameters key (writable by WUDFHost LOCAL SERVICE). */
  if (Device != NULL) {
    WDFKEY wdfKey = NULL;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &wdfKey))) {
      UNICODE_STRING uName;
      RtlInitUnicodeString(&uName, Name);
      (void)WdfRegistryAssignULong(wdfKey, &uName, (ULONG)Value);
      WdfRegistryClose(wdfKey);
    }
  }
  /* Best-effort mirror to Services\RennsDisplay\Parameters if writable. */
  HKEY hk = NULL;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, RENNS_REG_PARAMS_PATH, 0, NULL, 0,
                      KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
    RegSetValueExW(hk, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value));
    RegCloseKey(hk);
  }
}

/* ==================== Mode & Timing Helpers ==================== */

static void FillSignalInfo(DISPLAYCONFIG_VIDEO_SIGNAL_INFO *Sig, UINT W, UINT H, UINT Hz) {
  memset(Sig, 0, sizeof(*Sig));
  Sig->totalSize.cx = W;
  Sig->totalSize.cy = H;
  Sig->activeSize.cx = W;
  Sig->activeSize.cy = H;
  Sig->AdditionalSignalInfo.vSyncFreqDivider = 0u;
  Sig->AdditionalSignalInfo.videoStandard = 255u; /* D3DKMDT_VSS_OTHER */
  Sig->vSyncFreq.Numerator = Hz;
  Sig->vSyncFreq.Denominator = 1u;
  Sig->hSyncFreq.Numerator = Hz * H;
  Sig->hSyncFreq.Denominator = 1u;
  Sig->pixelRate = (UINT64)W * (UINT64)H * (UINT64)Hz;
  Sig->scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
}

/* ==================== SwapChain Processing & RennsProtocol Streaming ==================== */

static bool CreateRenderDevice(LUID RenderLuid, ID3D11Device **OutDev, ID3D11DeviceContext **OutCtx) {
  *OutDev = NULL;
  *OutCtx = NULL;
  IDXGIFactory1 *factory = NULL;
  IDXGIAdapter1 *chosen = NULL;

  if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) && factory) {
    IDXGIAdapter1 *cand = NULL;
    for (UINT i = 0; factory->EnumAdapters1(i, &cand) != DXGI_ERROR_NOT_FOUND; ++i) {
      DXGI_ADAPTER_DESC1 desc;
      if (SUCCEEDED(cand->GetDesc1(&desc))) {
        if (desc.AdapterLuid.LowPart == RenderLuid.LowPart &&
            desc.AdapterLuid.HighPart == RenderLuid.HighPart) {
          chosen = cand;
          break;
        }
      }
      cand->Release();
      cand = NULL;
    }
    factory->Release();
  }

  D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
  HRESULT hr = E_FAIL;
  if (chosen) {
    hr = D3D11CreateDevice((IDXGIAdapter *)chosen, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 3, D3D11_SDK_VERSION,
                           OutDev, NULL, OutCtx);
    chosen->Release();
  }
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 3, D3D11_SDK_VERSION,
                           OutDev, NULL, OutCtx);
  }
  return SUCCEEDED(hr) && *OutDev != NULL && *OutCtx != NULL;
}

static DWORD WINAPI SwapChainThreadProc(LPVOID Param) {
  RENNS_MONITOR_CTX *mctx = (RENNS_MONITOR_CTX *)Param;
  RENNS_ADAPTER_CTX *actx = mctx->AdapterCtx;
  (void)CoInitializeEx(NULL, COINIT_MULTITHREADED);

  ID3D11Device *dev = NULL;
  ID3D11DeviceContext *dctx = NULL;
  ID3D11Texture2D *staging = NULL;
  UINT stagingW = 0u, stagingH = 0u;
  DXGI_FORMAT stagingFmt = DXGI_FORMAT_UNKNOWN;

  if (!CreateRenderDevice(mctx->RenderLuid, &dev, &dctx)) {
    CoUninitialize();
    return 1u;
  }

  IDXGIDevice *dxgiDev = NULL;
  if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDev))) {
    IDARG_IN_SWAPCHAINSETDEVICE setDev;
    memset(&setDev, 0, sizeof(setDev));
    setDev.pDevice = dxgiDev;
    NTSTATUS st = IddCxSwapChainSetDevice(mctx->SwapChain, &setDev);
    dxgiDev->Release();
    if (!NT_SUCCESS(st)) {
      dctx->Release();
      dev->Release();
      CoUninitialize();
      return 2u;
    }
  }

  /* Send RennsProtocol MODE_SET handshake if USB bridge is connected */
  if (RennsUsbIsConnected(&actx->Usb)) {
    RENNS_PACKET_HDR modeHdr;
    RennsFillHeader(&modeHdr, RENNS_CMD_MODE_SET, 0u,
                    (uint16_t)mctx->ActiveW, (uint16_t)mctx->ActiveH,
                    (uint16_t)mctx->ActiveHz, 0u, 0u, RENNS_FLAG_KEYFRAME, RENNS_JPEG_QUALITY_MAX);
    RennsUsbSendPacket(&actx->Usb, &modeHdr, sizeof(modeHdr), NULL, 0u, NULL);
  }

  const size_t encCap = 2u * 1024u * 1024u; /* 2 MiB max single compressed tile */
  uint8_t *encBuf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, encCap);
  RENNS_BW_GOVERNOR gov;
  RennsBwInit(&gov, RENNS_USB2_BUDGET_BPS_DEFAULT);

  uint32_t lastSendMs = 0u;
  uint32_t frameSeq = 0u;
  HANDLE waits[2] = { mctx->StopEvent, mctx->NextSurfaceEvent };

  while (encBuf != NULL) {
    DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 250u);
    if (wr == WAIT_OBJECT_0) break; /* StopEvent */
    if (wr != WAIT_OBJECT_0 + 1) continue;

    IDARG_OUT_RELEASEANDACQUIREBUFFER bufOut;
    memset(&bufOut, 0, sizeof(bufOut));
    NTSTATUS st = IddCxSwapChainReleaseAndAcquireBuffer(mctx->SwapChain, &bufOut);
    if (st == E_PENDING || !NT_SUCCESS(st)) {
      continue;
    }

    IDXGIResource *res = bufOut.MetaData.pSurface;
    ID3D11Texture2D *tex = NULL;
    if (res && SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&tex)) && tex) {
      D3D11_TEXTURE2D_DESC desc;
      tex->GetDesc(&desc);

      if (!staging || stagingW != desc.Width || stagingH != desc.Height || stagingFmt != desc.Format) {
        if (staging) { staging->Release(); staging = NULL; }
        D3D11_TEXTURE2D_DESC sdesc = desc;
        sdesc.Usage = D3D11_USAGE_STAGING;
        sdesc.BindFlags = 0u;
        sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sdesc.MiscFlags = 0u;
        sdesc.MipLevels = 1u;
        sdesc.ArraySize = 1u;
        if (SUCCEEDED(dev->CreateTexture2D(&sdesc, NULL, &staging))) {
          stagingW = desc.Width;
          stagingH = desc.Height;
          stagingFmt = desc.Format;
        }
      }

      uint32_t nowMs = (uint32_t)GetTickCount64();
      bool wantEncode = (staging != NULL) &&
                        (RennsUsbIsConnected(&actx->Usb) || actx->ForceVirtualMonitor) &&
                        RennsBwBeginFrame(&gov, nowMs, lastSendMs);

      if (wantEncode) {
        /* Gather OS dirty rects */
        RECT osRects[RENNS_MAX_DIRTY_RECTS];
        RENNS_RECT inRects[RENNS_MAX_DIRTY_RECTS];
        RENNS_RECT tiles[RENNS_MAX_DIRTY_RECTS];
        uint32_t inCount = 0u;

        if (bufOut.MetaData.DirtyRectCount > 0u && bufOut.MetaData.DirtyRectCount <= RENNS_MAX_DIRTY_RECTS) {
          IDARG_IN_GETDIRTYRECTS inDr = { bufOut.MetaData.DirtyRectCount, osRects };
          IDARG_OUT_GETDIRTYRECTS outDr = { 0 };
          if (NT_SUCCESS(IddCxSwapChainGetDirtyRects(mctx->SwapChain, &inDr, &outDr))) {
            for (UINT i = 0u; i < outDr.DirtyRectOutCount && i < RENNS_MAX_DIRTY_RECTS; ++i) {
              inRects[inCount].Left   = (osRects[i].left > 0) ? (uint32_t)osRects[i].left : 0u;
              inRects[inCount].Top    = (osRects[i].top > 0) ? (uint32_t)osRects[i].top : 0u;
              inRects[inCount].Right  = (osRects[i].right > 0) ? (uint32_t)osRects[i].right : 0u;
              inRects[inCount].Bottom = (osRects[i].bottom > 0) ? (uint32_t)osRects[i].bottom : 0u;
              inCount++;
            }
          }
        }
        uint32_t tileCount = RennsCoalesceDirtyRects(inRects, inCount, desc.Width, desc.Height,
                                                     tiles, RENNS_MAX_DIRTY_RECTS);

        dctx->CopyResource((ID3D11Resource *)staging, (ID3D11Resource *)tex);
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(dctx->Map((ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped))) {
          frameSeq++;
          for (uint32_t ti = 0u; ti < tileCount; ++ti) {
            const RENNS_RECT *tr = &tiles[ti];
            uint32_t tw = tr->Right - tr->Left;
            uint32_t th = tr->Bottom - tr->Top;
            uint16_t flags = (ti + 1u == tileCount) ? RENNS_FLAG_COMMIT_NOW : 0u;
            if (tw == desc.Width && th == desc.Height) flags |= RENNS_FLAG_KEYFRAME;

            RENNS_CMD cmd = RENNS_CMD_FRAME_TILE_JPEG;
            size_t payloadLen = 0u;
            if (tw * th <= 1024u) {
              payloadLen = RennsPackTileRgb565((const uint8_t *)mapped.pData, mapped.RowPitch,
                                               tr, encBuf, encCap);
              cmd = RENNS_CMD_FRAME_TILE_RAW;
              flags |= RENNS_FLAG_RGB565;
            } else {
              payloadLen = RennsEncodeTileJpegWic((const uint8_t *)mapped.pData, mapped.RowPitch,
                                                  tr, gov.CurrentQuality, encBuf, encCap);
            }

            if (payloadLen > 0u) {
              RENNS_PACKET_HDR pkt;
              RennsFillHeader(&pkt, cmd, frameSeq, (uint16_t)tr->Left, (uint16_t)tr->Top,
                              (uint16_t)tw, (uint16_t)th, (uint32_t)payloadLen, flags, gov.CurrentQuality);
              if (RennsUsbIsConnected(&actx->Usb)) {
                uint32_t lat = 0u;
                (void)RennsUsbSendPacket(&actx->Usb, &pkt, sizeof(pkt), encBuf, (uint32_t)payloadLen, &lat);
                lastSendMs = lat;
              } else {
                lastSendMs = 1u;
              }
              RennsBwRecordBytes(&gov, (uint32_t)(sizeof(pkt) + payloadLen), (uint32_t)GetTickCount64());
            }
          }
          dctx->Unmap((ID3D11Resource *)staging, 0);

          if ((frameSeq % 15u) == 1u) {
            WriteParamDword(actx->WdfDevice, L"FramesEncoded", gov.FramesEncoded);
            WriteParamDword(actx->WdfDevice, L"TotalBytesKB", (DWORD)(gov.TotalBytesSent / 1024ULL));
            WriteParamDword(actx->WdfDevice, L"CurrentQuality", gov.CurrentQuality);
            WriteParamDword(actx->WdfDevice, L"ActiveWidth", desc.Width);
            WriteParamDword(actx->WdfDevice, L"ActiveHeight", desc.Height);
            WriteParamDword(actx->WdfDevice, L"UsbConnected", RennsUsbIsConnected(&actx->Usb) ? 1u : 0u);
          }
        }
      }
      tex->Release();
    }

    (void)IddCxSwapChainFinishedProcessingFrame(mctx->SwapChain);
  }

  if (encBuf) HeapFree(GetProcessHeap(), 0, encBuf);
  if (staging) staging->Release();
  dctx->Release();
  dev->Release();
  CoUninitialize();
  return 0u;
}

static void StopSwapChainWorker(RENNS_MONITOR_CTX *mctx) {
  if (!mctx) return;
  if (mctx->StopEvent) SetEvent(mctx->StopEvent);
  if (mctx->WorkerThread) {
    WaitForSingleObject(mctx->WorkerThread, 3000u);
    CloseHandle(mctx->WorkerThread);
    mctx->WorkerThread = NULL;
  }
  if (mctx->StopEvent) {
    CloseHandle(mctx->StopEvent);
    mctx->StopEvent = NULL;
  }
  mctx->SwapChain = NULL;
  mctx->NextSurfaceEvent = NULL;
}

/* ==================== Monitor Arrival / Departure (Zero-App PnP) ==================== */

static void CreateAndArriveMonitor(RENNS_ADAPTER_CTX *actx) {
  EnterCriticalSection(&actx->MonitorLock);
  if (actx->MonitorArrived || actx->Adapter == NULL) {
    LeaveCriticalSection(&actx->MonitorLock);
    return;
  }

  WDF_OBJECT_ATTRIBUTES attr;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RENNS_MONITOR_CTX);

  IDDCX_MONITOR_INFO info;
  memset(&info, 0, sizeof(info));
  info.Size = sizeof(info);
  info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
  info.ConnectorIndex = 0u;
  info.MonitorDescription.Size = sizeof(info.MonitorDescription);
  info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
  info.MonitorDescription.DataSize = sizeof(actx->Edid);
  info.MonitorDescription.pData = actx->Edid;
  CoCreateGuid(&info.MonitorContainerId);

  IDARG_IN_MONITORCREATE createIn = { &attr, &info };
  IDARG_OUT_MONITORCREATE createOut = { 0 };
  NTSTATUS st = IddCxMonitorCreate(actx->Adapter, &createIn, &createOut);
  if (NT_SUCCESS(st)) {
    RENNS_MONITOR_CTX *mctx = GetRennsMonitorCtx(createOut.MonitorObject);
    memset(mctx, 0, sizeof(*mctx));
    mctx->AdapterCtx = actx;
    mctx->ActiveW = kSupportedModes[0].Width;
    mctx->ActiveH = kSupportedModes[0].Height;
    mctx->ActiveHz = kSupportedModes[0].VSyncHz;

    IDARG_OUT_MONITORARRIVAL arrOut = { 0 };
    st = IddCxMonitorArrival(createOut.MonitorObject, &arrOut);
    if (NT_SUCCESS(st)) {
      actx->Monitor = createOut.MonitorObject;
      actx->MonitorArrived = true;
      WriteParamDword(actx->WdfDevice, L"MonitorArrived", 1u);
      WriteParamDword(actx->WdfDevice, L"OsTargetId", arrOut.OsTargetId);
    } else {
      WdfObjectDelete(createOut.MonitorObject);
    }
  }
  LeaveCriticalSection(&actx->MonitorLock);
}

static void DepartMonitor(RENNS_ADAPTER_CTX *actx) {
  EnterCriticalSection(&actx->MonitorLock);
  if (actx->MonitorArrived && actx->Monitor != NULL && !actx->ForceVirtualMonitor) {
    RENNS_MONITOR_CTX *mctx = GetRennsMonitorCtx(actx->Monitor);
    StopSwapChainWorker(mctx);
    (void)IddCxMonitorDeparture(actx->Monitor);
    actx->Monitor = NULL;
    actx->MonitorArrived = false;
    WriteParamDword(actx->WdfDevice, L"MonitorArrived", 0u);
  }
  LeaveCriticalSection(&actx->MonitorLock);
}

static void OnUsbBridgeLinkChanged(void *Ctx, bool Connected) {
  RENNS_ADAPTER_CTX *actx = (RENNS_ADAPTER_CTX *)Ctx;
  if (!actx) return;
  WriteParamDword(actx->WdfDevice, L"UsbConnected", Connected ? 1u : 0u);
  if (Connected) {
    CreateAndArriveMonitor(actx);
  } else {
    DepartMonitor(actx);
  }
}

/* ==================== IddCx 1.10 DDI Callbacks ==================== */

static NTSTATUS NTAPI EvtAdapterInitFinished(IDDCX_ADAPTER AdapterObject,
                                             const IDARG_IN_ADAPTER_INIT_FINISHED *pInArgs) {
  RENNS_ADAPTER_CTX *actx = GetRennsAdapterCtx(AdapterObject);
  if (!NT_SUCCESS(pInArgs->AdapterInitStatus)) {
    return pInArgs->AdapterInitStatus;
  }

  actx->Adapter = AdapterObject;
  actx->ForceVirtualMonitor = (ReadParamDword(actx->WdfDevice, L"ForceVirtualMonitor", 0u) != 0u);
  WriteParamDword(actx->WdfDevice, L"DriverInitialized", 1u);

  RennsUsbInit(&actx->Usb, OnUsbBridgeLinkChanged, actx);
  if (actx->ForceVirtualMonitor || RennsUsbIsConnected(&actx->Usb)) {
    CreateAndArriveMonitor(actx);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtAdapterCommitModes(IDDCX_ADAPTER AdapterObject,
                                            const IDARG_IN_COMMITMODES *pInArgs) {
  RENNS_ADAPTER_CTX *actx = GetRennsAdapterCtx(AdapterObject);
  for (UINT i = 0u; i < pInArgs->PathCount; ++i) {
    const IDDCX_PATH *path = &pInArgs->pPaths[i];
    if ((path->Flags & IDDCX_PATH_FLAGS_ACTIVE) && path->MonitorObject) {
      RENNS_MONITOR_CTX *mctx = GetRennsMonitorCtx(path->MonitorObject);
      mctx->ActiveW = path->TargetVideoSignalInfo.activeSize.cx;
      mctx->ActiveH = path->TargetVideoSignalInfo.activeSize.cy;
      mctx->ActiveHz = path->TargetVideoSignalInfo.vSyncFreq.Numerator;
      WriteParamDword(actx->WdfDevice, L"ActiveWidth", mctx->ActiveW);
      WriteParamDword(actx->WdfDevice, L"ActiveHeight", mctx->ActiveH);
    }
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtParseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION *pInArgs,
                                                 IDARG_OUT_PARSEMONITORDESCRIPTION *pOutArgs) {
  const UINT count = (UINT)(sizeof(kSupportedModes) / sizeof(kSupportedModes[0]));
  pOutArgs->MonitorModeBufferOutputCount = count;
  pOutArgs->PreferredMonitorModeIdx = 0u;

  if (pInArgs->MonitorModeBufferInputCount == 0u || pInArgs->pMonitorModes == NULL) {
    return STATUS_SUCCESS;
  }
  if (pInArgs->MonitorModeBufferInputCount < count) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  for (UINT i = 0u; i < count; ++i) {
    IDDCX_MONITOR_MODE *m = &pInArgs->pMonitorModes[i];
    memset(m, 0, sizeof(*m));
    m->Size = sizeof(*m);
    m->Origin = IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR;
    FillSignalInfo(&m->MonitorVideoSignalInfo, kSupportedModes[i].Width,
                   kSupportedModes[i].Height, kSupportedModes[i].VSyncHz);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtMonitorGetDefaultDescriptionModes(
    IDDCX_MONITOR MonitorObject,
    const IDARG_IN_GETDEFAULTDESCRIPTIONMODES *pInArgs,
    IDARG_OUT_GETDEFAULTDESCRIPTIONMODES *pOutArgs) {
  (void)MonitorObject;
  const UINT count = (UINT)(sizeof(kSupportedModes) / sizeof(kSupportedModes[0]));
  pOutArgs->DefaultMonitorModeBufferOutputCount = count;
  pOutArgs->PreferredMonitorModeIdx = 0u;
  if (pInArgs->DefaultMonitorModeBufferInputCount == 0u || pInArgs->pDefaultMonitorModes == NULL) {
    return STATUS_SUCCESS;
  }
  if (pInArgs->DefaultMonitorModeBufferInputCount < count) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  for (UINT i = 0u; i < count; ++i) {
    IDDCX_MONITOR_MODE *m = &pInArgs->pDefaultMonitorModes[i];
    memset(m, 0, sizeof(*m));
    m->Size = sizeof(*m);
    m->Origin = IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
    FillSignalInfo(&m->MonitorVideoSignalInfo, kSupportedModes[i].Width,
                   kSupportedModes[i].Height, kSupportedModes[i].VSyncHz);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtMonitorQueryTargetModes(IDDCX_MONITOR MonitorObject,
                                                 const IDARG_IN_QUERYTARGETMODES *pInArgs,
                                                 IDARG_OUT_QUERYTARGETMODES *pOutArgs) {
  (void)MonitorObject;
  const UINT count = (UINT)(sizeof(kSupportedModes) / sizeof(kSupportedModes[0]));
  pOutArgs->TargetModeBufferOutputCount = count;
  if (pInArgs->TargetModeBufferInputCount == 0u || pInArgs->pTargetModes == NULL) {
    return STATUS_SUCCESS;
  }
  if (pInArgs->TargetModeBufferInputCount < count) {
    return STATUS_BUFFER_TOO_SMALL;
  }
  for (UINT i = 0u; i < count; ++i) {
    IDDCX_TARGET_MODE *t = &pInArgs->pTargetModes[i];
    memset(t, 0, sizeof(*t));
    t->Size = sizeof(*t);
    FillSignalInfo(&t->TargetVideoSignalInfo.targetVideoSignalInfo,
                   kSupportedModes[i].Width, kSupportedModes[i].Height, kSupportedModes[i].VSyncHz);
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtMonitorAssignSwapChain(IDDCX_MONITOR MonitorObject,
                                                const IDARG_IN_SETSWAPCHAIN *pInArgs) {
  RENNS_MONITOR_CTX *mctx = GetRennsMonitorCtx(MonitorObject);
  StopSwapChainWorker(mctx);

  mctx->SwapChain = pInArgs->hSwapChain;
  mctx->NextSurfaceEvent = pInArgs->hNextSurfaceAvailable;
  mctx->RenderLuid = pInArgs->RenderAdapterLuid;
  mctx->StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!mctx->StopEvent) return STATUS_INSUFFICIENT_RESOURCES;

  mctx->WorkerThread = CreateThread(NULL, 0, SwapChainThreadProc, mctx, 0, NULL);
  if (!mctx->WorkerThread) {
    CloseHandle(mctx->StopEvent);
    mctx->StopEvent = NULL;
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  return STATUS_SUCCESS;
}

static NTSTATUS NTAPI EvtMonitorUnassignSwapChain(IDDCX_MONITOR MonitorObject) {
  RENNS_MONITOR_CTX *mctx = GetRennsMonitorCtx(MonitorObject);
  StopSwapChainWorker(mctx);
  return STATUS_SUCCESS;
}

/* ==================== WDF / UMDF 2.33 Lifecycle ==================== */

static NTSTATUS NTAPI EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
  (void)PreviousState;
  RENNS_ADAPTER_CTX *devCtx = GetRennsAdapterCtx(Device);
  if (devCtx->Adapter != NULL) return STATUS_SUCCESS;

  IDDCX_ENDPOINT_VERSION hwVer = { sizeof(IDDCX_ENDPOINT_VERSION), 1u, 0u, 0u, 0u };
  IDDCX_ENDPOINT_VERSION fwVer = { sizeof(IDDCX_ENDPOINT_VERSION), 1u, 0u, 0u, 0u };
  IDDCX_ADAPTER_CAPS caps;
  memset(&caps, 0, sizeof(caps));
  caps.Size = sizeof(caps);
  caps.Flags = IDDCX_ADAPTER_FLAGS_PREFER_PRECISE_PRESENT_REGIONS;
  caps.MaxMonitorsSupported = 1u;
  caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
  caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_USB;
  caps.EndPointDiagnostics.pEndPointFriendlyName = L"RennsProtocol USB 2.0 HDMI Display";
  caps.EndPointDiagnostics.pEndPointModelName = L"RennsDisplay v1";
  caps.EndPointDiagnostics.pEndPointManufacturerName = L"RennsProject";
  caps.EndPointDiagnostics.pHardwareVersion = &hwVer;
  caps.EndPointDiagnostics.pFirmwareVersion = &fwVer;
  caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;

  WDF_OBJECT_ATTRIBUTES attr;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RENNS_ADAPTER_CTX);

  IDARG_IN_ADAPTER_INIT initIn = { Device, &caps, &attr };
  IDARG_OUT_ADAPTER_INIT initOut = { 0 };
  NTSTATUS st = IddCxAdapterInitAsync(&initIn, &initOut);
  if (NT_SUCCESS(st)) {
    RENNS_ADAPTER_CTX *actx = GetRennsAdapterCtx(initOut.AdapterObject);
    memset(actx, 0, sizeof(*actx));
    actx->WdfDevice = Device;
    actx->Adapter = initOut.AdapterObject;
    InitializeCriticalSection(&actx->MonitorLock);
    RennsBuildEdid128(actx->Edid);
    devCtx->Adapter = initOut.AdapterObject;
  }
  return st;
}

static VOID NTAPI EvtDeviceCleanup(WDFOBJECT Object) {
  RENNS_ADAPTER_CTX *devCtx = GetRennsAdapterCtx(Object);
  if (devCtx && devCtx->Adapter) {
    RENNS_ADAPTER_CTX *actx = GetRennsAdapterCtx(devCtx->Adapter);
    if (actx) {
      actx->ForceVirtualMonitor = false;
      RennsUsbShutdown(&actx->Usb);
      DepartMonitor(actx);
      DeleteCriticalSection(&actx->MonitorLock);
    }
    devCtx->Adapter = NULL;
  }
}

static NTSTATUS NTAPI EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
  (void)Driver;
  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDeviceD0Entry = EvtDeviceD0Entry;
  WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

  IDD_CX_CLIENT_CONFIG cfg;
  IDD_CX_CLIENT_CONFIG_INIT(&cfg);
  cfg.EvtIddCxAdapterInitFinished = EvtAdapterInitFinished;
  cfg.EvtIddCxAdapterCommitModes = EvtAdapterCommitModes;
  cfg.EvtIddCxParseMonitorDescription = EvtParseMonitorDescription;
  cfg.EvtIddCxMonitorGetDefaultDescriptionModes = EvtMonitorGetDefaultDescriptionModes;
  cfg.EvtIddCxMonitorQueryTargetModes = EvtMonitorQueryTargetModes;
  cfg.EvtIddCxMonitorAssignSwapChain = EvtMonitorAssignSwapChain;
  cfg.EvtIddCxMonitorUnassignSwapChain = EvtMonitorUnassignSwapChain;

  NTSTATUS st = IddCxDeviceInitConfig(DeviceInit, &cfg);
  if (!NT_SUCCESS(st)) return st;

  WDF_OBJECT_ATTRIBUTES attr;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RENNS_ADAPTER_CTX);
  attr.EvtCleanupCallback = EvtDeviceCleanup;

  WDFDEVICE device = NULL;
  st = WdfDeviceCreate(&DeviceInit, &attr, &device);
  if (!NT_SUCCESS(st)) return st;

  RENNS_ADAPTER_CTX *devCtx = GetRennsAdapterCtx(device);
  memset(devCtx, 0, sizeof(*devCtx));
  devCtx->WdfDevice = device;

  return IddCxDeviceInitialize(device);
}

/* Minimal freestanding memset/memcpy so RennsDisplay.dll has zero VCRUNTIME140 dependency. */
extern "C" void * __cdecl memset(void *Dst, int Val, size_t Len) {
  volatile uint8_t *p = (volatile uint8_t *)Dst;
  uint8_t b = (uint8_t)Val;
  for (size_t i = 0; i < Len; ++i) p[i] = b;
  return Dst;
}

extern "C" void * __cdecl memcpy(void *Dst, const void *Src, size_t Len) {
  volatile uint8_t *d = (volatile uint8_t *)Dst;
  const volatile uint8_t *s = (const volatile uint8_t *)Src;
  for (size_t i = 0; i < Len; ++i) d[i] = s[i];
  return Dst;
}

extern "C" BOOL WINAPI DllMain(HINSTANCE Instance, DWORD Reason, LPVOID Reserved) {
  (void)Reserved;
  if (Reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(Instance);
  }
  return TRUE;
}

extern "C" NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
  WDF_DRIVER_CONFIG cfg;
  WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
  return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
