// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// disks.h -- the disks of the game that was opened: its .d64, the others
// that belong to it (Disk 2, Side B), and the disks in a .zip (disks.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../sdk/firmware/revc/sdplayer/fsro.h"

#define DISKS_MAX  8
#define DISKS_ROOM (3u << 20)           // the memory it wants, in the PSRAM

// n bytes of a file from off (the file is open on fs)
typedef bool (*disks_read_fn)(const fs_file_t *f, uint32_t off, uint8_t *to, uint32_t n);

// The file at path (f, from the menu) and its others, found by name in the
// same folder. room: DISKS_ROOM bytes. The first disk isn't in the drive yet:
// disks_put(0 ...) does that. NULL, or what is wrong with the file.
const char *disks_open(fs_t *fs, const char *path, const fs_file_t *f, uint8_t *room, disks_read_fn read);
int disks_count(void);                  // 0: no disk was opened
int disks_first(void);                  // the one that was opened
int disks_in(void);                     // the one in the drive
void disks_name(int i, char out[30]);   // for a page: 29 characters at most
// into the drive, read from the card the first time: false if it won't read
bool disks_put(int i);

// "Game (Disk 1).d64" and "Game (Disk 2).d64", "game_a.d64" and "game_b.d64":
// the same but for the disk's number or letter
bool disks_same_game(const char *a, const char *b);
