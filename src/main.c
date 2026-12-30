// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// C64: a Commodore 64 for the ColecoVision, for cartridge games.
//
// Frodo's line-based C64 (vendor/frodo, from frank-c64) runs on core 0, a
// list's time of it (PAL: 16,443 of its cycles, 261 raster lines; NTSC:
// 17,067, 262 and a half) for each TV
// frame. At each of its VBLANKs, if the console has the last picture, what
// changed is made into the console's bitmap (screen.c, a quarter of the
// screen at most each VBLANK); each list carries the sound (sound.c:
// samples, or tones) and as much of the picture as fits. Too slow for a list's time, it runs slower: never ahead, never
// dropping a list.
//
// It needs the C64's three ROMs on the card (roms.c finds them; not NEEDS,
// which goes by exact names in the menu) and opens .crt cartridges (into the
// PSRAM), .prg programs (put in memory once BASIC is up, then RUN, or SYS
// where they load) and .d64 disks (disks.c, in a drive with no processor of
// its own: drive.c, iec.c), whose first program autorun.c starts.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

#include "arcade/arcrun.h"
#include "arcade/arcscreen.h"
#include "autorun.h"
#include "c64.h"
#include "cvdiag.h"
#include "cvframes.h"
#include "cvinput.h"
#include "cvpsram.h"
#include "cvsd.h"
#include "cvusb.h"
#include "disks.h"
#include "drive.h"
#include "font8.h"
#include "gbkernel.h"
#include "handoff.h"
#include "iec.h"
#include "input.h"
#include "machine.h"
#include "palntsc.h"
#include "roms.h"
#include "screen.h"
#include "sound.h"

static arc_screen_t screen;
static arc_heal_t heal;
static arc_late_t late;
static uint8_t list[CVF_LIST_MAX];

static uint8_t basic_rom[BASIC_ROM_SIZE], kernal_rom[KERNAL_ROM_SIZE], char_rom[CHAR_ROM_SIZE];
#define CART_ROOM_SIZE (2u << 20)       // the cartridge's ROM in the PSRAM: up to 2 MB
#define PRG_AT         (2u << 20)       // a .prg, after it
#define DISKS_AT       (3u << 20)       // the disks (DISKS_ROOM, 3 MB)
#define DRIVE_AT       (6u << 20)       // the drive's memory
#define SHOWN_AT       (DRIVE_AT + 0x10000)     // the C64's picture, while a page is up
#define WORK_AT        (7u << 20)       // the look for the ROMs' (1 MB)

static fs_t fs;
static uint8_t sector[512];

// ---- the console, between the card's sectors and while a list waits ----------------------
static void service(void) {
    cvf_task(time_us_32());
    cvusb_task();
    cvkey_t k;
    while (cvusb_key(&k)) c64in_key(&k);
}

static bool behind;                     // the console had the last list before this one was made

static void send(size_t n) {
    behind = cvf_publish(list, n);
    if (!behind) {
        do service();
        while (!cvf_publish(list, n));
    }
    arc_late_published(&late);
    service();
}

// ---- a page of text, for the start and for what went wrong -------------------------------
// (in the C64's picture's room: it's used before the C64 starts, or instead)
#define page (&c64_fb[0][0])
_Static_assert(sizeof c64_fb >= ARC_W * ARC_H, "the page fits in the C64's picture");
static const uint8_t quiet[10] = {0x80, 0x00, 0x9F, 0xA0, 0x00, 0xBF, 0xC0, 0x00, 0xDF, 0xFF};

static void page_text(int col, int row, const char *s, uint8_t colour) {
    for (; *s && col < 32; s++, col++) {
        int c = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
        if (c < 32 || c >= 96) c = '?';
        for (int r = 0; r < 8; r++)
            for (int i = 0; i < 8; i++)
                page[(row * 8 + r) * ARC_W + col * 8 + i] = (font8[c - 32][r] >> (7 - i) & 1) ? colour : ARC_BLACK;
    }
}

static void page_show(void) {
    arc_screen_canvas(&screen, page);
    for (int i = 0; i < 4 || screen.dirty; i++) send(arc_screen_plain_list(&screen, list, quiet, 10));
}

static void __attribute__((noreturn)) stop(const char *l1, const char *l2, const char *l3, const char *note) {
    memset(page, ARC_BLACK, ARC_W * ARC_H);
    page_text(3, 3, "C64", 11);
    page_text(3, 6, l1, 15);
    if (l2) page_text(3, 8, l2, 14);
    if (l3) page_text(3, 9, l3, 14);
    page_text(3, 21, "RESET: BACK TO THE MENU", 14);
    arc_screen_canvas(&screen, page);
    cvf_note(note);
    for (;;) send(arc_screen_plain_list(&screen, list, quiet, 10));
}

// ---- the card --------------------------------------------------------------------------------
// the opened file's bytes off to off + n - 1 into buf
static bool file_read(const fs_file_t *f, uint32_t off, uint8_t *buf, uint32_t n) {
    if (off + n > f->size) return false;
    while (n) {
        const uint32_t sec = off / 512, in = off % 512;
        uint32_t take = 512 - in;
        if (take > n) take = n;
        const uint32_t lba = fs_lba(&fs, sec);
        if (!lba || !cvsd_read(lba, sector)) return false;
        memcpy(buf, sector + in, take);
        buf += take;
        off += take;
        n -= take;
        if ((sec & 15) == 0) service();
    }
    return true;
}

// ---- the game file ---------------------------------------------------------------------------
static fs_file_t game_f;
static bool game_have, game_is_prg, game_is_disk;
static uint32_t prg_len;
static char game_name[40];

static bool crt_read(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) {
    (void)ctx;
    return file_read(&game_f, off, buf, n);
}

static bool ends_with(const char *s, const char *ext) {
    const size_t n = strlen(s), e = strlen(ext);
    if (n < e) return false;
    for (size_t i = 0; i < e; i++) {
        char a = s[n - e + i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (a != ext[i]) return false;
    }
    return true;
}

// ---- a .prg: into memory once BASIC is up --------------------------------------------------
static void prg_start(void) {
    const uint8_t *p = CVPSRAM_CACHED + PRG_AT;
    const uint16_t at = (uint16_t)(p[0] | p[1] << 8);
    uint32_t n = prg_len - 2;
    if (at + n > 0x10000) n = 0x10000 - at;
    memcpy(c64_ram + at, p + 2, n);
    const uint16_t end = (uint16_t)(at + n);
    // the program's end for BASIC, as LOAD leaves it
    c64_ram[0x2d] = c64_ram[0x2f] = c64_ram[0x31] = c64_ram[0xae] = (uint8_t)end;
    c64_ram[0x2e] = c64_ram[0x30] = c64_ram[0x32] = c64_ram[0xaf] = (uint8_t)(end >> 8);
    // then typed: RUN, or SYS to where it loaded
    char cmd[12];
    if (at == 0x0801) snprintf(cmd, sizeof cmd, "RUN\r");
    else snprintf(cmd, sizeof cmd, "SYS%u\r", at);
    const size_t len = strlen(cmd);
    memcpy(c64_ram + 0x277, cmd, len);
    c64_ram[0xc6] = (uint8_t)len;
}

// ---- the C64's ROMs ------------------------------------------------------------------------
// what is wrong with ROM k, on two lines of the page
static void rom_says(int k, const rom_t *r, int row) {
    static const char *const what[ROM_KINDS] = {"KERNAL", "BASIC", "CHARACTER SET"};
    char l[48];
    const char *name = strrchr(r->path, '/');
    name = name ? name + 1 : r->path;
    const unsigned long want = (unsigned long)rom_sizes[k];
    switch (r->state) {
        case ROM_SIZE: case ROM_WRONG: case ROM_UNREAD:
            snprintf(l, sizeof l, "%.29s", name);
            page_text(3, row, l, 15);
            if (r->state == ROM_SIZE) snprintf(l, sizeof l, "%lu BYTES, SHOULD BE %lu", (unsigned long)r->size, want);
            else snprintf(l, sizeof l, r->state == ROM_WRONG ? "IS NOT A C64'S %s" : "WON'T READ: %s", what[k]);
            break;
        default:
            snprintf(l, sizeof l, "%s", rom_names[k]);
            page_text(3, row, l, 15);
            snprintf(l, sizeof l, "NOT FOUND (%s, %lu)", k == ROM_CHAR ? "CHARSET" : what[k], want);
            break;
    }
    page_text(4, row + 1, l, 9);
}

static void load_roms(bool psram) {
    uint8_t *const buf[ROM_KINDS] = {kernal_rom, basic_rom, char_rom};
    static rom_t r[ROM_KINDS];
    // (with no PSRAM the C64's memory is there to look with: it isn't on yet)
    if (roms_find(&fs, buf, psram ? CVPSRAM_CACHED + WORK_AT : c64_ram, psram ? 1u << 20 : C64_RAM_SIZE, service, r)) return;
    memset(page, ARC_BLACK, ARC_W * ARC_H);
    page_text(3, 2, "C64", 11);
    page_text(3, 4, "PUT THE C64'S ROMS IN /BIOS", 14);
    static char note[48];
    int row = 6, first = -1;
    for (int k = 0; k < ROM_KINDS; k++) {
        if (r[k].state == ROM_FOUND) continue;
        if (first < 0) first = k;
        rom_says(k, &r[k], row);
        row += 3;
    }
    page_text(3, 16, "ANY NAMES WILL DO. THE SIZE", 14);
    page_text(3, 17, "AND WHAT IS IN THEM COUNT.", 14);
    page_text(3, 21, "RESET: BACK TO THE MENU", 14);
    arc_screen_canvas(&screen, page);
    if (r[first].state == ROM_MISSING) snprintf(note, sizeof note, "C64: no /BIOS/%s", rom_names[first]);
    else snprintf(note, sizeof note, "C64: not a C64 ROM: %.26s", strrchr(r[first].path, '/') + 1);
    cvf_note(note);
    for (;;) send(arc_screen_plain_list(&screen, list, quiet, 10));
}

// ---- PAL and NTSC --------------------------------------------------------------------------
// The card's reads while a choice is saved: making the file can look
// through a big card's FAT, and the console and RESET want their turn
// meanwhile. (RESET between two sectors is a power cut to the card:
// palntsc.c and fs_create() are safe with one anywhere.)
static bool read_and_serve(uint32_t lba, uint8_t *buf) {
    static uint8_t n;
    if ((++n & 7) == 0) service();
    return cvsd_read(lba, buf);
}

// The page says which it is, and offers the choice for all the games whose
// name doesn't say. start: as such a game starts, with no choice made yet
static void std_page(bool start, const char *l2) {
    memset(page, ARC_BLACK, ARC_W * ARC_H);
    page_text(3, 2, "C64", 11);
    page_text(3, 4, c64_timing.ntsc ? "NTSC, 60 PICTURES A SECOND" : "PAL, 50 PICTURES A SECOND", 15);
    if (l2) page_text(3, 6, l2, 14);
    page_text(3, 9, "GAMES WITH NO PAL OR NTSC", 14);
    page_text(3, 10, "IN THE NAME START AS:", 14);
    page_text(3, 12, "1  PAL    (L ON A PAD)", 15);
    page_text(3, 13, "2  NTSC   (R ON A PAD)", 15);
    if (start) {
        page_text(3, 16, "TO CHANGE ONE GAME, HOLD", 14);
        page_text(3, 17, "BOTH FIRES AND # 2 SECONDS", 14);
    }
    page_text(3, 21, start ? "FIRE: START" : "FIRE: GO ON", 14);
    page_show();
}

// what is pressed on that page: bit 0 PAL, 1 NTSC, 2 go on
static unsigned std_pressed(void) {
    unsigned p = 0;
    for (int n = 0; n < 2; n++) {
        uint8_t joy, fire, lines;
        if (n) cvf_input2(&joy, &fire, &lines);
        else cvf_input(&joy, &fire, &lines);
        const int key = cvin_decode_key(lines);
        gamepad_t pad;
        const uint32_t b = cvusb_pad(n, &pad) ? pad.buttons : 0;
        if (key == 1 || b & GP_L) p |= 1;
        if (key == 2 || b & GP_R) p |= 2;
        if ((fire & 3) != 3 || b & (GP_SOUTH | GP_EAST | GP_PLUS)) p |= 4;
    }
    if ((p & 3) == 3) p &= ~3u;                                     // (L and R are for more than this)
    if (c64in_usb_down(0x1e)) p |= 1;                               // 1
    if (c64in_usb_down(0x1f)) p |= 2;                               // 2
    if (c64in_usb_down(0x28) || c64in_usb_down(0x2c)) p |= 4;       // Return, Space
    return p;
}

// the page is up for us at most: the choice, saved, or NONE for none made
static palntsc_t std_wait(uint32_t us) {
    palntsc_t got = PALNTSC_NONE;
    unsigned was = 7;                           // (what is down as it comes up doesn't count)
    for (const uint32_t t0 = time_us_32(); time_us_32() - t0 < us;) {
        send(arc_screen_plain_list(&screen, list, quiet, 10));
        const unsigned p = std_pressed(), new = p & ~was;
        was = p;
        if (new & 3) {
            got = new & 2 ? PALNTSC_NTSC : PALNTSC_PAL;
            bool saved = false;
            if (cvsd_card_in()) {
                fs.read = read_and_serve;
                saved = palntsc_rest_save(&fs, cvsd_write, got == PALNTSC_NTSC);
                fs.read = cvsd_read;
            }
            memset(page, ARC_BLACK, ARC_W * ARC_H);
            page_text(3, 2, "C64", 11);
            page_text(3, 9, "GAMES WITH NO PAL OR NTSC", 14);
            page_text(3, 10, got == PALNTSC_NTSC ? "IN THE NAME START AS NTSC" : "IN THE NAME START AS PAL", 15);
            if (!saved) page_text(3, 12, "NOT SAVED ON THE CARD", 14);
            page_show();
            for (const uint32_t t1 = time_us_32(); time_us_32() - t1 < 1500000;) send(arc_screen_plain_list(&screen, list, quiet, 10));
            break;
        }
        if (new & 4) break;
    }
    // let go of it first: the C64 has the same keys
    for (const uint32_t t0 = time_us_32(); std_pressed() && time_us_32() - t0 < 1000000;) send(arc_screen_plain_list(&screen, list, quiet, 10));
    return got;
}

// the sound down to silence, for a page or the card's writes
static void hush(void) {
    for (bool silent = false; !silent;) send(sound_still_list(&screen, &heal, list, &silent));
}

// samples or tones for the game, the other than now, and saved. The C64
// waits meanwhile, a moment (longer the first time, when the file is made).
static void sound_switch(const char *path, uint32_t size) {
    hush();
    sound_set_samples(!sound_samples());
    if (cvsd_card_in()) {
        fs.read = read_and_serve;
        tones_save(&fs, cvsd_write, path, size, !sound_samples());
        fs.read = cvsd_read;
    }
}

// ---- the disks ---------------------------------------------------------------------------------
static drive_file_t chosen;             // the program the person chose
static int chosen_disk = -1;            // and its disk (-1: none chosen)

// the C64 is just on: the disk it starts from in the drive, and its program loaded
static bool disk_start(void) {
    if (!game_is_disk) return true;
    iec_watch_start();
    drive_reset();
    return disks_put(chosen_disk >= 0 ? chosen_disk : disks_first()) && autorun_disk(chosen_disk >= 0 ? &chosen : NULL);
}

// the page's keys: bit 0 up, 1 down, 2 left, 3 right, 4 pick, 5 back
static unsigned disk_pressed(void) {
    unsigned p = 0;
    for (int n = 0; n < 2; n++) {
        uint8_t joy, fire, lines;
        if (n) cvf_input2(&joy, &fire, &lines);
        else cvf_input(&joy, &fire, &lines);
        const int key = cvin_decode_key(lines);
        gamepad_t pad;
        const bool ok = cvusb_pad(n, &pad);
        const uint32_t b = ok ? pad.buttons : 0, d = ok ? cvusb_pad_dirs(&pad) : 0;
        if (!(joy & 1) || d & GP_UP) p |= 1;
        if (!(joy & 4) || d & GP_DOWN) p |= 2;
        if (!(joy & 8) || d & GP_LEFT) p |= 4;
        if (!(joy & 2) || d & GP_RIGHT) p |= 8;
        if (!(fire & 1) || b & (GP_SOUTH | GP_PLUS) || key == 11) p |= 16;
        if (!(fire & 2) || b & (GP_EAST | GP_MINUS) || key == 10) p |= 32;
    }
    if (c64in_usb_down(0x52)) p |= 1;
    if (c64in_usb_down(0x51)) p |= 2;
    if (c64in_usb_down(0x50) || c64in_usb_down(0x4b)) p |= 4;       // left, Page Up
    if (c64in_usb_down(0x4f) || c64in_usb_down(0x4e)) p |= 8;
    if (c64in_usb_down(0x28) || c64in_usb_down(0x2c)) p |= 16;      // Return, Space
    if (c64in_usb_down(0x29)) p |= 32;                              // Esc
    return p;
}

// program n of the disk (PRG files only)
static bool program(int n, drive_file_t *f) {
    for (int i = 0; drive_dir(i, f); i++)
        if ((f->type & 7) == 2 && f->track && !n--) return true;
    return false;
}

// a disk's or a file's name, from the C64's letters
static void c64_name(const uint8_t *p, char out[17]) {
    int n = 0;
    for (; n < 16 && p[n] != 0xa0; n++) {
        const uint8_t c = p[n];
        out[n] = (char)(c >= 0xc1 && c <= 0xda ? c - 0x80 : c >= 0x20 && c < 0x60 ? c : '.');
    }
    out[n] = 0;
}

#define DISK_ROWS 12
static void disk_draw(bool stuck, int at, int top, int disks, int programs) {
    char l[40], name[30];
    memset(page, ARC_BLACK, ARC_W * ARC_H);
    page_text(2, 1, stuck ? "THIS NEEDS A REAL DISK DRIVE" : "C64 DISKS", 11);
    if (stuck) {
        page_text(2, 2, "ITS LOADER RUNS INSIDE A 1541", 14);
        page_text(2, 3, "AND WAITS FOR IT.", 14);
    } else {
        c64_name(drive_disk_name(), name);
        snprintf(l, sizeof l, "IN THE DRIVE: %.16s", name);
        page_text(2, 2, l, 14);
    }
    for (int r = 0; r < DISK_ROWS && top + r < disks + programs; r++) {
        const int i = top + r, y = 5 + r;
        const bool here = i == at;
        for (int k = 0; here && k < 7; k++)             // an arrow (the font has none)
            memset(page + (y * 8 + k) * ARC_W + 9, 11, (size_t)(k < 4 ? k + 1 : 7 - k));
        if (i < disks) {
            disks_name(i, name);
            snprintf(l, sizeof l, "%s%.29s", i == disks_in() ? "*" : " ", name);
            page_text(2, y, l, here ? 15 : 7);
        } else {
            drive_file_t f;
            if (!program(i - disks, &f)) break;
            c64_name(f.name, name);
            snprintf(l, sizeof l, "%-16s %5u", name, f.blocks);
            page_text(3, y, l, here ? 15 : 14);
        }
    }
    if (top) page_text(27, 4, "...", 14);
    if (top + DISK_ROWS < disks + programs) page_text(27, 5 + DISK_ROWS, "...", 14);
    page_text(2, 19, disks + programs == 0 ? "NO PROGRAMS ON THIS DISK" : at < disks ? "LEFT FIRE: PUT THIS DISK IN" : "LEFT FIRE: START THIS PROGRAM", 15);
    page_text(2, 21, "RIGHT FIRE: BACK TO THE GAME", 14);
    arc_screen_canvas(&screen, page);
}

// The page of the game's disks and the programs on the one in the drive. The
// C64 waits. True if it is to start again, with the program chosen.
static bool disk_page(bool stuck) {
    uint8_t *const shown = CVPSRAM_CACHED + SHOWN_AT;
    hush();
    memcpy(shown, c64_fb, sizeof c64_fb);
    const int disks = disks_count() > 1 ? disks_count() : 0;
    drive_file_t f;
    int programs = 0, at = disks ? (disks_in() + 1) % disks : 0, top = 0;
    while (program(programs, &f)) programs++;
    bool again = false, draw = true;
    unsigned was = 0x3f;                        // (what is down as it comes up doesn't count)
    uint32_t next = 0;                          // up and down held: when to move again
    for (;;) {
        if (draw) disk_draw(stuck, at, top, disks, programs);
        draw = false;
        send(arc_screen_plain_list(&screen, list, quiet, 10));
        const unsigned p = disk_pressed();
        unsigned new = p & ~was;
        const uint32_t now = time_us_32();
        if (new & 15) next = now + 400000;
        else if (p & 15 && (int32_t)(now - next) >= 0) new |= p & 15, next = now + 100000;
        was = p;
        const int n = disks + programs;
        int to = at + (new & 2 ? 1 : 0) - (new & 1 ? 1 : 0) + (new & 8 ? DISK_ROWS : 0) - (new & 4 ? DISK_ROWS : 0);
        if (to >= n) to = n - 1;
        if (to < 0) to = 0;
        if (to != at) {
            at = to;
            if (at < top) top = at;
            if (at >= top + DISK_ROWS) top = at - DISK_ROWS + 1;
            draw = true;
        }
        if (new & 32) break;
        if (!(new & 16) || !n) continue;
        if (at >= disks) {
            if (!program(at - disks, &chosen)) continue;
            chosen_disk = disks_in();
            again = true;
            break;
        }
        if (disks_put(at)) {
            if (!stuck) break;                  // in: on with the game
            programs = 0;                       // (it can't go on: this disk's programs)
            while (program(programs, &f)) programs++;
            draw = true;
        } else {
            page_text(2, 19, "THIS DISK WON'T READ          ", 9);
            arc_screen_canvas(&screen, page);
        }
    }
    // let go of it first: the C64 has the same keys
    for (const uint32_t t0 = time_us_32(); disk_pressed() && time_us_32() - t0 < 1000000;) send(arc_screen_plain_list(&screen, list, quiet, 10));
    memcpy(c64_fb, shown, sizeof c64_fb);
    for (unsigned i = 0; i < VIC_LINES; i++) c64_cells[i] = C64_ALL_CELLS;
    arc_heal_init(&heal);
    return again;
}

// the other of PAL and NTSC, said on the screen for three seconds and
// saved for the game. The C64 starts again after it.
#define STD_PAGE_US   3000000
#define STD_START_US  5000000
static void std_switch(const char *path, uint32_t size) {
    hush();
    c64_set_ntsc(!c64_timing.ntsc);
    bool saved = false;
    if (cvsd_card_in()) {
        fs.read = read_and_serve;
        saved = palntsc_save(&fs, cvsd_write, path, size, c64_timing.ntsc);
        fs.read = cvsd_read;
    }
    std_page(false, saved ? "KEPT FOR THIS GAME" : "NOT SAVED ON THE CARD");
    std_wait(STD_PAGE_US);
}

// ---- the picture, at each VBLANK ---------------------------------------------------------
static uint32_t pictures;

static bool encoded;                    // this list has made its part of the picture
static void on_vblank(void) {
    // An NTSC C64 has a VBLANK in nearly every list, where PAL's rest one in
    // six, so a game that redraws all the time can need more than a list's
    // time. Behind, the picture waits for the next VBLANK and the C64 keeps
    // its speed (a list is always one ahead, so there is a frame to spare).
    // With samples the console sends a third as much of it a list anyway, on
    // PAL too, and a late list would be heard.
    if (behind && (c64_timing.ntsc || sound_samples())) return;
    // A list with samples is a little longer than an NTSC C64's frame, so now
    // and then two VBLANKs fall in one: the second's part waits for the next.
    if (encoded) return;
    encoded = true;
    // a new picture once the console has the last one; one part made goes on
    if (!screen_busy() && arc_heal_busy(&heal, &screen)) return;
    if (screen_encode(&screen, SCREEN_BUDGET)) pictures++;
}

int main(void) {
    static const cvf_config_t cfg = {gbkernel_bin, GBKERNEL_BIN_LEN, handoff_bin, HANDOFF_BIN_LEN};
    cvf_start(&cfg);
    cvd_start();
    arc_screen_init(&screen);
    arc_heal_init(&heal);
    screen_init();
    c64in_init();
    sound_init();
    cvf_note("C64");
    cvusb_start();

    memset(page, ARC_BLACK, ARC_W * ARC_H);
    page_text(3, 3, "C64", 11);
    page_text(3, 6, "STARTING", 15);
    page_show();

    // the card, and the file the menu opened the plugin with
    const cvl_t *b = cvf_launch();
    if (b && b->path[0]) {
        if (cvsd_open_launched(&fs, b, false, &game_f) != FS_OK) stop("NO CARD", NULL, NULL, "C64: no card");
        game_have = true;
        const char *slash = strrchr(b->path, '/');
        snprintf(game_name, sizeof game_name, "%.39s", slash ? slash + 1 : b->path);
        game_is_prg = ends_with(b->path, ".prg");
        game_is_disk = ends_with(b->path, ".d64") || ends_with(b->path, ".zip");
    } else if (!cvsd_card_in() || !cvsd_init() || fs_mount(&fs, cvsd_read) != FS_OK) {
        stop("NO CARD", NULL, NULL, "C64: no card");
    }

    static char game_path[sizeof b->path];      // ("": BASIC)
    if (game_have) memcpy(game_path, b->path, sizeof game_path);
    const uint32_t game_size = game_have ? (uint32_t)game_f.size : 0;

    const bool psram = cvpsram_init();
    load_roms(psram);
    // KERNAL: no RAM test at the start (Frodo's fast reset), if it's the usual code there
    if (kernal_rom[0x1d84] == 0xd0 && kernal_rom[0x1d85] == 0xe8) {
        kernal_rom[0x1d84] = 0xa0;
        kernal_rom[0x1d85] = 0x00;
    }
    c64_basic = basic_rom;
    c64_kernal = kernal_rom;
    c64_char = char_rom;

    // the game, into the PSRAM
    if (psram) cart_set_room(CVPSRAM_CACHED, CART_ROOM_SIZE);
    if (game_have) {
        if (fs_open(&fs, &game_f) != FS_OK) stop("THE FILE WON'T OPEN", game_name, NULL, "C64: the file won't open");
        if (!psram) stop("NO PSRAM", NULL, NULL, "C64: no PSRAM");
        if (game_is_prg) {
            if (game_f.size < 3 || game_f.size > 0x10002) stop("NOT A C64 PROGRAM", game_name, NULL, "C64: not a .prg");
            if (!file_read(&game_f, 0, CVPSRAM_CACHED + PRG_AT, game_f.size))
                stop("THE FILE WON'T READ", game_name, NULL, "C64: the file won't read");
            prg_len = game_f.size;
        } else if (game_is_disk) {
            const char *err = disks_open(&fs, b->path, &game_f, CVPSRAM_CACHED + DISKS_AT, file_read);
            drive_init(CVPSRAM_CACHED + DRIVE_AT);
            if (!err && !disks_put(disks_first())) err = "THE FILE WON'T READ";
            if (err) {
                static char note[48];
                snprintf(note, sizeof note, "C64: %s", err);
                stop(err, game_name, NULL, note);
            }
            iec_attach(kernal_rom);
        } else {
            const char *err = "";
            if (!cart_load_crt(crt_read, NULL, game_f.size, &err)) {
                static char note[48];
                snprintf(note, sizeof note, "C64: %s", err);
                stop("THIS CARTRIDGE WON'T RUN:", err, game_name, note);
            }
        }
    }

    // PAL or NTSC: as it was last chosen, or by the file's name, or as all the
    // games that don't say (asked here until there is an answer)
    palntsc_t std = palntsc_load(&fs, game_path, game_size);
    if (std == PALNTSC_NONE) std = palntsc_by_name(game_path);
    if (std == PALNTSC_NONE) {
        std = palntsc_rest_load(&fs);
        if (std == PALNTSC_NONE && game_have) {
            std_page(true, NULL);
            std = std_wait(STD_START_US);
        }
    }
    c64_set_ntsc(std == PALNTSC_NTSC);
    sound_set_samples(!tones_load(&fs, game_path, game_size));

    c64_power();
    sound_power();
    bool look = !disk_start();                  // the disks' page: no program to start by itself
    {
        static char note[48];
        snprintf(note, sizeof note, "C64 %.20s %s", game_have ? game_name : "BASIC",
                 game_is_prg ? "prg" : game_is_disk ? "disk" : cart_type_name());
        cvf_note(note);
    }

    // the loop: a list at a time
    uint64_t start = c64_cycles, run_q16 = 0;          // the C64 runs to start + run_q16
    uint32_t t_note = time_us_32(), frames_was = c64_frames, pics_was = 0, pcm_was = 0;
    bool prg_pending = game_have && game_is_prg;
    uint32_t prg_from = c64_frames;             // the C64 started here
    arc_late_start(&late, cvf_frames(), cvf_waiting());
    for (;;) {
        service();

        c64in_frame_t in;
        memset(&in, 0, sizeof in);
        uint8_t lines;
        in.have[0] = in.have[1] = true;
        cvf_input(&in.joy[0], &in.fire[0], &lines);
        in.key[0] = (int8_t)cvin_decode_key(lines);
        cvf_input2(&in.joy[1], &in.fire[1], &lines);
        in.key[1] = (int8_t)cvin_decode_key(lines);
        for (int n = 0; n < 2; n++)
            if ((in.pad_ok[n] = cvusb_pad(n, &in.pad[n]))) in.pad_dirs[n] = cvusb_pad_dirs(&in.pad[n]);
        in.now_us = time_us_32();
        c64in_frame(&in);
        if (c64in_take_view()) screen_toggle_view();
        if (c64in_take_reset()) {
            c64_reset();
            disk_start();
            prg_pending = game_have && game_is_prg;
            prg_from = c64_frames;
        }
        if (c64in_take_std()) {                 // PAL <-> NTSC: the C64 off and on again
            std_switch(game_path, game_size);
            c64_power();
            sound_power();
            disk_start();
            arc_heal_init(&heal);
            start = c64_cycles;
            run_q16 = 0;
            prg_pending = game_have && game_is_prg;
            prg_from = frames_was = c64_frames;
            pics_was = pictures;
            t_note = time_us_32();
            arc_late_start(&late, cvf_frames(), cvf_waiting());
        }

        if (c64in_take_sound()) {               // samples <-> tones: the C64 goes on
            sound_switch(game_path, game_size);
            arc_late_start(&late, cvf_frames(), cvf_waiting());
        }

        const bool stuck = game_is_disk && iec_stuck(60);
        if (game_is_disk && (c64in_take_disks() || stuck || look)) {
            look = false;
            if (disk_page(stuck)) {             // another program: the C64 off and on again
                c64_power();
                sound_power();
                disk_start();
            }
            start = c64_cycles;
            run_q16 = 0;
            frames_was = c64_frames;
            pics_was = pictures;
            t_note = time_us_32();
            arc_late_start(&late, cvf_frames(), cvf_waiting());
        }

        encoded = false;
        run_q16 += sound_cycles_q16();
        c64_run_to(start + (run_q16 >> 16), on_vblank);
        if (prg_pending && c64_frames - prg_from >= 2u * c64_timing.hz) {      // BASIC is up by now (2 s)
            prg_start();
            prg_pending = false;
        }
        if (game_is_disk) autorun_step();

        send(sound_list(&screen, &heal, list));

        const uint32_t now = time_us_32();
        if (now - t_note >= 1000000) {
            // C64 frames a second (full speed: 50 PAL, 60 NTSC), pictures sent, lists the console ran
            // again, and S if there were samples (the menu shows 30 characters)
            static char note[80];
            snprintf(note, sizeof note, "C64 %s %lu/s %lu pics %lu late%s", c64_timing.ntsc ? "NTSC" : "PAL",
                     (unsigned long)(c64_frames - frames_was),
                     (unsigned long)(pictures - pics_was), (unsigned long)arc_late(&late, cvf_frames(), cvf_waiting()),
                     sound_pcm_lists != pcm_was ? " S" : "");
            cvf_note(note);
            frames_was = c64_frames;
            pics_was = pictures;
            pcm_was = sound_pcm_lists;
            t_note = now;
        }
    }
}
