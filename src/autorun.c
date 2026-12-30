// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// autorun.c -- starts a program from the disk the way a person would: LOAD
// and RUN typed at BASIC's READY, so the program finds the C64 as it expects.
//
//   it loads where BASIC programs go      LOAD"*",8,1  RUN
//   a BASIC program from somewhere else   LOAD"*",8    RUN     (a VIC-20's, a PET's)
//   it loads over the KERNAL's vectors    LOAD"*",8,1          (it starts itself)
//   anything else                         LOAD"*",8,1  SYS its address
//
// "*" is the program loaded last, for a real drive too, so the drive is told
// which one that is (drive_pick) and any name works.
#include <stdio.h>
#include <string.h>
#include "autorun.h"
#include "c64.h"

static enum { NOTHING, TYPE_LOAD, LOADING, TYPE_RUN } stage;
static char load_text[16], run_text[12];
static uint8_t typed;

// is there a BASIC line at p, for memory at `at`: a link to the next line, just past a 0
static bool basic_line(const uint8_t *p, int n, unsigned at)
{
    if (n < 7) return false;
    const unsigned link = p[0] | (unsigned)p[1] << 8;
    if (link < at + 5 || link >= at + 256) return false;
    const int last = (int)(link - at) - 1;
    return last < n && p[last] == 0;
}

autorun_t autorun_kind(const uint8_t *h, int n, uint32_t length)
{
    if (n < 3) return RUN_BASIC;
    const unsigned at = h[0] | (unsigned)h[1] << 8;
    const uint32_t end = at + length - 2;
    if (at == 0x0801) return RUN_BASIC;
    if (at < 0x0334 && end > 0x0300) return RUN_ITSELF;         // BASIC's and the KERNAL's vectors
    if (at < 0x0200 && end > 0x01e0) return RUN_ITSELF;         // the stack
    if (at < 0x0801 && end > 0x0810) {                          // the screen too, or a byte early
        const unsigned off = 0x0801 - at + 2;
        if (off + 8 > (unsigned)n || h[off + 1] != 0) return RUN_BASIC;
    }
    if (basic_line(h + 2, n - 2, at)) return RUN_MOVED;
    return RUN_SYS;
}

bool autorun_disk(const drive_file_t *file)
{
    drive_file_t f;
    stage = NOTHING;
    if (file) f = *file;
    else {
        int n = 0;
        do if (!drive_dir(n++, &f)) return false;
        while ((f.type & 0x87) != 0x82);
    }
    uint8_t head[300];
    uint32_t length;
    const int n = drive_head(&f, head, sizeof head, &length);
    const autorun_t kind = autorun_kind(head, n, length);
    drive_pick(&f);
    snprintf(load_text, sizeof load_text, "LOAD\"*\",8%s\r", kind == RUN_MOVED ? "" : ",1");
    if (kind == RUN_SYS && n >= 2) snprintf(run_text, sizeof run_text, "SYS%u\r", (unsigned)(head[0] | head[1] << 8));
    else snprintf(run_text, sizeof run_text, "RUN\r");
    typed = 0;
    stage = TYPE_LOAD;
    return true;
}

void autorun_stop(void) { stage = NOTHING; }

// BASIC waits for a line: the cursor on, no key waiting, and the KERNAL in its
// loop for one ($E5CD)
static bool ready(void)
{
    const uint16_t pc = cpu_pc();
    return pc >= 0xe5cd && pc <= 0xe5d6 && !c64_ram[0xcc] && !c64_ram[0xc6];
}

// the next piece of s into the KERNAL's keyboard buffer: true once it's all typed
static bool type(const char *s)
{
    int n = (int)strlen(s + typed);
    if (n > 10) n = 10;
    memcpy(c64_ram + 0x277, s + typed, (size_t)n);
    c64_ram[0xc6] = (uint8_t)n;
    typed = (uint8_t)(typed + n);
    return !s[typed];
}

void autorun_step(void)
{
    switch (stage) {
        case TYPE_LOAD:
            if (ready() && type(load_text)) stage = LOADING, drive_loaded = false;
            break;
        case LOADING:
            if (!ready() || c64_ram[0x3a] != 0xff) break;       // (not a program's INPUT: direct mode)
            typed = 0;
            stage = drive_loaded ? TYPE_RUN : NOTHING;      // (an error: it's on the screen)
            if (stage == NOTHING) break;
            // fall through
        case TYPE_RUN:
            if (ready() && type(run_text)) stage = NOTHING;
            break;
        default: break;
    }
}
