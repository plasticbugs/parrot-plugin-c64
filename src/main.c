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
// It needs the C64's three ROMs on the card (NEEDS, in CMakeLists.txt) and
// opens .crt cartridges (into the PSRAM) and .prg programs (put in memory
// once BASIC is up, then RUN, or SYS where they load).
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

#include "arcade/arcrun.h"
#include "arcade/arcscreen.h"
#include "c64.h"
#include "cvdiag.h"
#include "cvframes.h"
#include "cvinput.h"
#include "cvpsram.h"
#include "cvsd.h"
#include "cvusb.h"
#include "font8.h"
#include "gbkernel.h"
#include "handoff.h"
#include "input.h"
#include "machine.h"
#include "palntsc.h"
#include "screen.h"
#include "sound.h"

#ifndef CVPLUGIN_NEED0
#define CVPLUGIN_NEED0 "/BIOS/C64_Kernal.bin"
#define CVPLUGIN_NEED1 "/BIOS/C64_Basic.bin"
#define CVPLUGIN_NEED2 "/BIOS/C64_Chargen.bin"
#endif

static arc_screen_t screen;
static arc_heal_t heal;
static arc_late_t late;
static uint8_t list[CVF_LIST_MAX];

static uint8_t basic_rom[BASIC_ROM_SIZE], kernal_rom[KERNAL_ROM_SIZE], char_rom[CHAR_ROM_SIZE];
#define CART_ROOM_SIZE (2u << 20)       // the cartridge's ROM in the PSRAM: up to 2 MB
#define PRG_AT         (2u << 20)       // a .prg, after it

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

// need k (cvsd_need), or its default path: exactly size bytes into buf
static const char *const rom_paths[3] = {CVPLUGIN_NEED0, CVPLUGIN_NEED1, CVPLUGIN_NEED2};
static bool load_rom(int k, uint8_t *buf, uint32_t size, bool *menu_gave) {
    fs_file_t f;
    *menu_gave = cvsd_need(k, &f) != NULL;
    if (!*menu_gave && fs_find(&fs, rom_paths[k], &f) != FS_OK) return false;
    if (f.size != size || fs_open(&fs, &f) != FS_OK) return false;
    return file_read(&f, 0, buf, size);
}

// ---- the game file ---------------------------------------------------------------------------
static fs_file_t game_f;
static bool game_have, game_is_prg;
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
    } else if (!cvsd_card_in() || !cvsd_init() || fs_mount(&fs, cvsd_read) != FS_OK) {
        stop("NO CARD", NULL, NULL, "C64: no card");
    }

    static char game_path[sizeof b->path];      // ("": BASIC)
    if (game_have) memcpy(game_path, b->path, sizeof game_path);
    const uint32_t game_size = game_have ? (uint32_t)game_f.size : 0;

    // the ROMs
    struct {
        uint8_t *buf;
        uint32_t size;
    } roms[3] = {{kernal_rom, KERNAL_ROM_SIZE}, {basic_rom, BASIC_ROM_SIZE}, {char_rom, CHAR_ROM_SIZE}};
    for (int k = 0; k < 3; k++) {
        bool menu;
        if (!load_rom(k, roms[k].buf, roms[k].size, &menu)) {
            if (menu) cvsd_need_bad(k);
            static char l3[40], note[48];
            const char *name = strrchr(rom_paths[k], '/') + 1;
            snprintf(l3, sizeof l3, "MISSING: %s", name);
            snprintf(note, sizeof note, "C64: no /BIOS/%s", name);
            stop("PUT THE C64'S ROMS IN /BIOS:", "C64_KERNAL.BIN C64_BASIC.BIN", "C64_CHARGEN.BIN", note);
        }
    }
    // KERNAL: no RAM test at the start (Frodo's fast reset), if it's the usual code there
    if (kernal_rom[0x1d84] == 0xd0 && kernal_rom[0x1d85] == 0xe8) {
        kernal_rom[0x1d84] = 0xa0;
        kernal_rom[0x1d85] = 0x00;
    }
    c64_basic = basic_rom;
    c64_kernal = kernal_rom;
    c64_char = char_rom;

    // the game, into the PSRAM
    const bool psram = cvpsram_init();
    if (psram) cart_set_room(CVPSRAM_CACHED, CART_ROOM_SIZE);
    if (game_have) {
        if (fs_open(&fs, &game_f) != FS_OK) stop("THE FILE WON'T OPEN", game_name, NULL, "C64: the file won't open");
        if (!psram) stop("NO PSRAM", NULL, NULL, "C64: no PSRAM");
        if (game_is_prg) {
            if (game_f.size < 3 || game_f.size > 0x10002) stop("NOT A C64 PROGRAM", game_name, NULL, "C64: not a .prg");
            if (!file_read(&game_f, 0, CVPSRAM_CACHED + PRG_AT, game_f.size))
                stop("THE FILE WON'T READ", game_name, NULL, "C64: the file won't read");
            prg_len = game_f.size;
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
    {
        static char note[48];
        snprintf(note, sizeof note, "C64 %.20s %s", game_have ? game_name : "BASIC",
                 game_is_prg ? "prg" : cart_type_name());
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
            prg_pending = game_have && game_is_prg;
            prg_from = c64_frames;
        }
        if (c64in_take_std()) {                 // PAL <-> NTSC: the C64 off and on again
            std_switch(game_path, game_size);
            c64_power();
            sound_power();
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

        encoded = false;
        run_q16 += sound_cycles_q16();
        c64_run_to(start + (run_q16 >> 16), on_vblank);
        if (prg_pending && c64_frames - prg_from >= 2u * c64_timing.hz) {      // BASIC is up by now (2 s)
            prg_start();
            prg_pending = false;
        }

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
