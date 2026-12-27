// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sid.h -- the SID's registers, and as tones on the SN76489 (sid.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>

void sid_reset(void);
// the C64's time (its cycles) for what comes next: before each line, or at least each list
void sid_set_time(uint64_t cycles);
// the writes go to sidpcm.c as well (the start), or not: tones only
void sid_samples(bool on);
// the sound chip's ten bytes for a list (tone low, high and volume for
// voices 0-2, the noise's volume), and the noise control byte it wants
int sid_psg(uint8_t *psg, uint8_t *noise_ctl);
uint8_t sid_voice_level(int n);
