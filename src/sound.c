// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sound.c -- each list's sound.
//
// Samples: sidpcm.c's, on the SN76489's three tones used as a DAC
// (lib/arcade's arcdac), 100 in each list, the lists back to back
// (arc_screen_pcm_list). Such a list carries about a third of the picture's
// bytes a plain one does. So when the SID has been silent for a while the
// lists are plain again, until it isn't: sidpcm.c goes on counting, and the
// list it's heard in is the first with samples.
//
// The DAC rests at its middle and silence is its bottom. Going from one to
// the other at once is a click, so the level slides: up in one list, before
// the first sound has got anywhere, and down in four.
//
// Tones: sid.c's ten bytes a list, plain lists only.
#include "sound.h"

#include <string.h>

#include "arcade/arcdac.h"
#include "c64.h"
#include "sid.h"
#include "sidpcm.h"

// a TV frame (262 x 228 of the console's 3,579,545 Hz) and a list with samples
#define TV_T (262u * 228)

#define SILENT_LISTS 120                // two seconds of silence, then plain lists
#define UP   (32767 / ARC_PCM_N + 1)    // the slide's steps, of 32,767, a sample
#define DOWN (32767 / (4 * ARC_PCM_N) + 1)

static arc_dac_t dac;
static bool want = true;                // samples (the setting)
static bool pcm;                        // the last list had samples
static int32_t under;                   // how far under its middle the DAC is: 32,767 silence, 0 the middle
static uint16_t silent;                 // lists of silence
static uint8_t noise_was;
static uint8_t lists;
uint32_t sound_pcm_lists;

void sound_init(void)
{
    arc_dac_init(&dac);
    under = 32767;
    sid_samples(want);
}

void sound_power(void)
{
    silent = 0;
    noise_was = 0;
}

void sound_set_samples(bool on)
{
    want = on;
    if (on) sid_samples(true);          // (between lists: from the next one's start)
}
bool sound_samples(void) { return want; }

uint32_t sound_cycles_q16(void)
{
    return (uint32_t)((uint64_t)(pcm ? ARC_PCM_PERIOD_T : TV_T) * c64_timing.clock_hz * 65536 / ARC_CONSOLE_HZ);
}

static size_t samples_list(arc_screen_t *s, arc_heal_t *h, uint8_t *out, int16_t *x, bool up)
{
    if (up ? under : under < 32767) {
        for (int k = 0; k < ARC_PCM_N; k++) {
            if (up) under = under > UP ? under - UP : 0;
            else under = under < 32767 - DOWN ? under + DOWN : 32767;
            // (smooth at both ends: the slide's square from the bottom, and from the top)
            const int32_t a = under >> 1, b = 16384 - a;
            const int32_t w = a < 8192 ? a * a >> 13 : 16384 - (b * b >> 13);
            x[k] = (int16_t)((x[k] * (16384 - w) >> 14) - 2 * w + (w ? 1 : 0));
        }
    }
    // (arcdac's rise from silence takes 43 ms, a note's start with it: the slide is this file's)
    if (!dac.on) {
        dac.on = true;
        dac.att[0] = dac.att[1] = dac.att[2] = 15;
    }
    dac.gain = 32;
    pcm = true;
    sound_pcm_lists++;
    arc_heal_tables(h, s, 32);
    const arc_pcm_t *p = arc_dac_samples(&dac, x, ARC_PCM_N);
    return arc_heal_list(h, s, out, arc_screen_pcm_list(s, out, p));
}

static size_t silent_list(arc_screen_t *s, arc_heal_t *h, uint8_t *out)
{
    uint8_t off[10];
    const int n = arc_dac_silence(&dac, off);
    pcm = false;
    noise_was = 0;
    return arc_screen_plain_list_heal(s, h, out, off, n, 32, 32);
}

size_t sound_list(arc_screen_t *s, arc_heal_t *h, uint8_t *out)
{
    static int16_t x[ARC_PCM_N];
    if (want) {
        const bool heard = sidpcm_list(x, sound_cycles_q16());
        if (heard) silent = 0;
        else if (silent < SILENT_LISTS) silent++;
        if (silent < SILENT_LISTS && (heard || pcm)) return samples_list(s, h, out, x, true);
        if (pcm && under < 32767) return samples_list(s, h, out, x, false);
        return silent_list(s, h, out);
    }
    if (pcm && under < 32767) {         // the setting just changed: down first, with what was left to hear
        sidpcm_list(x, sound_cycles_q16());
        const size_t n = samples_list(s, h, out, x, false);
        if (under == 32767) sid_samples(false);
        return n;
    }
    sid_samples(false);
    pcm = false;
    dac.on = false;
    uint8_t psg[11], ctl;
    int n = sid_psg(psg, &ctl);
    // the noise's control when it changes (and now and then)
    if (ctl != noise_was || (++lists & 127) == 0) {
        psg[n++] = ctl;
        noise_was = ctl;
    }
    return arc_screen_plain_list_heal(s, h, out, psg, n, 32, 32);
}

size_t sound_still_list(arc_screen_t *s, arc_heal_t *h, uint8_t *out, bool *is_silent)
{
    static int16_t x[ARC_PCM_N];
    if (pcm && under < 32767) {
        memset(x, 0, sizeof x);
        *is_silent = false;
        return samples_list(s, h, out, x, false);
    }
    *is_silent = true;
    return silent_list(s, h, out);
}
