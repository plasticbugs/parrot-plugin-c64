// SPDX-License-Identifier: GPL-2.0-or-later
// test/roms.c -- src/roms.c on a card image, on this computer
//
//   romstest CARD.img     looks for the ROMs, as the plugin does, and prints
//                         what it found and how much of the card it read
//   romstest -is FILE ... what each file is, by its contents
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "roms.h"

static FILE *img;
static unsigned long reads;
static bool rd(uint32_t lba, uint8_t *buf)
{
    reads++;
    return !fseek(img, (long)lba * 512, SEEK_SET) && fread(buf, 1, 512, img) == 512;
}
static void service(void) {}

int main(int argc, char **argv)
{
    static uint8_t rom[3][8192], work[300000];
    static fs_t fs;
    if (argc > 2 && !strcmp(argv[1], "-is")) {
        for (int i = 2; i < argc; i++) {
            FILE *f = fopen(argv[i], "rb");
            if (!f) return 2;
            const size_t n = fread(work, 1, sizeof work, f);
            fclose(f);
            for (int k = 0; k < 3; k++)
                if (n == rom_sizes[k] && rom_rank(k, work)) printf("%s %d %s\n", rom_names[k], rom_rank(k, work), argv[i]);
        }
        return 0;
    }
    img = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!img || fs_mount(&fs, rd) != FS_OK) { fprintf(stderr, "romstest: no card\n"); return 2; }
    uint8_t *const buf[3] = {rom[0], rom[1], rom[2]};
    rom_t r[3];
    reads = 0;
    const bool all = roms_find(&fs, buf, work, sizeof work, service, r);
    static const char *const st[] = {"missing", "size", "wrong", "unread", "found"};
    for (int k = 0; k < 3; k++)
        printf("%s %s %s %d\n", rom_names[k], st[r[k].state], r[k].path[0] ? r[k].path : "-",
               r[k].state == ROM_FOUND ? rom_rank(k, rom[k]) : (int)r[k].size);
    printf("%s, %lu sectors read\n", all ? "all" : "not all", reads);
    return 0;
}
