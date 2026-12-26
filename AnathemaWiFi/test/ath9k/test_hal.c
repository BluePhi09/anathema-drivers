/*
 * test_hal.c: Atheros's hardware layer and our seam over made-up registers: does it take each card we claim, does a reset on every channel
 * come to an end, and what does it poll. A register gives back what was written, but for those listed here, which the chip changes itself.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/ath9k/ath9k_hal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <signal.h>
#include <unistd.h>
#include "rom.h"
static int bad, quiet = 1;
#define CHECK(c) do { if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static uint32_t reg[0x80000 / 4], reads[0x80000 / 4], srev;
static unsigned long gone, total, waited, outside, broken;
uint32_t a9k_os_read32(void *os, unsigned off)
{
	(void)os;
	total++;
	if (gone && total > gone) { reads[off / 4 % (0x80000 / 4)]++; return 0xffffffff; }
	if (off >= 0x80000 || off & 3) { if (!outside++) printf("read outside: %x\n", off); return 0xffffffff; }
	reads[off / 4]++;
	switch (off) {
	case 0x4020: return srev;
	case 0x15f18: return 4;						/* the calibration's cells were read */
	case 0x7044: return reg[0x7040 / 4] & 1 ? 2 : 1;		/* the clock domain: on, once it was let out of its reset */
	case 0x7000: return reg[off / 4] & 3;
	case 0xa2c4: return reg[off / 4] & ~3u;				/* calibrations are done at once */
	case 0xa23c: return reg[0xa238 / 4] & 1;			/* the baseband lets go of the radio */
	}
	return rom_answers(off) ? rom_word : reg[off / 4];
}
void a9k_os_write32(void *os, unsigned off, uint32_t v) { (void)os; if (off >= 0x80000 || off & 3) { if (!outside++) printf("write outside: %x\n", off); } else reg[off / 4] = v; }
void *a9k_os_zalloc(size_t n) { return calloc(1, n); }
void a9k_os_free(void *p) { free(p); }
void a9k_os_vlog(const char *w, const char *f, va_list ap) { if (!quiet) { printf("hal: %s", w ? w : ""); vprintf(f, ap); } }
void ath9k_os_broken(const char *w) { broken++; printf("broken: %s\n", w); }
void ath9k_os_delay_us(unsigned us) { waited += us; }
static void most_read(void)
{
	for (int k = 0; k < 6; k++) {
		int m = 0;
		for (int i = 1; i < 0x80000 / 4; i++) if (reads[i] > reads[m]) m = i;
		printf("  %05x read %u times, is %08x\n", m * 4, reads[m], reg[m]);
		reads[m] = 0;
	}
}
static void stuck(int s) { (void)s; printf("FAIL: it never came back; last polled:\n"); most_read(); abort(); }
int main(int argc, char **argv)
{
	static const struct { uint16_t id; uint32_t version, revision; const char *name; } cards[] = {
		{ 0x30, 0x1c0, 3, "AR9380" }, { 0x32, 0x240, 1, "AR9485" }, { 0x33, 0x1c0, 4, "AR9580" }, { 0x34, 0x280, 2, "AR9462" },
		{ 0x36, 0x2c0, 0, "QCA9565" }, { 0x37, 0x240, 1, "AR1111" } };
	quiet = argc < 2;
	signal(SIGALRM, stuck);
	setvbuf(stdout, NULL, _IONBF, 0);
	for (unsigned c = 0; c < sizeof cards / sizeof *cards; c++) {
		struct a9k_hal *h = NULL;
		struct a9k_info info = { 0 };
		struct a9k_channel ch[80];
		int r, n, failed = 0;
		memset(reg, 0, sizeof reg); memset(reads, 0, sizeof reads);
		srev = cards[c].version << 12 | cards[c].revision << 8 | 0xff | (c == 0 || c == 2 ? 0x1000 : 0);
		rom_burn(cards[c].id);
		total = waited = 0;
		alarm(5);
		r = a9k_hal_attach(&h, NULL, cards[c].id, &info);
		printf("%s: attach %d, %lu reads, %lu us, version %x.%x, chains %x/%x, mac %02x:%02x:%02x:%02x:%02x:%02x\n", cards[c].name, r, total, waited, info.mac_version,
		       info.mac_revision, info.tx_chains, info.rx_chains, info.mac[0], info.mac[1], info.mac[2], info.mac[3], info.mac[4], info.mac[5]);
		CHECK(r == 0);
		if (r) { most_read(); continue; }
		CHECK(info.mac_version == cards[c].version);
		CHECK(!memcmp(info.mac, rom_mac, 6));
		CHECK(info.rx_depth[0] >= 8 && info.rx_depth[1] >= 16);
		n = a9k_hal_channels(h, ch, 80);
		CHECK(n >= 11);
		for (int i = 0; !c && i < n; i++) printf("%s%u%s%s%s%s", i ? " " : "  ", ch[i].freq, ch[i].ht40_up ? "+" : "", ch[i].ht40_down ? "-" : "", ch[i].passive ? "p" : "", ch[i].radar ? "r" : "");
		if (!c) printf("\n");
		for (int i = 0; i < n; i++)
			for (int w = -1; w <= 1; w++) {
				if (w > 0 ? !ch[i].ht40_up : w < 0 ? !ch[i].ht40_down : 0) continue;
				waited = 0;
				r = a9k_hal_reset(h, ch[i].freq, true, w, false);
				if (r && !failed++) { printf("  reset on %u (%d): %d after %lu us\n", ch[i].freq, w, r, waited); most_read(); }
			}
		printf("  %d channels, %d resets failed\n", n, failed);
		CHECK(!failed);
		/* the card is pulled out in the middle of a reset: everything reads as ones; it must come back, with an error or without */
		for (gone = 1; gone < 6000; gone += 7) {
			alarm(5); total = waited = 0;
			(void)a9k_hal_reset(h, ch[0].freq, true, 0, false);
			if (waited > 2000000) { printf("  gone after %lu reads: %lu us\n", gone, waited); bad++; }
		}
		gone = 0;
		a9k_hal_detach(h);
	}
	CHECK(!outside); CHECK(!broken);
	printf(bad ? "test_hal: %d FAILED\n" : "test_hal: passed\n", bad);
	return bad != 0;
}
