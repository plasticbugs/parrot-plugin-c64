// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// machine.h -- the C64 a line at a time, and its picture (machine.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "c64.h"

extern uint8_t c64_fb[VIC_LINES][320];         // the display window, C64 pens 0-15
extern uint64_t c64_cells[VIC_LINES];          // a bit for each 8 pixels of a line: changed since cleared
#define C64_ALL_CELLS ((((uint64_t)1) << 40) - 1)
extern uint64_t c64_cycles;                    // since the power came on
extern uint32_t c64_frames;                    // VBLANKs

void c64_power(void);                          // ROMs and cartridge in place first
// PAL (the start) or NTSC: c64_power() after it, as the KERNAL looks which
// it is only when it starts ($02A6)
void c64_set_ntsc(bool ntsc);
void c64_reset(void);
// run until c64_cycles reaches target, calling vblank() at each VBLANK
// (the picture in c64_fb is whole then); true if there was one
bool c64_run_to(uint64_t target, void (*vblank)(void));
