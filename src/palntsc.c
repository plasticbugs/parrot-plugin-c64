// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// palntsc.c -- PAL or NTSC for each game (palntsc.h)
//
// /C64/PALNTSC.SAV is 8 pairs of sectors. A game's pair is picked by its
// path, and each sector of a pair is a whole table of up to 62 games, the
// newest first, with a count and a sum. A save writes the new table over
// the pair's older sector, one sector and nothing else. So a write cut
// short spoils only that one, and the other still has every choice but the
// new one. A full table loses its oldest game. The file never grows, and no
// other file is written.
#include <string.h>
#include "palntsc.h"

// ---- the name -----------------------------------------------------------------------------
static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static bool alnum(char c) { c = up(c); return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

// is s[0..n-1] one of the words (in any case)?
static bool one_of(const char *s, size_t n, const char *const *words)
{
    for (; *words; words++) {
        size_t i = 0;
        while (i < n && (*words)[i] && up(s[i]) == (*words)[i]) i++;
        if (i == n && !(*words)[i]) return true;
    }
    return false;
}

static bool has_word(const char *s, size_t n, const char *const *words)
{
    for (size_t i = 0; i < n;) {
        size_t e = i;
        while (e < n && alnum(s[e])) e++;
        if (e > i && one_of(s + i, e - i, words)) return true;
        i = e + 1;
    }
    return false;
}

palntsc_t palntsc_by_name(const char *path)
{
    static const char *const pal[] = {"PAL", "FIX", "FIXED", "NTSCFIX", "NTSCFIXED", NULL};
    static const char *const europe[] = {"EUROPE", "EUR", "EU", "E", "UK", NULL};
    static const char *const ntsc[] = {"NTSC", NULL};
    static const char *const usa[] = {"USA", "US", "U", NULL};
    const char *slash = strrchr(path, '/');
    const char *s = slash ? slash + 1 : path;
    const char *dot = strrchr(s, '.');
    const size_t n = dot ? (size_t)(dot - s) : strlen(s);
    if (has_word(s, n, pal)) return PALNTSC_PAL;
    bool usa_tag = false;
    for (size_t i = 0; i < n; i++) {            // each tag
        if (s[i] != '(' && s[i] != '[') continue;
        const char end = s[i] == '(' ? ')' : ']';
        size_t e = i + 1;
        while (e < n && s[e] != end) e++;
        if (e == n) break;
        if (has_word(s + i + 1, e - i - 1, europe)) return PALNTSC_PAL;
        if (one_of(s + i + 1, e - i - 1, usa)) usa_tag = true;
        i = e;
    }
    return usa_tag || has_word(s, n, ntsc) ? PALNTSC_NTSC : PALNTSC_NONE;
}

// ---- the file -----------------------------------------------------------------------------
#define FOLDER  "/C64"
#define NAME    "PALNTSC.SAV"
#define PAIRS   8
#define SECTORS (2 * PAIRS)
#define GAMES   62
typedef struct {
    char magic[8];                      // MAGIC
    uint32_t count;                     // goes up by one each time the pair is written
    uint32_t sum;                       // table_sum()
    uint64_t game[GAMES];               // game_key(), its bit 0: NTSC, or tones; the newest first, 0 for none
} table_t;
_Static_assert(sizeof(table_t) == 512, "a table is a sector");
#define MAGIC "C64PNTS1"

static table_t tab[2] __attribute__((aligned(4)));

// 64-bit FNV-1a
static uint64_t fnv(const void *p, size_t n, uint64_t h)
{
    const uint8_t *b = p;
    while (n--) h = (h ^ *b++) * 0x100000001B3u;
    return h;
}
#define FNV_START 0xCBF29CE484222325u

// a game: its path in capitals and its size, never 0, bit 0 clear. what:
// STD for PAL or NTSC, REST for that of all the games that don't say, SOUND for samples or tones (a game of its own in the
// table, so a file made before there was that choice is still good)
enum { STD, SOUND, REST };
static uint64_t game_key(const char *path, uint32_t size, int what)
{
    uint64_t h = fnv(&size, sizeof size, FNV_START);
    if (what == SOUND) h = fnv("sound", 5, h);
    if (what == REST) h = fnv("the rest", 8, h);
    for (; *path; path++) {
        const char c = up(*path);
        h = fnv(&c, 1, h);
    }
    return (h & ~(uint64_t)1) | 2;
}
static unsigned pair_of(uint64_t key) { return (unsigned)(key >> 61); }

static uint32_t table_sum(const table_t *t, unsigned pair)      // of all but the sum
{
    uint64_t h = fnv(&pair, sizeof pair, FNV_START);
    h = fnv(t->magic, sizeof t->magic, h);
    h = fnv(&t->count, sizeof t->count, h);
    h = fnv(t->game, sizeof t->game, h);
    return (uint32_t)(h ^ h >> 32);
}

static bool table_ok(const table_t *t, unsigned pair)
{
    return !memcmp(t->magic, MAGIC, 8) && t->sum == table_sum(t, pair);
}

// a pair into tab: false if the card didn't read. *now is the newer good
// one's index, -1 if neither is good
static bool pair_read(fs_t *fs, unsigned pair, int *now)
{
    bool ok[2];
    for (unsigned i = 0; i < 2; i++) {
        const uint32_t lba = fs_lba(fs, 2 * pair + i);
        if (!lba || !fs->read(lba, (uint8_t *)&tab[i])) return false;
        ok[i] = table_ok(&tab[i], pair);
    }
    if (ok[0] && ok[1]) *now = (int32_t)(tab[1].count - tab[0].count) > 0;
    else *now = ok[0] ? 0 : ok[1] ? 1 : -1;
    return true;
}

static palntsc_t load(fs_t *fs, const char *path, uint32_t size, int what)
{
    fs_file_t f;
    int now;
    if (fs_find(fs, FOLDER "/" NAME, &f) != FS_OK || f.is_dir || f.size != SECTORS * 512 || fs_open(fs, &f) != FS_OK)
        return PALNTSC_NONE;
    const uint64_t key = game_key(path, size, what);
    if (!pair_read(fs, pair_of(key), &now) || now < 0) return PALNTSC_NONE;
    for (int i = 0; i < GAMES; i++)
        if ((tab[now].game[i] & ~(uint64_t)1) == key) return tab[now].game[i] & 1 ? PALNTSC_NTSC : PALNTSC_PAL;
    return PALNTSC_NONE;
}

static int utf16(const char *s, uint16_t *out)
{
    int n = 0;
    for (; s[n]; n++) out[n] = (uint8_t)s[n];
    return n;
}

// the file found, or made (with its folder) and emptied, and opened
static bool file_open(fs_t *fs)
{
    uint16_t name[16];
    fs_file_t dir, f;
    bool made;
    if (fs_mkdir(fs, "/", name, utf16(&FOLDER[1], name), &dir, &made) != FS_OK || (dir.attr & FS_A_RDONLY)) return false;
    if (fs_create(fs, FOLDER, name, utf16(NAME, name), SECTORS * 512, &f, &made) != FS_OK) return false;
    if (f.is_dir || f.size != SECTORS * 512 || (f.attr & FS_A_RDONLY) || fs_open(fs, &f) != FS_OK) return false;
    if (made) {                         // (it has what the card had there)
        memset(&tab[0], 0, sizeof tab[0]);
        for (unsigned i = 0; i < SECTORS; i++)
            if (fs_write_sec(fs, i, (const uint8_t *)&tab[0]) != FS_OK) return false;
    }
    return true;
}

static bool save(fs_t *fs, const char *path, uint32_t size, int what, bool ntsc)
{
    const uint64_t key = game_key(path, size, what);
    const unsigned pair = pair_of(key);
    int now;
    if (!file_open(fs) || !pair_read(fs, pair, &now)) return false;
    const int to = now == 0;            // the older of the two (the first, with neither good)
    table_t *t = &tab[to];
    if (now < 0) memset(t, 0, sizeof *t);
    else memcpy(t, &tab[now], sizeof *t);
    if (t->game[0] == (key | ntsc)) return true;        // as it is
    int i = 0;
    while (i < GAMES - 1 && (t->game[i] & ~(uint64_t)1) != key) i++;    // its old place, or the oldest's
    const uint64_t rest = game_key("", 0, REST);        // (never the one dropped)
    if (i == GAMES - 1 && key != rest && (t->game[i] & ~(uint64_t)1) == rest) i--;
    memmove(&t->game[1], &t->game[0], (size_t)i * sizeof t->game[0]);
    t->game[0] = key | ntsc;
    memcpy(t->magic, MAGIC, 8);
    t->count++;
    t->sum = table_sum(t, pair);
    return fs_write_sec(fs, 2 * pair + (unsigned)to, (const uint8_t *)t) == FS_OK;
}

palntsc_t palntsc_load(fs_t *fs, const char *path, uint32_t size) { return load(fs, path, size, STD); }
palntsc_t palntsc_rest_load(fs_t *fs) { return load(fs, "", 0, REST); }
bool tones_load(fs_t *fs, const char *path, uint32_t size) { return load(fs, path, size, SOUND) == 1; }

static bool save_with(fs_t *fs, fs_write_fn wr, const char *path, uint32_t size, int what, bool bit)
{
    fs_set_writer(fs, wr);
    const bool ok = save(fs, path, size, what, bit);
    fs_set_writer(fs, NULL);
    return ok;
}

bool palntsc_save(fs_t *fs, fs_write_fn wr, const char *path, uint32_t size, bool ntsc)
{
    return save_with(fs, wr, path, size, STD, ntsc);
}

bool palntsc_rest_save(fs_t *fs, fs_write_fn wr, bool ntsc)
{
    return save_with(fs, wr, "", 0, REST, ntsc);
}

bool tones_save(fs_t *fs, fs_write_fn wr, const char *path, uint32_t size, bool tones)
{
    return save_with(fs, wr, path, size, SOUND, tones);
}
