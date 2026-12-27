// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// machine.c -- the C64 a raster line at a time (Frodo's line-based loop,
// as frank-c64's C64_rp2350.cpp runs it), and its picture as 200 lines of
// 320 pens with a bit for each line that changed.
#include <string.h>
#include "c64.h"
#include "machine.h"
#include "sid.h"

// PAL: the 6569. NTSC: the 6567R8, 65 cycles a line and 263 lines, 59.83
// frames a second. A Bad Line takes 40 cycles from the 6510 on both.
static const c64_timing_t timings[2] = {
    {.clock_hz = 985248, .rasters = 312, .line_cycles = 63, .bad_line_cycles = 23, .hz = 50, .ntsc = false},
    {.clock_hz = 1022727, .rasters = 263, .line_cycles = 65, .bad_line_cycles = 25, .hz = 60, .ntsc = true},
};
c64_timing_t c64_timing = {.clock_hz = 985248, .rasters = 312, .line_cycles = 63, .bad_line_cycles = 23, .hz = 50, .ntsc = false};

void c64_set_ntsc(bool ntsc) { c64_timing = timings[ntsc]; }

uint8_t c64_fb[VIC_LINES][320] __attribute__((aligned(4)));
uint64_t c64_cells[VIC_LINES];
uint64_t c64_cycles;
uint32_t c64_frames;

// the line drawn: kept, with a bit for each 8 pixels that changed (both
// word aligned: two words a cell)
void C64_HOT vic_line_out(unsigned line, const uint8_t *pens)
{
    uint32_t *d = (uint32_t *)c64_fb[line];
    const uint32_t *s = (const uint32_t *)pens;
    uint64_t changed = 0;
    for (unsigned c = 0; c < 40; c++, d += 2, s += 2) {
        const uint32_t a = s[0], b = s[1];
        if ((d[0] ^ a) | (d[1] ^ b)) {
            d[0] = a;
            d[1] = b;
            changed |= (uint64_t)1 << c;
        }
    }
    c64_cells[line] |= changed;
}

void c64_power(void)
{
    // RAM as it comes up: 64 bytes of $00, 64 of $FF, and so on
    for (unsigned i = 0; i < C64_RAM_SIZE; i++)
        c64_ram[i] = (i & 64) ? 0xff : 0x00;
    memset(c64_color, 0, sizeof c64_color);
    memset(c64_fb, 0, sizeof c64_fb);
    for (unsigned i = 0; i < VIC_LINES; i++) c64_cells[i] = C64_ALL_CELLS;
    vic_init();
    cia_init();
    sid_reset();
    cpu_init();
    cart_reset();
    cpu_reset();
}

void c64_reset(void)
{
    cia_reset();
    sid_reset();
    cart_reset();
    cpu_reset();
}

bool C64_HOT c64_run_to(uint64_t target, void (*vblank)(void))
{
    bool any = false;
    while ((int64_t)(target - c64_cycles) > 0) {
        int cycles_left;
        const unsigned flags = vic_emulate_line(&cycles_left);
        cia_emulate_line(c64_timing.line_cycles);
        sid_set_time(c64_cycles);
        // The VIC counts to line 0 a cycle late, so $D012 shows the last line
        // for a cycle more. Ballblazer's NTSC start waits for just that. (On
        // PAL nothing has needed it, and PAL stays as it was.)
        if (c64_timing.ntsc) {
            const unsigned y = vic_raster_y();
            if (y == 0) cycles_left--;
            else if (y == c64_timing.rasters - 1u) cycles_left++;
        }
        cpu_emulate_line(cycles_left);
        c64_cycles += c64_timing.line_cycles;
        if (flags & VIC_VBLANK) {
            c64_frames++;
            cia_count_tod();
            any = true;
            if (vblank) vblank();
        }
    }
    return any;
}
