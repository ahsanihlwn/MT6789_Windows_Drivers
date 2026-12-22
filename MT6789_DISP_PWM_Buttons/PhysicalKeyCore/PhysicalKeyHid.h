/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MT6789_PHYSICAL_KEY_HID_H
#define MT6789_PHYSICAL_KEY_HID_H
/* Policy only: caller supplies normalized physical samples and transports
 * resulting events. No PMIC access, timers, HID device or wake support. */
enum { MTK_KEY_POWER=1, MTK_KEY_VOLUP=2, MTK_KEY_VOLDOWN=4 };
typedef struct { unsigned char candidate, stable, count, armed; } MTK_DISP_HID_KEY;
typedef struct { MTK_DISP_HID_KEY key[3]; } MTK_DISP_HID_BUTTONS;
typedef struct { unsigned power_release, volume_down, volume_up; } MTK_DISP_HID_EVENTS;
void MtkHidButtonsInit(MTK_DISP_HID_BUTTONS *state);
MTK_DISP_HID_EVENTS MtkHidButtonsSample(MTK_DISP_HID_BUTTONS *state, unsigned pressed);
#endif
