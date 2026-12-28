/*
 * WPA3 and protected management frames in the Realtek driver (host test): Rtw89Backend.cpp on kit.h, rtw89_sta.c and Realtek's own code
 * below it, the made-up card (sending_card.c) and a whole access point (../host/wpa3_ap.h). The cases: ../host/wpa3_cases.h.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../host/kit.h"
#if defined CARD_ATH9K || defined CARD_ATH10K	/* (the second one opens them, but its rig does that with the frame as it is on the air) */
#define WPA3_CARD_OPENS false
#endif
#include "../host/wpa3_ap.h"
/* CARD: the same backend compiled again for other cards, on a rig of its own */
#ifdef CARD_RTW88		/* Realtek's Wi-Fi 5 cards, ../rtw88/wpa3_card.c */
#include "../../src/rtw88/Rtw88Backend.cpp"
#define BACKEND Rtw88Backend
#define CARD Rtw88Card
#elif defined CARD_ATH9K	/* Atheros's AR9300 family, ../ath9k/wpa3_card.c */
#include "../../src/ath9k/Ath9kBackend.cpp"
#define BACKEND Ath9kBackend
#define CARD Ath9kCard
#elif defined CARD_ATH10K	/* Qualcomm's QCA6174 family, ../ath10k/wpa3_card.c */
#include "../../src/ath10k/Ath10kBackend.cpp"
#define BACKEND Ath10kBackend
#define CARD Ath10kCard
#else
#include "../../src/rtw89/Rtw89Backend.cpp"
#define BACKEND Rtw89Backend
#endif
#include "../host/wpa3_cases.h"
#ifdef CARD_8852A
enum { DEVICE = 0x8852 };
#else
enum { DEVICE = 0xc852 };
#endif
#include <unistd.h>

extern "C" {
extern int card_slow; extern unsigned card_asked, card_answers;
extern void (*card_sent)(const uint8_t *f, unsigned len, bool enc);
extern uint64_t (*host_clock)(void); extern void (*host_on_worker_sleep)(void); void host_settle(void);
int card_begin(void); void card_anew(void); void card_time(unsigned n); void card_on_sleep(void (*)(void)); void card_hears(const uint8_t *f, unsigned len, bool dec);
unsigned card_ies(const uint8_t **); void card_events(const struct rtw_sta_events *e, void *ctx);
extern int host_mem_fail; extern __thread bool host_mem_spare;
#ifdef CARD
unsigned long long rtw_os_now_ns(void); unsigned card_channel(void); unsigned card_device(void); unsigned card_faults(void); void card_pull(bool out); extern bool card_failed;
#endif
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
}
void rtw_xnu_reserve() {} void rtw_xnu_detach() {} void rtw_xnu_kick() {} void rtw_xnu_run(bool) {}
bool rtw_xnu_attach(IOPCIDevice *, void (*)(void *), void *) { return true; }
void rtw_xnu_counts(struct rtw_xnu_counts *c) { memset(c, 0, sizeof *c); }

static std::vector<Ap::Heard> onAir;    /* what the card has sent; the access point hears it once the card's lock is free */
static void tick()
{
	static bool busy;
	if (busy) return;
	busy = true;
	if (!B0->pushLock->held) B0->service();
	host_settle();
	host_mem_spare = true; card_time(40); host_mem_spare = false;
	while (!onAir.empty()) { auto h = onAir.front(); onAir.erase(onAir.begin()); AP.heard(h.f, h.dec); }
	AP.tick();
	host_settle();
	busy = false;
}
static void rigNetwork()
{
	Bss &s = B0->bss[0];
	memset(&s, 0, sizeof s);
	s.valid = true;
	memcpy(s.r.bssid, AP.mac, 6);
	memcpy(s.r.ssid, "net", 3); s.r.ssidLen = 3;
#ifdef CARD
	s.r.channel = (uint8_t)card_channel(); s.r.band = s.r.channel > 14 ? kWiFiBand5GHz : kWiFiBand2GHz;
#else
	s.r.channel = 36; s.r.band = kWiFiBand5GHz;
#endif
	 s.r.rssi = -50; s.r.security = kWiFiSecWPA2PSK; s.r.beaconInterval = 100; s.r.capability = 0x11;
	Bytes r = AP.rsn() + AP.xe + AP.ies;
	memcpy(s.ies, r.data(), r.size()); s.r.iesLen = (uint16_t)r.size();
	s.seenAt = nowMs();
	AP.clear(0x80, Bytes(8, 0) + B({ 100, 0, 0x11, 0 }) + r, kAll);
}
static void rigBeacon() { AP.clear(0x80, Bytes(8, 0) + B({ 100, 0, 0x11, 0 }) + AP.rsn() + AP.xe + AP.ies, kAll); }
static int rigRefuse(int k) { return __atomic_exchange_n(&host_mem_fail, k, __ATOMIC_RELAXED); }
static uint64_t rigDropped() { struct rtw_sta_state st; rtw_sta_get(&st); return st.rx_dropped; }
static void rigNew()
{
	if (!B0) {
		static IOPCIDevice pci;
#ifdef CARD
		for (const Card &c : cards) if (c.id == card_device()) B0 = new CARD(&pci, &CL, c);
		KIT_CHECK(B0, "a card of the table");
#else
		B0 = new Rtw89Backend(&pci, &CL, rtw89_card_find(DEVICE));
#endif
		KIT_CHECK(B0->attach(), "attach");
#ifdef CARD_ATH10K
		KIT_CHECK(!B0->w3.saeCan && !B0->w3.pmfCan, "nothing is promised before the firmware is known");
		B0->up = true;				/* the rig has started it: only what powerOn() does behind that */
		KIT_CHECK(!B0->powerOn(), "powerOn");
		if (getenv("NO_WPA3")) KIT_CHECK(!B0->w3.saeCan && !B0->w3.pmfCan, "this firmware can't");
		else
#endif
		KIT_CHECK(B0->w3.saeCan && B0->w3.pmfCan, "WPA3 is on with this card");	/* (the cases switch it themselves) */
		card_events(&staEvents, B0);
#ifdef CARD
		kitNs = rtw_os_now_ns();		/* this card has started already: what it has planned comes due */
#endif
		kitOnSleep = tick; card_on_sleep(tick); host_clock = [] { return kitNs; };
		card_sent = [](const uint8_t *f, unsigned n, bool enc) {
			T((f[0] & 0x0c) != 8 || !(f[1] & 0x40) || enc, "a data frame marked as protected goes out in clear");
			onAir.push_back({ Bytes((const char *)f, n), enc });
		};
#ifdef CARD_ATH10K
		memcpy(B0->mac, "\x00\x03\x7f\x12\x34\x56", 6);
#elif defined CARD_ATH9K
		memcpy(B0->mac, "\x00\x03\x7f\x11\x22\x33", 6);
#else
		memcpy(B0->mac, "\x00\xe0\x4c\x12\x34\x56", 6);
#endif
		memcpy(AP.us, B0->mac, 6); memcpy(AP.mac, "\2\0\0\0\0\1", 6);
		const uint8_t *p; unsigned n = card_ies(&p); AP.ies = Bytes((const char *)p, n);
		AP.now = nowMs;
		AP.to = [](const Bytes &f, bool dec) {
			host_mem_spare = true; card_hears((const uint8_t *)f.data(), (unsigned)f.size(), dec); host_mem_spare = false;
		};
	}
	leave();
	for (int i = 0; i < 5; i++) IOSleep(1);
	card_anew(); onAir.clear();
	B0->startAnew = false; B0->up = true; B0->events = 0;
}

#ifdef CARD
/* the card hands up frames whose check value is wrong and marks them (RCR has "accept ICV errors" set). One of them, with a high packet
 * number, must neither be taken nor shut out what comes after it */
static uint64_t replayed() { struct rtw_sta_state st; rtw_sta_get(&st); return st.rx_replayed; }
static void unverified(const char *name, int akm, Net net)
{
	static const uint8_t wrong[16] = { 1 };
	begin(name, false, net, 0, akm);
	T(go() == kWiFiOK && joined(), "no join: %s", kitLastLog);
	const uint64_t was = rigDropped(), old = replayed();
	Bytes d = AP.frame(0x08, B({ 0x50, 0xc3, 0, 0x20, 0, 0, 0, 0 }) + B({ 0xaa, 0xaa, 3, 0, 0, 0, 8, 0 }) + Bytes(60, 5) + Bytes(8, 9), nullptr, 0x42);
	card_failed = true; AP.to(d, true); card_failed = false;
	run(50);
	T(rigDropped() == was + 1, "a data frame that is not verified was taken");
	lives("after a data frame that is not verified");
	T(replayed() == old, "%llu good frames refused after it", (unsigned long long)(replayed() - old));
	if (net) {
		card_failed = true; AP.to(AP.sealed(0xc0, kBye7, AP.pn + 50, AP.cardOpens, wrong), AP.cardOpens); card_failed = false;
		run(200); lives("after a farewell that is not verified");
		AP.ours(0xc0, kBye7); run(200); T(!joined(), "a real farewell after it");
	}
	leave(); run(20);
}

#ifdef CARD_ATH10K
/* a card whose firmware can't protect management frames: WPA2 as ever, also in a mixed network, and nothing else is tried */
static void unable()
{
	auto begin = [](const char *name, bool h, Net net = kRequired, int how = 0, int akm = 8, bool both = false) {
		::begin(name, h, net, how, akm, both);
		static_cast<CARD *>(B0)->firmwareKnown();		/* (begin() switches it on for every card) */
	};
	WiFiCapabilities q; WiFiLinkInfo li;
	begin("without WPA3", false); B0->getCapabilities(&q);
	T(!(q.securities & kWiFiSecWPA3SAE) && !(q.flags & kCapProtectedMgmt) && q.securities & kWiFiSecWPA2PSK, "%x %x", q.securities, q.flags);
	T(go() == kWiFiErrUnsupported && !AP.count(0xb0), "a WPA3 network is not refused");
	begin("without WPA3: protection required", false, kRequired, 0, 2); T(go() == kWiFiErrUnsupported && !AP.count(0xb0), "not refused");
	for (Net n : { kPlain, kOptional }) for (bool both : { false, true }) {
		begin(both ? "without WPA3: a mixed network" : "without WPA3: a WPA2 network", false, n, 0, both ? 8 : 2, both);
		const int r = go("correct horse", kWiFiSecWPA2PSK); B0->getLinkInfo(&li);
		T(r == kWiFiOK && joined() && !AP.sae && AP.count(0xb0) == 1 && AP.count(0x00) == 1, "%d, %s", r, kitLastLog);
		T(li.security == kWiFiSecWPA2PSK, "security %x", li.security);
		clean(); lives("joined"); AP.clear(0xc0, kBye7); run(200); T(!joined(), "a farewell in clear");
	}
	unverified("WPA2, an unverified frame", 2, kPlain);
	what = "the card"; T(!card_faults(), "%u complaints", card_faults());
}
#endif

/* the card is pulled out (every register reads ones): in the middle of the exchange, or of a link. It ends in time and leaves no key */
static void pulled(bool linked)
{
	begin(linked ? "pulled out of a link" : "pulled out in the middle of the exchange", false, kRequired, linked ? 0 : (int)kNoConfirm);
	if (!linked) rigIn(300, [] { card_pull(true); });
	int r = go();
	T(linked ? r == kWiFiOK : r < 0, "%d", r);
	if (linked) {
		card_pull(true);
		for (int i = 0; i < 300 && !(B0->events & EV_FW_ERROR); i++) { run(100); rtw_sta_poll(); }
		T(B0->events & EV_FW_ERROR, "nobody notices");
	}
	const uint64_t t = nowMs();
	leave();
	T(!joined() && nowMs() - t < 2000 && took() < 40000, "%llu ms, leaving %llu", took(), (unsigned long long)(nowMs() - t));
	clean();
	card_pull(false); B0->events = 0;
}
#endif

int main()
{
	kitQuiet = !getenv("LOUD");
	if (!card_begin()) { puts("test_wpa3: not run (RTW89_FW not set)"); return 0; }
#ifdef CARD_ATH10K
	if (getenv("NO_WPA3")) { unable(); printf(bad ? "test_wpa3: %d FAILED\n" : "test_wpa3: ok, WPA2 only\n", bad); fflush(stdout); _exit(bad != 0); }
#endif
#ifdef CARD
	if (getenv("PULL_LINK") && *getenv("PULL_LINK")) { pulled(true); printf("test_wpa3: %s\n", bad ? "FAILED" : "ok"); return !!bad; }
#endif
	allWpa3();
#ifdef CARD
	unverified("WPA3, an unverified frame", 8, kRequired); unverified("WPA2, an unverified frame", 2, kPlain);
	what = "the card"; T(!card_faults(), "%u complaints", card_faults());
	pulled(false);		/* (a card that was out needs a new start: the last one; PULL_LINK=1 does the other) */
#endif
	printf(bad ? "test_wpa3: %d FAILED\n" : "test_wpa3: ok\n", bad);
	fflush(stdout); _exit(bad != 0);
}
