// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// screen.h -- the C64's picture on the console (screen.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "arcade/arcscreen.h"

extern const uint8_t screen_tms_of[16];
void screen_init(void);
// what changed in c64_fb into the screen's picture, `budget` 8-pixel runs
// at most (a picture can take more than one call); 1 when a picture is done
int screen_encode(arc_screen_t *s, int budget);
// a picture is part made (screen_encode goes on with it)
bool screen_busy(void);
// runs a VBLANK: a quarter of the screen (about 6 ms at 150 MHz)
#ifndef SCREEN_BUDGET
#define SCREEN_BUDGET 1536
#endif
// whole picture (scaled) <-> the middle, one for one
void screen_toggle_view(void);
bool screen_close_view(void);
