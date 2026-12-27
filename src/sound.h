// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sound.h -- each list's sound, as samples or as tones (sound.c)
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "arcade/arcscreen.h"

void sound_init(void);
// the C64's power came on (after c64_power())
void sound_power(void);
// samples (the start) or tones: from the next list on, without a click
void sound_set_samples(bool on);
bool sound_samples(void);
// the C64's cycles, << 16, to run for the next list: a TV frame, or the
// little longer a list with samples takes
uint32_t sound_cycles_q16(void);
// once the C64 has run them: the list, its sound and the picture's changes
size_t sound_list(arc_screen_t *s, arc_heal_t *h, uint8_t *out);
// no sound: for a pause (a card's write). True once the chip is silent.
size_t sound_still_list(arc_screen_t *s, arc_heal_t *h, uint8_t *out, bool *silent);
// lists with samples so far
extern uint32_t sound_pcm_lists;
