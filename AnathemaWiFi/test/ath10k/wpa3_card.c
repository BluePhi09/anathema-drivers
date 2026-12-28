/*
 * wpa3_card.c: the made-up card of card.c and test_card.c for test/rtw89/test_wpa3.cpp: the driver runs above it with the real firmware
 * files, the test hands it frames from the air and hears what it sends. Protected management frames are sealed and opened in card.c, as the
 * firmware does it. Time is the test's. CARD=6174 (default), 6174old, 6164, 9377: only the first one's firmware can do that.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
/* (the test's names for other things than card.h's; card.c is compiled with the same two) */
#define card_sent card_outbox
#define card_faults card_complaints
#define card_main card_turns_thread
#define ath10k_os_smbios rig_smbios		/* the backend has its own */
#define main tests_main
#include "test_card.c"
#undef main
#undef card_faults
#undef card_sent
int setvbuf(void *, char *, int, unsigned long);

int card_slow; unsigned card_asked, card_answers;		/* (what the other rig has) */
void (*card_sent)(const u8 *f, unsigned len, bool enc);		/* sees every frame that goes out; ENC: the card puts the key on it */
bool card_failed;						/* the next frame from the air: the card says that its code is wrong */
static u32 passed_on;

/* the card's part, and the interrupts. Called with the lock held. false: nothing happened */
static bool turn(void)
{
	const u32 were = card_nsent, before = (u32)card_left();
	bool busy = false;
	card_step();
	for (int i = 0; i < 1000; i++) {
		bool l = card_irq();
		if (!l && !host_kicked) break;
		busy = true; host_kicked = 0;
		for (int r = rtw_lnx_interrupt(l), k = 0; r & RTW_LNX_MORE && k < 10000; k++) r = rtw_lnx_interrupt(0);
	}
	return busy || were != card_nsent || before || card_left();
}
static void till_quiet(void) { for (int i = 0, still = 0; i < 2000 && still < 4; i++) still = turn() ? 0 : still + 1; }
static void *turns_thread(void *x)				/* the driver's threads wait for what they bring while the test waits for those */
{
	host_mem_spare = true;
	for (u32 n = 1;; n++) {
		rtw_os_lock(); turn();
		/* without a card nobody answers, and the driver waits to its limits; the test's clock stands still in there */
		if (card_sw.gone && !(n % 64)) { rtw_os_delay_us(64000); rtw_os_wake(NULL); }
		rtw_os_unlock(); card_turns++; irq_turns++; if (host_clock == turn_clock) turn_over(); usleep(20);
	}
	return x;
}
void card_time(unsigned most)
{
	(void)most;
	rtw_os_lock();
	till_quiet();
	if (card_nsent - passed_on > SENT) { printf("FAIL: frames sent that nobody has seen\n"); exit(1); }
	for (; passed_on != card_nsent; passed_on++) {
		const struct card_outbox *s = &card_outbox[passed_on % SENT];
		/* data frames go down in clear with the protected bit set: the firmware puts the key on them. Management frames are ready */
		if (card_sent) card_sent(s->d, s->len, !s->mgmt && s->d[1] & 0x40);
	}
	rtw_os_unlock();
}
static void (*slept)(void);
static void doze(void) { static u32 n; if (!rtw_wiphy_held() || !(++n % 50)) slept(); }
void card_on_sleep(void (*f)(void)) { slept = f; host_on_sleep = doze; }
void card_anew(void) { rtw_os_lock(); card_sw.gone = false; till_quiet(); passed_on = card_nsent; S.dead = false; rtw_os_unlock(); }
void card_pull(bool out) { rtw_os_lock(); card_sw.gone = out; rtw_os_unlock(); }
unsigned card_faults(void) { return card_complaints; }
unsigned card_channel(void) { return 36; }
unsigned card_device(void) { return card_type->id; }
unsigned card_ies(const uint8_t **p) { static const u8 rates[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c }; *p = rates; return sizeof rates; }
void card_events(const struct rtw_sta_events *e, void *ctx) { rtw_os_lock(); S.ev = *e; S.evctx = ctx; rtw_os_unlock(); }

/* a whole frame from the air, without its check sum. DEC: a data frame is under the key the card has; for management frames it finds out */
void card_hears(const uint8_t *f, unsigned len, bool dec)
{
	const unsigned hl = f[0] & 0x80 ? 26 : 24, sealed = f[1] & 0x40 ? 8 : 0;
	rtw_os_lock();
	if ((f[0] & 0x0c) != 8) card_hears_mgmt(5180, f, len, card_failed);
	else if (len > hl + 2 * sealed) {
		struct card_rx r = { .hdr = f, .hlen = hl + sealed, .body = f + hl + sealed, .len = len - hl - 2 * sealed, .first = true, .last = true, .clear = !sealed, .decrypt_err = sealed && (!dec || card_failed) };
		memcpy(r.da, f + 4, 6); memcpy(r.sa, f + 16, 6);
		if (card_receive(&r, 1)) printf("  (no room for a frame from the air)\n");
	}
	till_quiet();
	rtw_os_unlock();
}

int card_begin(void)
{
	const char *want = getenv("CARD"); unsigned long t; int r;
	card_type = types;
	for (unsigned i = 0; want && i < ARRAY_SIZE(types); i++) if (!strcmp(types[i].name, want)) card_type = &types[i];
	host_fw_dir = getenv("ATH10K_FW");
	if (!host_fw_dir) return 0;
	setvbuf(stdout, NULL, 1, 0); host_quiet = getenv("LOUD") ? 0 : 1;
	host_on_master = on_master; host_clock = turn_clock;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, turns_thread, NULL);
	r = probe(); if (!r) r = rtw_sta_start(NULL);
	if (r) { printf("FAIL: ath10k %s does not start: %d, %s\n", card_type->name, r, host_last); exit(1); }
	usleep(20000);
	card_anew();
	return 1;
}
