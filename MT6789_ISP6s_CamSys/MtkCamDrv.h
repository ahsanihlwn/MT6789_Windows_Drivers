/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Internal shared context between MT6789 ISP6s AVStream Driver & Capture Filters.
 */
#ifndef MTK_CAM_DRV_H_
#define MTK_CAM_DRV_H_

#include <ntddk.h>
#include <windef.h>
#include <ks.h>
#include <ksmedia.h>
#include "CamCore/MtkCamCore.h"
#include "MtkCamIoctl.h"

#define MTK_CAM_POOL_TAG       'maCM'
#define MTK_CAM_DMA_BUF_COUNT  2u
#define MTK_CAM_DMA_BYTES      (10u * 1024u * 1024u) /* 10 MiB per ping-pong slot (> 9.53 MiB 8MP RAW10) */
#define MTK_CAM_ACTIVE_NONE    0xFFFFFFFFu

/* Filter Reference GUIDs matching MtkIsp6sCamSys.inf */
/* RearCam (SK Hynix HI1333): {8A71E410-6789-4C8A-A4E2-74D108B40001} */
#define STATIC_GUID_MTK_CAM_FILTER_REAR \
  0x8a71e410L, 0x6789, 0x4c8a, { 0xa4, 0xe2, 0x74, 0xd1, 0x08, 0xb4, 0x00, 0x01 }
/* FrontCam (Samsung S5K4HAYX): {8A71E410-6789-4C8A-A4E2-74D108B40002} */
#define STATIC_GUID_MTK_CAM_FILTER_FRONT \
  0x8a71e410L, 0x6789, 0x4c8a, { 0xa4, 0xe2, 0x74, 0xd1, 0x08, 0xb4, 0x00, 0x02 }

extern const GUID GUID_MTK_CAM_FILTER_REAR;
extern const GUID GUID_MTK_CAM_FILTER_FRONT;

typedef struct _MTK_CAM_DEVICE_CTX {
  PKSDEVICE                  KsDevice;
  PVOID                      MmioBase[MTK_CAM_REG_COUNT];
  ULONG                      MmioLen[MTK_CAM_REG_COUNT];
  ULONG                      MappedCount;
  PVOID                      DmaVirt[MTK_CAM_DMA_BUF_COUNT];
  PHYSICAL_ADDRESS           DmaPhys[MTK_CAM_DMA_BUF_COUNT];
  ULONG                      DmaBytes;
  MTK_CAM_DEMOSAIC_SCRATCH  *DemosaicScratch;
  KMUTEX                     HwLock;
  MTK_CAM_OPS                Ops;
  MTK_CAM_STATE              State;
  BOOLEAN                    FacpVerified;
  BOOLEAN                    HwReady;
  BOOLEAN                    BtProxyReachable;
  BOOLEAN                    TimerBoostActive;
  PVOID                      ActivePinCtx;
  volatile LONG              ActiveStreamSlot;
  volatile LONG              AvStreamFramesDelivered;
  volatile LONG              AvStreamFramesFailed;
  NTSTATUS                   LastProxyOpenNt;
  NTSTATUS                   LastProxyCallNt;
} MTK_CAM_DEVICE_CTX;

extern const KSFILTER_DESCRIPTOR *const gMtkCamFilterDescriptors[2];
extern const KSDEVICE_DISPATCH gMtkCamDeviceDispatch;

/* Capture helper shared by Control IOCTL and AVStream pin */
ULONG MtkCamComputeRaw10Stride(ULONG width);

static __inline VOID MtkCamLock(MTK_CAM_DEVICE_CTX *ctx) {
  KeWaitForSingleObject(&ctx->HwLock, Executive, KernelMode, FALSE, NULL);
}
static __inline VOID MtkCamUnlock(MTK_CAM_DEVICE_CTX *ctx) {
  KeReleaseMutex(&ctx->HwLock, FALSE);
}

#endif /* MTK_CAM_DRV_H_ */
