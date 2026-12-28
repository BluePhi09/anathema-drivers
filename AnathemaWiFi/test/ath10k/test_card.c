/*
 * test_card.c: the driver for Qualcomm's QCA6174 and QCA9377 over a made-up card (card.c): from the boot loader to the running firmware,
 * scan, joining with keys, frames both ways, what must never pass as decrypted, a firmware that dies, hangs, or goes quiet, and all of it
 * taken down again. ATH10K_FW=directory with the firmware under the names the driver asks for (run.sh makes it).
 * CARD=6174 (default), 6164, 6174old, 9377.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/ath10k/ath10k_sta.c"
#include "../rtw89/os_host.h"
#include "card.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); char *getenv(const char *); int usleep(unsigned); int system(const char *); int getpid(void); int strcmp(const char *, const char *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *); int pthread_join(unsigned long, void **);
char *strstr(const char *, const char *); void abort(void) __attribute__((noreturn)); void setlinebuf(void *); extern void *stdout;
struct mac_count { u32 refused, torn, amsdu, rx_sessions; };
const struct mac_count *ath10k_mac_counts(void);
const u8 *ath10k_os_smbios(size_t *n);

static int bad, checks;
#define OK(c) do { checks++; if (!(c)) { bad++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)

static const struct card_type types[] = {
	{ "6174", 0x003e, 0x00340aff, 0x05030000, 0x1a56, 0x1535 },
	{ "6174old", 0x003e, 0x003404ff, 0x05010000, 0x1a56, 0x1525 },
	{ "6164", 0x0041, 0x003404ff, 0x05010000, 0x17aa, 0x3045 },
	{ "9377", 0x0042, 0x003801ff, 0x05020001, 0x144d, 0x412b },
};
/* the machine's SMBIOS: a structure nobody asks for, then the one that names the antenna's board data */
static u8 smbios[64]; static size_t smbios_len;
const u8 *ath10k_os_smbios(size_t *n) { *n = smbios_len; return smbios_len ? smbios : NULL; }

static const u8 ap[6] = { 2, 0, 0, 0, 0, 1 };
static u8 beacon[24 + 12 + 36] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 1, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0x11, 0, 0, 4, 't', 'e', 's', 't', 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c,
	48, 18, 1, 0, 0, 0x0f, 0xac, 4 };

/* the card's own life, and the interrupt thread, as in rtw89_xnu.cpp */
static volatile u32 card_turns, irq_turns, second; static bool starved;
extern uint64_t (*host_clock)(void); struct timespec { long tv_sec, tv_nsec; }; int clock_gettime(int, struct timespec *);
static uint64_t turn_ns; static u32 asked;
static uint64_t turn_clock(void)
{	/* a loop that looks at the clock and nothing else (bmi_wait) lets nobody have a turn: there the asking itself takes the time */
	return __atomic_add_fetch(&turn_ns, __atomic_add_fetch(&asked, 1, __ATOMIC_RELAXED) > 1000 ? 10000 : 0, __ATOMIC_RELAXED);
}
static void turn_over(void)
{
	static uint64_t was; static u32 irq; struct timespec t; uint64_t now;
	if (irq == irq_turns) return;
	clock_gettime(1, &t); now = (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
	if (was) __atomic_add_fetch(&turn_ns, min(now - was, (uint64_t)150000), __ATOMIC_RELAXED);
	was = now; irq = irq_turns; __atomic_store_n(&asked, 0, __ATOMIC_RELAXED);
}
static void *card_main(void *x)
{
	for (;;) { turn_over(); rtw_os_lock(); card_step(); rtw_os_unlock(); __sync_fetch_and_add(&card_turns, 1); usleep(10); }
	return x;
}
static void *irq_thread_main(void *x)
{
	for (u32 was = 0;;) {
		if (starved && was != second) { was = second; usleep(20000); }
		rtw_os_lock();
		bool line = card_irq();
		if (line || host_kicked) {
			int r;
			host_kicked = 0;
			r = rtw_lnx_interrupt(line);
			while (r & RTW_LNX_MORE) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); }
		}
		rtw_os_unlock();
		__sync_fetch_and_add(&irq_turns, 1);
		usleep(20);
	}
	return x;
}
/* The card and the interrupt thread do their part in turns, and on a busy PC a turn may take a hundred times as long. So the tests' pauses count
 * turns, and a turn is never more than 0.15 ms on the driver's clock: what the card needs 40 turns for does not come after the driver gave up */
static void nap(u32 us)
{
	u32 c = card_turns, q = irq_turns, n = us / 100 + 1;
	do usleep(us < 100 ? us : 100); while (card_turns - c < n || irq_turns - q < n);
}

static volatile u32 scan_ends; static int scan_error;
static void ev_scan(void *c, int e) { scan_error = e; scan_ends++; }
static volatile u32 rx_got; static u32 rx_wrong; static u8 rx_last[2048]; static size_t rx_len; static u32 rx_next;
static bool rx_check;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len)
{
	if (rx_check) {
		u32 i = len >= 4 ? get_unaligned_le32(p) : ~0u; bool good = i == rx_next && len == 4 + i % 1400;
		for (size_t k = 4; good && k < len; k++) good = p[k] == (u8)(i * 7 + k);
		if (!good && !rx_wrong) printf("  got %u with %zu bytes, wanted %u\n", i, len, rx_next);
		rx_wrong += !good; rx_next = i + 1;
	} else { memcpy(rx_last, eth, 14); memcpy(rx_last + 14, p, len < 2000 ? len : 2000); rx_len = len + 14; }
	rx_got++;
}
static u32 mgmt_seen, mgmt_channels;
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch) { mgmt_seen++; if (ch == 36) mgmt_channels |= 1; }
static volatile u32 died; static void ev_fatal(void *c) { died++; }
static void ev_space(void *c) { }
static volatile u32 lost; static void ev_lost(void *c) { lost++; }
static const struct rtw_sta_events ev = { .scan_done = ev_scan, .mgmt = ev_mgmt, .data = ev_data, .tx_space = ev_space, .fatal = ev_fatal, .beacon_loss = ev_lost };

static unsigned master_on, master_off;
static bool master; static u32 held;				/* HELD: packets the driver still had when the bus was taken */
static u32 held_first;						/* ... and when that happened first */
static void on_master(int m) { m ? master_on++ : master_off++; if (master && !m) { held = rtw_skb_outstanding(); if (master_off == 1) held_first = held; } master = m; card_rings(m ? "on" : "off"); }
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
static int probe(void)
{
	card_power_on();
	return rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL);
}
/* the time is made up, the threads are not: on a busy PC they may get no processor for longer than the pause here. A second is over only when
 * the card, the interrupt thread and the driver's own threads had their turns in it, or what is due after 3 s comes after 6 */
static void seconds(int n, bool look)
{
	host_worker_nap = starved ? 20000 : 0;		/* not elsewhere: this card's scans are over in less, and the driver calls a scan that ended before it looked a failed one */
	for (int i = 0; i < n && !died; i++) {
		rtw_os_lock(); rtw_os_delay_us(1000000); second++; rtw_os_unlock();
		nap(3000); host_settle();
		if (look) { rtw_sta_poll(); host_settle(); }
	}
	host_worker_nap = 0;
}

/* ---- the tests ---- */
/* this card's scans are over in no time: on a busy PC before the driver looks, which then says that it did not begin */
static int scan_begins(struct rtw_sta_scan *s)
{
	int r = -EINVAL;
	for (int i = 0; i < 50 && r == -EINVAL; i++) { scan_ends = 0; r = rtw_sta_scan(s); }
	return r;
}
static void test_scan(void)
{
	struct rtw_sta_scan all = { 0 };
	mgmt_seen = mgmt_channels = 0; card_beacon_freq = 5180;
	OK(scan_begins(&all) == 0);
	for (int i = 0; i < 100000 && !scan_ends; i++) nap(100);
	OK(scan_ends == 1 && scan_error == 0); OK(mgmt_seen > 0 && mgmt_channels);
	printf("  a scan: %u beacons passed on, %u of the firmware's scans\n", mgmt_seen, card_n.scans);
	scan_ends = 0;						/* called off in the middle */
	OK(scan_begins(&all) == 0);
	nap(500); rtw_sta_scan_abort();
	for (int i = 0; i < 40000 && !scan_ends; i++) nap(50);
	OK(scan_ends == 1 && scan_error == -ECANCELED);
}
static void test_join(void)
{
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 0x11, .ies = beacon + 36, .ies_len = 36 };
	static const u8 key[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 }, rsc[6] = { 0 };
	int r;
	memcpy(b.bssid, ap, 6);
	u32 heard = mgmt_seen;
	for (int i = 0; i < 2000 && mgmt_seen == heard; i++) { rtw_os_lock(); if (i % 100 == 0) card_beacon_now(5180); rtw_os_unlock(); nap(100); }
	OK((r = rtw_sta_join(&b)) == 0); if (r) printf("  join: %d, last word %s\n", r, host_last);
	u32 from = card_nsent; u8 auth[6] = { 0, 0, 1, 0, 0, 0 };
	OK(rtw_sta_tx_mgmt(0xb0, auth, 6) == 0);
	for (int i = 0; i < 20000 && card_nsent == from; i++) nap(100);
	const struct card_sent *s = &card_sent[from % SENT];
	OK(card_nsent == from + 1 && s->mgmt && s->len >= 30 && s->d[0] == 0xb0 && !memcmp(s->d + 4, ap, 6) && !memcmp(s->d + 10, card_mac, 6) && !memcmp(s->d + 24, auth, 6));
	OK(rtw_sta_authenticated() == 0); OK(rtw_sta_associated(1, beacon + 36, 36) == 0);
	OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_set_key(0, 1, gtk, rsc) == 0); OK(rtw_sta_authorize() == 0);
	OK(card_key_len[0] == 16 && !memcmp(card_key[0], key, 16) && !memcmp(card_key_peer[0], ap, 6)); OK(card_key_len[1] == 16 && !memcmp(card_key[1], gtk, 16));
}
static void test_transmit(u32 count)
{
	u8 eth[1514] = { 2, 0, 0, 0, 0, 9, 0, 3, 0x7f, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	u32 from = card_nsent, next = 0, busy = 0, left = 0, waited = 0;
	memcpy(eth + 6, card_mac, 6);
	for (u32 i = 0; i < count || from != card_nsent || (left && waited < 10000); ) {
		if (i < count) {
			u32 len = 60 + i % 1455;
			put_unaligned_le32(i, eth + 40);
			for (u32 k = 44; k < len; k++) eth[k] = (u8)(i + k);
			int r = rtw_sta_tx(eth, len);
			if (r == 0) { i++; busy = 0; } else if (r == -EBUSY && busy++ < 40000) nap(50); else { OK(!"stuck"); printf("  after %u frames, %u on the air: %d (stopped %d, hold %d, keyless %d, changing %d, may send %d, %u of %u in the card)\n", i, card_nsent, r, S.stopped, !!S.hold, S.keyless, !!S.changing, tx_allowed(), S.in_flight, S.meter.limit); return; }
		}
		rtw_os_lock();
		for (; from != card_nsent; from++) {
			const struct card_sent *s = &card_sent[from % SENT]; const u8 *d = s->d;
			if (card_nsent - from > SENT) { OK(!"not looked at"); from = card_nsent; break; }
			if (s->mgmt || (d[0] & 0xc) != 8 || (d[0] & 0x40)) continue;
			u32 l = 60 + next % 1455;
			/* header without the priority field, LLC, data; the frame says protected, the card makes the rest */
			bool ok = s->mode == 1 && s->len == 24 + 8 + l - 14 && get_unaligned_le32(d + 24 + 8 + 26) == next && (d[1] & 1) && !memcmp(d + 4, ap, 6) && !memcmp(d + 10, card_mac, 6) && !memcmp(d + 16, eth, 6);
			for (u32 k = 44; ok && k < l; k++) ok = d[24 + 8 - 14 + k] == (u8)(next + k);
			if (!ok) { OK(!"frame out of order or damaged"); printf("  frame %u: mode %u, %u bytes (wanted %u), fc %02x%02x, number %u\n", next, s->mode, s->len, 24 + 8 + l - 14, d[0], d[1], get_unaligned_le32(d + 58)); rtw_os_unlock(); return; }
			next++;
		}
		left = S.queued + S.in_flight;
		rtw_os_unlock();
		if (i == count) { nap(2000); waited++; }
	}
	OK(next == count && !left);
	printf("  %u data frames out in order, %u ms after the last one was given\n", next, waited * 2);
}

/* one frame of the network with packet number PN; BODY from LLC on */
static u8 hdr[40]; static u16 seq;
static u32 make_hdr(u64 pn, u8 keyid, const u8 *da)
{
	memset(hdr, 0, sizeof hdr);
	hdr[0] = 0x88; hdr[1] = 0x42; memcpy(hdr + 4, da, 6); memcpy(hdr + 10, ap, 6); memcpy(hdr + 16, "\2\0\0\0\0\x09", 6);
	put_unaligned_le16((u16)(seq++ << 4), hdr + 22);
	hdr[26] = (u8)pn; hdr[27] = (u8)(pn >> 8); hdr[29] = (u8)(0x20 | keyid << 6); put_unaligned_le32((u32)(pn >> 16), hdr + 30);
	return 34;
}
static u32 ms_of(u64 from) { return (u32)((rtw_os_now_ns() - from) / 1000000); }
static u64 pn;
static int give(struct card_rx *r, int parts)
{
	int x = -1;
	for (int i = 0; i < 2000 && x; i++) { rtw_os_lock(); x = card_receive(r, parts); rtw_os_unlock(); if (x) nap(100); }
	return x;
}
static bool quiet(u32 want)					/* waits for WANT frames, then whether more come */
{
	for (int i = 0; i < 5000 && rx_got < want; i++) nap(100);
	nap(want ? 3000 : 20000);
	return rx_got == want;
}
static struct card_rx one(const u8 *body, u32 len)
{
	struct card_rx r = { .hdr = hdr, .hlen = make_hdr(++pn, 0, card_mac), .body = body, .len = len, .first = true, .last = true };
	memcpy(r.da, card_mac, 6); memcpy(r.sa, "\2\0\0\0\0\x09", 6);
	return r;
}
static void test_receive(u32 count)
{
	static u8 body[1600]; struct card_rx r; u32 full = 0;
	memcpy(body, "\xaa\xaa\x03\0\0\0\x08\0", 8);
	rx_next = rx_got = rx_wrong = 0; rx_check = true;
	for (u32 i = 0; i < count; ) {
		rtw_os_lock();
		for (u32 k = 0; k < 1500 && i < count; k++) {
			u32 len = 4 + i % 1400; u16 s = seq;
			put_unaligned_le32(i, body + 8);
			for (u32 b = 4; b < len; b++) body[8 + b] = (u8)(i * 7 + b);
			r = one(body, 8 + len);
			if (card_receive(&r, 1)) { seq = s; pn--; full++; break; }
			i++;
		}
		rtw_os_unlock(); nap(100);
	}
	for (int k = 0; k < 50000 && rx_got < count; k++) nap(100);
	OK(rx_got == count && !rx_wrong && full);
	printf("  %u frames in, %u wrong; the card had no room %u times, %u buffers at most; the station dropped %u, replayed %u\n", rx_got, rx_wrong, full, card_n.rx_buffers, (u32)S.st.rx_dropped, (u32)S.st.rx_replayed);
	rx_check = false;
}
static void test_refused(void)
{
	static u8 body[600]; struct card_rx r; struct card_rx p[4];
	memcpy(body, "\xaa\xaa\x03\0\0\0\x08\0", 8); for (int i = 8; i < 600; i++) body[i] = (u8)i;
#define NOT(set) do { rx_got = 0; r = one(body, 100); set; OK(give(&r, 1) == 0); OK(quiet(0)); } while (0)
	rx_got = 0; r = one(body, 100); OK(give(&r, 1) == 0); OK(quiet(1) && rx_len == 14 + 92 && !memcmp(rx_last + 14, body + 8, 92)); u64 good = pn;
	NOT(r.clear = true; r.hlen = 26; hdr[1] = 2);			/* came in clear text, and says so */
	NOT(r.clear = true);						/* the header says protected, the card says it was not */
	NOT(r.decrypt_err = true; r.raw = true);
	NOT(r.decrypt_err = true);
	NOT(r.fcs_err = true);
	NOT(r.no_peer = true);
	NOT(hdr[29] = 0x60);						/* a key the network never gave out for us */
	u64 keep = pn; pn = good - 1; NOT((void)0); pn = good - 4; NOT((void)0); pn = keep;	/* played back: the last one, and an older one */
	NOT(r.no_pn = true);						/* the card left the packet number out: can't be judged */
	/* three frames in one: the parts share header and packet number */
	static u8 part[3][400]; u32 before = ath10k_mac_counts()->amsdu;
	r = one(NULL, 0);
	for (int i = 0; i < 3; i++) {
		memcpy(part[i], "\xaa\xaa\x03\0\0\0\x08\0", 8); memset(part[i] + 8, 0x40 + i, 392);
		p[i] = r; p[i].body = part[i]; p[i].len = 100 + 50 * (u32)i; p[i].first = i == 0; p[i].last = i == 2;
	}
	hdr[24] |= 0x80; rx_got = 0;
	OK(give(p, 3) == 0); OK(quiet(3) && rx_len == 14 + 192 && rx_last[14] == 0x42 && rx_last[14 + 191] == 0x42 && !memcmp(rx_last, card_mac, 6));
	OK(ath10k_mac_counts()->amsdu == before + 1);
	pn++; put_unaligned_le16((u16)pn, hdr + 26);			/* its first part is missing: nobody could judge what the rest is */
	rx_got = 0; OK(give(p + 1, 2) == 0); OK(quiet(0));
	/* a stranger can turn a frame into an A-MSDU by flipping one bit that nothing protects; the first part's address is then the beginning of LLC */
	pn++; put_unaligned_le16((u16)pn, hdr + 26); memcpy(p[0].da, "\xaa\xaa\x03\0\0", 6);
	rx_got = 0; OK(give(p, 3) == 0); OK(quiet(0));
	hdr[24] &= 0x7f;
	rx_got = 0; r = one(body, 100); OK(give(&r, 1) == 0); OK(quiet(1));	/* and it goes on */
	printf("  refused %u, torn %u, put together %u\n", ath10k_mac_counts()->refused, ath10k_mac_counts()->torn, ath10k_mac_counts()->amsdu);
}
/* What a card may say that cannot be right: the frame goes, nothing else does, and the next one comes in */
/* A frame to us alone counts only under the pairwise key, number 0; one under a group key's number leaves all packet numbers as they
 * are. Every way in: a frame of its own, the only part of an A-MSDU (the header is the group's, the driver writes the part's address
 * over it), several parts, and past ath10k_rx() straight to the station, which has to refuse it itself */
static void test_key_number(void)
{
	static u8 body[108]; static const u8 all[6] = { 1, 0, 0x5e, 0, 0, 0xfb }; struct card_rx r, p[2];
	struct { struct anx_ccmp_replay p, g[4]; } was; u32 refused;
	memcpy(body, "\xaa\xaa\x03\0\0\0\x08\0", 8); for (int i = 8; i < 108; i++) body[i] = (u8)i;
#define SAME() (!memcmp(&was.p, &S.rx_ptk, sizeof was.p) && !memcmp(was.g, S.rx_gtk, sizeof was.g))
#define OURS() do { rx_got = 0; r = one(body, 100); OK(give(&r, 1) == 0); OK(quiet(1)); } while (0)
	OURS();
	memcpy(&was.p, &S.rx_ptk, sizeof was.p); memcpy(was.g, S.rx_gtk, sizeof was.g);
	for (u8 k = 1; k < 4; k++) for (int way = 0; way < 4; way++) {
		refused = way < 3 ? ath10k_mac_counts()->refused : (u32)S.st.rx_dropped; rx_got = 0;	/* by the driver, or by the station */
		r = one(body, 100); pn--; make_hdr(0x7fffffff0000ull + k, k, way == 1 || way == 2 ? all : card_mac);
		if (way == 1 || way == 2) hdr[24] |= 0x80;
		if (way < 2) OK(give(&r, 1) == 0);
		else if (way == 2) { for (int i = 0; i < 2; i++) { p[i] = r; p[i].first = !i; p[i].last = i; } OK(give(p, 2) == 0); }
		else {
			struct sk_buff *s = dev_alloc_skb(34 + 100 + 8); struct ieee80211_rx_status *st = IEEE80211_SKB_RXCB(s);
			memset(st, 0, sizeof *st); st->flag = RX_FLAG_DECRYPTED; st->freq = 2412;
			skb_put_data(s, hdr, 34); skb_put_data(s, body, 100); memset(skb_put(s, 8), 0, 8);
			if (ieee80211_hw_check(S.hw, RX_INCLUDES_FCS)) memset(skb_put(s, 4), 0, 4);
			rtw_os_lock(); ieee80211_rx_napi(S.hw, NULL, s, NULL); rtw_os_unlock();
		}
		u32 now = refused;
		for (int i = 0; i < 50000 && now == refused; i++) { nap(100); now = way < 3 ? ath10k_mac_counts()->refused : (u32)S.st.rx_dropped; }
		OK(quiet(0)); OK(SAME());
		if (now == refused) printf("  key number %u, way %d: not refused where it should be\n", k, way);
		OK(now > refused);
	}
	for (int i = 0; i < 20; i++) OURS();
}
static void test_odd(void)
{
	static u8 body[1400]; struct card_rx r, p[3]; u32 n = 0, odd;
	static const u8 all[6] = { 1, 0, 0x5e, 0, 0, 0xfb };
	memcpy(body, "\xaa\xaa\x03\0\0\0\x08\0", 8); for (int i = 8; i < 1400; i++) body[i] = (u8)i;
#define NEXT() do { rx_got = 0; r = one(body, 100); OK(give(&r, 1) == 0); OK(quiet(1) && rx_len == 14 + 92 && !memcmp(rx_last + 14, body + 8, 92)); } while (0)
	static const u32 lengths[] = { 5000, 65535, 4096, 3700, 2048, 1800, 23, 1, 0 };
	NEXT();
	for (u32 i = 0; i < ARRAY_SIZE(lengths); i++) {
		odd = card_odd(S.hw->priv); rx_got = 0; r = one(body, 1300); r.says = lengths[i] + 1; OK(give(&r, 1) == 0); OK(quiet(0));
		NEXT(); OK(card_odd(S.hw->priv) == odd + (lengths[i] != 0));	/* after the next frame: reports are taken in order */
	}
	rx_got = 0; r = one(body, 100); r.raw = true; r.says = 27 + 1; OK(give(&r, 1) == 0); OK(quiet(0)); NEXT();
	r = one(body, 100); hdr[24] |= 0x80;				/* the middle one of three, and the frame that follows in the same message */
	for (int i = 0; i < 3; i++) { p[i] = r; p[i].first = !i; p[i].last = i == 2; }
	p[1].says = 3001; rx_got = 0; OK(give(p, 3) == 0); OK(quiet(0)); NEXT();
	p[0] = p[1] = one(body, 100); p[0].says = 3001; rx_got = 0; OK(give(p, 2) == 0); OK(quiet(1)); NEXT();
	/* frames the firmware has answered itself have no descriptor; on a network with keys the station takes none of them */
	for (u32 l = 2030; l < 4200; l++) { r = one(body, 100); r.offload = true; r.says = l + 1; if (give(&r, 1)) break; n++; }
	OK(n == 4200 - 2030); rx_got = 0; OK(quiet(0)); NEXT();
	r = one(body, 100); r.offload = true; rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(0)); NEXT();
	/* no packet number, and what follows the header in its place */
	host_awaits = "without a packet number"; host_heard = 0;
	for (int i = 0; i < 20; i++) { r = one(body, 100); r.llc = true; rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(0)); }
	OK(host_heard == 1); NEXT();
	/* to everybody: the group key's own numbers; parts of an A-MSDU can't come with it */
	for (u32 i = 1; i <= 3; i++) {
		r = one(body, 100); make_hdr(i, 1, all); memcpy(r.da, all, 6); rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(1) && !memcmp(rx_last, all, 6));
		rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(0));	/* the same once more */
	}
	for (int own = 0; own < 2; own++) {
		r = one(body, 100); make_hdr(0x7fffffff0000ull + (u32)own, 1, all); hdr[24] |= 0x80;
		for (int i = 0; i < 2; i++) { p[i] = r; memcpy(p[i].da, own && i ? card_mac : all, 6); p[i].first = !i; p[i].last = i; }
		u32 torn = ath10k_mac_counts()->torn; rx_got = 0; OK(give(p, 2) == 0); OK(quiet(0)); NEXT();
		OK(ath10k_mac_counts()->torn == torn + 1);	/* given up here; the station would refuse it too */
	}
	test_key_number();
	r = one(body, 100); make_hdr(4, 1, all); memcpy(r.da, all, 6); rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(1));
	/* reports without addresses, which this firmware has no use for; and a report of more sent frames than it names */
	static u8 e[64]; odd = card_odd(S.hw->priv);
	memset(e, 0, sizeof e); e[0] = card_msg.frag_ind; rtw_os_lock(); card_htt(e, 24); rtw_os_unlock(); NEXT();
	memset(e, 0, sizeof e); e[0] = card_msg.rx_ind; e[11] = 1; memset(e + 12, 3, 52); rtw_os_lock(); card_htt(e, 64); rtw_os_unlock(); NEXT();
	OK(card_odd(S.hw->priv) == odd + 2); OK(!card_waiting(S.hw->priv));
	host_awaits = "names more sent frames"; host_heard = 0; odd = card_odd(S.hw->priv);
	memset(e, 0xff, sizeof e); e[0] = card_msg.tx_done; e[1] = 0; e[2] = 255; e[3] = 0xff; rtw_os_lock(); card_htt(e, 8); rtw_os_unlock();
	for (int i = 0; i < 5000 && card_odd(S.hw->priv) == odd; i++) nap(100);
	OK(card_odd(S.hw->priv) == odd + 1); NEXT();
	/* statistics of what was sent: of more sendings than there is room for, and shorter than they are; then right ones, and a log of another kind */
	static u8 l[4 + 12 + 136 + 50]; card_counts_sendings(S.hw->priv);
	for (int i = 0; i < 4; i++) {
		memset(l, 0, sizeof l); l[0] = card_msg.log; l[4 + 4] = i == 3 ? 1 : 2; l[4 + 12 + 136 + 48] = i ? 4 : 255; host_quiet = i < 2;
		odd = card_odd(S.hw->priv); rtw_os_lock(); card_htt(l, i == 1 || i == 3 ? 40 : sizeof l); rtw_os_unlock(); NEXT(); host_quiet = 0;
		OK(card_odd(S.hw->priv) == odd + (i < 2));
	}
	seconds(12, true); OK(!died); NEXT();
	printf("  %u reports that could not be right, refused %u\n", card_odd(S.hw->priv), ath10k_mac_counts()->refused);
}
/* a buffer nobody gave the card, or one it hadn't filled: ath10k takes no frame any more after that, so the card must be started anew */
static void test_out_of_step(bool stray)
{
	static u8 body[100] = { 0xaa, 0xaa, 3, 0, 0, 0, 8 }; struct card_rx r = one(body, 100); u64 t0;
	rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(1));
	r = one(body, 100); if (stray) r.stray = true; else r.undone = true;
	rx_got = 0; OK(give(&r, 1) == 0); OK(quiet(0)); t0 = rtw_os_now_ns();
	host_quiet = 1; for (int i = 0; i < 60 && !died; i++) seconds(1, true); host_quiet = 0;
	OK(died == 1 && ms_of(t0) < 10000); printf("  noticed after %u ms\n", ms_of(t0));
}
/* The router is gone: this firmware counts the beacons and says so once. The station above asks the router then; ath10k reports again
 * after 3 s, unless a beacon came. The station's own count of beacons must stay out of it */
static void test_vanished(void)
{
	lost = 0; seconds(12, true); OK(lost == 0);
	rtw_os_lock(); card_ap_gone(); rtw_os_unlock();
	for (int i = 0; i < 20000 && !lost; i++) nap(100);
	OK(lost == 1); seconds(5, true); OK(lost == 2); seconds(6, true); OK(lost == 2 && !died);
	lost = 0;
	rtw_os_lock(); card_ap_gone(); rtw_os_unlock();
	for (int i = 0; i < 20000 && !lost; i++) nap(100);
	u32 heard = mgmt_seen; rtw_os_lock(); card_beacon_now(5180); rtw_os_unlock();
	for (int i = 0; i < 20000 && mgmt_seen == heard; i++) nap(100);
	OK(mgmt_seen != heard); seconds(6, true); OK(lost == 1);
}
static const u8 small[60] = { 2, 0, 0, 0, 0, 9, 0, 3, 0x7f, 0x12, 0x34, 0x56, 8, 0, 0x45 };
static void test_dies(int how)
{
	OK(!died);
	if (how == 0) { u32 e = card_n.echo; seconds(30, true); OK(!died && card_n.echo - e >= 4); }	/* it answers all the time */
	if (how == 3) { card_sw.hung = true; for (int i = 0; i < 20; i++) rtw_sta_tx(small, 60); return; }	/* stopped before anybody noticed */
	host_quiet = 1;
	if (how == 0) { rtw_os_lock(); card_crash(); rtw_os_unlock(); for (int i = 0; i < 20000 && !died; i++) nap(100); }
	else if (how == 1) { card_sw.hung = true; for (int i = 0; i < 60 && !died; i++) seconds(1, true); }
	else { card_sw.stuck = true; for (int i = 0; i < 60 && !died; i++) { rtw_sta_tx(small, 60); seconds(1, true); } }
	host_quiet = 0;
	OK(died == 1);
}

/* ---- one fault each, in a run of its own (CASE=name): the driver must say so in finite time, give everything back and go on afterwards ---- */
static int start_and_join(void) { int r; died = 0; OK((r = rtw_sta_start(NULL)) == 0); if (r) printf("  start: %d, last word: %s\n", r, host_last); else test_join(); return r; }
static void end(void) { rtw_sta_stop(); rtw_os_bus_master(NULL, false); }
/* a new key in the middle of transfers both ways: nothing is lost for good, and the packet numbers begin again with the new key */
static void test_rekey(void)
{
	static const u8 body[100] = { 0xaa, 0xaa, 3, 0, 0, 0, 8 }; u32 late = 0;
	for (int k = 0; k < 20; k++) {
		u8 key[16] = { (u8)k, 1, 2 }, gtk[16] = { (u8)k, 9 }, rsc[6] = { 0 }; u32 from = card_nsent, in, wire = 0;
		rtw_os_lock(); for (int i = 0; i < 100; i++) { struct card_rx r = one(body, 100); card_receive(&r, 1); } rtw_os_unlock();
		for (int i = 0; i < 100; i++) rtw_sta_tx(small, 60);
		OK(rtw_sta_set_key(1, 0, key, NULL) == 0); OK(rtw_sta_set_key(0, k & 1 ? 1 : 2, gtk, rsc) == 0);
		OK(!memcmp(card_key[0], key, 16));
		pn = 0; nap(2000); in = rx_got;
		rtw_os_lock(); for (int i = 0; i < 50; i++) { struct card_rx r = one(body, 100); card_receive(&r, 1); } rtw_os_unlock();
		for (int i = 0; i < 20000 && rx_got - in < 50; i++) nap(100);
		if (rx_got - in < 50) late++;
		for (int i = 0; i < 20000 && (wire = card_nsent - from) < 100; i++) nap(100);
		OK(wire == 100);
	}
	OK(!late); if (late) printf("  after %u of 20 changes frames did not come in\n", late);
}
/* it answers nothing but ones from one read on, tried at many places from the first of the probe to the running card: the driver must come to an
 * end each time, give everything back, and find the card when it is there again */
int fflush(void *); unsigned int alarm(unsigned int);
static void test_goes(void)
{
	u32 probed, started, n = 0, refused = 0, longest = 0;
	host_quiet = 1;
	card_power_on(); OK(rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL) == 0); probed = card_sw.nread;
	OK(rtw_sta_start(NULL) == 0); started = card_sw.nread; rtw_sta_stop(); rtw_os_bus_master(NULL, false); rtw_sta_remove(); gone(__LINE__);
	for (u32 k = 1; k < started + 20; k += 1 + started / 60, n++) {
		u64 t0; int r;
		card_power_on(); card_sw.dies_at = k; died = 0; t0 = rtw_os_now_ns();
		alarm(120);		/* the longest takes 20 s; without an end the signal ends it */
		r = rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL);
		if (r) refused++;
		else { rtw_sta_start(NULL); for (int i = 0; i < 3 && !died; i++) seconds(1, true); rtw_sta_stop(); rtw_os_bus_master(NULL, false); rtw_sta_remove(); }
		longest = max(longest, (u32)ms_of(t0)); gone(__LINE__); alarm(0);
		if (getenv("LOUD")) { printf("read %u: %d, %u ms\n", k, r, (u32)ms_of(t0)); fflush(stdout); }
	}
	host_quiet = 0; OK(refused && refused < n); OK(longest < 60000);
	printf("  gone from one of %u places on (%u reads for the probe, %u with the start): refused %u times, the longest took %u ms\n", n, probed, started, refused, longest);
}
/* the firmware's messages damaged in one place or another, while it starts, scans, is joined and sends both ways */
static void test_nonsense(void)
{
	const char *few = getenv("ROUNDS"); u32 rounds = 15, refused = 0, given = 0, unjoined = 0;
	const struct rtw_sta_scan all = { 0 };
	if (few) for (rounds = 0; *few; few++) rounds = rounds * 10 + (u32)(*few - '0');
	for (u32 k = 0; k < rounds; k++) {
		int r;
		if (getenv("LOUD")) { printf("round %u at %u ms\n", k, (u32)ms_of(0)); fflush(stdout); }
		host_quiet = 1; card_power_on(); card_seed(k * 7919 + 1); died = 0;
		if (k % 3 == 0) card_sw.odd = 4 << k % 4;
		r = rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL);
		if (r) { refused++; gone(__LINE__); continue; }
		if (k % 3 == 1) card_sw.odd = 4 << k % 4;
		if (rtw_sta_start(NULL) == 0) {
			if (k % 3 == 2) { int was = bad; if (k % 2) test_join(); unjoined += bad != was; bad = was; card_sw.odd = 4 << k % 5; }
			rtw_sta_scan((void *)&all);
			for (int i = 0; i < 400 && !died; i++) { rtw_sta_tx(small, 60); card_beacon_now(2412); if (i % 40 == 0) seconds(1, true); nap(100); }
			given += !!died;
		} else refused++;
		rtw_sta_stop(); rtw_os_bus_master(NULL, false); rtw_sta_remove(); gone(__LINE__);
	}
	host_quiet = 0; card_power_on();
	printf("  damaged messages, %u rounds: refused %u times, given up %u times, not joined %u times\n", rounds, refused, given, unjoined);
}
/* No memory: every block for the card (what 0) or of ordinary memory (what 1) that recognising, starting and joining ask for is refused
 * once; it fails and gives everything back, or goes on without. Then none at all in the middle of transfers: frames may be lost,
 * nothing else, and all is well when there is memory again */
static int try_join(void)
{
	struct rtw_sta_bss b = { .channel = 36, .beacon_int = 100, .capability = 0x11, .ies = beacon + 36, .ies_len = 36 };
	static const u8 key[16] = { 7, 7, 1, 2, 3 }, gtk[16] = { 9 }, rsc[6] = { 0 }; u8 auth[6] = { 0, 0, 1, 0, 0, 0 }; int r;
	memcpy(b.bssid, ap, 6); u32 heard = mgmt_seen;
	for (int i = 0; i < 2000 && mgmt_seen == heard; i++) { rtw_os_lock(); if (i % 100 == 0) card_beacon_now(5180); rtw_os_unlock(); nap(100); }
	(r = rtw_sta_join(&b)) || (r = rtw_sta_tx_mgmt(0xb0, auth, 6)) || (r = rtw_sta_authenticated()) || (r = rtw_sta_associated(1, beacon + 36, 36)) ||
	    (r = rtw_sta_set_key(1, 0, key, NULL)) || (r = rtw_sta_set_key(0, 1, gtk, rsc)) || (r = rtw_sta_authorize());
	return r;
}
static bool link_up(void)
{
	u32 from = rx_got, sent = card_nsent; struct card_rx r;
	static const u8 body[100] = { 0xaa, 0xaa, 3, 0, 0, 0, 8 };
	for (int k = 0; k < 50; k++) {
		rtw_os_lock(); r = one(body, 100); card_receive(&r, 1); rtw_os_unlock(); rtw_sta_tx(small, 60);
		for (int i = 0; i < 100 && (rx_got == from || card_nsent == sent); i++) nap(100);
		if (rx_got != from && card_nsent != sent) return true;
		seconds(1, true);
	}
	return false;
}
/* while the driver sleeps its own threads have their turn, as on a busy PC: a second try for a buffer, due 50 ms after the first, then comes in
 * the middle of whatever goes on, the reset at the end above all */
static __thread bool tester;
static void turns(void) { if (tester) host_settle(); }
static void test_nomem(void)
{
	host_quiet = 1; tester = true; host_on_sleep = turns;
	for (int what = 0; what < 2; what++) {
		int *fail = what ? &host_mem_fail : &host_dma_fail; int k = 1, stage = 0, lived = 0, failed[3] = { 0 };
		for (; k < 20000; k += k < 60 ? 1 : 1 + k / 23) {
			died = 0; *fail = k; stage = 0; bool past;
			if (probe() == 0) {
				stage = 1;
				if (rtw_sta_start(NULL) == 0) { stage = 2; if (try_join() == 0) stage = 3; end(); }
				past = *fail != 0; *fail = 0;
				if (!past && stage < 3) { died = 0; if (!start_and_join()) end(); }	/* the next try has its memory */
				rtw_sta_remove();
			} else { past = *fail != 0; *fail = 0; }
			if (stage < 3) failed[stage]++; else lived++;
			gone(__LINE__);
			if (past) break;
		}
		OK(k > 10 && k < 20000);
		printf("  %s: about %d requests until joined; one refused: %d times not recognised, %d not started, %d not joined, %d went on\n",
			what ? "ordinary memory" : "memory for the card", k, failed[0], failed[1], failed[2], lived);
		died = 0; OK(probe() == 0); if (start_and_join()) return;
		for (int k = 0; k < 20; k++) {
			*fail = k & 1 ? 1 + k : -1;
			rtw_os_lock(); for (int i = 0; i < 30; i++) { static const u8 body[100] = { 0xaa, 0xaa, 3, 0, 0, 0, 8 }; struct card_rx r = one(body, 100); card_receive(&r, 1); } rtw_os_unlock();
			for (int i = 0; i < 30; i++) rtw_sta_tx(small, 60);
			seconds(1, true); *fail = 0;
		}
		OK(!died); OK(link_up()); end(); rtw_sta_remove(); gone(__LINE__);
	}
	host_quiet = 0; host_on_sleep = NULL;
}
/* The engines say they have sent more than they were given. While frames wait in the card too: none of those may be taken for sent. (The lie
 * must be one: "5 more than I sent" is believable when 5 wait, and the driver then clears what the card has yet to read) */
static void test_ahead(void)
{
	static const u8 body[100] = { 0xaa, 0xaa, 3, 0, 0, 0, 8 }; u32 from, in;
	from = card_nsent; card_sw.ahead = 5; for (int i = 0; i < 40; i++) { rtw_sta_tx(small, 60); nap(500); } seconds(1, true);
	for (int i = 0; i < 20000 && card_nsent - from < 40; i++) nap(100);
	OK(card_nsent - from == 40);			/* (one left over would be taken for a wrong one below) */
	from = card_nsent; in = rx_got; card_sw.lag = true;
	for (int i = 0; i < 20; i++) rtw_sta_tx(small, 60);
	for (int i = 0; i < 3; i++) { struct card_rx r = one(body, 100); OK(give(&r, 1) == 0); nap(500); }	/* the driver looks at the sent ones whenever something comes in */
	for (int i = 0; i < 20000 && rx_got - in < 3; i++) nap(100);
	OK(rx_got - in == 3 && card_nsent == from);
	card_sw.lag = false; for (int i = 0; i < 20000 && card_nsent - from < 20; i++) nap(100);
	OK(card_nsent - from == 20);
	seconds(1, true); card_sw.ahead = 0; seconds(1, true); test_transmit(1500); OK(!died);
}
/* No memory for a receive buffer: the driver tries again 50 ms later, and just then the card is being reset, which takes that long. The rings
 * look empty in there; filled a second time, what was in them never comes back */
static void test_refill(void)
{
	int k = 1, refused = 0;
	host_on_sleep = host_settle;			/* while the driver sleeps, what is due runs: else this shows one time in four */
	for (; k < 1000; k++) {
		card_power_on(); card_sw.long_reset = true; host_dma_fail = k; host_quiet = 1;
		int r = rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL);
		bool past = host_dma_fail != 0; host_dma_fail = 0; host_quiet = 0;
		if (r == 0) rtw_sta_remove(); else refused++;
		gone(__LINE__);
		if (past) break;
	}
	host_on_sleep = NULL;
	OK(k > 10 && k < 1000 && refused < k - 5); printf("  one of %d requests refused, long resets: %d times not recognised\n", k - 1, refused);
}
/* the firmware asks for memory, as some do: what it can mean is given, anything else is refused before macOS is asked */
static void test_wants(void)
{
	static const struct { u32 says, units, size; bool good; } w[] = { { 1, 10, 1000, true }, { 1, 1, 1 << 20, true }, { 1, 1, 1u << 30, false }, { 1, 1, 0xffffffff, false },
		{ 1, 0x40000001, 4, false }, { 1, 0xffffffff, 0xfffffffc, false }, { 1, 5, 0, false }, { 2, 10, 1000, false }, { 16, 10, 1000, false } };
	for (u32 i = 0; i < ARRAY_SIZE(w); i++) {
		u64 t0 = rtw_os_now_ns(); alarm(60);	/* each by itself: a refused start waits 10 s for the firmware, seven of them came close to 80 s */
		memset(&card_sw, 0, sizeof card_sw); card_power_on();
		card_sw.wants.says = w[i].says; card_sw.wants.units = w[i].units; card_sw.wants.size = w[i].size;
		int r = rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL);	/* (probe() makes a sound card of it) */
		printf("  %u requests, %u x %u bytes: probe %d after %u ms\n", w[i].says, w[i].units, w[i].size, r, ms_of(t0));
		OK(w[i].good ? r == 0 : r < 0);
		if (!r) { if (!start_and_join()) end(); rtw_sta_remove(); }
		gone(__LINE__); alarm(0);
	}
	memset(&card_sw, 0, sizeof card_sw); card_power_on();
}
static void one_case(const char *c)
{
	int r; u64 t0; const struct rtw_sta_scan all = { 0 };
	card_power_on(); t0 = rtw_os_now_ns();
#define IS(x) (!strcmp(c, x))
	if (IS("goes") || IS("nonsense")) { if (IS("goes")) test_goes(); else test_nonsense(); r = probe(); OK(r == 0); if (!r) { if (!start_and_join()) end(); rtw_sta_remove(); gone(__LINE__); } return; }
	if (IS("nomem")) { test_nomem(); return; }
	if (IS("refill")) { test_refill(); return; }
	if (IS("wants")) { test_wants(); return; }
	if (IS("variant")) { static const u8 t[] = "\x01\x05\0\0\x07" "abc\0" "\0" "\xf8\x09\0\0\0\0\0\0\x01" "BDF_RV_0519\0" "\0" "\x7f\x04\0\0" "\0"; memcpy(smbios, t, sizeof t); smbios_len = sizeof t; host_awaits = "variant 'RV_0519'"; }
	if (IS("cut")) { static const u8 t[] = "\xf8\x09\0\0\0\0\0\0\x01" "BDF_RV_0519"; memcpy(smbios + 64 - 20, t, 20); memmove(smbios, smbios + 44, 20); smbios_len = 20; host_awaits = "variant ''"; }
	if (IS("noboard")) { static struct card_type x; x = *card_type; x.subvendor = 0x1234; x.subdevice = 0x5678; card_type = &x; host_awaits = "subsystem-vendor=1234,subsystem-device=5678"; }
	if (IS("noready")) card_sw.no_ready = true;
	if (IS("dead")) card_sw.crash_loop = true, card_power_on(), card_sw.crash_loop = true;
	if (IS("slow")) card_sw.slow = true;
	if (IS("nobmi")) card_sw.no_bmi = true, master_off = 0;
	host_quiet = 1;
	r = rtw_sta_probe(NULL, 0x168c, card_type->id, card_type->subvendor, card_type->subdevice, &ev, NULL);
	host_quiet = 0;
	printf("  %s: probe %d after %u ms, last word: %s\n", c, r, ms_of(t0), host_last);
	if (IS("nobmi")) { OK(held_first == 2); printf("  %u packets out when the bus went\n", held_first); }	/* question and answer: still the card's until then */
	if (IS("noready") || IS("dead") || IS("nobmi")) {
		OK(r < 0 && ms_of(t0) < 30000); gone(__LINE__);
		card_power_on(); r = probe(); OK(r == 0); if (r) return;			/* the next try finds a sound card */
		if (!start_and_join()) end();
	} else if (IS("noboard")) {
		OK(host_heard > 0); if (r) { gone(__LINE__); return; }
		if (!start_and_join()) end();
	} else if (r) { OK(!"probe"); return; }
	else if (IS("variant") || IS("cut")) { OK(host_heard > 0); if (!start_and_join()) end(); }
	else if (IS("slow")) { if (!start_and_join()) { test_transmit(300); test_receive(1000); test_rekey(); end(); } }
	else if (IS("ahead")) { if (!start_and_join()) { test_ahead(); end(); } }
	else if (IS("base")) { OK((r = rtw_sta_start(NULL)) == 0); test_scan(); test_join(); test_transmit(1500); test_receive(1500); test_refused(); test_vanished();
		u32 before = rtw_skb_outstanding(); end(); printf("  the stop: %u packets before, %u when the bus went, %u after\n", before, held, rtw_skb_outstanding());
		OK(before > 1100 && held + 100 > before);		/* the card's receive buffers were still there when it lost the bus */
	}
	else if (IS("crash") || IS("hung") || IS("stuck") || IS("hungstop")) {
		if (!start_and_join()) { test_dies(IS("crash") ? 0 : IS("hung") ? 1 : IS("stuck") ? 2 : 3); end(); memset(&card_sw, 0, sizeof card_sw); if (!start_and_join()) end(); }
	}
	else if (IS("odd")) { alarm(80); if (!start_and_join()) { test_odd(); end(); } }	/* a few seconds; without an end the signal says so */
	else if (IS("stray") || IS("undone")) { if (!start_and_join()) { test_out_of_step(IS("stray")); end(); if (!start_and_join()) { test_receive(1500); end(); } } }
	else if (IS("rekey")) { if (!start_and_join()) { test_rekey(); OK(!died); end(); } }
	else if (IS("nokey")) {
		if (!start_and_join()) {
			u8 key[16] = { 5 }; card_sw.no_key_word = true; t0 = rtw_os_now_ns();
			r = rtw_sta_set_key(1, 0, key, NULL); OK(r < 0 && ms_of(t0) < 10000); printf("  key: %d after %u ms\n", r, ms_of(t0));
			end();
		}
	} else if (IS("noscanend")) {
		OK((r = rtw_sta_start(NULL)) == 0);
		card_sw.no_scan_end = true; scan_ends = 0; t0 = rtw_os_now_ns(); OK(rtw_sta_scan((void *)&all) == 0);
		for (int i = 0; i < 60 && !scan_ends && !died; i++) seconds(1, true);
		printf("  scan: ended %u with %d, after %u ms, died %u\n", scan_ends, scan_error, ms_of(t0), died); OK(scan_ends == 1 || died);
		card_sw.no_scan_end = false;
		if (died) { end(); died = 0; OK(rtw_sta_start(NULL) == 0); }
		test_scan(); end();
	} else if (IS("mute")) {
		if (!start_and_join()) {			/* no interrupt comes any more: the clock must do, or the card is started anew */
			u32 from = card_nsent; card_sw.mute = true;
			for (int i = 0; i < 40 && !died; i++) { rtw_sta_tx(small, 60); seconds(1, true); }
			printf("  without interrupts: %u of 40 frames sent, reports taken in %d, died %u\n", card_nsent - from, rtw_skb_outstanding(), died);
			OK(!died && card_nsent - from == 40);
			end(); card_sw.mute = false; if (!start_and_join()) end();
		}
	} else if (IS("stand")) {
		if (!start_and_join()) {			/* the whole PC stands still (a paused VM) for eight seconds, in the middle of frames and of keys: it all goes on, and an access point that is gone is still noticed */
			for (int k = 0; k < 3; k++) {
				char c[80]; snprintf(c, sizeof c, "(sleep 0.%d; kill -STOP %d; sleep 8; kill -CONT %d) &", 2 + 3 * k, getpid(), getpid());
				t0 = rtw_os_now_ns(); OK(system(c) == 0);
				if (k < 2) { while (ms_of(t0) < 9000 && !died) { rtw_sta_tx(small, 60); usleep(300); } }
				else for (int i = 0; ms_of(t0) < 9000 && !died; i++) { u8 key[16] = { 6, i }; OK(rtw_sta_set_key(0, 1 + i % 2, key, NULL) >= 0); }
				seconds(3, true); printf("  stand %d: %u ms, died %u\n", k, ms_of(t0), died); OK(!died);
			}
			test_transmit(300); test_receive(1000); OK(!died); test_vanished(); end();
		}
	} else if (IS("again")) {
		if (!start_and_join()) {			/* it crashes again before anybody has joined: nothing may point at the station of the first time */
			test_dies(0); end(); died = 0;
			OK((r = rtw_sta_start(NULL)) == 0); test_dies(0); end();
			if (!start_and_join()) end();
		}
	} else if (IS("loop")) {
		if (!start_and_join()) {			/* it crashes, and then will not start for a while */
			host_quiet = 1; card_sw.crash_loop = true; rtw_os_lock(); card_crash(); rtw_os_unlock();
			for (int i = 0; i < 20000 && !died; i++) nap(100);
			OK(died == 1); end();
			for (int k = 0; k < 3; k++) { died = 0; r = rtw_sta_start(NULL); OK(r < 0); if (!r) end(); }
			host_quiet = 0; card_sw.crash_loop = false; if (!start_and_join()) end();
		}
	} else OK(!"no such case");
	rtw_sta_remove(); gone(__LINE__);
}

int main(void)
{
	const char *want = getenv("CARD"); unsigned long t; int r;
	setlinebuf(stdout);
	card_type = types;
	for (unsigned i = 0; i < ARRAY_SIZE(types); i++) if (want && !strcmp(types[i].name, want)) card_type = &types[i];
	host_fw_dir = getenv("ATH10K_FW");
	if (!host_fw_dir) { printf("ath10k: no ATH10K_FW, nothing tested\n"); return 0; }
	host_quiet = getenv("LOUD") ? 0 : host_quiet;
	card_beacon = beacon; card_beacon_len = sizeof beacon - 4;
	host_on_master = on_master;
	rtw_lnx_start(); host_threads();
	starved = getenv("STARVED") != NULL;	/* a busy PC: while seconds go by, no processor for 20 ms: the interrupt thread in each of them, the driver's threads after each wake-up */
	if (!starved) host_clock = turn_clock;	/* (there the driver is to see the lost time) */
	pthread_create(&t, NULL, card_main, NULL); pthread_create(&t, NULL, irq_thread_main, NULL);
	if (getenv("CASE")) {
		one_case(getenv("CASE"));
		printf("ath10k %s, %s: %d checks, %d failed, %u complaints of the card\n", card_type->name, getenv("CASE"), checks, bad, card_faults); exit(bad || card_faults);
	}
	r = probe();
	OK(r == 0);
	if (r || !S.hw) { printf("ath10k %s: not found (%d), last word: %s\n", card_type->name, r, host_last); exit(1); }
	{ u8 mac[6]; char fw[32]; unsigned bands; rtw_sta_info(mac, fw, &bands); OK(!memcmp(mac, card_mac, 6) && bands == 3); printf("  firmware %s, bands %u, %u bytes of it, %u of board data\n", fw, bands, card_n.fw_bytes, card_n.board_bytes); }
	OK(card_n.fw_bytes > 100000 && card_n.board_bytes >= 8000);
	for (int round = 0; round < 6; round++) {
		died = 0;
		r = rtw_sta_start(NULL);
		if (r) printf("  start: %d; last word: %s\n", r, host_last);
		OK(r == 0);
		if (r) break;
		if (round == 0) test_scan();
		if (round >= 1) {
			test_join();
			if (round == 1) { test_transmit(5000); test_receive(5000); test_refused(); test_vanished(); }
			if (round >= 2) test_dies(round - 2);
			else { card_sw.lose_reports = true; for (int i = 0; i < 100; i++) rtw_sta_tx(small, 60); }	/* stopped out of the middle of it all */
		}
		rtw_sta_stop(); rtw_os_bus_master(NULL, false);	/* as rtw_xnu_run(false) */
		memset(&card_sw, 0, sizeof card_sw);
	}
	rtw_sta_remove(); gone(__LINE__); OK(master_on >= 3 && master_off >= 3);
	printf("ath10k %s: %d checks, %d failed, %u complaints of the card; %u starts of the firmware, %u crashes\n", card_type->name, checks, bad, card_faults, card_n.boots, card_n.crashes);
	exit(card_unset() || bad || card_faults);
}
