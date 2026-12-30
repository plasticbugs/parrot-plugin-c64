// SPDX-License-Identifier: GPL-2.0-or-later
// test/drive.c -- src/drive.c against what a real 1541 answered, and the
// disk's parts that need no C64: disk sizes, error bytes, the directory for
// the plugin's page, disk names that belong together.
//
//   drivetest FILES.d64 FILES40.d64 MANY.d64     (test/mkdisk.py's)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "autorun.h"
#include "c64.h"
#include "disks.h"
#include "drive.h"

// (autorun.c's and disks.c's, not used here)
uint8_t c64_ram[C64_RAM_SIZE];
uint16_t cpu_pc(void) { return 0; }

static int bad;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("  FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- the KERNAL's side of the bus --------------------------------------------------------
static void send(int sa, const char *s, int n)          // sa: with $60 or $F0
{
    drive_atn(0x28);
    drive_atn((uint8_t)sa);
    for (int i = 0; i < n; i++) if (!drive_put((uint8_t)s[i], i == n - 1)) break;
    drive_atn(0x3f);
}
static void open_ch(int ch, const char *name, int n) { if (n) send(0xf0 | ch, name, n); }
static void close_ch(int ch)
{
    drive_atn(0x28);
    drive_atn((uint8_t)(0xe0 | ch));
    drive_atn(0x3f);
}
static int read_ch(int ch, uint8_t *to, int max, bool past, int *end)
{
    int n = 0;
    *end = -1;
    drive_atn(0x48);
    drive_atn((uint8_t)(0x60 | ch));
    while (n < max && drive_talking()) {
        bool eoi = false;
        const int b = drive_get(&eoi);
        if (b < 0) break;
        if (eoi && *end < 0) *end = n;
        to[n++] = (uint8_t)b;
        if (eoi && !past) break;
    }
    drive_atn(0x5f);
    return n;
}

static const struct { char op; int ch, n, past, len; const char *text; int nwant; const char *want; int end; } cases[] = {
#include "drive_cases.h"
};

static uint8_t img[3][210000], got[70000];
static uint32_t mem[DRIVE_RAM / 4];
static uint32_t load(const char *name, uint8_t *to)
{
    FILE *f = fopen(name, "rb");
    if (!f) { printf("no %s\n", name); exit(2); }
    const uint32_t n = (uint32_t)fread(to, 1, sizeof img[0], f);
    fclose(f);
    return n;
}
static const char *status(void)
{
    static char s[64];
    int end;
    s[read_ch(15, (uint8_t *)s, 63, false, &end)] = 0;
    s[strcspn(s, "\r")] = 0;
    return s;
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    uint32_t size[3];
    for (int i = 0; i < 3; i++) size[i] = load(argv[i + 1], img[i]);
    static uint8_t before[sizeof img[0]];
    memcpy(before, img[0], sizeof before);
    drive_init((uint8_t *)mem);
    drive_insert(img[0], size[0]);
    int end, reads = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        const int ch = cases[i].ch;
        switch (cases[i].op) {
            case '0': drive_reset(); break;
            case 'O': open_ch(ch, cases[i].text, cases[i].len); break;
            case 'C': close_ch(ch); break;
            case 'W': send(0x60 | ch, cases[i].text, cases[i].len); break;
            case 'L':
                open_ch(0, cases[i].text, cases[i].len);
                read_ch(0, got, sizeof got, false, &end);
                close_ch(0);
                break;
            case 'S':
                open_ch(1, cases[i].text, cases[i].len);
                send(0x61, "\1\10", 2);
                close_ch(1);
                break;
            case 'R': {
                const int n = read_ch(ch, got, cases[i].n, cases[i].past, &end), w = cases[i].nwant;
                if (w < 0) break;
                reads++;
                CHECK(n == w && !memcmp(got, cases[i].want, (size_t)w) && (cases[i].end ? end == cases[i].end : end <= 0),
                      "case %u: %d bytes (end %d) \"%.*s\", the 1541 gave %d (end %d) \"%.*s\"", i, n, end, n < 40 ? n : 40, (char *)got,
                      w, cases[i].end, w < 40 ? w : 40, cases[i].want);
            }
        }
    }
    CHECK(!memcmp(before, img[0], sizeof before), "the disk image was changed");
    printf("  %d answers as the 1541's\n", reads);

    // sizes: 35, 40, 42 tracks, with error bytes and without
    static const uint32_t ok[] = {174848, 175531, 196608, 197376, 205312, 206114}, no[] = {0, 1, 174847, 819200, 256, 65536};
    for (int i = 0; i < 6; i++) CHECK(drive_size_ok(ok[i]) && !drive_size_ok(no[i]), "sizes %d", i);

    // 40 tracks and error bytes: a sector past track 35, and the bad ones
    drive_reset();
    CHECK(size[1] == 197376, "files40 is %u bytes", (unsigned)size[1]);
    drive_insert(img[1], size[1]);
    open_ch(2, "#", 1);
    send(0x6f, "U1:2 0 40 16", 12);
    CHECK(!strcmp(status(), "00, OK,00,00"), "track 40: %s", status());
    send(0x6f, "U1:2 0 41 0", 11);
    CHECK(!strncmp(status(), "66,ILLEGAL TRACK OR SECTOR,41", 29), "track 41");
    int errors = 0;
    for (int t = 1; t <= 40; t++)
        for (int s = 0; s < (t < 18 ? 21 : t < 25 ? 19 : t < 31 ? 18 : 17); s++) {
            char c[24];
            snprintf(c, sizeof c, "U1:2 0 %d %d", t, s);
            send(0x6f, c, (int)strlen(c));
            errors += strncmp(status(), "00", 2) != 0;
        }
    CHECK(errors == 2, "%d sectors with errors, not 2", errors);
    // no disk
    drive_insert(NULL, 0);
    open_ch(0, "GAME", 4);
    const char *st = status();
    CHECK(!strncmp(st, "74,DRIVE NOT READY", 18), "no disk: %s", st);

    // the list for the page, and starting one of them
    drive_reset();
    drive_insert(img[2], size[2]);
    drive_file_t f;
    int n = 0;
    while (drive_dir(n, &f)) n++;
    CHECK(n == 30, "%d entries, not 30", n);
    CHECK(drive_dir(20, &f), "entry 20");
    drive_pick(&f);
    uint32_t length;
    uint8_t head[300];
    const int h = drive_head(&f, head, sizeof head, &length);
    open_ch(0, "*", 1);
    CHECK(read_ch(0, got, 60000, false, &end) == (int)length && !memcmp(got, head, (size_t)h), "\"*\" is the one picked");
    // a loader that says which program "*" is (the DOS's PRGTRK and PRGSEC)
    CHECK(drive_dir(3, &f), "entry 3");
    const char trk[] = {'M', '-', 'W', 0x7e, 0, 1, (char)f.track}, sec[] = {'M', '-', 'W', 0x6f, 2, 1, (char)f.sector};
    send(0x6f, trk, 7);
    send(0x6f, sec, 7);
    const int m = drive_head(&f, head, sizeof head, &length);
    open_ch(0, "*", 1);
    CHECK(read_ch(0, got, 60000, false, &end) == (int)length && !memcmp(got, head, (size_t)m), "\"*\" is the one written there");
    CHECK(!drive_code_runs, "code ran");
    send(0x6f, "M-E\0\5", 5);
    CHECK(drive_code_runs == 1, "M-E counts");

    // how a program starts, by its first bytes
    static const struct { uint8_t b[12]; uint32_t len; autorun_t kind; } kinds[] = {
        {{0x01, 0x08, 0x0b, 0x08, 10, 0, 0x9e, '2', '0', '6', '1', 0}, 5000, RUN_BASIC},
        {{0x01, 0x10, 0x0a, 0x10, 10, 0, 0x99, 0x22, 'H', 0x22, 0, 0}, 5000, RUN_MOVED},
        {{0x00, 0xc0, 0x4c, 0x00, 0xc1}, 5000, RUN_SYS},
        {{0xa7, 0x02, 0x4c, 0xa7, 0x02}, 100, RUN_ITSELF},
        {{0x02, 0x01, 0x78, 0xa9, 0x00}, 254, RUN_ITSELF},
    };
    for (unsigned i = 0; i < sizeof kinds / sizeof *kinds; i++)
        CHECK(autorun_kind(kinds[i].b, 12, kinds[i].len) == kinds[i].kind, "start %u", i);

    // a game's disks, by their names
    static const struct { const char *a, *b; bool same; } names[] = {
        {"Game (Disk 1).d64", "Game (Disk 2).d64", true}, {"Game Disk1.D64", "game disk2.d64", true},
        {"Game (Side A).d64", "Game (Side B).d64", true}, {"Game - Side 1.d64", "Game - Side 2.d64", true},
        {"Game (Disk 1 Side A).d64", "Game (Disk 2 Side B).d64", true}, {"Game Disk 1A.d64", "Game Disk 1B.d64", true},
        {"Game (Disk 1 of 2).d64", "Game (Disk 2 of 2).d64", true}, {"Game_a.d64", "Game_b.d64", true},
        {"Game1.d64", "Game2.d64", true}, {"game-s1.d64", "game-s2.d64", true}, {"Game (Part 1) [PAL].d64", "Game (Part 2) [PAL].d64", true},
        {"Game.d64", "Other.d64", false}, {"Game.d64", "Game.d64", false}, {"Game (Disk 1).d64", "Other (Disk 2).d64", false},
        {"Game 1984.d64", "Game 1985.d64", false}, {"Gama.d64", "Gamb.d64", false}, {"Game (Disk 1).d64", "Game (Disk 1) [a].d64", false},
    };
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        CHECK(disks_same_game(names[i].a, names[i].b) == names[i].same, "%s and %s", names[i].a, names[i].b);
    if (!bad) printf("  sizes, errors, lists, starts and names ok\n");
    return bad != 0;
}
