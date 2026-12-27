// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// palntsc.h -- is a game PAL or NTSC: by its file's name, or as the player
// last chose with the keys, kept on the card (palntsc.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../sdk/firmware/revc/sdplayer/fsro.h"

typedef enum { PALNTSC_NONE = -1, PALNTSC_PAL = 0, PALNTSC_NTSC = 1 } palntsc_t;

// By the name alone, NONE if it doesn't say:
//   1. PAL, FIX, FIXED, NTSCFIX or NTSCFIXED as a word anywhere: PAL. ("NTSC
//      fixed" is a PAL game made to run on both.)
//   2. EUROPE, EUR, EU, E or UK as a word in a tag, ( ) or [ ]: PAL.
//   3. NTSC as a word anywhere: NTSC.
//   4. A tag that is nothing but USA, US or U: NTSC. "Game (USA).crt", and
//      not "Agent USA.crt", "Game (US Gold).crt" or "Game (USA, Japan).crt".
//   5. Anything else: NONE.
// Any case, and a word ends at anything but a letter or a digit. Only the
// file's own name counts, without its folders and extension.
palntsc_t palntsc_by_name(const char *path);

// The choices are in /C64/PALNTSC.SAV, 8K, made the first time one is saved.
// path and size are the game's as the menu gave them ("" and 0: BASIC).
palntsc_t palntsc_load(fs_t *fs, const char *path, uint32_t size);
// false: not saved (no room, read-only, no card), and nothing else harmed.
// Both open the file on fs: a file opened before isn't open any more.
bool palntsc_save(fs_t *fs, fs_write_fn wr, const char *path, uint32_t size, bool ntsc);
// The same for all the games whose name doesn't say and that have no choice of
// their own, in the same file: NONE until the player picks one
palntsc_t palntsc_rest_load(fs_t *fs);
bool palntsc_rest_save(fs_t *fs, fs_write_fn wr, bool ntsc);
// The same for the sound, in the same file: true if the game was last set to
// tones (the start is samples)
bool tones_load(fs_t *fs, const char *path, uint32_t size);
bool tones_save(fs_t *fs, fs_write_fn wr, const char *path, uint32_t size, bool tones);
