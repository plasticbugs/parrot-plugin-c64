// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// disks.c -- the disks of the game that was opened. Files are read once and
// kept in the PSRAM, so changing back to a disk needs no card.
#include <stdio.h>
#include <string.h>
#include "disks.h"
#include "drive.h"
#include "../sdk/firmware/revc/sdk/swzip.h"

#define IMAGE    (256u << 10)           // a disk's place
#define ZIP_AT   (2u << 20)             // the .zip, while its disks are taken out
#define ZIP_MAX  (DISKS_ROOM - ZIP_AT - 8192)
#define TABLE_AT (DISKS_ROOM - 8192)

typedef struct {
    fs_file_t file;
    char name[FS_LNAME];
    uint32_t size;
    bool here;                          // read into its place
} disk_t;
_Static_assert(DISKS_MAX * IMAGE <= ZIP_AT, "the disks' places");
_Static_assert((DISKS_MAX + 1) * sizeof(disk_t) <= DISKS_ROOM - TABLE_AT, "the table");

static fs_t *fs;
static uint8_t *room;
static disks_read_fn rd;
static disk_t *d;                       // the table, in the room
static uint8_t count, first, in;

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool letter(char c) { c = low(c); return c >= 'a' && c <= 'z'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

// If a disk's number or letter is at s + i, how long it is; else 0. It
// follows "disk", "disc", "side", "part" or "tape" (and a space or so), or it
// ends the name: "game1", "game_b", "game (2)".
static int mark(const char *s, int i, int end)
{
    int n = 0;
    if (digit(s[i])) {
        if (i && digit(s[i - 1])) return 0;
        while (i + n < end && digit(s[i + n])) n++;
        if (n > 2) return 0;
    } else {
        const char c = low(s[i]);
        if (c < 'a' || c > 'h' || (i + 1 < end && letter(s[i + 1]))) return 0;
        n = 1;
    }
    int w = i;
    while (w && (s[w - 1] == ' ' || s[w - 1] == '_' || s[w - 1] == '-' || s[w - 1] == '.' || s[w - 1] == '#')) w--;
    static const char *const words[] = {"disk", "disc", "side", "part", "tape"};
    for (unsigned k = 0; k < 5 && w >= 4; k++) {
        int j = 0;
        while (j < 4 && low(s[w - 4 + j]) == words[k][j]) j++;
        if (j == 4) return n;
    }
    // ("Disk 1A": the letter after a number that is one)
    if (!digit(s[i]) && i && digit(s[i - 1])) {
        int b = i - 1;
        while (b && digit(s[b - 1])) b--;
        if (mark(s, b, end)) return n;
    }
    int e = i + n;
    if (e < end && (s[e] == ')' || s[e] == ']')) e++;
    if (e != end || i == 0) return 0;
    return digit(s[i]) || !(letter(s[i - 1]) || digit(s[i - 1])) ? n : 0;
}

static int stem(const char *s)          // its length without the extension
{
    const char *dot = strrchr(s, '.');
    return (int)(dot ? (size_t)(dot - s) : strlen(s));
}

bool disks_same_game(const char *a, const char *b)
{
    const int na = stem(a), nb = stem(b);
    int i = 0, j = 0;
    bool any = false;
    while (i < na && j < nb) {
        const int ma = mark(a, i, na), mb = mark(b, j, nb);
        if (ma && mb) {
            any = true;
            i += ma;
            j += mb;
        } else if (low(a[i]) == low(b[j])) {
            i++;
            j++;
        } else {
            return false;
        }
    }
    return any && i == na && j == nb;
}

static bool is(const char *s, const char *ext)
{
    const size_t n = strlen(s);
    if (n < 4) return false;
    for (int i = 0; i < 4; i++) if (low(s[n - 4 + (size_t)i]) != ext[i]) return false;
    return true;
}

// by name, numbers and all ("Disk 1" to "Disk 9" are what there is)
static bool before(const char *a, const char *b)
{
    while (*a && low(*a) == low(*b)) a++, b++;
    return low(*a) < low(*b);
}

static bool load(int i)
{
    if (d[i].here) return true;
    if (fs_open(fs, &d[i].file) != FS_OK || !rd(&d[i].file, 0, room + (uint32_t)i * IMAGE, d[i].size)) return false;
    return d[i].here = true;
}

const char *disks_open(fs_t *f, const char *path, const fs_file_t *file, uint8_t *mem, disks_read_fn read)
{
    fs = f;
    room = mem;
    rd = read;
    d = (disk_t *)(void *)(room + TABLE_AT);
    memset(d, 0, (DISKS_MAX + 1) * sizeof *d);
    count = first = in = 0;
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    if (is(name, ".zip")) {
        uint8_t *z = room + ZIP_AT;
        const uint32_t n = (uint32_t)file->size;
        if (file->size > ZIP_MAX) return "THE ZIP IS TOO BIG";
        if (fs_open(fs, file) != FS_OK || !rd(file, 0, z, n)) return "THE FILE WON'T READ";
        swzip_entry_t e;
        for (int i = 0; count < DISKS_MAX && swzip_entry(z, n, i, &e); i++) {
            if (!e.data || !drive_size_ok(e.usize)) continue;
            if (!swzip_read(&e, room + count * IMAGE)) return "THE ZIP IS DAMAGED";
            d[count].here = true;
            d[count++].size = e.usize;
        }
        return count ? NULL : "NO .D64 DISK IN THIS ZIP";
    }
    if (file->size > IMAGE || !drive_size_ok((uint32_t)file->size)) return "NOT A .D64 DISK";
    d[0].file = *file;
    d[0].size = (uint32_t)file->size;
    snprintf(d[0].name, sizeof d[0].name, "%s", name);
    count = 1;
    // the game's others, in the same folder, in the names' order
    if (!disks_same_game(name, name)) return NULL;
    char *const dir = (char *)room + ZIP_AT;    // (the stack is 2 KB)
    snprintf(dir, 256, "%.*s", slash && slash != path ? (int)(slash - path) : 1, slash ? path : "/");
    fs_file_t e;
    if (fs_dir_open_path(fs, &fs->dir, dir) != FS_OK) return NULL;
    while (fs_dir_next(fs, &fs->dir, &e) == 1) {
        const char *l = fs->dir.lname;
        if (e.is_dir || *l == '.' || !is(l, ".d64") || e.size > IMAGE || !drive_size_ok((uint32_t)e.size)) continue;
        if (e.first_clus == file->first_clus || !disks_same_game(name, l)) continue;
        int at = count;
        while (at && before(l, d[at - 1].name)) at--;
        if (at >= DISKS_MAX) continue;
        memmove(d + at + 1, d + at, (size_t)(count - at) * sizeof *d);
        memset(d + at, 0, sizeof *d);
        d[at].file = e;
        d[at].size = (uint32_t)e.size;
        snprintf(d[at].name, sizeof d[at].name, "%s", l);
        if (at <= first) first++;
        if (count < DISKS_MAX) count++;
        else if (first == DISKS_MAX) {          // (not the opened one)
            first--;
            d[first] = d[DISKS_MAX];
        }
    }
    in = first;
    return NULL;
}

int disks_count(void) { return count; }
int disks_first(void) { return first; }
int disks_in(void) { return in; }

void disks_name(int i, char out[30])
{
    const char *s = d[i].name;
    if (!*s) {                          // from a zip
        snprintf(out, 30, "DISK %d", i + 1);
        return;
    }
    const int n = stem(s);
    if (n <= 29) snprintf(out, 30, "%.*s", n, s);
    else snprintf(out, 30, "%.10s..%.17s", s, s + n - 17);      // (which disk it is comes at the end)
}

bool disks_put(int i)
{
    if (i < 0 || i >= count || !load(i)) return false;
    in = (uint8_t)i;
    drive_insert(room + (uint32_t)i * IMAGE, d[i].size);
    return true;
}
