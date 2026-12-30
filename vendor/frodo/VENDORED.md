# Frodo's C64, from FRANK C64

The C64 here is Frodo's line-based emulation (the 6510, the VIC-II, the
two CIAs and the cartridge port), by Christian Bauer, as
[FRANK C64](https://github.com/rh1tech/frank-c64) has it at commit
97a3592 (Mikhail Matveev and DnCraptor's port of Frodo 4 to the RP2350).
Both are GPL-2.0-or-later, like this plugin (`LICENSE` at the top).

It was turned from C++ into C, with one machine: each class's state is
its file's own, and the chips call each other's functions, declared in
`c64.h`.

| File | From |
|---|---|
| `c64.h` | `C64.h`, `CPUC64.h`, `VIC.h`, `CIA.h`, `Cartridge.h`, `Prefs.h` (the settings it uses, now constants) |
| `cpu.c` | `CPUC64.cpp`, with `CPU_emulline.h` (the opcodes) included as text |
| `vic.c` | `VIC.cpp` |
| `cia.c` | `CIA.cpp` |
| `cart.c` | `Cartridge.cpp` |

What changed, apart from the C:

- No ROMs. FRANK C64 builds the KERNAL, BASIC and character ROMs in;
  here the plugin loads the user's from the card.
- No 1541, no IEC traps (the `$f2` opcode), no tape, no REU, no SAM, no
  SID (the plugin has its own, `src/sid.c` and `src/sidpcm.c`), no menu or settings. The
  serial bus reads as idle with no drive.
- The 6510's memory map is a table of 4K pages, rebuilt when the
  processor port or the cartridge lines change, so a read is one look-up.
- FRANK C64 held an interrupt back by a whole line (`interrupt_delay`).
  It's taken where it falls instead (after `CLI`, `PLP` and `RTI`, as
  the real 6510 does).
- The VIC draws colour numbers (0-15) into a line of its own, and hands
  each line of the 320 x 200 window to the plugin (`vic_line_out`). The
  extended colour mode reads its four background colours from an array:
  FRANK C64 found them by their order in a struct.
- The timing is PAL or NTSC while it runs (`c64_timing`), where FRANK C64
  has PAL alone: the clock, the lines a frame, the cycles a line and those
  a Bad Line leaves.
- Cartridges are read from a `.crt` file into memory the plugin gives
  (the cart's PSRAM). EasyFlash (its RAM, but not saving to its flash)
  is FRANK C64's. Plain Ultimax cartridges are new, and the `.crt`
  reader checks the header's own length and each CHIP packet's.
- A write to the SID says the cycle of the line it falls on
  (`sid_write_at`), for the samples.
- The CIAs' timers count their exact period (the latch and one cycle) and
  carry what's left over into the next line. Frodo's went round in whole
  lines. The cycle a timer ran out is kept too (`cia_late`), so what its
  interrupt writes to the SID is timed from there.
- For a disk drive (`src/iec.c`): the opcode `$F2` (a JAM) asks
  `cpu_trap` first, if the plugin set it, with the registers in a struct;
  `cpu_poke` writes to memory as a store does; and a read of CIA 2's port A
  takes its two top bits from `cia2_bus`, if that's set. With neither set
  the C64 is cycle for cycle as it was.
