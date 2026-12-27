// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// sidpcm.c -- the C64's SID (a 6581) made into samples, for the console's
// sound chip used as a DAC (lib/arcade's arcdac), 100 a list.
//
// The registers' writes come in with the C64's cycle each was made at, and
// are kept until the list's end. Then the SID is run through the list in
// steps, OVER of them to a sample (about 24,000 a second, 42 cycles each):
//
//   oscillators  a 32-bit phase (the SID's 24 bits and 8 more). A step's
//                output is the wave's average over the step, not its value at
//                one moment, so high notes don't fold down into false ones.
//                Hard sync falls within a step where the other voice's
//                phase crosses its half; ring modulation turns the triangle
//                over by the other voice's top bit.
//   noise        the 23-bit shift register, clocked by the phase's bit 19
//   combined     two or three waves at once: from sidwave.h, what a 6581
//                gives, by the phase (256 places, each the average of 16)
//   envelopes    counted to the cycle: the 15-bit rate counter with its
//                delay bug, the decay's slower steps, the freeze at zero
//   filter       two poles, low, band and high pass by $D418, the cutoff
//                by a 6581's curve, the resonance; the voices $D417 sends
//   volume       $D418's low 4 bits. The 6581's voices rest off the middle,
//                so a change of volume is heard alone: samples played that
//                way are heard as on a C64. Its average over each step.
//
// Then a low pass to under half the samples' rate (2,960 Hz: what the
// console can play), and the C64's own coupling capacitor (16 Hz).
//
// Why a 6581: it's the C64 of the cartridges' and most games' time, and
// samples through $D418 are loud on it, where the 8580 (1986 on) all but
// loses them. What isn't here: the 6581 filter's distortion, and the
// differences from one 6581 to the next.
//
// The code is this plugin's. The envelope's behaviour and the filter's
// curve are as reSID (Copyright (C) 2004 Dag Lem, GPL-2.0-or-later)
// measured and describes them; sidwave.h is from its tables.
#include "sidpcm.h"

#include <math.h>
#include <string.h>

#include "sidwave.h"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#define SID_HOT __attribute__((section(".time_critical.sidpcm")))
#else
#define SID_HOT
#endif
#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
static inline int32_t smlad(uint32_t x, uint32_t y, int32_t a)     // two 16-bit products added to a
{
    int32_t r;
    __asm("smlad %0, %1, %2, %3" : "=r"(r) : "r"(x), "r"(y), "r"(a));
    return r;
}
#endif

#define OVER 4                          // steps a sample
#define STEPS (ARC_PCM_N * OVER)

// ---- the registers' writes ----------------------------------------------------------------
#define QUEUE 1024u                     // a power of 2
typedef struct {
    uint32_t at;                        // the C64's cycle (its low 32 bits)
    uint8_t reg, byte;
} write_t;
static write_t queue[QUEUE];
static uint32_t q_head, q_tail;         // written and used, wrapping
static uint32_t q_last;                 // the last write's time
uint32_t sidpcm_lost;

void SID_HOT sidpcm_write(uint64_t at, uint8_t reg, uint8_t byte)
{
    uint32_t t = (uint32_t)at;
    if ((int32_t)(t - q_last) < 0) t = q_last;      // (a line's last instruction runs into the next line)
    q_last = t;
    if (q_head - q_tail >= QUEUE) {     // full: the volume's newest is what counts
        write_t *w = &queue[(q_head - 1) % QUEUE];
        sidpcm_lost++;
        if (reg == w->reg) w->byte = byte;
        return;
    }
    queue[q_head++ % QUEUE] = (write_t){t, reg, byte};
}

// ---- a voice ------------------------------------------------------------------------------
typedef enum { ENV_ATTACK, ENV_DECAY, ENV_RELEASE } env_state_t;
typedef struct {
    // the oscillator
    uint32_t phase, step;               // 2^32 a wave; how far a step goes
    float per_step;                     // 1 / step
    uint32_t width;                     // the pulse's, as a phase
    uint32_t lfsr;
    float out;                          // the wave's level now, 0-4095
    // the envelope
    int32_t left;                       // to its next count, in 1/256ths of a cycle
    int32_t period;                     // cycles a count
    uint8_t level, state, slow, slow_n; // slow: counts to a step of the decay, slow_n: so far
    bool frozen;                        // at zero, until the next attack
    // the registers
    uint16_t freq, pw;
    uint8_t ctl, ad, sr;
} voice_t;
static voice_t vc[3];
static uint8_t fc_lo, fc_hi, res_filt, mode_vol;

static uint32_t now;                    // the C64's cycle the samples have got to
static uint32_t now_frac;               // and 1/65536ths
static uint32_t step_q8;                // a step in 1/256ths of a cycle (made from the list's length)
static float phase_q;                   // a step's phase for a frequency of 1

// cycles a count of the envelope takes, by rate (the SID's table)
static const uint16_t rate_period[16] = {9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251};

// The rate counter counts up to the period. Set the period below what it
// has already counted and it goes on to 32,768 and around first (the SID's
// "ADSR delay bug", which players allow for).
static void env_rate(voice_t *v, int32_t period)
{
    int32_t done = v->period * 256 - v->left;
    if (done < 0) done += 0x7fff * 256; // (still on its way around)
    v->left = period * 256 - done;
    if (v->left <= 0) v->left += 0x7fff * 256;
    v->period = period;
}

static void env_set_rate(voice_t *v)
{
    const int32_t p = rate_period[v->state == ENV_ATTACK ? v->ad >> 4 : v->state == ENV_DECAY ? v->ad & 15 : v->sr & 15];
    if (p != v->period) env_rate(v, p);
}

static void SID_HOT __attribute__((noinline)) env_count(voice_t *v)
{
    v->left += v->period * 256;
    if (v->state != ENV_ATTACK && ++v->slow_n != v->slow) return;
    v->slow_n = 0;
    if (v->frozen) return;
    if (v->state == ENV_ATTACK) {
        if (++v->level == 255) {
            v->state = ENV_DECAY;
            v->period = rate_period[v->ad & 15];
            v->left = v->period * 256 + (v->left - rate_period[v->ad >> 4] * 256);
        }
    } else if (v->state == ENV_DECAY) {
        if (v->level == (v->sr >> 4) * 17) return;
        v->level--;
    } else {
        v->level--;
    }
    switch (v->level) {
        case 255: v->slow = 1; break;
        case 93: v->slow = 2; break;
        case 54: v->slow = 4; break;
        case 26: v->slow = 8; break;
        case 14: v->slow = 16; break;
        case 6: v->slow = 30; break;
        case 0: v->slow = 1; v->frozen = true; break;
        default: break;
    }
}

// Is the level staying where it is until a register changes it? Then only
// the counters go on, n steps of them at once (a rate of 9 cycles counts
// 5 times a step otherwise).
static inline bool env_still(const voice_t *v)
{
    return v->state != ENV_ATTACK && (v->frozen || (v->state == ENV_DECAY && v->level == (v->sr >> 4) * 17));
}
static void env_skip(voice_t *v, int n)
{
    const int32_t t = (int32_t)step_q8 * n, p = v->period * 256;
    if (v->left > t) {
        v->left -= t;
        return;
    }
    const int32_t k = (t - v->left) / p + 1;        // counts
    v->left += k * p - t;
    v->slow_n = (uint8_t)((v->slow_n + (uint32_t)k) % v->slow);
}

static inline uint8_t env_step(voice_t *v)
{
    v->left -= (int32_t)step_q8;
    while (__builtin_expect(v->left <= 0, 0)) env_count(v);
    return v->level;
}

// the noise's 8 bits, as a level 0-4095
static inline float noise_level(uint32_t s)
{
    const uint32_t b = (s >> 22 & 1) << 7 | (s >> 20 & 1) << 6 | (s >> 16 & 1) << 5 | (s >> 13 & 1) << 4 |
                       (s >> 11 & 1) << 3 | (s >> 7 & 1) << 2 | (s >> 4 & 1) << 1 | (s >> 2 & 1);
    return (float)(b << 4);
}

#define WAVE_ZERO 896.0f                // where a voice's wave rests (0x380 of 4,096)
#define VOICE_DC  4080.0f               // and how far off the middle a voice sits (0x800 x 255 / 128)
#define MIX_DC    (-453.0f)             // the mixer's

#define HOLD      0.9995f               // no wave chosen: 85 ms to a third

// where the other voice's phase was at each step's start, for sync and ring
static uint32_t other[STEPS + 1];

// n steps of voice v, added to out: its wave by its envelope. src: the
// voice before it, for sync and ring (NULL: neither). keep: leave this
// voice's phases in `other` for the next one.
static void SID_HOT voice_run(voice_t *v, const voice_t *src, bool keep, float *out, int n)
{
    const uint8_t wave = v->ctl >> 4;
    const bool test = v->ctl & 8;
    const uint32_t step = test ? 0 : v->step;
    // silent, with nothing to come (no attack): only the phase and the counter move
    if (v->level == 0 && v->frozen && !src && !keep) {
        v->phase += step * (uint32_t)n;
        env_skip(v, n);
        for (int i = 0; i < n; i++) out[i] += VOICE_DC;
        return;
    }
    const bool still = env_still(v);
    const float level = (float)v->level * (1.0f / 128.0f);
    if (still) env_skip(v, n);
    uint32_t ph = v->phase;
    float o = v->out;
    const float per = v->per_step;
    const uint32_t width = v->width;
    const bool sync = src && (v->ctl & 2), ring = src && (v->ctl & 4);
    const uint32_t src_step = src ? (src->ctl & 8 ? 0 : src->step) : 0;
    const uint8_t *const table = wave == 3 ? sidwave_ts : wave == 5 ? sidwave_tp : wave == 6 ? sidwave_sp : sidwave_tsp;

#define ENV_OUT() out[i] += (o - WAVE_ZERO) * (still ? level : (float)env_step(v) * (1.0f / 128.0f)) + VOICE_DC
#define ADVANCE()                                                                        \
    uint32_t p0 = ph;                                                                    \
    ph += step;                                                                          \
    if (sync) {                                                                          \
        const uint32_t s0 = other[i], s1 = s0 + src_step;                                \
        if (!(s0 >> 31) && s1 >> 31) {      /* reset where the other's top bit rises */  \
            ph = (uint32_t)((float)(s1 - 0x80000000u) * src->per_step * (float)step);    \
        }                                                                                \
    }

    if (keep) {
        // the phases first, then the wave from them (the next voice's sync and ring)
        uint32_t p = ph;
        if (sync) {
            // both at once: this voice's own phases take the place of the other's as it goes
            for (int i = 0; i < n; i++) {
                const uint32_t s0 = other[i], s1 = s0 + src_step, was = p;
                p += step;
                if (!(s0 >> 31) && s1 >> 31) p = (uint32_t)((float)(s1 - 0x80000000u) * src->per_step * (float)step);
                const bool r = ring && s0 >> 31;
                float w;
                if (wave == 1) {
                    uint32_t m = was + step / 2;
                    if ((m >> 31) ^ r) m = ~m;
                    w = (float)(m << 1 >> 8) * (4095.0f / 16777216.0f);
                } else if (wave == 2) {
                    w = (float)((was + step / 2) >> 8) * (4095.0f / 16777216.0f);
                } else if (wave == 4) {
                    w = was >= width || test ? 4095.0f : 0.0f;
                } else if (wave == 0) {
                    w = o * HOLD;
                } else {
                    w = (wave & 4) && was < width ? 0.0f : wave & 8 ? 0.0f : (float)table[was >> 24] * 16.0f;
                }
                o = w;
                other[i] = was;
                ENV_OUT();
            }
            v->phase = p;
            v->out = o;
            return;
        }
    }

    switch (wave) {
        case 0:                             // none: the DAC holds what it had, and slowly lets go
            for (int i = 0; i < n; i++) {
                ADVANCE();
                (void)p0;
                o *= HOLD;
                ENV_OUT();
            }
            break;
        case 1:                             // the triangle
            for (int i = 0; i < n; i++) {
                ADVANCE();
                uint32_t m = p0 + step / 2;
                if ((m >> 31) ^ (ring ? (other[i] + src_step / 2) >> 31 : 0)) m = ~m;
                o = (float)(m << 1 >> 8) * (4095.0f / 16777216.0f);
                ENV_OUT();
            }
            break;
        case 2:                             // the sawtooth
            for (int i = 0; i < n; i++) {
                ADVANCE();
                if (ph >= p0) {
                    o = (float)((p0 >> 1) + (ph >> 1)) * (4095.0f / 4294967296.0f);
                } else {                    // over the top (or synced): the part before, and the part after
                    const float after = (float)ph * per, before = after < 1.0f ? 1.0f - after : 0.0f;
                    const float top = (float)p0 + (float)step * 0.5f * before;
                    o = (top * before + (float)ph * 0.5f * (1.0f - before)) * (4095.0f / 4294967296.0f);
                    if (o > 4095.0f) o = 4095.0f;
                }
                ENV_OUT();
            }
            break;
        case 4:                             // the pulse
            if (test) {
                o = 4095.0f;
                for (int i = 0; i < n; i++) ENV_OUT();
                break;
            }
            for (int i = 0; i < n; i++) {
                ADVANCE();
                if (ph >= p0) {
                    if (p0 >= width) o = 4095.0f;
                    else if (ph < width) o = 0.0f;
                    else o = (float)(ph - width) * per * 4095.0f;
                } else {                    // around (or synced): high until then if it was, then low until the width
                    const float after = (float)ph * per;
                    float high = after < 1.0f ? 1.0f - after : 0.0f;
                    if (p0 < width) {
                        high -= (float)(width - p0) * per;
                        if (high < 0.0f) high = 0.0f;
                    }
                    if (ph > width) high += (float)(ph - width) * per;
                    o = (high < 1.0f ? high : 1.0f) * 4095.0f;
                }
                ENV_OUT();
            }
            break;
        case 3: case 5: case 6: case 7:     // combined
            for (int i = 0; i < n; i++) {
                ADVANCE();
                uint32_t m = p0 + step / 2;
                if ((wave & 4) && m < width && !test) {
                    o = 0.0f;
                } else {
                    if (wave == 5 && ring && !((other[i] + src_step / 2) >> 31)) m ^= 0x80000000u;
                    o = (float)table[m >> 24] * 16.0f;
                }
                ENV_OUT();
            }
            break;
        case 8: {                           // the noise
            uint32_t s = v->lfsr;
            o = noise_level(s);
            for (int i = 0; i < n; i++) {
                ADVANCE();
                uint32_t k = (((p0 + 0x08000000u) & 0x0fffffffu) + step) >> 28;
                if (k) {
                    float sum = 0.0f;
                    const float of = (float)k;
                    for (; k; k--) {
                        s = (s << 1 | ((s >> 22 ^ s >> 17) & 1)) & 0x7fffff;
                        sum += noise_level(s);
                    }
                    // (more than one in the step: their average)
                    o = of == 1.0f ? sum : of == 2.0f ? sum * 0.5f : sum / of;
                }
                ENV_OUT();
            }
            v->lfsr = s;
            o = noise_level(s);
            break;
        }
        default:                            // the noise with another: the shift register empties
            o = 0.0f;
            for (int i = 0; i < n; i++) {
                ADVANCE();
                (void)p0;
                ENV_OUT();
            }
            break;
    }
    if (keep) {
        uint32_t p = v->phase;
        for (int i = 0; i < n; i++, p += step) other[i] = p;
    }
    v->phase = ph;
    v->out = o;
#undef ADVANCE
#undef ENV_OUT
}

// ---- the filter ----------------------------------------------------------------------------
static float ic1, ic2;                  // its two integrators
static float f_a1, f_a2, f_a3, f_k;
static bool f_new = true;

// the cutoff by $D415-$D416's 11 bits, straight lines between a 6581's points (reSID's)
static float cutoff(unsigned fc)
{
    static const uint16_t pt[][2] = {
        {0, 220}, {128, 230}, {256, 250}, {384, 300}, {512, 420}, {640, 780}, {768, 1600}, {832, 2300},
        {896, 3200}, {960, 4300}, {992, 5000}, {1008, 5400}, {1016, 5700}, {1023, 6000}, {1024, 4600},
        {1032, 4800}, {1056, 5300}, {1088, 6000}, {1120, 6600}, {1152, 7200}, {1280, 9500}, {1408, 12000},
        {1536, 14500}, {1664, 16000}, {1792, 17100}, {1920, 17700}, {2047, 18000},
    };
    const int n = sizeof pt / sizeof pt[0];
    if (fc >= pt[n - 1][0]) return pt[n - 1][1];
    int i = 0;
    while (pt[i + 1][0] <= fc) i++;
    return (float)pt[i][1] + (float)(pt[i + 1][1] - pt[i][1]) * (float)(fc - pt[i][0]) / (float)(pt[i + 1][0] - pt[i][0]);
}

static float step_hz = 23650.0f;        // steps a second

static void filter_set(void)
{
    f_new = false;
    const float x = 3.14159265f * cutoff((unsigned)fc_hi << 3 | (fc_lo & 7)) / step_hz;
    // tan(x) puts the cutoff itself right, and x the level well under it: x
    // from about 4 kHz, where only what's under it is heard here
    const float x2 = x * x;
    const float g = x > 0.6f ? x : x < 0.4f ? x * (1.0f + x2 * (1.0f / 3.0f + x2 * (2.0f / 15.0f))) : x + (0.6f - x) * 0.114f;
    f_k = 0.707f + (float)(res_filt >> 4) * (1.0f / 15.0f);
    f_k = 1.0f / f_k;
    f_a1 = 1.0f / (1.0f + g * (g + f_k));
    f_a2 = g * f_a1;
    f_a3 = g * f_a2;
}

static void SID_HOT filter_run(const float *in, float *out, int n)
{
    if (f_new) filter_set();
    const float a1 = f_a1, a2 = f_a2, a3 = f_a3, k = f_k;
    // the 6581's low and high pass come out upside down, its band pass doesn't
    const float lp = mode_vol & 0x10 ? 1.0f : 0.0f, bp = mode_vol & 0x20 ? 1.0f : 0.0f, hp = mode_vol & 0x40 ? 1.0f : 0.0f;
    // hp = in - k v1 - v2, so -lp v2 + bp v1 - hp (in - k v1 - v2) is:
    const float m0 = -hp, m1 = bp + hp * k, m2 = hp - lp;
    float s1 = ic1, s2 = ic2;
    for (int i = 0; i < n; i++) {
        const float v3 = in[i] - s2;
        const float v1 = a1 * s1 + a2 * v3;
        const float v2 = s2 + a2 * s1 + a3 * v3;
        s1 = 2.0f * v1 - s1;
        s2 = 2.0f * v2 - s2;
        out[i] += m0 * in[i] + m1 * v1 + m2 * v2;
    }
    ic1 = s1;
    ic2 = s2;
}

// ---- a list --------------------------------------------------------------------------------
static float straight[STEPS], through[STEPS];
static float volume[STEPS];             // $D418's low 4 bits, each step's average

static void SID_HOT run(int from, int n)
{
    // Who needs whose phase: a voice with sync or ring wants the voice
    // before it. They go in an order that has the voice before made first,
    // starting from one that wants none (if all three want one, voice 3's
    // is taken as it runs without sync).
    bool wants[3];
    for (int i = 0; i < 3; i++) wants[i] = (vc[i].ctl & 2) || ((vc[i].ctl & 4) && (vc[i].ctl & 0x10));
    int first = 0;
    if (wants[0]) first = !wants[1] ? 1 : !wants[2] ? 2 : 0;
    if (wants[first]) {
        const voice_t *const w = &vc[(first + 2) % 3];
        uint32_t p = w->phase;
        const uint32_t st = w->ctl & 8 ? 0 : w->step;
        for (int i = 0; i < n; i++, p += st) other[i] = p;
    }
    memset(straight + from, 0, (size_t)n * sizeof(float));
    const uint8_t filt = res_filt & 7;
    if (filt) memset(through + from, 0, (size_t)n * sizeof(float));
    for (int k = 0; k < 3; k++) {
        const int i = (first + k) % 3;
        voice_t *const v = &vc[i];
        static float lost[STEPS];
        // voice 3 off ($D418's bit 7) is off only straight, not through the filter
        float *const to = filt >> i & 1 ? through + from : i == 2 && (mode_vol & 0x80) ? lost : straight + from;
        voice_run(v, wants[i] ? &vc[(i + 2) % 3] : NULL, k < 2 && wants[(i + 1) % 3], to, n);
    }
    if (filt) {
        filter_run(through + from, straight + from, n);
    } else if (ic1 * ic1 + ic2 * ic2 > 1.0f) {      // it rings on
        memset(through + from, 0, (size_t)n * sizeof(float));
        filter_run(through + from, straight + from, n);
    }
}

static void apply(uint8_t reg, uint8_t b)
{
    if (reg < 21) {
        voice_t *const v = &vc[reg / 7];
        switch (reg % 7) {
            case 0: v->freq = (uint16_t)((v->freq & 0xff00) | b); goto freq;
            case 1: v->freq = (uint16_t)((v->freq & 0x00ff) | b << 8);
            freq:
                v->step = (uint32_t)((float)v->freq * phase_q);
                v->per_step = v->step ? 1.0f / (float)v->step : 0.0f;
                break;
            case 2: v->pw = (uint16_t)((v->pw & 0xf00) | b); goto pw;
            case 3: v->pw = (uint16_t)((v->pw & 0x0ff) | (b & 15) << 8);
            pw:
                v->width = (uint32_t)v->pw << 20;
                break;
            case 4: {
                const uint8_t was = v->ctl;
                v->ctl = b;
                if (b & 8) v->phase = 0;
                else if (was & 8) v->lfsr = 0x7ffff8;
                if ((b & 1) && !(was & 1)) {
                    v->state = ENV_ATTACK;
                    v->frozen = false;
                } else if (!(b & 1) && (was & 1)) {
                    v->state = ENV_RELEASE;
                }
                env_set_rate(v);
                break;
            }
            case 5: v->ad = b; env_set_rate(v); break;
            default: v->sr = b; env_set_rate(v); break;
        }
        return;
    }
    switch (reg) {
        case 21: fc_lo = b; f_new = true; break;
        case 22: fc_hi = b; f_new = true; break;
        case 23: res_filt = b; f_new = true; break;
        case 24: mode_vol = b; break;
        default: break;
    }
}

// ---- down to the console's rate ----------------------------------------------------------------
// A low pass of TAPS steps, flat to about 2,600 Hz and rising a little
// before it falls: the console holds each sample until the next, which
// takes 3 dB off up there.
#define TAPS 64
static int16_t fir[TAPS] __attribute__((aligned(4)));
static int16_t line[TAPS + STEPS] __attribute__((aligned(4)));
static float dc, gain_dc;

static void fir_make(void)
{
    const float pi = 3.14159265f;
    float h[TAPS], sum = 0.0f;
    // the wanted answer, by frequency (a sample's rate is 1/OVER of a
    // step's): the hold's droop put right, to 0.49 of the samples' rate
    for (int i = 0; i < TAPS; i++) {
        const float t = (float)i - (TAPS - 1) * 0.5f;
        float a = 0.0f;
        for (int k = 0; k < 49; k++) {
            const float f = ((float)k + 0.5f) * 0.01f;                  // of the samples' rate
            const float droop = sinf(pi * f) / (pi * f);
            a += cosf(2.0f * pi * f * t / OVER) / droop;
        }
        // Blackman-Harris would be wider: Hamming's is enough for the DAC's 8 bits
        h[i] = a * (0.54f + 0.46f * cosf(2.0f * pi * t / TAPS));
        sum += h[i];
    }
    for (int i = 0; i < TAPS; i++) fir[i] = (int16_t)lrintf(h[i] / sum * 32768.0f);
}

// How loud: tunes differ by 15 dB, and the DAC has no room for the loudest
// at a level that lets a quiet one be heard next to a cartridge's game. So
// the gain follows the tune's own level, within 7 dB: down in about a
// second, up over five. Notes keep their shape and the voices their balance.
#define GAIN_MIN 3.5f                   // one voice at full volume to +-7,100
#define GAIN_MAX 8.0f                   // and to +-16,300
#define GAIN_RMS 8500.0f                // the level it aims at
#define LEVEL_START ((GAIN_RMS / 4.5f) * (GAIN_RMS / 4.5f))
static float level2 = LEVEL_START;      // the tune's mean square, before the gain
static float gain = 4.5f;

bool SID_HOT sidpcm_list(int16_t s[ARC_PCM_N], uint32_t list_q16)
{
    const uint32_t step = list_q16 / STEPS >> 8;
    if (step != step_q8) {              // PAL or NTSC: a step's cycles
        step_q8 = step;
        phase_q = (float)list_q16 * (256.0f / 65536.0f / STEPS);
        for (int i = 0; i < 3; i++) {
            apply((uint8_t)(7 * i), (uint8_t)vc[i].freq);
        }
        f_new = true;
    }
    // the writes, each at its step
    const float per_cycle = 65536.0f * STEPS / (float)list_q16;     // steps a cycle
    const float frac = (float)now_frac * (1.0f / 65536.0f);
    int at = 0;                         // steps made
    int vi = 0;                         // steps whose volume is known
    float vpart = 0.0f, vat = 0.0f;     // the volume by time in the step being filled, and how far it is
    float vol = (float)(mode_vol & 15);
    bool quiet = true;
    while (q_tail != q_head) {
        const write_t *const w = &queue[q_tail % QUEUE];
        float t = ((float)(int32_t)(w->at - now) - frac) * per_cycle;
        if (t < 0.0f) t = 0.0f;
        if (t >= (float)STEPS) break;   // the next list's
        q_tail++;
        const int k = (int)t;
        if (w->reg == 24) {
            const float nv = (float)(w->byte & 15);
            if (nv != vol) {
                quiet = false;
                if (k > vi) {
                    volume[vi++] = vpart + vol * (1.0f - vat);
                    while (vi < k) volume[vi++] = vol;
                    vpart = vat = 0.0f;
                }
                vpart += vol * (t - (float)k - vat);
                vat = t - (float)k;
                vol = nv;
            }
            if (((mode_vol ^ w->byte) & 0xf0) == 0) {       // only the volume: nothing else to stop for
                mode_vol = w->byte;
                continue;
            }
        }
        if (k > at) {
            run(at, k - at);
            at = k;
        }
        apply(w->reg, w->byte);
    }
    if (at < STEPS) run(at, STEPS - at);
    volume[vi++] = vpart + vol * (1.0f - vat);
    while (vi < STEPS) volume[vi++] = vol;
    now_frac += list_q16 & 0xffff;
    now += (list_q16 >> 16) + (now_frac >> 16);
    now_frac &= 0xffff;

    // the volume, then to the console's rate
    memmove(line, line + STEPS, TAPS * sizeof line[0]);
    for (int i = 0; i < STEPS; i++) {
        const int32_t y = (int32_t)((straight[i] + MIX_DC) * volume[i] * (1.0f / 30.0f));
        line[TAPS + i] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
    }
    float d = dc, g = gain, power = 0.0f;
    float want = GAIN_RMS / sqrtf(level2);
    want = want < GAIN_MIN ? GAIN_MIN : want > GAIN_MAX ? GAIN_MAX : want;
    const float gstep = (want - g) * (1.0f / ARC_PCM_N);
    for (int k = 0; k < ARC_PCM_N; k++) {
        const int16_t *const x = line + OVER * (k + 1);
        int32_t a = 0;
#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
        const uint32_t *px = (const uint32_t *)(const void *)x, *pf = (const uint32_t *)(const void *)fir;
        for (int i = 0; i < TAPS / 2; i += 4) {
            a = smlad(px[i], pf[i], a);
            a = smlad(px[i + 1], pf[i + 1], a);
            a = smlad(px[i + 2], pf[i + 2], a);
            a = smlad(px[i + 3], pf[i + 3], a);
        }
#else
        for (int i = 0; i < TAPS; i++) a += x[i] * fir[i];
#endif
        const float y = (float)a * (1.0f / 32768.0f);
        d += (y - d) * gain_dc;
        g += gstep;
        power += (y - d) * (y - d);
        const float o = (y - d) * g;
        if (o > 64.0f || o < -64.0f) quiet = false;         // (a level of the DAC)
        s[k] = (int16_t)(o > 32767.0f ? 32767.0f : o < -32768.0f ? -32768.0f : o);
    }
    dc = d;
    gain = want;
    power *= 1.0f / ARC_PCM_N;
    if (power > 120.0f * 120.0f)        // (silence, and what's nearly that, say nothing about the tune)
        level2 += (power - level2) * (power > level2 ? 1.0f / 60.0f : 1.0f / 300.0f);
    return !quiet;
}

// ---- the start -------------------------------------------------------------------------------
static void settle(void)
{
    // the low pass and the capacitor as if the level now had been there for ever
    float y = MIX_DC;
    for (int i = 0; i < 3; i++) {
        if (res_filt >> i & 1) continue;
        if (i == 2 && (mode_vol & 0x80)) continue;
        y += (vc[i].out - WAVE_ZERO) * (float)vc[i].level * (1.0f / 128.0f) + VOICE_DC;
    }
    y *= (float)(mode_vol & 15) * (1.0f / 30.0f);
    for (int i = 0; i < TAPS + STEPS; i++) line[i] = (int16_t)y;
    dc = y;
    ic1 = ic2 = 0.0f;
    if (res_filt & 7) {                 // the low pass holds the filtered voices' level
        for (int i = 0; i < 3; i++) if (res_filt >> i & 1) ic2 += VOICE_DC;
        if (mode_vol & 0x10) dc -= ic2 * (float)(mode_vol & 15) * (1.0f / 30.0f);
        for (int i = 0; i < TAPS + STEPS; i++) line[i] = (int16_t)dc;
    }
}

void sidpcm_reset(uint64_t at)
{
    if (!fir[TAPS / 2]) fir_make();
    memset(vc, 0, sizeof vc);
    for (int i = 0; i < 3; i++) {
        voice_t *const v = &vc[i];
        v->state = ENV_RELEASE;
        v->frozen = true;
        v->slow = 1;
        v->lfsr = 0x7ffff8;
        v->period = rate_period[0];
        v->left = v->period * 256;
    }
    fc_lo = fc_hi = res_filt = mode_vol = 0;
    f_new = true;
    q_tail = q_head;
    q_last = now = (uint32_t)at;
    now_frac = 0;
    level2 = LEVEL_START;
    gain = 4.5f;
    gain_dc = 2.0f * 3.14159265f * 16.0f / 5913.0f;
    settle();
}

void sidpcm_start(uint64_t at, const uint8_t r[25], const sidpcm_voice_t was[3])
{
    sidpcm_reset(at);
    for (int i = 0; i < 25; i++) apply((uint8_t)i, r[i]);
    for (int i = 0; i < 3; i++) {
        voice_t *const v = &vc[i];
        const uint8_t e = was[i].env;
        v->level = e;
        v->frozen = e == 0 && !was[i].attack;
        v->state = !(v->ctl & 1) ? ENV_RELEASE : was[i].attack ? ENV_ATTACK : ENV_DECAY;
        v->slow = e > 93 || e == 0 ? 1 : e > 54 ? 2 : e > 26 ? 4 : e > 14 ? 8 : e > 6 ? 16 : 30;
        env_set_rate(v);
        v->phase = was[i].phase << 8;
    }
    settle();
}
