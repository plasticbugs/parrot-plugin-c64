// SPDX-License-Identifier: GPL-2.0-or-later
// test/bench.c -- a list's work of the C64 plugin for tools/armcount: the
// C64 run for a list's time, its picture made at each VBLANK the console
// is ready for, the sound and the list. No ROMs or games in the repo: the
// user's go in at the start.
//
//   --load bench_data=ROMS     the KERNAL, BASIC and character ROMs, one
//                              after the other (8192 + 8192 + 4096 bytes)
//   --load 0x11000000=GAME.crt a cartridge (none: BASIC's READY)
//
//   tools/armcount/build.sh /tmp/c64.elf test/bench.c src/sid.c src/sound.c src/input.c \
//       lib/arcade/arclist.c lib/arcade/arcdac.c lib/arcade/arcscreen.c lib/scalen/scalen.c sdk/firmware/revc/sdk/cvscale.c \
//       --hot vendor/frodo/cpu.c vendor/frodo/vic.c vendor/frodo/cia.c vendor/frodo/cart.c \
//       src/machine.c src/screen.c src/sidpcm.c -- -Isrc -Ivendor/frodo -DCVF_CTRL2=1
//   ~/armcount-venv/bin/python3 tools/armcount/armcount.py /tmp/c64.elf --load bench_data=roms.bin \
//       --load 0x11000000=game.crt --lists 1200 --from 2 --mhz 150,200
//
// The controller: fire pressed for 4 lists in every 50 and the stick moved
// about, so a game gets past its title and plays. With -DBENCH_KEYS, F1,
// 1, RETURN and SPACE in turn too (some titles want them). With
// -DBENCH_NTSC the C64 is an NTSC one, and with -DBENCH_TONES the sound is
// tones (samples otherwise).
//
// With -DBENCH_DISK=174848 there's a .d64 of that size at 0x11000000 instead,
// and its first program loads and runs, with src/autorun.c, src/drive.c
// and src/iec.c among the files.
//
// On the computer (tools/armcount/host.sh, the same files and options):
// BENCH_DATA=ROMS as --load bench_data, BENCH_CRT=GAME.crt for the
// cartridge, BENCH_LISTS=N lists, BENCH_TONES=1 the sound as tones, BENCH_SHOT=FILE the console's picture
// at the end (256 x 192 TMS9918 colours, a byte each), BENCH_NTSC=1 an
// NTSC C64, and
// BENCH_KEY=LIST:KEY,... keypad keys at those lists in place of the
// script above (-1 fire, -2 up).
#include <stdint.h>
#include <string.h>

#include "arcade/arcscreen.h"
#include "benchclock.h"
#ifdef BENCH_HOST
#include <stdio.h>
#include <stdlib.h>
#endif
#include "c64.h"
#include "cvpsram.h"
#ifdef BENCH_DISK
#include "autorun.h"
#include "drive.h"
#include "iec.h"
#endif
#include "input.h"
#include "machine.h"
#include "screen.h"
#include "sound.h"

uint8_t bench_data[20480];

static arc_screen_t screen;
static arc_heal_t heal;
static uint8_t list[4096];
static uint8_t basic_rom[8192], kernal_rom[8192], char_rom[4096];
static uint64_t start, run_q16;
static uint32_t lists, pictures;

static bool crt_read(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) {
    (void)ctx;
    memcpy(buf, CVPSRAM_CACHED + off, n);
    return true;
}

static bool encoded;
static void on_vblank(void) {
    if (encoded) return;                // (as src/main.c: once a list)
    encoded = true;
    if (!screen_busy() && arc_heal_busy(&heal, &screen)) return;
    if (screen_encode(&screen, SCREEN_BUDGET)) pictures++;
}

// the "kernel" takes the list: what it sent is the console's now
static void taken(void) {}

static void bench_list(void) {
    c64in_frame_t in;
    memset(&in, 0, sizeof in);
    in.have[0] = in.have[1] = true;
    in.joy[0] = in.joy[1] = 0x0f;
    in.fire[0] = in.fire[1] = 3;
    in.key[0] = in.key[1] = -1;
    const uint32_t l = lists;
#ifdef BENCH_HOST
    // on the computer, BENCH_KEY=LIST:KEY[,LIST:KEY...] instead: those keypad
    // keys (-1 fire, -2 up) alone, each for 5 lists from its list
    const char *bk = getenv("BENCH_KEY");
    if (bk) {
        for (const char *p = bk; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL) {
            const int at = atoi(p), k = strchr(p, ':') ? atoi(strchr(p, ':') + 1) : 0;
            if (l < (uint32_t)at || l >= (uint32_t)at + 5) continue;
            if (k == -1) in.fire[0] &= ~1;
            else if (k == -2) in.joy[0] &= ~1;
            else in.key[0] = (int8_t)k;
        }
        goto done;
    }
#endif
    if (l % 50 < 4) in.fire[0] &= ~1;                       // fire
    const uint32_t d = (l / 37) % 6;                        // the stick: N E S W, then still
    if (d < 4) in.joy[0] &= (uint8_t)~(1 << d);
#ifdef BENCH_KEYS
    // keys some titles want: F1, then 1, RETURN, SPACE, a few lists each
    static const int8_t keys[4] = {1, 2, 11, 0};
    if (l % 150 >= 75 && l % 150 < 80) in.key[0] = keys[(l / 150) % 4];
#endif
#ifdef BENCH_HOST
done:
#endif
    c64in_frame(&in);
    lists++;
    encoded = false;
    run_q16 += sound_cycles_q16();
    c64_run_to(start + (run_q16 >> 16), on_vblank);
#ifdef BENCH_DISK
    iec_stuck(60);
    autorun_step();
#endif
    sound_list(&screen, &heal, list);
    taken();
}

#ifdef BENCH_HOST
void bench_mark(void) {
    static uint32_t limit, t0;
    if (!limit) {
        const char *n = getenv("BENCH_LISTS");
        limit = n && atoi(n) > 0 ? (uint32_t)atoi(n) : 600;
        t0 = bench_us();
    }
    if (lists % 60 == 0)
        printf("list %u: C64 frame %u, pc %04x, pictures %u, jams %u, lists with samples %u\n", (unsigned)lists, (unsigned)c64_frames,
               cpu_pc(), (unsigned)pictures, (unsigned)cpu_jams(), (unsigned)sound_pcm_lists);
    if (lists >= limit) {
        printf("%u lists in %u ms on this computer\n", (unsigned)lists, (unsigned)((bench_us() - t0) / 1000));
        const char *shot = getenv("BENCH_SHOT");
        if (shot) {             // the console's picture as the lists left it, 256 x 192 TMS9918 colours
            static uint8_t px[256 * 192];
            arc_screen_wanted(&screen, px);
            FILE *f = fopen(shot, "wb");
            if (f) {
                fwrite(px, 1, sizeof px, f);
                fclose(f);
            }
        }
        exit(0);
    }
}
#else
void __attribute__((noinline)) bench_mark(void) { __asm volatile("" ::: "memory"); }
#endif

int main(void) {
    bench_load(bench_data, sizeof bench_data);
    memcpy(kernal_rom, bench_data, 8192);
    memcpy(basic_rom, bench_data + 8192, 8192);
    memcpy(char_rom, bench_data + 16384, 4096);
    if (kernal_rom[0x1d84] == 0xd0 && kernal_rom[0x1d85] == 0xe8) {
        kernal_rom[0x1d84] = 0xa0;
        kernal_rom[0x1d85] = 0x00;
    }
    c64_basic = basic_rom;
    c64_kernal = kernal_rom;
    c64_char = char_rom;
    arc_screen_init(&screen);
    arc_heal_init(&heal);
    screen_init();
    c64in_init();
    sound_init();
    cart_set_room(CVPSRAM_CACHED + (4u << 20), 2u << 20);
#ifdef BENCH_HOST
    {   // on the computer, the cartridge from BENCH_CRT
        const char *crt = getenv("BENCH_CRT");
        FILE *f = crt ? fopen(crt, "rb") : NULL;
        if (f) {
            fread(CVPSRAM_CACHED, 1, 4u << 20, f);
            fclose(f);
        }
    }
#endif
    if (memcmp(CVPSRAM_CACHED, "C64 CARTRIDGE", 13) == 0) {
        const char *err;
        const bool ok = cart_load_crt(crt_read, NULL, 2u << 20, &err);
#ifdef BENCH_HOST
        printf("cartridge: %s, %s, %u banks\n", ok ? "loaded" : err, cart_type_name(), c64_cart.num_banks);
#else
        (void)ok;
#endif
    }
#ifdef BENCH_NTSC
    c64_set_ntsc(true);
#endif
#ifdef BENCH_HOST
    if (getenv("BENCH_NTSC")) c64_set_ntsc(true);
#endif
#ifdef BENCH_TONES
    sound_set_samples(false);
#endif
#ifdef BENCH_HOST
    if (getenv("BENCH_TONES")) sound_set_samples(false);
#endif
#ifdef BENCH_DISK
    drive_init(CVPSRAM_CACHED + (3u << 20));
    drive_insert(CVPSRAM_CACHED, BENCH_DISK);
    iec_attach(kernal_rom);
#endif
    c64_power();
    sound_power();
#ifdef BENCH_DISK
    iec_watch_start();
    autorun_disk(NULL);
#endif
    start = c64_cycles;
    for (;;) {
        bench_list();
        bench_mark();
    }
}

#ifndef BENCH_HOST
extern uint32_t __stack_top;
void __attribute__((naked, noreturn)) _start(void) {
    __asm volatile("ldr sp, =__stack_top\n bl main\n b .");
}
void *_sbrk(int n) { (void)n; return (void *)-1; }
#endif
