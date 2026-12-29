/*
 * WPA3 and protected management frames through one maker's backend (host test): whole joins, then lost, repeated, late, forged and refused
 * frames, sleep, unloading and new keys. Every join has to end in time and to leave no password behind.
 *
 * The test that includes this gives: BACKEND (the class), rigNew() (B0 without a link; the first time also makes it),
 * rigNetwork() (AP's beacon was just heard) rigRefuse() (the Kth request for
 * memory from now on is refused, all with -1; returns what was left) and rigBeacon() (its beacons were heard all the time). Above it: the access point (wpa3_ap.h).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include "wait_limit.h"  /* WaitLimit additions under MIT */
struct Client3 : WiFiBackendClient {
	unsigned fatal = 0, downs = 0; int reason = -1;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t s, int r) override { if (s == kLinkDown) { downs++; reason = r; } }
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiFatalError(int) override { fatal++; }
};
static Client3 CL;
static Ap AP;
static BACKEND *B0;
static void rigNew(), rigNetwork(), rigBeacon();
static bool leftAtAssoc;                                        /* it was when the association began: its end is authenticate()'s to see to */
static uint64_t rigDropped();                                    /* management frames the driver threw away unread */
static int rigRefuse(int k);
static const Bytes kBye7 = B({ 7, 0 });

static void switches(const char *first = nullptr, uint32_t v = 0, const char *second = nullptr)
{ kitBootArg = first; kitBootVal = v; kitBootArg2 = second; B0->w3.allow(true); }

/* a new network and a driver that knows nothing of the last one */
static void begin(const char *name, bool h2e, Net net = kRequired, int how = 0, int akm = 8, bool both = false)
{
	what = name;
	rigNew();
	leftAtAssoc = false;
	switches();
	B0->w3.fails.good();
	auto to = AP.to; auto now = AP.now; Bytes ies = AP.ies; uint8_t m[12]; memcpy(m, AP.mac, 6); memcpy(m + 6, AP.us, 6);
	AP = Ap(); AP.to = to; AP.now = now; AP.ies = ies; memcpy(AP.mac, m, 6); memcpy(AP.us, m + 6, 6);
	AP.net = net; AP.how = how; AP.akm = akm; AP.both = both; AP.setH2e(h2e);
	AP.atAssoc = [] { static const uint8_t zero[sizeof(struct anx_sae)] = {}; leftAtAssoc |= memcmp(&B0->w3.sae, zero, sizeof zero) != 0; };
	memset(AP.igtk[0], 0x41, 16); memset(AP.igtk[1], 0x51, 16);
	CL = Client3();
	kitAllLog[0] = 0;
}
static bool joined() { return B0->linkState == kLinkUp; }
static uint64_t t0;
/* F happens MS after the next join begins */
static std::function<void()> soon; static unsigned soonMs;
static void rigIn(unsigned ms, std::function<void()> f) { soon = f; soonMs = ms; }
static int go(const char *pw = "correct horse", uint32_t sec = 0, uint32_t flags = 0)
{
	static WiFiJoinParams p;
	memset(&p, 0, sizeof p);
	memcpy(p.ssid, "net", 3); p.ssidLen = 3; p.flags = flags;
	p.security = (decltype(p.security))(sec ? sec : AP.akm == 8 || AP.both ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK);
	strlcpy(p.passphrase, pw, sizeof p.passphrase);
	rigNetwork();
	AP.anew();
	if (soon) AP.in(soonMs, soon);
	soon = nullptr;
	t0 = nowMs();
	int r = B0->doJoin(p);
	memset(&p, 0, sizeof p);
	return r;
}
static unsigned long long took() { return (unsigned long long)(nowMs() - t0); }
/* the driver's own thread works for MS */
static void run(unsigned ms)
{
	AP.in(ms, [] { B0->quitting = true; B0->post(EV_QUIT); });
	rigBeacon();
	B0->ctlLoop();
	B0->quitting = false; B0->events &= ~EV_QUIT;
}
static void leave() { if (B0->linkState != kLinkDown) B0->doDisconnect(3, true); }
/* nothing of the password or its keys is left in the driver */
static void clean()
{
	static const uint8_t zero[sizeof(struct anx_sae)] = {};
	T(!memcmp(&B0->w3.sae, zero, sizeof zero) && !B0->w3.wanted && !leftAtAssoc, "the exchange is still in memory");
	const char *o = (const char *)B0; size_t i = 0;
	while (i + 13 <= sizeof *B0 && memcmp(o + i, "correct horse", 13) && memcmp(o + i, "wrong horse", 11)) i++;
	T(i + 13 > sizeof *B0, "the password is still in the driver, at %zu", i);
	T(!strstr(kitAllLog, "horse"), "the password is in the log");
	if (!joined()) T(!memcmp(B0->wpa.pmk, zero, 32) && !memcmp(B0->wpa.ptk, zero, 48), "the key is still in memory");
}

/* the link lives on and still works: a new group key comes through */
static void lives(const char *after)
{
	unsigned n = AP.replay;
	T(joined(), "%s: the link is gone (%s)", after, kitLastLog);
	if (!joined()) return;
	AP.rekeyGroup(); run(100);
	T(joined() && AP.replay == n + 1, "%s: a new group key", after);
}

static void good(const char *name, bool h, int how = 0, Net n = kRequired)
{
	begin(name, h, n, how);
	int r = go();
	T(AP.answered, "our confirm never went out");
	T(r == kWiFiOK && joined(), "%d, %s", r, kitLastLog);
	clean();
	if (r) return;
	const Ap::Sent *s = AP.last(0x00);
	const Bytes ie = B({ 48, 26, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 8, n == kRequired ? 0xc0 : 0x80, 0, 0, 0, 0, 0x0f, 0xac, 6 });
	T(s && s->body.find(ie) != Bytes::npos && (s->body.find(B({ 244, 1, 0x20 })) != Bytes::npos) == h, "the elements in the association request");
	T(s && AP.count(0x00) == 1, "%u association requests", AP.count(0x00));
	WiFiLinkInfo li; B0->getLinkInfo(&li);
	T(li.security == kWiFiSecWPA3SAE, "macOS is told %x", li.security);
	AP.clear(0xc0, kBye7); run(200); lives("a forged farewell");
	AP.rekeyPair(); run(300); lives("new keys");
	AP.ours(0xc0, kBye7); run(200); T(!joined() && CL.downs == 1, "a real farewell after new keys");
	clean();
	T(go() == kWiFiOK, "a second time: %s", kitLastLog);
	leave(); run(20);
	s = AP.last(0xc0);
	T(s && s->open && s->body == B({ 3, 0 }), "our own farewell %s", !s ? "never went out" : s->marked ? "is not right" : "went out unprotected");
	clean();
}

static void fails(const char *name, bool h, int how, int want, const char *pw = "correct horse", std::function<void(Bytes &)> odd = nullptr)
{
	begin(name, h, kRequired, how);
	AP.odd = odd;
	const bool tokens = how & kTokens;
	AP.tokensForEver = tokens;
	int r = go(pw);
	T(r == want && !joined(), "%d, not %d (%s)", r, want, kitLastLog);
	T(want == kWiFiErrInval || (CL.downs == 1 && CL.reason == (want > 0 ? want : 1)), "macOS hears %d, %u times", CL.reason, CL.downs);
	T(!tokens || AP.count(0xb0) == 3, "%u commits", AP.count(0xb0));
	T(took() < 8000, "%llu ms", took());
	T(AP.count(0xb0) <= 6 && !AP.count(0x00), "%u authentication frames, %u association requests", AP.count(0xb0), AP.count(0x00));
	clean();
	AP.how = 0; AP.tokensForEver = false;
	T(go() == kWiFiOK, "the next join: %s", kitLastLog);
	leave();
}

/* an access point that answers, but nothing that can be used: refusals end it at once, nonsense is passed over until the time is up */
static void nonsense(bool h)
{
	static const uint8_t order[32] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	    0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17, 0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51 };
	const Bytes n((const char *)order, 32);
	auto odd = [&](int how, int want, const char *name, std::function<void(Bytes &)> f) { fails(name, h, how, want, "correct horse", f); };
	auto status = [](int st) { return [st](Bytes &x) { x[4] = (char)st; x.resize(st == 77 ? 8 : 6); }; };
	odd(kOdd, kWiFiErrAuth, "commit: failure", status(1)); odd(kOdd, 17, "commit: too many stations", status(17));
	odd(kOdd, 77, "commit: group refused", status(77)); odd(kOdd, 30, "commit: try later", status(30));
	odd(kOddConfirm, kWiFiErrAuth, "confirm: failure", status(1)); odd(kOddConfirm, 17, "confirm: too many attempts", status(17));
	odd(kOdd, 16, "group 20", [](Bytes &x) { x[6] = 20; });
	odd(kOdd, 16, "scalar 0", [](Bytes &x) { x.replace(8, 32, Bytes(32, 0)); });
	odd(kOdd, 16, "scalar = order", [n](Bytes &x) { x.replace(8, 32, n); });
	odd(kOdd, 16, "a point off the curve", [](Bytes &x) { x[103] ^= 1; });
	odd(kOdd, 16, "half a commit", [](Bytes &x) { x.resize(60); });
	odd(kOdd, 16, "an empty frame", [](Bytes &x) { x.resize(0); });
	odd(kOddConfirm, kWiFiErrTimeout, "half a confirm", [](Bytes &x) { x.resize(20); });
	odd(kOddConfirm, kWiFiErrAuth, "a wrong confirm", [](Bytes &) {});
	for (int st = 0; st < 3; st++) {        /* sleep, unloading, a card that dies: in the middle of the exchange, before and after the commits */
		for (int how : { (int)kNoCommit, (int)kNoConfirm }) {
			begin(st == 0 ? "sleep in the middle" : st == 1 ? "unloading in the middle" : "the firmware dies in the middle", h, kRequired, how);
			rigIn(300, st == 0 ? [] { B0->up = false; } : st == 1 ? [] { B0->post(EV_QUIT); } : [] { B0->post(EV_FW_ERROR); });
			WaitLimit interrupt(what, 1100, B0->evLock);
			int r = go();
			interrupt.finish();
			T(r == kWiFiErrNotUp || (st == 2 && r < 0), "%d", r);
			T(took() < 1100 && !joined() && !AP.count(0x00), "%llu ms", took());
			T(st == 0 || (B0->events & (st == 1 ? EV_QUIT : EV_FW_ERROR)), "the driver's thread doesn't hear of it");
			clean();
			B0->up = true; B0->events = 0; B0->startAnew = false; AP.how = 0;
			T(go() == kWiFiOK, "the next join: %s", kitLastLog); leave();
		}
	}
	begin("sleep in the handshake", h); AP.mute = true; rigIn(400, [] { B0->up = false; }); { int r = go();
	T(r == kWiFiErrNotUp && took() < 1500 && !joined(), "%d, %llu ms", r, took()); } clean(); B0->up = true;
	for (int how : { (int)kNoCommit, (int)kNoConfirm }) {
		begin("thrown out in the middle", h, kRequired, how); rigIn(300, [] { AP.clear(0xc0, kBye7); }); int r = go();
		T(r == (how == kNoConfirm ? (int)kWiFiErrAuth : 16) && took() < 1000 && !joined(), "%d, %llu ms", r, took());
		clean(); AP.how = 0; T(go() == kWiFiOK, "the next join: %s", kitLastLog); leave();
	}
}

/* WPA2 beside WPA3 with one password: what goes wrong with WPA3; macOS may hear one result, and the network has to come up */
static void mixed()
{
	struct { const char *name; int how; Net net; unsigned sae, assoc; bool wpa3; unsigned refuse; } const k[] = {
		{ "mixed: nothing wrong", 0, kOptional, 2, 1, true, 0 },
		{ "mixed: no answer to WPA3", kNoCommit, kOptional, 3, 1, false, 0 },
		{ "mixed: no answer, protection required", kNoCommit, kRequired, 3, 1, false, 0 },
		{ "mixed: the confirm is never answered", kNoConfirm, kOptional, 4, 1, false, 0 },
		{ "mixed: WPA3 without protected management frames", 0, kPlain, 0, 1, false, 0 },
		{ "mixed: the association is refused after WPA3", 0, kOptional, 2, 2, false, 1 },
	};
	for (auto &m : k) {
		begin(m.name, false, m.net, m.how, 8, true);
		if (m.refuse) { AP.refuse = m.refuse; AP.refuseSt = 43; }
		int r = go();
		T(r == kWiFiOK && joined(), "%d, %s", r, kitLastLog);
		T(AP.sae >= m.sae && (m.sae || !AP.sae) && AP.count(0x00) == m.assoc, "%u SAE frames, %u association requests", AP.sae, AP.count(0x00));
		WiFiLinkInfo li; B0->getLinkInfo(&li);
		T(li.security == (m.wpa3 ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK), "joined with %x", li.security);
		T(AP.pmf == (m.wpa3 || m.net == kRequired) && B0->w3.protect == AP.pmf, "protection %d", AP.pmf);
		T(!CL.downs, "macOS hears of a failure %u times", CL.downs);
		T(took() < 13000, "%llu ms", took());
		clean();
		/* the next join: WPA2 at once where WPA3 has failed, for ten minutes; then WPA3 has another chance */
		leave(); AP.how = 0;
		T(go() == kWiFiOK && !!AP.sae == m.wpa3, "the next join has %u SAE frames", AP.sae);
		leave(); B0->w3.fails.at -= 600001;
		T(go() == kWiFiOK && !!AP.sae == (m.net != kPlain), "ten minutes later %u SAE frames", AP.sae);
		leave();
	}
	begin("mixed: a wrong password", false, kOptional, kSay15, 8, true); AP.pass = "wrong horse";
	for (int i = 0; i < 3; i++) {           /* told as one, twice; the third time WPA2 has its say */
		int r = go();
		T(i == 2 ? r == kWiFiErrAuth || r != kWiFiOK : r == kWiFiErrAuth && CL.reason == 1 && CL.downs == 1u + i, "try %d: %d, reason %d, %u times", i, r, CL.reason, CL.downs);
		T((AP.count(0x00) != 0) == (i == 2), "try %d: %u association requests", i, AP.count(0x00));
	}
	begin("mixed: nothing works", false, kOptional, kNoCommit, 8, true); AP.dead = true;
	int r = go();
	T(r == 16 && CL.downs == 1 && CL.reason == 16 && !joined(), "%d, reason %d, told %u times", r, CL.reason, CL.downs);
	AP.dead = false; AP.how = 0; r = go(); WiFiLinkInfo li; B0->getLinkInfo(&li);
	T(r == kWiFiOK && li.security == kWiFiSecWPA3SAE, "the router is back: %d, joined with %x", r, li.security);
	leave(); clean();
	begin("mixed: called off", false, kOptional, kNoCommit, 8, true); rigIn(300, [] { B0->post(EV_QUIT); });
	T(go() == kWiFiErrNotUp && took() < 1000 && !AP.count(0x00) && !B0->w3.fails.points, "%llu ms", took()); B0->events = 0; clean();
	begin("WPA3 alone: never in another way", false, kRequired, kNoCommit);
	for (int i = 0; i < 4; i++) T(go() == 16 && !AP.count(0x00) && B0->linkState == kLinkDown, "try %d", i);
	AP.how = 0; T(go() == kWiFiOK && AP.pmf, "after failures: %s", kitLastLog); leave();
}

/* what may be offered and taken at all */
static void agreed()
{
	WiFiCapabilities q;
	begin("announced", false); B0->getCapabilities(&q);
	T((q.securities & kWiFiSecWPA3SAE) && (q.flags & kCapProtectedMgmt), "%x %x", q.securities, q.flags);
	for (int sw = 0; sw < 2; sw++) {
		begin(sw ? "anxwifi_sae=0" : "anxwifi_pmf=0", false); switches(sw ? "anxwifi_sae" : "anxwifi_pmf", 0); B0->getCapabilities(&q);
		T(!(q.securities & kWiFiSecWPA3SAE) && !!(q.flags & kCapProtectedMgmt) == !!sw, "announced though switched off");
		T(go() == kWiFiErrUnsupported && !AP.count(0xb0), "not refused");
	}
	begin("a card that can't", false); B0->w3.allow(false); B0->getCapabilities(&q);
	T(!(q.securities & kWiFiSecWPA3SAE) && !(q.flags & kCapProtectedMgmt) && go() == kWiFiErrUnsupported && !AP.count(0xb0), "%x %x", q.securities, q.flags);
	begin("WPA2 that requires protection, a card that can't", false, kRequired, 0, 2); B0->w3.allow(false);
	T(go() == kWiFiErrUnsupported && !AP.count(0xb0), "not refused");
	begin("SAE without protected management frames", false, kPlain); T(go() == kWiFiErrUnsupported && !AP.count(0xb0), "not refused");
	begin("SAE where it is not offered", false, kOptional, 0, 2); T(go("correct horse", kWiFiSecWPA3SAE) == kWiFiErrUnsupported && !AP.count(0xb0), "not refused");
	begin("the offer of hash-to-element was taken out of the beacon", false); AP.xe3 = B({ 244, 1, 0x20 });
	T(go() == kWiFiErrAuth && !joined(), "joined"); clean();
	begin("message 3 lacks the offer of the beacon", true); AP.xe3.clear(); T(go() == kWiFiErrAuth && !joined(), "joined"); clean();
	begin("no password", false); T(go("") == kWiFiErrInval && !AP.count(0xb0), "not refused"); clean();
	begin("macOS makes the keys itself, protection required", false, kRequired, 0, 2);
	T(go("correct horse", kWiFiSecWPA2PSK, kJoinExternalSupplicant) == kWiFiErrUnsupported && !AP.count(0xb0) && !joined(), "not refused");
	/* WPA2 as it always was, and with protection where the network insists, or everywhere if somebody wants that */
	struct { const char *name; Net net; const char *sw; bool on; } const k[] = {
		{ "WPA2", kPlain, nullptr, false }, { "WPA2, protection offered", kOptional, nullptr, false },
		{ "WPA2, protection offered, anxwifi_pmf=1", kOptional, "anxwifi_pmf", true }, { "WPA2, protection required", kRequired, nullptr, true } };
	for (auto &c : k) {
		begin(c.name, false, c.net, 0, 2); switches(nullptr, 0, c.sw);
		int r = go(); WiFiLinkInfo li; B0->getLinkInfo(&li);
		T(r == kWiFiOK && AP.pmf == c.on && li.security == kWiFiSecWPA2PSK, "%d, protection %d, %x (%s)", r, AP.pmf, li.security, kitLastLog);
		T((AP.last(0x00)->body.find(B({ 0x80, 0, 0, 0, 0, 0x0f, 0xac, 6 })) != Bytes::npos) == c.on, "the association request");
		lives("joined"); AP.rekeyPair(); run(300); lives("new keys");
		if (!c.on) {
			AP.clear(0xc0, kBye7); run(200); T(!joined() && CL.downs == 1 && !AP.count(0xd0), "a farewell without protection is not obeyed");
			go(); leave(); run(20); T(AP.last(0xc0) && !AP.last(0xc0)->marked, "our farewell without protection");
		} else {
			AP.clear(0xc0, kBye7); run(200); lives("a forged farewell"); leave(); run(20); T(AP.last(0xc0) && AP.last(0xc0)->open, "our farewell");
		}
		clean();
	}
}

/* farewells and questions, real and forged, on a protected link */
static void frames(bool cardOpens)
{
	const char *title = cardOpens ? "frames opened by the card" : "frames opened by the driver";
	static const uint8_t wrong[16] = { 1, 2, 3 };
	auto up = [&](int igtk = 16, bool with = true) { begin(title, false); AP.cardOpens = cardOpens; AP.igtkLen = igtk; AP.withIgtk = with; int r = go(); T(r == kWiFiOK, "%d %s", r, kitLastLog); run(10); };
	up();
	const Bytes q = B({ 8, 0, 0x34, 0x12 });
	/* nobody may be asked more than once per ten seconds: one forgery each for the kinds in clear, then a new link */
	for (int sub : { 0xc0, 0xa0 }) {
		up(); AP.clear((uint8_t)sub, kBye7); run(300);
		T(AP.count(0xd0) == 1 && AP.last(0xd0)->open && AP.last(0xd0)->body.size() == 4, "%02x in clear: %u questions", sub, AP.count(0xd0)); lives("a farewell in clear");
		for (int i = 0; i < 50; i++) AP.clear((uint8_t)sub, kBye7);
		run(1500); T(AP.count(0xd0) == 1, "a flood of them: %u questions", AP.count(0xd0)); lives("a flood of farewells");
	}
	up();
	AP.clear(0xc0, kBye7, kAll); run(100); lives("to everybody, in clear");
	{ const uint64_t was = rigDropped(); Bytes f = AP.frame(0xc0, kBye7); f[10] ^= 1; AP.to(f, false); f = AP.frame(0xc0, kBye7); f[16] ^= 1; AP.to(f, false); f = AP.frame(0xc0, kBye7, kAll); f[10] ^= 1; AP.to(f, false); run(100); T(rigDropped() - was >= 3, "%u of 3 dropped at the door", (unsigned)(rigDropped() - was)); lives("half in its name"); }
	{ Bytes f = AP.frame(0xc0, kBye7, AP.mac); AP.to(f, false); run(100); lives("not to us"); }
	AP.to(AP.sealed(0xc0, kBye7, AP.pn + 1, false, wrong), false); run(100); lives("under a wrong key");
	{ Bytes f = AP.sealed(0xc0, kBye7, AP.pn + 1, false); f[32] ^= 4; AP.to(f, false); run(100); lives("altered"); f = AP.sealed(0xc0, kBye7, AP.pn + 1, false); f[f.size() - 1] ^= 4; AP.to(f, false); run(100); lives("its MIC altered");
	  const uint64_t was = rigDropped(); for (size_t n : { (size_t)24, (size_t)27, (size_t)32, (size_t)39 }) { f = AP.sealed(0xc0, kBye7, AP.pn + 1, cardOpens).substr(0, n); f.shrink_to_fit(); AP.to(f, cardOpens); }
	  AP.to(AP.sealed(0xc0, kBye7, AP.pn + 1, false).substr(0, 41), false); run(100); T(rigDropped() - was == 5, "%u of 5 cut off ones dropped", (unsigned)(rigDropped() - was)); lives("cut off"); }
	{ Bytes f = AP.sealed(0xc0, kBye7, AP.pn + 1, cardOpens); f[27] ^= 0x40; AP.to(f, cardOpens); run(100); lives("under key number 1"); }
	{ Bytes f = AP.sealed(0xa8 & 0xf0, kBye7, AP.pn + 1, cardOpens); f[22] ^= 1; AP.to(f, cardOpens); run(100); lives("a fragment"); }
	/* the access point asks whether we live */
	{ unsigned n = AP.count(0xd0); AP.ours(0xd0, q); run(100); const Ap::Sent *s = AP.last(0xd0);
	  T(AP.count(0xd0) == n + 1 && s->open && s->body == B({ 8, 1, 0x34, 0x12 }), "its question: %u answers", AP.count(0xd0) - n);
	  n = AP.count(0xd0); AP.clear(0xd0, q); run(100); T(AP.count(0xd0) == n, "a question in clear is answered"); lives("a question in clear"); }
#ifndef CARD_ANSWERS_BLOCK_ACK
	/* block ack: asked for under the key it is agreed to under the key, in clear not at all */
	{ const Bytes ba = B({ 3, 0, 9, 2, 0x10, 0, 0, 0x10, 0 }); unsigned n = AP.count(0xd0); AP.clear(0xd0, ba); run(100); T(AP.count(0xd0) == n, "block ack asked for in clear is answered");
	  AP.ours(0xd0, ba); run(100); const Ap::Sent *s = AP.last(0xd0);
	  T(AP.count(0xd0) > n && s->open && s->body.size() >= 9 && s->body[0] == 3 && s->body[1] == 1 && s->body[2] == 9, "block ack: %u answers", AP.count(0xd0) - n); }
#endif
	/* an old farewell again */
	{ up(); Bytes f = AP.sealed(0xd0, B({ 8, 1, 9, 9 }), ++AP.pn, cardOpens); AP.to(f, cardOpens); f = AP.sealed(0xc0, kBye7, AP.pn, cardOpens); AP.to(f, cardOpens); run(100); lives("an old packet number"); }
	AP.ours(0xa0, kBye7); run(100); T(!joined() && CL.downs == 1 && CL.reason == 7, "a real disassociation: reason %d", CL.reason); clean();
	/* to everybody, signed */
	up();
	{ Bytes f = AP.signedGroup(0xc0, kBye7, 4, 6); AP.to(f, false); run(100); lives("signed, an old number");
	  AP.igtk[0][0] ^= 1; AP.to(AP.signedGroup(0xc0, kBye7, 4, 7), false); AP.igtk[0][0] ^= 1; run(100); lives("signed with a wrong key"); }
	{ up(); Bytes f = AP.signedGroup(0xc0, kBye7, 5, 7); AP.to(f, false); run(100); T(joined(), "signed with a key we don't have yet"); }
	{ Bytes f = AP.signedGroup(0xc0, kBye7, 4, 8); f[24] ^= 1; AP.to(f, false); run(100); T(joined(), "signed, then altered"); }
	AP.to(AP.signedGroup(0xc0, kBye7, 4, 7), false); run(100); T(!joined() && CL.downs == 1, "a real farewell to everybody"); clean();
	up(); AP.rekeyGroup(); run(100); AP.to(AP.signedGroup(0xc0, kBye7, 5, 1), false); run(100); T(!joined(), "... under the second key");
	/* no key for these, or no right one: nothing of it is believed, all else goes on */
	up(16, false); AP.to(AP.signedGroup(0xc0, kBye7, 4, 7), false); run(100); lives("signed, but we got no key"); AP.ours(0xc0, kBye7); run(100); T(!joined(), "a real farewell without that key");
	/* it forgot us */
	up(); AP.answers = false; CL.downs = 0; AP.clear(0xc0, B({ 6, 0 })); { uint64_t t = nowMs(); while (joined() && nowMs() - t < 5000) run(50); t = nowMs() - t;
	T(!joined() && t > 900 && t < 1700, "it forgot us: %llu ms, link %d", (unsigned long long)t, (int)B0->linkState); }
	T(AP.count(0xd0) >= 5 && CL.downs == 1 && CL.reason == 2 && AP.last(0xc0) && AP.last(0xc0)->open, "%u questions, reason %d", AP.count(0xd0), CL.reason); clean();
	T(go() == kWiFiOK, "after that"); leave();
	/* it still has us from before */
	up(); leave(); AP.refuse = 1; AP.refuseIes = B({ 56, 5, 3, 0xe8, 3, 0, 0 });
	{ unsigned n = AP.count(0x00); int r = go(); T(r == kWiFiOK && AP.count(0x00) == n + 2 && took() > 1000 && took() < 2500, "its comeback time: %d, %llu ms", r, took()); } leave();
	AP.refuse = 9; { int r = go(); T(r != kWiFiOK && !joined() && took() < 6000, "refused again and again: %d, %llu ms", r, took()); } AP.refuse = 0; clean();
	WaitLimit comeback("association comeback", 3500);
	AP.refuse = 1; AP.refuseIes = B({ 56, 5, 3, 0xff, 0xff, 0xff, 0x7f }); { int r = go(); T(r == kWiFiOK && took() < 3500, "a comeback in years: %d, %llu ms", r, took()); }
	comeback.finish();
	leave();
	AP.refuse = 1; rigIn(200, [] { B0->post(EV_QUIT); }); { int r = go(); T(r != kWiFiOK && took() < 1000 && (B0->events & EV_QUIT), "unloading while it waits: %d, %llu ms", r, took()); } B0->events = 0; AP.refuse = 0;
	T(go() == kWiFiOK, "after that: %s", kitLastLog); leave(); clean();
}

/* each request for memory refused once: a join that fails leaves nothing and the next one works, one that comes through is protected */
static void refused()
{
	int k = 1, not_ = 0, went = 0;
	for (bool past = false; !past && k < 2000; k++) {
		static char name[60]; snprintf(name, sizeof name, "memory request %d refused", k);
		begin(name, k & 1, kRequired);
		rigRefuse(k); int r = go(); past = rigRefuse(0) != 0;
		T((r == kWiFiOK) == joined(), "%d, but the link is %d", r, (int)B0->linkState);
		T(took() < 16000, "%llu ms", took());
		T(!joined() || (AP.pmf && B0->w3.protect), "joined without protection");
		clean();
		if (joined()) {
			went++; run(50); AP.clear(0xc0, kBye7); run(200); lives("a forged farewell"); AP.ours(0xc0, kBye7); run(100); T(!joined(), "a real one");
		} else {
			not_++; B0->startAnew = false; T(go() == kWiFiOK, "the next join: %s", kitLastLog);
		}
		if (bad > 40) break;
	}
	T(k > 5 && k < 2000, "%d requests", k);
	printf("  memory: %d requests in a join; one refused: %d not joined, %d went on\n", k - 2, not_, went);
	for (int i = 0; i < 24; i++) {          /* and on the link: what is refused is lost, never believed or sent in clear */
		begin("memory refused on the link", false); T(go() == kWiFiOK, "%s", kitLastLog); run(20);
		rigRefuse(i < 4 ? -1 : i - 3); AP.clear(0xc0, kBye7); AP.ours(0xd0, B({ 8, 0, 1, 2 })); run(100); rigRefuse(0);
		T(joined(), "gone"); for (auto &x : AP.sent) T(x.sub != 0xd0 || x.open, "an answer in clear");
		rigRefuse(i < 4 ? -1 : i - 3); AP.rekeyPair(); run(200); rigRefuse(0); run(100); for (auto &x : AP.sent) T(x.sub != 0xd0 || x.open, "an answer in clear");
		leave(); run(20); T(!AP.last(0xc0) || AP.last(0xc0)->open, "our farewell in clear"); clean();
	}
}

static void allWpa3()
{
	for (int h = 0; h < 2; h++) {
		good("a join", h); good("a mixed network's join", h, 0, kOptional); good("both frames at once", h, kAtOnce); good("lost commits", h, kLoseCommit);
		good("lost confirms", h, kLoseConfirm); good("tokens", h, kTokens); good("forged frames", h, kForged); good("a flood", h, kFlood);
		fails("no answer", h, kNoCommit, 16); fails("no confirm", h, kNoConfirm, kWiFiErrTimeout); fails("a wrong password, told", h, kSay15, kWiFiErrAuth, "wrong horse");
		fails("a wrong password", h, 0, kWiFiErrAuth, "wrong horse"); fails("tokens without end", h, kTokens, 76);
		nonsense(h);
	}
	mixed(); agreed(); if (WPA3_CARD_OPENS) frames(true);
#ifndef CARD_OPENS_ALL
	frames(false);
#endif
	refused();
	what = "";
}
