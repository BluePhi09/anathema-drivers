/*
 * test_odd.c: the made-up Wi-Fi 5 card of test_card.c, which now gives odd answers: messages of any length and content, descriptors and
 * frames of random bits, indexes that make no sense, registers and fuses that read wrong, a register that never gets ready, and no memory
 * for the first, second, ... allocation. Nothing may be read or written that isn't ours (the sanitizers watch), nothing may take longer than
 * MOST_S on the driver's clock, no flood of messages; and after each of them the card works again, switched off and on.
 * ODD=only this part, SEED=number, CHIP and RTW88_FW as there.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main card_main
#define host_mmio_read card_read
#include "test_card.c"
#undef host_mmio_read
#undef main
#define MOST_S 15
#define LINES_MOST 60
long atol(const char *);

static u64 seed = 1;
static u32 rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (u32)(seed >> 16); }

/* what a register reads as */
const char *__ubsan_default_options(void) { return "halt_on_error=1:print_stacktrace=1"; }	/* a wrong place in a table is a failure, wherever it lies */
static enum { TRUE_WORD, FLIPPED, RANDOM, ONES, ZEROS, FROZEN, SLOW } odd; static u32 odd_every, odd_reads, odd_only, odd_left, slow_looks;
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 a = (u32)((const volatile char *)p - host_bar), v;
	if (odd == FROZEN && (a & ~3u) == odd_only) return *(u32 *)(card + (a & ~3u)) >> (a % 4 * 8) & (~0u >> (32 - 8 * size));	/* as last written */
	v = card_read(p, size);
	if (odd == SLOW && a == 0x30 && slow_looks++ % 50000 != 49999) return v & 0x7fffffff;		/* each byte of the fuses takes 50 ms */
	if (odd == TRUE_WORD || odd >= FROZEN || (odd_only && (a & ~3u) != odd_only) || rnd() % odd_every) return v;
	if (odd_left && !--odd_left) { u32 bad = ~0u >> (32 - 8 * size); odd = TRUE_WORD; odd_reads++; return bad; }	/* the last of a few */
	odd_reads++;
	switch (odd) {
	case FLIPPED: v ^= 1u << rnd() % (8 * (u32)size); break;
	case RANDOM: v = rnd(); break;
	case ONES: v = ~0u; break;
	default: v = 0;
	}
	return v & (~0u >> (32 - 8 * size));
}

static int no_memory;			/* the so many-th allocation from now on fails */
void *__real_r88_rtw_os_alloc(size_t);
void *__wrap_r88_rtw_os_alloc(size_t len) { return no_memory && !__atomic_sub_fetch(&no_memory, 1, __ATOMIC_RELAXED) ? NULL : __real_r88_rtw_os_alloc(len); }

static const char *part = ""; static u64 began, longest; static unsigned lines, most_lines;
static void timed(const char *what, u64 from)
{
	u64 took = rtw_os_now_ns() - from;
	if (took > longest) longest = took;
	if (took > MOST_S * NSEC_PER_SEC) { OK(!"takes too long"); printf("  %s, %s: %u s\n", part, what, (u32)(took / NSEC_PER_SEC)); }
}
#define TIMED(what, call) ({ u64 from_ = rtw_os_now_ns(); __typeof__(call) r_ = (call); timed(what, from_); r_; })
#define TIMEDV(what, call) ({ u64 from_ = rtw_os_now_ns(); (call); timed(what, from_); })

static bool odd_join(void)
{
	static const u8 key[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 }, rsc[6] = { 0 };
	struct rtw_sta_bss b = { .channel = C->old ? 1 : 36, .beacon_int = 100, .capability = 1, .ies = beacon + 36, .ies_len = 36 };
	memcpy(b.bssid, ap, 6);
	return !TIMED("join", rtw_sta_join(&b)) && !rtw_sta_authenticated() && !rtw_sta_associated(1, b.ies, b.ies_len) && !rtw_sta_set_key(1, 0, key, NULL) &&
	       !rtw_sta_set_key(0, 1, gtk, rsc) && !rtw_sta_authorize();
}
static void traffic(int frames)
{
	u8 eth[60] = { 2, 0, 0, 0, 0, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	for (int i = 0; i < frames; i++) rtw_sta_tx(eth, 60);
}
static void look(int seconds)
{
	for (int i = 0; i < seconds; i++) { rtw_os_lock(); rtw_os_delay_us(1000000); rtw_os_unlock(); usleep(1000); u64 f = rtw_os_now_ns(); rtw_sta_poll(); timed("the look every second", f); }
}
static void seen(void)			/* a beacon, or there's nothing to join */
{
	rtw_os_lock();
	struct sk_buff *s = dev_alloc_skb(500);
	if (s) {
		skb_put_data(s, beacon, sizeof beacon); skb_put_zero(s, 4);
		memset(IEEE80211_SKB_RXCB(s), 0, sizeof(struct ieee80211_rx_status)); IEEE80211_SKB_RXCB(s)->freq = C->old ? 2412 : 5180; IEEE80211_SKB_RXCB(s)->band = C->old ? 0 : 1;
		ieee80211_rx_napi(S.hw, NULL, s, NULL);
	}
	rtw_os_unlock();
}
static void scan(void)
{
	struct rtw_sta_scan all = { 0 }; unsigned long t;
	scan_ends = 0; feed = true; pthread_create(&t, NULL, air, NULL);
	if (!TIMED("scan", rtw_sta_scan(&all))) {
		u64 f = rtw_os_now_ns();
		int s = 0;
		while (!scan_ends && s++ < 60) { for (int i = 0; i < 10000 && !scan_ends; i++) usleep(100); if (!scan_ends) look(1); }	/* (time runs by sleeps: a second here is a long one) */
		if (!scan_ends) {			/* as the driver above does it */
			printf("  %s: a scan didn't end by itself\n", part); rtw_sta_scan_abort();
			for (int i = 0; i < 100 && !scan_ends; i++) look(1);
		}
		OK(scan_ends); if (s > 1) printf("  %s: a scan took %u s\n", part, (u32)((rtw_os_now_ns() - f) / NSEC_PER_SEC));
	}
	feed = false; usleep(2000);
}
static void begin(const char *what) { part = what; lines = host_logs; began = rtw_os_now_ns(); died = 0; }
/* the oddity is over: off, on, and all is well */
static void well(void)
{
	odd = TRUE_WORD; odd_only = 0; no_memory = 0; host_dma_fail = 0;
	unsigned said = host_logs - lines;
	if (said > most_lines) most_lines = said;
	OK(said <= LINES_MOST); if (said > LINES_MOST) printf("  %s: %u lines, last: %s", part, said, host_last);
	TIMEDV("stop", rtw_sta_stop()); rtw_os_bus_master(NULL, false);
	int r = TIMED("start", rtw_sta_start(NULL));
	OK(r == 0); if (r) { printf("  after %s: %d, %s", part, r, host_last); return; }
	seen(); r = odd_join(); OK(r); if (!r) printf("  after %s: no joining, %s", part, host_last);
	u32 from = nsent; traffic(20);
	for (int i = 0; i < 20000 && nsent - from < 20; i++) usleep(100);
	OK(nsent - from >= 20); if (nsent - from < 20) printf("  after %s: %u of 20 frames, %s", part, nsent - from, host_last);
}
static void on_again(void) { rtw_sta_leave(3); rtw_sta_stop(); rtw_os_bus_master(NULL, false); }
/* does the driver fetch what the card received? */
static bool fetches(void)
{
	u8 b[sizeof beacon + 4] = { 0 }; bool done = false;
	memcpy(b, beacon, sizeof beacon);
	for (int i = 0; i < 20; i++) { rtw_os_lock(); card_rx(0, 0, 0, 4, b, sizeof b); rtw_os_unlock(); usleep(200); }
	for (int i = 0; i < 20000 && !done; i++) { rtw_os_lock(); done = !rx_left(); rtw_os_unlock(); usleep(100); }
	return done;
}
/* found and started while some answers are wrong; once they are right, off and on is enough, and it hears the air again */
static void odd_starts(void)
{
	static const u32 every[] = { 20, 50, 200 };
	u32 found = 0, up = 0, deaf = 0;
	for (int i = 0; i < 60; i++) {
		int r;
		on_again(); rtw_sta_remove(); gone(__LINE__);
		begin("starts"); odd_every = every[i % 3]; odd = i % 2 ? RANDOM : FLIPPED;
		if ((r = TIMED("probe", probe()))) { gone(__LINE__); r = TIMED("probe", probe()); }
		if (r) { odd = TRUE_WORD; gone(__LINE__); OK(probe() == 0); }
		else { found++; if (!TIMED("start", rtw_sta_start(NULL))) { up++; fetches(); traffic(20); look(3); } }
		lines = host_logs; well();
		if (!fetches()) { OK(!"frames are fetched"); deaf++; printf("  starts %d: deaf after off and on, card at %u, %u wait, %s", i, rxhw, rx_left(), host_last); }
	}
	printf("  found %u of 60 times, started %u times; deaf afterwards %u times\n", found, up, deaf);
}

/* a card whose own settings are blank, damaged or name no address works, says so, and has the same address each time; the radio switch */
static void odd_settings(void)
{
	static const u8 none[6], group[6] = { 0x01, 0, 0x5e, 1, 2, 3 }; u8 a[6], first[6]; char fw[32]; unsigned bands; u32 o;
	begin("settings");
	for (int k = 0; k < 4; k++) {
		on_again(); rtw_sta_remove(); gone(__LINE__); o = 0;
		if (k < 3) memset(efuse, 0xff, sizeof efuse);
		if (k < 3 && !C->old) efuse_put(&o, C->rfe_at, &C->rfe, 1);	/* they refuse an unknown kind of board, rightly */
		if (k == 1) { efuse_put(&o, 0, (const u8[]){ 0x29, 0x81 }, 2); efuse_put(&o, C->mac_at, none, 6); }
		if (k == 2) { efuse_put(&o, 0, (const u8[]){ 0x12, 0x34 }, 2); efuse_put(&o, C->mac_at, group, 6); }
		if (k == 3) make_efuse();
		host_awaits = "own settings are"; host_heard = 0;
		OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); rtw_sta_info(a, fw, &bands);
		OK((host_heard > 0) == (C->linked && (k == 0 || k == 2)));
		host_awaits = NULL;
		if (!k) memcpy(first, a, 6);
		if (k < 3) OK(!memcmp(a, first, 6) && (a[0] & 3) == 2); else OK(!memcmp(a, mymac, 6));
		well();
	}
	if (!C->linked) { OK(!rtw_sta_radio_off()); return; }
	switch_lie = 1; rtw_sta_poll(); OK(!rtw_sta_radio_off());
	switch_off = true; rtw_sta_poll(); OK(rtw_sta_radio_off());
	switch_lie = 1; rtw_sta_poll(); OK(rtw_sta_radio_off());
	switch_off = false; rtw_sta_poll(); OK(!rtw_sta_radio_off());
	on_again(); rtw_sta_remove(); gone(__LINE__); switch_off = true; OK(probe() == 0); OK(rtw_sta_radio_off());
	switch_off = false; rtw_sta_poll(); OK(!rtw_sta_radio_off()); OK(rtw_sta_start(NULL) == 0); well();
}

/* a wrong answer while it was found says there are two radios: a chip with one has no table for the second.
 * RTL8822C, 2.4 GHz: which antenna and width the receiver uses is read back and picks a place in a table (the address sanitizer looks) */
static void odd_paths(void)
{
	static const u32 at[] = { 0x9b0, 0x1a2c };
	on_again(); rtw_sta_remove(); gone(__LINE__); begin("paths"); two_radios = true;
	on_again(); rtw_sta_remove(); gone(__LINE__); two_radios = false; odd_reads = 0; odd_every = 1; odd_only = 0xf0; odd_left = 1; odd = ONES;	/* the revision, asked once: one wrong answer must not stay */
	OK(probe() == 0); OK(odd_reads == 1); well(); odd_reads = 0;
	on_again(); rtw_sta_remove(); gone(__LINE__); two_radios = true;
	OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
	on_again(); rtw_sta_remove(); gone(__LINE__); two_radios = false; OK(probe() == 0); OK(rtw_sta_start(NULL) == 0);
	if (C->id != 0xc822) return;
	for (int k = 0; k < 2; k++) {
		on_again(); rtw_sta_remove(); gone(__LINE__); OK(probe() == 0); OK(rtw_sta_start(NULL) == 0);
		begin("paths"); odd_every = 1; odd_only = at[k]; odd = ONES;
		for (int i = 0; i < 40; i++) { rtw_os_lock(); R(0x1a5c) = i / 8 % 2 ? 0 : 5000; rtw_os_unlock(); look(1); }
		OK(odd_reads > 0); odd_reads = 0; R(0x1a5c) = 0;
		well();
	}
}

static void odd_drain(void) { for (int i = 0; i < 5000; i++) { rtw_os_lock(); bool all = !irq_line(); rtw_os_unlock(); if (all) return; usleep(20); } }

static void odd_messages(void)
{
	begin("messages");
	for (u32 i = 0; i < 40000; i++) {
		u8 m[300]; u32 len = i < 256 * 24 ? i / 256 : rnd() % 3 ? rnd() % 24 : rnd() % sizeof m;
		for (u32 k = 0; k < sizeof m; k++) m[k] = (u8)rnd();
		m[0] = i < 256 * 24 ? (u8)i : rnd() % 2 ? (u8)(rnd() % 0x40) : 0xff;
		if (m[0] == 0xff && rnd() % 2) m[2] = (u8)(rnd() % 0x30);
		rtw_os_lock(); bool in = card_rx(0, 0, 1u << 28, 0, m, len); rtw_os_unlock();
		if (!in) { usleep(100); i--; if (!host_master) break; }
	}
	odd_drain(); look(3); scan(); well();
}
static void odd_frames(void)
{
	begin("frames");
	for (u32 i = 0; i < 40000; i++) {
		u8 f[1700]; u32 len = rnd() % 4 ? rnd() % 80 : rnd() % sizeof f, w0 = rnd() % 2 ? rnd() & ~0x3fffu : 0, w3 = rnd() % 2 ? rnd() : 4;
		if (rnd() % 8 == 0) w0 |= rnd() & 0x3fff;		/* the length itself */
		for (u32 k = 0; k < sizeof f; k++) f[k] = (u8)rnd();
		if (rnd() % 4) { f[0] = "\x08\x88\x80\x50\xb0\xd0\xc0\xa0\x94\x84"[rnd() % 10]; f[1] &= 0x43; memcpy(f + 4, mymac, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, ap, 6); }
		rtw_os_lock(); bool in = card_rx(w0, rnd(), rnd() & ~(1u << 28), w3, f, len); rtw_os_unlock();
		if (!in) { usleep(100); i--; if (!host_master) break; }
	}
	odd_drain(); look(3); well();
}
static void odd_indexes(void)
{
	begin("indexes");
	for (u32 i = 0; i < 3000; i++) {
		traffic(3);
		rtw_os_lock();
		if (C->linked) {		/* no indexes; places that say nonsense, and interrupts for nothing */
			u8 *d = host_dma(rxat, 32); u32 junk[6]; for (int k = 0; k < 6; k++) junk[k] = rnd();
			if (d && rnd() % 4 == 0 && get_unaligned_le32(d) >> 31) { junk[0] = (junk[0] & 0x3fffffff) | (rxhw == 511 ? 1u << 30 : 0); memcpy(d, junk, 24); rxhw = (rxhw + 1) % 512; rxat = R(RXBASE) + rxhw * 32; }
			R(0xb4) |= rnd() & 0xff;
			rtw_os_unlock(); if (i % 16 == 0) usleep(200);
			continue;
		}
		int q = rnd() % 7; u32 count = R16(txr[q].num) & 0xfff;
		if (!(C->old && q == 6)) { R16(txr[q].idx + 2) = (u16)(rnd() % 3 ? rnd() % (count + 1) : rnd()); if (q == 6) R(0x10bc) |= 1u << 16; else R(0xb4) |= 1u << txr[q].irq; }
		if (rnd() % 4 == 0) { R16(RXIDX + 2) = (u16)(rnd() % 2 ? rnd() % 513 : rnd()); R(0xb4) |= 1; }
		rtw_os_unlock();
		if (i % 16 == 0) usleep(200);
	}
	look(3); well();
}
static void odd_registers(void)
{
	static const char *const name[] = { "", "single wrong bits", "random registers", "all ones", "zeros" };
	static const u32 every[] = { 1, 4, 50, 1000 };
	for (int kind = FLIPPED; kind <= ZEROS; kind++)
		for (int e = 0; e < 4; e++) {
			begin(name[kind]); odd_every = every[e]; odd = kind;		/* in the middle of use */
			traffic(50); look(5); scan(); traffic(50); look(5);
			TIMEDV("leave", rtw_sta_leave(3)); TIMEDV("stop", rtw_sta_stop()); rtw_os_bus_master(NULL, false);
			if (!TIMED("start", rtw_sta_start(NULL))) { seen(); odd_join(); scan(); traffic(50); look(5); }
			well();
		}
}
/* the card goes while it scans: nobody ends that scan at the driver, and after off and on the next one must run (it was refused for good, and
 * leaving a network wrote through the interface of before) */
static void odd_scan(void)
{
	static const struct rtw_sta_scan all;
	for (int i = 0; i < 6; i++) {
		begin("gone in a scan");
		OK(rtw_sta_scan(&all) == 0); usleep(500 * i);
		odd_every = 1; odd = ONES; rtw_os_lock(); ieee80211_restart_hw(S.hw); rtw_os_unlock();	/* what the driver calls when it gives a card up */
		OK(S.dead && S.scanning); look(2); on_again(); odd = TRUE_WORD;
		OK(rtw_sta_start(NULL) == 0); seen(); OK(odd_join()); scan_error = 1; scan(); OK(scan_error == 0);
		if (scan_error) printf("  %s: the next scan: %d\n", part, scan_error);
		well();
	}
}
static void odd_fuses(void)
{
	u8 good[sizeof efuse]; u32 found = 0;
	memcpy(good, efuse, sizeof efuse); on_again(); rtw_sta_remove(); gone(__LINE__);
	begin("fuses");
	for (int i = 0; i < 300; i++) {
		unsigned l = host_logs;
		memcpy(efuse, good, sizeof efuse);
		if (i == 0) memset(efuse, 0, sizeof efuse);
		else if (i == 1) memset(efuse, 0xff, sizeof efuse);
		else if (i % 3 == 0) for (u32 k = 0; k < sizeof efuse; k++) efuse[k] = (u8)rnd();
		else if (i % 3 == 1) for (int k = 0; k < 4; k++) efuse[rnd() % 24] ^= 1u << rnd() % 8;
		else {						/* well formed, every value random */
			u8 all[256]; u32 o = 0; memset(efuse, 0xff, sizeof efuse);
			for (u32 k = 0; k < 256; k++) all[k] = (u8)rnd();
			efuse_put(&o, 0x10, all, 0xf0); if (rnd() % 2) efuse_put(&o, C->rfe_at, &C->rfe, 1);
		}
		int r = TIMED("probe", probe());
		if (!r) {
			found++;
			if (!TIMED("start", rtw_sta_start(NULL))) { seen(); odd_join(); traffic(5); if (i % 10 == 2) scan(); look(3); rtw_sta_leave(3); }
			TIMEDV("stop", rtw_sta_stop()); rtw_os_bus_master(NULL, false); rtw_sta_remove();
		}
		gone(__LINE__);
		OK(host_logs - l <= LINES_MOST);
	}
	printf("  %u of 300 cards with odd fuses were taken\n", found);
	memcpy(efuse, good, sizeof efuse); lines = host_logs;
	OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
}
static void odd_frozen(void)			/* a register that never gets ready, at the first look and later */
{
	static const u32 at[] = { 0x04, 0x30, 0x80, 0x1cc, 0x204, 0x208, 0x224, 0x3b4, 0x3f0, 0x670, 0x1208, 0x1700, 0x1708, 0x100, 0xf0, 0x0, 0x8, 0x1c, 0x2dbc, 0x2d9c, 0x1b98, 0xc50, 0xc80, 0xe94, 0xeac, 0xd00, 0x1b08, 0x1bf0, 0x2808, 0x3c08, 0xcf8, 0xc94 };
	for (u32 i = 0; i < ARRAY_SIZE(at); i++) {
		static char what[40]; snprintf(what, sizeof what, "register %x frozen", at[i]);
		begin(what); odd_only = at[i]; odd = FROZEN;
		look(5); scan(); on_again(); if (!TIMED("start", rtw_sta_start(NULL))) { seen(); odd_join(); traffic(5); look(5); rtw_sta_leave(3); }
		TIMEDV("stop", rtw_sta_stop()); rtw_sta_remove(); gone(__LINE__);
		if (!TIMED("probe", probe())) rtw_sta_remove();
		gone(__LINE__);
		odd = TRUE_WORD; OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
	}
}
static void odd_slow(void)
{
	on_again(); rtw_sta_remove(); gone(__LINE__); begin("slow fuses"); odd = SLOW;
	if (!TIMED("probe", probe())) rtw_sta_remove();
	gone(__LINE__); odd = TRUE_WORD; OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
}
static void odd_lost(void)			/* one frame's number is lost: one complaint, not one for every frame from then on */
{
	u8 f[sizeof beacon + 4] = { 0 }; memcpy(f, beacon, sizeof beacon);
	begin("a lost frame");
	rtw_os_lock(); rxtag = (rxtag + 5) % 8192; rtw_os_unlock();
	for (int i = 0; i < 60; i++) { rtw_os_lock(); bool in = card_rx(0, 0, 0, 4, f, sizeof f); rtw_os_unlock(); if (!in) i--; usleep(200); }
	odd_drain(); OK(host_logs - lines <= 2); if (host_logs - lines > 2) printf("  %u lines for one lost frame, last: %s", host_logs - lines, host_last);
	well();
}
static void odd_memory(void)
{
	int k; bool all;
	begin("no memory in use");
	for (k = 1; k < 60; k++) { lines = host_logs; no_memory = k; traffic(20); scan(); look(2); on_again(); if (!rtw_sta_start(NULL)) { seen(); if (odd_join()) { traffic(20); look(2); } } well(); if (k % 10 == 0) { on_again(); rtw_sta_remove(); gone(__LINE__); OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well(); } }
	begin("no blocks in use");
	for (k = 1; k < 12; k++) { lines = host_logs; host_dma_fail = k; for (int i = 0; i < 40; i++) traffic(50); scan(); on_again(); if (!rtw_sta_start(NULL)) { seen(); odd_join(); traffic(50); } well();
		on_again(); rtw_sta_remove(); gone(__LINE__); OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well(); if (getenv("DBG")) printf("k %d bad %d\n", k, bad); }
	on_again(); rtw_sta_remove(); gone(__LINE__); begin("no memory at the start");
	for (k = 1; k < 3000; k++) {
		lines = host_logs; no_memory = k; int r = probe();
		if (!r && !rtw_sta_start(NULL)) { seen(); odd_join(); }
		all = no_memory > 0; no_memory = 0;
		if (!r) { rtw_sta_leave(3); rtw_sta_stop(); rtw_os_bus_master(NULL, false); rtw_sta_remove(); }
		gone(__LINE__); OK(host_logs - lines <= LINES_MOST);
		if (all) break;
	}
	OK(all); printf("  probe, start and joining take %d pieces of memory; without any one of them nothing is left behind\n", k - 1);
	lines = host_logs; OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
}

/* no memory for one piece of a scan: the 8822C hands its firmware a list of packets, and every one of them comes back */
static void odd_short(void)
{
	begin("no memory for a scan");
	for (int k = 1; k < 16; k++) {
		lines = host_logs; no_memory = k; scan(); no_memory = 0;
		on_again(); rtw_sta_remove(); gone(__LINE__); OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
	}
	begin("no packets for a scan");
	for (int k = 0; k < 8; k++) {				/* all but K are taken, and there is no block for new ones */
		static struct sk_buff *held[4096]; int n = 0;
		lines = host_logs; rtw_os_lock();
		while (n < 16) held[n++] = dev_alloc_skb(1000);	/* (first, or there may be fewer than K free ones just then) */
		host_dma_fail = -1;
		while (n < 4096 && (held[n] = dev_alloc_skb(1000))) n++;
		OK(n < 4096);
		for (int i = 0; i < k && n; i++) kfree_skb(held[--n]);
		rtw_os_unlock(); scan();
		rtw_os_lock(); while (n) kfree_skb(held[--n]);
		host_dma_fail = 0; rtw_os_unlock();
		on_again(); rtw_sta_remove(); gone(__LINE__); OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); well();
	}
}

int main(void)
{
	static const struct { const char *name; void (*run)(void); } parts[] = { { "messages", odd_messages }, { "frames", odd_frames }, { "indexes", odd_indexes },
		{ "registers", odd_registers }, { "starts", odd_starts }, { "paths", odd_paths }, { "settings", odd_settings }, { "scan", odd_scan }, { "fuses", odd_fuses }, { "frozen", odd_frozen }, { "slow", odd_slow }, { "lost", odd_lost }, { "short", odd_short }, { "memory", odd_memory } };
	const char *want = getenv("CHIP"), *only = getenv("ODD"); unsigned long t;
	host_fw_dir = getenv("RTW88_FW");
	if (!host_fw_dir) { printf("rtw88: no RTW88_FW, nothing tested\n"); return 2; }
	if (getenv("SEED")) seed = (u64)atol(getenv("SEED")) * 0x9e3779b97f4a7c15ull | 1;
	for (unsigned i = 0; want && i < ARRAY_SIZE(chips); i++) if (!strcmp(chips[i].name, want)) C = &chips[i];
	if (rtw_os_firmware(C->fw, &fwfile, &fwlen)) { printf("no %s\n", C->fw); return 1; }
	setlinebuf(stdout); make_efuse(); rtw_lnx_start(); host_threads(); host_quiet = !getenv("LOUD");
	pthread_create(&t, NULL, irq_thread_main, NULL);
	OK(probe() == 0); OK(rtw_sta_start(NULL) == 0); begin("nothing odd"); well();
	if (bad) { printf("rtw88 %s: does not even work without oddities\n", C->name); exit(1); }
	for (unsigned i = 0; i < ARRAY_SIZE(parts); i++) {
		if (only && strcmp(only, parts[i].name)) continue;
		int b = bad; longest = most_lines = 0; faults = 100;		/* what the card complains of doesn't count here */
		parts[i].run();
		printf("%s odd %s: longest %u.%u s, %u lines at most\n", bad == b ? "ok  " : "FAIL", parts[i].name, (u32)(longest / NSEC_PER_SEC), (u32)(longest / 100000000 % 10), most_lines);
	}
	printf("rtw88 %s odd: %d checks, %d failed\n", C->name, checks, bad);
	exit(bad != 0);
}
