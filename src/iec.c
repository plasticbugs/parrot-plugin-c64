// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Parrot Cart contributors
//
// iec.c -- the drive (drive.c) on the C64's KERNAL.
//
// Everything a program does with a disk through the KERNAL (LOAD, OPEN,
// CHRIN, TALK, ACPTR ...) goes through two places in it: $ED40, which sends
// the byte in $95 on the serial bus, and $EE13, which takes one. Those two
// alone are done here, with a JAM opcode ($F2) put there in the plugin's copy
// of the ROM; the rest is the KERNAL's own code, so what it leaves in the
// registers, the memory and the ports is what it always left. That goes for
// other versions of it too: JiffyDOS comes through the same two places when
// the drive isn't a JiffyDOS one.
//
// A byte takes 100 cycles or so, and not the 2,000 of a real drive. LOAD's
// own loop is known by its code ($F4F3 on), and gets up to 32 at a time.
#include <string.h>
#include "c64.h"
#include "drive.h"
#include "iec.h"

#define IEC_LOAD_SUM 0xb156aaf2u
#define SEND  0xed40
#define TAKE  0xee13
#define LOADS 0xf503                    // LOAD's JSR to TAKE comes back to the byte after this
#define SEND_CYCLES 80
#define TAKE_CYCLES 80
#define RUN_BYTES   32
#define RUN_CYCLES  8                   // and for each byte more of a run

uint32_t iec_polls;
static bool plain_load;                 // LOAD's loop is the usual one
static uint16_t take;                   // where ACPTR starts

// port A of CIA 2: the C64's side of the bus
#define ATN_OUT 0x08
#define CLK_OUT 0x10
#define DAT_OUT 0x20
static void lines(uint8_t off, uint8_t on)
{
    cia2_write(0, (uint8_t)((cia2_read(0) & ~off) | on));
}

// what the C64 reads of the drive's side: bit 6 (CLK) low while it talks
static uint8_t bus_in(void)
{
    iec_polls++;
    return drive_talking() ? 0x80 : 0xc0;
}

static int back(cpu_regs_t *r, int cycles)      // CLI, RTS
{
    r->i = false;
    const uint8_t lo = c64_ram[0x100 | (uint8_t)(r->sp + 1)], hi = c64_ram[0x100 | (uint8_t)(r->sp + 2)];
    r->sp = (uint8_t)(r->sp + 2);
    r->pc = (uint16_t)((lo | hi << 8) + 1);
    return cycles;
}

// a JAM at pc: the cycles it took, CPU_TRAP_SEI to go on with the KERNAL's own
// code (both places start with SEI), or 0 if it's a real one
static int C64_HOT trap(cpu_regs_t *r, uint16_t pc)
{
    if (pc == SEND) {
        const bool atn = cia2_read(0) & ATN_OUT;
        if (atn) {
            drive_atn(c64_ram[0x95]);
        } else if (!drive_put(c64_ram[0x95], c64_ram[0xa3] & 0x80)) {
            return CPU_TRAP_SEI;        // nobody listens: the KERNAL finds that out
        }
        c64_ram[0x95] = 0xff;
        c64_ram[0xa5] = 0;
        lines(DAT_OUT, CLK_OUT);
        r->a = 0;
        r->z = 0;
        r->n = 0;
        r->c = false;
        return back(r, SEND_CYCLES);
    }
    if (pc == take) {
        if (!drive_talking()) return CPU_TRAP_SEI;
        // (a byte at a time below $0400: a file that loads over the stack or
        // the vectors counts on what LOAD does between two. And if STOP's
        // vector is the program's, it's called for every byte)
        const bool load = plain_load && c64_ram[0xaf] >= 0x04 && c64_ram[0xaf] < 0xd0 && c64_ram[0x328] == 0xed &&
            c64_ram[0x329] == 0xf6 && !c64_ram[0x93] && !(c64_ram[0x90] & 0x42) &&
            c64_ram[0x100 | (uint8_t)(r->sp + 1)] == (LOADS & 0xff) && c64_ram[0x100 | (uint8_t)(r->sp + 2)] == LOADS >> 8;
        int cycles = TAKE_CYCLES;
        bool eoi;
        if (load) {
            int n = drive_peek_run();
            if (n > RUN_BYTES) n = RUN_BYTES;
            cycles += n * RUN_CYCLES;
            uint16_t to = (uint16_t)(c64_ram[0xae] | c64_ram[0xaf] << 8);
            while (n--) {
                cpu_poke(to++, (uint8_t)drive_get(&eoi));
                c64_ram[0xae] = (uint8_t)to;            // (each time: a program can load over these)
                c64_ram[0xaf] = (uint8_t)(to >> 8);
            }
        }
        const int b = drive_get(&eoi);
        if (b < 0) {                    // nothing to say: the drive lets go of the bus, and the KERNAL times out
            drive_atn(0x5f);
            return CPU_TRAP_SEI;
        }
        c64_ram[0xa4] = (uint8_t)b;
        c64_ram[0xa5] = 0;
        if (eoi) c64_ram[0x90] |= 0x40;
        lines(CLK_OUT | DAT_OUT, eoi ? 0 : DAT_OUT);
        r->a = r->z = r->n = (uint8_t)b;
        r->v = c64_ram[0x90] & 0x40;
        r->c = false;
        return back(r, cycles);
    }
    return 0;
}

static uint32_t polls_was, jams_was;
static uint8_t frames, stuck_for;
static bool told;

void iec_watch_start(void)
{
    told = false;
    frames = stuck_for = 0;
}

bool iec_stuck(uint8_t frames_a_second)
{
    if (told || !drive_code_runs || ++frames < frames_a_second) return false;
    frames = 0;
    const uint32_t jams = cpu_jams();
    // (the slowest wait seen reads it 4,500 times a second, and a game that
    // changes the VIC's bank a few times a frame)
    const bool now = iec_polls - polls_was > 3000 || jams - jams_was > 3000;
    polls_was = iec_polls;
    jams_was = jams;
    stuck_for = now ? (uint8_t)(stuck_for + 1) : 0;
    return told = stuck_for >= 4;       // (the first second may be part of one)
}

void iec_attach(uint8_t *kernal)
{
    // LOAD's loop, $F4F3 to $F529, by a sum of it
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0x14f3; i < 0x152a; i++) h = (h ^ kernal[i]) * 0x01000193u;
    plain_load = h == IEC_LOAD_SUM;
    if (kernal[SEND & 0x1fff] == 0x78) kernal[SEND & 0x1fff] = 0xf2;
    // (JiffyDOS has a JMP to its ACPTR there)
    take = TAKE;
    const uint8_t *t = kernal + (TAKE & 0x1fff);
    if (t[0] == 0x4c && t[2] >= 0xe0) take = (uint16_t)(t[1] | t[2] << 8);
    if (kernal[take & 0x1fff] == 0x78) kernal[take & 0x1fff] = 0xf2;
    cpu_trap = trap;
    cia2_bus = bus_in;
}
