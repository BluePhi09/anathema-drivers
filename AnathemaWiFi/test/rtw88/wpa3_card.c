/*
 * wpa3_card.c: the made-up Wi-Fi 5 card of test_card.c for test/rtw89/test_wpa3.cpp: Realtek's own code runs above it, the test hands it
 * frames from the air and hears what it sends. Frames pass through the rings and descriptors as in a real card; time is the test's.
 * CHIP=8821c 8822b 8822c 8723d 8723b, RTW88_FW=directory with the firmware.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main card_main
#define host_mmio_write card_write
#include "test_card.c"
#undef host_mmio_write
#undef main

int card_slow; unsigned card_asked, card_answers;		/* (what the other rig has) */
void (*card_sent)(const u8 *f, unsigned len, bool enc);		/* sees every frame that goes out; ENC: the card puts the key on it */
bool card_failed;						/* the next frame from the air: under a key the card has, but its check value is wrong */
static u32 passed_on;

/* the interrupts and what the card has sent since the last time. Called with the lock held */
static void serve(void)
{
	for (int i = 0; i < 1000; i++) {
		bool line = irq_line();
		if (!line && !host_kicked) break;
		host_kicked = 0;
		for (int r = rtw_lnx_interrupt(line), k = 0; r & RTW_LNX_MORE && k < 10000; k++) r = rtw_lnx_interrupt(0);
	}
}
static void *interrupts(void *x)				/* the driver's threads wait for what they bring while the test waits for those */
{
	host_mem_spare = true;
	for (;;) { rtw_os_lock(); serve(); rtw_os_unlock(); usleep(50); }
	return x;
}
static bool has_key_for(const u8 *to)				/* a pairwise key for TO lies in the card's table (bit 15: in use, 6: a group's) */
{
	for (int i = 0; i < 256; i += 8)
		if (cam[i] >> 15 & 1 && !(cam[i] >> 6 & 1) && (cam[i] >> 16 | cam[i + 1] << 16) == get_unaligned_le32(to)) return true;
	return false;
}
/* a frame goes out when the driver rings for it: does the card have the key at that moment */
static bool keyed[2048];
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 k = nsent;
	card_write(p, size, v);
	for (; k != nsent; k++) {
		const u32 sec = sent[k % 2048].w[1] >> 22 & 3;
		keyed[k % 2048] = sec == 3;
		if (sec && (sec != 3 || !has_key_for(sent[k % 2048].d + 4))) { printf("FAIL: frame %02x under a key the card has not (kind %u)\n", sent[k % 2048].d[0], sec); exit(1); }
	}
}
void card_time(unsigned most)
{
	rtw_os_lock();
	serve();
	for (; passed_on != nsent; passed_on++)
		if (card_sent) card_sent(sent[passed_on % 2048].d, sent[passed_on % 2048].len, keyed[passed_on % 2048]);
	serve();
	rtw_os_unlock();
}
static void (*slept)(void);
static void nap(void) { static u32 n; if (!rtw_wiphy_held() || !(++n % 50)) slept(); }	/* (the radio's own settings poll every few us) */
void card_on_sleep(void (*f)(void)) { slept = f; host_on_sleep = nap; }
void card_anew(void) { rtw_os_lock(); serve(); passed_on = nsent; S.dead = false; absent = false; rtw_os_unlock(); }
void card_pull(bool out) { rtw_os_lock(); absent = out; rtw_os_unlock(); }
unsigned card_faults(void) { return faults; }
unsigned card_channel(void) { return C->old ? 1 : 36; }
unsigned card_device(void) { return C->id; }
unsigned card_ies(const uint8_t **p) { *p = beacon + 36; return 36; }
void card_events(const struct rtw_sta_events *e, void *ctx) { rtw_os_lock(); S.ev = *e; S.evctx = ctx; rtw_os_unlock(); }

/* a whole frame from the air, without its check sum; DEC: the card has decrypted it (it leaves header and MIC where they are) */
void card_hears(const uint8_t *f, unsigned len, bool dec)
{
	u8 b[2048] = { 0 };
	const u32 enc = !(f[1] & 0x40) ? 0 : dec ? 4u << 20 : 4u << 20 | 1u << 27;
	if (len < 24 || len + 4 > sizeof b) return;
	memcpy(b, f, len);
	rtw_os_lock();
	if (f[0] == 0x80 && !S.joined) {			/* heard in a scan, on the channel it was sent on */
		struct sk_buff *s = dev_alloc_skb(len + 4);
		if (s) {
			skb_put_data(s, b, len + 4);
			memset(IEEE80211_SKB_RXCB(s), 0, sizeof(struct ieee80211_rx_status)); IEEE80211_SKB_RXCB(s)->freq = C->old ? 2412 : 5180; IEEE80211_SKB_RXCB(s)->band = C->old ? 0 : 1;
			ieee80211_rx_napi(S.hw, NULL, s, NULL);
		}
		serve(); rtw_os_unlock();
		return;
	}
	if (!card_rx(enc | (card_failed ? 1u << 15 : 0), 0, 0, 4, b, len + 4)) { serve(); card_rx(enc | (card_failed ? 1u << 15 : 0), 0, 0, 4, b, len + 4); }
	serve();
	rtw_os_unlock();
}

int card_begin(void)
{
	const char *want = getenv("CHIP"); unsigned long t; int r;
	host_fw_dir = getenv("RTW88_FW");
	if (!host_fw_dir) return 0;
	for (unsigned i = 0; want && i < ARRAY_SIZE(chips); i++) if (!strcmp(chips[i].name, want)) C = &chips[i];
	if (rtw_os_firmware(C->fw, &fwfile, &fwlen)) { printf("FAIL: no %s\n", C->fw); exit(1); }
	setlinebuf(stdout); host_quiet = 1;
	make_efuse(); host_on_master = on_master;
	rtw_lnx_start(); host_threads();
	pthread_create(&t, NULL, interrupts, NULL);
	r = probe(); if (!r) r = rtw_sta_start(NULL);
	if (r) { printf("FAIL: rtw88 %s does not start: %d, %s\n", C->name, r, host_last); exit(1); }
	usleep(20000);
	card_anew();
	return 1;
}
