/*
 * test_card.c: the whole driver for Intel's Wireless-N 105 and 2230 and the Advanced-N 6235 (src/dvm with the station code) over a
 * made-up card (card.h): it loads its firmware, answers commands, sends, receives and interrupts some rounds
 * late, and it can lose reports and interrupts, stand still or be pulled out. Behind it is an access point that keeps the books of a
 * block ack session as 802.11 says and complains about whatever a real one would drop.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define SENT_EXTERN
#include "../host/unset.h"
#include "../../src/dvm/dvm_sta.c"
#include "../rtw89/os_host.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); int usleep(unsigned); unsigned alarm(unsigned); void (*signal(int, void (*)(int)))(int); void _exit(int) __attribute__((noreturn)); int fflush(void *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);

static int bad, checks;
static const char *volatile at = "the start"; static volatile int at_line;
#define OK(c) do { checks++; at = __func__; at_line = __LINE__; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

/* ---- the card ---- */
static const struct { u16 id; u32 srev; bool five, coex; u32 ant; const char *fw, *name; } cards_known[] = { { 0x088e, 11 << 4, true, true, 3, "iwlwifi-6000g2b-6.ucode", "6235" },
	{ 0x0887, 12 << 4, false, true, 1, "iwlwifi-2030-6.ucode", "2230" }, { 0x0894, 17 << 4, false, false, 1, "iwlwifi-105-6.ucode", "105" }, { 0x088f, 11 << 4, true, true, 3, "iwlwifi-6000g2b-6.ucode", "6235, the other id" } };
static u32 regs[sizeof host_bar / 4], srev, outside, faults;
#define R(a) regs[(a) / 4]
static u32 odd, dies_at, nread, faulty_chip;	/* ODD: one answer in so many is nonsense; DIES_AT: only ones from this read on; FAULTY_CHIP: so many times it reports a fault */
#define FAULT(f, ...) do { if (!odd && faults++ < 20) printf("card: " f "\n", ##__VA_ARGS__); } while (0)
static u32 tx_wait, isr;
static struct { u8 d[2400]; u32 len, key, air, aes; bool has_key; } sent[2048]; static u32 nsent, received, no_room;
static bool answers = true, no_irq, stuck, stuck_for_good, dead; static u32 lose_report, lose_status, lost_reports, seed = 1, slow = 3, pace;	/* PACE: turns per chain */
static u32 rnd(u32 n) { seed = seed * 1103515245 + 12345; return (seed >> 16 & 0x7fff) % n; }
/* ---- the access point ---- */
static const u8 ap[6] = { 2, 0, 0, 0, 0, 9 }, me[6] = { 0, 3, 0x7f, 0x11, 0x22, 0x33 };
static u32 key_word(const u8 *key) { return get_unaligned_le32(key); }
struct session { bool on; u16 start, sb_start; u64 have, sb_map; struct { u32 index, key; u64 pn; } slot[64]; u16 last; bool any; u16 skipped; u32 next, key; u64 pn; };
static struct {
	struct session t[8];
	bool secure, refuses, silent; u32 lose, never;				/* LOSE: one frame in so many; NEVER: the number of one that never arrives (tid 0) */
	u32 frames, holes, wrong, dups, aggrs, in_aggrs, most, bars, asked, delbas, eapol, clear, plain, by_key[2], keys[2];
	struct { u8 d[64]; u32 len; } owed[8]; u32 nowed;
} net;
static void ap_deliver(struct session *t, u32 index, u32 key, u64 pn)
{
	if (key != t->key) { t->key = key; t->pn = 0; }
	if (pn <= t->pn) FAULT("the packet number goes back: %llx after %llx, frame %u", (unsigned long long)pn, (unsigned long long)t->pn, index);
	t->pn = pn;
	if (index < t->next) { if (net.wrong++ < 5) printf("card: frame %u behind frame %u\n", index, t->next - 1); return; }
	net.holes += index - t->next; t->next = index + 1; net.frames++;
}
static void ap_forward(struct session *t)
{
	for (; t->have & 1; t->have >>= 1, t->start = (t->start + 1) & 0xfff) ap_deliver(t, t->slot[t->start & 63].index, t->slot[t->start & 63].key, t->slot[t->start & 63].pn);
}
static void ap_window(struct session *t, u16 sn)					/* what is before SN won't come any more */
{
	for (; ((sn - t->start) & 0xfff) - 1u < 2047; t->have >>= 1, t->start = (t->start + 1) & 0xfff)
		if (t->have & 1) ap_deliver(t, t->slot[t->start & 63].index, t->slot[t->start & 63].key, t->slot[t->start & 63].pn);
	ap_forward(t);
}
static void ap_answer(const u8 *f, u32 len) { if (net.nowed < 8) { memcpy(net.owed[net.nowed].d, f, len); net.owed[net.nowed++].len = len; } }
static bool away;						/* it hears nothing of this chain */
static bool in_aggregate;
static bool ap_takes(const u8 *d, u32 len, u32 key)				/* true: acknowledged */
{
	const u32 hl = d[0] & 0x80 ? 26 : 24;
	bool lost = away || (net.lose && rnd(net.lose) == 0), ack_lost = lost && !away && rnd(3) == 0;
	if (d[4] & 1) return true;
	if (!answers || (lost && !ack_lost)) return false;
	if (memcmp(d + 4, ap, 6)) { FAULT("a frame for somebody else"); return false; }
	if (d[0] == 0x84) {
		struct session *t = &net.t[d[17] >> 4 & 7];
		if (len != 20 || !(d[16] & 4) || memcmp(d + 10, me, 6)) FAULT("a block ack request that makes no sense");
		if (!t->on) return false;
		net.bars++; t->skipped = 0; ap_window(t, get_unaligned_le16(d + 18) >> 4);
		t->sb_start = t->start; t->sb_map = 0;
		return !ack_lost;
	}
	if ((d[0] & 0x0c) == 0 && (d[0] & 0xf0) == 0xd0 && d[24] == 3) {	/* block ack: asked for, or ended */
		u8 a[33] = { 0xd0, 0 }; u16 v = get_unaligned_le16(d + 27);
		if (d[25] == 2) { net.t[d[27] >> 4 & 7].on = false; if (d[27] & 8 || d[28] & 8) net.delbas++; net.t[d[28] >> 4 & 7].on = false; }
		if (d[25]) return !ack_lost;
		net.asked++;
		if (net.silent) return !ack_lost;
		memcpy(a + 4, me, 6); memcpy(a + 10, ap, 6); memcpy(a + 16, ap, 6); a[24] = 3; a[25] = 1; a[26] = d[26]; a[27] = net.refuses ? 37 : 0;
		put_unaligned_le16((u16)(2 | (v & 0x3c) | 64 << 6), a + 29);
		if (!net.refuses) {
			struct session *t = &net.t[v >> 2 & 7];
			t->on = true; t->start = t->sb_start = get_unaligned_le16(d + 31) >> 4; t->have = t->sb_map = t->skipped = 0;
		}
		ap_answer(a, sizeof a);
		return !ack_lost;
	}
	if ((d[0] & 0x0c) != 8 || (d[0] & 0x40)) return !ack_lost;
	struct session *t = &net.t[hl == 26 ? d[24] & 7 : 0];
	const u8 *v = d + hl + (hl & 3), *p = v;
	u16 sn = get_unaligned_le16(d + 22) >> 4;
	u32 index; u64 pn = 0;
	if (net.secure && !(d[1] & 0x40)) { net.clear++; FAULT("a frame in clear text"); }
	if (d[1] & 0x40) { pn = v[0] | (u64)v[1] << 8 | (u64)get_unaligned_le32(v + 4) << 16; if (v[3] != 0x20 || v[2]) FAULT("no cipher header"); p += 8; }
	if (get_unaligned_le16(p + 6) == 0x8e88) { net.eapol++; return !ack_lost; }
	p += 8 - 14;								/* where the Ethernet header would begin */
	index = get_unaligned_le32(p + 40);
	if (net.never && index == net.never && hl == 26 && !(d[24] & 7)) return false;
	for (u32 k = 44, l = 60 + index % 1455; k < l || k == 44; k++) if (len != (u32)(p - d) + l || (k < l && p[k] != (u8)(index + k))) { FAULT("frame %u is damaged", index); return true; }
	net.by_key[0] += key == net.keys[0]; net.by_key[1] += key == net.keys[1];
	if (!t->on) {
		if ((d[1] & 8) && t->any && t->last == sn) net.dups++; else ap_deliver(t, index, key, pn);
		t->any = true; t->last = sn;
		return !ack_lost;
	}
	u16 at = (sn - t->sb_start) & 0xfff;
	if (at < 64) t->sb_map |= 1ull << at;
	else if (at < 2048) { at -= 63; t->sb_map = at < 64 ? t->sb_map >> at : 0; t->sb_start = (t->sb_start + at) & 0xfff; t->sb_map |= 1ull << 63; }
	at = (sn - t->start) & 0xfff;
	if (at >= 2048 || (at < 64 && t->have >> at & 1)) { net.dups++; return !ack_lost; }
	/* sent singly, on its way since before the agreement: it moves the window, as the standard has it. In an aggregate only past frames the card gave up, until the request about them comes */
	if (at >= 64) { if (in_aggregate && at >= 64 + t->skipped) FAULT("tid %u: number %u is beyond the window from %u on", hl == 26 ? d[24] & 7 : 0, sn, t->start); ap_window(t, (sn - 63) & 0xfff); }
	t->have |= 1ull << ((sn - t->start) & 0xfff);
	t->slot[sn & 63].index = index; t->slot[sn & 63].key = key; t->slot[sn & 63].pn = pn;
	ap_forward(t);
	return !ack_lost;
}

#include "card.h"
static u8 beacon[] = { 0x80, 0, 0, 0, 255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 9, 2, 0, 0, 0, 0, 9, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 100, 0, 1, 0, 0, 4, 't', 'e', 's', 't', 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c,
	0xdd, 0x18, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 };
static u8 beacon_ht[sizeof beacon + 28 + 24]; static bool feed, ht; static u32 interrupts;
/* Time is the card's: it goes on by a tenth of a millisecond with every turn the card gets, for the driver as for the tests. With the PC's
 * clock a busy PC gave the card no turn for "seconds", and the driver rightly took it for one that stands still. (Real cards wait for nobody) */
#define TURN_US 100
extern u64 (*host_clock)(void); extern bool (*host_sleeps)(u64 us);
static u32 kicks; static bool starved; static volatile bool nap; static __thread bool is_card;
static u64 card_turns(void) { return __atomic_load_n(&turns, __ATOMIC_ACQUIRE); }
static u64 card_clock(void) { return card_turns() * TURN_US * 1000; }
static bool card_time(u64 us)						/* until so much of it is over; not for the card's own thread */
{
	if (is_card) return false;
	for (u64 end = card_turns() + us / TURN_US + 1; card_turns() < end; ) usleep(20);
	return true;
}
static void *irq_thread(void *x)
{
	bool again = false;
	is_card = true;
	for (u32 round = 0;; round++) {
		rtw_os_lock();
		kicks += host_kicked;
		__atomic_add_fetch(&turns, 1, __ATOMIC_RELEASE);
		bool work = false;
		work = sending();
		if (nap && work) { nap = false; rtw_os_unlock(); usleep(200000); rtw_os_lock(); }	/* its thread gets no processor, with chains in hand */
		if (!dead) {
			card_turn();
			if (net.nowed && round % 4 == 0 && host_master && room() > 2 && !(scan.on && !scan.home)) { card_rx(net.owed[0].d, net.owed[0].len, 0x0b); memmove(net.owed, net.owed + 1, --net.nowed * sizeof net.owed[0]); }
			if (feed && round % 16 == 0 && host_master) { if (ht) card_rx(beacon_ht, sizeof beacon_ht, 0x0b); else card_rx(beacon, sizeof beacon, 0x0b); }
		}
		if (line() || host_kicked || again) {
			interrupts += line();
			int r;
			host_kicked = 0; again = false;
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
static volatile u32 rx_next, rx_got, rx_wrong, rx_group;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len)
{
	u32 i = len >= 4 ? get_unaligned_le32(p) : ~0u;
	(void)c;
	if (eth[0] & 1) { rx_group++; rx_wrong += len != 40 || p[39] != 0x77; return; }
	bool good = i == rx_next && len == 4 + i % 1500;
	for (size_t k = 4; k < len; k++) good &= p[k] == (u8)(i * 7 + k);
	if (!good && rx_wrong < 5) printf("  received %u, expected %u, %zu bytes\n", i, rx_next, len);
	rx_wrong += !good; rx_next = i + 1; rx_got++;
}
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
	u32 from = nsent, probes = 0, before = received, full = no_room;
	feed = true; scan_ends = 0; mgmt_seen = 0; interrupts = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) card_time(100);
	OK(scan_ends == 1 && scan_error == 0); OK(mgmt_seen > 0);
	OK(nsent - from < 256);
	for (; from != nsent; from++) probes += sent[from % 2048].d[0] == 0x40;
	OK(probes >= 11 && probes < 60);
	printf("  a scan: %u probe requests, %u beacons came, %u passed on, %u without room, %u interrupts\n", probes, received - before, mgmt_seen, no_room - full, interrupts);
	scan_ends = 0;
	OK(rtw_sta_scan(&all) == 0); card_time(1000); rtw_sta_scan_abort();
	for (int i = 0; i < 40000 && !scan_ends; i++) card_time(50);
	OK(scan_ends == 1 && scan_error == -ECANCELED);
	feed = false;
}
static bool joined;
/* A second goes by at once, but the driver and the card get done with it: the driver has looked after its queues (it kicks then), and the card has sent
 * all it was given, unless it stands still */
static bool sends(void) { return sending(); }
static void second(void)
{
	bool looked = false, busy = true;
	rtw_os_lock(); nap = starved; rtw_os_delay_us(1000000); u32 was = kicks; rtw_os_unlock();
	/* (a card at rest, too hot or with its radio off, gets no kick: then a fifth of a second has to do) */
	for (u32 n = 0; (!looked && n < 200000 / TURN_US) || busy; n++) { card_time(TURN_US); rtw_os_lock(); looked = looked || kicks != was || died || rtw_firmware_silent(S.hw); busy = sends(); rtw_os_unlock(); }
	rtw_sta_poll();
}
static u32 waiting(void) { u32 n; rtw_os_lock(); n = S.queued + S.in_flight; rtw_os_unlock(); return n; }
static bool drained(int ms) { while (waiting() && ms--) card_time(1000); return !waiting(); }
static u8 join_on = 1;							/* the channel of the next access point */
static u8 ptk[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 };
static void test_join(bool with_ht)
{
	struct rtw_sta_bss b = { .channel = join_on, .beacon_int = 100, .capability = 1 };
	static const u8 rsc[6] = { 0 };
	const u8 *ies = with_ht ? beacon_ht + 36 : beacon + 36; const size_t n = (with_ht ? sizeof beacon_ht : sizeof beacon) - 36;
	int r;
	rtw_os_lock();
	ht = with_ht; memset(&net, 0, sizeof net); net.keys[0] = key_word(ptk);
	rtw_os_unlock();
	b.ies = ies; b.ies_len = n;
	memcpy(b.bssid, ap, 6);
	OK((r = rtw_sta_join(&b)) == 0); if (r) printf("  join: %d, last word: %s\n", r, host_last);
	OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, ies, n) == 0);
	OK((r = rtw_sta_set_key(1, 0, ptk, NULL)) == 0); OK(rtw_sta_set_key(0, 1, gtk, rsc) == 0);
	rtw_os_lock(); net.secure = true; rtw_os_unlock();
	OK(rtw_sta_authorize() == 0);
	joined = !r;
}
static u32 tx_next[8];							/* each tid counts its own frames */
static int send_one(u8 tid)
{
	u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 3, 0x7f, 0x11, 0x22, 0x33, 8, 0, 0x45, (u8)(tid << 5) };
	const u32 i = tx_next[tid], len = 60 + i % 1455;
	int r;
	put_unaligned_le32(i, eth + 40);
	for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
	if (!(r = rtw_sta_tx(eth, len))) tx_next[tid]++;
	return r;
}
static bool send_many(u32 n, u8 tid2)					/* false: it stands still */
{
	for (u32 i = 0, busy = 0; i < n; ) {
		int r = send_one(i % 3 == 2 ? tid2 : 0);
		if (r == 0) { i++; busy = 0; }
		else if (r == -EBUSY && busy++ < 100000) card_time(50);
		else { card_state(); printf("  after %u frames, %u on the air: %d, last word: %s\n", i, nsent, r, host_last); return false; }
	}
	return true;
}
static void fresh(void) { memset(tx_next, 0, sizeof tx_next); rtw_os_lock(); for (int t = 0; t < 8; t++) net.t[t].next = 0; net.frames = net.holes = net.wrong = 0; rtw_os_unlock(); }
static void test_transmit(u32 frames)						/* no aggregates: every frame once, in order, encrypted, the packet number growing */
{
	fresh();
	OK(send_many(frames, 0)); OK(drained(5000));
	OK(net.frames == frames && !net.holes && !net.wrong && !net.aggrs && !net.asked);
	bool idle = false;
	for (int k = 0; k < 20000 && !idle; k++) { rtw_os_lock(); idle = rtw_tx_idle(S.hw); rtw_os_unlock(); card_time(100); }
	OK(idle);
	printf("  joined: %u frames out in order\n", net.frames);
}
static void eapol(void)
{
	static const u8 f[14 + 99] = { 2, 0, 0, 0, 0, 9, 0, 3, 0x7f, 0x11, 0x22, 0x33, 0x88, 0x8e, 2, 3, 0, 95 };
	OK(rtw_sta_tx(f, sizeof f) == 0);
}
/* an 802.11n network: aggregates, of which some frames get lost, on two tids, with key messages in between */
static void test_aggregates(u32 frames, u32 lose, u32 reports)
{
	u32 a = net.aggrs, in = net.in_aggrs, bars = net.bars, dups = net.dups, was = lost_reports;
	fresh();
	bool on = false;						/* until the sessions stand: on a busy machine the first try can be too late, the next comes a second after */
	for (int k = 0; k < 500 && !on; k++) {
		if (k % 25 == 0) OK(send_many(k ? 8 : 200, 5));
		card_time(20000);
		rtw_os_lock(); on = S.tx_ba[0].state == BA_ON && S.tx_ba[5].state == BA_ON; rtw_os_unlock();
	}
	OK(on);
	rtw_os_lock(); net.lose = lose; lose_report = reports; net.most = 0; rtw_os_unlock();
	for (u32 i = 0; i < 10; i++) { bool ok = send_many((frames - 200) / 10, 5); OK(ok); if (!ok) break; if (i % 3 == 0) eapol(); }
	rtw_os_lock(); net.lose = lose_report = 0; rtw_os_unlock();
	OK(drained(8000));
	send_many(30, 5); OK(drained(5000));				/* so that a hole at the very end shows */
	a = net.aggrs - a; in = net.in_aggrs - in;
	OK(!net.wrong); OK(net.frames + net.holes == tx_next[0] + tx_next[5]);
	OK(net.t[0].next == tx_next[0] && net.t[5].next == tx_next[5]);
	OK(a > 20 && in > a * 3 && net.most > 8);
	if (!lose && !reports) OK(!net.holes && net.dups == dups);
	OK(net.holes <= (reports ? frames / 20 : frames / 500));
	printf("  aggregates, one frame in %u lost, one report in %u: %u frames in %u aggregates (%u at most), %u given up, %u twice, %u block ack requests, %u reports lost\n",
	       lose, reports, in, a, net.most, net.holes, net.dups - dups, net.bars - bars, lost_reports - was);
}
/* the first frames take longer on the air than the driver waits before it asks for a session: none of them may get lost through it */
/* one frame that the access point never hears, however often: the card gives it up, and the access point holds back all after it until it is told */
static void test_hole(void)
{
	const u32 bars = net.bars;
	fresh();
	OK(S.tx_ba[0].state == BA_ON); rtw_os_lock(); net.never = 50; rtw_os_unlock();
	OK(send_many(300, 0)); OK(drained(3000));
	for (int k = 0; k < 200 && net.frames < 299; k++) card_time(1000);
	OK(net.frames == 299 && net.holes == 1 && !net.wrong && net.bars > bars);
	printf("  one frame never heard: %u of 300 arrived, %u block ack requests\n", net.frames, net.bars - bars);
	rtw_os_lock(); net.never = 0; rtw_os_unlock();
}
/* one report in eight gets lost: the next one tells of the frames before it too, nothing waits for the clock */
static void test_reports_lost(void)
{
	const u32 was = lost_reports;
	fresh();
	rtw_os_lock(); lose_report = 8; rtw_os_unlock();
	OK(send_many(300, 0));
	for (int k = 0; k < 3000 && net.frames < 300; k++) card_time(1000);
	rtw_os_lock(); lose_report = 0; rtw_os_unlock();
	OK(send_many(5, 0)); OK(drained(1500)); OK(lost_reports > was && net.frames == 305 && !net.holes && !died);
	printf("  %u reports of 300 lost: nothing stays behind\n", lost_reports - was);
}
static void test_session_late(void)
{
	u32 a = net.aggrs, dups = net.dups, n = 0;
	fresh();
	rtw_os_lock(); stuck = true; rtw_os_unlock();
	for (; n < 6; n++) if (send_one(0)) break;
	OK(n == 6); card_time(900000);
	rtw_os_lock(); stuck = false; rtw_os_unlock();
	for (int k = 0; k < 400 && net.aggrs == a; k++) { OK(send_many(20, 0)); card_time(10000); }
	OK(drained(5000));
	OK(net.aggrs > a); OK(net.frames == tx_next[0] && !net.holes && !net.wrong && net.dups == dups);
	printf("  a session asked for with six frames under way for long: %u frames, %u given up, %u twice, %u aggregates\n", net.frames, net.holes, net.dups - dups, net.aggrs - a);
}
static u32 data_in(u8 *f, u32 i, u32 sn, u64 pn, bool retry)
{
	u32 len = 4 + i % 1500;
	memset(f, 0, 44);
	f[0] = 0x88; f[1] = 0x42 | (retry ? 8 : 0); memcpy(f + 4, me, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, ap, 6); put_unaligned_le16((u16)(sn << 4), f + 22);
	f[28] = (u8)pn; f[29] = (u8)(pn >> 8); f[31] = 0x20; put_unaligned_le32((u32)(pn >> 16), f + 32);
	memcpy(f + 36, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	put_unaligned_le32(i, f + 44);
	for (u32 b = 4; b < len; b++) f[44 + b] = (u8)(i * 7 + b);
	memset(f + 44 + len, 0, 8);
	return 44 + len + 8;
}
static u32 in_sn, in_group; static u64 in_pn;
/* far away on a full channel: each frame takes 0.3 s, and every one is reported. That's slow, and no card that stands still */
static void test_slow_link(void)
{
	const u32 logs = host_logs;
	OK(drained(3000)); fresh();
	pace = 300000 / TURN_US;
	OK(send_many(16, 0)); OK(drained(8000));
	pace = 0;
	if (host_logs != logs) printf("  a slow link: %s", host_last);
	OK(host_logs == logs); OK(net.frames == 16 && !net.holes && !net.wrong && !died); OK(drained(3000));
}
static void test_receive(u32 frames)
{
	static u8 f[1700]; u32 i = 0, full = no_room, bad_ones = 0;
	rx_next = rx_got = rx_wrong = rx_group = in_group = 0;
	for (u32 idle = 0, was = 0; i < frames && idle < 30000; idle = i == was ? idle + 1 : 0, was = i) {	/* bursts larger than what the card has buffers for; 3 s of the card's time without a single one: they don't come back */
		rtw_os_lock();
		one_each = rnd(2);
		for (u32 k = rnd(packs && !one_each ? 1500 : 300); k && i < frames; k--) {
			u32 len = data_in(f, i, in_sn, in_pn + 1, false);
			if (rnd(20) == 0) { f[44 + rnd(len - 44)] ^= 0x40; card_rx_as(f, len, 0x87, key_word(ptk), rnd(2) ? 1 | 4 : 1 | 0x10, false); bad_ones++; continue; }	/* checksum wrong, noise */
			if (rnd(40) == 0) { u8 g[24 + 8 + 48 + 8] = { 8, 0x42, 0, 0, 255, 255, 255, 255, 255, 255 }; memcpy(g + 10, ap, 6); memcpy(g + 16, ap, 6);
				if (room() < 3) break;
				in_group++; put_unaligned_le16((u16)((in_group & 0xfff) << 4), g + 22); g[24] = (u8)in_group; g[25] = (u8)(in_group >> 8); g[27] = 0x60;
				memcpy(g + 32, "\xaa\xaa\x03\0\0\0\x08\0", 8); g[79] = 0x77; seal(gtk, g, 48); if (rnd(4) == 0) { g[32 + rnd(56)] ^= 4; in_group--; bad_ones++; } card_rx_as(g, sizeof g, 0x0b, key_word(gtk), 0, false); }
			if (room() < 3) { no_room++; break; }
			card_rx_as(f, len, 0x80 | rnd(8), key_word(ptk), 0, false);
			in_pn++; in_sn = (in_sn + 1) & 0xfff; i++;
			if (rnd(30) == 0 && room() > 2) { len = data_in(f, i - 1, (in_sn - 1) & 0xfff, in_pn, true); card_rx_as(f, len, 0x80, key_word(ptk), 0, false); }	/* our ack got lost */
		}
		rtw_os_unlock();
		card_time(100);
	}
	one_each = false;
	for (int k = 0; k < 30000 && rx_got < frames; k++) card_time(100);
	OK(rx_got == frames && !rx_wrong); OK(rx_group == in_group && in_group); OK((no_room > full || frames < 5000) && bad_ones);
	printf("  %u frames in, %u for all, %u wrong, %u damaged ones between them, no room %u times\n", rx_got, rx_group, rx_wrong, bad_ones, no_room - full);
	/* some with a damaged code, under a wrong key, in clear text: not one of these may come through */
	rtw_os_lock();
	card_rx_as(f, data_in(f, 9, in_sn, in_pn + 50, false), 0x80, key_word(ptk) ^ 1, 0, false);
	{ u32 l = data_in(f, 9, in_sn, in_pn + 60, false); f[1] &= ~0x40; card_rx_as(f, l, 0x80, 0, 0, false); }
	rtw_os_unlock();
	card_time(20000);
	OK(rx_got == frames && !rx_wrong);
	/* to us alone but with a group key's number and a high packet number, said to be decrypted (this card itself picks the key by the
	 * sender and would not, no reason to rely on it): refused, and what comes under our own key still does */
	rtw_os_lock();
	for (u32 k = 1; k < 4; k++) { u32 l = data_in(f, frames, in_sn, 0x7fffffffff00ull + k, false); f[31] |= (u8)(k << 6); card_rx_as(f, l, 0x80, key_word(ptk), 0, false); }
	rtw_os_unlock();
	card_time(20000);
	OK(rx_got == frames);
	for (u32 k = 0; k < 20; k++) {
		rtw_os_lock(); card_rx_as(f, data_in(f, frames + k, in_sn, in_pn + 1, false), 0x80, key_word(ptk), 0, false); rtw_os_unlock();
		in_pn++; in_sn = (in_sn + 1) & 0xfff; card_time(500);
	}
	for (int k = 0; k < 3000 && rx_got < frames + 20; k++) card_time(100);
	if (rx_got != frames + 20) printf("  frames to us under the group key: %u of 20 of our own came afterwards\n", rx_got - frames);
	OK(rx_got == frames + 20 && !rx_wrong);
}
static void test_index_wrong(void)						/* the card's index is read wrong once, 40 places ahead: nothing old may come a second time, nothing new be lost */
{
	static u8 f[1700]; u32 got = 0;
	rx_next = rx_got = rx_wrong = 0;
	for (int round = 0; round < 6; round++) {
		for (int k = 0; k < 60; k++) {
			rtw_os_lock();
			if (room() > 2) { card_rx_as(f, data_in(f, got, in_sn, in_pn + 1, false), 0x80, key_word(ptk), 0, false); in_pn++; in_sn = (in_sn + 1) & 0xfff; got++; }
			rtw_os_unlock();
			card_time(200);
		}
		for (int k = 0; k < 20 && rx_got < got; k++) second();
		rtw_os_lock();
		rx_close();
		*(u16 *)host_dma((u64)R(0x1bc0) << 4, 16) = (u16)((rx_at + 40) % rx_ring()); raise(0x80000008);
		rtw_os_unlock();
		second();
	}
	OK(got > 300 && rx_got == got && !rx_wrong);
	rtw_os_lock();				/* the frame counters hide old frames; old answers and transmit reports nothing would hide: no handled buffer may keep any */
	const u32 *ring = host_dma((u64)R(0x1bc4) << 8, 4 * rx_ring()); u32 kept = 0;
	for (u32 i = 0; i < rx_ring(); i++) if (!rx_off || i != rx_at) for (u32 at = 0; at < 1024; at += 16) kept += ((const u32 *)host_dma((u64)ring[i] << 8, 4096))[at] != 0;	/* any place a packet can begin; not the one the card still fills */
	rtw_os_unlock();
	OK(!kept);
	printf("  the index read wrong: %u of %u, %u wrong\n", rx_got, got, rx_wrong);
}
static void test_status_lost(void)						/* a receive buffer whose report never comes must not stop those behind it */
{
	static u8 f[1700]; u32 lost, got;
	lost = lost_reports; got = 0; rx_next = rx_got = rx_wrong = 0;
	for (u32 i = 0; i < 600; i++) {
		rtw_os_lock();
		if (room() < 3) { rtw_os_unlock(); second(); continue; }
		u32 was = lost_reports; lose_status = i < 590 ? 10 : 0;
		card_rx_as(f, data_in(f, got, in_sn, in_pn + 1, false), 0x80, key_word(ptk), 0, false);
		lose_status = 0;
		in_pn++; in_sn = (in_sn + 1) & 0xfff; got += lost_reports == was;
		rtw_os_unlock();
		if (i % 16 == 0) card_time(500);
	}
	for (int k = 0; k < 20 && rx_got < got; k++) second();
	OK(lost_reports > lost && rx_got == got && !rx_wrong);
	printf("  %u receive reports lost, the other %u frames came\n", lost_reports - lost, rx_got);
}
static bool new_word_in_card(u32 w) { return nodes[0].has_key && key_word(nodes[0].key) == w; }
/* a new key while frames go both ways: what came in under the old one is handed on, what is still to go out goes under the new one, nothing in clear */
static void test_rekey(int rounds)
{
	static u8 f[1700]; u32 cut = 0;
	fresh();
	for (int round = 0; round < rounds; round++) {
		u32 i = 0, wait = 0;
		rtw_os_lock();
		rx_next = rx_got = rx_wrong = 0; in_pn = 0x20000 + (u32)round * 1000;
		no_irq = true;						/* they lie in the ring when the key changes */
		for (; i < 24; i++) { card_rx_as(f, data_in(f, i, in_sn, ++in_pn, false), 0x80, key_word(ptk), 0, false); in_sn = (in_sn + 1) & 0xfff; }
		rtw_os_unlock();
		for (int k = 0; k < 150; k++) send_one(k % 3 ? 0 : 5);
		ptk[0] = (u8)(20 + round); ptk[5]++;
		rtw_os_lock(); net.keys[1] = net.keys[0]; net.keys[0] = key_word(ptk); net.by_key[0] = 0; cut = net.by_key[1]; rtw_os_unlock();
		OK(rtw_sta_set_key(1, 0, ptk, NULL) == 0);
		OK(new_word_in_card(key_word(ptk)));
		rtw_os_lock();
		cut = net.by_key[1]; in_pn = 0; no_irq = false;
		for (; i < 48; i++) { card_rx_as(f, data_in(f, i, in_sn, ++in_pn, false), 0x80, key_word(ptk), 0, false); in_sn = (in_sn + 1) & 0xfff; }
		rtw_os_unlock();
		while (rx_got < 48 && wait++ < 20000) card_time(100);
		OK(rx_got == 48 && !rx_wrong); if (rx_got != 48) { printf("  key %d: %u of 48 frames came in, last word: %s\n", round, rx_got, host_last); break; }
		for (int k = 0; k < 50; k++) send_one(0);
		OK(drained(5000)); OK(net.by_key[1] == cut); OK(net.by_key[0] >= 50);
	}
	send_many(30, 5); OK(drained(3000));
	OK(!net.wrong && !net.clear); OK(net.t[0].next == tx_next[0] && net.t[5].next == tx_next[5]);
	printf("  %d new keys: %u frames out, %u thrown away with the old ones\n", rounds, net.frames, net.holes);
}
static void test_scan_joined(void)
{
	struct rtw_sta_scan all = { 0 };
	u32 from, probes = 0;
	fresh(); feed = true;
	rtw_os_lock(); from = nsent; rtw_os_unlock();
	scan_ends = 0;
	OK(rtw_sta_scan(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) { if (tx_next[0] < 300) send_one(0); card_time(100); }
	OK(scan_ends == 1 && scan_error == 0);
	OK(send_many(100, 0)); OK(drained(5000)); OK(net.frames == tx_next[0] && !net.wrong);
	rtw_os_lock();
	OK(nsent - from < 2048);
	for (; from != nsent; from++) { const u8 *d = sent[from % 2048].d; probes += d[0] == 0x40; }
	rtw_os_unlock();
	OK(probes >= 11);
	printf("  a scan while joined: %u probe requests, %u frames through\n", probes, net.frames);
}
static void test_interrupts_lost(void)
{
	u32 out, seconds = 0;
	OK(drained(3000)); fresh();
	no_irq = true; nap = starved;
	for (int i = 0; i < 20; i++) send_one(0);
	rtw_os_lock(); out = S.in_flight; rtw_os_unlock();
	OK(out > 0);
	for (; waiting() && seconds < 20; seconds++) second();
	OK(!waiting() && seconds <= 5 && !died && net.frames == 20);
	printf("  %u frames sent without an interrupt, back after %u looks\n", out, seconds);
	no_irq = false;
}
static void test_all_reports_lost(void)
{
	u32 seconds = 0;
	OK(drained(3000)); fresh();
	lose_report = 1; nap = starved;
	for (int i = 0; i < 40; i++) send_one(0);
	card_time(20000);
	for (; waiting() && seconds < 30; seconds++) second();
	lose_report = 0;
	OK(!waiting() && !died);
	printf("  no report at all: all back after %u looks\n", seconds);
	fresh(); send_many(50, 0); OK(drained(3000)); OK(net.t[0].next == 50 && !net.wrong);
}
static bool begin(void);
/* what the front ends do when the driver gives up: stop, start, join. Until they come to it, macOS goes on handing over frames */
static bool anew(void)
{
	OK(died == 1);
	for (int i = 0; i < 20; i++) send_one(i & 1 ? 5 : 0);
	rtw_sta_stop(); OK(!host_master); died = 0; joined = false;
	if (!begin()) return false;
	test_join(true); fresh();
	return joined;
}
static void test_stuck(bool for_good)						/* the queue stands still: the chip is set up anew, and goes on. Or not */
{
	u32 seconds = 0;
	OK(drained(3000)); fresh();
	stuck = true; stuck_for_good = for_good; host_quiet = 1;
	for (u32 n = 0; n < (for_good ? 5 : 1); n++) {			/* (setting it up doesn't cure one that is broken) */
		u32 looks = 0;
		for (int i = 0; i < 100; i++) send_one(0);
		for (; !died && looks < 60; looks++) second();
		OK(looks < 8); seconds += looks;
		if (!anew()) break;
	}
	if (for_good) {
		u32 looks = 0;
		for (int i = 0; i < 100; i++) send_one(0);
		for (; !died && looks < 60; looks++) second();
		OK(died == 1); rtw_sta_stop(); died = 0; joined = false;
		OK(rtw_sta_start(NULL) != 0); OK(!host_master);		/* the sixth time in a row: left alone for a while */
	}
	host_quiet = 0;
	if (!for_good) { OK(!waiting() && !stuck); send_many(100, 0); OK(drained(3000)); OK(!net.wrong && net.t[0].next == 100 && !died); }
	printf("  sending stands still%s: %s after %u looks\n", for_good ? " for good" : "", for_good ? "given up" : "goes on", seconds);
	stuck = stuck_for_good = false;
}
static void test_dead(bool at_once, bool idle)					/* pulled out in the middle of it, or with nothing to do */
{
	u32 seconds = 0;
	if (idle) OK(drained(3000)); else for (int i = 0; i < 300; i++) send_one(i % 3 ? 0 : 5);
	rtw_os_lock(); dead = true; rtw_os_unlock(); host_quiet = 1;
	if (!at_once) { for (; !died && seconds < 60; seconds++) { if (!idle) send_one(0); second(); } OK(died == 1 && seconds < 4); }			/* noticed at the next look, not when something else fails */
	printf("  pulled out: given up after %u looks\n", seconds);
}
/* a weak link to an 802.11n network: no 802.11n frame ever arrives, on 2.4 GHz nothing but 1 to 11 Mbit/s does. The end of the card's list has to carry it all:
 * the agreement on a session, key messages, single frames and those of a session. Without it the join works and then not even an address comes (seen with an AR9485) */
static void test_weak(bool high)
{
	static const u8 low[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 }; u8 was[8]; u32 keys, air[3];
	u8 *rates = beacon_ht + 44, *place = beacon_ht + sizeof beacon + 30;
	rtw_os_lock();
	memcpy(was, rates, 8); if (!high) memcpy(rates, low, 8);
	join_on = *place = high ? 36 : 1; weak = high ? 2 : 1; memset(on_air, 0, sizeof on_air);
	rtw_os_unlock();
	if (high) { rtw_os_lock(); S.seen[0].freq = 5180; memcpy(S.seen[0].bssid, ap, 6); S.nseen = 1; rtw_os_unlock(); }	/* a scan has heard it: only then may we answer there */
	test_join(true); fresh(); keys = net.eapol;
	eapol(); OK(drained(3000)); OK(net.eapol > keys);		/* the first frames after joining: no session yet */
	OK(send_many(3, 0)); OK(drained(3000)); OK(net.frames == 3);
	for (int k = 0; k < 400 && !net.t[0].on; k++) { OK(send_many(2, 0)); card_time(20000); }
	OK(net.t[0].on);
	for (int k = 0; k < 10; k++) { if (!send_many(30, 0)) { OK(0); break; } eapol(); card_time(100000); }
	OK(drained(20000)); for (int k = 0; k < 2000 && net.frames < tx_next[0]; k++) card_time(1000);
	OK(net.frames == tx_next[0] && !net.holes && !net.wrong && !died); OK(net.eapol >= keys + 11);
	rtw_os_lock(); memcpy(air, on_air, sizeof air); weak = 0; memcpy(rates, was, 8); join_on = *place = 1; rtw_os_unlock();
	OK(air[0] && (high ? air[1] && !air[2] : air[2]));
	printf("  a weak link on %s GHz: %u of %u frames arrived, %u given up; attempts: %u with 802.11n, %u with 6 to 54, %u with 1 to 11\n", high ? "5" : "2.4", net.frames, tx_next[0], net.holes, air[0], air[1], air[2]);
}
static void test_sessions_refused(void)					/* an access point that doesn't want them, or says nothing */
{
	net.refuses = true; fresh();
	OK(send_many(600, 0)); OK(drained(3000));
	for (int k = 0; k < 3000 && !net.asked; k++) card_time(1000);	/* asked by a thread of its own, once older frames are out */
	OK(send_many(100, 0)); OK(drained(3000));
	OK(net.asked == 1 && !net.aggrs && net.frames == 700 && !net.holes);
}
extern void *stdout; int setvbuf(void *, char *, int, size_t);
static bool begin(void)
{
	int r;
	OK((r = rtw_sta_start(NULL)) == 0);
	if (r) printf("  start: %d, last word: %s\n", r, host_last);
	else OK(host_master);
	card_time(20000);
	feed = true;
	return !r;
}
static void end(void) { rtw_sta_stop(); OK(!host_master); feed = joined = false; no_irq = false; }
static u32 say_srev;
static void file_of(unsigned c)							/* FW=folder: the real files */
{
	char p[300];
	snprintf(p, sizeof p, "%s/%s", host_fw_dir, cards_known[c].fw);
	if (!getenv("FW")) file_make(p);
	file_read(p);
}
static int plug(unsigned c)
{
	int r;
	rtw_os_lock();
	rtw_os_delay_us(100000000);					/* the driver forgets the faults before */
	dead = stuck = stuck_for_good = no_irq = false; lose_report = lose_status = 0; died = 0;
	memset(regs, 0, sizeof regs); off_with_you(); srev = say_srev ? say_srev : cards_known[c].srev; rom_burn(c, cards_known[c].five, cards_known[c].ant); asked_for = (cards_known[c].coex ? 2 : 0) | (cards_known[c].five ? 4 : 0);
	hot = rfkill = mute = false; cmd_late = 0; host_cfg[0x34] = 0x60; host_cfg[0x60] = 0x10; host_cfg[0x61] = 0; file_of(c); master_on = 0; memset(&net, 0, sizeof net);
	rtw_os_unlock();
	r = rtw_sta_probe(NULL, 0x8086, cards_known[c].id, 0x8086, cards_known[c].id, &ev, NULL);
	return r;
}
static bool found(unsigned c)
{
	int r = plug(c);
	OK(r == 0);
	if (r) printf("  %s: %d, last word: %s\n", cards_known[c].name, r, host_last);
	return !r;
}
static void test_rom(unsigned c)			/* one that is empty, damaged or silent, or that names no address, antenna or channel */
{
	u8 mac[6]; char fw[32]; unsigned bands;
	host_quiet = 1;
	for (rom_kind = ROM_BLANK; rom_kind < ROM_KINDS; rom_kind++) { int r = plug(c); OK(r != 0); if (!r) { printf("  read-only memory %d taken\n", rom_kind); rtw_sta_remove(); } gone(__LINE__); }
	rom_kind = ROM_GOOD; host_quiet = 0;
	if (!found(c)) return;
	rtw_sta_info(mac, fw, &bands); OK(!memcmp(mac, me, 6)); OK(bands == (cards_known[c].five ? 3 : 1));
	rtw_sta_remove(); gone(__LINE__);
}
static void test_no_card(unsigned c)		/* a chip of another kind under the same id */
{
	static const u32 versions[] = { 0x200, 1, 4, 5, 7, 8, 14, 31 };
	for (unsigned i = 0; i < ARRAY_SIZE(versions); i++) {
		int r;
		say_srev = versions[i] << 4;
		r = plug(c); OK(r != 0); if (!r) rtw_sta_remove(); gone(__LINE__);
		say_srev = 0;
	}
}
static void test_dies(unsigned c)		/* it falls silent at one read after the other, from the first of the probe to the joined station */
{
	u32 probe, start, n = 0, refused = 0;
	host_quiet = 1;
	dies_at = ~0u; nread = 0; if (found(c)) { probe = nread; OK(rtw_sta_start(NULL) == 0); rtw_os_lock(); start = nread; rtw_os_unlock(); rtw_sta_stop(); rtw_sta_remove(); } else return;
	gone(__LINE__);
	for (u32 k = 1; k < start; k += 1 + start / 150 + rnd(start / 150 + 1), n++) {
		int r;
		dies_at = k; nread = 0; alarm(20);
		r = plug(c);
		if (r) refused++; else { rtw_sta_start(NULL); card_time(300); rtw_sta_poll(); rtw_sta_stop(); rtw_sta_remove(); }
		dies_at = 0; dead = false; gone(__LINE__);
	}
	printf("  silent from one of %u places on (%u reads for the probe, %u with the start): refused %u times\n", n, probe, start, refused);
	OK(refused && refused < n);
	host_quiet = 0;
}
static void test_odd(unsigned c, u32 rounds)	/* registers and reports full of nonsense: whatever comes of it, no wild access, no standing still, and all of it can be taken down */
{
	u32 refused = 0, given = 0;
	host_quiet = 1;
	for (u32 k = 0; k < rounds; k++) {
		struct rtw_sta_scan all = { 0 };
		bool late_on = k & 1;			/* from the probe on, or only once it runs */
		int r;
		alarm(60); seed = 77 + k * 1009 + c;
		if (!late_on) odd = 3000 >> k % 4;
		r = plug(c);
		if (r) { refused++; odd = 0; gone(__LINE__); continue; }
		if (rtw_sta_start(NULL) == 0) {
			odd = 40 << k % 5;
			feed = true; ht = k & 2;
			rtw_sta_scan(&all);
			for (int i = 0; i < 300 && !died; i++) { card_time(100); if (i % 50 == 0) second(); }
			rtw_sta_scan_abort();
			given += !!died; feed = false;
		}
		rtw_sta_stop(); rtw_sta_remove(); odd = 0; gone(__LINE__);
	}
	ht = false; host_quiet = 0;
	printf("  nonsense for %u rounds: refused %u times, given up %u times\n", rounds, refused, given);
}
static void test_odd_kept(unsigned c)		/* an odd answer must not be written back: it would stay in the card */
{
	u32 started = 0; const u32 was = seed, wrong = faults;
	host_quiet = 1; odd_kept = 0;
	for (u32 k = 2; k < 40; k++) {
		alarm(60); odd_each = k;
		if (plug(c) == 0) {
			if (rtw_sta_start(NULL) == 0) { started++; card_time(1000); }
			rtw_sta_stop(); rtw_sta_remove();
		}
		odd_each = 0; gone(__LINE__);
	}
	host_quiet = 0; seed = was; faults = wrong;		/* what the card thought of a driver that hears nonsense */
	printf("  one odd answer in 2 to 39: started %u times, written back %u times\n", started, odd_kept);
	OK(!odd_kept);
}
static void test_odd_joined(void)		/* the same with frames going both ways; keys and sessions are there */
{
	static u8 f[1700];
	host_quiet = 1; odd = 300;
	for (int i = 0; i < 2000 && !died; i++) {
		rtw_os_lock(); if (!dead) card_rx_as(f, data_in(f, (u32)i, (u16)(in_sn + i) & 0xfff, in_pn + 1 + (u32)i, i % 7 == 0), 0x80 | rnd(128), key_word(ptk), 0, i & 1); rtw_os_unlock();
		send_one(i % 3 ? 0 : 5); if (i % 100 == 0) second(); else card_time(50);
	}
	printf("  nonsense while joined: %s\n", died ? "given up" : "still there");
	for (int i = 0; i < 100 && !died; i++) send_one(0);
}
static void test_fatal(void)			/* firmware that reports a fault: set up anew. Each time it was set up: left alone in the end, and taken again later */
{
	u32 looks = 0, rounds = 0; bool alone = false; struct rtw_sta_scan all = { 0 };
	OK(drained(3000)); fresh();
	host_quiet = 1; rtw_os_lock(); faulty_chip = 1; rtw_os_unlock();
	for (int k = 0; k < 1000 && faulty_chip; k++) card_time(1000);
	OK(!faulty_chip);
	/* the access point's yes to a block ack session was already there, unread, when the card stopped: nothing of it for the next start */
	for (int k = 0; k < 1000 && !rtw_firmware_silent(S.hw); k++) card_time(1000);
	rtw_os_lock(); wiphy_lock(rtw_wiphy);
	OK(rtw_firmware_silent(S.hw) && S.sta); if (S.sta) for (u8 t = 0; t < 8; t++) ampdu(IEEE80211_AMPDU_TX_OPERATIONAL, t, 0, 64, false);
	wiphy_unlock(rtw_wiphy); rtw_os_unlock();
	for (; !died && looks < 10; looks++) second();
	printf("  a fault: noticed after %u looks\n", looks); OK(looks < 4); anew(); send_many(100, 0); OK(drained(3000)); OK(net.t[0].next == 100 && !net.wrong && !died);
	rtw_os_lock(); faulty_chip = ~0u; rtw_os_unlock();
	for (; rounds < 20; rounds++) {
		rtw_sta_scan(&all);
		for (looks = 0; !died && looks < 30; looks++) { card_time(20000); second(); }
		if (!died) printf("  round %u: the card %s, channel %u\n", rounds, running ? "never reported a fault" : "reported a fault that nobody noticed", (unsigned)rxon_chan);
		OK(died == 1); rtw_sta_stop(); died = 0; joined = false; OK(!host_master);
		int again = 0;							/* the fault can come while it starts */
		while ((alone = rtw_sta_start(NULL) != 0) && !(alone = strstr(host_last, "left alone") != NULL) && again++ < 200) ;
		OK(alone || again < 200);				/* two in three starts fail here: 20 in a row do happen */
		if (alone) break;
	}
	OK(alone); OK(rounds >= 3 && rounds <= 6); OK(!host_master);
	printf("  a fault reported without an end: left alone after %u starts\n", rounds);
	rtw_os_lock(); faulty_chip = 0; rtw_os_delay_us(100000000); rtw_os_unlock(); host_quiet = 0;
	if (begin()) { test_join(true); fresh(); send_many(100, 0); OK(drained(3000)); OK(net.t[0].next == 100 && !net.wrong && !died); }
}
static void test_commands_late(void)		/* each answered 0.15 s late, with frames both ways: slow, and no firmware that has fallen silent */
{
	const u32 logs = host_logs; u32 n = 0;
	OK(drained(3000)); fresh();
	rtw_os_lock(); cmd_late = 150000 / TURN_US; rtw_os_unlock();
	for (int i = 0; i < 40; i++) { for (int k = 0; k < 5; k++) n += !send_one(0); card_time(100000); if (i % 10 == 0) rtw_sta_poll(); }
	rtw_os_lock(); cmd_late = 0; rtw_os_unlock();
	OK(drained(3000)); OK(!died && host_logs == logs); if (host_logs != logs) printf("  commands answered late: %s", host_last);
	OK(net.frames == n && !net.holes && !net.wrong);
}
static void test_mute(void)			/* no command is answered any more: set up anew, then it goes on */
{
	u32 was = host_logs, seconds = 0; struct rtw_sta_scan all = { 0 };
	OK(drained(3000)); fresh(); host_quiet = 1; scan_ends = 0;
	rtw_os_lock(); mute = true; rtw_os_unlock();
	rtw_sta_scan(&all);
	for (; host_logs == was && seconds < 10; seconds++) second();
	rtw_os_lock(); mute = false; rtw_os_unlock();
	for (int i = 0; i < 5 && !died; i++) second();
	OK(host_logs != was && seconds < 6); anew(); host_quiet = 0;
	send_many(100, 0); OK(drained(3000)); OK(net.t[0].next == 100 && !net.wrong);
	printf("  no command answered: noticed after %u looks, goes on\n", seconds);
}
static void test_hot(void)			/* too hot, once: it pauses, then it is set up anew */
{
	u64 since; u32 seconds;
	fresh(); host_quiet = 1;
	rtw_os_lock(); hot = true; since = rtw_os_now_ns(); rtw_os_unlock();
	u32 ms = 0; for (; running && ms < 200; ms++) card_time(1000);	/* (a full PC lets the driver's thread wait) */
	OK(!hot); OK(!running && !died);		/* stopped at once, not given up */
	if (ms > 5) printf("  too hot: stopped after %u ms\n", ms);
	for (int i = 0; i < 5; i++) second();
	rtw_sta_stop(); OK(rtw_sta_start(NULL) == 0); card_time(5000); OK(!running && !died);	/* Wi-Fi off and on by hand: it goes on resting */
	for (u32 n = 0; !died && n < 60; n++) second();
	seconds = (u32)((rtw_os_now_ns() - since) / NSEC_PER_SEC);	/* by the clock: a card at rest gives second() nothing to count */
	OK(seconds >= 30 && seconds < 40);
	printf("  too hot: rested %u s\n", seconds);
	anew(); host_quiet = 0;
	send_many(100, 0); OK(drained(3000)); OK(net.t[0].next == 100 && !net.wrong);
}
static void test_switch(void)			/* the laptop's radio switch: off is told, nothing hangs, on again works */
{
	u32 seconds = 0;
	OK(drained(3000)); host_quiet = 1;
	rtw_os_lock(); rfkill = true; raise(1 << 7); rtw_os_unlock();
	for (int i = 0; i < 3; i++) { send_one(0); second(); }
	OK(rtw_sta_radio_off());
	rtw_os_lock(); rfkill = false; raise(1 << 7); rtw_os_unlock();
	for (; rtw_sta_radio_off() && seconds < 10; seconds++) second();
	OK(!rtw_sta_radio_off()); host_quiet = 0;
	printf("  radio switch: back after %u looks%s\n", seconds, died ? ", station ended" : "");
	died = 0;
}
static void test_file(unsigned c)		/* a firmware file cut short, or of zeros, or with a part longer than the file */
{
	char p[300]; static u8 f[130000]; void *h; u32 n;
	if (getenv("FW") || !found(c)) return;
	snprintf(p, sizeof p, "%s/%s", host_fw_dir, cards_known[c].fw); h = fopen(p, "r"); n = (u32)fread(f, 1, sizeof f, h); fclose(h); host_quiet = 1;
	static const u32 cuts[] = { 0, 3, 87, 90, 96, 5000, 80000, 124000 };
	for (u32 i = 0; i < ARRAY_SIZE(cuts) + 2; i++) {
		static u8 g[130000]; memcpy(g, f, n); u32 l = i < ARRAY_SIZE(cuts) ? cuts[i] : n;
		if (i == ARRAY_SIZE(cuts)) memset(g, 0, n); else if (i > ARRAY_SIZE(cuts)) put_unaligned_le32(0xfffffffd, g + 92);
		h = fopen(p, "w"); fwrite(g, 1, l, h); fclose(h);
		int r = rtw_sta_start(NULL); OK(r != 0); if (!r) { printf("  file %u taken\n", i); rtw_sta_stop(); }
		OK(!host_master);
	}
	host_quiet = 0; file_make(p);
	if (begin()) end();
	rtw_sta_remove(); gone(__LINE__);
}
#define TRY(c) do { const char *o_ = getenv("ONLY"); if (!o_ || strstr(#c, o_)) c; } while (0)	/* ONLY=text: of the tests while joined, those whose name has it */
static void late(int s) { (void)s; printf("FAIL it stands still, after %s:%d\n", at, at_line); fflush(NULL); _exit(1); }
int main(void)			/* CARDS=n: only the first n cards. STARVED=1: its thread gets no processor for 0.2 s whenever seconds go by with frames under way; nothing may come of it */
{
	const char *few = getenv("CARDS"); host_fw_dir = getenv("FW") ? getenv("FW") : getenv("MADE"); starved = getenv("STARVED") != NULL;
	setvbuf(stdout, NULL, 2, 0);
	unsigned long t;
	memcpy(beacon_ht, beacon, sizeof beacon);
	{ u8 *e = beacon_ht + sizeof beacon; e[0] = 45; e[1] = 26; e[2] = 0x2c; e[4] = 0x13; e[5] = e[6] = 0xff; e[28] = 61; e[29] = 22; e[30] = 1; }
	host_on_master = on_master; host_clock = card_clock; host_sleeps = card_time;
	rtw_lnx_start(); host_threads();
	for (const char *s = getenv("SEED"); s && *s; s++) seed = seed * 10 + (u32)(*s - 48);	/* another course of chance */
	pthread_create(&t, NULL, irq_thread, NULL);
	for (unsigned c = 0; c < (few ? (unsigned)(*few - '0') : ARRAY_SIZE(cards_known)); c++) {
		signal(14, late); alarm(300);
		if (!getenv("QUICK")) { test_rom(c); test_no_card(c); test_file(c); test_dies(c); test_odd(c, 40); }
		test_odd_kept(c);
		alarm(300); fflush(NULL);
		packs = !getenv("PACKS") || *getenv("PACKS") != 48;		/* PACKS=0: one packet in each buffer, as asked for */
		if (!found(c)) continue;
		{ u8 mac[6]; char fw[32]; unsigned bands; rtw_sta_info(mac, fw, &bands); printf("%s: firmware '%s', bands %u\n", cards_known[c].name, fw, bands); OK(bands); }
		if (begin()) end();
		const bool all = !getenv("ONLY");
		if (all && begin()) { test_scan(); end(); }
		if (all && begin()) { test_join(false); if (joined) { test_transmit(1500); test_reports_lost(); test_receive(1000); test_index_wrong(); test_slow_link(); } end(); }
		if (begin()) {
			test_join(true);
			if (joined) {
				TRY(test_aggregates(3000, 0, 0)); TRY(test_hole()); TRY(test_aggregates(3000, 8, 0)); TRY(test_aggregates(3000, 0, 12)); TRY(test_aggregates(2000, 10, 20));
				TRY(test_receive(5000)); TRY(test_status_lost()); TRY(test_rekey(12)); TRY(test_scan_joined());
				TRY(test_interrupts_lost()); TRY(test_all_reports_lost()); TRY(test_commands_late()); TRY(test_hot()); TRY(test_stuck(false)); TRY(test_mute());
				for (int i = 0; i < 300; i++) send_one(0);		/* stopped with all of them under way */
			}
			end();
		}
		if (all && begin()) { test_join(true); if (joined) test_session_late(); end(); }
		if (all && begin()) { test_join(true); if (joined) test_switch(); end(); }
		if ((all || strstr("test_weak", getenv("ONLY"))) && begin()) { test_weak(false); end(); }
		if ((all || strstr("test_weak", getenv("ONLY"))) && cards_known[c].five && begin()) { test_weak(true); end(); }
		if (all && begin()) { test_join(true); if (joined) test_sessions_refused(); end(); }
		OK(!all || master_on >= 4); OK(!died);
		rtw_sta_remove(); gone(__LINE__);
		/* the ways to an end */
		if (all && found(c) && begin()) { test_join(true); test_dead(false, true); end(); rtw_sta_remove(); gone(__LINE__); }
		host_quiet = 0;
		if (all && found(c) && begin()) { test_join(true); test_dead(false, false); end(); rtw_sta_remove(); gone(__LINE__); }
		if (all && found(c) && begin()) { test_join(true); test_dead(true, false); end(); rtw_sta_remove(); gone(__LINE__); host_quiet = 0; }
		if ((all || strstr("test_stuck(true)", getenv("ONLY"))) && found(c) && begin()) { test_join(true); test_stuck(true); end(); rtw_sta_remove(); gone(__LINE__); }
		host_quiet = 0;
		if ((all || strstr("test_fatal", getenv("ONLY"))) && found(c) && begin()) { test_join(true); test_fatal(); end(); rtw_sta_remove(); gone(__LINE__); }
		if (all && found(c) && begin()) { test_join(true); if (joined) test_odd_joined(); end(); rtw_sta_remove(); odd = 0; gone(__LINE__); }
		host_quiet = 0;
	}
	OK(!outside); OK(!faults);
	printf("dvm: %d checks, %d failed\n", checks, bad);
	exit(sentEnd("dvm unset", 500) || bad);
}
