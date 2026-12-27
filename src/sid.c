// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sid.c -- the C64's SID on the ColecoVision's SN76489. No samples: the
// SID's registers are kept, each voice's envelope is counted as the SID
// counts it, and at each list the three voices become the sound chip's
// three tones (or its noise), with the SID's pitch and the envelope's level.
//
//   pitch    the SID's 16-bit frequency, F * the C64's clock / 2^24 Hz (4% higher
//            on NTSC), as the SN76489's 10-bit divider; below the chip's lowest note
//            (109 Hz) an octave up, as many as it takes
//   level    envelope (0-255) x master volume ($D418, 0-15), in the
//            chip's 2 dB steps
//   noise    a voice playing noise goes to the noise channel (the loudest
//            one if more than one does), at the nearest of its three rates
//   lost     the filter, ring modulation, sync, the pulse's width (but
//            0 and 4095, which are silence), and samples played through
//            the volume register (a voice changing $D418 hundreds of
//            times a picture: the volume then stays at the loudest)
//
// $D41B (voice 3's oscillator, which games read for random numbers) and
// $D41C (its envelope) read back as the SID would give them, near enough.
#include <math.h>
#include <string.h>
#include "c64.h"
#include "sid.h"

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
}

void sid_set_time(uint64_t cycles) { now_cycles = cycles; }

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

void sid_write(uint8_t adr, uint8_t byte)
{
    if (adr > 0x18) return;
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

// the SID's frequency register -> the SN76489's divider (0: silent)
static uint16_t divider(uint32_t f)
{
    if (!f) return 0;
    // N = SN_CLOCK / 32 / (F * the C64's clock / 2^24)
    uint32_t n = (uint32_t)(((uint64_t)SN_CLOCK << 24) / ((uint64_t)32 * c64_timing.clock_hz * f));
    while (n > 1023) n >>= 1;               // too low for the chip: an octave up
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
    for (int n = 0; n < 3; n++) {
        env_run(n);
        const uint8_t *r = regs + 7 * n;
        const uint8_t ctl = r[4];
        const uint32_t f = r[0] | r[1] << 8;
        uint8_t level = (uint8_t)((v[n].level * master + 7) / 15);
        const uint8_t wave = ctl & 0xf0;
        if ((ctl & 0x08) || !wave) level = 0;               // test bit, or no waveform
        if (wave == 0x40) {                                 // pulse alone: width 0 or 4095 is silence
            const uint32_t pw = (r[2] | r[3] << 8) & 0xfff;
            if (pw == 0 || pw == 0xfff) level = 0;
        }
        if (n == 2 && (regs[0x18] & 0x80)) level = 0;       // voice 3 off
        if (wave & 0x80) {                                  // noise: the noise channel
            if (level > noise_level || noise_from < 0) {
                noise_from = n;
                noise_level = level;
            }
            level = 0;
        }
        uint16_t d = divider(f);
        if (!d) level = 0;
        psg[3 * n] = (uint8_t)(0x80 | n << 5 | (d & 15));
        psg[3 * n + 1] = (uint8_t)((d >> 4) & 0x3f);
        psg[3 * n + 2] = (uint8_t)(0x90 | n << 5 | att_of[level]);
    }
    psg[9] = (uint8_t)(0xf0 | att_of[noise_level]);

    // the noise's rate: the SID's noise changes 16 times a cycle of its frequency
    uint8_t ctl = 0xe4;                                     // white, N/512
    if (noise_from >= 0) {
        const uint32_t f = regs[7 * noise_from] | regs[7 * noise_from + 1] << 8;
        const uint32_t hz16 = (uint32_t)(((uint64_t)f * c64_timing.clock_hz * 16) >> 24);
        ctl = hz16 >= 5000 ? 0xe4 : hz16 >= 2500 ? 0xe5 : 0xe6;     // 6991, 3496, 1748 Hz
    }
    *noise_ctl = ctl;
    return 10;
}

uint8_t sid_voice_level(int n) { return v[n].level; }
