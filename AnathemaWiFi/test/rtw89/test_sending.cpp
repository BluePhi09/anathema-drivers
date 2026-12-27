/*
 * The pairwise key changes, and the link ends, while macOS sends without a pause (host test): Rtw89Backend.cpp on kit.h, rtw89_sta.c
 * and Realtek's code below it, and a card that looks at every frame when it sends it (sending_card.c).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../host/kit.h"
#define anx_wpa_input testWpaInput                      /* the handshake says what the test wants */
#define anx_wpa_wants_snonce testWpaWants
#include "../../src/rtw89/Rtw89Backend.cpp"
#ifdef CARD_8852A
enum { DEVICE = 0x8852 };
#else
enum { DEVICE = 0xc852 };
#endif
#include <pthread.h>
#include <unistd.h>
#ifdef OLD_DRIVER                                       /* a driver from before send(): shows what this test finds in it */
#define SEND tx
#else
#define SEND send
#endif

extern "C" {
extern struct card_counts { unsigned long data, clear, keyless, eapol, bye, early, lost, back, thrown, orphans; } card_seen;
extern unsigned card_asked, card_answers;
extern void (*card_on_mgmt)(void), card_pull(bool out), (*card_answer)(const uint8_t *f, unsigned len);
extern int card_lose, card_dumb, card_stuck, card_has_key, card_slow;
uint64_t rtw_os_now_ns(void); void host_settle(void); extern void (*host_on_worker_sleep)(void); int card_begin(void); int card_associate(uint8_t bssid[6]); void card_time(unsigned); unsigned card_keeps(void); unsigned card_unreported(void); void card_anew(void);
void card_second(void); unsigned card_limit(unsigned set); bool card_given_up(void); extern uint64_t (*host_clock)(void); void card_on_sleep(void (*)(void)); void card_commands(unsigned);
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
}
void rtw_xnu_reserve() {} void rtw_xnu_detach() {} void rtw_xnu_kick() {} void rtw_xnu_run(bool) {}
bool rtw_xnu_attach(IOPCIDevice *, void (*)(void *), void *) { return true; }
void rtw_xnu_counts(struct rtw_xnu_counts *c) { memset(c, 0, sizeof *c); }

static int bad, wpaSays;
int testWpaInput(struct anx_wpa *w, const uint8_t *, size_t, uint8_t *out, size_t *n)
{
	if (wpaSays & ANX_WPA_EV_INSTALL_PTK)
		for (unsigned i = 0; i < 16; i++) w->ptk[32 + i] = (uint8_t)rand();
	memset(out, 0x11, 99); *n = 99;
	return wpaSays;
}
int testWpaWants(const struct anx_wpa *, const uint8_t *, size_t) { return 0; }

struct Client : WiFiBackendClient {
	unsigned fatal = 0, space = 0;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiTxSpace() override { space++; }
	void wifiFatalError(int) override { fatal++; }
} cl;
static Rtw89Backend *b;
static bool load = true;
static unsigned long offered;
static unsigned per = 40, every = 1; static uint64_t due;       /* the card sends PER frames every EVERY ms */

/* the driver's threads: raced with while the keys change, waited for where frames and milliseconds are counted, or a busy PC decides */
static bool settled = true;

/* the card's time: the backend's sleeps and those of Realtek's code below it */
static uint64_t cardMs() { return rtw_os_now_ns() / 1000000; }

static void offer(unsigned n)
{
	static const uint8_t e[100] = { 2, 9, 9, 9, 9, 9, 0, 0xe0, 0x4c, 0x12, 0x34, 0x56, 8, 0, 0x45 };
	for (; load && n; n--) if (b->SEND(e, sizeof e) != kWiFiOK) break; else offered++;
}
/* A slow card sends each frame that was due since its last turn. Its time passes in the sleeps of the driver's threads too: were it to stand
 * still in those, a burst would follow, and the driver would measure a fast link */
static void slowCard()
{
	static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&one);
	unsigned n = 0;
	if (every <= 1 || !card_keeps()) due = cardMs() + every;
	for (; cardMs() >= due; due += every) n += per;
	if (n) card_time(n);
	pthread_mutex_unlock(&one);
}
static void tick()                                      /* somebody sleeps: macOS sends, the card sends */
{
	static bool busy;
	if (busy) return;
	busy = true;
	offer(30);
	if (!b->pushLock->held) b->service();
	if (settled) host_settle(); else usleep(30);    /* the driver's own threads */
	slowCard();
	card_time(every > 1 ? 0 : per);
	offer(30);
	busy = false;
}
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: "); printf(__VA_ARGS__); putchar('\n'); } } while (0)

static void fill() { for (int i = 0; i < 6; i++) { offer(128); if (!b->pushLock->held) b->service(); if (settled) host_settle(); else usleep(30); } }
static int key(uint8_t n)
{
	WiFiKey k = {}; k.pairwise = 1; k.cipher = kCipherCCMP; k.keyLen = 16; k.key[0] = n; k.key[1] = (uint8_t)rand(); k.key[2] = (uint8_t)rand();
	return b->setKey(k);
}
static void joined()
{
	load = false;
	card_anew();
#ifndef OLD_DRIVER
	b->startAnew = false;
#endif
	b->events = 0; b->up = true;
	bzero(b->inUse, sizeof b->inUse);
	int r = card_associate(b->cur->r.bssid);
	T(!r, "association: %d", r);
	b->setLink(kLinkAssociating, 0); b->setLink(kLinkKeying, 0);
	load = true;
	unsigned long was = offered; fill();
	T(offered == was, "data taken before the key");
	r = key(1);
	T(!r && b->linkState == kLinkUp, "first key: %d", r);
}
static bool clean(const char *what)
{
	bool ok = !card_seen.clear && !card_seen.keyless;
	T(!card_seen.early, "%s: %lu new keys before the card had finished with the old one", what, card_seen.early);
	T(ok, "%s: %lu frames of the wrong kind, %lu at the wrong moment, of %lu", what, card_seen.clear, card_seen.keyless, card_seen.data);
	memset(&card_seen, 0, sizeof card_seen);
	return ok;
}
/* the driver is stopped, or the card pulled out, in the middle of the question: that ends within a second, and the order is still there */
static void cut(bool gone)
{
	static int step; static bool pulled;
	if (b->linkState != kLinkDown) b->doDisconnect(3, true);
	joined();
	load = false; while (card_keeps()) IOSleep(1);
	step = 0; pulled = gone; card_asked = card_answers = 0;
	uint64_t t0 = kitNs;
	card_on_mgmt = [] { if (++step == 2) { if (pulled) card_pull(true); b->post(pulled ? EV_FW_ERROR : EV_QUIT); } };
	b->checkAp();
	card_on_mgmt = NULL;
	T(step >= 2 && kitNs - t0 <= 1100000000ull, "%s in the middle of the question: %d asked, %llu ms", gone ? "pulled out" : "stopped", step, (unsigned long long)(kitNs - t0) / 1000000);
	T(b->events & (gone ? EV_FW_ERROR : EV_QUIT), "the order got lost in the question");
	b->events = 0;
}
/* the queue as long as it can get, and frames in the card: the last new key lets go of it in its own time */
static unsigned fillCard()
{
	unsigned kept = 0;
	load = true;
	for (int i = 0; i < 500 && kept <= 40; i++) { card_limit(1024); offer(300); b->service(); IOSleep(1); kept = card_keeps() + card_unreported(); }
	load = false;
	return kept;
}
static void newKey() { wpaSays = ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_PTK | ANX_WPA_EV_DONE; b->eapolLen = 99; b->rekey(); }

int main()
{
	kitQuiet = !getenv("LOUD");
	if (!card_begin()) { puts("test_sending: not run (RTW89_FW not set)"); return 0; }
	IOPCIDevice pci;
	b = new Rtw89Backend(&pci, &cl, rtw89_card_find(DEVICE));
	KIT_CHECK(b->attach(), "attach");
	kitOnSleep = tick; card_on_sleep(tick); host_on_worker_sleep = slowCard; host_clock = [] { return kitNs; };
	memcpy(b->mac, "\x00\xe0\x4c\x12\x34\x56", 6);
	joined();

	settled = false;
	uint64_t longest = 0;
	int n = getenv("KEYS") ? atoi(getenv("KEYS")) : 1000;
	for (int i = 0; i < n && b->linkState == kLinkUp; i++) {
		fill();
		card_slow = i % 4 * 5; card_commands((unsigned)rand() % 256);
		uint64_t t = kitNs; newKey(); t = kitNs - t;
		if (t > longest) longest = t;
		IOSleep(1);
	}
	T(b->linkState == kLinkUp, "the link did not live through the new keys");
	while (card_keeps()) { load = false; IOSleep(1); }
	load = true;
	T(card_seen.eapol == (unsigned long)n, "%lu of %d answers sent", card_seen.eapol, n);
	T(card_seen.data > 100ul * (unsigned)n, "only %lu frames sent", card_seen.data);
	T(longest < 1000000000ull, "%llu ms for a new key", (unsigned long long)longest / 1000000);
	printf("%d new keys: %lu frames looked at, %llu ms at most for one\n", n, card_seen.data, (unsigned long long)longest / 1000000);
	clean("new keys");
	unsigned long was = offered; IOSleep(1); IOSleep(1);
	T(offered > was, "nothing goes on after a new key");

	for (int i = 0; i < 200; i++) { fill(); T(key((uint8_t)i) == kWiFiOK, "setKey"); IOSleep(1); }
	clean("200 new keys by setKey()");

	settled = true;
	{       /* a new group key: sending goes on */
		uint8_t g[16] = { 7 }, rsc[6] = {};
		fill();
		was = offered; T(b->installKey(false, 1, g, 16, rsc) == kWiFiOK, "group key"); for (int i = 0; i < 40 && offered == was; i++) IOSleep(1);   /* (512 frames wait) */
		T(offered > was, "a new group key holds sending");
		clean("a new group key");
	}
	for (int i = 0; i < 200; i++) {
		fill();
		b->doDisconnect(3, i & 1);
		for (int j = 0; j < 5; j++) IOSleep(1);
		T(b->SEND("\2\0\0\0\0\1\2\0\0\0\0\2\x08\0 ", 15) != kWiFiOK, "a frame taken after leaving");
		T(!(b->events & EV_FW_ERROR), "a card that sent all is started anew");
		joined();
	}
	T(card_seen.bye >= 100, "%lu farewells of 100", card_seen.bye);
	clean("leaving 200 times");
	/* the card answers commands but keeps its frames, and sends them later all the same */
	fill(); card_stuck = 1;
	b->doDisconnect(3, false);
	card_stuck = 0; for (int j = 0; j < 100; j++) IOSleep(1);
	clean("leaving a card that keeps its frames");
	T(b->events & EV_FW_ERROR, "a card that keeps its frames is not started anew");
	joined();
	fill(); card_stuck = 1;
	newKey();
	card_stuck = 0; for (int j = 0; j < 100; j++) IOSleep(1);
	clean("a new key for a card that keeps its frames");
	T(b->linkState == kLinkDown, "still up after a key that could not be changed");
	/* reports that get lost, and a slow link */
	struct { const char *what; int lose, dumb; unsigned per, every; bool stays, thrown; uint64_t most; } odd[] = {
		{ "the last report lost", -1, 0, 40, 1, true, false, 700 },
		{ "one report in ten lost", 10, 0, 40, 1, true, false, 700 },
		{ "all reports lost", 1, 0, 40, 1, true, false, 700 },
		{ "one in ten lost, no word from the card", 10, 1, 40, 1, false, false, 1700 },
		{ "a full queue, 3 ms a frame", 0, 0, 1, 3, true, false, 3300 },
		{ "a full queue, 30 ms a frame", 0, 0, 1, 30, true, true, 2700 },
	};
	for (auto &o : odd) {
		joined();
		load = false; while (card_keeps()) IOSleep(1);
		memset(&card_seen, 0, sizeof card_seen);
		card_lose = o.lose; card_dumb = o.dumb; per = o.per; every = o.every;
		uint64_t longest = 0;
		for (int i = 0; i < 10 && b->linkState == kLinkUp; i++) {
			fillCard();
			uint64_t t = nowMs(); newKey(); t = nowMs() - t;
			if (t > longest) longest = t;
		}
		T(o.stays == (b->linkState == kLinkUp), "%s: the link %s", o.what, o.stays ? "went" : "stays up without proof");
		T(longest <= o.most, "%s: %llu ms for a new key", o.what, (unsigned long long)longest);
		T((card_seen.thrown != 0) == o.thrown || !o.stays, "%s: %lu frames thrown away", o.what, card_seen.thrown);
		T(!card_seen.orphans || !o.stays, "%s: %lu frames in the card while its key changed", o.what, card_seen.orphans);
		printf("%s: %llu ms at most for a new key, %lu lost, %lu taken back, %lu thrown away\n", o.what, (unsigned long long)longest, card_seen.lost, card_seen.back, card_seen.thrown);
		clean(o.what);
		if (!o.stays) { per = 40; every = 1; continue; }
		unsigned kept = fillCard();
		T(kept > 40, "%s: only %u frames in the card on leaving", o.what, kept);
		uint64_t t = cardMs(); b->doDisconnect(3, false); t = cardMs() - t;
		T(!(b->events & EV_FW_ERROR), "%s: leaving starts the card anew", o.what);
		printf("    leaving %llu ms\n", (unsigned long long)t);
		clean(o.what); per = 40; every = 1;
	}
	{       /* no report at all for a while, no new key: macOS sends until the rings are full, and then goes on */
		joined();
		card_lose = 1; load = true;
		for (int i = 0; i < 300; i++) IOSleep(1);
		unsigned long full = card_seen.data;
		for (int i = 0; i < 300; i++) IOSleep(1);
		T(card_seen.data == full, "the rings never got full");
		card_lose = 0;
		int s = 0;
		for (; s < 8 && card_seen.data == full; s++) { for (int i = 0; i < 1000; i++) IOSleep(1); card_second(); IOSleep(1); IOSleep(1); }
		T(card_seen.data > full && s <= 4, "nothing goes any more after reports were lost, %d s", s);
		T(b->linkState == kLinkUp && !(b->events & EV_FW_ERROR), "lost reports end the link");
		printf("rings full of lost reports: sending goes on after %d s\n", s);
		clean("rings full of lost reports");
		/* a card that keeps its frames: thrown away after ten seconds */
		fill(); card_stuck = 1;
		for (s = 0; s < 20 && !card_given_up(); s++) { for (int i = 0; i < 1000; i++) IOSleep(1); card_second(); }
		T(s >= 10 && s <= 15, "a card that sends nothing: %d s", s);
	}
	{       /* more at once than the card may have, and then macOS has nothing more: no later frame pushes them along */
		joined();
		load = false; while (card_keeps()) IOSleep(1);
		unsigned long all = 0; unsigned ms = 0;
		for (int i = 0; i < 10; i++) {
			memset(&card_seen, 0, sizeof card_seen);
			card_limit(32); was = offered;
			load = true; offer(300); load = false; b->service();
			all = offered - was;
			for (ms = 0; ms < 200 && card_seen.data < all; ms++) IOSleep(1);
			if (card_seen.data != all) break;
		}
		T(all > 100 && card_seen.data == all, "of %lu frames handed over at once %lu are sent after %u ms", all, card_seen.data, ms);
		clean("many at once");
	}
	{       /* a slow link, sending all the time: the answer to message 1 finds few frames before it */
		joined(); clean("before the slow link"); card_limit(64);        /* (as after a start) */
		per = 1; every = 30; load = true;
		uint64_t worst = 0, begin = nowMs(); unsigned behind = 0;
		for (int i = 0; i < 20; i++) {
			for (int j = 0; j < 3000; j++) IOSleep(1);
			if (card_keeps() > behind) behind = card_keeps();
			uint64_t t = nowMs(); newKey(); t = nowMs() - t;
			if (t > worst) worst = t;
		}
		/* 32 of data, and what doesn't ask for the limit: it has 8 places (tx_meter.h) */
		T(b->linkState == kLinkUp && behind <= 40 && worst < 1300 && !card_seen.thrown, "a slow link: %u frames before the answer, %llu ms for a new key, %lu thrown away",
		    behind, (unsigned long long)worst, card_seen.thrown);
		T(card_seen.data * 30 > (nowMs() - begin) * 9 / 10, "a slow link: only %lu sent in %llu ms", card_seen.data, (unsigned long long)(nowMs() - begin));
		printf("a slow link, sending all the time: %u frames before the answer, %llu ms for a new key\n", behind, (unsigned long long)worst);
		per = 40; every = 1;
		for (int j = 0; j < 2000; j++) IOSleep(1);
		T(card_limit(0) >= 60, "fast again, but only %u frames at once", card_limit(0));
		clean("a slow link");
	}
	{       /* more than the card may have at once, and then macOS sends nothing any more: the rest goes out all the same */
		joined();
		load = false; while (card_keeps()) IOSleep(1);
		memset(&card_seen, 0, sizeof card_seen);
		card_limit(16);
		unsigned long before = offered;
		load = true; offer(300); load = false; b->service();
		before = offered - before;
		uint64_t since = nowMs();
		for (int i = 0; i < 5000 && card_seen.data < before; i++) IOSleep(1);
		printf("%lu frames at once, then none: sent in %llu ms\n", card_seen.data, (unsigned long long)(nowMs() - since));
		T(before > 100 && card_seen.data == before, "of %lu frames sent at once only %lu went out", before, card_seen.data);
		clean("many frames at once, then none");
	}
	{       /* a scan without an end: nobody knows on which channel the card is now, so the access point is asked. Not when a scan ends well */
		joined();
		load = false; while (card_keeps()) IOSleep(1);
		WiFiScanRequest q = {};
		b->events = 0;
		/* (40 s without anything to do; and time passes while the end of the scan waits for its last frame) */
		auto was = kitOnSleep; auto clock = host_clock; kitOnSleep = NULL;
		static uint64_t t0; static auto real = [] { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; };
		t0 = real(); host_clock = []() -> uint64_t { return kitNs + (real() - t0); };
		int r = b->doScan(q);
		kitNs = host_clock(); kitOnSleep = was; host_clock = clock;
		T(r == kWiFiErrTimeout, "a scan without an end: %d", r);
		T(b->linkState == kLinkUp && (b->events & EV_BEACON_MISS), "a scan without an end, and nobody asks the access point");
		card_answer = [](const uint8_t *f, unsigned n) { b->handleMgmt(f, n, -50, 36); };
		card_asked = 0; card_answers = 3;               /* two answers lost: a good link stays */
		b->checkAp();
		T(b->linkState == kLinkUp && card_asked == 3, "left an access point that answered question 3 (%u asked)", card_asked);
		card_asked = card_answers = 0;
		b->checkAp();
		T(b->linkState == kLinkDown && card_asked == 3, "still up without an answer (%u asked)", card_asked);
		memset(&card_seen, 0, sizeof card_seen);        /* (the empty frame that ends a scan goes out in the clear, as it may) */
		/* a good link without a single frame for 5 minutes: asked every 30 s, two of three answers lost each time, and never left */
		joined();
		load = false; while (card_keeps()) IOSleep(1);
		for (int i = 1; i <= 10; i++) {
			card_asked = 0; card_answers = 3;
			b->checkAp();
			T(b->linkState == kLinkUp && card_asked == 3, "left a silent but good link at question %d", i);
		}
		cut(false);                                     /* macOS stops the driver in the middle of the question */
	}
	joined();
	fill();                                                 /* up, but no key was ever set */
	b->doDisconnect(3, false); IOSleep(1);
	b->keysSet = false; b->setLink(kLinkUp, 0);
	was = offered; offer(5);
	T(offered == was, "frames taken before the key");
	b->setLink(kLinkDown, 0);
	joined();
	cut(true);
	fill(); b->probed = false; b->fatal();                  /* the firmware is gone, macOS goes on sending */
	T(b->SEND("\2\0\0\0\0\1\2\0\0\0\0\2\x08\0 ", 15) != kWiFiOK, "a frame taken after the crash");
	printf(bad ? "%d FAILED\n" : "test_sending: ok\n", bad);
	fflush(stdout); _exit(bad != 0);
}
