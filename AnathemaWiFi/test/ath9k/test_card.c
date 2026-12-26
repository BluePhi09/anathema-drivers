/*
 * test_card.c: the whole driver for Atheros's AR9300 family (src/ath9k with the station code) over a made-up card. The card
 * has registers, the transmit queues with their reports, the two receive queues and interrupts; it answers some rounds late. It is found,
 * started, stopped, given back, and scans. Joining, keys and aggregates come next.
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
static u32 regs[sizeof host_bar / 4], srev, outside, faults;
#define R(a) regs[(a) / 4]
#define FAULT(f, ...) do { if (faults++ < 20) printf("card: " f "\n", ##__VA_ARGS__); } while (0)
static u32 txq[10][8], txn[10], tx_wait, ts_at, rxq[2][256], rxn[2], isr;		/* the queues are first in, first out */
static struct { u8 d[2400]; u32 len, key, air, aes; bool has_key; } sent[2048]; static u32 nsent, received, no_room;
static bool answers = true;
static void give(u32 *q, u32 *n, u32 max, u32 v, const char *what)
{
	if (*n == max) { FAULT("%s: one more than it takes", what); return; }
	q[(*n)++] = v;
}
static u32 get(u32 *q, u32 *n) { u32 v = q[0]; memmove(q, q + 1, --*n * 4); return v; }
static void raise(u32 bits) { isr |= bits & R(0xa0); }
static bool line(void) { return R(0x24) & 1 && isr; }
static void tx_report(int q, u32 id, u32 ctl13, bool ok)
{
	u32 *t = ts_at >= R(0x830) && ts_at + 36 <= R(0x834) ? host_dma(ts_at, 36) : NULL;
	if (!t) { FAULT("the ring for transmit reports is no memory: %x (%x to %x)", ts_at, R(0x830), R(0x834)); return; }
	if (t[8] & 1) FAULT("report ring: overtaken");
	memset(t, 0, 36);
	t[1] = id << 16; t[3] = ok ? 1 : 2; t[7] = 40u << 24; t[8] = 1;
	t[0] = 0x168cu << 16 | 1u << 15 | (u32)q << 8 | 9;
	ts_at = ts_at + 36 >= R(0x834) ? R(0x830) : ts_at + 36;
	raise(0x40 | 0x80000 | 0x40000000);
}
static void card_tx(void)							/* one chain of the highest queue that has any */
{
	int q = 9;
	while (q >= 0 && !txn[q]) q--;
	if (q < 0 || (tx_wait = (tx_wait + 1) % 3)) return;
	if (!host_master) { FAULT("sends without the bus"); txn[q] = 0; return; }
	for (u32 at = get(txq[q], &txn[q]), n = 0; at; n++) {
		const u32 *d = host_dma(at, 96);
		if (!d || at & 3 || d[0] >> 16 != 0x168c || n > 64) { FAULT("queue %d: no descriptor at %x", q, at); return; }
		u32 len = 0, k = nsent++ % 2048;
		for (int i = 0; i < 4; i++) {
			u32 l = d[3 + 2 * i] >> 16 & 0xfff; const u8 *b = l ? host_dma(d[2 + 2 * i], l) : NULL;
			if (l && (!b || len + l > sizeof sent[k].d)) { FAULT("queue %d: the frame at %x+%u is no memory", q, d[2 + 2 * i], l); return; }
			if (l) memcpy(sent[k].d + len, b, l);
			len += l;
		}
		sent[k].len = len; sent[k].key = d[12] >> 13 & 0x7f; sent[k].air = d[11] & 0xfff; sent[k].aes = d[17] >> 26 & 7; sent[k].has_key = d[11] >> 30 & 1;
		tx_report(q, d[10] >> 16, d[13], answers || (sent[k].d[4] & 1));
		at = d[1];
	}
}
static void card_rx(const u8 *f, u32 len, u32 rate)				/* f without its checksum */
{
	const bool high = f[0] == 0x80 && 0;
	u32 at, *b;
	if (!rxn[high]) { no_room++; raise(0x20); return; }
	at = get(rxq[high], &rxn[high]);
	if (!host_master) { FAULT("receives without the bus"); return; }
	b = host_dma(at, 48 + len + 4);
	if (!b) { FAULT("a receive buffer is no memory: %x", at); return; }
	memcpy(b + 12, f, len); memset((u8 *)(b + 12) + len, 0xfc, 4);
	memset(b, 0, 48);
	b[1] = rate << 24 | 40; b[2] = len + 4; b[3] = received; b[5] = 40u << 24; b[0] = 0x168cu << 16 | 12; b[11] = 3;
	received++;
	raise((high ? 1 : 2) | 0x1000000 | 0x80000000);
}
static void off_with_you(void) { memset(txn, 0, sizeof txn); memset(rxn, 0, sizeof rxn); isr = 0; }
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 off = (u32)((const char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return ~0u; }
	switch (off) {
	case 0x4020: return srev;
	case 0x80: return isr;
	case 0xc0: { u32 v = isr; isr = 0; return v; }
	case 0x4038: return line() ? 2 : 0;
	case 0x4028: return 0;
	case 0x840: return 0;
	case 0x7044: return regs[0x7040 / 4] & 1 ? 2 : 1;
	case 0x7000: return regs[off / 4] & 3;
	case 0xa2c4: return regs[off / 4] & ~3u;
	case 0xa23c: return regs[0xa238 / 4] & 1;
	}
	if (off >= 0xa00 && off < 0xa28) return txn[(off - 0xa00) / 4] ? 1 : 0;		/* chains that wait or go out */
	return regs[off / 4];
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 off = (u32)((char *)p - host_bar);
	if (size != 4 || off & 3 || off >= sizeof host_bar) { outside++; return; }
	if (off >= 0x800 && off < 0x828) { give(txq[(off - 0x800) / 4], &txn[(off - 0x800) / 4], 8, v, "transmit queue"); return; }
	if (off >= 0xa00 && off < 0xa28) return;
	switch (off) {
	case 0x74: give(rxq[1], &rxn[1], 16, v, "receive queue, high"); return;
	case 0x78: give(rxq[0], &rxn[0], 128, v, "receive queue, low"); return;
	case 0x80: isr &= ~v; return;
	case 0x830: ts_at = v; break;
	case 0x880: for (int q = 0; q < 10; q++) if (v >> q & 1) txn[q] = 0; break;
	case 0x08: if (v & 0x20) rxn[0] = rxn[1] = 0; break;		/* receiving off: it forgets the buffers */
	case 0x7000: if (v & 1) off_with_you(); break;
	case 0x7040: if (!(v & 1)) off_with_you(); break;
	}
	regs[off / 4] = v;
}
static u8 beacon[] = { 0x80, 0, 0, 0, 255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 9, 2, 0, 0, 0, 0, 9, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 100, 0, 1, 0, 0, 4, 't', 'e', 's', 't', 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c,
	0xdd, 0x18, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 };
static bool feed; static u32 interrupts;
static void *irq_thread(void *x)
{
	for (u32 round = 0;; round++) {
		rtw_os_lock();
		card_tx();
		if (feed && round % 16 == 0 && host_master) card_rx(beacon, sizeof beacon, 0x0b);
		if (line() || host_kicked) {
			interrupts += line();
			int r;
			host_kicked = 0;
			r = rtw_lnx_interrupt(line());
			while (r & RTW_LNX_MORE) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
		}
		rtw_os_unlock();
		usleep(20);
	}
	return x;
}

/* ---- the tests ---- */
static volatile u32 scan_ends; static int scan_error;
static void ev_scan(void *c, int e) { (void)c; scan_error = e; scan_ends++; }
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len) { (void)c; (void)eth; (void)p; (void)len; }
static u32 mgmt_seen;
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch) { (void)c; (void)len; (void)sig; (void)ch; mgmt_seen += f[0] == 0x80; }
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
static void test_scan(void)
{
	struct rtw_sta_scan all = { 0 };
	u32 from = nsent, probes = 0;
	feed = true; scan_ends = 0; mgmt_seen = 0; interrupts = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) usleep(100);
	OK(scan_ends == 1 && scan_error == 0); OK(mgmt_seen > 0);
	OK(nsent - from < 256);
	for (; from != nsent; from++) probes += sent[from % 2048].d[0] == 0x40;
	OK(probes >= 11 && probes < 60);
	printf("  a scan: %u probe requests, %u beacons came, %u passed on, %u without room, %u interrupts\n", probes, received, mgmt_seen, no_room, interrupts);
	scan_ends = 0;
	OK(rtw_sta_scan(&all) == 0); usleep(1000); rtw_sta_scan_abort();
	for (int i = 0; i < 40000 && !scan_ends; i++) usleep(50);
	OK(scan_ends == 1 && scan_error == -ECANCELED);
	feed = false;
}
static const u8 ap[6] = { 2, 0, 0, 0, 0, 9 };
static bool joined;
static void test_join(void)
{
	struct rtw_sta_bss b = { .channel = 1, .beacon_int = 100, .capability = 1, .ies = beacon + 36, .ies_len = sizeof beacon - 36 };
	static const u8 key[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 }, rsc[6] = { 0 };
	int r;
	memcpy(b.bssid, ap, 6);
	OK((r = rtw_sta_join(&b)) == 0); if (r) printf("  join: %d, last word: %s\n", r, host_last);
	OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, sizeof beacon - 36) == 0);
	OK((r = rtw_sta_set_key(1, 0, key, NULL)) == 0); OK(rtw_sta_set_key(0, 1, gtk, rsc) == 0); OK(rtw_sta_authorize() == 0);
	joined = !r;
}
static void test_transmit(void)						/* every frame once, in order, encrypted, the packet number growing */
{
	enum { FRAMES = 3000 };
	u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 2, 3, 4, 5, 6, 8, 0, 0x45 };
	u32 from = nsent, next = 0, busy = 0, left = 0, waited = 0, looks = 0; u64 last_pn = 0;
	for (u32 i = 0; i < FRAMES || from != nsent || (left && waited < 5000); ) {
		if (i < FRAMES) {
			u32 len = 60 + i % 1455;
			put_unaligned_le32(i, eth + 40);
			for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
			int r = rtw_sta_tx(eth, len);
			if (r == 0) { i++; busy = 0; } else if (r == -EBUSY && busy++ < 40000) usleep(50); else { OK(!"stuck"); printf("  after %u frames, %u on the air: %d\n", i, nsent, r); return; }
		}
		rtw_os_lock();
		for (; from != nsent; from++) {
			const u8 *d = sent[from % 2048].d;
			const u32 hl = d[0] & 0x80 ? 26 : 24, at = hl + (hl & 3), l = 60 + next % 1455;
			if ((d[0] & 0x0c) != 8 || (d[4] & 1) || (d[0] & 0x40)) continue;
			const u8 *v = d + at, *p = v + 8 + 8 - 14;				/* CCMP header; where the Ethernet header would begin */
			u64 pn = v[0] | (u64)v[1] << 8 | (u64)get_unaligned_le32(v + 4) << 16;
			bool ok = sent[from % 2048].len == at + 16 + l - 14 && sent[from % 2048].air == hl + 16 + l - 14 + 12 && get_unaligned_le32(p + 40) == next && (d[1] & 0x40) && v[3] == 0x20;
			for (u32 k = 44; ok && k < l; k++) ok = p[k] == (u8)(next + k);
			ok &= pn > last_pn && pn <= last_pn + 3 && sent[from % 2048].has_key; last_pn = pn;
			if (!ok) { OK(!"frame out of order or damaged"); printf("  frame %u: %u, %u bytes, %u on the air, fc %02x%02x, key %d\n", next, get_unaligned_le32(p + 40), sent[from % 2048].len, sent[from % 2048].air, d[0], d[1], sent[from % 2048].has_key); rtw_os_unlock(); return; }
			next++;
		}
		left = S.queued + S.in_flight;
		if (++looks % 20000 == 0) printf("  at %u of %u, %u on the air, %u queued, %u in flight, %u interrupts\n", i, next, nsent, (u32)S.queued, (u32)S.in_flight, interrupts);
		rtw_os_unlock();
		if (i == FRAMES) { usleep(1000); waited++; }
	}
	OK(next == FRAMES && !left);
	bool idle = false;
	for (int k = 0; k < 20000 && !idle; k++) { rtw_os_lock(); idle = rtw_tx_idle(S.hw); rtw_os_unlock(); usleep(100); }
	OK(idle);
	printf("  joined: %u frames out in order, %u left\n", next, left);
}
extern void *stdout; int setvbuf(void *, char *, int, size_t);
int main(void)
{
	setvbuf(stdout, NULL, 2, 0);
	unsigned long t;
	host_on_master = on_master;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, irq_thread, NULL);
	for (unsigned c = 0; c < ARRAY_SIZE(cards_known); c++) {
		int r;
		alarm(20);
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
			if (round == 1) test_scan();
			if (round == 2) { feed = true; test_join(); if (joined) test_transmit(); feed = joined = false; }
			rtw_sta_stop(); rtw_os_bus_master(NULL, false);
		}
		OK(master_on >= 3);
		rtw_sta_remove(); gone(__LINE__);
	}
	OK(!died); OK(!outside); OK(!faults);
	printf("ath9k: %d checks, %d failed\n", checks, bad);
	exit(bad != 0);
}
