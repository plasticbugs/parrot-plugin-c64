// SPDX-License-Identifier: GPL-2.0-or-later
// test/diskrun.c -- a disk on the C64 alone, on this computer: the core, the
// drive and its start, with no console around it, many times faster than the
// C64. For trying a lot of disks (test/diskrun.sh builds it). The ROMs and
// the disks are the user's.
//
//   diskrun BIOSDIR DISK.d64 [seconds=30] [options]
//     -p N             the directory's entry N, not the first program
//     -k "S:KEY ..."   at S seconds (1.5 too) a key for 0.15 s: a keypad
//                      number, fire, up, down, left, right, * or #
//     -type S:TEXT     at S seconds, up to 10 letters into the keyboard buffer (/ is RETURN)
//     -auto            fire, the stick and some keys now and then
//     -ntsc
//     -shot S:FILE     the picture at S seconds, a .ppm (as often as wanted)
//     -ram FILE        the C64's memory at the end
//     -sys FILE        no program: FILE (no load address) at $C000 and SYS49152
//     -poke A:FILE     and FILE at address A (hexadecimal) before it
//     -disk2 S:FILE    another disk put in at S seconds
// It prints one line: what the drive did and how the C64 is at the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "autorun.h"
#include "c64.h"
#include "drive.h"
#include "iec.h"
#include "input.h"
#include "machine.h"

static uint8_t basic_rom[8192], kernal_rom[8192], char_rom[4096], img[2][210000];
static uint32_t drive_mem[DRIVE_RAM / 4];

static long slurp(const char *name, uint8_t *to, size_t max)
{
    FILE *f = fopen(name, "rb");
    if (!f) { fprintf(stderr, "diskrun: no %s\n", name); exit(2); }
    const long n = (long)fread(to, 1, max, f);
    fclose(f);
    return n;
}

static const uint8_t pal[16][3] = {{0,0,0},{255,255,255},{136,57,50},{103,182,189},{139,63,150},{85,160,73},{64,49,141},{191,206,114},
    {139,84,41},{87,66,0},{184,105,98},{80,80,80},{120,120,120},{148,224,137},{120,105,196},{159,159,159}};

static void shot(const char *name)
{
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fprintf(f, "P6 320 200 255\n");
    for (int i = 0; i < 64000; i++) fwrite(pal[(&c64_fb[0][0])[i] & 15], 1, 3, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: diskrun BIOSDIR DISK.d64 [seconds] [options]\n"); return 2; }
    char p[1024];
    snprintf(p, sizeof p, "%s/C64_Kernal.bin", argv[1]); slurp(p, kernal_rom, 8192);
    snprintf(p, sizeof p, "%s/C64_Basic.bin", argv[1]); slurp(p, basic_rom, 8192);
    snprintf(p, sizeof p, "%s/C64_Chargen.bin", argv[1]); slurp(p, char_rom, 4096);
    const long size = slurp(argv[2], img[0], sizeof img[0]);
    double secs = 30, shot_at[16], disk2_at = 1e9, type_at = 1e9;
    const char *shot_name[16], *ram = NULL, *keys = "", *type = NULL, *disk2 = NULL, *sys = NULL, *poke = NULL;
    int shots = 0, entry = -1;
    bool automatic = false, ntsc = false;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-auto")) automatic = true;
        else if (!strcmp(argv[i], "-ntsc")) ntsc = true;
        else if (!strcmp(argv[i], "-p")) entry = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-k")) keys = argv[++i];
        else if (!strcmp(argv[i], "-type")) { type_at = atof(argv[++i]); type = strchr(argv[i], ':') + 1; }
        else if (!strcmp(argv[i], "-sys")) sys = argv[++i];
        else if (!strcmp(argv[i], "-poke")) poke = argv[++i];
        else if (!strcmp(argv[i], "-ram")) ram = argv[++i];
        else if (!strcmp(argv[i], "-shot") && shots < 16) { shot_at[shots] = atof(argv[++i]); shot_name[shots++] = strchr(argv[i], ':') + 1; }
        else if (!strcmp(argv[i], "-disk2")) { disk2_at = atof(argv[++i]); disk2 = strchr(argv[i], ':') + 1; }
        else secs = atof(argv[i]);
    }
    if (!drive_size_ok((uint32_t)size)) { printf("not a .d64 (%ld bytes)\n", size); return 1; }
    if (kernal_rom[0x1d84] == 0xd0 && kernal_rom[0x1d85] == 0xe8) kernal_rom[0x1d84] = 0xa0, kernal_rom[0x1d85] = 0;
    drive_init((uint8_t *)drive_mem);
    drive_insert(img[0], (uint32_t)size);
    iec_attach(kernal_rom);
    c64_basic = basic_rom; c64_kernal = kernal_rom; c64_char = char_rom;
    c64in_init();
    cart_set_room(NULL, 0);
    c64_set_ntsc(ntsc);
    c64_power();
    iec_watch_start();
    drive_file_t f;
    if (entry >= 0 && !drive_dir(entry, &f)) { printf("no entry %d\n", entry); return 1; }
    if (!sys && !autorun_disk(entry >= 0 ? &f : NULL)) { printf("no program\n"); return 1; }
    const uint32_t frames = (uint32_t)(secs * c64_timing.hz);
    double stuck_at = 0;
    uint32_t code_at = 0, last_io = 0, bytes = 0, polls = 0, polls_was = 0;
    for (uint32_t n = 0; n < frames; n++) {
        const double t = (double)n / c64_timing.hz;
        c64in_frame_t in;
        memset(&in, 0, sizeof in);
        in.have[0] = in.have[1] = true;
        in.joy[0] = in.joy[1] = 15;
        in.fire[0] = in.fire[1] = 3;
        in.key[0] = in.key[1] = -1;
        in.now_us = n * 20000;
        for (const char *k = keys; *k;) {
            char *e;
            const double at = strtod(k, &e);
            if (*e != ':') break;
            const char *w = e + 1;
            const size_t len = strcspn(w, " ");
            if (t >= at && t < at + 0.15) {
                if (!strncmp(w, "fire", 4)) in.fire[0] &= ~1;
                else if (!strncmp(w, "up", 2)) in.joy[0] &= ~1;
                else if (!strncmp(w, "right", 5)) in.joy[0] &= ~2;
                else if (!strncmp(w, "down", 4)) in.joy[0] &= ~4;
                else if (!strncmp(w, "left", 4)) in.joy[0] &= ~8;
                else in.key[0] = (int8_t)(*w == '*' ? 10 : *w == '#' ? 11 : atoi(w));
            }
            k = w + len;
            while (*k == ' ') k++;
        }
        if (automatic && t > 8) {
            static const int8_t kk[4] = {1, 2, 11, 0};
            if (n % 50 < 4) in.fire[0] &= ~1;
            const uint32_t d = (n / 37) % 6;
            if (d < 4) in.joy[0] &= (uint8_t)~(1 << d);
            if (n % 150 >= 75 && n % 150 < 80) in.key[0] = kk[(n / 150) % 4];
        }
        if (type && t >= type_at) {
            int k = 0;
            for (; type[k] && k < 10; k++) c64_ram[0x277 + k] = type[k] == '/' ? 13 : (uint8_t)type[k];
            c64_ram[0xc6] = (uint8_t)k;
            type = NULL;
        }
        if (sys && t > 3) {
            slurp(sys, c64_ram + 0xc000, 0x1000);
            char *e;
            const unsigned long a = poke ? strtoul(poke, &e, 16) & 0xffff : 0;
            if (poke) slurp(e + 1, c64_ram + a, 0x10000 - a);
            memcpy(c64_ram + 0x277, "SYS49152\r", 9);
            c64_ram[0xc6] = 9;
            sys = NULL;
        }
        c64in_frame(&in);
        c64_run_to(c64_cycles + (uint64_t)c64_timing.rasters * c64_timing.line_cycles, NULL);
        autorun_step();
        if (iec_stuck((uint8_t)c64_timing.hz) && !stuck_at) stuck_at = t;
        if (disk2 && t >= disk2_at) {
            drive_insert(img[1], (uint32_t)slurp(disk2, img[1], sizeof img[1]));
            disk2 = NULL;
        }
        if (drive_code_runs && !code_at) code_at = n + 1;
        if (drive_bytes != bytes) bytes = drive_bytes, last_io = n;
        if (n % 50 == 49) polls = iec_polls - polls_was, polls_was = iec_polls;
        for (int i = 0; i < shots; i++)
            if (shot_name[i] && t >= shot_at[i]) { shot(shot_name[i]); shot_name[i] = NULL; }
    }
    int count[16] = {0}, most = 0;
    for (int i = 0; i < 64000; i++) count[(&c64_fb[0][0])[i] & 15]++;
    for (int i = 0; i < 16; i++) if (count[i] > most) most = count[i];
    printf("code=%u at %.1fs bytes=%u last=%.1fs polls/s=%u pc=%04x jams=%u drawn=%d%% ready=%d stuck=%.0f\n", drive_code_runs,
           code_at / (double)c64_timing.hz, drive_bytes, last_io / (double)c64_timing.hz, polls, cpu_pc(), cpu_jams(),
           100 - most * 100 / 64000, c64_ram[0x3a] == 0xff && cpu_pc() >= 0xe5cd && cpu_pc() <= 0xe5d6, stuck_at);
    if (ram) {
        FILE *o = fopen(ram, "wb");
        if (o) { fwrite(c64_ram, 1, sizeof c64_ram, o); fclose(o); }
    }
    return 0;
}
