// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// iec.h -- the drive on the C64's KERNAL (iec.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>

// kernal: the plugin's copy of the ROM, 8K. The drive is on from then on:
// c64_power() or c64_reset() after it. Without it the C64 is as it was.
void iec_attach(uint8_t *kernal);
// $DD00 was read this often: a program that waits for a drive's own code does little else
extern uint32_t iec_polls;
// Called at each of the C64's frames or so. True, once a start, when a program
// sent code to the drive's processor and has waited for it for 3 seconds
// since, or crashed: it needs a real drive. iec_watch_start() with each start.
bool iec_stuck(uint8_t frames_a_second);
void iec_watch_start(void);
