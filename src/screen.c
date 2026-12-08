// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// screen.c -- the C64's 320 x 200 display window on the console's 256 x 192.
//
// Whole (the start): lib/scalen's rule makes 5 columns 4 and 25 lines 24
// (the pairs spread evenly; a pair becomes one pixel, and a stroke one
// pixel wide is kept), so all of the picture is there, a little narrower.
// The C64's 16 colours become the TMS9918's by a table (below), and each
// 8-pixel run shows the two colours arc_screen_span picks: where a run has
// more, the odd pixel gives way.
//
// Close: 256 x 192 of the 320 x 200 one for one, columns 32-287 and lines
// 4-195 (the middle 32 of the 40 characters and 24 of the 25 rows), so a
// character lines up with the console's 8-pixel runs and text is sharp.
//
// Only runs whose source pixels changed are made again (machine.c keeps a
// bit for each 8 of a line's pixels).
#include <string.h>
#include "arcade/arcscreen.h"
#include "cvscale.h"
#include "scalen/scalen.h"
#include "machine.h"
#include "screen.h"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#define SCREEN_HOT __attribute__((section(".time_critical.screen")))
#else
#define SCREEN_HOT
#endif

static scalen_map_t rows;
static bool close_view;
static uint64_t span_cells[32];         // the source cells an output run reads (whole picture)

// C64 colour -> TMS9918 colour, by eye: the C64's are darker and browner,
// and the TMS9918 has no brown, orange or dark grey
//   0 black      1 black         8 orange      10 dark yellow
//   1 white     15 white         9 brown        6 dark red
//   2 red        8 medium red   10 light red    9 light red
//   3 cyan       7 cyan         11 dark grey    1 black
//   4 purple    13 magenta      12 grey        14 grey
//   5 green     12 dark green   13 light green  3 light green
//   6 blue       4 dark blue    14 light blue   5 light blue
//   7 yellow    11 light yellow 15 light grey  14 grey
const uint8_t screen_tms_of[16] = {1, 15, 8, 7, 13, 12, 4, 11, 10, 6, 9, 1, 14, 3, 5, 14};

void screen_init(void)
{
    scalen_map(&rows, VIC_LINES, 192);
    for (int cx = 0; cx < 32; cx++) {
        // source pixels 10 cx - 1 to 10 cx + 10 (the pairs' neighbours too)
        int x0 = 10 * cx - 1, x1 = 10 * cx + 10;
        if (x0 < 0) x0 = 0;
        if (x1 > 319) x1 = 319;
        uint64_t m = 0;
        for (int c = x0 / 8; c <= x1 / 8; c++) m |= (uint64_t)1 << c;
        span_cells[cx] = m;
    }
}

static void all_changed(void)
{
    for (unsigned i = 0; i < VIC_LINES; i++) c64_cells[i] = C64_ALL_CELLS;
}

void screen_toggle_view(void)
{
    close_view = !close_view;
    all_changed();
}

bool screen_close_view(void) { return close_view; }

// A picture is made over as many VBLANKs as it takes at `budget` runs
// each, so a list that has a whole new screen to make (a scroll) still
// keeps its time. The rows to make are found at the start (the lines each
// reads, changed since the last picture); a row made in a later VBLANK
// shows the C64's picture as it is by then.
static int pass_row = -1;               // the next row of the picture being made (-1: none)
static uint64_t row_m[192];             // the cells each row of it reads that changed

static bool pass_start(void)
{
    bool any = false;
    for (int r = 0; r < 192; r++) {
        uint64_t m;
        if (close_view) {
            m = c64_cells[r + 4] >> 4;
        } else {
            const int y = rows.pos[r];
            m = c64_cells[y];
            if (rows.pair[r]) {
                m |= c64_cells[y + 1];
                if (y > 0) m |= c64_cells[y - 1];
                if (y + 2 < VIC_LINES) m |= c64_cells[y + 2];
            }
        }
        row_m[r] = m;
        any |= m != 0;
    }
    memset(c64_cells, 0, sizeof c64_cells);
    return any;
}

bool screen_busy(void) { return pass_row >= 0; }

int SCREEN_HOT screen_encode(arc_screen_t *s, int budget)
{
    static uint8_t merged[320 + 8];
    if (pass_row < 0) {
        if (!pass_start()) return 0;
        pass_row = 0;
    }
    int r = pass_row;
    for (; r < 192 && budget > 0; r++) {
        const uint64_t m = row_m[r];
        if (!m) continue;
        const uint8_t *src;
        if (close_view) {
            src = c64_fb[r + 4] + 32;
        } else if (rows.pair[r]) {
            scalen_row(&c64_fb[0][0], 320, 320, VIC_LINES, &rows, r, merged);
            src = merged;
        } else {
            src = c64_fb[rows.pos[r]];
        }
        const unsigned base = (unsigned)(r >> 3) * 256 + (unsigned)(r & 7);
        uint8_t px[8], c[8];
        for (int cx = 0; cx < 32; cx++) {
            if (close_view) {
                if (!(m >> cx & 1)) continue;
                memcpy(px, src + cx * 8, 8);
            } else {
                if (!(m & span_cells[cx])) continue;
                // 10 pens to 8, as scalen_line makes 320 columns 256: of
                // each 5 the 3rd and 4th become one, by the pens either side
                const uint8_t *p = src + cx * 10;
                px[0] = p[0];
                px[1] = p[1];
                px[2] = cvscale_pick(p[2], p[3], p[1], p[4]);
                px[3] = p[4];
                px[4] = p[5];
                px[5] = p[6];
                px[6] = cvscale_pick(p[7], p[8], p[6], p[9]);
                px[7] = p[9];
            }
            for (int i = 0; i < 8; i++) c[i] = screen_tms_of[px[i] & 15];
            arc_screen_span(s, base + (unsigned)cx * 8, c);
            budget--;
        }
        arc_screen_band(s, (unsigned)(r >> 3));
    }
    if (r < 192) {
        pass_row = r;
        return 0;
    }
    pass_row = -1;
    arc_screen_done(s);
    return 1;
}
