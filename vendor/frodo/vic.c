/*
 *  vic.c - 6569R5 emulation (line based)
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
 *  - vic_emulate_line() is called for every emulated raster line. It
 *    computes one pixel row of the graphics according to the current VIC
 *    register settings and returns the number of cycles available for the
 *    CPU in that line.
 *  - The sprite-graphics priority handling and collision detection is done
 *    in a bit-oriented way with masks: the foreground/background pixel mask
 *    for the graphics is kept in fore_mask_buf[]. Multicolour sprites are
 *    turned into two bit masks. Sprite-sprite priority and collisions use
 *    the byte array spr_coll_buf[].
 *
 * Incompatibilities (Frodo's):
 *  - Raster effects made by changing VIC registers in the middle of a
 *    raster line can't be emulated
 *  - Sprite collisions are only detected within the visible screen area
 *  - The IRQ is cleared on every write to the flag register (a hack for the
 *    6510's read-modify-write instructions, which write the old value first)
 *
 * Here: only the 200 lines of the display window are drawn (the plugin
 * shows no border), into one line buffer that vic_line_out() gets; pens are
 * the C64's colour numbers 0-15.
 */
#include <string.h>
#include "c64.h"

#define FIRST_DMA_LINE 0x30u
#define LAST_DMA_LINE  0xf7u
#define ROW25_YSTART 0x33
#define ROW25_YSTOP  0xfb
#define ROW24_YSTART 0x37
#define ROW24_YSTOP  0xf7
#define COL40_XSTART 0x20
#define COL40_XSTOP  0x160
#define COL38_XSTART 0x27
#define COL38_XSTOP  0x157

static const uint16_t ExpTable[256] = {
	0x0000, 0x0003, 0x000C, 0x000F, 0x0030, 0x0033, 0x003C, 0x003F,
	0x00C0, 0x00C3, 0x00CC, 0x00CF, 0x00F0, 0x00F3, 0x00FC, 0x00FF,
	0x0300, 0x0303, 0x030C, 0x030F, 0x0330, 0x0333, 0x033C, 0x033F,
	0x03C0, 0x03C3, 0x03CC, 0x03CF, 0x03F0, 0x03F3, 0x03FC, 0x03FF,
	0x0C00, 0x0C03, 0x0C0C, 0x0C0F, 0x0C30, 0x0C33, 0x0C3C, 0x0C3F,
	0x0CC0, 0x0CC3, 0x0CCC, 0x0CCF, 0x0CF0, 0x0CF3, 0x0CFC, 0x0CFF,
	0x0F00, 0x0F03, 0x0F0C, 0x0F0F, 0x0F30, 0x0F33, 0x0F3C, 0x0F3F,
	0x0FC0, 0x0FC3, 0x0FCC, 0x0FCF, 0x0FF0, 0x0FF3, 0x0FFC, 0x0FFF,
	0x3000, 0x3003, 0x300C, 0x300F, 0x3030, 0x3033, 0x303C, 0x303F,
	0x30C0, 0x30C3, 0x30CC, 0x30CF, 0x30F0, 0x30F3, 0x30FC, 0x30FF,
	0x3300, 0x3303, 0x330C, 0x330F, 0x3330, 0x3333, 0x333C, 0x333F,
	0x33C0, 0x33C3, 0x33CC, 0x33CF, 0x33F0, 0x33F3, 0x33FC, 0x33FF,
	0x3C00, 0x3C03, 0x3C0C, 0x3C0F, 0x3C30, 0x3C33, 0x3C3C, 0x3C3F,
	0x3CC0, 0x3CC3, 0x3CCC, 0x3CCF, 0x3CF0, 0x3CF3, 0x3CFC, 0x3CFF,
	0x3F00, 0x3F03, 0x3F0C, 0x3F0F, 0x3F30, 0x3F33, 0x3F3C, 0x3F3F,
	0x3FC0, 0x3FC3, 0x3FCC, 0x3FCF, 0x3FF0, 0x3FF3, 0x3FFC, 0x3FFF,
	0xC000, 0xC003, 0xC00C, 0xC00F, 0xC030, 0xC033, 0xC03C, 0xC03F,
	0xC0C0, 0xC0C3, 0xC0CC, 0xC0CF, 0xC0F0, 0xC0F3, 0xC0FC, 0xC0FF,
	0xC300, 0xC303, 0xC30C, 0xC30F, 0xC330, 0xC333, 0xC33C, 0xC33F,
	0xC3C0, 0xC3C3, 0xC3CC, 0xC3CF, 0xC3F0, 0xC3F3, 0xC3FC, 0xC3FF,
	0xCC00, 0xCC03, 0xCC0C, 0xCC0F, 0xCC30, 0xCC33, 0xCC3C, 0xCC3F,
	0xCCC0, 0xCCC3, 0xCCCC, 0xCCCF, 0xCCF0, 0xCCF3, 0xCCFC, 0xCCFF,
	0xCF00, 0xCF03, 0xCF0C, 0xCF0F, 0xCF30, 0xCF33, 0xCF3C, 0xCF3F,
	0xCFC0, 0xCFC3, 0xCFCC, 0xCFCF, 0xCFF0, 0xCFF3, 0xCFFC, 0xCFFF,
	0xF000, 0xF003, 0xF00C, 0xF00F, 0xF030, 0xF033, 0xF03C, 0xF03F,
	0xF0C0, 0xF0C3, 0xF0CC, 0xF0CF, 0xF0F0, 0xF0F3, 0xF0FC, 0xF0FF,
	0xF300, 0xF303, 0xF30C, 0xF30F, 0xF330, 0xF333, 0xF33C, 0xF33F,
	0xF3C0, 0xF3C3, 0xF3CC, 0xF3CF, 0xF3F0, 0xF3F3, 0xF3FC, 0xF3FF,
	0xFC00, 0xFC03, 0xFC0C, 0xFC0F, 0xFC30, 0xFC33, 0xFC3C, 0xFC3F,
	0xFCC0, 0xFCC3, 0xFCCC, 0xFCCF, 0xFCF0, 0xFCF3, 0xFCFC, 0xFCFF,
	0xFF00, 0xFF03, 0xFF0C, 0xFF0F, 0xFF30, 0xFF33, 0xFF3C, 0xFF3F,
	0xFFC0, 0xFFC3, 0xFFCC, 0xFFCF, 0xFFF0, 0xFFF3, 0xFFFC, 0xFFFF
};

static const uint16_t MultiExpTable[256] = {
	0x0000, 0x0005, 0x000A, 0x000F, 0x0050, 0x0055, 0x005A, 0x005F,
	0x00A0, 0x00A5, 0x00AA, 0x00AF, 0x00F0, 0x00F5, 0x00FA, 0x00FF,
	0x0500, 0x0505, 0x050A, 0x050F, 0x0550, 0x0555, 0x055A, 0x055F,
	0x05A0, 0x05A5, 0x05AA, 0x05AF, 0x05F0, 0x05F5, 0x05FA, 0x05FF,
	0x0A00, 0x0A05, 0x0A0A, 0x0A0F, 0x0A50, 0x0A55, 0x0A5A, 0x0A5F,
	0x0AA0, 0x0AA5, 0x0AAA, 0x0AAF, 0x0AF0, 0x0AF5, 0x0AFA, 0x0AFF,
	0x0F00, 0x0F05, 0x0F0A, 0x0F0F, 0x0F50, 0x0F55, 0x0F5A, 0x0F5F,
	0x0FA0, 0x0FA5, 0x0FAA, 0x0FAF, 0x0FF0, 0x0FF5, 0x0FFA, 0x0FFF,
	0x5000, 0x5005, 0x500A, 0x500F, 0x5050, 0x5055, 0x505A, 0x505F,
	0x50A0, 0x50A5, 0x50AA, 0x50AF, 0x50F0, 0x50F5, 0x50FA, 0x50FF,
	0x5500, 0x5505, 0x550A, 0x550F, 0x5550, 0x5555, 0x555A, 0x555F,
	0x55A0, 0x55A5, 0x55AA, 0x55AF, 0x55F0, 0x55F5, 0x55FA, 0x55FF,
	0x5A00, 0x5A05, 0x5A0A, 0x5A0F, 0x5A50, 0x5A55, 0x5A5A, 0x5A5F,
	0x5AA0, 0x5AA5, 0x5AAA, 0x5AAF, 0x5AF0, 0x5AF5, 0x5AFA, 0x5AFF,
	0x5F00, 0x5F05, 0x5F0A, 0x5F0F, 0x5F50, 0x5F55, 0x5F5A, 0x5F5F,
	0x5FA0, 0x5FA5, 0x5FAA, 0x5FAF, 0x5FF0, 0x5FF5, 0x5FFA, 0x5FFF,
	0xA000, 0xA005, 0xA00A, 0xA00F, 0xA050, 0xA055, 0xA05A, 0xA05F,
	0xA0A0, 0xA0A5, 0xA0AA, 0xA0AF, 0xA0F0, 0xA0F5, 0xA0FA, 0xA0FF,
	0xA500, 0xA505, 0xA50A, 0xA50F, 0xA550, 0xA555, 0xA55A, 0xA55F,
	0xA5A0, 0xA5A5, 0xA5AA, 0xA5AF, 0xA5F0, 0xA5F5, 0xA5FA, 0xA5FF,
	0xAA00, 0xAA05, 0xAA0A, 0xAA0F, 0xAA50, 0xAA55, 0xAA5A, 0xAA5F,
	0xAAA0, 0xAAA5, 0xAAAA, 0xAAAF, 0xAAF0, 0xAAF5, 0xAAFA, 0xAAFF,
	0xAF00, 0xAF05, 0xAF0A, 0xAF0F, 0xAF50, 0xAF55, 0xAF5A, 0xAF5F,
	0xAFA0, 0xAFA5, 0xAFAA, 0xAFAF, 0xAFF0, 0xAFF5, 0xAFFA, 0xAFFF,
	0xF000, 0xF005, 0xF00A, 0xF00F, 0xF050, 0xF055, 0xF05A, 0xF05F,
	0xF0A0, 0xF0A5, 0xF0AA, 0xF0AF, 0xF0F0, 0xF0F5, 0xF0FA, 0xF0FF,
	0xF500, 0xF505, 0xF50A, 0xF50F, 0xF550, 0xF555, 0xF55A, 0xF55F,
	0xF5A0, 0xF5A5, 0xF5AA, 0xF5AF, 0xF5F0, 0xF5F5, 0xF5FA, 0xF5FF,
	0xFA00, 0xFA05, 0xFA0A, 0xFA0F, 0xFA50, 0xFA55, 0xFA5A, 0xFA5F,
	0xFAA0, 0xFAA5, 0xFAAA, 0xFAAF, 0xFAF0, 0xFAF5, 0xFAFA, 0xFAFF,
	0xFF00, 0xFF05, 0xFF0A, 0xFF0F, 0xFF50, 0xFF55, 0xFF5A, 0xFF5F,
	0xFFA0, 0xFFA5, 0xFFAA, 0xFFAF, 0xFFF0, 0xFFF5, 0xFFFA, 0xFFFF
};

// ---- the chip's state --------------------------------------------------------------------
static uint16_t mx[8];					// VIC registers
static uint8_t my[8];
static uint8_t mx8;
static uint8_t ctrl1, ctrl2;
static uint8_t lpx, lpy;
static uint8_t me, mxe, mye, mdp, mmc;
static uint8_t vbase;
static uint8_t irq_flag, irq_mask;
static uint8_t clx_spr, clx_bgr;
static uint8_t ec, bxc[4], mm0, mm1;	// border, backgrounds 0-3, sprite multicolours
static uint8_t sc[8];

static uint8_t matrix_line[40];			// video line, read in Bad Lines
static uint8_t color_line[40];			// colour line, read in Bad Lines
static uint16_t raster_y;				// current raster line
static uint16_t irq_raster;				// interrupt raster line
static uint16_t dy_start, dy_stop;		// for the border logic
static uint16_t rc;						// row counter
static uint16_t vc;						// video counter
static uint16_t vc_base;				// video counter base
static uint8_t x_scroll, y_scroll;
static uint16_t cia_vabase;				// CIA VA14/15 video base
static uint16_t mc[8];					// sprite data counters
static unsigned display_idx;			// display mode

static uint32_t line_buf[(DISPLAY_X + 64) / 4];			// the line's pens (word aligned)
static uint8_t spr_coll_buf[0x1f8];						// sprite-sprite collisions and priorities
static uint8_t fore_mask_buf[(0x200 + 48) / 8 + 8];		// foreground mask (sprites under the left border too)

static bool display_state;				// true: display state, false: idle state
static bool border_on;					// upper/lower border on
static bool bad_lines_enabled;
static bool lp_triggered;

static uint8_t ec_color, mm0_color, mm1_color;
static uint8_t spr_color[8];
static bool border_40_col;
static uint8_t sprite_on;				// 8 flags: sprite display/DMA active
static const uint8_t *matrix_base;
static const uint8_t *char_base;
static const uint8_t *bitmap_base;

// nibble -> 4 bytes of 0xff where its bits are set (leftmost pixel first)
static uint32_t nib_mask[16];
#define SPREAD(c) ((uint32_t)(c) * 0x01010101u)

static inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

// eight hires pixels of byte d: fg where a bit is set
static inline void hires8(uint8_t *p, uint8_t fg, uint8_t bg, uint8_t d)
{
	uint32_t b = SPREAD(bg), x = SPREAD(fg) ^ b;
	put32(p, b ^ (x & nib_mask[d >> 4]));
	put32(p + 4, b ^ (x & nib_mask[d & 15]));
}

// four double-wide multicolour pixels of byte d from l[4] (each a pen twice)
static inline void multi8(uint8_t *p, const uint16_t *l, uint8_t d)
{
	put32(p, l[d >> 6] | (uint32_t)l[(d >> 4) & 3] << 16);
	put32(p + 4, l[(d >> 2) & 3] | (uint32_t)l[d & 3] << 16);
}

static inline const uint8_t *get_physical(uint16_t adr)
{
	unsigned va = adr | cia_vabase;
	if ((va & 0x7000) == 0x1000) {
		return c64_char + (va & 0x0fff);
	} else {
		return c64_ram + va;
	}
}

void vic_init(void)
{
	for (unsigned n = 0; n < 16; ++n) {
		uint32_t m = 0;
		for (unsigned k = 0; k < 4; ++k)
			if (n & (8 >> k)) m |= 0xffu << (8 * k);
		nib_mask[n] = m;
	}
	matrix_base = char_base = bitmap_base = c64_ram;
	mx8 = 0;
	ctrl1 = ctrl2 = 0;
	lpx = lpy = 0;
	me = mxe = mye = mdp = mmc = 0;
	vbase = irq_flag = irq_mask = 0;
	clx_spr = clx_bgr = 0;
	cia_vabase = 0;
	ec = mm0 = mm1 = 0;
	memset(bxc, 0, sizeof bxc);
	for (unsigned i = 0; i < 8; ++i) {
		mx[i] = my[i] = sc[i] = 0;
		mc[i] = 63;
		spr_color[i] = 0;
	}
	raster_y = 0xffff;
	rc = 7;
	irq_raster = vc = vc_base = x_scroll = y_scroll = 0;
	dy_start = ROW24_YSTART;
	dy_stop = ROW24_YSTOP;
	display_idx = 0;
	display_state = false;
	border_on = false;
	border_40_col = false;
	bad_lines_enabled = false;
	lp_triggered = false;
	sprite_on = 0;
	memset(fore_mask_buf, 0, sizeof fore_mask_buf);
	ec_color = mm0_color = mm1_color = 0;
}

unsigned vic_raster_y(void) { return raster_y; }
uint8_t vic_border_colour(void) { return ec & 15; }
uint8_t vic_background_colour(void) { return bxc[0] & 15; }

static inline void raster_irq(void)
{
	irq_flag |= 0x01;
	if (irq_mask & 0x01) {
		irq_flag |= 0x80;
		cpu_trigger_vic_irq();
	}
}

uint8_t C64_HOT vic_read(uint16_t adr)
{
	switch (adr) {
		case 0x00: case 0x02: case 0x04: case 0x06:
		case 0x08: case 0x0a: case 0x0c: case 0x0e:
			return (uint8_t)mx[adr >> 1];
		case 0x01: case 0x03: case 0x05: case 0x07:
		case 0x09: case 0x0b: case 0x0d: case 0x0f:
			return my[adr >> 1];
		case 0x10: return mx8;
		case 0x11: return (ctrl1 & 0x7f) | ((raster_y & 0x100) >> 1);
		case 0x12: return (uint8_t)raster_y;
		case 0x13: return lpx;
		case 0x14: return lpy;
		case 0x15: return me;
		case 0x16: return ctrl2 | 0xc0;
		case 0x17: return mye;
		case 0x18: return vbase | 0x01;
		case 0x19: return irq_flag | 0x70;
		case 0x1a: return irq_mask | 0xf0;
		case 0x1b: return mdp;
		case 0x1c: return mmc;
		case 0x1d: return mxe;
		case 0x1e: { uint8_t ret = clx_spr; clx_spr = 0; return ret; }	// read and clear
		case 0x1f: { uint8_t ret = clx_bgr; clx_bgr = 0; return ret; }
		case 0x20: return ec | 0xf0;
		case 0x21: case 0x22: case 0x23: case 0x24:
			return bxc[adr - 0x21] | 0xf0;
		case 0x25: return mm0 | 0xf0;
		case 0x26: return mm1 | 0xf0;
		case 0x27: case 0x28: case 0x29: case 0x2a:
		case 0x2b: case 0x2c: case 0x2d: case 0x2e:
			return sc[adr - 0x27] | 0xf0;
		default:
			return 0xff;
	}
}

void C64_HOT vic_write(uint16_t adr, uint8_t byte)
{
	switch (adr) {
		case 0x00: case 0x02: case 0x04: case 0x06:
		case 0x08: case 0x0a: case 0x0c: case 0x0e:
			mx[adr >> 1] = (mx[adr >> 1] & 0xff00) | byte;
			break;
		case 0x10: {
			mx8 = byte;
			for (unsigned i = 0; i < 8; i++) {
				if (mx8 & (1 << i)) mx[i] |= 0x100;
				else mx[i] &= 0xff;
			}
			break;
		}
		case 0x01: case 0x03: case 0x05: case 0x07:
		case 0x09: case 0x0b: case 0x0d: case 0x0f:
			my[adr >> 1] = byte;
			break;
		case 0x11: {	// control register 1
			ctrl1 = byte;
			y_scroll = byte & 7;
			uint16_t new_irq_raster = (irq_raster & 0xff) | ((byte & 0x80) << 1);
			if (irq_raster != new_irq_raster && raster_y == new_irq_raster)
				raster_irq();
			irq_raster = new_irq_raster;
			if (byte & 8) {
				dy_start = ROW25_YSTART;
				dy_stop = ROW25_YSTOP;
			} else {
				dy_start = ROW24_YSTART;
				dy_stop = ROW24_YSTOP;
			}
			display_idx = ((ctrl1 & 0x60) | (ctrl2 & 0x10)) >> 4;
			break;
		}
		case 0x12: {	// raster counter
			uint16_t new_irq_raster = (irq_raster & 0xff00) | byte;
			if (irq_raster != new_irq_raster && raster_y == new_irq_raster)
				raster_irq();
			irq_raster = new_irq_raster;
			break;
		}
		case 0x15: me = byte; break;
		case 0x16:	// control register 2
			ctrl2 = byte;
			x_scroll = byte & 7;
			border_40_col = byte & 8;
			display_idx = ((ctrl1 & 0x60) | (ctrl2 & 0x10)) >> 4;
			break;
		case 0x17: mye = byte; break;
		case 0x18:	// memory pointers
			vbase = byte;
			matrix_base = get_physical((byte & 0xf0) << 6);
			char_base = get_physical((byte & 0x0e) << 10);
			bitmap_base = get_physical((byte & 0x08) << 10);
			break;
		case 0x19:	// IRQ flags
			irq_flag = irq_flag & (~byte & 0x0f);
			cpu_clear_vic_irq();	// clear the interrupt (hack!)
			if (irq_flag & irq_mask)	// master bit if an allowed interrupt is still pending
				irq_flag |= 0x80;
			break;
		case 0x1a:	// IRQ mask
			irq_mask = byte & 0x0f;
			if (irq_flag & irq_mask) {	// trigger if pending and now allowed
				irq_flag |= 0x80;
				cpu_trigger_vic_irq();
			} else {
				irq_flag &= 0x7f;
				cpu_clear_vic_irq();
			}
			break;
		case 0x1b: mdp = byte; break;
		case 0x1c: mmc = byte; break;
		case 0x1d: mxe = byte; break;
		case 0x20: ec = byte; ec_color = byte & 15; break;
		case 0x21: case 0x22: case 0x23: case 0x24:
			bxc[adr - 0x21] = byte & 15;
			break;
		case 0x25: mm0 = byte; mm0_color = byte & 15; break;
		case 0x26: mm1 = byte; mm1_color = byte & 15; break;
		case 0x27: case 0x28: case 0x29: case 0x2a:
		case 0x2b: case 0x2c: case 0x2d: case 0x2e:
			sc[adr - 0x27] = byte;
			spr_color[adr - 0x27] = byte & 15;
			break;
	}
}

void vic_changed_va(uint16_t new_va)
{
	cia_vabase = new_va << 14;
	vic_write(0x18, vbase);	// update the memory pointers
}

void vic_trigger_lightpen(void)
{
	if (!lp_triggered) {	// once a frame
		lp_triggered = true;
		lpx = 0;
		lpy = (uint8_t)raster_y;
		irq_flag |= 0x08;
		if (irq_mask & 0x08) {
			irq_flag |= 0x80;
			cpu_trigger_vic_irq();
		}
	}
}

// ---- drawing a line ----------------------------------------------------------------------
// p: 320 pens; q: character or bitmap data; r: 40 bytes of foreground mask

static void el_std_text(uint8_t *p, const uint8_t *q, uint8_t *r)
{
	uint8_t bg = bxc[0];
	for (unsigned i = 0; i < 40; ++i, p += 8) {
		uint8_t d = r[i] = q[matrix_line[i] << 3];
		hires8(p, color_line[i], bg, d);
	}
}

static void el_mc_text(uint8_t *p, const uint8_t *q, uint8_t *r)
{
	uint16_t l[4];
	l[0] = bxc[0] * 0x0101;
	l[1] = bxc[1] * 0x0101;
	l[2] = bxc[2] * 0x0101;
	for (unsigned i = 0; i < 40; ++i, p += 8) {
		uint8_t d = q[matrix_line[i] << 3];
		uint8_t c = color_line[i];
		if (c & 8) {
			r[i] = (d & 0xaa) | ((d & 0xaa) >> 1);
			l[3] = (c & 7) * 0x0101;
			multi8(p, l, d);
		} else {
			r[i] = d;
			hires8(p, c, bxc[0], d);
		}
	}
}

static void el_std_bitmap(uint8_t *p, const uint8_t *q, uint8_t *r)
{
	for (unsigned i = 0; i < 40; ++i, p += 8, q += 8) {
		uint8_t d = r[i] = *q;
		uint8_t m = matrix_line[i];
		hires8(p, m >> 4, m & 15, d);
	}
}

static void el_mc_bitmap(uint8_t *p, const uint8_t *q, uint8_t *r)
{
	uint16_t l[4];
	l[0] = bxc[0] * 0x0101;
	for (unsigned i = 0; i < 40; ++i, p += 8, q += 8) {
		uint8_t m = matrix_line[i];
		l[1] = (m >> 4) * 0x0101;
		l[2] = (m & 15) * 0x0101;
		l[3] = color_line[i] * 0x0101;
		uint8_t d = *q;
		r[i] = (d & 0xaa) | ((d & 0xaa) >> 1);
		multi8(p, l, d);
	}
}

static void el_ecm_text(uint8_t *p, const uint8_t *q, uint8_t *r)
{
	for (unsigned i = 0; i < 40; ++i, p += 8) {
		uint8_t m = matrix_line[i];
		uint8_t d = r[i] = q[(m & 0x3f) << 3];
		hires8(p, color_line[i], bxc[m >> 6], d);
	}
}

static void el_std_idle(uint8_t *p, uint8_t *r)
{
	uint8_t d = *get_physical(ctrl1 & 0x40 ? 0x39ff : 0x3fff);
	uint32_t b = SPREAD(bxc[0]);
	uint32_t w0 = b & ~nib_mask[d >> 4], w1 = b & ~nib_mask[d & 15];	// black where set
	for (unsigned i = 0; i < 40; ++i, p += 8) {
		put32(p, w0);
		put32(p + 4, w1);
		r[i] = d;
	}
}

static void el_mc_idle(uint8_t *p, uint8_t *r)
{
	uint8_t d = *get_physical(0x3fff);
	uint16_t l[4] = { (uint16_t)(bxc[0] * 0x0101), 0, 0, 0 };
	for (unsigned i = 0; i < 40; ++i, p += 8) {
		multi8(p, l, d);
		r[i] = d;
	}
}

static void el_sprites(uint8_t *chunky_ptr)
{
	unsigned spr_coll = 0, gfx_coll = 0;

	for (unsigned snum = 0; snum < 8; ++snum) {
		uint8_t sbit = 1 << snum;
		if ((sprite_on & sbit) && mx[snum] < DISPLAY_X-32) {
			uint8_t *p = chunky_ptr + mx[snum] + 8;
			uint8_t *q = spr_coll_buf + mx[snum] + 8;

			// sprite data and mask
			const uint8_t *sdatap = get_physical(matrix_base[0x3f8 + snum] << 6 | mc[snum]);
			uint32_t sdata = ((uint32_t)sdatap[0] << 24) | (sdatap[1] << 16) | (sdatap[2] << 8);
			uint8_t color = spr_color[snum];
			unsigned spr_mask_pos = mx[snum] + 8 - x_scroll;	// bit position in fore_mask_buf
			unsigned sshift = spr_mask_pos & 7;
			uint8_t *fmbp = fore_mask_buf + (spr_mask_pos / 8);
			uint32_t fore_mask = ((uint32_t)fmbp[0] << 24) | (fmbp[1] << 16) | (fmbp[2] << 8) | (fmbp[3] << 0);
			fore_mask = (fore_mask << sshift) | (fmbp[4] >> (8-sshift));

			if (mxe & sbit) {		// X-expanded
				if (mx[snum] >= DISPLAY_X-56)
					continue;
				uint32_t sdata_l = 0, sdata_r = 0;
				uint32_t fore_mask_r = ((uint32_t)fmbp[4] << 24) | (fmbp[5] << 16) | (fmbp[6] << 8);
				fore_mask_r <<= sshift;

				if (mmc & sbit) {	// X-expanded multicolour
					uint32_t plane0_l, plane0_r, plane1_l, plane1_r;
					sdata_l = (uint32_t)MultiExpTable[sdata >> 24 & 0xff] << 16 | MultiExpTable[sdata >> 16 & 0xff];
					sdata_r = (uint32_t)MultiExpTable[sdata >> 8 & 0xff] << 16;
					plane0_l = (sdata_l & 0x55555555) | (sdata_l & 0x55555555) << 1;
					plane1_l = (sdata_l & 0xaaaaaaaa) | (sdata_l & 0xaaaaaaaa) >> 1;
					plane0_r = (sdata_r & 0x55555555) | (sdata_r & 0x55555555) << 1;
					plane1_r = (sdata_r & 0xaaaaaaaa) | (sdata_r & 0xaaaaaaaa) >> 1;
					if ((fore_mask & (plane0_l | plane1_l)) || (fore_mask_r & (plane0_r | plane1_r)))
						gfx_coll |= sbit;
					if ((mdp & sbit) == 0) {
						fore_mask = 0;
						fore_mask_r = 0;
					}
					for (unsigned i = 0; i < 32; ++i, plane0_l <<= 1, plane1_l <<= 1, fore_mask <<= 1) {
						uint8_t col;
						if (plane1_l & 0x80000000) {
							col = (plane0_l & 0x80000000) ? mm1_color : color;
						} else {
							if (plane0_l & 0x80000000) col = mm0_color;
							else continue;
						}
						if (q[i]) spr_coll |= q[i] | sbit;
						else if ((fore_mask & 0x80000000) == 0) p[i] = col;
						q[i] |= sbit;
					}
					for (unsigned i = 32; i < 48; ++i, plane0_r <<= 1, plane1_r <<= 1, fore_mask_r <<= 1) {
						uint8_t col;
						if (plane1_r & 0x80000000) {
							col = (plane0_r & 0x80000000) ? mm1_color : color;
						} else {
							if (plane0_r & 0x80000000) col = mm0_color;
							else continue;
						}
						if (q[i]) spr_coll |= q[i] | sbit;
						else if ((fore_mask_r & 0x80000000) == 0) p[i] = col;
						q[i] |= sbit;
					}
				} else {			// X-expanded standard
					sdata_l = (uint32_t)ExpTable[sdata >> 24 & 0xff] << 16 | ExpTable[sdata >> 16 & 0xff];
					sdata_r = (uint32_t)ExpTable[sdata >> 8 & 0xff] << 16;
					if ((fore_mask & sdata_l) || (fore_mask_r & sdata_r))
						gfx_coll |= sbit;
					if ((mdp & sbit) == 0) {
						fore_mask = 0;
						fore_mask_r = 0;
					}
					for (unsigned i = 0; i < 32; ++i, sdata_l <<= 1, fore_mask <<= 1) {
						if (sdata_l & 0x80000000) {
							if (q[i]) spr_coll |= q[i] | sbit;
							else if ((fore_mask & 0x80000000) == 0) p[i] = color;
							q[i] |= sbit;
						}
					}
					for (unsigned i = 32; i < 48; ++i, sdata_r <<= 1, fore_mask_r <<= 1) {
						if (sdata_r & 0x80000000) {
							if (q[i]) spr_coll |= q[i] | sbit;
							else if ((fore_mask_r & 0x80000000) == 0) p[i] = color;
							q[i] |= sbit;
						}
					}
				}
			} else {				// unexpanded
				if (mmc & sbit) {	// multicolour
					uint32_t plane0 = (sdata & 0x55555555) | (sdata & 0x55555555) << 1;
					uint32_t plane1 = (sdata & 0xaaaaaaaa) | (sdata & 0xaaaaaaaa) >> 1;
					if (fore_mask & (plane0 | plane1))
						gfx_coll |= sbit;
					if ((mdp & sbit) == 0)
						fore_mask = 0;
					for (unsigned i = 0; i < 24; ++i, plane0 <<= 1, plane1 <<= 1, fore_mask <<= 1) {
						uint8_t col;
						if (plane1 & 0x80000000) {
							col = (plane0 & 0x80000000) ? mm1_color : color;
						} else {
							if (plane0 & 0x80000000) col = mm0_color;
							else continue;
						}
						if (q[i]) spr_coll |= q[i] | sbit;
						else if ((fore_mask & 0x80000000) == 0) p[i] = col;
						q[i] |= sbit;
					}
				} else {			// standard
					if (fore_mask & sdata)
						gfx_coll |= sbit;
					if ((mdp & sbit) == 0)
						fore_mask = 0;
					for (unsigned i = 0; i < 24; ++i, sdata <<= 1, fore_mask <<= 1) {
						if (sdata & 0x80000000) {
							if (q[i]) spr_coll |= q[i] | sbit;
							else if ((fore_mask & 0x80000000) == 0) p[i] = color;
							q[i] |= sbit;
						}
					}
				}
			}
		}
	}

	if (PREF_SPRITE_COLLISIONS) {
		if (spr_coll) {		// sprite-sprite
			uint8_t old_clx_spr = clx_spr;
			clx_spr |= spr_coll;
			if (old_clx_spr == 0) {	// interrupt on the first one
				irq_flag |= 0x04;
				if (irq_mask & 0x04) {
					irq_flag |= 0x80;
					cpu_trigger_vic_irq();
				}
			}
		}
		if (gfx_coll) {		// sprite-background
			uint8_t old_clx_bgr = clx_bgr;
			clx_bgr |= gfx_coll;
			if (old_clx_bgr == 0) {
				irq_flag |= 0x02;
				if (irq_mask & 0x02) {
					irq_flag |= 0x80;
					cpu_trigger_vic_irq();
				}
			}
		}
	}
}

static int el_update_mc(unsigned raster)
{
	int cycles_used = 0;
	uint8_t spron = sprite_on;
	uint8_t raster8bit = (uint8_t)raster;

	for (unsigned i = 0; i < 8; i++) {
		uint8_t j = 1 << i;
		if ((me & j) && my[i] == raster8bit) {	// enabled and Y matches: start it
			mc[i] = 0;
			spron |= j;
		} else if (mc[i] != 63) {				// count on; off after 63
			if (!(mye & j) || !((my[i] ^ raster8bit) & 1)) {
				mc[i] += 3;
				cycles_used += 2;
				if (mc[i] == 63)
					spron &= ~j;
			}
		}
	}
	sprite_on = spron;
	return cycles_used;
}

static inline void fill(uint8_t *p, uint8_t c, unsigned n) { memset(p, c, n); }

unsigned C64_HOT vic_emulate_line(int *ret_cycles_left)
{
	int cycles_left = c64_timing.line_cycles;
	unsigned raster = raster_y + 1u;

	if (raster == c64_timing.rasters) {	// next frame
		raster = 0;
		vc_base = 0;
		lp_triggered = false;
	}
	raster_y = raster;

	if (raster == irq_raster)
		raster_irq();

	// DEN bit in line $30: Bad Lines on for this frame
	if (raster == 0x30)
		bad_lines_enabled = ctrl1 & 0x10;

	// the lines with a picture (or the window's border); Frodo draws
	// 0x10-0x11f, only 0x30-0xf7 can have Bad Lines
	if (raster >= FIRST_DMA_LINE - 8 && raster <= LAST_DMA_LINE + 8) {
		uint8_t *chunky_ptr = (uint8_t *)line_buf;
		bool shown = raster >= VIC_FIRST_LINE && raster < VIC_FIRST_LINE + VIC_LINES;
		vc = vc_base;

		// Bad Line: fetch the matrix and colour lines
		if (raster >= FIRST_DMA_LINE && raster <= LAST_DMA_LINE && ((raster & 7) == y_scroll) && bad_lines_enabled) {
			display_state = true;
			cycles_left = c64_timing.bad_line_cycles;
			rc = 0;
			const uint8_t *mbp = matrix_base + vc;
			const uint8_t *crp = c64_color + vc;
			for (unsigned i = 0; i < 40; ++i) {
				matrix_line[i] = mbp[i];
				color_line[i] = crp[i];
			}
		}

		// upper/lower border
		if (raster == dy_stop)
			border_on = true;
		if (raster == dy_start && (ctrl1 & 0x10))	// DEN off: the border stays
			border_on = false;

		if (!border_on) {
			uint8_t *p = chunky_ptr + COL40_XSTART;
			uint8_t *r = fore_mask_buf + COL40_XSTART/8;

			// background left of the picture when XScroll > 0
			fill(p, bxc[0], x_scroll);
			p += x_scroll;

			if (display_state) {
				switch (display_idx) {
					case 0: el_std_text(p, char_base + rc, r); break;
					case 1: el_mc_text(p, char_base + rc, r); break;
					case 2: el_std_bitmap(p, bitmap_base + (vc << 3) + rc, r); break;
					case 3: el_mc_bitmap(p, bitmap_base + (vc << 3) + rc, r); break;
					case 4: el_ecm_text(p, char_base + rc, r); break;
					default:	// invalid mode: all black
						fill(p, 0, 320);
						memset(r, 0, 40);
						break;
				}
				vc += 40;
			} else {	// idle state
				switch (display_idx) {
					case 0: case 1: case 4:
						el_std_idle(p, r);
						break;
					case 3:
						el_mc_idle(p, r);
						break;
					default:
						fill(p, 0, 320);
						memset(r, 0, 40);
						break;
				}
			}

			if (sprite_on) {
				memset(spr_coll_buf, 0, DISPLAY_X);
				el_sprites(chunky_ptr);
			}

			// the side borders as far as the window shows them
			if (!border_40_col) {
				fill(chunky_ptr + COL40_XSTART, ec_color, COL38_XSTART - COL40_XSTART);
				fill(chunky_ptr + COL38_XSTOP, ec_color, COL40_XSTOP - COL38_XSTOP);
			}
		} else {
			fill(chunky_ptr + COL40_XSTART, ec_color, COL40_XSTOP - COL40_XSTART);
		}
		if (shown)
			vic_line_out(raster - VIC_FIRST_LINE, chunky_ptr + COL40_XSTART);

		// next row
		if (rc == 7) {
			display_state = false;
			vc_base = vc;
		} else {
			rc++;
		}
		if (raster >= FIRST_DMA_LINE-1 && raster <= LAST_DMA_LINE-1 && (((raster+1) & 7) == y_scroll) && bad_lines_enabled)
			rc = 0;
	}

	// sprite data counters
	if (me | sprite_on)
		cycles_left -= el_update_mc(raster);

	*ret_cycles_left = cycles_left;
	return raster == 0 ? VIC_VBLANK : 0;
}
