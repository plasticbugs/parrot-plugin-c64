// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// test/sidpcm.c -- src/sidpcm.c, the SID as samples, against what the SID
// does: notes of its own, on a PAL and an NTSC clock, their pitch, level and
// envelope measured. No game's sound is here.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../src/sidpcm.h"

static int fails;
#define CHECK(ok, ...) do { if (!(ok)) { printf("  FAIL: " __VA_ARGS__); puts(""); fails++; } } while (0)

#define RATE ((double)ARC_CONSOLE_HZ * ARC_PCM_N / ARC_PCM_PERIOD_T)
#define MAXN 60000
static double clk;
static uint32_t list_q16;
static uint64_t at_q16;
static double x[MAXN];
static int n;

static void reg(int r, int b) { sidpcm_write(at_q16 >> 16, (uint8_t)r, (uint8_t)b); }
static void start(double hz)
{
    clk = hz;
    list_q16 = (uint32_t)(ARC_PCM_PERIOD_T * hz * 65536 / ARC_CONSOLE_HZ);
    at_q16 = 0;
    n = 0;
    sidpcm_reset(0);
    reg(24, 15);
}
static void note(int v, double hz, int ctl, int pw, int ad, int sr)
{
    const int f = (int)(hz * 16777216 / clk + 0.5);
    reg(v * 7, f & 255); reg(v * 7 + 1, f >> 8); reg(v * 7 + 2, pw & 255); reg(v * 7 + 3, pw >> 8);
    reg(v * 7 + 5, ad); reg(v * 7 + 6, sr); reg(v * 7 + 4, ctl);
}
static bool run(double s)               // the samples, from x[0] on; false: all silence
{
    int16_t b[ARC_PCM_N];
    bool heard = false;
    n = 0;
    while (n < s * RATE && n + ARC_PCM_N <= MAXN) {
        at_q16 += list_q16;
        heard |= sidpcm_list(b, list_q16);
        for (int i = 0; i < ARC_PCM_N; i++) x[n++] = b[i];
    }
    return heard;
}
// how much of the frequency hz there is, as a sine's peak
static double at(double hz)
{
    double c = 0, s = 0, w = 0;
    for (int i = 0; i < n; i++) {
        const double h = 0.5 - 0.5 * cos(2 * M_PI * i / n), a = 2 * M_PI * hz * i / RATE;
        c += h * x[i] * cos(a); s += h * x[i] * sin(a); w += h;
    }
    return 2 * sqrt(c * c + s * s) / w;
}
static double cents_off(double hz)      // from hz, of the peak near it
{
    double best = 0, where = 0;
    for (double c = -60; c <= 60; c += 1) {
        const double v = at(hz * pow(2, c / 1200));
        if (v > best) best = v, where = c;
    }
    return where;
}
static double rms(void)
{
    double s = 0, m = 0;
    for (int i = 0; i < n; i++) m += x[i] / n;
    for (int i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m) / n;
    return sqrt(s);
}

int main(void)
{
    static const double clocks[2] = {985248, 1022727};
    for (int k = 0; k < 2; k++) {
        printf("  %s\n", k ? "NTSC" : "PAL");
        // silence, and the volume's own step (a click on a 6581) gone after a moment
        start(clocks[k]);
        reg(24, 0);
        run(0.5);
        CHECK(!run(1) && rms() == 0, "a SID just started isn't silent");
        reg(24, 15);
        run(1);
        CHECK(!run(1) && rms() < 1, "silence at full volume isn't");

        // the pitch, over and under the console's lowest tone (109 Hz)
        static const double hz[] = {32.7, 41.2, 55, 87.3, 108, 110, 220, 440, 987.8, 2093};
        for (unsigned i = 0; i < sizeof hz / sizeof *hz; i++)
            for (int w = 0x11; w <= 0x41; w <<= 1, w &= 0xf0, w |= 1) {
                start(clocks[k]);
                note(0, hz[i], w, 0x800, 0, 0xf0);
                run(0.2);
                run(2);
                const double off = cents_off(hz[i]), a = at(hz[i]);
                CHECK(fabs(off) <= 3, "%.1f Hz, wave %02x: %.0f cents off", hz[i], w, off);
                CHECK(a > 2000, "%.1f Hz, wave %02x: only %.0f", hz[i], w, a);
            }

        // the pulse's width: at a half the 2nd harmonic is gone, at a third the 3rd
        start(clocks[k]);
        note(0, 200, 0x41, 0x800, 0, 0xf0);
        run(0.2); run(1);
        CHECK(at(400) < at(200) / 50, "a square with a 2nd harmonic");
        CHECK(fabs(at(600) / at(200) - 1 / 3.0) < 0.02, "a square's 3rd harmonic is %.3f", at(600) / at(200));
        note(0, 200, 0x41, 0x555, 0, 0xf0);
        run(0.2); run(1);
        CHECK(at(600) < at(200) / 50 && at(400) > at(200) / 3, "a third's pulse isn't");

        // attack 9 (250 ms, straight), decay and release A (1.5 s from the top)
        start(clocks[k]);
        note(0, 440, 0x21, 0, 0x90, 0xfa);
        run(0.1125); const double early = at(440);
        run(0.05); run(0.4); const double full = at(440);
        CHECK(early / full > 0.15 && early / full < 0.32, "the attack is at %.2f of its level at 56 ms", early / full);
        reg(4, 0x20);
        run(1); run(0.8);
        CHECK(rms() < full * 0.05, "the release goes on");
        run(1.2);
        CHECK(!run(0.5), "it isn't silent after its release");

        // ring modulation: the sum and the difference, not the note
        start(clocks[k]);
        note(2, 150, 0x10, 0, 0, 0);
        note(0, 700, 0x15, 0, 0, 0xf0);
        run(0.2); run(1);
        CHECK(at(850) > 1500 && at(550) > 1500 && at(700) < at(850) / 10, "ring: %.0f %.0f %.0f", at(550), at(700), at(850));
        // sync: the other voice's pitch
        note(0, 700, 0x23, 0, 0, 0xf0);
        run(0.2); run(1);
        CHECK(at(150) > 500 && at(700) < at(750) / 10, "sync: %.0f %.0f %.0f", at(150), at(700), at(750));

        // the filter: low pass takes the top away and leaves the bottom
        start(clocks[k]);
        note(0, 110, 0x21, 0, 0, 0xf0);
        run(0.2); run(1);
        const double lo = at(110), hi = at(2200);
        reg(21, 0); reg(22, 0x40); reg(23, 0x01); reg(24, 0x1f);
        run(0.2); run(1);
        CHECK(at(110) > lo * 0.6 && at(2200) < hi * 0.2, "low pass: %.2f %.2f", at(110) / lo, at(2200) / hi);
        reg(22, 0xa0); reg(24, 0x4f);
        run(0.2); run(1);
        CHECK(at(110) < lo * 0.2, "high pass: %.2f", at(110) / lo);

        // samples on the volume register: a 500 Hz square at 8 kHz
        start(clocks[k]);
        note(0, 0, 0x49, 0, 0, 0xf0);
        for (int l = 0; l < 120; l++) {
            for (uint64_t t = at_q16 >> 16, e = (at_q16 + list_q16) >> 16; t < e; t += 128)
                sidpcm_write(t, 24, (uint8_t)((uint64_t)(t * 1000 / clk) & 1 ? 15 : 0));
            int16_t b[ARC_PCM_N];
            at_q16 += list_q16;
            sidpcm_list(b, list_q16);
            if (l == 20) n = 0;
            if (l >= 20) for (int i = 0; i < ARC_PCM_N; i++) x[n++] = b[i];
        }
        CHECK(at(500) > 1500, "samples on $D418: %.0f", at(500));

        // three voices at full volume (in and out of step) stay inside
        start(clocks[k]);
        for (int v = 0; v < 3; v++) note(v, 100 + v, 0x41, 0x800, 0, 0xf0);
        run(1); run(4);
        double top = 0;
        int cut = 0;
        for (int i = 0; i < n; i++) top = fmax(top, fabs(x[i])), cut += fabs(x[i]) >= 32767;
        CHECK(top > 20000 && cut < n / 100, "three voices reach %.0f, %d of %d samples cut", top, cut, n);
        CHECK(sidpcm_lost == 0, "%u writes lost", (unsigned)sidpcm_lost);
    }
    if (!fails) puts("  every check passed");
    return fails != 0;
}
