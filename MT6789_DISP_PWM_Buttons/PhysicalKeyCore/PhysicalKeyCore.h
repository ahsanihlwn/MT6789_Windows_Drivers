/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MT6789_PHYSICAL_KEY_CORE_H
#define MT6789_PHYSICAL_KEY_CORE_H

/* Hardware adapters supply logical pressed bits; this module does not access
 * registers, manage interrupts, or decide what a key should do. */
enum { MTK_KEY_UP = 1, MTK_KEY_DOWN = 2, MTK_KEY_POWER = 4, MTK_KEY_ALL = 7 };
typedef struct { unsigned stable, candidate, count, armed; } MTK_KEY_STATE;
typedef struct { MTK_KEY_STATE key[3]; } MTK_DISP_KEYS;
void MtkKeysInit(MTK_DISP_KEYS *state);
unsigned MtkKeysSample(MTK_DISP_KEYS *state, unsigned pressed);
#endif
