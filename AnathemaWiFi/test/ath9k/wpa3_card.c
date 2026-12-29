/*
 * wpa3_card.c: the made-up AR9300 card of test_card.c for test/rtw89/test_wpa3.cpp: the driver and FreeBSD's hardware layer run above it, the
 * test hands it frames from the air and hears what it sends. Frames pass through the queues and descriptors as in a real card; time is the
 * test's. CHIP=AR9380 AR9485 AR9580 AR9462 QCA9565 AR1111.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main card_main
#define card_time own_time
#include "test_card.c"
#undef card_time
#undef main
char *getenv(const char *); int setlinebuf(void *);

int card_slow; unsigned card_asked, card_answers;		/* (what the other rig has) */
void (*card_sent)(const u8 *f, unsigned len, bool enc);		/* sees every frame that goes out; ENC: the card puts the key on it */
bool card_failed;						/* the next frame from the air: under a key the card has, but nobody checked its code */
static u32 passed_on, which;

/* the card sends, and the interrupts. Called with the lock held */
static bool turn(void)
{
	bool busy = false;
	for (int q = 0; q < 10; q++) busy |= txn[q] != 0;
	if (!dead) card_tx();
	for (int i = 0; i < 1000 && (line() || host_kicked); i++) {
		bool l = line();
		busy = true; host_kicked = 0;
		for (int r = rtw_lnx_interrupt(l), k = 0; r & RTW_LNX_MORE && k < 10000; k++) r = rtw_lnx_interrupt(0);
	}
	return busy;
}
static void *turns_thread(void *x)				/* the driver's threads wait for what they bring while the test waits for those */
{
	host_mem_spare = true;
	for (;;) { rtw_os_lock(); turn(); rtw_os_unlock(); usleep(50); }
	return x;
}
void card_time(unsigned most)
{
	rtw_os_lock();
	for (int i = 0; i < 2000 && turn(); i++) ;
	if (nsent - passed_on > ARRAY_SIZE(sent)) { printf("FAIL: frames sent that nobody has seen\n"); exit(1); }
	for (; passed_on != nsent; passed_on++) {
		u8 f[sizeof sent[0].d]; u32 n = sent[passed_on % 2048].len;
		memcpy(f, sent[passed_on % 2048].d, n);
		if ((f[0] & 0x8c) == 0x88 && n >= 28) { memmove(f + 26, f + 28, n - 28); n -= 2; }	/* the filler behind the header stays in the card */
		if (card_sent) card_sent(f, n, sent[passed_on % 2048].has_key);
	}
	rtw_os_unlock();
}
static void (*slept)(void);
static void doze(void) { static u32 n; if (!rtw_wiphy_held() || !(++n % 50)) slept(); }		/* (the hardware layer's own waits are a few us each) */
void card_on_sleep(void (*f)(void)) { slept = f; host_on_sleep = doze; }
void card_anew(void) { rtw_os_lock(); turn(); passed_on = nsent; S.dead = false; dead = false; rtw_os_unlock(); }
void card_pull(bool out) { rtw_os_lock(); dead = out; rtw_os_unlock(); }
unsigned card_faults(void) { return faults + outside; }
unsigned card_channel(void) { return 1; }
unsigned card_device(void) { return cards_known[which].id; }
unsigned card_ies(const uint8_t **p) { *p = beacon_ht + 36; return sizeof beacon_ht - 36; }
void card_events(const struct rtw_sta_events *e, void *ctx) { rtw_os_lock(); S.ev = *e; S.evctx = ctx; rtw_os_unlock(); }

/* a whole frame from the air, without its check sum; DEC: the key it is under is the one the card has */
void card_hears(const uint8_t *f, unsigned len, bool dec)
{
	u8 b[2048] = { 0 };
	const bool data = (f[0] & 0x0c) == 8;
	const unsigned hl = data && f[0] & 0x80 ? 26 : 24, pad = hl & 3;
	u32 word = 0;
	if (len < hl || len + pad > sizeof b) return;
	memcpy(b, f, hl); memcpy(b + hl + pad, f + hl, len - hl);
	rtw_os_lock();
	if (data && f[1] & 0x40 && len > hl + 4) word = R(0x8800 + 32 * (f[4] & 1 ? f[hl + 3] >> 6 : 4));
	/* CARD_FAILED: a new signal came right behind the frame. The card says so, and says nothing about the code */
	card_rx_as(b, len + pad, 0x0b, dec && !card_failed ? word : word ^ 1, card_failed ? 1 | 0x10 | 23 << 8 | 1 << 18 : 0, false);
	for (int i = 0; i < 100 && turn(); i++) ;
	rtw_os_unlock();
}

int card_begin(void)
{
	const char *want = getenv("CHIP"); unsigned long t; int r;
	for (unsigned i = 0; want && i < ARRAY_SIZE(cards_known); i++) if (!strcmp(cards_known[i].name, want)) which = i;
	setvbuf(stdout, NULL, 1, 0); host_quiet = 1;
	memcpy(beacon_ht, beacon, sizeof beacon);
	{ u8 *e = beacon_ht + sizeof beacon; e[0] = 45; e[1] = 26; e[2] = 0x2c; e[4] = 0x13; e[5] = e[6] = 0xff; e[28] = 61; e[29] = 22; e[30] = 1; }
	host_on_master = on_master; other_ap = true;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, turns_thread, NULL);
	r = plug(which); if (!r) r = rtw_sta_start(NULL);
	if (r) { printf("FAIL: ath9k %s does not start: %d, %s\n", cards_known[which].name, r, host_last); exit(1); }
	usleep(20000);
	card_anew();
	return 1;
}
