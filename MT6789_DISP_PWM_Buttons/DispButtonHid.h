/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * HID report descriptor and encoders for MT6789 Power, Wake, Volume Up/Down.
 * Freestanding C99 (unit-testable on host and linked into MtkDispPwm.sys).
 */
#ifndef MTK_DISP_BUTTON_HID_H_
#define MTK_DISP_BUTTON_HID_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_DISP_HID_SYSTEM_ID   1U
#define MTK_DISP_HID_VOLUME_ID   2U

#define MTK_DISP_HID_SYS_POWER_DOWN  0x01U /* Usage 0x81: System Power Down */
#define MTK_DISP_HID_SYS_WAKE_UP     0x02U /* Usage 0x83: System Wake Up */

#define MTK_DISP_HID_VOL_UP_BIT      0x01U /* Usage 0xE9: Volume Increment */
#define MTK_DISP_HID_VOL_DOWN_BIT    0x02U /* Usage 0xEA: Volume Decrement */

extern const uint8_t MtkDispHidReportDescriptor[];
extern const size_t  MtkDispHidReportDescriptorSize;

int MtkDispHidEncodeSystem(uint8_t mask, uint8_t report[2]);
int MtkDispHidEncodeVolume(unsigned up, unsigned down, uint8_t report[2]);

#ifdef __cplusplus
}
#endif

#endif /* MTK_DISP_BUTTON_HID_H_ */
