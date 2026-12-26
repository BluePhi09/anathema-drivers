/*
 * test_card.c: the whole driver for Atheros's AR9300 family (src/ath9k with the station code) over a made-up card. So far the card is
 * registers only: it is found, started, stopped and given back; frames, interrupts and scans come next.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/ath9k/ath9k_sta.c"
#include "../rtw89/os_host.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); int usleep(unsigned); unsigned alarm(unsigned);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);

static int bad, checks;
#define OK(c) do { checks++; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

/* ---- the card ---- */
static const struct { u16 id; u32 srev; const char *name; } cards_known[] = { { 0x30, 0x1c13ff, "AR9380" }, { 0x32, 0x2401ff, "AR9485" }, { 0x33, 0x1c14ff, "AR9580" },
	{ 0x34, 0x2802ff, "AR9462" }, { 0x36, 0x2c00ff, "QCA9565" }, { 0x37, 0x2401ff, "AR1111" } };
static u32 regs[sizeof host_bar / 4], srev, outside;
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 off = (u32)((const char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return ~0u; }
	switch (off) {
	case 0x4020: return srev;
	case 0x7044: return regs[0x7040 / 4] & 1 ? 2 : 1;
	case 0x7000: return regs[off / 4] & 3;
	case 0xa2c4: return regs[off / 4] & ~3u;
	case 0xa23c: return regs[0xa238 / 4] & 1;
	}
	return regs[off / 4];
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 off = (u32)((char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return; }
	regs[off / 4] = v;
}
static void *irq_thread(void *x)
{
	for (;;) {
		rtw_os_lock();
		if (host_kicked) {
			int r;
			host_kicked = 0;
			r = rtw_lnx_interrupt(0);
			while (r & RTW_LNX_MORE) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
		}
		rtw_os_unlock();
		usleep(20);
	}
	return x;
}

/* ---- the tests ---- */
static void ev_scan(void *c, int e) { (void)c; (void)e; }
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len) { (void)c; (void)eth; (void)p; (void)len; }
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch) { (void)c; (void)f; (void)len; (void)sig; (void)ch; }
static volatile u32 died; static void ev_fatal(void *c) { (void)c; died++; }
static void ev_space(void *c) { (void)c; }
static const struct rtw_sta_events ev = { .scan_done = ev_scan, .mgmt = ev_mgmt, .data = ev_data, .tx_space = ev_space, .fatal = ev_fatal };
static unsigned master_on;
static void on_master(int m) { master_on += !!m; }
static void gone(int line)
{
	rtw_os_lock();
	bool ok = rtw_skb_outstanding() == 0;
	rtw_skb_free_all();
	ok &= host_dma_blocks == 0 && !host_master;
	if (!ok) printf("  left behind: %u packets, %u blocks, bus %d\n", rtw_skb_outstanding(), host_dma_blocks, host_master);
	rtw_os_unlock();
	checks++;
	if (!ok) { bad++; printf("FAIL line %d: something was not given back\n", line); }
}
int main(void)
{
	unsigned long t;
	host_on_master = on_master;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, irq_thread, NULL);
	for (unsigned c = 0; c < ARRAY_SIZE(cards_known); c++) {
		int r;
		alarm(60);
		memset(regs, 0, sizeof regs); srev = cards_known[c].srev; master_on = 0;
		r = rtw_sta_probe(NULL, 0x168c, cards_known[c].id, 0x168c, cards_known[c].id, &ev, NULL);
		OK(r == 0);
		if (r) { printf("  %s: %d, last word: %s\n", cards_known[c].name, r, host_last); continue; }
		{ u8 mac[6]; char fw[32]; unsigned bands; rtw_sta_info(mac, fw, &bands); printf("%s: firmware '%s', bands %u\n", cards_known[c].name, fw, bands); OK(bands); }
		for (int round = 0; round < 3; round++) {
			OK((r = rtw_sta_start(NULL)) == 0);
			if (r) { printf("  start: %d, last word: %s\n", r, host_last); break; }
			OK(host_master);
			usleep(20000);
			rtw_sta_stop(); rtw_os_bus_master(NULL, false);
		}
		OK(master_on >= 3);
		rtw_sta_remove(); gone(__LINE__);
	}
	OK(!died); OK(!outside);
	printf("ath9k: %d checks, %d failed\n", checks, bad);
	exit(bad != 0);
}
