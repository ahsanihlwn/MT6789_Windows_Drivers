/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "PhysicalKeyCore.h"

#define MTK_DISP_STABLE_SAMPLES 3U

void MtkKeysInit(MTK_DISP_KEYS *state) {
  unsigned i;
  if (!state) return;
  for (i = 0; i < 3; ++i) {
    state->key[i].stable = 0;
    state->key[i].candidate = 0;
    state->key[i].count = 0;
    state->key[i].armed = 0;
  }
}

unsigned MtkKeysSample(MTK_DISP_KEYS *state, unsigned pressed) {
  unsigned i, result = 0;
  if (!state) return 0;
  for (i = 0; i < 3; ++i) {
    MTK_KEY_STATE *key = &state->key[i];
    unsigned bit = 1U << i;
    unsigned sample = (pressed & bit) != 0;
    if (sample != key->candidate) {
      key->candidate = sample;
      key->count = 1;
    } else if (key->count < MTK_DISP_STABLE_SAMPLES) {
      ++key->count;
    }
    if (key->count != MTK_DISP_STABLE_SAMPLES) continue;
    if (!sample) {
      key->armed = 1;
      key->stable = 0;
    } else if (!key->stable) {
      key->stable = 1;
      if (key->armed) result |= bit;
      key->armed = 0;
    }
  }
  return result;
}
