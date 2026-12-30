// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// roms.c -- finds the C64's three ROMs on the card, whatever their files are
// called: by the usual names, then by size and contents.
//
// What tells them from other computers' ROMs of the same sizes:
//   KERNAL     its last six bytes are the C64's NMI, reset and IRQ entries
//              ($FE43, $FCE2, $FF48: JiffyDOS and the other countries' too, a
//              VIC-20's or a C128's are others), and $FF81 is a JMP
//   BASIC      starts with its two entries, $E394 and $E37B, and "CBMBASIC"
//   character  the C64's own fat letter A after an @, a blank space, and the
//   set        same letters in reverse 1K further on. (A VIC-20's A is thin.)
#include <stdio.h>
#include <string.h>
#include "roms.h"
#include "../sdk/firmware/revc/sdk/swzip.h"

const char *const rom_names[ROM_KINDS] = {"C64_Kernal.bin", "C64_Basic.bin", "C64_Chargen.bin"};
const uint32_t rom_sizes[ROM_KINDS] = {8192, 8192, 4096};
#define BOTH 16384u                     // BASIC, then the KERNAL
#define BEST 4

static uint32_t crc_of(const uint8_t *p, uint32_t n)
{
    uint32_t c = ~0u;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

// ---- by the contents: the part that says it, a sector's worth -----------------------------
static bool kernal_end(const uint8_t *s)        // $FE00-$FFFF
{
    static const uint8_t v[6] = {0x43, 0xfe, 0xe2, 0xfc, 0x48, 0xff};
    return !memcmp(s + 0x1fa, v, 6) && s[0x181] == 0x4c;
}

static bool basic_start(const uint8_t *s) { return !memcmp(s, "\x94\xe3\x7b\xe3" "CBMBASIC", 12); }

static bool char_start(const uint8_t *s)
{
    static const uint8_t a[8] = {0x18, 0x3c, 0x66, 0x7e, 0x66, 0x66, 0x66, 0};
    static const uint8_t jp[8] = {0, 0x18, 0x24, 0x42, 0x7e, 0x42, 0x42, 0x42};         // Japan's
    static const uint8_t none[8];
    return (!memcmp(s + 8, a, 8) || !memcmp(s + 8, jp, 8)) && !memcmp(s + 0x100, none, 8);
}

int rom_rank(int k, const uint8_t *rom)
{
    static const struct { uint32_t crc; uint8_t k, rank; } known[] = {
        {0xdbe3e7c7, ROM_KERNAL, BEST},         // 901227-03
        {0xa5c687b3, ROM_KERNAL, 3},            // 901227-02
        {0xdce782fa, ROM_KERNAL, 2},            // 901227-01
        {0xf833d117, ROM_BASIC, BEST},          // 901226-01
        {0xec4272ee, ROM_CHAR, BEST},           // 901225-01
    };
    if (k == ROM_KERNAL ? !kernal_end(rom + 0x1e00) : k == ROM_BASIC ? !basic_start(rom) : !char_start(rom)) return 0;
    if (k == ROM_CHAR) {
        int turned = 0;
        for (int i = 0; i < 0x200; i++) turned += (rom[0x400 + i] ^ rom[i]) == 0xff;
        if (turned < 400) return 0;
    }
    const uint32_t crc = crc_of(rom, rom_sizes[k]);
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) if (known[i].k == k && known[i].crc == crc) return known[i].rank;
    return 1;
}

// ---- the search -----------------------------------------------------------------------------
static struct {
    fs_t *fs;
    uint8_t *const *buf;
    uint8_t *work;
    uint32_t work_size;
    void (*service)(void);
    rom_t *out;
    int rank[ROM_KINDS];                // of what is in buf[k]: 0 nothing
    uint8_t sec[512];
} f;

static bool got(int k) { return f.rank[k] != 0; }
static bool all(int rank) { return f.rank[0] >= rank && f.rank[1] >= rank && f.rank[2] >= rank; }

// the open file's sector n
static bool sector(uint32_t n)
{
    const uint32_t lba = fs_lba(f.fs, n);
    f.service();
    return lba && f.fs->read(lba, f.sec);
}

static bool bytes(uint32_t from, uint8_t *to, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 512) {
        if (!sector((from + i) / 512)) return false;
        memcpy(to + i, f.sec, n - i < 512 ? n - i : 512);
    }
    return true;
}

static void set_path(rom_t *r, const char *dir, const char *name)
{
    snprintf(r->path, sizeof r->path, "%s%s%s", dir, *dir && dir[strlen(dir) - 1] == '/' ? "" : "/", name);
}

// ROM k is at `from` in the open file e, as far as one sector says. Into its
// buffer if that's better than what is there.
static bool take(int k, const fs_file_t *e, uint32_t from, const char *dir, const char *name)
{
    if (f.rank[k] >= BEST) return true;
    if (got(k)) {                       // is this one the usual one? Look before it goes over the other
        if (f.work_size < rom_sizes[k]) return true;
        if (!bytes(from, f.work, rom_sizes[k])) return false;
        const int r = rom_rank(k, f.work);
        if (r <= f.rank[k]) return true;
        memcpy(f.buf[k], f.work, rom_sizes[k]);
        f.rank[k] = r;
    } else {
        if (!bytes(from, f.buf[k], rom_sizes[k])) {
            f.out[k].state = ROM_UNREAD;
            set_path(&f.out[k], dir, name);
            return false;
        }
        f.rank[k] = rom_rank(k, f.buf[k]);
        if (!f.rank[k]) return false;
    }
    f.out[k].state = ROM_FOUND;
    f.out[k].size = (uint32_t)e->size;
    set_path(&f.out[k], dir, name);
    return true;
}

// whatever ROMs a file of one of the sizes holds: true if there is one
static bool look(const fs_file_t *e, const char *dir, const char *name)
{
    if (e->is_dir || (e->size != 4096 && e->size != 8192 && e->size != BOTH)) return false;
    if (fs_open(f.fs, e) != FS_OK || !sector(0)) return false;
    if (e->size == 4096) return char_start(f.sec) && take(ROM_CHAR, e, 0, dir, name);
    if (basic_start(f.sec)) {
        const bool ok = take(ROM_BASIC, e, 0, dir, name);
        if (e->size != BOTH || !sector(31) || !kernal_end(f.sec)) return ok;
        return take(ROM_KERNAL, e, 8192, dir, name) || ok;
    }
    return e->size == 8192 && sector(15) && kernal_end(f.sec) && take(ROM_KERNAL, e, 0, dir, name);
}

static bool same(const char *a, const char *b)
{
    for (;; a++, b++) {
        const char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return false;
        if (!x) return true;
    }
}

// c64.zip, a MAME set or one's own: its files by their sizes and contents
static void zip(const fs_file_t *e, const char *dir, const char *name)
{
    if (e->is_dir || e->size > f.work_size || f.work_size - e->size < 8192 || fs_open(f.fs, e) != FS_OK) return;
    uint8_t *rom = f.work;
    uint8_t *z = f.work + 8192;
    if (!bytes(0, z, (uint32_t)e->size)) return;
    swzip_entry_t m;
    for (int i = 0; swzip_entry(z, (uint32_t)e->size, i, &m) && !all(BEST); i++) {
        if (!m.data || (m.usize != 8192 && m.usize != 4096) || !swzip_read(&m, rom)) continue;
        f.service();
        for (int k = 0; k < ROM_KINDS; k++) {
            if (m.usize != rom_sizes[k]) continue;
            const int r = rom_rank(k, rom);
            if (r <= f.rank[k]) continue;
            memcpy(f.buf[k], rom, rom_sizes[k]);
            f.rank[k] = r;
            f.out[k].state = ROM_FOUND;
            f.out[k].size = m.usize;
            set_path(&f.out[k], dir, name);
        }
    }
}

// Every file in the folder: the plain ones first, c64.zip if that isn't
// enough. (fs->dir goes on over fs_open and reads of files.)
static void folder(const char *dir)
{
    fs_file_t e, z = {.size = 0};
    if (fs_dir_open_path(f.fs, &f.fs->dir, dir) != FS_OK) return;
    while (!all(BEST) && fs_dir_next(f.fs, &f.fs->dir, &e) == 1) {
        f.service();
        if (e.name[0] == '.') continue;                 // (a Mac's ._ files)
        if (same(e.name, "c64.zip")) z = e;
        else look(&e, dir, e.name);
    }
    if (z.size && !all(1)) zip(&z, dir, "c64.zip");
}

// the file at path for ROM k: used, or what is wrong with it is kept (the
// first such file counts)
static void named(int k, const char *path)
{
    if (got(k)) return;
    fs_file_t e;
    if (fs_find(f.fs, path, &e) != FS_OK || e.is_dir) return;
    static char dir[128];
    const char *slash = strrchr(path, '/');
    const int n = slash ? (int)(slash - path) : 0;
    snprintf(dir, sizeof dir, "%.*s", n, path);
    look(&e, dir, slash ? slash + 1 : path);
    if (got(k)) f.rank[k] = BEST;       // it's the one the person means, JiffyDOS or not
    if (got(k) || f.out[k].state != ROM_MISSING) return;
    f.out[k].state = e.size == rom_sizes[k] ? ROM_WRONG : ROM_SIZE;
    f.out[k].size = e.size > 0xffffffffu ? 0xffffffffu : (uint32_t)e.size;
    snprintf(f.out[k].path, sizeof f.out[k].path, "%s", path);
}

// /PLUGINS/NEEDS.TXT, where the menu keeps what the person picked: lines of
// "<the usual path><tab><the picked one>". This plugin had NEEDS until 0.1.5.
static void picked(void)
{
    fs_file_t e;
    if (fs_find(f.fs, "/PLUGINS/NEEDS.TXT", &e) != FS_OK && fs_find(f.fs, "/PLUGINS/NEEDS.NEW", &e) != FS_OK) return;
    // (in the work memory: the stack is 2 KB. `work` isn't used otherwise until
    // there is a second file for a ROM)
    struct text { char path[ROM_KINDS][128], line[256]; } *t = (struct text *)(void *)f.work;
    if (f.work_size < sizeof *t) return;
    memset(t, 0, sizeof *t);
    char *const line = t->line;
    if (e.is_dir || e.size > 8192 || fs_open(f.fs, &e) != FS_OK) return;
    unsigned n = 0;
    for (uint32_t i = 0; i <= e.size; i++) {
        if (i < e.size && i % 512 == 0 && !sector(i / 512)) return;
        const char c = i < e.size ? (char)f.sec[i % 512] : '\n';
        if (c != '\n' && c != '\r') {
            if (n < sizeof t->line - 1) line[n++] = c;
            continue;
        }
        line[n] = 0;
        n = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab++ = 0;
        while (*tab == ' ' || *tab == '\t') tab++;
        for (int k = 0; k < ROM_KINDS; k++) {
            char usual[32];
            snprintf(usual, sizeof usual, "/BIOS/%s", rom_names[k]);
            if (same(line, usual)) snprintf(t->path[k], sizeof t->path[k], "%.127s", tab);
        }
    }
    for (int k = 0; k < ROM_KINDS; k++) if (t->path[k][0]) named(k, t->path[k]);
}

bool roms_find(fs_t *fs, uint8_t *const buf[ROM_KINDS], uint8_t *work, uint32_t work_size, void (*service)(void), rom_t out[ROM_KINDS])
{
    static char path[128];
    memset(out, 0, sizeof *out * ROM_KINDS);
    f.fs = fs;
    f.buf = buf;
    f.work = work;
    f.work_size = work_size;
    f.service = service;
    f.out = out;
    memset(f.rank, 0, sizeof f.rank);

    for (int k = 0; k < ROM_KINDS; k++) {
        snprintf(path, sizeof path, "/BIOS/%s", rom_names[k]);
        named(k, path);
    }
    named(ROM_KERNAL, "/BIOS/C64_Kernel.bin");
    if (!all(1)) picked();
    if (all(1)) return true;

    // /BIOS, its C64 folder, its other folders. (The list of folders is made
    // as it goes: a folder's place in /BIOS is counted, and found again.)
    folder("/BIOS");
    if (!all(1)) folder("/BIOS/C64");
    for (int n = 0; !all(1); n++) {
        fs_file_t e;
        int r, i = 0;
        if (fs_dir_open_path(fs, &fs->dir, "/BIOS") != FS_OK) break;
        while ((r = fs_dir_next(fs, &fs->dir, &e)) == 1) {
            if (!e.is_dir || e.name[0] == '.' || e.attr & FS_A_SYSTEM || same(e.name, "C64")) continue;
            if (i++ == n) break;
        }
        service();
        if (r != 1) break;
        snprintf(path, sizeof path, "/BIOS/%s", e.name);
        folder(path);
    }
    for (int k = 0; k < ROM_KINDS; k++) {
        char base[16];
        snprintf(base, sizeof base, "%.*s", (int)(strlen(rom_names[k]) - 4), rom_names[k]);
        for (int i = 0; i < 3 && !got(k); i++) {
            if (i == 0) snprintf(path, sizeof path, "/C64/%s", rom_names[k]);
            else if (i == 1) snprintf(path, sizeof path, "/%s/%s", base, rom_names[k]);
            else snprintf(path, sizeof path, "/%s", rom_names[k]);
            named(k, path);
        }
    }
    return all(1);
}
