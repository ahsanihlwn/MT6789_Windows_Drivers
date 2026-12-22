/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * MT6789 ISP 6s Camera Subsystem Control & Diagnostic IOCTL Interface.
 */
#ifndef MTK_CAM_IOCTL_H_
#define MTK_CAM_IOCTL_H_

#include <stdint.h>

#define MTK_CAM_NT_DEVICE_NAME    L"\\Device\\MtkIsp6sCamSys"
#define MTK_CAM_DOS_DEVICE_NAME   L"\\DosDevices\\MtkIsp6sCamSys"
#define MTK_CAM_USER_DEVICE_PATH  "\\\\.\\MtkIsp6sCamSys"

#ifndef FILE_DEVICE_VIDEO
#define FILE_DEVICE_VIDEO 0x00000023u
#endif

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
  (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0u
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0u
#endif

#define IOCTL_MTK_CAM_GET_STATUS \
  CTL_CODE(FILE_DEVICE_VIDEO, 0x900u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_CAM_PROBE_SENSORS \
  CTL_CODE(FILE_DEVICE_VIDEO, 0x901u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_CAM_CAPTURE_FRAME \
  CTL_CODE(FILE_DEVICE_VIDEO, 0x902u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MTK_CAM_DEBUG_REGS \
  CTL_CODE(FILE_DEVICE_VIDEO, 0x903u, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define MTK_CAM_MODE_REAR          0u  /* SK Hynix HI1333 (I2C8 @ 0x20, CSI1 -> SENINF3 -> CAMSV2) */
#define MTK_CAM_MODE_FRONT         1u  /* Samsung S5K4HAYX (I2C4 @ 0x10, CSI0 -> SENINF1 -> CAMSV3) */
#define MTK_CAM_MODE_TEST_PATTERN  2u  /* SENINF1_TG internal color bar -> CAMSV2 DMA */

#define MTK_CAM_FMT_NV12           0u
#define MTK_CAM_FMT_YUY2           1u

typedef struct _MTK_CAM_STATUS_INFO {
  uint32_t StructSize;
  uint32_t HwReady;
  uint32_t FacpVerified;
  uint32_t BtProxyReachable;
  uint32_t MappedMmioCount;
  uint32_t DmaPhysAddr;
  uint32_t DmaSizeBytes;
  uint32_t PwrStatus;
  uint32_t CamPwrCon;
  uint32_t SlotPresent[2];
  uint16_t SlotChipId[2];
  uint32_t I2cTxOk;
  uint32_t I2cTxErr;
  uint32_t FramesCaptured;
  uint32_t FramesTimeout;
  uint32_t LastIntStatus;
  uint32_t LastTgFrmSize;
  uint32_t LastCamsvCtl;
  uint32_t LastCamMuxChk;
  uint32_t ActiveStreamSlot;
  uint32_t AvStreamFramesDelivered;
  uint32_t AvStreamFramesFailed;
  uint32_t CamsysCgCon;
  uint32_t ImpIicWrapSCgSta;
  uint32_t LastProxyOpenNt;
  uint32_t LastProxyCallNt;
} MTK_CAM_STATUS_INFO;

typedef struct _MTK_CAM_PROBE_RESULT {
  uint32_t StructSize;
  uint32_t RearOk;
  uint16_t RearChipId;
  uint16_t RearExpected;
  uint32_t FrontOk;
  uint16_t FrontChipId;
  uint16_t FrontExpected;
  uint32_t I2cTxOk;
  uint32_t I2cTxErr;
  uint32_t PwrStatus;
  uint32_t CamPwrCon;
} MTK_CAM_PROBE_RESULT;

typedef struct _MTK_CAM_CAPTURE_REQ {
  uint32_t Mode;         /* MTK_CAM_MODE_* */
  uint32_t OutWidth;     /* e.g. 640 or 1280 */
  uint32_t OutHeight;    /* e.g. 480 or 720 */
  uint32_t Format;       /* MTK_CAM_FMT_NV12 or MTK_CAM_FMT_YUY2 */
  uint32_t TimeoutMs;    /* e.g. 1500 */
  uint32_t WarmupFrames; /* frames to discard for AE/sensor settle (0..4) */
} MTK_CAM_CAPTURE_REQ;

typedef struct _MTK_CAM_CAPTURE_RESP {
  uint32_t StructSize;
  uint32_t CaptureOk;
  uint32_t Mode;
  uint32_t SrcWidth;
  uint32_t SrcHeight;
  uint32_t DstWidth;
  uint32_t DstHeight;
  uint32_t Format;
  uint32_t LastIntStatus;
  uint32_t LastTgFrmSize;
  uint32_t LastCamsvCtl;
  uint32_t LastCamMuxChk;
  uint32_t RawNonZeroBytes;
  uint32_t RawSampleBytes;
  uint32_t RawMin;
  uint32_t RawMax;
  uint32_t RawAvg;
  uint32_t YMin;
  uint32_t YMax;
  uint32_t YAvg;
  uint32_t PayloadBytes;
  /* Followed immediately by PayloadBytes of NV12 or YUY2 pixel data */
} MTK_CAM_CAPTURE_RESP;

typedef struct _MTK_CAM_DEBUG_REGS_INFO {
  uint32_t StructSize;
  uint32_t CamsysCgCon;
  uint32_t Larb13NonSec0;
  uint32_t SeninfTopMuxCtrl0;
  uint32_t SeninfCamMuxEn;
  uint32_t SeninfCamMuxChk[8];  /* cam_mux 3..10 */
  uint32_t Camsv2ModEn;
  uint32_t Camsv2IntSta;
  uint32_t Camsv2TgFrmSize;
  uint32_t Camsv2FbcCtl2;
  uint32_t Camsv3ModEn;
  uint32_t Camsv3IntSta;
  uint32_t Camsv3TgFrmSize;
  uint32_t Camsv3FbcCtl2;
  uint32_t Csi0DphySta;
  uint32_t Csi1DphySta;
} MTK_CAM_DEBUG_REGS_INFO;

#endif /* MTK_CAM_IOCTL_H_ */
