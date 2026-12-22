/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * HID report descriptor for MT6789 Power/Wake + Volume Up/Down buttons.
 */
#include "DispButtonHid.h"

const uint8_t MtkDispHidReportDescriptor[] = {
  /* Report ID 1: Generic Desktop / System Control
   *   Bit 0: Usage 0x81 (System Power Down)
   *   Bit 1: Usage 0x83 (System Wake Up)
   *   Bits 2..7: Constant padding
   */
  0x05, 0x01,       /* Usage Page (Generic Desktop) */
  0x09, 0x80,       /* Usage (System Control) */
  0xA1, 0x01,       /* Collection (Application) */
  0x85, 0x01,       /*   Report ID (1) */
  0x09, 0x81,       /*   Usage (System Power Down) */
  0x09, 0x83,       /*   Usage (System Wake Up) */
  0x15, 0x00,       /*   Logical Minimum (0) */
  0x25, 0x01,       /*   Logical Maximum (1) */
  0x75, 0x01,       /*   Report Size (1) */
  0x95, 0x02,       /*   Report Count (2) */
  0x81, 0x02,       /*   Input (Data, Variable, Absolute) */
  0x75, 0x06,       /*   Report Size (6) */
  0x95, 0x01,       /*   Report Count (1) */
  0x81, 0x03,       /*   Input (Constant) */
  0xC0,             /* End Collection */

  /* Report ID 2: Consumer Control
   *   Bit 0: Usage 0xE9 (Volume Increment)
   *   Bit 1: Usage 0xEA (Volume Decrement)
   *   Bits 2..7: Constant padding
   */
  0x05, 0x0C,       /* Usage Page (Consumer) */
  0x09, 0x01,       /* Usage (Consumer Control) */
  0xA1, 0x01,       /* Collection (Application) */
  0x85, 0x02,       /*   Report ID (2) */
  0x09, 0xE9,       /*   Usage (Volume Increment) */
  0x09, 0xEA,       /*   Usage (Volume Decrement) */
  0x15, 0x00,       /*   Logical Minimum (0) */
  0x25, 0x01,       /*   Logical Maximum (1) */
  0x75, 0x01,       /*   Report Size (1) */
  0x95, 0x02,       /*   Report Count (2) */
  0x81, 0x02,       /*   Input (Data, Variable, Absolute) */
  0x75, 0x06,       /*   Report Size (6) */
  0x95, 0x01,       /*   Report Count (1) */
  0x81, 0x03,       /*   Input (Constant) */
  0xC0              /* End Collection */
};

const size_t MtkDispHidReportDescriptorSize = sizeof(MtkDispHidReportDescriptor);

int MtkDispHidEncodeSystem(uint8_t mask, uint8_t report[2]) {
  if (!report || (mask & (uint8_t)~0x03U) != 0U) return 0;
  report[0] = (uint8_t)MTK_DISP_HID_SYSTEM_ID;
  report[1] = mask;
  return 1;
}

int MtkDispHidEncodeVolume(unsigned up, unsigned down, uint8_t report[2]) {
  if (!report || up > 1U || down > 1U) return 0;
  report[0] = (uint8_t)MTK_DISP_HID_VOLUME_ID;
  report[1] = (uint8_t)(up | (down << 1));
  return 1;
}
