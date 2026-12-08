/*
 *  cart.c - Cartridge emulation
 *
 *  Frodo Copyright (C) Christian Bauer
 *  FRANK C64 changes (EasyFlash) Copyright (c) 2024-2026 Mikhail Matveev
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
 * Frodo's cartridge classes as one struct and a switch on the type. The
 * EasyFlash follows the EasyFlash Programmer's Guide by Thomas Giesel
 * (frank-c64's version, without writes to its flash). The ROM goes in
 * the room the plugin gives (the cart's PSRAM).
 */
#include <string.h>
#include "c64.h"

cart_t c64_cart = { .type = CART_NONE, .not_exrom = true, .not_game = true };

static uint8_t *room;
static size_t room_size;

#define EF_BANKS 64
#define EF_BANK_SIZE 0x2000

void cart_set_room(uint8_t *r, size_t size)
{
	room = r;
	room_size = size;
}

void cart_remove(void)
{
	memset(&c64_cart, 0, sizeof c64_cart);
	c64_cart.type = CART_NONE;
	c64_cart.not_exrom = c64_cart.not_game = true;
}

const char *cart_type_name(void)
{
	switch (c64_cart.type) {
		case CART_NONE: return "none";
		case CART_NORMAL_8K: return "8K";
		case CART_NORMAL_16K: return "16K";
		case CART_ULTIMAX: return "Ultimax";
		case CART_SIMONS_BASIC: return "Simons' BASIC";
		case CART_OCEAN: return "Ocean";
		case CART_FUN_PLAY: return "Fun Play";
		case CART_SUPER_GAMES: return "Super Games";
		case CART_C64GS: return "C64GS";
		case CART_DINAMIC: return "Dinamic";
		case CART_ZAXXON: return "Zaxxon";
		case CART_MAGIC_DESK: return "Magic Desk";
		case CART_COMAL80: return "Comal 80";
		case CART_EASYFLASH: return "EasyFlash";
		default: return "?";
	}
}

static void ef_update_config(void)
{
	cart_t *c = &c64_cart;
	uint8_t m = (c->ef_mode >> 2) & 1, x = (c->ef_mode >> 1) & 1, g = c->ef_mode & 1;
	c->not_exrom = (x == 0);
	c->not_game = m ? (g == 0) : false;	// M=0: /GAME from the boot jumper (Boot: low)
}

void cart_reset(void)
{
	cart_t *c = &c64_cart;
	c->bank = 0;
	switch (c->type) {
		case CART_NORMAL_8K: c->not_exrom = false; c->not_game = true; break;
		case CART_NORMAL_16K: c->not_exrom = false; c->not_game = false; break;
		case CART_ULTIMAX: c->not_exrom = true; c->not_game = false; break;
		case CART_SIMONS_BASIC: c->not_exrom = false; c->not_game = true; break;
		case CART_OCEAN: c->not_exrom = false; c->not_game = c->not_game_init; break;
		case CART_FUN_PLAY: c->not_exrom = false; c->not_game = true; break;
		case CART_SUPER_GAMES: c->not_exrom = false; c->not_game = false; c->disable_io2 = false; break;
		case CART_C64GS: case CART_DINAMIC: case CART_MAGIC_DESK:
			c->not_exrom = false; c->not_game = true; break;
		case CART_ZAXXON: case CART_COMAL80: c->not_exrom = false; c->not_game = false; break;
		case CART_EASYFLASH:
			c->ef_mode = 0;
			c->not_exrom = true;	// Ultimax, jumper in "Boot"
			c->not_game = false;
			break;
		default: c->not_exrom = c->not_game = true; break;
	}
}

// ---- reads and writes -------------------------------------------------------------------

uint8_t C64_HOT cart_read_roml(uint16_t adr, uint8_t ram_byte, bool not_loram)
{
	cart_t *c = &c64_cart;
	switch (c->type) {
		case CART_NONE:
			return ram_byte;
		case CART_ZAXXON:
			if (!not_loram) return ram_byte;
			c->bank = adr >= 0x1000;	// reading the low half picks the ROMH bank
			return c->rom[adr & 0x0fff];
		case CART_EASYFLASH:
			if (!c->not_exrom)
				return not_loram ? c->rom[c->bank * EF_BANK_SIZE + adr] : ram_byte;
			if (!c->not_game)	// Ultimax
				return c->rom[c->bank * EF_BANK_SIZE + adr];
			return ram_byte;
		case CART_ULTIMAX:
			return c->rom[adr];
		default:
			return not_loram ? c->rom[c->bank * c->bank_size + adr] : ram_byte;
	}
}

uint8_t C64_HOT cart_read_romh(uint16_t adr, uint8_t ram_byte, uint8_t basic_byte, bool not_loram, bool not_hiram)
{
	cart_t *c = &c64_cart;
	switch (c->type) {
		case CART_NONE:
			return not_loram ? basic_byte : ram_byte;
		case CART_ULTIMAX:
			return c->rom[0x2000 + adr];
		case CART_EASYFLASH:
			if (!c->not_game && !c->not_exrom)
				return not_hiram ? c->romh[c->bank * EF_BANK_SIZE + adr] : ram_byte;
			if (!c->not_game)	// Ultimax
				return c->romh[c->bank * EF_BANK_SIZE + adr];
			return not_loram ? basic_byte : ram_byte;
		case CART_NORMAL_16K: case CART_SIMONS_BASIC:
			return not_hiram ? c->rom[adr + 0x2000] : ram_byte;
		case CART_OCEAN:
			return not_hiram ? c->rom[adr + c->bank * c->bank_size] : ram_byte;
		case CART_SUPER_GAMES: case CART_COMAL80:
			return not_hiram ? c->rom[adr + c->bank * c->bank_size + 0x2000] : ram_byte;
		case CART_ZAXXON:
			return not_hiram ? c->rom[adr + c->bank * 0x2000 + 0x2000] : ram_byte;
		default:
			return not_loram ? basic_byte : ram_byte;
	}
}

uint8_t C64_HOT cart_read_io1(uint16_t adr, uint8_t bus_byte)
{
	cart_t *c = &c64_cart;
	switch (c->type) {
		case CART_SIMONS_BASIC:
			if (!c->not_game) { c->not_game = true; cpu_new_config(); }	// 8K mode
			return bus_byte;
		case CART_C64GS:
			c->bank = adr & 0x3f;
			if (c->bank >= c->num_banks) c->bank %= c->num_banks;
			cpu_new_config();
			return bus_byte;
		case CART_DINAMIC:
			c->bank = adr & 0x0f;
			if (c->bank >= c->num_banks) c->bank %= c->num_banks;
			cpu_new_config();
			return bus_byte;
		default:
			return bus_byte;
	}
}

void C64_HOT cart_write_io1(uint16_t adr, uint8_t byte)
{
	cart_t *c = &c64_cart;
	switch (c->type) {
		case CART_SIMONS_BASIC:
			c->not_game = false;	// 16K mode
			break;
		case CART_OCEAN:
			c->bank = byte & 0x3f;
			break;
		case CART_FUN_PLAY:
			c->bank = byte & 0x39;
			c->not_exrom = (byte & 0xc6) == 0x86;
			break;
		case CART_C64GS:
			c->bank = adr & 0x3f;
			break;
		case CART_MAGIC_DESK:
			c->bank = byte & 0x7f;
			c->not_exrom = byte & 0x80;
			break;
		case CART_COMAL80:
			c->bank = byte & 0x03;
			break;
		case CART_EASYFLASH:
			if ((adr & 0x02) == 0) {
				c->bank = byte & 0x3f;	// $DE00: bank
			} else {
				c->ef_mode = byte & 0x87;	// $DE02: mode
				ef_update_config();
			}
			break;
		default:
			return;
	}
	if (c->type != CART_EASYFLASH && c->num_banks && c->bank >= c->num_banks)
		c->bank %= c->num_banks;	// a bank the ROM hasn't: its mirror
	cpu_new_config();
}

uint8_t C64_HOT cart_read_io2(uint16_t adr, uint8_t bus_byte)
{
	if (c64_cart.type == CART_EASYFLASH)
		return c64_cart.ef_ram[adr & 0xff];
	return bus_byte;
}

void C64_HOT cart_write_io2(uint16_t adr, uint8_t byte)
{
	cart_t *c = &c64_cart;
	if (c->type == CART_EASYFLASH) {
		c->ef_ram[adr & 0xff] = byte;
	} else if (c->type == CART_SUPER_GAMES && !c->disable_io2) {
		c->bank = byte & 0x03;
		c->not_exrom = c->not_game = byte & 0x04;
		c->disable_io2 = byte & 0x08;
		if (c->bank >= c->num_banks) c->bank %= c->num_banks;
		cpu_new_config();
	}
}

// ---- the .crt file -----------------------------------------------------------------------

static inline uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

bool cart_load_crt(cart_read_fn rd, void *ctx, uint32_t size, const char **err)
{
	uint8_t h[64];
	cart_t *c = &c64_cart;
	cart_remove();

	if (size < 64 || !rd(ctx, 0, h, 64)) { *err = "can't read the file"; return false; }
	if (memcmp(h, "C64 CARTRIDGE   ", 16) != 0) { *err = "not a C64 cartridge"; return false; }
	uint32_t hlen = be32(h + 0x10);
	if (hlen < 0x20 || hlen > size) hlen = 0x40;
	unsigned type = be16(h + 0x16);
	uint8_t exrom = h[0x18], game = h[0x19];

	unsigned banks, bank_size;
	int t;
	switch (type) {
		case 0:
			if (exrom && !game) { t = CART_ULTIMAX; banks = 1; bank_size = 0x4000; }
			else if (exrom) { *err = "not a ROM cartridge"; return false; }
			else if (game == 0) { t = CART_NORMAL_16K; banks = 1; bank_size = 0x4000; }
			else { t = CART_NORMAL_8K; banks = 1; bank_size = 0x2000; }
			break;
		case 4: t = CART_SIMONS_BASIC; banks = 1; bank_size = 0x4000; break;
		case 5: t = CART_OCEAN; banks = 64; bank_size = 0x2000; break;
		case 7: t = CART_FUN_PLAY; banks = 64; bank_size = 0x2000; break;
		case 8: t = CART_SUPER_GAMES; banks = 4; bank_size = 0x4000; break;
		case 15: t = CART_C64GS; banks = 64; bank_size = 0x2000; break;
		case 17: t = CART_DINAMIC; banks = 16; bank_size = 0x2000; break;
		case 18: t = CART_ZAXXON; banks = 3; bank_size = 0x2000; break;
		case 19: t = CART_MAGIC_DESK; banks = 128; bank_size = 0x2000; break;
		case 21: t = CART_COMAL80; banks = 4; bank_size = 0x4000; break;
		case 32: t = CART_EASYFLASH; banks = EF_BANKS * 2; bank_size = EF_BANK_SIZE; break;
		default: *err = "this cartridge type isn't supported yet"; return false;
	}
	size_t need = (size_t)banks * bank_size;
	if (!room || need > room_size) { *err = "no room for the cartridge"; return false; }
	memset(room, 0xff, need);
	c->type = t;
	c->rom = room;
	c->romh = room + (size_t)EF_BANKS * EF_BANK_SIZE;
	c->bank_size = bank_size;
	c->not_game_init = game != 0;

	// CHIP packets
	unsigned top_bank = 0;
	uint32_t off = hlen;
	while (off + 16 <= size) {
		uint8_t p[16];
		if (!rd(ctx, off, p, 16)) { *err = "can't read the file"; return false; }
		if (memcmp(p, "CHIP", 4) != 0) break;
		uint32_t plen = be32(p + 4);
		unsigned bank = be16(p + 0x0a), start = be16(p + 0x0c), csize = be16(p + 0x0e);
		if (plen < 16 || csize > 0x4000) { *err = "bad CHIP packet"; return false; }
		size_t dst;
		switch (t) {
			case CART_NORMAL_8K: case CART_NORMAL_16K: case CART_SIMONS_BASIC: case CART_ULTIMAX:
				dst = start >= 0xa000 ? 0x2000 + (start & 0x1fff) : (size_t)(start - 0x8000) & 0x3fff;
				if (t == CART_ULTIMAX && start == 0xf000 && csize == 0x1000)
					dst = 0x3000;
				break;
			case CART_SUPER_GAMES: case CART_COMAL80:
				dst = (size_t)bank * 0x4000 + (start == 0xa000 ? 0x2000 : 0);
				break;
			case CART_ZAXXON:
				dst = start == 0x8000 ? 0 : 0x2000 + (size_t)bank * 0x2000;
				break;
			case CART_EASYFLASH:
				if (bank >= EF_BANKS) { *err = "bad CHIP packet"; return false; }
				dst = (start == 0x8000 ? 0 : (size_t)EF_BANKS * EF_BANK_SIZE) + (size_t)bank * EF_BANK_SIZE;
				if (start == 0x8000 && csize > 0x2000) {	// 16K at $8000: ROML and ROMH
					if (!rd(ctx, off + 16, room + dst, 0x2000) ||
					    !rd(ctx, off + 16 + 0x2000, c->romh + (size_t)bank * EF_BANK_SIZE, csize - 0x2000)) {
						*err = "can't read the file"; return false;
					}
					csize = 0;
				}
				break;
			default:
				dst = (size_t)bank * bank_size;
				break;
		}
		if (csize) {
			if (dst + csize > need) { *err = "bad CHIP packet"; return false; }
			if (!rd(ctx, off + 16, room + dst, csize)) { *err = "can't read the file"; return false; }
			if (t == CART_ULTIMAX && dst == 0x3000)		// 4K ROMH: mirrored
				memcpy(room + 0x2000, room + 0x3000, 0x1000);
		}
		if (bank + 1 > top_bank) top_bank = bank + 1;
		off += plen;
	}
	if (t == CART_EASYFLASH) {
		c->num_banks = EF_BANKS;
	} else if (bank_size == 0x2000 && banks > 1) {
		// banked 8K types: the number of banks rounded up to a power of 2 (mirrors)
		unsigned n = 1;
		while (n < top_bank) n <<= 1;
		c->num_banks = n > banks ? banks : n;
	} else {
		c->num_banks = top_bank ? top_bank : 1;
		if (c->num_banks > banks) c->num_banks = banks;
	}
	cart_reset();
	return true;
}
