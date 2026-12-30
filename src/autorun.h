// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// autorun.h -- starting a program from the disk (autorun.c)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "drive.h"

// how a program wants to be started, from its first bytes
typedef enum { RUN_BASIC, RUN_MOVED, RUN_ITSELF, RUN_SYS } autorun_t;
autorun_t autorun_kind(const uint8_t *head, int n, uint32_t length);

// The C64 was just switched on or reset: load entry `file` of the disk's
// directory (NULL: the first program) once BASIC is ready, and start it.
// False if the disk has no program.
bool autorun_disk(const drive_file_t *file);
void autorun_stop(void);
void autorun_step(void);                // once a list, after the C64 ran
