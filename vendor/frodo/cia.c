/*
 *  cia.c - 6526 emulation (line based)
 *
 *  Frodo Copyright (C) Christian Bauer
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
 *  - cia_emulate_line() is called for every emulated raster line. It counts
 *    down the timers and triggers interrupts if necessary.
 *  - The TOD clocks are counted by cia_count_tod() in the VBlank, so the
 *    input frequency is 50Hz.
 *  - cia1_key_matrix and cia1_rev_matrix have one bit for each key on the
 *    C64 keyboard (0: key pressed, 1: key released). key_matrix is for
 *    normal polling (PRA->PRB), rev_matrix for reversed polling (PRB->PRA).
 *  - The SDR interrupt is faked.
 *
 * Here: no disk drive, so the serial bus reads back only what the C64
 * itself drives.
 */
#include "c64.h"

typedef struct {
	uint16_t counter;
	uint16_t latch;
	bool pb_toggle;
} cia_timer_t;

typedef struct {
	uint8_t pra, prb, ddra, ddrb;
	uint8_t tod_10ths, tod_sec, tod_min, tod_hr;	// TOD counter
	uint8_t ltc_10ths, ltc_sec, ltc_min, ltc_hr;	// TOD latch
	uint8_t alm_10ths, alm_sec, alm_min, alm_hr;	// TOD alarm
	uint8_t sdr, icr, cra, crb;
	uint8_t int_mask;
	cia_timer_t ta, tb;
	unsigned tod_counter;
	bool tod_halted, tod_latched, tod_alarm;
	uint8_t pa_in, pb_in;
	bool nmi;									// CIA 2: its interrupt is the NMI
} cia_t;

static cia_t cia1, cia2;

uint8_t cia1_key_matrix[8];
uint8_t cia1_rev_matrix[8];
uint8_t cia1_joystick1, cia1_joystick2;
static uint8_t prev_lp;			// CIA 1: last LP line (bit 4)
static uint8_t iec_lines;		// CIA 2: DATA, CLK, ATN as the C64 drives them

static inline uint8_t pa_out(const cia_t *c) { return c->pra | ~c->ddra; }
static inline uint8_t pb_out(const cia_t *c) { return c->prb | ~c->ddrb; }

static inline void trigger_irq(cia_t *c)
{
	if (c->nmi) cpu_trigger_nmi();
	else cpu_trigger_cia_irq();
}

static inline void clear_irq(cia_t *c)
{
	if (c->nmi) cpu_clear_nmi();
	else cpu_clear_cia_irq();
}

static inline void set_int_flag(cia_t *c, uint8_t flag)
{
	c->icr |= flag;
	if (c->int_mask & flag) {
		c->icr |= 0x80;
		trigger_irq(c);
	}
}

static void check_tod_alarm(cia_t *c)
{
	bool alarm_match = (c->tod_10ths == c->alm_10ths && c->tod_sec == c->alm_sec &&
	                    c->tod_min == c->alm_min && c->tod_hr == c->alm_hr);
	if (alarm_match && !c->tod_alarm)
		set_int_flag(c, 4);
	c->tod_alarm = alarm_match;
}

static void reset_one(cia_t *c)
{
	bool nmi = c->nmi;
	*c = (cia_t){ 0 };
	c->nmi = nmi;
	c->tod_hr = 1;
	c->ltc_hr = 1;
	c->ta.latch = c->tb.latch = 0xffff;
	c->tod_halted = true;
}

void cia_init(void)
{
	cia1.nmi = false;
	cia2.nmi = true;
	cia_reset();
}

void cia_reset(void)
{
	reset_one(&cia1);
	reset_one(&cia2);
	for (int i = 0; i < 8; i++)
		cia1_key_matrix[i] = cia1_rev_matrix[i] = 0xff;
	cia1_joystick1 = cia1_joystick2 = 0xff;
	prev_lp = 0x10;
	vic_changed_va(0);
	iec_lines = 0x38;	// DATA, CLK, ATN high
}

static uint8_t read_register(cia_t *c, uint8_t reg)
{
	switch (reg) {
		case 0: return (c->pra & c->ddra) | (c->pa_in & ~c->ddra);
		case 1: return (c->prb & c->ddrb) | (c->pb_in & ~c->ddrb);
		case 2: return c->ddra;
		case 3: return c->ddrb;
		case 4: return c->ta.counter & 0xff;
		case 5: return c->ta.counter >> 8;
		case 6: return c->tb.counter & 0xff;
		case 7: return c->tb.counter >> 8;
		case 8: {
			uint8_t ret = c->tod_latched ? c->ltc_10ths : c->tod_10ths;
			c->tod_latched = false;
			return ret;
		}
		case 9: return c->tod_latched ? c->ltc_sec : c->tod_sec;
		case 10: return c->tod_latched ? c->ltc_min : c->tod_min;
		case 11:
			if (!c->tod_latched) {
				c->ltc_10ths = c->tod_10ths;
				c->ltc_sec = c->tod_sec;
				c->ltc_min = c->tod_min;
				c->ltc_hr = c->tod_hr;
				c->tod_latched = true;
			}
			return c->ltc_hr;
		case 12: return c->sdr;
		case 13: {
			uint8_t ret = c->icr;
			c->icr = 0;
			clear_irq(c);
			return ret;
		}
		case 14: return c->cra;
		case 15: return c->crb;
		default: return 0;
	}
}

static void write_register(cia_t *c, uint8_t reg, uint8_t byte)
{
	switch (reg) {
		case 0: c->pra = byte; break;
		case 1: c->prb = byte; break;
		case 2: c->ddra = byte; break;
		case 3: c->ddrb = byte; break;
		case 4: c->ta.latch = (c->ta.latch & 0xff00) | byte; break;
		case 5:
			c->ta.latch = (c->ta.latch & 0xff) | (byte << 8);
			if (!(c->cra & 1))			// timer stopped: load it now
				c->ta.counter = c->ta.latch;
			break;
		case 6: c->tb.latch = (c->tb.latch & 0xff00) | byte; break;
		case 7:
			c->tb.latch = (c->tb.latch & 0xff) | (byte << 8);
			if (!(c->crb & 1))
				c->tb.counter = c->tb.latch;
			break;
		case 8:
			byte &= 0x0f;
			if (c->crb & 0x80) {
				c->alm_10ths = byte;
			} else {
				c->tod_10ths = byte;
				c->tod_halted = false;
			}
			check_tod_alarm(c);
			break;
		case 9:
			byte &= 0x7f;
			if (c->crb & 0x80) c->alm_sec = byte;
			else c->tod_sec = byte;
			check_tod_alarm(c);
			break;
		case 10:
			byte &= 0x7f;
			if (c->crb & 0x80) c->alm_min = byte;
			else c->tod_min = byte;
			check_tod_alarm(c);
			break;
		case 11:
			byte &= 0x9f;
			if ((byte & 0x1f) == 0x12)
				byte ^= 0x80;	// invert AM/PM if hours = 12
			if (c->crb & 0x80) {
				c->alm_hr = byte;
			} else {
				c->tod_hr = byte;
				c->tod_halted = true;
				c->tod_counter = 0;
			}
			check_tod_alarm(c);
			break;
		case 12:
			c->sdr = byte;
			set_int_flag(c, 8);	// fake SDR interrupt for programs that need it
			break;
		case 13:
			if (PREF_CIA_IRQ_HACK)
				c->icr = 0;
			if (byte & 0x80) {
				c->int_mask |= byte & 0x1f;
				if (c->icr & c->int_mask) {	// trigger if pending
					c->icr |= 0x80;
					trigger_irq(c);
				}
			} else {
				c->int_mask &= ~byte;
			}
			break;
		case 14:
			if ((c->cra & 1) == 0 && (byte & 1) != 0)
				c->ta.pb_toggle = true;
			c->cra = byte;
			if (c->cra & 0x10) {		// force load
				c->cra &= ~0x10;
				c->ta.counter = c->ta.latch;
			}
			break;
		case 15:
			if ((c->crb & 1) == 0 && (byte & 1) != 0)
				c->tb.pb_toggle = true;
			c->crb = byte;
			if (c->crb & 0x10) {
				c->crb &= ~0x10;
				c->tb.counter = c->tb.latch;
			}
			break;
	}
}

uint8_t C64_HOT cia1_read(uint8_t reg)
{
	switch (reg) {
		case 0: {	// port A: keyboard and joysticks
			uint8_t ret = pa_out(&cia1), tst = pb_out(&cia1) & cia1_joystick1;
			for (int i = 0; i < 8; i++)
				if (!(tst & (1 << i))) ret &= cia1_rev_matrix[i];	// AND all active columns
			return ret & cia1_joystick2;
		}
		case 1: {	// port B: keyboard and joysticks
			uint8_t ret = ~cia1.ddrb, tst = pa_out(&cia1) & cia1_joystick2;
			for (int i = 0; i < 8; i++)
				if (!(tst & (1 << i))) ret &= cia1_key_matrix[i];	// AND all active rows
			return (ret | (cia1.prb & cia1.ddrb)) & cia1_joystick1;
		}
		default:
			return read_register(&cia1, reg);
	}
}

void C64_HOT cia1_write(uint8_t reg, uint8_t byte)
{
	write_register(&cia1, reg, byte);
	if (reg == 1 || reg == 3) {	// port B: the VIC's light pen input
		uint8_t new_lp = pb_out(&cia1) & 0x10;
		if (new_lp != prev_lp) {
			vic_trigger_lightpen();
			prev_lp = new_lp;
		}
	}
}

uint8_t (*cia2_bus)(void);

uint8_t C64_HOT cia2_read(uint8_t reg)
{
	if (reg == 0) {		// port A: the serial bus (no drive: what the C64 drives)
		cia2.pa_in = ((iec_lines & 0x30) << 2) | 0x3f;
		if (cia2_bus) cia2.pa_in &= cia2_bus() | 0x3f;
	}
	else if (reg == 1)	// port B: the user port
		cia2.pb_in = 0xff;
	return read_register(&cia2, reg);
}

void C64_HOT cia2_write(uint8_t reg, uint8_t byte)
{
	write_register(&cia2, reg, byte);
	if (reg == 0 || reg == 2) {	// port A: VIC bank and serial bus
		uint8_t inv_out = ~pa_out(&cia2);
		vic_changed_va(inv_out & 3);
		iec_lines = inv_out & 0x38;
	}
}

// A timer counting Phi2 through a line: true if it ran out. It goes round
// in latch + 1 cycles, and what's left of the line after it ran out counts
// towards the next time (Frodo started it again at the line's end, so a
// timer's period came out as whole lines: samples and tunes played by one
// were slow). *late: the cycle of the line it first ran out at.
static inline bool timer_line(cia_timer_t *t, int cycles, bool one_shot, uint8_t *late)
{
	const int over = cycles - 1 - t->counter;
	if (__builtin_expect(over < 0, 1)) {
		t->counter -= cycles;
		return false;
	}
	*late = (uint8_t)(cycles - over);
	if (one_shot || over == 0) t->counter = t->latch;
	else t->counter = over <= t->latch ? t->latch - over : t->latch - over % (t->latch + 1);
	return true;
}

static inline void emulate_one(cia_t *c, int cycles, uint8_t *late)
{
	if ((c->cra & 0x21) == 0x01) {		// counting Phi2 and started?
		if (timer_line(&c->ta, cycles, c->cra & 8, late)) {		// underflow
			if (c->cra & 8)				// one-shot: stop
				c->cra &= ~1;
			set_int_flag(c, 1);
			if ((c->crb & 0x41) == 0x41) {	// timer B counting timer A's underflows
				if (c->tb.counter-- == 0) goto tb_underflow;
			}
		}
	}
	if ((c->crb & 0x61) == 0x01) {		// counting Phi2 and started?
		if (timer_line(&c->tb, cycles, c->crb & 8, late)) {
			goto tb_reloaded;
tb_underflow:
			c->tb.counter = c->tb.latch;
tb_reloaded:
			if (c->crb & 8)
				c->crb &= ~1;
			set_int_flag(c, 2);
		}
	}
}

void C64_HOT cia_emulate_line(int cycles)
{
	emulate_one(&cia1, cycles, &cia_late[0]);
	emulate_one(&cia2, cycles, &cia_late[1]);
}

static void count_tod(cia_t *c)
{
	if (c->tod_halted)
		return;

	// 50 or 60 Hz input to tenths of seconds
	unsigned tod_compare = (c->cra & 0x80) ? 4 : 5;
	if (c->tod_counter != tod_compare) {
		++c->tod_counter;
		if (c->tod_counter > 5)
			c->tod_counter = 0;
		return;
	}
	c->tod_counter = 0;

	uint8_t lo, hi;
	c->tod_10ths = (c->tod_10ths + 1) & 0x0f;
	if (c->tod_10ths == 10) {
		c->tod_10ths = 0;
		lo = (c->tod_sec + 1) & 0x0f;
		hi = c->tod_sec >> 4;
		if (lo == 10) {
			lo = 0;
			hi = (hi + 1) & 0x07;
		}
		if (hi == 6) {
			c->tod_sec = 0;
			lo = (c->tod_min + 1) & 0x0f;
			hi = c->tod_min >> 4;
			if (lo == 10) {
				lo = 0;
				hi = (hi + 1) & 0x07;
			}
			if (hi == 6) {
				c->tod_min = 0;
				lo = (c->tod_hr + 1) & 0x0f;
				hi = (c->tod_hr >> 4) & 1;
				if (((hi << 4) | lo) == 10) {
					lo = 0;
					hi = (hi + 1) & 1;
				}
				c->tod_hr = (c->tod_hr & 0x80) | (hi << 4) | lo;
				if ((c->tod_hr & 0x1f) == 0x13) {
					c->tod_hr = (c->tod_hr & 0x80) | 1;	// 1 follows 12
				} else if ((c->tod_hr & 0x1f) == 0x12) {
					c->tod_hr ^= 0x80;					// AM/PM at 12
				}
			} else {
				c->tod_min = (hi << 4) | lo;
			}
		} else {
			c->tod_sec = (hi << 4) | lo;
		}
	}
	check_tod_alarm(c);
}

void cia_count_tod(void)
{
	count_tod(&cia1);
	count_tod(&cia2);
}
