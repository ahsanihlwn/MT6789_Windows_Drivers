/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Serialized read-only kernel-mode client to Mtk6366Sc89890hBat.sys (\DosDevices\Mtk6366Battery)
 * for MT6366/MT6358 PMIC TOPSTATUS (0x0028: Power bit 1, Volume Down bit 3).
 * Registers EventCategoryTargetDeviceChange (GUID_TARGET_DEVICE_QUERY_REMOVE) so
 * Mtk6366Battery can be hot-restarted/upgraded live without requiring a reboot.
 */
#ifndef MT6366_PMIC_KEY_CLIENT_H_
#define MT6366_PMIC_KEY_CLIENT_H_

#include <ntddk.h>
#include <stdint.h>

typedef struct _MT6366_PMIC_KEY_CLIENT {
  PDRIVER_OBJECT DriverObject;
  FAST_MUTEX     Lock;
  PFILE_OBJECT   BatFile;
  PDEVICE_OBJECT BatDev;
  PVOID          TargetNotifyHandle;
  ULONG          BackoffTicks;
  BOOLEAN        Initialized;
  BOOLEAN        Connected;
} MT6366_PMIC_KEY_CLIENT;

VOID    Mt6366PmicKeyClientInit(MT6366_PMIC_KEY_CLIENT *Client, PDRIVER_OBJECT DriverObject);
VOID    Mt6366PmicKeyClientClose(MT6366_PMIC_KEY_CLIENT *Client);
BOOLEAN Mt6366PmicKeyClientReadTopStatus(MT6366_PMIC_KEY_CLIENT *Client, uint16_t *OutTopStatus);

#endif /* MT6366_PMIC_KEY_CLIENT_H_ */
