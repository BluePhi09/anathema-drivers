/*
 * rom.h: the calibration memory of the made-up cards (test_hal.c, test_card.c).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* The card's memory of its calibration: an EEPROM (AR9380, 9580) or one-time programmable cells, read from the top down. One block:
 * the generic template with this card's address and domain put over it, as Atheros's tools write it */
static uint8_t rom[4096]; static bool rom_eeprom; static uint32_t rom_word; static uint16_t rom_domain = 0x60; static enum { ROM_GOOD, ROM_BLANK, ROM_SUM, ROM_LONG } rom_kind;
static const uint8_t rom_mac[6] = { 0x00, 0x03, 0x7f, 0x11, 0x22, 0x33 };
static void rom_burn(uint16_t id)
{
	uint8_t b[4 + 12 + 2] = { 3 << 5 | 2, 12 >> 4, (12 & 15) << 4 | 1, 0, 2, 6 }; uint32_t sum = 0, top = id == 0x32 || id == 0x37 ? 0x1ff : 0x3ff;
	rom_eeprom = id == 0x30 || id == 0x33;
	memset(rom, rom_eeprom ? 0xff : 0, sizeof rom);
	memcpy(b + 6, rom_mac, 6); b[12] = 0x1c - 8; b[13] = 2; b[14] = (uint8_t)rom_domain; b[15] = (uint8_t)(rom_domain >> 8);
	for (int i = 4; i < 16; i++) sum += b[i];
	b[16] = (uint8_t)(sum + (rom_kind == ROM_SUM)); b[17] = (uint8_t)(sum >> 8);
	if (rom_kind == ROM_LONG) { b[1] = 0x7f; b[2] = 0xf1; }			/* a length of 2047, more than there is room for */
	if (rom_kind != ROM_BLANK) for (uint32_t i = 0; i < sizeof b; i++) rom[top - i] = b[i];
}
/* A read in the memory's window fetches a word, which then stands in another register. True: the answer is rom_word */
static bool rom_answers(uint32_t off)
{
	uint32_t w;
	if (off >= 0x2000 && off < 0x4000) { w = (off - 0x2000) / 2; rom_word = rom_eeprom ? (uint32_t)rom[w] | (uint32_t)rom[w + 1] << 8 : 0; return true; }
	if (off >= 0x14000 && off < 0x14400) { w = off - 0x14000; rom_word = rom_eeprom ? 0 : (uint32_t)rom[w] | (uint32_t)rom[w + 1] << 8 | (uint32_t)rom[w + 2] << 16 | (uint32_t)rom[w + 3] << 24; return true; }
	return off == 0x4084 || off == 0x15f1c;
}
