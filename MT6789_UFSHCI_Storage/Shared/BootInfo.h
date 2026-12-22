/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_BOOT_INFO_H
#define MTK_UFSHCI_BOOT_INFO_H

#ifdef MTK_BOOTINFO_EDK2
#include <Base.h>
typedef UINT8 MTK_U8;
typedef UINT32 MTK_U32;
typedef UINT64 MTK_U64;
typedef UINTN MTK_UINTPTR;
#else
#include <stdint.h>
typedef uint8_t MTK_U8;
typedef uint32_t MTK_U32;
typedef uint64_t MTK_U64;
typedef uintptr_t MTK_UINTPTR;
#endif

#define MTK_BOOT_INFO_MAGIC 0x314F464E494B544DULL
#define MTK_BOOT_INFO_VERSION 2
#define MTK_MAX_RANGES 64
#define MTK_MAX_FDT_SIZE 0x400000U
#define MTK_PANEL_NAME_SIZE 128
#define MTK_PIXEL_BGRX 1
#define MTK_PIXEL_RGBX 2

typedef struct {
  MTK_U64 Base;
  MTK_U64 Size;
} MTK_MEMORY_RANGE;

typedef struct {
  MTK_U64 Magic;
  MTK_U32 Version;
  MTK_U32 Size;
  MTK_U64 FdtAddress;
  MTK_U32 FdtSize;
  MTK_U32 MemoryCount;
  MTK_U32 ReservedCount;
  MTK_U32 DisplayReady;
  MTK_MEMORY_RANGE Memory[MTK_MAX_RANGES];
  MTK_MEMORY_RANGE Reserved[MTK_MAX_RANGES];
  MTK_U64 FrameBuffer;
  MTK_U64 FrameBufferSize;
  MTK_U32 Width;
  MTK_U32 Height;
  MTK_U32 Stride;
  MTK_U32 PixelFormat;
  MTK_U32 PanelFound;
  MTK_U32 PanelInitialized;
  char PanelName[MTK_PANEL_NAME_SIZE];
  MTK_U64 TraceBuffer;
  MTK_U64 TraceBufferSize;
} MTK_BOOT_INFO;

typedef enum {
  MtkBootSuccess = 0,
  MtkBootInvalidFdt,
  MtkBootUnsupportedCells,
  MtkBootTooManyRanges,
  MtkBootInvalidRange,
  MtkBootNoMemory,
  MtkBootInvalidDisplay,
  MtkBootOverlap,
  MtkBootNotInMemory,
  MtkBootUnsupportedPlatform
} MTK_BOOT_STATUS;

/* AvailableBytes bounds the caller-owned input, including its header. */
MTK_BOOT_STATUS MtkParseBootFdt(const void *Fdt, MTK_U32 AvailableBytes,
                              MTK_BOOT_INFO *Info);
MTK_BOOT_STATUS MtkValidateBootRegion(const MTK_BOOT_INFO *Info,
                                    MTK_U64 Base, MTK_U64 Size);
int MtkRangesOverlap(MTK_U64 Base1, MTK_U64 Size1,
                     MTK_U64 Base2, MTK_U64 Size2);
typedef MTK_U32 (*MTK_READ32)(MTK_U64 Address, void *Context);
MTK_BOOT_STATUS MtkInheritScanout(MTK_BOOT_INFO *Info, MTK_READ32 Read32, void *Context);
/* Bring-up display milestones. Validated scanout shows a large decimal ID. */
void MtkPaintBootStage(const MTK_BOOT_INFO *Info, MTK_U32 Stage);
#ifdef MTK_ENABLE_VISUAL_STAGES
#define MTK_BOOT_STAGE(Info, Stage) MtkPaintBootStage((Info), (Stage))
#else
#define MTK_BOOT_STAGE(Info, Stage) ((void)0)
#endif

/* Optional diagnostic sink: existing Linux ramoops PMSG zone, never arbitrary RAM. */
void MtkConfigureTrace(MTK_BOOT_INFO *Info, const MTK_U8 *Args, MTK_U32 Length);
int MtkTraceAttach(const MTK_BOOT_INFO *Info, int Reset);
int MtkTraceReady(void);
void MtkTraceAppend(const void *Data, MTK_U64 Size);
void MtkTraceText(const char *Text);
void MtkTraceException(MTK_U64 Esr, MTK_U64 Elr, MTK_U64 Far, MTK_U64 El);

#endif
