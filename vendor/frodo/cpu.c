/*
 *  cpu.c - 6510 (C64) emulation (line based)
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
 * Notes (Frodo's):
 *  - cpu_emulate_line() is called for every emulated raster line. It has a
 *    cycle counter that every opcode counts down, and returns when it goes
 *    below zero.
 *  - Memory is read and written by read_byte() and write_byte(), which
 *    decode the address. read_zp() and write_zp() are faster for the zero
 *    page, pop_byte() and push_byte() for the stack.
 *  - A write to address 0 or 1 calls new_config() for the memory layout.
 *  - Interrupts are checked on entering cpu_emulate_line(), and on CLI, PLP
 *    and RTI when they clear the I flag.
 *  - z_flag has the inverse meaning of the 6510's Z flag; only bit 7 of
 *    n_flag is used.
 *
 * Here: reads go through a table of 4K pages (rmap) that new_config() and
 * the cartridge's bank switches rebuild; NULL pages (I/O and the odd
 * cartridge) take Frodo's read_byte_io(). The registers live in locals
 * while a line runs. No 1541. A $f2 can be the plugin's (cpu_trap).
 */
#include <string.h>
#include "c64.h"

uint8_t c64_ram[C64_RAM_SIZE] __attribute__((aligned(4)));
uint8_t c64_color[COLOR_RAM_SIZE];
const uint8_t *c64_basic, *c64_kernal, *c64_char;
uint32_t c64_rand_state = 1;

bool cpu_int_line[4];
bool cpu_nmi_triggered;

// the registers between lines
static uint8_t s_a, s_x, s_y, s_sp;
static uint16_t s_pc;
static uint8_t s_n_flag, s_z_flag;
static bool s_v_flag, s_d_flag, s_i_flag, s_c_flag;
static int borrowed_cycles;
// A CIA's timer runs out somewhere in a line, and its interrupt is taken at
// the line's start: how many cycles early, until the RTI. Only the SID's
// writes are put right by it (samples played by a timer keep its beat).
static int timer_late;
uint8_t cia_late[2];					// set by cia.c: IRQ (CIA 1), NMI (CIA 2)
static uint32_t jam_count;
static bool basic_in, kernal_in, char_in, io_in;

// what the CPU reads: one pointer a 4K page (the page's first byte), NULL: read_byte_io()
static const uint8_t *rmap[16];

#define ram c64_ram
#define IRQ_PENDING (cpu_int_line[INT_VICIRQ] || cpu_int_line[INT_CIAIRQ])
#define RESET_PENDING (cpu_int_line[INT_RESET])
#define CHECK_SO

uint16_t cpu_pc(void) { return s_pc; }
uint32_t cpu_jams(void) { return jam_count; }

void cpu_async_reset(void) { cpu_int_line[INT_RESET] = true; }
void cpu_async_nmi(void) { cpu_trigger_nmi(); }

// The memory layout from the processor port and the cartridge's lines
void C64_HOT cpu_new_config(void)
{
	if ((ram[0] & 0x10) == 0)
		ram[1] |= 0x10;		// tape sense: no button pressed

	uint8_t port = ~ram[0] | ram[1];
	basic_in = (port & 3) == 3;
	kernal_in = port & 2;
	const cart_t *c = &c64_cart;
	if (c->not_game) {
		char_in = (port & 3) && !(port & 4);
	} else {
		char_in = (port & 2) && !(port & 4);
	}
	io_in = (port & 3) && (port & 4);

	for (int i = 0; i < 16; i++)
		rmap[i] = ram + i * 0x1000;

	// $8000-$9FFF: ROML
	if (!c->not_exrom || !c->not_game) {
		const uint8_t *p = NULL;
		switch (c->type) {
			case CART_ZAXXON: p = NULL; break;
			case CART_ULTIMAX: p = c->rom; break;
			case CART_EASYFLASH:
				if (!c->not_exrom) p = basic_in ? c->rom + c->bank * 0x2000 : ram + 0x8000;
				else p = c->rom + c->bank * 0x2000;
				break;
			default:
				p = basic_in ? c->rom + c->bank * c->bank_size : ram + 0x8000;
				break;
		}
		rmap[8] = p;
		rmap[9] = p ? p + 0x1000 : NULL;
	}

	// $A000-$BFFF: BASIC or ROMH
	if (c->not_exrom || c->not_game) {
		if (basic_in) {
			rmap[10] = c64_basic;
			rmap[11] = c64_basic + 0x1000;
		}
	} else {
		const uint8_t *p = NULL;
		switch (c->type) {
			case CART_EASYFLASH: p = c->romh + c->bank * 0x2000; break;
			case CART_NORMAL_16K: case CART_SIMONS_BASIC: p = c->rom + 0x2000; break;
			case CART_OCEAN: p = c->rom + c->bank * c->bank_size; break;
			case CART_SUPER_GAMES: case CART_COMAL80: p = c->rom + c->bank * c->bank_size + 0x2000; break;
			default: p = NULL; break;
		}
		if (!kernal_in) p = ram + 0xa000;
		rmap[10] = p;
		rmap[11] = p ? p + 0x1000 : NULL;
	}

	// $D000-$DFFF: I/O, character ROM or RAM
	if (io_in) rmap[13] = NULL;
	else if (char_in) rmap[13] = c64_char;

	// $E000-$FFFF: KERNAL, ROMH (Ultimax) or RAM
	if (!c->not_game && c->not_exrom) {
		const uint8_t *p = NULL;
		if (c->type == CART_ULTIMAX) p = c->rom + 0x2000;
		else if (c->type == CART_EASYFLASH) p = c->romh + c->bank * 0x2000;
		rmap[14] = p;
		rmap[15] = p ? p + 0x1000 : NULL;
	} else if (kernal_in) {
		rmap[14] = c64_kernal;
		rmap[15] = c64_kernal + 0x1000;
	}
}

// Frodo's address decoding, for the pages without a pointer
static uint8_t __attribute__((noinline)) C64_HOT read_byte_io(uint16_t adr)
{
	const cart_t *c = &c64_cart;
	switch (adr >> 12) {
		case 0x8: case 0x9:
			if (!c->not_exrom || !c->not_game)
				return cart_read_roml(adr & 0x1fff, ram[adr], basic_in);
			return ram[adr];
		case 0xa: case 0xb:
			if (c->not_exrom || c->not_game)
				return basic_in ? c64_basic[adr & 0x1fff] : ram[adr];
			return cart_read_romh(adr & 0x1fff, ram[adr], c64_basic[adr & 0x1fff], basic_in, kernal_in);
		case 0xd:
			if (io_in) {
				switch ((adr >> 8) & 0x0f) {
					case 0x0: case 0x1: case 0x2: case 0x3:
						return vic_read(adr & 0x3f);
					case 0x4: case 0x5: case 0x6: case 0x7:
						return sid_read(adr & 0x1f);
					case 0x8: case 0x9: case 0xa: case 0xb:
						return c64_color[adr & 0x03ff] | (c64_rand() & 0xf0);
					case 0xc:
						return cia1_read(adr & 0x0f);
					case 0xd:
						return cia2_read(adr & 0x0f);
					case 0xe:
						return cart_read_io1(adr & 0xff, c64_rand());
					case 0xf:
						return cart_read_io2(adr & 0xff, c64_rand());
				}
			} else if (char_in) {
				return c64_char[adr & 0x0fff];
			}
			return ram[adr];
		case 0xe: case 0xf:
			if (!c->not_game && c->not_exrom)
				return cart_read_romh(adr & 0x1fff, ram[adr], c64_kernal[adr & 0x1fff], basic_in, kernal_in);
			return kernal_in ? c64_kernal[adr & 0x1fff] : ram[adr];
		default:
			return ram[adr];
	}
}

static inline uint8_t read_byte(uint16_t adr)
{
	const uint8_t *p = rmap[adr >> 12];
	if (__builtin_expect(p != NULL, 1))
		return p[adr & 0x0fff];
	return read_byte_io(adr);
}

static inline uint16_t read_word(uint16_t adr)
{
	return read_byte(adr) | (read_byte((uint16_t)(adr + 1)) << 8);
}

// left: the cycles the line has left before the instruction that writes (for the SID)
static void __attribute__((noinline)) C64_HOT write_byte_io(uint16_t adr, uint8_t byte, int left)
{
	if (adr >= 0xe000) {
		ram[adr] = byte;
	} else if (io_in) {
		switch ((adr >> 8) & 0x0f) {
			case 0x0: case 0x1: case 0x2: case 0x3:
				vic_write(adr & 0x3f, byte);
				return;
			case 0x4: case 0x5: case 0x6: case 0x7:
				sid_write_at(adr & 0x1f, byte, c64_timing.line_cycles - left + timer_late);
				return;
			case 0x8: case 0x9: case 0xa: case 0xb:
				c64_color[adr & 0x03ff] = byte & 0x0f;
				return;
			case 0xc:
				cia1_write(adr & 0x0f, byte);
				return;
			case 0xd:
				cia2_write(adr & 0x0f, byte);
				return;
			case 0xe:
				cart_write_io1(adr & 0xff, byte);
				return;
			case 0xf:
				cart_write_io2(adr & 0xff, byte);
				return;
		}
	} else {
		ram[adr] = byte;
	}
}

static inline void write_byte_left(uint16_t adr, uint8_t byte, int left)
{
	if (adr < 0xd000) {
		ram[adr] = byte;
		if (adr < 2)
			cpu_new_config();
	} else {
		write_byte_io(adr, byte, left);
	}
}

// (only used in cpu_emulate_line, which counts the line down in cycles_left)
#define write_byte(adr, byte) write_byte_left(adr, byte, cycles_left)

int (*cpu_trap)(cpu_regs_t *r, uint16_t pc);
void cpu_poke(uint16_t adr, uint8_t byte) { write_byte_left(adr, byte, 0); }

static inline uint8_t read_zp(uint16_t adr) { return ram[adr & 0xff]; }
static inline uint16_t read_zp_word(uint16_t adr) { return ram[adr & 0xff] | (ram[(adr + 1) & 0xff] << 8); }
static inline void write_zp(uint16_t adr, uint8_t byte)
{
	ram[adr & 0xff] = byte;
	if ((adr & 0xff) < 2)
		cpu_new_config();
}

void cpu_init(void)
{
	s_a = s_x = s_y = 0;
	s_sp = 0xff;
	s_n_flag = s_z_flag = 0;
	s_v_flag = s_d_flag = s_c_flag = false;
	s_i_flag = true;
	memset(cpu_int_line, 0, sizeof cpu_int_line);
	cpu_nmi_triggered = false;
	borrowed_cycles = 0;
	timer_late = 0;
	jam_count = 0;
}

void cpu_reset(void)
{
	ram[0] = ram[1] = 0;
	cpu_new_config();
	memset(cpu_int_line, 0, sizeof cpu_int_line);
	cpu_nmi_triggered = false;
	s_i_flag = true;
	s_pc = read_word(0xfffc);
	borrowed_cycles = 0;
	timer_late = 0;
}

// ADC and SBC (on the line's locals)
#define do_adc(byte_) do { \
	uint8_t b_ = (byte_); \
	if (!d_flag) { \
		uint16_t t_ = a + b_ + (c_flag ? 1 : 0); \
		c_flag = t_ > 0xff; \
		v_flag = !((a ^ b_) & 0x80) && ((a ^ t_) & 0x80); \
		z_flag = n_flag = a = (uint8_t)t_; \
	} else { \
		uint16_t al, ah; \
		al = (a & 0x0f) + (b_ & 0x0f) + (c_flag ? 1 : 0); \
		if (al > 9) al += 6; \
		ah = (a >> 4) + (b_ >> 4); \
		if (al > 0x0f) ah++; \
		z_flag = a + b_ + (c_flag ? 1 : 0); \
		n_flag = ah << 4; \
		v_flag = (((ah << 4) ^ a) & 0x80) && !((a ^ b_) & 0x80); \
		if (ah > 9) ah += 6; \
		c_flag = ah > 0x0f; \
		a = (ah << 4) | (al & 0x0f); \
	} \
} while (0)

#define do_sbc(byte_) do { \
	uint8_t b_ = (byte_); \
	uint16_t t_ = a - b_ - (c_flag ? 0 : 1); \
	if (!d_flag) { \
		c_flag = t_ < 0x100; \
		v_flag = ((a ^ t_) & 0x80) && ((a ^ b_) & 0x80); \
		z_flag = n_flag = a = (uint8_t)t_; \
	} else { \
		uint16_t al, ah; \
		al = (a & 0x0f) - (b_ & 0x0f) - (c_flag ? 0 : 1); \
		ah = (a >> 4) - (b_ >> 4); \
		if (al & 0x10) { al -= 6; ah--; } \
		if (ah & 0x10) ah -= 6; \
		c_flag = t_ < 0x100; \
		v_flag = ((a ^ t_) & 0x80) && ((a ^ b_) & 0x80); \
		z_flag = n_flag = (uint8_t)t_; \
		a = (ah << 4) | (al & 0x0f); \
	} \
} while (0)

// a JAM opcode: count it and stay on it
#define illegal_op(adr_) (jam_count++, --pc)

/*
 *  Addressing mode macros (Frodo's CPU_emulline.h)
 */
#define read_byte_imm() read_byte(pc++)
#define read_adr_zero() ((uint16_t)read_byte_imm())
#define read_adr_zero_x() ((read_byte_imm() + x) & 0xff)
#define read_adr_zero_y() ((read_byte_imm() + y) & 0xff)
#define read_adr_abs() (tmp_adr = read_word(pc), pc+=2, tmp_adr)
#define read_adr_abs_x() (read_adr_abs() + x)
#define read_adr_abs_y() (read_adr_abs() + y)
#define read_adr_ind_x() (read_zp_word(read_byte_imm() + x))
#define read_adr_ind_y() (read_zp_word(read_byte_imm()) + y)
#define read_byte_zero() read_zp(read_adr_zero())
#define read_byte_zero_x() read_zp(read_adr_zero_x())
#define read_byte_zero_y() read_zp(read_adr_zero_y())
#define read_byte_abs() read_byte(read_adr_abs())
// cycles for crossing page boundaries
#define page_plus(exp, reg) \
	(tmp_adr = exp, page_cycles = (tmp_adr & 0xff) + reg >= 0x100, tmp_adr + reg)
#define read_byte_abs_x() read_byte(page_plus(read_adr_abs(), x))
#define read_byte_abs_y() read_byte(page_plus(read_adr_abs(), y))
#define read_byte_ind_y() read_byte(page_plus(read_zp_word(read_byte_imm()), y))
#define read_byte_ind_x() read_byte(read_adr_ind_x())

/*
 *  Stack macros
 */
#define pop_byte() ram[(++sp) | 0x0100]
#define push_byte(byte) (ram[((sp--) & 0xff) | 0x0100] = (byte))
#define pop_flags() \
	n_flag = tmp = pop_byte(); \
	v_flag = tmp & 0x40; \
	d_flag = tmp & 0x08; \
	i_flag = tmp & 0x04; \
	z_flag = !(tmp & 0x02); \
	c_flag = tmp & 0x01;
#define push_flags(b_flag) \
	tmp = 0x20 | (n_flag & 0x80); \
	if (v_flag) tmp |= 0x40; \
	if (b_flag) tmp |= 0x10; \
	if (d_flag) tmp |= 0x08; \
	if (i_flag) tmp |= 0x04; \
	if (!z_flag) tmp |= 0x02; \
	if (c_flag) tmp |= 0x01; \
	push_byte(tmp);

#define set_nz(x) (z_flag = n_flag = (x))
#define jump(adr) pc = (adr)
#define ENDOP(cyc) last_cycles = cyc; break;

// take an IRQ now (CLI, PLP and RTI that clear the I flag with one pending)
#define TAKE_IRQ() do { \
	push_byte(pc >> 8); \
	push_byte(pc); \
	push_flags(false); \
	i_flag = true; \
	jump(read_word(0xfffe)); \
} while (0)

int C64_HOT cpu_emulate_line(int cycles_left)
{
	uint8_t tmp, tmp2;
	uint16_t adr, tmp_adr;
	int last_cycles = 0;
	uint8_t a = s_a, x = s_x, y = s_y, sp = s_sp;
	uint16_t pc = s_pc;
	uint8_t n_flag = s_n_flag, z_flag = s_z_flag;
	bool v_flag = s_v_flag, d_flag = s_d_flag, i_flag = s_i_flag, c_flag = s_c_flag;
	(void)tmp2;

	// pending interrupts
	if (RESET_PENDING) {
		s_i_flag = true;
		cpu_reset();
		pc = s_pc;
		i_flag = true;
	} else if (cpu_nmi_triggered) {
		cpu_nmi_triggered = false;
		timer_late = cia_late[1];
		push_byte(pc >> 8);
		push_byte(pc);
		push_flags(false);
		i_flag = true;
		adr = read_word(0xfffa);
		jump(adr);
		last_cycles = 7;
	} else if (IRQ_PENDING && !i_flag) {
		timer_late = cpu_int_line[INT_CIAIRQ] ? cia_late[0] : 0;
		push_byte(pc >> 8);
		push_byte(pc);
		push_flags(false);
		i_flag = true;
		adr = read_word(0xfffe);
		jump(adr);
		last_cycles = 7;
	}

	// fetch and run opcodes
	if (cycles_left != 1)
		cycles_left -= borrowed_cycles;
	int page_cycles = 0;
	while (true) {
		if (last_cycles) {
			last_cycles += page_cycles;
			page_cycles = 0;
		}
		if ((cycles_left -= last_cycles) < 0) {
			borrowed_cycles = -cycles_left;
			break;
		}

		switch (read_byte_imm()) {


		// Load group
		case 0xa9:	// LDA #imm
			set_nz(a = read_byte_imm());
			ENDOP(2);

		case 0xa5:	// LDA zero
			set_nz(a = read_byte_zero());
			ENDOP(3);

		case 0xb5:	// LDA zero,X
			set_nz(a = read_byte_zero_x());
			ENDOP(4);

		case 0xad:	// LDA abs
			set_nz(a = read_byte_abs());
			ENDOP(4);

		case 0xbd:	// LDA abs,X
			set_nz(a = read_byte_abs_x());
			ENDOP(4);

		case 0xb9:	// LDA abs,Y
			set_nz(a = read_byte_abs_y());
			ENDOP(4);

		case 0xa1:	// LDA (ind,X)
			set_nz(a = read_byte_ind_x());
			ENDOP(6);
		
		case 0xb1:	// LDA (ind),Y
			set_nz(a = read_byte_ind_y());
			ENDOP(5);

		case 0xa2:	// LDX #imm
			set_nz(x = read_byte_imm());
			ENDOP(2);

		case 0xa6:	// LDX zero
			set_nz(x = read_byte_zero());
			ENDOP(3);

		case 0xb6:	// LDX zero,Y
			set_nz(x = read_byte_zero_y());
			ENDOP(4);

		case 0xae:	// LDX abs
			set_nz(x = read_byte_abs());
			ENDOP(4);

		case 0xbe:	// LDX abs,Y
			set_nz(x = read_byte_abs_y());
			ENDOP(4);

		case 0xa0:	// LDY #imm
			set_nz(y = read_byte_imm());
			ENDOP(2);

		case 0xa4:	// LDY zero
			set_nz(y = read_byte_zero());
			ENDOP(3);

		case 0xb4:	// LDY zero,X
			set_nz(y = read_byte_zero_x());
			ENDOP(4);

		case 0xac:	// LDY abs
			set_nz(y = read_byte_abs());
			ENDOP(4);

		case 0xbc:	// LDY abs,X
			set_nz(y = read_byte_abs_x());
			ENDOP(4);


		// Store group
		case 0x85:	// STA zero
			write_byte(read_adr_zero(), a);
			ENDOP(3);

		case 0x95:	// STA zero,X
			write_byte(read_adr_zero_x(), a);
			ENDOP(4);

		case 0x8d:	// STA abs
			write_byte(read_adr_abs(), a);
			ENDOP(4);

		case 0x9d:	// STA abs,X
			write_byte(read_adr_abs_x(), a);
			ENDOP(5);

		case 0x99:	// STA abs,Y
			write_byte(read_adr_abs_y(), a);
			ENDOP(5);

		case 0x81:	// STA (ind,X)
			write_byte(read_adr_ind_x(), a);
			ENDOP(6);

		case 0x91:	// STA (ind),Y
			write_byte(read_adr_ind_y(), a);
			ENDOP(6);

		case 0x86:	// STX zero
			write_byte(read_adr_zero(), x);
			ENDOP(3);

		case 0x96:	// STX zero,Y
			write_byte(read_adr_zero_y(), x);
			ENDOP(4);

		case 0x8e:	// STX abs
			write_byte(read_adr_abs(), x);
			ENDOP(4);

		case 0x84:	// STY zero
			write_byte(read_adr_zero(), y);
			ENDOP(3);

		case 0x94:	// STY zero,X
			write_byte(read_adr_zero_x(), y);
			ENDOP(4);

		case 0x8c:	// STY abs
			write_byte(read_adr_abs(), y);
			ENDOP(4);


		// Transfer group
		case 0xaa:	// TAX
			set_nz(x = a);
			ENDOP(2);

		case 0x8a:	// TXA
			set_nz(a = x);
			ENDOP(2);

		case 0xa8:	// TAY
			set_nz(y = a);
			ENDOP(2);

		case 0x98:	// TYA
			set_nz(a = y);
			ENDOP(2);

		case 0xba:	// TSX
			set_nz(x = sp);
			ENDOP(2);

		case 0x9a:	// TXS
			sp = x;
			ENDOP(2);


		// Arithmetic group
		case 0x69:	// ADC #imm
			do_adc(read_byte_imm());
			ENDOP(2);

		case 0x65:	// ADC zero
			do_adc(read_byte_zero());
			ENDOP(3);

		case 0x75:	// ADC zero,X
			do_adc(read_byte_zero_x());
			ENDOP(4);

		case 0x6d:	// ADC abs
			do_adc(read_byte_abs());
			ENDOP(4);

		case 0x7d:	// ADC abs,X
			do_adc(read_byte_abs_x());
			ENDOP(4);

		case 0x79:	// ADC abs,Y
			do_adc(read_byte_abs_y());
			ENDOP(4);

		case 0x61:	// ADC (ind,X)
			do_adc(read_byte_ind_x());
			ENDOP(6);

		case 0x71:	// ADC (ind),Y
			do_adc(read_byte_ind_y());
			ENDOP(5);

		case 0xe9:	// SBC #imm
		case 0xeb:	// Undocumented opcode
			do_sbc(read_byte_imm());
			ENDOP(2);

		case 0xe5:	// SBC zero
			do_sbc(read_byte_zero());
			ENDOP(3);

		case 0xf5:	// SBC zero,X
			do_sbc(read_byte_zero_x());
			ENDOP(4);

		case 0xed:	// SBC abs
			do_sbc(read_byte_abs());
			ENDOP(4);

		case 0xfd:	// SBC abs,X
			do_sbc(read_byte_abs_x());
			ENDOP(4);

		case 0xf9:	// SBC abs,Y
			do_sbc(read_byte_abs_y());
			ENDOP(4);

		case 0xe1:	// SBC (ind,X)
			do_sbc(read_byte_ind_x());
			ENDOP(6);

		case 0xf1:	// SBC (ind),Y
			do_sbc(read_byte_ind_y());
			ENDOP(5);


		// Increment/decrement group
		case 0xe8:	// INX
			set_nz(++x);
			ENDOP(2);

		case 0xca:	// DEX
			set_nz(--x);
			ENDOP(2);

		case 0xc8:	// INY
			set_nz(++y);
			ENDOP(2);

		case 0x88:	// DEY
			set_nz(--y);
			ENDOP(2);

		case 0xe6:	// INC zero
			adr = read_adr_zero();
			write_zp(adr, set_nz(read_zp(adr) + 1));
			ENDOP(5);

		case 0xf6:	// INC zero,X
			adr = read_adr_zero_x();
			write_zp(adr, set_nz(read_zp(adr) + 1));
			ENDOP(6);

		case 0xee:	// INC abs
			adr = read_adr_abs();
			write_byte(adr, set_nz(read_byte(adr) + 1));
			ENDOP(6);

		case 0xfe:	// INC abs,X
			adr = read_adr_abs_x();
			write_byte(adr, set_nz(read_byte(adr) + 1));
			ENDOP(7);

		case 0xc6:	// DEC zero
			adr = read_adr_zero();
			write_zp(adr, set_nz(read_zp(adr) - 1));
			ENDOP(5);

		case 0xd6:	// DEC zero,X
			adr = read_adr_zero_x();
			write_zp(adr, set_nz(read_zp(adr) - 1));
			ENDOP(6);

		case 0xce:	// DEC abs
			adr = read_adr_abs();
			write_byte(adr, set_nz(read_byte(adr) - 1));
			ENDOP(6);

		case 0xde:	// DEC abs,X
			adr = read_adr_abs_x();
			write_byte(adr, set_nz(read_byte(adr) - 1));
			ENDOP(7);


		// Logic group
		case 0x29:	// AND #imm
			set_nz(a &= read_byte_imm());
			ENDOP(2);

		case 0x25:	// AND zero
			set_nz(a &= read_byte_zero());
			ENDOP(3);

		case 0x35:	// AND zero,X
			set_nz(a &= read_byte_zero_x());
			ENDOP(4);

		case 0x2d:	// AND abs
			set_nz(a &= read_byte_abs());
			ENDOP(4);

		case 0x3d:	// AND abs,X
			set_nz(a &= read_byte_abs_x());
			ENDOP(4);

		case 0x39:	// AND abs,Y
			set_nz(a &= read_byte_abs_y());
			ENDOP(4);

		case 0x21:	// AND (ind,X)
			set_nz(a &= read_byte_ind_x());
			ENDOP(6);

		case 0x31:	// AND (ind),Y
			set_nz(a &= read_byte_ind_y());
			ENDOP(5);

		case 0x09:	// ORA #imm
			set_nz(a |= read_byte_imm());
			ENDOP(2);

		case 0x05:	// ORA zero
			set_nz(a |= read_byte_zero());
			ENDOP(3);

		case 0x15:	// ORA zero,X
			set_nz(a |= read_byte_zero_x());
			ENDOP(4);

		case 0x0d:	// ORA abs
			set_nz(a |= read_byte_abs());
			ENDOP(4);

		case 0x1d:	// ORA abs,X
			set_nz(a |= read_byte_abs_x());
			ENDOP(4);

		case 0x19:	// ORA abs,Y
			set_nz(a |= read_byte_abs_y());
			ENDOP(4);

		case 0x01:	// ORA (ind,X)
			set_nz(a |= read_byte_ind_x());
			ENDOP(6);

		case 0x11:	// ORA (ind),Y
			set_nz(a |= read_byte_ind_y());
			ENDOP(5);

		case 0x49:	// EOR #imm
			set_nz(a ^= read_byte_imm());
			ENDOP(2);

		case 0x45:	// EOR zero
			set_nz(a ^= read_byte_zero());
			ENDOP(3);

		case 0x55:	// EOR zero,X
			set_nz(a ^= read_byte_zero_x());
			ENDOP(4);

		case 0x4d:	// EOR abs
			set_nz(a ^= read_byte_abs());
			ENDOP(4);

		case 0x5d:	// EOR abs,X
			set_nz(a ^= read_byte_abs_x());
			ENDOP(4);

		case 0x59:	// EOR abs,Y
			set_nz(a ^= read_byte_abs_y());
			ENDOP(4);

		case 0x41:	// EOR (ind,X)
			set_nz(a ^= read_byte_ind_x());
			ENDOP(6);

		case 0x51:	// EOR (ind),Y
			set_nz(a ^= read_byte_ind_y());
			ENDOP(5);


		// Compare group
		case 0xc9:	// CMP #imm
			set_nz(adr = a - read_byte_imm());
			c_flag = adr < 0x100;
			ENDOP(2);

		case 0xc5:	// CMP zero
			set_nz(adr = a - read_byte_zero());
			c_flag = adr < 0x100;
			ENDOP(3);

		case 0xd5:	// CMP zero,X
			set_nz(adr = a - read_byte_zero_x());
			c_flag = adr < 0x100;
			ENDOP(4);

		case 0xcd:	// CMP abs
			set_nz(adr = a - read_byte_abs());
			c_flag = adr < 0x100;
			ENDOP(4);

		case 0xdd:	// CMP abs,X
			set_nz(adr = a - read_byte_abs_x());
			c_flag = adr < 0x100;
			ENDOP(4);

		case 0xd9:	// CMP abs,Y
			set_nz(adr = a - read_byte_abs_y());
			c_flag = adr < 0x100;
			ENDOP(4);

		case 0xc1:	// CMP (ind,X)
			set_nz(adr = a - read_byte_ind_x());
			c_flag = adr < 0x100;
			ENDOP(6);

		case 0xd1:	// CMP (ind),Y
			set_nz(adr = a - read_byte_ind_y());
			c_flag = adr < 0x100;
			ENDOP(5);

		case 0xe0:	// CPX #imm
			set_nz(adr = x - read_byte_imm());
			c_flag = adr < 0x100;
			ENDOP(2);

		case 0xe4:	// CPX zero
			set_nz(adr = x - read_byte_zero());
			c_flag = adr < 0x100;
			ENDOP(3);

		case 0xec:	// CPX abs
			set_nz(adr = x - read_byte_abs());
			c_flag = adr < 0x100;
			ENDOP(4);

		case 0xc0:	// CPY #imm
			set_nz(adr = y - read_byte_imm());
			c_flag = adr < 0x100;
			ENDOP(2);

		case 0xc4:	// CPY zero
			set_nz(adr = y - read_byte_zero());
			c_flag = adr < 0x100;
			ENDOP(3);

		case 0xcc:	// CPY abs
			set_nz(adr = y - read_byte_abs());
			c_flag = adr < 0x100;
			ENDOP(4);


		// Bit-test group
		case 0x24:	// BIT zero
			z_flag = a & (tmp = read_byte_zero());
			n_flag = tmp;
			v_flag = tmp & 0x40;
			ENDOP(3);

		case 0x2c:	// BIT abs
			z_flag = a & (tmp = read_byte_abs());
			n_flag = tmp;
			v_flag = tmp & 0x40;
			ENDOP(4);


		// Shift/rotate group
		case 0x0a:	// ASL A
			c_flag = a & 0x80;
			set_nz(a <<= 1);
			ENDOP(2);

		case 0x06:	// ASL zero
			tmp = read_zp(adr = read_adr_zero());
			c_flag = tmp & 0x80;
			write_zp(adr, set_nz(tmp << 1));
			ENDOP(5);

		case 0x16:	// ASL zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			c_flag = tmp & 0x80;
			write_zp(adr, set_nz(tmp << 1));
			ENDOP(6);

		case 0x0e:	// ASL abs
			tmp = read_byte(adr = read_adr_abs());
			c_flag = tmp & 0x80;
			write_byte(adr, set_nz(tmp << 1));
			ENDOP(6);

		case 0x1e:	// ASL abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			c_flag = tmp & 0x80;
			write_byte(adr, set_nz(tmp << 1));
			ENDOP(7);

		case 0x4a:	// LSR A
			c_flag = a & 0x01;
			set_nz(a >>= 1);
			ENDOP(2);

		case 0x46:	// LSR zero
			tmp = read_zp(adr = read_adr_zero());
			c_flag = tmp & 0x01;
			write_zp(adr, set_nz(tmp >> 1));
			ENDOP(5);

		case 0x56:	// LSR zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			c_flag = tmp & 0x01;
			write_zp(adr, set_nz(tmp >> 1));
			ENDOP(6);

		case 0x4e:	// LSR abs
			tmp = read_byte(adr = read_adr_abs());
			c_flag = tmp & 0x01;
			write_byte(adr, set_nz(tmp >> 1));
			ENDOP(6);

		case 0x5e:	// LSR abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			c_flag = tmp & 0x01;
			write_byte(adr, set_nz(tmp >> 1));
			ENDOP(7);

		case 0x2a:	// ROL A
			tmp2 = a & 0x80;
			set_nz(a = c_flag ? (a << 1) | 0x01 : a << 1);
			c_flag = tmp2;
			ENDOP(2);

		case 0x26:	// ROL zero
			tmp = read_zp(adr = read_adr_zero());
			tmp2 = tmp & 0x80;
			write_zp(adr, set_nz(c_flag ? (tmp << 1) | 0x01 : tmp << 1));
			c_flag = tmp2;
			ENDOP(5);

		case 0x36:	// ROL zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			tmp2 = tmp & 0x80;
			write_zp(adr, set_nz(c_flag ? (tmp << 1) | 0x01 : tmp << 1));
			c_flag = tmp2;
			ENDOP(6);

		case 0x2e:	// ROL abs
			tmp = read_byte(adr = read_adr_abs());
			tmp2 = tmp & 0x80;
			write_byte(adr, set_nz(c_flag ? (tmp << 1) | 0x01 : tmp << 1));
			c_flag = tmp2;
			ENDOP(6);

		case 0x3e:	// ROL abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			tmp2 = tmp & 0x80;
			write_byte(adr, set_nz(c_flag ? (tmp << 1) | 0x01 : tmp << 1));
			c_flag = tmp2;
			ENDOP(7);

		case 0x6a:	// ROR A
			tmp2 = a & 0x01;
			set_nz(a = (c_flag ? (a >> 1) | 0x80 : a >> 1));
			c_flag = tmp2;
			ENDOP(2);

		case 0x66:	// ROR zero
			tmp = read_zp(adr = read_adr_zero());
			tmp2 = tmp & 0x01;
			write_zp(adr, set_nz(c_flag ? (tmp >> 1) | 0x80 : tmp >> 1));
			c_flag = tmp2;
			ENDOP(5);

		case 0x76:	// ROR zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			tmp2 = tmp & 0x01;
			write_zp(adr, set_nz(c_flag ? (tmp >> 1) | 0x80 : tmp >> 1));
			c_flag = tmp2;
			ENDOP(6);

		case 0x6e:	// ROR abs
			tmp = read_byte(adr = read_adr_abs());
			tmp2 = tmp & 0x01;
			write_byte(adr, set_nz(c_flag ? (tmp >> 1) | 0x80 : tmp >> 1));
			c_flag = tmp2;
			ENDOP(6);

		case 0x7e:	// ROR abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			tmp2 = tmp & 0x01;
			write_byte(adr, set_nz(c_flag ? (tmp >> 1) | 0x80 : tmp >> 1));
			c_flag = tmp2;
			ENDOP(7);


		// Stack group
		case 0x48:	// PHA
			push_byte(a);
			ENDOP(3);

		case 0x68:	// PLA
			set_nz(a = pop_byte());
			ENDOP(4);

		case 0x08:	// PHP
			push_flags(true);
			ENDOP(3);

		case 0x28:	// PLP
			pop_flags();
			if (IRQ_PENDING && !i_flag) {
				TAKE_IRQ();
				ENDOP(4 + 7);
			}
			ENDOP(4);


		// Jump/branch group
		case 0x4c:	// JMP abs
			adr = read_adr_abs();
			jump(adr);
			ENDOP(3);

		case 0x6c:	// JMP (ind)
			adr = read_adr_abs();
			adr = read_byte(adr) | (read_byte(((adr + 1) & 0xff) | (adr & 0xff00)) << 8);
			jump(adr);
			ENDOP(5);

		case 0x20:	// JSR abs
			push_byte((pc + 1) >> 8);
			push_byte(pc + 1);
			adr = read_adr_abs();
			jump(adr);
			ENDOP(6);

		case 0x60:	// RTS
			adr = pop_byte();	// Split because of pop_byte ++sp side-effect
			adr = (adr | (pop_byte() << 8)) + 1;
			jump(adr);
			ENDOP(6);

		case 0x40:	// RTI
			timer_late = 0;
			pop_flags();
			adr = pop_byte();	// Split because of pop_byte ++sp side-effect
			adr = adr | (pop_byte() << 8);
			jump(adr);
			if (IRQ_PENDING && !i_flag) {
				TAKE_IRQ();
				ENDOP(6 + 7);
			}
			ENDOP(6);

		case 0x00:	// BRK
			push_byte((pc + 1) >> 8);
			push_byte(pc + 1);
			push_flags(true);
			i_flag = true;
			adr = read_word(0xfffe);
			jump(adr);
			ENDOP(7);

#define Branch(flag) \
	if (flag) { \
		uint16_t old_pc = pc; \
		pc += (int8_t)read_byte(pc) + 1; \
		if ((pc ^ old_pc) & 0xff00) { \
			ENDOP(4); \
		} else { \
			ENDOP(3); \
		} \
	} else { \
		pc++; \
		ENDOP(2); \
	}

		case 0xb0:	// BCS rel
			Branch(c_flag);

		case 0x90:	// BCC rel
			Branch(!c_flag);

		case 0xf0:	// BEQ rel
			Branch(!z_flag);

		case 0xd0:	// BNE rel
			Branch(z_flag);

		case 0x70:	// BVS rel
			CHECK_SO;	// Handle SO (GCR byte ready) input on 1541
			Branch(v_flag);

		case 0x50:	// BVC rel
			CHECK_SO;	// Handle SO (GCR byte ready) input on 1541
			Branch(!v_flag);

		case 0x30:	// BMI rel
			Branch(n_flag & 0x80);

		case 0x10:	// BPL rel
			Branch(!(n_flag & 0x80));


		// Flags group
		case 0x38:	// SEC
			c_flag = true;
			ENDOP(2);

		case 0x18:	// CLC
			c_flag = false;
			ENDOP(2);

		case 0xf8:	// SED
			d_flag = true;
			ENDOP(2);

		case 0xd8:	// CLD
			d_flag = false;
			ENDOP(2);

		case 0x78:	// SEI
			i_flag = true;
			ENDOP(2);

		case 0x58:	// CLI
			i_flag = false;
			if (IRQ_PENDING) {
				TAKE_IRQ();
				ENDOP(2 + 7);
			}
			ENDOP(2);

		case 0xb8:	// CLV
			v_flag = false;
			ENDOP(2);


		// NOP group
		case 0xea:	// NOP
			ENDOP(2);


/*
 *  Undocumented opcodes start here
 */

		// NOP group
		case 0x1a:	// NOP
		case 0x3a:
		case 0x5a:
		case 0x7a:
		case 0xda:
		case 0xfa:
			ENDOP(2);

		case 0x80:	// NOP #imm
		case 0x82:
		case 0x89:
		case 0xc2:
		case 0xe2:
			pc++;
			ENDOP(2);

		case 0x04:	// NOP zero
		case 0x44:
		case 0x64:
			pc++;
			ENDOP(3);

		case 0x14:	// NOP zero,X
		case 0x34:
		case 0x54:
		case 0x74:
		case 0xd4:
		case 0xf4:
			pc++;
			ENDOP(4);

		case 0x0c:	// NOP abs
			pc+=2;
			ENDOP(4);

		case 0x1c:	// NOP abs,X
		case 0x3c:
		case 0x5c:
		case 0x7c:
		case 0xdc:
		case 0xfc:
			read_byte_abs_x();
			ENDOP(4);


		// Load A/X group
		case 0xa7:	// LAX zero
			set_nz(a = x = read_byte_zero());
			ENDOP(3);

		case 0xb7:	// LAX zero,Y
			set_nz(a = x = read_byte_zero_y());
			ENDOP(4);

		case 0xaf:	// LAX abs
			set_nz(a = x = read_byte_abs());
			ENDOP(4);

		case 0xbf:	// LAX abs,Y
			set_nz(a = x = read_byte_abs_y());
			ENDOP(4);

		case 0xa3:	// LAX (ind,X)
			set_nz(a = x = read_byte_ind_x());
			ENDOP(6);

		case 0xb3:	// LAX (ind),Y
			set_nz(a = x = read_byte_ind_y());
			ENDOP(5);


		// Store A/X group
		case 0x87:	// SAX zero
			write_byte(read_adr_zero(), a & x);
			ENDOP(3);

		case 0x97:	// SAX zero,Y
			write_byte(read_adr_zero_y(), a & x);
			ENDOP(4);

		case 0x8f:	// SAX abs
			write_byte(read_adr_abs(), a & x);
			ENDOP(4);

		case 0x83:	// SAX (ind,X)
			write_byte(read_adr_ind_x(), a & x);
			ENDOP(6);


		// ASL/ORA group
#define ShiftLeftOr \
	c_flag = tmp & 0x80; \
	tmp <<= 1; \
	set_nz(a |= tmp);

		case 0x07:	// SLO zero
			tmp = read_zp(adr = read_adr_zero());
			ShiftLeftOr;
			write_zp(adr, tmp);
			ENDOP(5);

		case 0x17:	// SLO zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			ShiftLeftOr;
			write_zp(adr, tmp);
			ENDOP(6);

		case 0x0f:	// SLO abs
			tmp = read_byte(adr = read_adr_abs());
			ShiftLeftOr;
			write_byte(adr, tmp);
			ENDOP(6);

		case 0x1f:	// SLO abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			ShiftLeftOr;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x1b:	// SLO abs,Y
			tmp = read_byte(adr = read_adr_abs_y());
			ShiftLeftOr;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x03:	// SLO (ind,X)
			tmp = read_byte(adr = read_adr_ind_x());
			ShiftLeftOr;
			write_byte(adr, tmp);
			ENDOP(8);

		case 0x13:	// SLO (ind),Y
			tmp = read_byte(adr = read_adr_ind_y());
			ShiftLeftOr;
			write_byte(adr, tmp);
			ENDOP(8);


		// ROL/AND group
#define RoLeftAnd \
	tmp2 = tmp & 0x80; \
	tmp = c_flag ? (tmp << 1) | 0x01 : tmp << 1; \
	set_nz(a &= tmp); \
	c_flag = tmp2;

		case 0x27:	// RLA zero
			tmp = read_zp(adr = read_adr_zero());
			RoLeftAnd;
			write_zp(adr, tmp);
			ENDOP(5);

		case 0x37:	// RLA zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			RoLeftAnd;
			write_zp(adr, tmp);
			ENDOP(6);

		case 0x2f:	// RLA abs
			tmp = read_byte(adr = read_adr_abs());
			RoLeftAnd;
			write_byte(adr, tmp);
			ENDOP(6);

		case 0x3f:	// RLA abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			RoLeftAnd;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x3b:	// RLA abs,Y
			tmp = read_byte(adr = read_adr_abs_y());
			RoLeftAnd;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x23:	// RLA (ind,X)
			tmp = read_byte(adr = read_adr_ind_x());
			RoLeftAnd;
			write_byte(adr, tmp);
			ENDOP(8);

		case 0x33:	// RLA (ind),Y
			tmp = read_byte(adr = read_adr_ind_y());
			RoLeftAnd;
			write_byte(adr, tmp);
			ENDOP(8);


		// LSR/EOR group
#define ShiftRightEor \
	c_flag = tmp & 0x01; \
	tmp >>= 1; \
	set_nz(a ^= tmp);

		case 0x47:	// SRE zero
			tmp = read_zp(adr = read_adr_zero());
			ShiftRightEor;
			write_zp(adr, tmp);
			ENDOP(5);

		case 0x57:	// SRE zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			ShiftRightEor;
			write_zp(adr, tmp);
			ENDOP(6);

		case 0x4f:	// SRE abs
			tmp = read_byte(adr = read_adr_abs());
			ShiftRightEor;
			write_byte(adr, tmp);
			ENDOP(6);

		case 0x5f:	// SRE abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			ShiftRightEor;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x5b:	// SRE abs,Y
			tmp = read_byte(adr = read_adr_abs_y());
			ShiftRightEor;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x43:	// SRE (ind,X)
			tmp = read_byte(adr = read_adr_ind_x());
			ShiftRightEor;
			write_byte(adr, tmp);
			ENDOP(8);

		case 0x53:	// SRE (ind),Y
			tmp = read_byte(adr = read_adr_ind_y());
			ShiftRightEor;
			write_byte(adr, tmp);
			ENDOP(8);


		// ROR/ADC group
#define RoRightAdc \
	tmp2 = tmp & 0x01; \
	tmp = c_flag ? (tmp >> 1) | 0x80 : tmp >> 1; \
	c_flag = tmp2; \
	do_adc(tmp);

		case 0x67:	// RRA zero
			tmp = read_zp(adr = read_adr_zero());
			RoRightAdc;
			write_zp(adr, tmp);
			ENDOP(5);

		case 0x77:	// RRA zero,X
			tmp = read_zp(adr = read_adr_zero_x());
			RoRightAdc;
			write_zp(adr, tmp);
			ENDOP(6);

		case 0x6f:	// RRA abs
			tmp = read_byte(adr = read_adr_abs());
			RoRightAdc;
			write_byte(adr, tmp);
			ENDOP(6);

		case 0x7f:	// RRA abs,X
			tmp = read_byte(adr = read_adr_abs_x());
			RoRightAdc;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x7b:	// RRA abs,Y
			tmp = read_byte(adr = read_adr_abs_y());
			RoRightAdc;
			write_byte(adr, tmp);
			ENDOP(7);

		case 0x63:	// RRA (ind,X)
			tmp = read_byte(adr = read_adr_ind_x());
			RoRightAdc;
			write_byte(adr, tmp);
			ENDOP(8);

		case 0x73:	// RRA (ind),Y
			tmp = read_byte(adr = read_adr_ind_y());
			RoRightAdc;
			write_byte(adr, tmp);
			ENDOP(8);


		// DEC/CMP group
#define DecCompare \
	set_nz(adr = a - tmp); \
	c_flag = adr < 0x100;

		case 0xc7:	// DCP zero
			tmp = read_zp(adr = read_adr_zero()) - 1;
			write_zp(adr, tmp);
			DecCompare;
			ENDOP(5);

		case 0xd7:	// DCP zero,X
			tmp = read_zp(adr = read_adr_zero_x()) - 1;
			write_zp(adr, tmp);
			DecCompare;
			ENDOP(6);

		case 0xcf:	// DCP abs
			tmp = read_byte(adr = read_adr_abs()) - 1;
			write_byte(adr, tmp);
			DecCompare;
			ENDOP(6);

		case 0xdf:	// DCP abs,X
			tmp = read_byte(adr = read_adr_abs_x()) - 1;
			write_byte(adr, tmp);
			DecCompare;
			ENDOP(7);

		case 0xdb:	// DCP abs,Y
			tmp = read_byte(adr = read_adr_abs_y()) - 1;
			write_byte(adr, tmp);
			DecCompare;
			ENDOP(7);

		case 0xc3:	// DCP (ind,X)
			tmp = read_byte(adr = read_adr_ind_x()) - 1;
			write_byte(adr, tmp);
			DecCompare;
			ENDOP(8);

		case 0xd3:	// DCP (ind),Y
			tmp = read_byte(adr = read_adr_ind_y()) - 1;
			write_byte(adr, tmp);
			DecCompare;
			ENDOP(8);


		// INC/SBC group
		case 0xe7:	// ISB zero
			tmp = read_zp(adr = read_adr_zero()) + 1;
			do_sbc(tmp);
			write_zp(adr, tmp);
			ENDOP(5);

		case 0xf7:	// ISB zero,X
			tmp = read_zp(adr = read_adr_zero_x()) + 1;
			do_sbc(tmp);
			write_zp(adr, tmp);
			ENDOP(6);

		case 0xef:	// ISB abs
			tmp = read_byte(adr = read_adr_abs()) + 1;
			do_sbc(tmp);
			write_byte(adr, tmp);
			ENDOP(6);

		case 0xff:	// ISB abs,X
			tmp = read_byte(adr = read_adr_abs_x()) + 1;
			do_sbc(tmp);
			write_byte(adr, tmp);
			ENDOP(7);

		case 0xfb:	// ISB abs,Y
			tmp = read_byte(adr = read_adr_abs_y()) + 1;
			do_sbc(tmp);
			write_byte(adr, tmp);
			ENDOP(7);

		case 0xe3:	// ISB (ind,X)
			tmp = read_byte(adr = read_adr_ind_x()) + 1;
			do_sbc(tmp);
			write_byte(adr, tmp);
			ENDOP(8);

		case 0xf3:	// ISB (ind),Y
			tmp = read_byte(adr = read_adr_ind_y()) + 1;
			do_sbc(tmp);
			write_byte(adr, tmp);
			ENDOP(8);


		// Complex functions
		case 0x0b:	// ANC #imm
		case 0x2b:
			set_nz(a &= read_byte_imm());
			c_flag = n_flag & 0x80;
			ENDOP(2);

		case 0x4b:	// ASR #imm
			a &= read_byte_imm();
			c_flag = a & 0x01;
			set_nz(a >>= 1);
			ENDOP(2);

		case 0x6b:	// ARR #imm
			tmp2 = read_byte_imm() & a;
			a = (c_flag ? (tmp2 >> 1) | 0x80 : tmp2 >> 1);
			if (!d_flag) {
				set_nz(a);
				c_flag = a & 0x40;
				v_flag = (a & 0x40) ^ ((a & 0x20) << 1);
			} else {
				n_flag = c_flag ? 0x80 : 0;
				z_flag = a;
				v_flag = (tmp2 ^ a) & 0x40;
				if ((tmp2 & 0x0f) + (tmp2 & 0x01) > 5) {
					a = (a & 0xf0) | ((a + 6) & 0x0f);
				}
				if ((c_flag = ((tmp2 + (tmp2 & 0x10)) & 0x1f0) > 0x50) != 0) {
					a += 0x60;
				}
			}
			ENDOP(2);

		case 0x8b:	// ANE #imm
			set_nz(a = read_byte_imm() & x & (a | 0xee));
			ENDOP(2);

		case 0x93:	// SHA (ind),Y
			tmp2 = read_zp(read_byte(pc) + 1);
			adr = read_adr_ind_y();
 			if ((adr & 0xff) < y) {	// Page crossed?
				adr &= ((a & x) << 8) | 0xff;
			}
			write_byte(adr, a & x & (tmp2 + 1));
			ENDOP(6);

		case 0x9b:	// SHS abs,Y
			tmp2 = read_byte(pc + 1);
			adr = read_adr_abs_y();
 			if ((adr & 0xff) < y) {	// Page crossed?
				adr &= ((a & x) << 8) | 0xff;
			}
			write_byte(adr, a & x & (tmp2 + 1));
			sp = a & x;
			ENDOP(5);

		case 0x9c:	// SHY abs,X
			tmp2 = read_byte(pc + 1);
			adr = read_adr_abs_x();
 			if ((adr & 0xff) < x) {	// Page crossed?
				adr &= (y << 8) | 0xff;
			}
			write_byte(adr, y & (tmp2 + 1));
			ENDOP(5);

		case 0x9e:	// SHX abs,Y
			tmp2 = read_byte(pc + 1);
			adr = read_adr_abs_y();
 			if ((adr & 0xff) < y) {	// Page crossed?
				adr &= (x << 8) | 0xff;
			}
			write_byte(adr, x & (tmp2 + 1));
			ENDOP(5);

		case 0x9f:	// SHA abs,Y
			tmp2 = read_byte(pc + 1);
			adr = read_adr_abs_y();
 			if ((adr & 0xff) < y) {	// Page crossed?
				adr &= ((a & x) << 8) | 0xff;
			}
			write_byte(adr, a & x & (tmp2+1));
			ENDOP(5);

		case 0xab:	// LXA #imm
			set_nz(a = x = (a | 0xee) & read_byte_imm());
			ENDOP(2);

		case 0xbb:	// LAS abs,Y
			set_nz(a = x = sp = read_byte_abs_y() & sp);
			ENDOP(4);

		case 0xcb:	// SBX #imm
			x &= a;
			adr = x - read_byte_imm();
			c_flag = adr < 0x100;
			set_nz(x = adr);
			ENDOP(2);

		case 0x02:
		case 0x12:
		case 0x22:
		case 0x32:
		case 0x42:
		case 0x52:
		case 0x62:
		case 0x72:
		case 0x92:
		case 0xb2:
		case 0xd2:
			illegal_op(pc - 1);
			ENDOP(2);

		case 0xf2: {	// the plugin's own code, if it has any here (c64.h's cpu_trap)
			cpu_regs_t r = {a, x, y, sp, n_flag, z_flag, v_flag, d_flag, i_flag, c_flag, pc};
			const int took = cpu_trap ? cpu_trap(&r, pc - 1) : 0;
			if (took == 0) {
				illegal_op(pc - 1);
				ENDOP(2);
			}
			if (took == CPU_TRAP_SEI) {
				i_flag = true;
				ENDOP(2);
			}
			a = r.a; x = r.x; y = r.y; sp = r.sp;
			n_flag = r.n; z_flag = r.z;
			v_flag = r.v; d_flag = r.d; i_flag = r.i; c_flag = r.c;
			pc = r.pc;
			ENDOP(took);
		}
		}
	}

	s_a = a; s_x = x; s_y = y; s_sp = sp;
	s_pc = pc;
	s_n_flag = n_flag; s_z_flag = z_flag;
	s_v_flag = v_flag; s_d_flag = d_flag; s_i_flag = i_flag; s_c_flag = c_flag;
	return last_cycles;
}
