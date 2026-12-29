/*
 * sending_card.c: the card of test_sending.cpp, below Realtek's own code. It keeps the frames it is given until the test lets it send,
 * and looks at each one only then: is it encrypted, and does the card still have the key at that moment.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main test_rtw89_main
#include "test_rtw89.c"
#undef main

void rtw_firmware_spoke(struct rtw89_dev *dev, const struct sk_buff *c2h);	/* rtw89_watch.c */
#define ROOM 512
static struct { struct sk_buff *s; bool enc; } has[2 * ROOM]; static unsigned from, to;
struct card_counts { unsigned long data, clear, keyless, eapol, bye, early, lost, back, thrown, orphans; } card_seen;	/* EARLY: new keys before the old one was told gone */
int card_lose, card_dumb;	/* LOSE: one report in so many gets lost, -1: the last before the card has nothing left. DUMB: it always says it has some */
int card_stuck, card_has_key, card_slow;		/* SLOW: so many rounds of card_time() until a change of keys is done and told */
static struct { int left; bool key, gone; u8 number; } change;

static void take(struct sk_buff *s, bool enc)
{
	if (to - from >= ARRAY_SIZE(has)) { printf("FAIL: the card's ring runs over\n"); exit(1); }
	has[to % ARRAY_SIZE(has)].s = s; has[to++ % ARRAY_SIZE(has)].enc = enc;
}
static struct sk_buff *gone[4 * ROOM]; static unsigned ngone;	/* sent, but never reported */
static u32 room_left(void) { return to - from + ngone < ROOM ? ROOM - (to - from) - ngone : 0; }	/* (a lost report frees no place) */

/* the memory of addresses: which of the station's keys count */
static void told(const u8 *b, u8 cls, u8 func, u8 number)
{
	if (cls == H2C_CL_MAC_SEC_CAM && change.left && change.gone)
		card_seen.early++;
	if (cls == H2C_CL_MAC_SEC_CAM || cls == H2C_CL_MAC_ADDR_CAM_UPDATE)
		card_seen.orphans += to - from;				/* frames in the card while its keys change */
	if (cls != H2C_CL_MAC_ADDR_CAM_UPDATE || func != H2C_FUNC_MAC_ADDR_CAM_UPD)
		return;
	change.key = (b[8] & 1) && (b[40] & 3);				/* (places 0 and 1 are for pairwise keys) */
	change.number = number;
	change.left = card_slow + 1;
	change.gone = card_has_key && !change.key;
	if (!change.key)
		card_has_key = 0;					/* a key goes at once, and comes when the change is done */
}
static void changed(void)
{
	struct { __le32 w[3]; } a = { { cpu_to_le32(RTW89_C2H_CAT_MAC | RTW89_MAC_C2H_CLASS_INFO << 2 | RTW89_MAC_C2H_FUNC_DONE_ACK << 8), 0,
		cpu_to_le32(1u | H2C_CL_MAC_ADDR_CAM_UPDATE << 2 | H2C_FUNC_MAC_ADDR_CAM_UPD << 8 | (u32)change.number << 24) } };
	struct sk_buff c2h = { .data = (u8 *)&a, .len = sizeof a };
	card_has_key = change.key;
	rtw_firmware_spoke(dev, &c2h);
}

static unsigned dice(void) { static unsigned x = 1; return (x = x * 1103515245 + 12345) >> 16; }
unsigned card_asked, card_answers;		/* questions to the access point; the one it answers, 0: none */
static bool answer;
void (*card_on_mgmt)(void);			/* a question went out: called without the lock */
void (*card_answer)(const uint8_t *f, unsigned len);	/* what the access point says to it */
void card_pull(bool out) { rtw_os_lock(); S.dead = out; rtw_os_unlock(); }
static bool asked;
void (*card_sent)(const u8 *f, unsigned len, bool enc);	/* sees every frame that goes out (the card's lock is held); ENC: the card puts the key on it */
/* up to N frames go out, or are thrown away unsent */
static void out(unsigned n, bool sent)
{
	if (sent && !(regs[TXEN / 4] & TXEN_ALL))
		return;							/* it was told to send nothing */
	for (; n && from != to; n--, from++) {
		struct sk_buff *s = has[from % ARRAY_SIZE(has)].s;
		bool enc = has[from % ARRAY_SIZE(has)].enc;
		if (sent && card_sent)
			card_sent(s->data, s->len, enc);
		const struct ieee80211_hdr *h = (const void *)s->data;
		unsigned at = ieee80211_is_data_qos(h->frame_control) ? 26 : 24;
		if (IV && enc && ieee80211_is_data(h->frame_control)) {		/* without its header nobody can decrypt it */
			card_seen.clear += s->data[at + 3] != 0x20 || s->data[at + 2];
			at += IV;
		}
		if (sent && (h->frame_control & 0xfc) == 0xc0)
			card_seen.bye++;
		if (sent && (h->frame_control & 0xfc) == 0x40) {
			asked = true;
			if (++card_asked == card_answers)
				answer = true;
		}
		if (sent && ieee80211_is_data(h->frame_control)) {
			if (s->len > at + 8 && s->data[at + 6] == 0x88 && s->data[at + 7] == 0x8e) {
				card_seen.eapol++;
			} else {
				card_seen.data++;
				card_seen.clear += !enc || !(h->frame_control & IEEE80211_FCTL_PROTECTED);
				card_seen.keyless += enc && !card_has_key;
			}
		}
		if (sent)
			IEEE80211_SKB_CB(s)->flags |= IEEE80211_TX_STAT_ACK;
		card_seen.thrown += !sent;
		if (sent && (card_lose > 0 ? !(dice() % (unsigned)card_lose) : card_lose < 0 && from + 1 == to)) {
			if (ngone == ARRAY_SIZE(gone)) { printf("FAIL: too many lost\n"); exit(1); }
			gone[ngone++] = s; card_seen.lost++;
			continue;
		}
		ieee80211_tx_status_ni(S.hw, s);
	}
}
static void flushed(bool drop) { if (!card_stuck && drop) out(~0u, false); }
static bool idle_now(void) { return from == to && !card_dumb; }
static u32 back(void)
{
	u32 n = ngone;
	while (ngone)
		ieee80211_tx_status_ni(S.hw, gone[--ngone]);
	card_seen.back += n;
	return n;
}

/* the card's own time: called while the driver waits */
void card_time(unsigned n)
{
	rtw_os_lock();
	if (!card_stuck)
		out(n, true);
	if (change.left && !--change.left)
		changed();
	bool say = answer, tell = asked;
	answer = asked = false;
	rtw_os_unlock();
	if (tell && card_on_mgmt)
		card_on_mgmt();
	if (say && card_answer) {
		u8 f[24 + 12 + sizeof ies80] = { 0x50 };		/* a probe response, to us, from the access point */
		memcpy(f + 4, "\x00\xe0\x4c\x12\x34\x56", 6); memcpy(f + 10, ap, 6); memcpy(f + 16, ap, 6);
		memcpy(f + 36, ies80, sizeof ies80);
		card_answer(f, sizeof f);
	}
}
/* N commands that have nothing to do with keys: a real driver sends some ten a second */
void card_commands(unsigned n) { rtw_os_lock(); dev->fw.h2c_seq += n; rtw_os_unlock(); }
unsigned card_unreported(void) { unsigned n; rtw_os_lock(); n = ngone; rtw_os_unlock(); return n; }
unsigned card_keeps(void) { unsigned n; rtw_os_lock(); n = to - from; rtw_os_unlock(); return n; }
void card_on_sleep(void (*f)(void)) { host_on_sleep = f; }
void card_second(void) { rtw_sta_poll(); }
bool card_given_up(void) { return S.dead; }
unsigned card_limit(unsigned set) { return set ? S.meter.limit = set : S.meter.limit; }
/* power off and on */
void card_anew(void) { rtw_os_lock(); out(~0u, false); back(); card_stuck = card_lose = card_dumb = 0; regs[TXEN / 4] = ~0u; S.dead = false; rtw_os_unlock(); }

int card_begin(void)
{
	if (!begin())
		return 0;
	card_take = take; card_told = told; card_flush = flushed; card_room = room_left; card_idle = idle_now; card_back = back;
	card_anew();
	return 1;
}

/* a network in channel 36, up to the association */
int card_associate(uint8_t bssid[6])
{
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 0x11, .ies = ies80, .ies_len = sizeof ies80 };
	u8 beacon[12 + sizeof ies80] = { 0 };
	int r;
	memcpy(b.bssid, ap, 6); memcpy(bssid, ap, 6); memcpy(beacon + 12, ies80, sizeof ies80);
	rx(air(0x0080, (const u8 *)"\xff\xff\xff\xff\xff\xff", ap, ap, 1, beacon, sizeof beacon, 0, 5180));
	if ((r = rtw_sta_join(&b)) || (r = rtw_sta_authenticated()))
		return r;
	return rtw_sta_associated(0xc005, ies80, sizeof ies80);
}

/* a whole frame from the air, without its check sum; DEC: the card has decrypted it */
void card_hears(const u8 *f, unsigned len, bool dec)
{
	struct sk_buff *s;
	if (len < 24)
		return;
	s = air((u16)(f[0] | f[1] << 8), f + 4, f + 10, f + 16, (u16)((f[22] | f[23] << 8) >> 4), f + 24, len - 24, dec ? RX_FLAG_DECRYPTED : 0, 5180);
	s->data[22] = f[22];
	rx(s);
}
unsigned card_ies(const u8 **p) { *p = ies80; return sizeof ies80; }
void card_events(const struct rtw_sta_events *e, void *ctx) { rtw_os_lock(); S.ev = *e; S.evctx = ctx; rtw_os_unlock(); }
