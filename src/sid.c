// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sid.c -- the C64's SID: its registers, and what they sound like on the
// console two ways (sound.c picks one, by the game's setting).
//
// As samples: every write goes on to sidpcm.c, which is the SID itself.
//
// As tones, here: each voice's envelope is counted as the SID counts it, and
// at each list the three voices become the SN76489's three tones (or its
// noise), with the SID's pitch and the envelope's level.
//
//   pitch    the SID's 16-bit frequency, F * the C64's clock / 2^24 Hz (4% higher
//            on NTSC), as the SN76489's 10-bit divider. The chip's lowest note is
//            109 Hz: a voice that goes under it plays octaves up, all of its
//            low notes as many (octaves_of), so a bass keeps its tune
//   level    envelope (0-255) x master volume ($D418, 0-15), in the
//            chip's 2 dB steps
//   noise    a voice playing noise goes to the noise channel (the loudest
//            one if more than one does), clocked by the third tone at the
//            SID's own rate. The voice's tone is free then, so voice 3's
//            moves there if it's another's
//   lost     the wave (all are squares), the filter, ring modulation, sync,
//            the pulse's width (but 0 and 4095, which are silence), and
//            samples played through the volume register (a voice changing
//            $D418 hundreds of times a picture: the volume then stays at
//            the loudest)
//
// $D41B (voice 3's oscillator, which games read for random numbers) and
// $D41C (its envelope) read back as the SID would give them, near enough.
#include <math.h>
#include <string.h>
#include "c64.h"
#include "machine.h"
#include "sid.h"
#include "sidpcm.h"

static uint8_t regs[32];

typedef enum { ENV_ATTACK, ENV_DECAY, ENV_RELEASE } env_state_t;

typedef struct {
    env_state_t state;
    uint8_t level;          // 0-255
    uint32_t acc;           // cycles towards the next step
    uint64_t at;            // the C64's cycle it's counted to
    bool gate;
    uint64_t phase_at;      // the oscillator's phase at phase_at (for $D41B)
    uint32_t phase;
} voice_t;

static voice_t v[3];
static uint64_t now_cycles;
static uint32_t vol_writes;         // $D418 writes since the last list
static bool digi;                   // samples through $D418: hold the volume
static uint8_t digi_lists;
static bool samples = true;         // the writes go to sidpcm.c too
static uint8_t up[3], up_lists[3];  // octaves_of's: a voice's octaves up, and the lists they hold for

static void env_run(int n);
static void osc_run(int n);

// cycles a step of the envelope counter takes, by rate (the SID's table)
static const uint16_t rate_period[16] = {
    9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251,
};

void sid_reset(void)
{
    memset(regs, 0, sizeof regs);
    memset(v, 0, sizeof v);
    for (int i = 0; i < 3; i++) v[i].state = ENV_RELEASE;
    vol_writes = 0;
    digi = false;
    memset(up, 0, sizeof up);
    memset(up_lists, 0, sizeof up_lists);
    now_cycles = c64_cycles;
    for (int i = 0; i < 3; i++) v[i].at = v[i].phase_at = now_cycles;
    sidpcm_reset(now_cycles);
}

void sid_set_time(uint64_t cycles) { if (cycles > now_cycles) now_cycles = cycles; }

void sid_samples(bool on)
{
    if (on && !samples) {
        sidpcm_voice_t w[3];
        for (int i = 0; i < 3; i++) {
            env_run(i);
            osc_run(i);
            w[i] = (sidpcm_voice_t){v[i].level, v[i].state == ENV_ATTACK, v[i].phase};
        }
        sidpcm_start(c64_cycles, regs, w);
    }
    samples = on;
}

// the decay and release's slower steps at low levels (the SID's exponential counter)
static inline uint32_t exp_period(uint8_t level)
{
    return level >= 93 ? 1 : level >= 54 ? 2 : level >= 26 ? 4 : level >= 14 ? 8 : level >= 6 ? 16 : 30;
}

static void env_run(int n)
{
    voice_t *w = &v[n];
    uint64_t dt = now_cycles - w->at;
    w->at = now_cycles;
    if (dt > 0x1000000) dt = 0x1000000;
    uint32_t c = w->acc + (uint32_t)dt;
    const uint8_t *r = regs + 7 * n;
    for (;;) {
        if (w->state == ENV_ATTACK) {
            const uint32_t p = rate_period[r[5] >> 4];
            if (c < p) break;
            uint32_t steps = c / p, room = 255 - w->level;
            if (steps >= room) {
                c -= room * p;
                w->level = 255;
                w->state = ENV_DECAY;
                continue;
            }
            w->level += steps;
            c -= steps * p;
            break;
        }
        const uint8_t sustain = (r[6] >> 4) * 17;
        const uint8_t floor = w->state == ENV_DECAY ? sustain : 0;
        if (w->level <= floor) {
            c = 0;
            break;
        }
        const uint32_t p = rate_period[w->state == ENV_DECAY ? (r[5] & 15) : (r[6] & 15)] * exp_period(w->level);
        if (c < p) break;
        c -= p;
        w->level--;
    }
    w->acc = c;
}

static void osc_run(int n)
{
    voice_t *w = &v[n];
    const uint32_t f = regs[7 * n] | regs[7 * n + 1] << 8;
    w->phase = (uint32_t)(w->phase + f * (now_cycles - w->phase_at)) & 0xffffff;
    w->phase_at = now_cycles;
}

uint8_t sid_read(uint8_t adr)
{
    switch (adr) {
        case 0x19: case 0x1a:       // paddles: none
            return 0xff;
        case 0x1b: {                // voice 3's oscillator
            osc_run(2);
            const uint8_t ctl = regs[0x12];
            const uint32_t ph = v[2].phase;
            uint8_t out = 0xff;
            bool any = false;
            if (ctl & 0x80) { out &= c64_rand(); any = true; }
            if (ctl & 0x40) {
                const uint32_t pw = (regs[0x10] | regs[0x11] << 8) & 0xfff;
                out &= (ph >> 12) >= pw ? 0xff : 0x00;
                any = true;
            }
            if (ctl & 0x20) { out &= (uint8_t)(ph >> 16); any = true; }
            if (ctl & 0x10) {
                const uint32_t t = ph & 0x800000 ? ~ph : ph;
                out &= (uint8_t)(t >> 15);
                any = true;
            }
            return any ? out : 0;
        }
        case 0x1c:                  // voice 3's envelope
            env_run(2);
            return v[2].level;
        default:
            return 0;
    }
}

void sid_write_at(uint8_t adr, uint8_t byte, int cycle)
{
    if (adr > 0x18) return;
    const uint64_t at = c64_cycles + (uint32_t)(cycle > 0 ? cycle : 0);
    if (samples) sidpcm_write(at, adr, byte);
    sid_set_time(at);
    const int n = adr < 21 ? adr / 7 : -1;
    if (n >= 0) {
        env_run(n);
        if (adr % 7 <= 1) osc_run(n);
    }
    regs[adr] = byte;
    if (n >= 0 && adr % 7 == 4) {           // control: the gate
        const bool gate = byte & 1;
        if (gate && !v[n].gate) v[n].state = ENV_ATTACK;
        else if (!gate && v[n].gate) v[n].state = ENV_RELEASE;
        v[n].gate = gate;
        if (byte & 0x08) v[n].phase = 0;    // test bit: the oscillator held at 0
    }
    if (adr == 0x18) vol_writes++;
}

// ---- the SN76489 --------------------------------------------------------------------
#define SN_CLOCK 3579545u

// level 0-255 -> attenuation 0-15 (2 dB steps; 15 off)
static uint8_t att_of[256];
static bool tables_made;

static void make_tables(void)
{
    for (int i = 0; i < 256; i++) {
        if (i == 0) {
            att_of[i] = 15;
            continue;
        }
        const double db = -20.0 * log10(i / 255.0);
        int a = (int)(db / 2.0 + 0.5);
        att_of[i] = (uint8_t)(a > 15 ? 15 : a);
    }
    tables_made = true;
}

// The octaves up voice n plays with the frequency f. A note under 109 Hz
// has to go up, and a bass that jumps between a note and its octave would
// play one note twice if only the low one did. So once a voice has had to
// go up, all its notes under 330 Hz go up as far, until it has gone 4
// seconds without a low one. (Higher ones don't: a voice that plays the
// bass and a lead in turn keeps the lead where it is.)
#define UP_LISTS 240
static uint8_t octaves_of(int n, uint32_t f, bool heard)
{
    // 109.23 Hz and 330 as the SID's frequencies, a list's divider 1024 at most
    const uint32_t lowest = (uint32_t)(((uint64_t)SN_CLOCK << 24) / ((uint64_t)32 * 1024 * c64_timing.clock_hz)) + 1;
    uint8_t need = 0;
    while (need < 8 && f << need < lowest) need++;
    if (!heard) return need > up[n] ? need : up[n];
    if (need) {
        if (need > up[n]) up[n] = need;
        up_lists[n] = UP_LISTS;
    } else if (up_lists[n] && !--up_lists[n]) {
        up[n] = 0;
    }
    return f < lowest * 3 ? up[n] : 0;
}

// the SID's frequency register, oct octaves up -> the SN76489's divider (0: silent)
static uint16_t divider(uint32_t f, int oct)
{
    if (!f) return 0;
    // N = SN_CLOCK / 32 / (F * the C64's clock / 2^24)
    const uint64_t d = ((uint64_t)32 * c64_timing.clock_hz * f) << oct;
    uint32_t n = (uint32_t)((((uint64_t)SN_CLOCK << 24) + d / 2) / d);
    if (n > 1023) n = 1023;
    return n ? (uint16_t)n : 1;
}

int sid_psg(uint8_t *psg, uint8_t *noise_ctl)
{
    if (!tables_made) make_tables();

    // samples through the volume register?
    if (vol_writes > 40) {
        digi = true;
        digi_lists = 60;
    } else if (digi && digi_lists && !--digi_lists) {
        digi = false;
    }
    vol_writes = 0;
    const uint8_t master = digi ? 15 : regs[0x18] & 15;

    int noise_from = -1;
    uint8_t noise_level = 0;
    uint16_t d[3];
    uint8_t level[3];
    for (int n = 0; n < 3; n++) {
        env_run(n);
        const uint8_t *r = regs + 7 * n;
        const uint8_t ctl = r[4];
        const uint32_t f = r[0] | r[1] << 8;
        level[n] = (uint8_t)((v[n].level * master + 7) / 15);
        const uint8_t wave = ctl & 0xf0;
        if ((ctl & 0x08) || !wave) level[n] = 0;            // test bit, or no waveform
        if (wave == 0x40) {                                 // pulse alone: width 0 or 4095 is silence
            const uint32_t pw = (r[2] | r[3] << 8) & 0xfff;
            if (pw == 0 || pw == 0xfff) level[n] = 0;
        }
        if (n == 2 && (regs[0x18] & 0x80)) level[n] = 0;    // voice 3 off
        if (wave & 0x80) {                                  // noise: the noise channel
            if (level[n] > noise_level || noise_from < 0) {
                noise_from = n;
                noise_level = level[n];
            }
            level[n] = 0;
        }
        d[n] = divider(f, octaves_of(n, f, level[n] != 0));
        if (!d[n]) level[n] = 0;
    }

    // the noise's rate: the SID's noise changes 16 times a cycle of its
    // frequency. The chip's own three rates are 6991, 3496 and 1748 Hz, too
    // high for a drum's low rumble, so under the first it's the third tone's
    // (silent) rate, and that tone plays on the noise's voice's channel.
    uint8_t ctl = 0xe4;                                     // white, N/512
    if (noise_from >= 0) {
        const uint32_t f = regs[7 * noise_from] | regs[7 * noise_from + 1] << 8;
        const uint32_t hz16 = (uint32_t)(((uint64_t)f * c64_timing.clock_hz * 16) >> 24);
        if (hz16 < 6700) {
            const uint32_t n = hz16 ? (SN_CLOCK / 32 + hz16 / 2) / hz16 : 1023;
            d[noise_from] = d[2];
            level[noise_from] = level[2];
            d[2] = (uint16_t)(n > 1023 ? 1023 : n);
            level[2] = 0;
            ctl = 0xe7;
        }
    }
    for (int n = 0; n < 3; n++) {
        psg[3 * n] = (uint8_t)(0x80 | n << 5 | (d[n] & 15));
        psg[3 * n + 1] = (uint8_t)((d[n] >> 4) & 0x3f);
        psg[3 * n + 2] = (uint8_t)(0x90 | n << 5 | att_of[level[n]]);
    }
    psg[9] = (uint8_t)(0xf0 | att_of[noise_level]);
    *noise_ctl = ctl;
    return 10;
}

uint8_t sid_voice_level(int n) { return v[n].level; }
