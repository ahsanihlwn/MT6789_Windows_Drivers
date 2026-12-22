/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * KernelMode-only AW35615 I2C6 proxy IOCTL contract provided by Mtk6366Aw87391Audio.sys
 * (\Device\MtkAw87391AudioCtl) for MtkMusb20Host.sys.
 */
#ifndef MTK_AUDIO_AW35615_PROXY_H_
#define MTK_AUDIO_AW35615_PROXY_H_

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif
#include <stdint.h>

#define MTK_AUD_NT_DEVICE_NAME      L"\\Device\\MtkAw87391AudioCtl"
#define MTK_AUD_DOS_DEVICE_NAME     L"\\DosDevices\\MtkAw87391Audio"
#define FILE_DEVICE_MTK_AUD         0x8054U

#define IOCTL_MTK_AUD_I2C6_AW35615_XFER \
  CTL_CODE(FILE_DEVICE_MTK_AUD, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

#define MTK_AUD_AW35615_MAX_BYTES   7U

typedef struct _MTK_AUD_AW35615_REQ {
  uint8_t  IsWrite;          /* 0 = read, 1 = write */
  uint8_t  Reg;              /* AW35615 register address (0x00..0x43) */
  uint8_t  Len;              /* 1..MTK_AUD_AW35615_MAX_BYTES */
  uint8_t  Reserved;
  uint8_t  Data[MTK_AUD_AW35615_MAX_BYTES];
} MTK_AUD_AW35615_REQ;

typedef struct _MTK_AUD_AW35615_RESP {
  uint32_t StatusOk;
  uint8_t  Len;
  uint8_t  Reserved[3];
  uint8_t  Data[MTK_AUD_AW35615_MAX_BYTES];
} MTK_AUD_AW35615_RESP;

#endif /* MTK_AUDIO_AW35615_PROXY_H_ */
