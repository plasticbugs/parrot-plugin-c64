// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// roms.h -- finds the C64's three ROMs on the card, whatever their files are
// called (roms.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../sdk/firmware/revc/sdplayer/fsro.h"

enum { ROM_KERNAL, ROM_BASIC, ROM_CHAR, ROM_KINDS };
extern const char *const rom_names[ROM_KINDS];  // the names the README gives, in /BIOS
extern const uint32_t rom_sizes[ROM_KINDS];     // 8192, 8192, 4096

typedef enum {
    ROM_MISSING,                        // no file for it
    ROM_SIZE,                           // a file with its name, of another size
    ROM_WRONG,                          // a file with its name and size that isn't this ROM
    ROM_UNREAD,                         // it's the one, and the card didn't give it
    ROM_FOUND,
} rom_state_t;

typedef struct {
    rom_state_t state;
    char path[128];                     // the file used, or the wrong one
    uint32_t size;                      // the wrong one's size
} rom_t;

// Looks in this order, for each ROM until it's there:
//   1. /BIOS under the usual names ("kernel" too)
//   2. where the person once picked it for the menu (/PLUGINS/NEEDS.TXT)
//   3. every file in /BIOS of the right size, by what is in it, then in the
//      folders in /BIOS (its C64 folder first). A 16K file with BASIC and
//      the KERNAL counts, and MAME's c64.zip.
//   4. the folders the plugin used once: /C64, /C64_KERNAL and so on, /
// buf: a buffer of rom_sizes[k] for each. work: work_size bytes of memory to
// use meanwhile, on a word (64K will do, a zip wants more). service() now and then.
// True if all three are there.
bool roms_find(fs_t *fs, uint8_t *const buf[ROM_KINDS], uint8_t *work, uint32_t work_size, void (*service)(void), rom_t out[ROM_KINDS]);

// is it one, by its contents (rom_sizes[k] bytes): 0 no, 1 another version
// (JiffyDOS, another country's), up to 4 the C64's usual one
int rom_rank(int k, const uint8_t *rom);
