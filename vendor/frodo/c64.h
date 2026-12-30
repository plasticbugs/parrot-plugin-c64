/*
 *  c64.h - The pieces of the C64 and how they talk to each other
 *
 *  Frodo Copyright (C) Christian Bauer
 *  FRANK C64 changes Copyright (c) 2024-2026 Mikhail Matveev
 *  C translation for Parrot Cart: Copyright (c) 2026 Parrot Cart contributors
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  This is Frodo's line-based C64 (C64.h, CPUC64.h, VIC.h, CIA.h and
 *  Cartridge.h as frank-c64 has them), turned from C++ classes into C with
 *  one machine: each chip's state is its file's own, and the chips call each
 *  other's functions below. VENDORED.md lists the changes.
 */
#ifndef C64_H
#define C64_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Hot code on the cart (the plugin runs from RAM, so this only names the
// section; see the kit's porting notes, "Memory and the build")
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#define C64_HOT __attribute__((section(".time_critical.c64")))
#else
#define C64_HOT
#endif

// Sizes of memory areas
#define C64_RAM_SIZE    0x10000
#define COLOR_RAM_SIZE  0x400
#define BASIC_ROM_SIZE  0x2000
#define KERNAL_ROM_SIZE 0x2000
#define CHAR_ROM_SIZE   0x1000

// The timing, PAL or NTSC (machine.c has the two). Change it with
// c64_set_ntsc() just before c64_power().
typedef struct {
    uint32_t clock_hz;                  // the 6510's
    uint16_t rasters;                   // lines a frame
    uint8_t line_cycles;                // cycles a line, for the 6510 and the CIAs
    uint8_t bad_line_cycles;            // and what a Bad Line leaves the 6510
    uint8_t hz;                         // frames a second, near enough
    bool ntsc;
} c64_timing_t;
extern c64_timing_t c64_timing;

// Frodo's preferences that the chips read (Prefs.h), fixed here
#define PREF_SPRITE_COLLISIONS 1
#define PREF_CIA_IRQ_HACK    0

// ---- memory ------------------------------------------------------------------------------
extern uint8_t c64_ram[C64_RAM_SIZE];
extern uint8_t c64_color[COLOR_RAM_SIZE];
extern const uint8_t *c64_basic;            // 8K, 8K and 4K, from the card
extern const uint8_t *c64_kernal;
extern const uint8_t *c64_char;

// ---- the 6510 (cpu.c) --------------------------------------------------------------------
enum { INT_VICIRQ, INT_CIAIRQ, INT_NMI, INT_RESET };
extern bool cpu_int_line[4];
extern bool cpu_nmi_triggered;
extern uint8_t cia_late[2];                 // the cycle of its line a CIA's timer ran out at (cpu.c)

void cpu_init(void);
void cpu_reset(void);
void cpu_async_reset(void);
void cpu_async_nmi(void);
int cpu_emulate_line(int cycles_left);      // returns the last instruction's cycles
uint16_t cpu_pc(void);
void cpu_new_config(void);                  // the cartridge's lines changed
uint32_t cpu_jams(void);                    // times the CPU hit a JAM opcode

// The plugin's own code at a JAM opcode ($F2), for the disk drive (src/iec.c);
// NULL, the start: a JAM. It gets the registers and the opcode's address, and
// returns the cycles it took, 0 if the JAM is a real one, or CPU_TRAP_SEI for
// "it was a SEI: go on after it". The Z flag is z == 0 and N is n's bit 7.
typedef struct {
	uint8_t a, x, y, sp, n, z;
	bool v, d, i, c;
	uint16_t pc;
} cpu_regs_t;
#define CPU_TRAP_SEI (-1)
extern int (*cpu_trap)(cpu_regs_t *r, uint16_t pc);
void cpu_poke(uint16_t adr, uint8_t byte);	// a write as the 6510 makes it

static inline void cpu_trigger_vic_irq(void) { cpu_int_line[INT_VICIRQ] = true; }
static inline void cpu_trigger_cia_irq(void) { cpu_int_line[INT_CIAIRQ] = true; }
static inline void cpu_trigger_nmi(void) {
    if (!cpu_int_line[INT_NMI]) {
        cpu_nmi_triggered = true;
        cpu_int_line[INT_NMI] = true;
    }
}
static inline void cpu_clear_vic_irq(void) { cpu_int_line[INT_VICIRQ] = false; }
static inline void cpu_clear_cia_irq(void) { cpu_int_line[INT_CIAIRQ] = false; }
static inline void cpu_clear_nmi(void) { cpu_int_line[INT_NMI] = false; }

// ---- the VIC-II (vic.c) ------------------------------------------------------------------
enum { VIC_HBLANK = 0x01, VIC_VBLANK = 0x02 };

// The picture: the VIC draws each line of the display window (raster lines
// VIC_FIRST_LINE to VIC_FIRST_LINE + 199) into a buffer of DISPLAY_X pens,
// the C64's colours 0-15, and hands it to vic_line_out(), which the plugin
// writes. The window's 320 pixels start at VIC_WINDOW_X.
#define DISPLAY_X       0x180           // 384
#define VIC_FIRST_LINE  0x33
#define VIC_LINES       200
#define VIC_WINDOW_X    0x20
void vic_line_out(unsigned line, const uint8_t *pens);      // line 0-199 of the window

void vic_init(void);
uint8_t vic_read(uint16_t adr);
void vic_write(uint16_t adr, uint8_t byte);
unsigned vic_emulate_line(int *cycles_left);
void vic_changed_va(uint16_t new_va);
void vic_trigger_lightpen(void);
unsigned vic_raster_y(void);
uint8_t vic_border_colour(void);
uint8_t vic_background_colour(void);

// ---- the CIAs (cia.c) --------------------------------------------------------------------
extern uint8_t cia1_key_matrix[8];          // 1 bit a key, 0: down
extern uint8_t cia1_rev_matrix[8];
extern uint8_t cia1_joystick1, cia1_joystick2;      // AND values, 0: pressed
void cia_init(void);
void cia_reset(void);
uint8_t cia1_read(uint8_t reg);
void cia1_write(uint8_t reg, uint8_t byte);
uint8_t cia2_read(uint8_t reg);
void cia2_write(uint8_t reg, uint8_t byte);
void cia_emulate_line(int cycles);
// what a drive leaves of the serial bus's lines: bit 7 data, 6 clock, 0: it
// pulls it low (NULL, the start: no drive)
extern uint8_t (*cia2_bus)(void);
void cia_count_tod(void);

// ---- the SID (the plugin's sid.c) ------------------------------------------------------
uint8_t sid_read(uint8_t adr);
void sid_write_at(uint8_t adr, uint8_t byte, int cycle);     // cycle: from the line's start

// ---- the cartridge (cart.c) --------------------------------------------------------------
// CRT hardware types Frodo knows (plus the ones it calls by other names)
enum {
    CART_NONE = -1,
    CART_NORMAL_8K = 1000, CART_NORMAL_16K, CART_ULTIMAX,
    CART_SIMONS_BASIC = 4, CART_OCEAN = 5, CART_FUN_PLAY = 7, CART_SUPER_GAMES = 8,
    CART_C64GS = 15, CART_DINAMIC = 17, CART_ZAXXON = 18, CART_MAGIC_DESK = 19,
    CART_COMAL80 = 21, CART_EASYFLASH = 32,
};
typedef struct {
    int type;
    bool not_exrom, not_game;               // the lines, as the PLA sees them
    unsigned bank;
    unsigned num_banks, bank_size;
    uint8_t *rom;                           // num_banks * bank_size (ROML; EasyFlash: ROML then ROMH)
    uint8_t *romh;                          // EasyFlash's ROMH
    bool not_game_init;                     // Ocean: /GAME from the header
    bool disable_io2;                       // Super Games
    uint8_t ef_mode;                        // EasyFlash $DE02
    uint8_t ef_ram[256];                    // EasyFlash's RAM at $DF00
} cart_t;
extern cart_t c64_cart;

// The ROM's room: the plugin gives it (the PSRAM on the cart), and how big it is
void cart_set_room(uint8_t *room, size_t size);
void cart_remove(void);
// A .crt: true if it's one the cart knows; err says why not. read(ctx, off,
// buf, n) reads n bytes of the file at off (true: all of them).
typedef bool (*cart_read_fn)(void *ctx, uint32_t off, uint8_t *buf, uint32_t n);
bool cart_load_crt(cart_read_fn rd, void *ctx, uint32_t size, const char **err);
const char *cart_type_name(void);
void cart_reset(void);

uint8_t cart_read_roml(uint16_t adr, uint8_t ram_byte, bool not_loram);
uint8_t cart_read_romh(uint16_t adr, uint8_t ram_byte, uint8_t basic_byte, bool not_loram, bool not_hiram);
uint8_t cart_read_io1(uint16_t adr, uint8_t bus_byte);
void cart_write_io1(uint16_t adr, uint8_t byte);
uint8_t cart_read_io2(uint16_t adr, uint8_t bus_byte);
void cart_write_io2(uint16_t adr, uint8_t byte);

// a fast pseudo-random byte, for open bus and colour RAM's top nibble
static inline uint8_t c64_rand(void) {
    extern uint32_t c64_rand_state;
    c64_rand_state = c64_rand_state * 1664525u + 1013904223u;
    return (uint8_t)(c64_rand_state >> 24);
}

#ifdef __cplusplus
}
#endif
#endif
