// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// input.h -- controllers and keyboard to the C64 (input.c)
//
// Console controller (1 and 2):
//   stick, left fire    the joystick (controller 1 in port 2, 2 in port 1)
//   right fire          SPACE
//   keypad 1 3 5 7      F1 F3 F5 F7
//   keypad 0            SPACE
//   keypad *  #         RUN/STOP, RETURN
//   keypad 2 4 6        the keys 1, 2 and J (a title's "Joystick")
//   keypad 9            swap the joystick ports
//   keypad 8            whole picture / close up
// USB pad 1 (2): as controller 1 (2): d-pad or left stick and the bottom or
// right face button the joystick; left face button SPACE, top RETURN,
// Start F1, Select RUN/STOP, L F3, R F5, ZL F7, ZR SPACE, Home swaps ports.
// USB keyboard: the C64's keys where they are on a C64; Esc RUN/STOP, Tab
// CTRL, Alt C=, Home CLR/HOME, End the pound sign, F1-F8 as on the C64,
// F9 swap ports, F10 picture, F11 or Page Up RESTORE, F12 reset.
// PAL <-> NTSC: controller 1's two fires and # held for 2 seconds, a pad's L,
// R and Select held for 2 seconds, or Ctrl+F12. While all three are down the
// C64 sees nothing from that controller or pad.
// Sampled sound or tones: controller 1's two fires and 5, a pad's L, R and
// ZL, or Ctrl+F10, at once.
// The disks' page: controller 1's two fires and 0, a pad's L, R and ZR, or
// Ctrl+F9, at once.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cvusb.h"

typedef struct {
    bool have[2];                       // controller 1, 2
    uint8_t joy[2], fire[2];            // as cvf_input: low = pressed
    int8_t key[2];                      // cvin_decode_key's: 0-9, 10 *, 11 #, -1
    bool pad_ok[2];
    gamepad_t pad[2];
    uint32_t pad_dirs[2];
    uint32_t now_us;                    // the time, for the keys that are held
} c64in_frame_t;

void c64in_init(void);
void c64in_key(const cvkey_t *k);       // each USB key event
void c64in_frame(const c64in_frame_t *f);   // once a list: into the CIA
bool c64in_swapped(void);
bool c64in_usb_down(uint8_t usage);     // a USB key, by its HID usage
bool c64in_take_view(void);             // the view key was pressed (once)
bool c64in_take_reset(void);
bool c64in_take_std(void);              // PAL <-> NTSC was asked for (once each time the keys are held)
bool c64in_take_disks(void);            // the disks' page was asked for (once each time they're pressed)
bool c64in_take_sound(void);            // samples <-> tones was asked for (once each time they're pressed)
