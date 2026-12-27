// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// test/palntsc.c -- src/palntsc.c on a card image in this computer's
// memory: the file name rules, the saved choices, and the power cut before
// and halfway through each write the card gets (the sector's second half
// stays as it was). A save that writes one sector of the file and nothing
// of the card's own is cut with garbage in that half too.
//   palntsc CARD.img OUT.img   (OUT: the card at the end, for fsck)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/palntsc.h"

static int fails;
#define CHECK(ok, ...) do { if (!(ok)) { printf("  FAIL: " __VA_ARGS__); puts(""); fails++; } } while (0)

// ---- the card -------------------------------------------------------------------------------
static uint8_t *img;
static size_t img_n;
static unsigned writes, cut;            // cut: the write the power goes at (0: never)
static bool dead;
static enum { BEFORE, HALF, GARBAGE } torn;
typedef struct { uint32_t lba; uint8_t was[512]; } undo_t;
static undo_t undo[4096];
static unsigned undone;

static bool rd(uint32_t lba, uint8_t *b)
{
    if ((size_t)lba * 512 + 512 > img_n) return false;
    memcpy(b, img + (size_t)lba * 512, 512);
    return true;
}
static bool wr(uint32_t lba, const uint8_t *b)
{
    if (dead || (size_t)lba * 512 + 512 > img_n) return false;
    const bool now = ++writes == cut;
    dead = now;
    if (now && torn == BEFORE) return false;
    if (undone == 4096) { puts("too many writes"); exit(1); }
    undo[undone].lba = lba;
    memcpy(undo[undone++].was, img + (size_t)lba * 512, 512);
    memcpy(img + (size_t)lba * 512, b, now ? 256 : 512);
    if (now && torn == GARBAGE) memset(img + (size_t)lba * 512 + 256, 0xA5, 256);
    return !now;
}
static bool wr_no(uint32_t lba, const uint8_t *b) { (void)lba; (void)b; return false; }
static void put_back(void) { while (undone) { undone--; memcpy(img + (size_t)undo[undone].lba * 512, undo[undone].was, 512); } }
static void card_new(unsigned at, int how) { writes = 0; cut = at; torn = how; dead = false; }

static fs_t fs;
static void mount(void)
{
    if (fs_mount(&fs, rd) != FS_OK) { puts("the card doesn't mount"); exit(1); }
}
static uint32_t file_sum(const char *path)      // 0: not there
{
    fs_file_t f;
    uint8_t b[512];
    uint32_t h = 1;
    if (fs_find(&fs, path, &f) != FS_OK || fs_open(&fs, &f) != FS_OK) return 0;
    for (uint32_t i = 0; i < (f.size + 511) / 512; i++) {
        const uint32_t lba = fs_lba(&fs, i);
        if (!lba || !rd(lba, b)) return 0;
        for (int k = 0; k < 512; k++) h = h * 31 + b[k];
    }
    return h;
}
#define FILES 3
static const char *const file[FILES] = {"/A first file.txt", "/NOTES/Long story.txt", "/NOTES/filler.bin"};
static uint32_t sums[FILES];
static void files_same(const char *when)
{
    for (int i = 0; i < FILES; i++) CHECK(file_sum(file[i]) == sums[i], "%s changed (%s)", file[i], when);
}

// a save, with the power cut at each write it makes; then the save whole
static unsigned cuts;
static void every_cut(const char *what, const char *path, uint32_t size, bool ntsc, bool makes)
{
    const palntsc_t was = palntsc_load(&fs, path, size), other = palntsc_load(&fs, "/C64/Other.crt", 7);
    const bool same = !strcmp(path, "/C64/Other.crt");
    undone = 0;
    for (int how = BEFORE; how <= (makes ? HALF : GARBAGE); how++)
        for (unsigned at = 1;; at++) {
            card_new(at, how);
            mount();
            const bool ok = palntsc_save(&fs, wr, path, size, ntsc);
            if (!dead) {                        // all its writes fitted before the cut
                CHECK(ok, "%s: not saved", what);
                put_back();
                break;
            }
            cuts++;
            CHECK(!ok, "%s: write %u was cut and it says saved", what, at);
            card_new(0, BEFORE);
            mount();
            char when[96];
            snprintf(when, sizeof when, "%s, cut %s write %u", what, how == BEFORE ? "before" : how == HALF ? "halfway through" : "with garbage in", at);
            files_same(when);
            const palntsc_t now = palntsc_load(&fs, path, size);
            CHECK(now == was || now == (palntsc_t)ntsc, "%s: the choice reads %d", when, now);
            CHECK(same || palntsc_load(&fs, "/C64/Other.crt", 7) == other, "%s: another game's choice changed", when);
            CHECK(palntsc_save(&fs, wr, path, size, ntsc), "%s: can't save after it", when);
            CHECK(palntsc_load(&fs, path, size) == (palntsc_t)ntsc, "%s: a save after it doesn't read", when);
            files_same(when);
            put_back();
        }
    card_new(0, BEFORE);
    mount();
    CHECK(palntsc_save(&fs, wr_no, path, size, ntsc) == false, "%s: a read-only card says saved", what);
    mount();
    CHECK(palntsc_save(&fs, wr, path, size, ntsc), "%s: not saved", what);
    CHECK(makes || writes == 1, "%s: %u writes", what, writes);
    printf("  %s: %u writes\n", what, writes);
    mount();
    CHECK(palntsc_load(&fs, path, size) == (palntsc_t)ntsc, "%s: doesn't read back", what);
    files_same(what);
}

static int utf16(const char *s, uint16_t *o) { int n = 0; for (; s[n]; n++) o[n] = (uint8_t)s[n]; return n; }

static void names(void)
{
    static const struct { const char *name; bool ntsc; } t[] = {
        {"/C64/Game (USA).crt", true}, {"/C64/Game (U).crt", true}, {"/C64/Game [US].prg", true},
        {"/C64/Game (usa) (J1).crt", true}, {"/C64/Game (NTSC).crt", true}, {"/C64/Game [NTSC] [EasyFlash].crt", true},
        {"/C64/game_ntsc.prg", true}, {"/C64/Game NTSC.crt", true}, {"/C64/World Games (USA).crt", true},
        {"/C64/Game (USA, NTSC).crt", true},
        {"/C64/Game.crt", false}, {"/C64/Game (Europe).crt", false}, {"/C64/Game (PAL).crt", false},
        {"/C64/Agent USA.crt", false}, {"/C64/Skatin' USA.crt", false}, {"/C64/Game (US Gold).crt", false},
        {"/C64/Game (USA, Europe).crt", false}, {"/C64/Game (USA) (Europe).crt", false}, {"/C64/Game (PAL, NTSC).crt", false},
        {"/C64/Game [NTSC fixed].crt", false}, {"/C64/Game (NTSC-fix).crt", false}, {"/C64/Game ntscfix.prg", false},
        {"/C64/Game (J1).crt", false}, {"/C64/Game (Japan).crt", false}, {"/C64/Game (UK) (NTSC).crt", false},
        {"/NTSC/Game.crt", false}, {"/C64/Game (USA", false}, {"/C64/Fantsc.crt", false}, {"/C64/U.crt", false},
        {"/C64/().crt", false}, {"/C64/NTSC", true}, {"", false},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        CHECK((palntsc_by_name(t[i].name) == PALNTSC_NTSC) == t[i].ntsc, "%s isn't %s", t[i].name, t[i].ntsc ? "NTSC" : "PAL");
    static const char *const pal[] = {"/C64/Game (Europe).crt", "/C64/Game (PAL).crt", "/C64/Game [NTSC fixed].crt", "/C64/Game (USA, Europe).crt", "/C64/Game (UK) (NTSC).crt"};
    static const char *const none[] = {"/C64/Game.crt", "/C64/MULE (1983)(Electronic Arts).prg", "/C64/Game (US Gold).crt", "/C64/Agent USA.crt", "/PAL/Game.crt", ""};
    for (size_t i = 0; i < sizeof pal / sizeof *pal; i++) CHECK(palntsc_by_name(pal[i]) == PALNTSC_PAL, "%s doesn't say PAL", pal[i]);
    for (size_t i = 0; i < sizeof none / sizeof *none; i++) CHECK(palntsc_by_name(none[i]) == PALNTSC_NONE, "%s says something", none[i]);
    printf("  %u file names\n", (unsigned)(sizeof t / sizeof *t));
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    img_n = (size_t)ftell(f);
    rewind(f);
    img = malloc(img_n);
    if (!img || fread(img, 1, img_n, f) != img_n) return 2;
    fclose(f);
    names();

    uint16_t nm[32];
    fs_file_t e;
    bool made;
    mount();
    fs_set_writer(&fs, wr);
    CHECK(fs_create(&fs, "/NOTES", nm, utf16("filler.bin", nm), 3000, &e, &made) == FS_OK && made, "no filler");
    for (int i = 0; i < FILES; i++) CHECK((sums[i] = file_sum(file[i])) != 0, "no %s", file[i]);

    fs_file_t d;
    CHECK(palntsc_load(&fs, "/C64/A.crt", 1) == PALNTSC_NONE, "a choice before any");
    CHECK(fs_find(&fs, "/C64", &d) != FS_OK, "there's a /C64 already");
    every_cut("the first save, no /C64", "/C64/Other.crt", 7, true, true);
    mount();                                    // again, with the folder there
    fs_set_writer(&fs, wr);
    CHECK(fs_delete(&fs, "/C64", nm, utf16("PALNTSC.SAV", nm)) == FS_OK, "can't delete it");
    every_cut("the first save, with /C64", "/C64/Other.crt", 7, true, true);
    every_cut("another game", "/C64/A.crt", 1, true, false);
    every_cut("the same game again", "/C64/A.crt", 1, false, false);
    every_cut("BASIC", "", 0, true, false);
    CHECK(palntsc_load(&fs, "/c64/a.CRT", 1) == PALNTSC_PAL, "the case of a name matters");
    CHECK(palntsc_load(&fs, "/C64/A.crt", 2) == PALNTSC_NONE, "the size doesn't");
    card_new(0, BEFORE);
    CHECK(palntsc_save(&fs, wr, "/C64/A.crt", 1, false) && !writes, "the same choice again wrote %u sectors", writes);

    // more games than it holds: the newest are there, the file is its size
    char path[64];
    // tones or samples: a choice of its own, in the same file
    CHECK(!tones_load(&fs, "/C64/Sound.crt", 5), "tones before anything was saved");
    CHECK(tones_save(&fs, wr, "/C64/Sound.crt", 5, true) && tones_load(&fs, "/C64/Sound.crt", 5), "tones not kept");
    CHECK(palntsc_load(&fs, "/C64/Sound.crt", 5) == PALNTSC_NONE, "tones chose PAL or NTSC");
    CHECK(palntsc_save(&fs, wr, "/C64/Sound.crt", 5, false) && tones_load(&fs, "/C64/Sound.crt", 5), "PAL forgot the tones");
    CHECK(tones_save(&fs, wr, "/C64/Sound.crt", 5, false) && !tones_load(&fs, "/C64/Sound.crt", 5), "samples not kept");
    CHECK(palntsc_load(&fs, "/C64/Sound.crt", 5) == PALNTSC_PAL, "the sound's choice changed PAL");
    // the choice for all the games that don't say: its own, and never dropped below
    CHECK(palntsc_rest_load(&fs) == PALNTSC_NONE, "a choice for the rest before any");
    CHECK(palntsc_rest_save(&fs, wr, true) && palntsc_rest_load(&fs) == PALNTSC_NTSC, "NTSC for the rest not kept");
    CHECK(palntsc_load(&fs, "/C64/New.crt", 9) == PALNTSC_NONE && palntsc_load(&fs, "", 0) == PALNTSC_NTSC, "it changed a game's");
    CHECK(palntsc_rest_save(&fs, wr, false) && palntsc_rest_load(&fs) == PALNTSC_PAL, "PAL for the rest not kept");
    CHECK(palntsc_rest_save(&fs, wr, true), "NTSC for the rest not saved again");
    int got = 0;
    for (int i = 0; i < 2000; i++) {
        undone = 0;
        snprintf(path, sizeof path, "/C64/Game %d.crt", i);
        CHECK(palntsc_save(&fs, wr, path, 8192, i % 3 == 0), "%s not saved", path);
    }
    for (int i = 0; i < 2000; i++) {
        snprintf(path, sizeof path, "/C64/Game %d.crt", i);
        const palntsc_t p = palntsc_load(&fs, path, 8192);
        CHECK(p == PALNTSC_NONE ? i < 1700 : p == (palntsc_t)(i % 3 == 0), "%s reads %d", path, p);
        got += p != PALNTSC_NONE;
    }
    CHECK(palntsc_rest_load(&fs) == PALNTSC_NTSC, "2,000 games pushed out the choice for the rest");
    printf("  2000 games saved, the newest %d kept\n", got);
    CHECK(got == 8 * 62 - 1, "%d kept", got);
    CHECK(fs_find(&fs, "/C64/PALNTSC.SAV", &d) == FS_OK && d.size == 8192, "the file's size");
    CHECK(palntsc_save(&fs, wr, "/C64/Other.crt", 7, true), "not saved");
    every_cut("a full table", "/C64/New.crt", 9, true, false);
    files_same("2000 games");

    // a full card: nothing is made, and nothing else changes
    mount();
    fs_set_writer(&fs, wr);
    CHECK(fs_delete(&fs, "/C64", nm, utf16("PALNTSC.SAV", nm)) == FS_OK, "can't delete it");
    int k = 0;
    for (uint32_t size = 32u << 20; size >= 512;) {
        undone = 0;
        snprintf(path, sizeof path, "FULL%d.BIN", k);
        if (k < 5000 && fs_create(&fs, "/NOTES", nm, utf16(path, nm), size, &e, &made) == FS_OK) k++;
        else size /= 2;
    }
    undone = 0;
    CHECK(k && k < 5000, "the card isn't full");
    mount();
    CHECK(!palntsc_save(&fs, wr, "/C64/A.crt", 1, true), "saved on a full card");
    mount();
    CHECK(palntsc_load(&fs, "/C64/A.crt", 1) == PALNTSC_NONE, "a choice on a full card");
    files_same("a full card");
    // room again, but the name is somebody else's file
    fs_set_writer(&fs, wr);
    while (k) {
        undone = 0;
        snprintf(path, sizeof path, "FULL%d.BIN", --k);
        CHECK(fs_delete(&fs, "/NOTES", nm, utf16(path, nm)) == FS_OK, "can't delete %s", path);
    }
    undone = 0;
    CHECK(fs_create(&fs, "/C64", nm, utf16("PALNTSC.SAV", nm), 100, &e, &made) == FS_OK && made, "no stranger");
    const uint32_t s = file_sum("/C64/PALNTSC.SAV");
    CHECK(!palntsc_save(&fs, wr, "/C64/A.crt", 1, true), "saved into a file that isn't ours");
    CHECK(file_sum("/C64/PALNTSC.SAV") == s, "a file that isn't ours changed");
    fs_set_writer(&fs, wr);
    CHECK(fs_delete(&fs, "/C64", nm, utf16("PALNTSC.SAV", nm)) == FS_OK, "can't delete it");
    CHECK(palntsc_save(&fs, wr, "/C64/A.crt", 1, true), "not saved at the end");
    files_same("the end");

    f = fopen(argv[2], "wb");
    if (!f || fwrite(img, 1, img_n, f) != img_n || fclose(f)) return 2;
    printf("  %u power cuts\n", cuts);
    if (!fails) puts("  every check passed");
    return fails != 0;
}
