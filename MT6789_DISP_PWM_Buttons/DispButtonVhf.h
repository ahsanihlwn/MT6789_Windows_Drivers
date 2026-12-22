/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Virtual HID Framework (VHF) transport for MtkDispPwm buttons.
 */
#ifndef MTK_DISP_BUTTON_VHF_H_
#define MTK_DISP_BUTTON_VHF_H_

#include <ntddk.h>
#include <vhf.h>

typedef struct _MTK_DISP_VHF {
  VHFHANDLE Handle;
  BOOLEAN   Started;
  UCHAR     LastVolumeMask;
  UCHAR     LastSystemMask;
} MTK_DISP_VHF;

NTSTATUS MtkDispVhfStart(MTK_DISP_VHF *Vhf, PDEVICE_OBJECT DeviceObject);
NTSTATUS MtkDispVhfSetVolume(MTK_DISP_VHF *Vhf, UCHAR Up, UCHAR Down);
NTSTATUS MtkDispVhfPulseSystem(MTK_DISP_VHF *Vhf, UCHAR SystemMask);
VOID     MtkDispVhfClose(MTK_DISP_VHF *Vhf);

#endif /* MTK_DISP_BUTTON_VHF_H_ */
