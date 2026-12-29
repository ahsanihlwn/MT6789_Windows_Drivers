/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Shared user/kernel IOCTL contract for MT6789 Hardware Video Codec Driver
 * (MtkVcodec.sys, ACPI\SANI0010, \\.\MtkVcodec).
 */
#ifndef MTK_VCODEC_IOCTL_H_
#define MTK_VCODEC_IOCTL_H_

#include <stdint.h>

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <winioctl.h>
#endif

#define MTK_VCODEC_ABI_VERSION          2u
#define MTK_VCODEC_DOS_DEVICE_NAME      L"\\\\.\\MtkVcodec"
#define MTK_VCODEC_MAX_DMA_SLOTS        32u
#define MTK_VCODEC_MAX_SLOT_BYTES       (4u * 1024u * 1024u) /* 4 MiB per contiguous slot (1080p NV12 = 3.0 MiB) */

/* Device Interface GUID: {67890010-5643-4F44-8A4D-544B56434430} */
// {67890010-5643-4F44-8A4D-544B56434430}
DEFINE_GUID(GUID_DEVINTERFACE_MTK_VCODEC,
            0x67890010, 0x5643, 0x4F44, 0x8A, 0x4D, 0x54, 0x4B, 0x56, 0x43, 0x44, 0x30);

#define FILE_DEVICE_MTK_VCODEC          0x8010u

#define IOCTL_MTK_VCODEC_GET_CAPS \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_VCODEC_GET_STATUS \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_VCODEC_RESET_ENGINE \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_VCODEC_SET_CLOCKS \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_VCODEC_EXEC_JOB \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_VCODEC_DMA_TRANSFER \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_VCODEC_BUF_ALLOC \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x806, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define IOCTL_MTK_VCODEC_BUF_FREE \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x807, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_MTK_VCODEC_BUF_TRANSFER \
  CTL_CODE(FILE_DEVICE_MTK_VCODEC, 0x808, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#pragma pack(push, 1)

typedef struct _MTK_VCODEC_CAPS_OUT {
  uint32_t AbiVersion;
  uint32_t CodecCapMask;       /* MTK_VCODEC_CAP_MT6789_ALL (AV1 bit 6 = 0) */
  uint32_t VdecIrqGsiv;        /* 490 (GIC SPI 458) */
  uint32_t VencIrqGsiv;        /* 374 (GIC SPI 342) */
  uint64_t VdecPhysBase;       /* 0x16000000 */
  uint32_t VdecPhysLength;     /* 0x00030000 */
  uint32_t Reserved0;
  uint64_t VencPhysBase;       /* 0x17020000 */
  uint32_t VencPhysLength;     /* 0x00002000 */
  uint32_t DmaArenaBytes;      /* Contiguous <4 GiB DMA pool size */
  uint64_t DmaArenaPhysBase;   /* Contiguous <4 GiB physical base */
} MTK_VCODEC_CAPS_OUT;

typedef struct _MTK_VCODEC_STATUS_OUT {
  uint32_t AbiVersion;
  uint32_t ActiveClockMask;    /* bit 0 = VDEC, bit 1 = VENC */
  uint32_t VdecGconVdecSta;
  uint32_t VdecGconLarbSta;
  uint32_t VdecGconLatSta;
  uint32_t VdecMiscIrqReg;
  uint32_t VdecAvcVldErr270;
  uint32_t VdecAvcVldPic278;
  uint32_t VencGconCgCon;
  uint32_t VencIrqStatus;
  uint32_t VencSwResetReg;
  uint32_t Larb4BypassMask;    /* Expect 0x0FFF (12 ports MMU_EN=0) */
  uint32_t Larb7BypassMask;    /* Expect 0x01FF (9 ports MMU_EN=0) */
  uint32_t VdecIrqCount;
  uint32_t VencIrqCount;
  uint32_t D0EntryCount;
  uint32_t D0ExitCount;
  uint32_t LastVdecMiscIrq;
  uint32_t LastVencIrqRaw;
  uint32_t LastVencBsBytes;
} MTK_VCODEC_STATUS_OUT;

typedef struct _MTK_VCODEC_RESET_IN {
  uint32_t EngineMask;         /* 1 = VDEC, 2 = VENC, 3 = BOTH */
} MTK_VCODEC_RESET_IN;

typedef struct _MTK_VCODEC_RESET_OUT {
  uint32_t EngineMask;
  uint32_t VdecTimedOut;
} MTK_VCODEC_RESET_OUT;

typedef struct _MTK_VCODEC_CLOCK_IN {
  uint32_t EngineMask;         /* 1 = VDEC, 2 = VENC, 3 = BOTH */
  uint32_t Enable;             /* 0 = gate OFF, non-zero = enable ON + LARB bypass */
} MTK_VCODEC_CLOCK_IN;

typedef struct _MTK_VCODEC_REG_OP_IO {
  uint32_t Offset;
  uint32_t Value;
  uint32_t Mask;               /* Bitmask for RMW (2) and POLL (3) */
  uint32_t Op;                 /* 0 = READ, 1 = WRITE, 2 = RMW, 3 = POLL */
} MTK_VCODEC_REG_OP_IO;

#define MTK_VCODEC_JOB_FLAG_WAIT_IRQ     (1u << 0)
#define MTK_VCODEC_JOB_FLAG_RESET_FIRST  (1u << 1)
#define MTK_VCODEC_JOB_FLAG_GATE_AFTER   (1u << 2)

typedef struct _MTK_VCODEC_JOB_REQ {
  uint32_t Engine;             /* 1 = VDEC, 2 = VENC */
  uint32_t Flags;              /* MTK_VCODEC_JOB_FLAG_* */
  uint32_t TimeoutMs;          /* Clamped to [1, 5000] ms when WAIT_IRQ set */
  uint32_t OpCount;            /* 1..256 */
  uint32_t IrqWaitStatus;      /* Output: 0 = not waited, 1 = IRQ signaled, 2 = timeout */
  uint32_t IrqRawStatus;       /* Output: VDEC_MISC+0xA4 or VENC_SYS+0x5C */
  uint32_t BitstreamOrPicReg;  /* Output: VENC_SYS+0x98 or VDEC_AVC_VLD+0x278 */
  uint32_t Reserved;
  MTK_VCODEC_REG_OP_IO Ops[1]; /* Variable-length array of OpCount entries */
} MTK_VCODEC_JOB_REQ;

#define MTK_VCODEC_DMA_DIR_TO_DEVICE   0u /* User buffer -> contiguous DMA arena */
#define MTK_VCODEC_DMA_DIR_FROM_DEVICE 1u /* Contiguous DMA arena -> user buffer */

typedef struct _MTK_VCODEC_DMA_XFER {
  uint32_t Direction;          /* 0 = TO_DEVICE, 1 = FROM_DEVICE */
  uint32_t ArenaOffset;        /* Byte offset inside kernel DMA arena */
  uint32_t ByteLength;         /* Byte length (max 1 MiB per IOCTL) */
  uint32_t Reserved;
  uint64_t PhysAddrOut;        /* Output: exact <4 GiB physical address of ArenaOffset */
  uint8_t  Data[1];            /* Variable-length payload */
} MTK_VCODEC_DMA_XFER;

typedef struct _MTK_VCODEC_BUF_ALLOC_IN {
  uint32_t ByteLength;         /* Rounded up to 4 KiB; max 4 MiB per slot */
} MTK_VCODEC_BUF_ALLOC_IN;

typedef struct _MTK_VCODEC_BUF_ALLOC_OUT {
  uint32_t SlotId;             /* 0..31 handle-scoped DMA slot ID */
  uint32_t ByteLength;         /* Actual allocated size (page aligned) */
  uint64_t PhysAddr;           /* Exact <4 GiB contiguous physical address */
} MTK_VCODEC_BUF_ALLOC_OUT;

typedef struct _MTK_VCODEC_BUF_FREE_IN {
  uint32_t SlotId;             /* 0..31 */
} MTK_VCODEC_BUF_FREE_IN;

typedef struct _MTK_VCODEC_BUF_XFER {
  uint32_t SlotId;             /* 0..31 */
  uint32_t Direction;          /* 0 = TO_DEVICE, 1 = FROM_DEVICE */
  uint32_t Offset;             /* Byte offset inside slot */
  uint32_t ByteLength;         /* Byte length (max 4 MiB) */
  uint64_t PhysAddrOut;        /* Output: exact <4 GiB PA at Offset */
  uint8_t  Data[1];            /* Variable-length payload */
} MTK_VCODEC_BUF_XFER;

#pragma pack(pop)

#endif /* MTK_VCODEC_IOCTL_H_ */
