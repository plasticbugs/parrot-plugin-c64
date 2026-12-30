// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// input.c -- the controllers and the USB keyboard as the C64's joysticks and
// keyboard. The table of keys follows the C64's own layout on a US
// keyboard (by place, as VICE's positional map and frank-c64's do).
#include <string.h>
#include "c64.h"
#include "cvhome.h"
#include "input.h"

// the C64's keyboard matrix: PA bit (row) * 8 + PB bit (column)
#define K(a, b) ((a) << 3 | (b))
enum {
    C64_DEL = K(0, 0), C64_RETURN = K(0, 1), C64_RIGHT = K(0, 2), C64_F7 = K(0, 3),
    C64_F1 = K(0, 4), C64_F3 = K(0, 5), C64_F5 = K(0, 6), C64_DOWN = K(0, 7),
    C64_LSHIFT = K(1, 7), C64_RSHIFT = K(6, 4), C64_HOME = K(6, 3),
    C64_CTRL = K(7, 2), C64_SPACE = K(7, 4), C64_CBM = K(7, 5), C64_STOP = K(7, 7),
    C64_1 = K(7, 0), C64_2 = K(7, 3), C64_J = K(4, 2),
};
#define SHIFTED 0x80            // with SHIFT
#define NONE    0xff

// HID usage -> matrix key (| SHIFTED), NONE
static const uint8_t usage_key[0x68] = {
    [0x04] = K(1, 2), [0x05] = K(3, 4), [0x06] = K(2, 4), [0x07] = K(2, 2),        // A B C D
    [0x08] = K(1, 6), [0x09] = K(2, 5), [0x0a] = K(3, 2), [0x0b] = K(3, 5),        // E F G H
    [0x0c] = K(4, 1), [0x0d] = K(4, 2), [0x0e] = K(4, 5), [0x0f] = K(5, 2),        // I J K L
    [0x10] = K(4, 4), [0x11] = K(4, 7), [0x12] = K(4, 6), [0x13] = K(5, 1),        // M N O P
    [0x14] = K(7, 6), [0x15] = K(2, 1), [0x16] = K(1, 5), [0x17] = K(2, 6),        // Q R S T
    [0x18] = K(3, 6), [0x19] = K(3, 7), [0x1a] = K(1, 1), [0x1b] = K(2, 7),        // U V W X
    [0x1c] = K(3, 1), [0x1d] = K(1, 4),                                            // Y Z
    [0x1e] = K(7, 0), [0x1f] = K(7, 3), [0x20] = K(1, 0), [0x21] = K(1, 3),        // 1 2 3 4
    [0x22] = K(2, 0), [0x23] = K(2, 3), [0x24] = K(3, 0), [0x25] = K(3, 3),        // 5 6 7 8
    [0x26] = K(4, 0), [0x27] = K(4, 3),                                            // 9 0
    [0x28] = C64_RETURN, [0x29] = C64_STOP, [0x2a] = C64_DEL, [0x2b] = C64_CTRL,   // Enter Esc Backspace Tab
    [0x2c] = C64_SPACE,
    [0x2d] = K(5, 0),           // - : +
    [0x2e] = K(5, 3),           // = : -
    [0x2f] = K(5, 6),           // [ : @
    [0x30] = K(6, 1),           // ] : *
    [0x31] = K(6, 6),           // \ : up arrow
    [0x33] = K(5, 5),           // ; : colon
    [0x34] = K(6, 2),           // ' : semicolon
    [0x35] = K(7, 1),           // ` : left arrow
    [0x36] = K(5, 7), [0x37] = K(5, 4), [0x38] = K(6, 7),                          // , . /
    [0x3a] = C64_F1, [0x3b] = C64_F1 | SHIFTED, [0x3c] = C64_F3, [0x3d] = C64_F3 | SHIFTED,
    [0x3e] = C64_F5, [0x3f] = C64_F5 | SHIFTED, [0x40] = C64_F7, [0x41] = C64_F7 | SHIFTED,
    [0x49] = C64_DEL | SHIFTED, // Insert
    [0x4a] = C64_HOME,          // Home
    [0x4c] = C64_DEL,           // Delete
    [0x4d] = K(6, 0),           // End : pound
    [0x4e] = K(6, 5),           // Page Down : =
    [0x4f] = C64_RIGHT, [0x50] = C64_RIGHT | SHIFTED,                               // right, left
    [0x51] = C64_DOWN, [0x52] = C64_DOWN | SHIFTED,                                 // down, up
    [0x64] = K(6, 0),           // the key by left Shift on a European keyboard : pound
};

#define USAGE_F9  0x42          // swap the joysticks; with Ctrl, the disks
#define USAGE_F10 0x43          // whole picture / close up; with Ctrl, samples or tones
#define USAGE_F11 0x44          // RESTORE
#define USAGE_F12 0x45          // reset the C64; with Ctrl, as the other of PAL and NTSC
#define USAGE_PGUP 0x4b         // RESTORE

static uint8_t usb_down[32];    // a bit a usage
static uint8_t usb_mods;
static bool swapped;            // controller 1 on port 1 (else port 2)
static bool want_view, want_reset, want_std, want_sound, want_disks;
static cvhome_t std_held;       // the keys for PAL <-> NTSC, timed as the menu's are
static bool std_done;           // they have done it: let go first

void c64in_init(void)
{
    memset(usb_down, 0, sizeof usb_down);
    usb_mods = 0;
    swapped = false;
}

bool c64in_swapped(void) { return swapped; }
void c64in_swap(void) { swapped = !swapped; }

static void press(uint8_t *m, uint8_t *rv, uint8_t k)
{
    if (k == NONE) return;
    if (k & SHIFTED) press(m, rv, C64_LSHIFT);
    k &= 0x3f;
    m[k >> 3] &= (uint8_t)~(1 << (k & 7));
    rv[k & 7] &= (uint8_t)~(1 << (k >> 3));
}

void c64in_key(const cvkey_t *k)
{
    usb_mods = k->mods;
    if (k->down) usb_down[k->usage >> 3] |= (uint8_t)(1 << (k->usage & 7));
    else usb_down[k->usage >> 3] &= (uint8_t)~(1 << (k->usage & 7));
    if (!k->down) return;
    switch (k->usage) {
        case USAGE_F9:
            if (k->mods & CVKEY_CTRL) want_disks = true;
            else swapped = !swapped;
            break;
        case USAGE_F10:
            if (k->mods & CVKEY_CTRL) want_sound = true;
            else want_view = true;
            break;
        case USAGE_F11: case USAGE_PGUP: cpu_async_nmi(); break;
        case USAGE_F12:
            if (k->mods & CVKEY_CTRL) want_std = true;
            else want_reset = true;
            break;
    }
}

bool c64in_usb_down(uint8_t usage) { return usb_down[usage >> 3] >> (usage & 7) & 1; }
bool c64in_take_view(void) { bool v = want_view; want_view = false; return v; }
bool c64in_take_reset(void) { bool v = want_reset; want_reset = false; return v; }
bool c64in_take_std(void) { bool v = want_std; want_std = false; return v; }
bool c64in_take_disks(void) { bool v = want_disks; want_disks = false; return v; }
bool c64in_take_sound(void) { bool v = want_sound; want_sound = false; return v; }

// a keypad key (cvinput.h's numbers: 0-9, 10 *, 11 #) -> matrix key
static uint8_t keypad_key(int key)
{
    switch (key) {
        case 1: return C64_F1;
        case 3: return C64_F3;
        case 5: return C64_F5;
        case 7: return C64_F7;
        case 0: return C64_SPACE;
        case 2: return C64_1;
        case 4: return C64_2;
        case 6: return C64_J;
        case 10: return C64_STOP;
        case 11: return C64_RETURN;
        default: return NONE;
    }
}

// a console controller (low = pressed, as cvf_input) -> C64 joystick bits (0: pressed)
static uint8_t console_joy(uint8_t joy, uint8_t fire)
{
    uint8_t j = 0xff;
    if (!(joy & 1)) j &= ~0x01;     // N: up
    if (!(joy & 4)) j &= ~0x02;     // S: down
    if (!(joy & 8)) j &= ~0x04;     // W: left
    if (!(joy & 2)) j &= ~0x08;     // E: right
    if (!(fire & 1)) j &= ~0x10;    // left fire
    return j;
}

#define PAD_STD   (GP_L | GP_R | GP_MINUS)
#define PAD_SOUND (GP_L | GP_R | GP_ZL)
#define PAD_DISKS (GP_L | GP_R | GP_ZR)

static uint8_t pad_joy(const gamepad_t *p, uint32_t dirs)
{
    uint8_t j = 0xff;
    if (dirs & GP_UP) j &= ~0x01;
    if (dirs & GP_DOWN) j &= ~0x02;
    if (dirs & GP_LEFT) j &= ~0x04;
    if (dirs & GP_RIGHT) j &= ~0x08;
    if (p->buttons & (GP_SOUTH | GP_EAST)) j &= ~0x10;
    return j;
}

void c64in_frame(const c64in_frame_t *f)
{
    uint8_t m[8], rv[8];
    memset(m, 0xff, 8);
    memset(rv, 0xff, 8);

    // the keyboard
    for (unsigned u = 4; u < sizeof usage_key; u++)
        if (usb_down[u >> 3] & (1 << (u & 7))) {
            const uint8_t k = usage_key[u];
            if (k || u == 0x2a || u == 0x4c) press(m, rv, k);
        }
    if (usb_mods & 0x02) press(m, rv, C64_LSHIFT);
    if (usb_mods & 0x20) press(m, rv, C64_RSHIFT);
    if (usb_mods & CVKEY_CTRL) press(m, rv, C64_CTRL);
    if (usb_mods & CVKEY_ALT) press(m, rv, C64_CBM);

    // the console's controllers: the stick and the left fire are a
    // joystick, the right fire SPACE, the keypad keys
    static int8_t last_key[2] = {-1, -1};
    static uint32_t last_pad[2];
    bool std_keys = false;                      // all of PAL <-> NTSC's keys are down
    bool sound_keys = false;                    // and all of samples <-> tones'
    bool disk_keys = false;                     // and the disks' page's
    uint8_t port_a = 0xff, port_b = 0xff;      // controller 1's port, controller 2's
    for (int c = 0; c < 2; c++) {
        if (!f->have[c]) continue;
        if (f->key[c] != last_key[c]) {         // keys that act once, when pressed
            if (f->key[c] == 9) swapped = !swapped;
            if (f->key[c] == 8) want_view = true;
            last_key[c] = f->key[c];
        }
        if (c == 0 && !(f->fire[c] & 3) && f->key[c] == 11) {   // both fires and #
            std_keys = true;
            continue;
        }
        if (c == 0 && !(f->fire[c] & 3) && f->key[c] == 5) {    // both fires and 5
            sound_keys = true;
            continue;
        }
        if (c == 0 && !(f->fire[c] & 3) && f->key[c] == 0) {    // both fires and 0
            disk_keys = true;
            continue;
        }
        uint8_t j = console_joy(f->joy[c], f->fire[c]);
        if (c == 0) port_a &= j;
        else port_b &= j;
        if (!(f->fire[c] & 2)) press(m, rv, C64_SPACE);
        press(m, rv, keypad_key(f->key[c]));
    }

    // USB pads: pad 1 with controller 1, pad 2 with controller 2
    for (int n = 0; n < 2; n++) {
        if (!f->pad_ok[n]) continue;
        const gamepad_t *p = &f->pad[n];
        const uint32_t b = p->buttons;
        if ((b & PAD_STD) == PAD_STD) {
            std_keys = true;
            last_pad[n] = b;
            continue;
        }
        if ((b & PAD_SOUND) == PAD_SOUND) {
            sound_keys = true;
            last_pad[n] = b;
            continue;
        }
        if ((b & PAD_DISKS) == PAD_DISKS) {
            disk_keys = true;
            last_pad[n] = b;
            continue;
        }
        const uint8_t j = pad_joy(p, f->pad_dirs[n]);
        if (n == 0) port_a &= j;
        else port_b &= j;
        if ((b & ~last_pad[n]) & GP_HOME) swapped = !swapped;
        last_pad[n] = b;
        if (b & (GP_WEST | GP_ZR)) press(m, rv, C64_SPACE);
        if (b & GP_NORTH) press(m, rv, C64_RETURN);
        if (b & GP_PLUS) press(m, rv, C64_F1);
        if (b & GP_MINUS) press(m, rv, C64_STOP);
        if (b & GP_L) press(m, rv, C64_F3);
        if (b & GP_R) press(m, rv, C64_F5);
        if (b & GP_ZL) press(m, rv, C64_F7);
    }

    const bool held = cvhome_step(&std_held, f->now_us, std_keys);
    if (!std_held.on) std_done = false;
    if (held && !std_done) want_std = std_done = true;
    static bool sound_down;
    if (sound_keys && !sound_down) want_sound = true;
    sound_down = sound_keys;
    static bool disks_down;
    if (disk_keys && !disks_down) want_disks = true;
    disks_down = disk_keys;

    memcpy(cia1_key_matrix, m, 8);
    memcpy(cia1_rev_matrix, rv, 8);
    // controller 1 on port 2 unless swapped (most games read port 2)
    cia1_joystick2 = swapped ? port_b : port_a;
    cia1_joystick1 = swapped ? port_a : port_b;
}
