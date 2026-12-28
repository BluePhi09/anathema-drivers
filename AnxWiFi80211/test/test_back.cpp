/* host test, built by test_back.sh: hours of a made-up flat in a second. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <deque>
#include <functional>
#include <map>
#include <vector>
#include "apple80211_types.h"
#include "wifi_backend.h"
#include "join_key.h"
#include "anx_scan_plan.h"
#include "anx_station_mac.h"
#include "anx_back_to_strong.h"
#include "anx_station_mac.h"
#include "fatal.inc"
using namespace anxwifi;

static int bad;
static const char *scene = "";
#define CHECK(c) do { if (!(c)) { printf("back: %s: line %d: %s\n", scene, __LINE__, #c); bad++; } } while (0)
#define ALOG(...) do { if (getenv("SAY")) { printf("%llu ", (unsigned long long)now); printf(__VA_ARGS__); puts(""); } } while (0)
/* a wait that says what never came, instead of standing still */
#define UNTIL(c) do { uint64_t w = now + 1200000; while (!(c) && now < w) run(1); CHECK(c); if (!(c)) return 1; } while (0)
typedef int IOReturn;
enum { kIOReturnSuccess = 0 };

static uint64_t now;
static uint64_t uptimeMs() { return now; }
static std::multimap<uint64_t, std::function<void()>> todo;
static void after(uint64_t ms, std::function<void()> f) { todo.emplace(now + ms, f); }
static void run(uint64_t ms)
{
	uint64_t end = now + ms;
	while (!todo.empty() && todo.begin()->first <= end) {
		auto f = todo.begin()->second;
		if (todo.begin()->first > now) now = todo.begin()->first;
		todo.erase(todo.begin());
		f();
	}
	if (end > now) now = end;
}
static void IOSleep(unsigned ms) { run(ms); }

struct Ap { uint8_t id, ch; int rssi; bool on; const char *ssid; uint32_t sec; bool refuses; };
static std::vector<Ap> air;
struct AnxWiFiController;
static AnxWiFiController *ctl;

/* one request at a time, as every backend of ours */
struct Card {
	enum { kNone, kScan, kJoin, kLeave } req = kNone;
	bool scanning = false, aborted = false, loseDone = false, mute = false, slowStart = false, on = true;
	int scans = 0, allScans = 0, leaves = 0, reason = 0; uint8_t in = 0, want = 0; unsigned gen = 0;
	uint32_t state = kLinkDown; WiFiScanRequest q; int jitter = 0;
	uint8_t mac[6] = { 2, 0, 0, 0, 0, 1 }, joinedAs = 0;   /* as every backend: taken only without a scan and a link; zeros: its own */
	int setMacAddress(const uint8_t *m) { static const uint8_t zero[6] = {}; if (req != kNone || scanning || in) return kWiFiErrBusy; if (memcmp(m, zero, 6)) memcpy(mac, m, 6); else mac[5] = 1; return 0; }
	bool isPoweredOn() { return on; }
	int startScan(const WiFiScanRequest &r);
	void abortScan() { aborted = true; }
	int join(const WiFiJoinParams &p);
	int disconnect(uint16_t r);
	int setMacAddress(const uint8_t *) { return in ? kWiFiErrBusy : 0; }
	void work();
	void scanEnds();
	void step(int left) { after(10, [this, left] { if (aborted || left <= 1) scanEnds(); else step(left - 1); }); }
	Ap *ap(uint8_t id) { for (auto &a : air) if (a.id == id) return &a; return nullptr; }
	int getLinkInfo(WiFiLinkInfo *i) { memset(i, 0, sizeof *i); if (Ap *a = ap(in)) { i->rssi = (int8_t)(a->rssi + jitter); i->channel = a->ch; i->bssid[5] = in; i->security = link; } return 0; }
	uint32_t link = 0;                      /* what the driver joined with, 0: it does not say */
	int getStats(WiFiStats *s) { memset(s, 0, sizeof *s); return 0; }
	void vanish() { if (in) { in = 0; loss(4); } }
	void loss(int r);
};
struct IOTimerEventSource { uint64_t at = 0; std::function<void()> f; unsigned gen = 0;
	void setTimeoutMS(unsigned ms) { unsigned g = ++gen; after(ms, [this, g] { if (g == gen) f(); }); }
	void cancelTimeout() { gen++; } };
struct Interface { void post(int ev, void *d, size_t l); };
struct AnxWiFiController {
	WiFiCapabilities caps = [] { WiFiCapabilities c{}; c.securities = ~0u; return c; }();
	Card card, *be = &card; Interface i, *iface = &i; IOTimerEventSource jt, lt, *joinTimer = &jt, *lqmTimer = &lt;
	bool radioOn = true, scanActive = false, scanWaits = false, looking = false, moving = false, testJoined = false;
	bool joinSecured = false, joinSAE = false, sent211 = false, leaving = false;
	uint32_t backendLink = kLinkDown; bool oldLink = false; AnxStationMac stationMac; void joinBegins(); int giveStationMac();
	uint64_t lookingMs = 0, movingMs = 0; uint32_t lqmCount = 0; WiFiStats lqmPrev{}; void *testCall = nullptr;
	static void testLinkUpCall(void *, void *) {}
	uint8_t joinBssid[6] = {}, joinName[32] = {}, joinNameLen = 0, curChannel = 0, lastChannel = 6;
	enum JoinPhase { kIdle, kJoining, kAssociated, kConnected } phase = kIdle;
	AnxScanPlan scanPlan{}; WiFiScanRequest scanReq{}; AnxBackToStrong back;
	void stopScan(); void onScanDone(int); void backLook(); void backMove(); void postJoinFailure(uint16_t, int); void onLink(uint32_t, int);
	void lqmStart(); void lqmTick(IOTimerEventSource *);
	AnxStationMac stationMac; bool mockBackend = false; IOReturn setStationMac(const uint8_t *); int giveStationMac();
	IOReturn reqScan(const uint8_t *); IOReturn reqScanAbort(); IOReturn reqAssociate(const uint8_t *); IOReturn reqLeave(const uint8_t *, bool);
	void result(const Ap &a);
	AnxWiFiController() { ctl = this; stationMac.begin(card.mac); lt.f = [this] { lqmTick(&lt); }; jt.f = [this] { if (phase == kJoining || phase == kAssociated) { leaving = true; be->disconnect(15); postJoinFailure(1, 4); phase = kIdle; } }; }
	/* as drainGated */
	void fatal(int e) { FATAL; stopScan(); }
};
#define thread_call_allocate(a, b) ((void *)nullptr)
#define thread_call_enter(a) ((void)0)
#define thread_call_t void *
#define anxwifi_mock_set_mac(b, m) ((void)0)

/* macOS: after a loss it scans and joins the strongest that has not just refused it */
struct Mac {
	std::vector<Ap> found; std::map<uint8_t, uint64_t> no; uint8_t in = 0; int lost = 0, joins = 0, scansDone = 0, aborted = 0, reason = -1, deauths = 0;
	bool autoJoin = true, joining = false, menu = false; uint8_t only = 0; uint64_t lostMs = 0, gap = 0; std::vector<uint64_t> lostAt;
	uint8_t last = 0; bool narrow = false;       /* after a loss it listens on the channel it was on first, and takes what is there (seen in macOS 27.3) */
	int scan(uint8_t ch = 0) { static uint8_t d[kSR_Size]; memset(d, 0, sizeof d); found.clear(); if (ch) { *(uint32_t *)(d + kSR_ChanCount) = 1; ((apple80211_channel *)(d + kSR_Channels))->channel = ch; } return ctl->reqScan(d); }
	void look() { if (in || joining || !autoJoin || !ctl->radioOn) return; uint8_t ch = narrow ? last : 0; if (scan(ch)) after(500, [this] { look(); }); else narrow = false; }
	void join(Ap a)
	{
		static uint8_t d[kAC_Size]; memset(d, 0, sizeof d);
		*(uint32_t *)(d + kAC_AuthUpper) = a.sec & kWiFiSecWPA3SAE ? (uint32_t)kAuthUpperWPA3SAE : a.sec ? (uint32_t)kAuthUpperWPA2PSK : (uint32_t)kAuthUpperNone;
		*(uint32_t *)(d + kAC_SSIDLen) = (uint32_t)strlen(a.ssid); memcpy(d + kAC_SSID, a.ssid, strlen(a.ssid));
		apple80211_key *k = (apple80211_key *)(d + kAC_Key); k->cipher = 6; k->key_len = 32; k->key[0] = 1; if (a.sec & kWiFiSecWPA3SAE) { k->cipher = 10; k->key_len = 8; memcpy(k->key, "password", 8); }
		*(uint32_t *)(d + kAC_CandCount) = 1; d[kAC_Cands + 4 + 5] = a.id; d[kAC_Cands + 0x10] = a.ch;
		joining = true; joins++;
		if (ctl->reqAssociate(d)) { joining = false; refused++; after(1000, [this] { look(); }); }
	}
	int refused = 0;
	void done(uint32_t st)
	{
		if (st) aborted++; else scansDone++;
		if (in || joining || !autoJoin) return;
		Ap *b = nullptr;
		for (auto &a : found) if (!strcmp(a.ssid, "home") && no[a.id] <= now && (!b || a.rssi > b->rssi)) b = &a;
		if (b) join(*b); else after(1000, [this] { look(); });
	}
	void event(int ev, void *d)
	{
		if (ev == kEvScanDone) done(*(uint32_t *)d);
		else if (ev == kEvDeauthReceived) { deauths++; reason = ((anx_ev_deauth *)d)->ieee_reason; }
		else if (ev == kEvConnectComplete) {
			joining = false;
			if (((anx_ev_connect_complete *)d)->status) { no[ctl->joinBssid[5]] = now + 30000; after(500, [this] { look(); }); }
			else { in = ctl->joinBssid[5]; last = ctl->curChannel; if (lostMs) gap = now - lostMs; }
		} else if (ev == kEvLinkStatus && !((anx_ev_link_status *)d)->link_up && in) { in = 0; lost++; lostMs = now; narrow = true; lostAt.push_back(now); after(700, [this] { look(); }); }
	}
};
static Mac *mac;
void Interface::post(int ev, void *d, size_t) { mac->event(ev, d); }
void AnxWiFiController::result(const Ap &a)
{
	WiFiScanResult r; memset(&r, 0, sizeof r);
	r.bssid[5] = a.id; r.channel = a.ch; r.rssi = (int8_t)a.rssi; r.security = a.sec; r.ssidLen = (uint8_t)strlen(a.ssid); memcpy(r.ssid, a.ssid, r.ssidLen);
	back.heard(r, now);
	if (scanActive) mac->found.push_back(a);
}
int Card::startScan(const WiFiScanRequest &r)
{
	if (req != kNone || scanning) return kWiFiErrBusy;
	q = r; req = kScan; scans++; allScans += !r.nChannels; aborted = false;
	unsigned g = ++gen; after(slowStart ? 60 : 1, [this, g] { if (g == gen) work(); });
	return 0;
}
int Card::join(const WiFiJoinParams &p)
{
	if (req != kNone) return kWiFiErrBusy;
	want = p.bssid[5]; req = kJoin; unsigned g = ++gen; after(scanning ? 100 : 1, [this, g] { if (g == gen) work(); });
	return 0;
}
int Card::disconnect(uint16_t r)
{
	leaves++; reason = r; req = kLeave; unsigned g = ++gen; after(5, [this, g] { if (g == gen) work(); });
	return 0;
}
void Card::loss(int r) { state = kLinkDown; ctl->onLink(kLinkDown, r); }
void Card::scanEnds()
{
	for (auto a : air)
		for (int c = 0; a.on && c < (q.nChannels ? q.nChannels : 1); c++)
			if (!q.nChannels || q.channels[c] == a.ch) ctl->result(a);
	scanning = false;
	if (loseDone) { loseDone = false; return; }
	ctl->onScanDone(0);
}
void Card::work()
{
	if (scanning) { unsigned g = gen; after(20, [this, g] { if (g == gen) work(); }); return; }
	auto r = req; req = kNone;
	if (r == kScan) {
		scanning = true;
		step((q.nChannels ? q.nChannels * 110 : 4000) / 10);
	} else if (r == kLeave) {
		if (mute) return;
		in = 0; loss(reason);
	} else if (r == kJoin) {
		Ap *a = ap(want);
		if (!a || !a->on || a->refuses) { after(500, [this] { loss(1); }); return; }
		in = want; joinedAs = mac[5]; after(200, [this] { ctl->onLink(kLinkKeying, 0); if (ctl->phase) ctl->onLink(kLinkUp, 0); });
	}
}
#include "back.inc"

enum { A = 3, B = 4, C = 5 };
struct Flat {
	AnxWiFiController c; Mac m;
	Flat(const char *what, int a, int b, uint32_t sec = kWiFiSecWPA2PSK) { scene = what; todo.clear(); now = 1000; mac = &m; air = { { B, 1, b, true, "home", sec, false }, { A, 11, a, true, "home", sec, false } }; }
	Ap &ap(int id) { return *c.card.ap((uint8_t)id); }
	/* on the far one, because the near one was off for a moment */
	void onB() { bool was = ap(A).on; ap(A).on = false; m.look(); run(6000); CHECK(m.in == B); ap(A).on = was; m.lostMs = 0; }
	void off(int id) { ap(id).on = false; if (c.card.in == id) after(3000, [this, id] { if (c.card.in == id && !ap(id).on) c.card.vanish(); }); }
};

int main()
{
	const uint64_t min = 60000, hour = 60 * min;
	{ Flat f("-80 and -40", -40, -80); f.onB(); run(20000); CHECK(f.m.in == A); CHECK(f.m.lost == 1); CHECK(f.m.reason == 4); CHECK(f.m.gap < 6000);
	  run(8 * hour); CHECK(f.m.in == A); CHECK(f.m.lost == 1); CHECK(f.m.refused == 0); CHECK(f.c.card.scans < 8); }
	{ Flat f("switched off", -40, -80); f.c.back.off = true; f.onB(); int n = f.c.card.scans; run(hour); CHECK(f.m.in == B); CHECK(f.c.card.scans == n); }
	{ Flat f("-73: good enough", -40, -73); f.onB(); int n = f.c.card.scans; run(2 * hour); CHECK(f.m.in == B); CHECK(f.c.card.scans == n); }
	for (uint32_t t = 0; t <= 45000; t += 2500) {
		Flat f("came nearer to our own a moment ago", -40, -80); f.ap(A).on = false; f.onB(); run(t); f.ap(B).rssi = -73; f.ap(A).on = true; run(10 * min); CHECK(f.m.in == B); CHECK(f.m.lost == 0); }
	{ Flat f("8 dB better only", -70, -78); f.onB(); int n = f.c.card.scans, all = f.c.card.allScans; run(hour); CHECK(f.m.in == B); CHECK(f.m.lost == 0);
	  CHECK(f.c.card.scans - n > 60 && f.c.card.scans - n < 130); CHECK(f.c.card.allScans - all >= 10 && f.c.card.allScans - all < 20); }
	{ Flat f("one weak reading", -40, -65); f.onB(); int n = f.c.card.scans; f.c.card.jitter = -20; run(5000); f.c.card.jitter = 0; run(25000); CHECK(f.m.in == B); CHECK(f.c.card.scans <= n + 1); n = f.c.card.scans;
	  for (int i = 0; i < 20; i++) { f.c.card.jitter = -20; run(5000); f.c.card.jitter = 0; run(25000); } CHECK(f.m.in == B); CHECK(f.c.card.scans == n); }
	{ scene = "the rule by itself"; AnxBackToStrong b; const uint8_t us[6] = { B }; b.joined((const uint8_t *)"home", 4, false, us, 1000);
	  CHECK(b.tick(-90, 6000)); CHECK(!b.tick(-60, 11000)); CHECK(!b.tick(-60, 16000)); CHECK(!b.tick(-76, 21000));   /* a first reading that is off */
	  b.joined((const uint8_t *)"home", 4, false, us, 30000); CHECK(b.tick(-80, 35000));
	  WiFiScanResult r; memset(&r, 0, sizeof r); r.bssid[0] = A; r.channel = 11; r.rssi = -40; r.security = kWiFiSecWPA2PSK; r.ssidLen = 4; memcpy(r.ssid, "home", 4);
	  auto scan = [&](uint64_t t) { b.begin(); b.heard(r, t); return b.ended(false, t); };
	  CHECK(!scan(35000)); CHECK(!scan(35200)); CHECK(!scan(35400)); CHECK(scan(39500)); }                          /* scans on top of each other are one look */
	{ Flat f("other protection, other name", -40, -80); f.ap(A).sec = kWiFiSecOpen; f.onB(); run(10 * min); CHECK(f.m.lost == 0); f.ap(A).sec = kWiFiSecWPA2PSK; f.ap(A).ssid = "hers"; run(10 * min); CHECK(f.m.lost == 0); }
	{ Flat f("WPA3 alone", -40, -80, kWiFiSecWPA3SAE); f.onB(); run(6 * min); CHECK(f.m.in == A); }
	{ Flat f("WPA3 and WPA2, by WPA2", -40, -80, kWiFiSecWPA3SAE | kWiFiSecWPA2PSK); f.c.card.link = kWiFiSecWPA2PSK; f.ap(A).sec = kWiFiSecWPA2PSK; f.onB(); run(6 * min); CHECK(f.m.in == A); }
	{ Flat f("WPA3, a neighbour with WPA2", -40, -80, kWiFiSecWPA3SAE); f.ap(A).sec = kWiFiSecWPA2PSK; f.onB(); run(10 * min); CHECK(f.m.lost == 0); }
	{ Flat f("open network", -40, -80, kWiFiSecOpen); f.onB(); f.ap(A).sec = kWiFiSecWEP; run(5 * min); CHECK(f.m.lost == 0); f.ap(A).sec = kWiFiSecOpen; run(6 * min); CHECK(f.m.in == A); }
	{ Flat f("heard once only", -40, -80); f.onB(); f.ap(A).on = false;
	  for (int i = 0; i < 60; i++) { UNTIL(f.c.looking); f.ap(A).on = i % 2; UNTIL(!f.c.looking); f.ap(A).on = false; } CHECK(f.m.lost == 0); }
	{ Flat f("on and off every 30 s", -40, -80); f.onB(); size_t losses = 0; std::vector<uint64_t> moves; uint64_t from = now;
	  for (int i = 0; i < 240; i++) { bool on = i % 2 == 0; if (on) f.ap(A).on = true; else f.off(A); int l = f.c.card.leaves; for (int k = 0; k < 300; k++) { run(100); if (f.c.card.leaves > l) { moves.push_back(now); l = f.c.card.leaves; } } }
	  CHECK(now - from == 120 * min); if (getenv("SAY")) for (auto t : moves) printf("move at %llu s\n", (unsigned long long)(t - from) / 1000); CHECK(moves.size() >= 5 && moves.size() <= 16); for (size_t i = 6; i < moves.size(); i++) CHECK(moves[i] - moves[i - 1] >= 10 * min); for (size_t i = 1; i < moves.size(); i++) CHECK(moves[i] - moves[i - 1] >= (i < 2 ? 1 : 2) * min); (void)losses; }
	{ Flat f("gone when we move", -40, -80); f.onB(); UNTIL(f.c.moving); f.ap(A).on = false; run(15000); CHECK(f.m.in == B); CHECK(f.m.gap < 8000); }
	{ Flat f("goes away after each move", -40, -80); f.onB(); uint64_t from = now; int n = f.c.card.leaves;
	  while (now - from < 2 * hour) { UNTIL(f.m.in == A); run(5000); f.off(A); run(10000); f.ap(A).on = true; } CHECK(f.c.card.leaves - n >= 8 && f.c.card.leaves - n <= 17); }
	{ Flat f("back to a short pause", -40, -80); f.onB(); run(20000); CHECK(f.m.in == A);
	  for (int i = 0; i < 4; i++) { f.off(A); run(12000); CHECK(f.m.in == B); f.ap(A).on = true; run(11 * min); CHECK(f.m.in == A); }
	  run(hour); f.off(A); run(12000); f.ap(A).on = true; run(40000); CHECK(f.m.in == A); f.off(A); run(12000); f.ap(A).on = true; run(100000); CHECK(f.m.in == A); }
	{ Flat f("the near one refuses", -40, -80); f.onB(); f.ap(A).refuses = true; run(24 * hour); CHECK(f.m.in == B); CHECK(f.m.lost >= 1 && f.m.lost <= 6);
	  Ap third = { C, 6, -45, true, "home", kWiFiSecWPA2PSK, false }; air.push_back(third); run(10 * min); CHECK(f.m.in == C); }
	{ Flat f("no automatic joining", -40, -80); f.onB(); f.m.autoJoin = false; run(5 * min); CHECK(f.m.in == 0); CHECK(f.m.lost == 1);
	  f.m.join(f.ap(B)); run(9 * hour); CHECK(f.m.in == B); CHECK(f.m.lost == 1); }
	{ Flat f("sleep in the middle of a move", -40, -80); f.onB(); UNTIL(f.c.moving); f.c.fatal(-9); f.c.card.gen++; f.c.card.req = Card::kNone; f.c.card.in = 0; CHECK(!f.c.moving); CHECK(!f.c.looking);
	  f.m.autoJoin = false; run(5 * min); f.m.autoJoin = true; f.ap(A).on = false; f.m.look(); run(6000); CHECK(f.m.in == B); f.ap(A).on = true; run(2 * min); CHECK(f.m.in == A); }
	{ Flat f("a new channel later", -40, -80); f.ap(A).on = false; f.onB(); run(20 * min); f.ap(A).ch = 6; f.ap(A).on = true; run(7 * min); CHECK(f.m.in == A); }
	{ Flat f("the end of a look is lost", -40, -80); f.onB(); UNTIL(f.c.looking); f.c.card.loseDone = true; run(50000); CHECK(f.m.in == A); }
	{ Flat f("macOS scans during a look", -90, -80); f.onB(); UNTIL(f.c.looking); int n = f.m.scansDone, ab = f.m.aborted; CHECK(f.m.scan() == 0); run(9000); CHECK(f.m.scansDone == n + 1); CHECK(f.m.aborted == ab); CHECK(f.m.found.size() >= 2);
	  UNTIL(f.c.looking); CHECK(f.m.scan() == 0); CHECK(f.c.reqScanAbort() == 0); CHECK(f.m.aborted == ab + 1); run(9000); CHECK(f.m.scansDone == n + 1); CHECK(f.m.scan() == 0); run(5000); CHECK(f.m.scansDone == n + 2);
	  UNTIL(f.c.looking); f.c.card.loseDone = true; f.c.card.scanning = true; CHECK(f.m.scan() == 0); run(100); f.c.card.scanning = true; run(25000); CHECK(!f.c.scanActive); f.c.card.scanning = false; }
	{ Flat f("the menu is open", -40, -80); f.onB(); for (int i = 0; i < 12 && f.m.lost == 0; i++) { f.m.scan(); run(5000); } CHECK(f.m.lost == 1); run(5000); CHECK(f.m.in == A); }
	{ Flat f("the menu alone is enough", -40, -80); f.onB(); f.c.card.jitter = 0; run(5100); UNTIL(!f.c.looking); int n = f.c.card.leaves; f.c.back.lookWait = 1000000; f.c.back.hits = 0; run(6000); f.m.scan(); run(5000); f.m.scan(); run(5000); CHECK(f.c.card.leaves == n + 1 || f.m.lost); }
	{ Flat f("a join while a look has not begun", -40, -80); f.onB(); f.c.card.slowStart = true; UNTIL(f.c.looking); f.c.reqLeave(nullptr, false); f.m.in = 0; f.c.card.req = Card::kScan; int r = f.m.refused; f.m.join(f.ap(A)); CHECK(f.m.refused == r); run(5000); CHECK(f.m.in == A); }
	{ Flat f("lost during a look", -90, -80); f.onB(); UNTIL(f.c.looking); run(100); f.c.card.vanish(); run(300); CHECK(!f.c.looking); CHECK(!f.c.card.scanning); run(10000); CHECK(f.m.in == B); CHECK(f.m.lost == 1); }
	{ Flat f("macOS leaves during a move", -40, -80); f.onB(); UNTIL(f.c.moving); f.m.autoJoin = false; int d = f.m.deauths, l = f.m.lost; f.c.reqLeave(nullptr, false); f.m.in = 0; run(20000); CHECK(f.m.deauths == d); CHECK(f.m.lost == l); CHECK(!f.c.moving); CHECK(f.c.phase == 0); }
	{ Flat f("the card never says that it left", -40, -80); f.onB(); f.c.card.mute = true; UNTIL(f.c.moving); run(14000); CHECK(f.m.lost == 1); }
	{ Flat f("told only once the card has left", -40, -80); f.onB(); UNTIL(f.c.moving); CHECK(f.m.lost == 0); CHECK(f.c.card.leaves == 1); run(10000); CHECK(f.m.in == A); CHECK(f.m.refused == 0); }
	{ Flat f("another address while connected, then the card's own", -90, -60); f.onB(); CHECK(f.c.card.joinedAs == 1);
	  for (uint8_t last : { 7, 1 }) { const uint8_t m[6] = { 2, 0, 0, 0, 0, last }; int l = f.m.lost; f.m.lostMs = 0; CHECK(f.c.setStationMac(m) == 0); run(10000);
	    CHECK(f.m.in == B); CHECK(f.m.lost == l + 1); CHECK(f.m.gap < 6000); CHECK(f.c.card.joinedAs == last); run(hour); CHECK(f.m.lost == l + 1); } CHECK(f.m.refused == 0); }
	{ Flat f("another address during a look", -90, -80); f.onB(); UNTIL(f.c.looking); const uint8_t m[6] = { 2, 0, 0, 0, 0, 7 }; CHECK(f.c.setStationMac(m) == 0); run(15000);
	  CHECK(f.m.in == B); CHECK(f.m.lost == 1); CHECK(f.c.card.joinedAs == 7); }
	if (!bad) printf("back: the rule and its hooks hold\n");
	return bad != 0;
}
