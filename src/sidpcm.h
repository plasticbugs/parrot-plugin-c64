// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sidpcm.h -- the SID as sampled sound (sidpcm.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "arcade/arclist.h"

// the SID as it comes up, at the C64's cycle now
void sidpcm_reset(uint64_t now);
// from the cycle now on the samples are wanted again (after the tones): the
// registers as they are, and each voice's envelope and phase
typedef struct { uint8_t env; bool attack; uint32_t phase; } sidpcm_voice_t;
void sidpcm_start(uint64_t now, const uint8_t regs[25], const sidpcm_voice_t v[3]);
// a register written at the C64's cycle at (kept until its samples are made)
void sidpcm_write(uint64_t at, uint8_t reg, uint8_t byte);
// the next ARC_PCM_N samples, for arc_dac_samples(): list_q16 of the C64's
// cycles (<< 16) from where the last ones ended. True if they aren't silence.
bool sidpcm_list(int16_t s[ARC_PCM_N], uint32_t list_q16);
// writes lost because the queue was full (tests)
extern uint32_t sidpcm_lost;
