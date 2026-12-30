// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// drive.h -- a disk drive as the C64 sees it on its serial bus: a 1541's
// DOS, worked from a .d64 disk image, with no 6502 of its own (drive.c)
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DRIVE_RAM 0x1000                // the 1541's 2K, for M-R, M-W and its buffers, and what it has open

// a .d64: 35, 40 or 42 tracks, with an error byte for each sector or not
bool drive_size_ok(uint32_t size);
// mem: DRIVE_RAM bytes, on a word; before anything else
void drive_init(uint8_t *mem);
// the disk (img stays where it is, and is only read), or NULL for none. The
// drive's open files stay open, as when a disk is changed in a real one
void drive_insert(const uint8_t *img, uint32_t size);
void drive_reset(void);                 // switched on: no files open, "73,CBM DOS ..."

// ---- the serial bus, a byte at a time ----
void drive_atn(uint8_t b);              // a byte with ATN: LISTEN, TALK, OPEN, CLOSE ...
bool drive_put(uint8_t b, bool eoi);    // a data byte: false if the drive isn't listening
bool drive_talking(void);               // it was told to talk
int drive_get(bool *eoi);               // the next byte, or -1: it has none
int drive_peek_run(void);               // plain file bytes to come before the one with EOI, in this sector

// Programs of its own were started in the drive (M-E, B-E, U3 ...), which
// needs a real one: how many times since the reset
extern uint32_t drive_code_runs;
extern uint32_t drive_bytes;            // bytes sent and taken, ever (its light)

// ---- the disk's list, for the plugin's own pages ----
typedef struct {
    uint8_t type;                       // the directory's: 0x82 PRG ...
    uint8_t track, sector;
    uint8_t name[16];                   // padded with $A0
    uint16_t blocks;
} drive_file_t;
// entry n of the directory (0 is the first), scratched ones left out: false past the end
bool drive_dir(int n, drive_file_t *f);
// up to n bytes from the start of a file: how many there are
int drive_head(const drive_file_t *f, uint8_t *buf, int n, uint32_t *length);
void drive_pick(const drive_file_t *f); // LOAD"*" gets this program, as if it was the last one loaded
extern bool drive_loaded;               // a LOAD got a whole file (cleared by who asks)
const uint8_t *drive_disk_name(void);   // 16 bytes, padded with $A0
