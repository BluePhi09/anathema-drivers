/*
 * WPA3-Personal in the Intel driver (host test, the driver's own source): whole joins with both password elements, then
 * lost, repeated, late, forged and refused frames. Every join has to end in time and leave no password behind.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main pmf_main
#include "test_pmf_drv.cpp"
#undef main

enum { kAtOnce = 1, kNoCommit = 2, kNoConfirm = 4, kLoseCommit = 8, kLoseConfirm = 16, kTokens = 32, kForged = 64, kFlood = 128, kSay15 = 256, kOdd = 512, kOddConfirm = 1024 };
struct Wpa3 : Ap {
	struct anx_sae s; bool h2e; int how; const char *pass; bool there = false, answered = false; int lost = 0, tokens = 0; uint64_t t0 = 0; std::function<void(Bytes &)> odd;
	Wpa3(const FakeCard &c, bool h, int w, Net n = kRequired, const char *pw = "correct horse", int sw = 1, bool sw2 = true)
	    : Ap(((kitBootArg2 = sw2 ? "anxwifi_sae" : nullptr), c), n, sw), h2e(h), how(w), pass(pw)
	{
		akm = 8;
		if (h) xe = xe3 = B({ 244, 1, 0x20 });
		first = [this](uint8_t sub, const uint8_t *q, uint32_t n) { return sub == 0xb0 && auth(q, n); };
	}
	/* mixed(): the kind of authentication says what the station wants; DEAD: WPA2 gets no answer either */
	unsigned sae = 0; bool dead = false; uint8_t psk[32];
	void mixedAp()
	{
		anx_wpa_pmk_from_passphrase(psk, "correct horse", (const uint8_t *)"net", 3);
		first = [this](uint8_t sub, const uint8_t *q, uint32_t n) {
			if (sub != 0xb0) return false;
			const bool s3 = q[0] == 3;
			akm = s3 ? 8 : 2;
			if (s3) { sae++; return auth(q, n); }
			memcpy(pmk, psk, 32);
			return dead;
		};
	}
	~Wpa3() { kitBootArg2 = nullptr; }
	void say(const uint8_t *p, size_t n) { clear(0xb0, Bytes((const char *)p, n)); }
	bool auth(const uint8_t *q, uint32_t n)
	{
		uint8_t f[ANX_SAE_FRAME_MAX], r[64]; size_t l;
		T(n >= 40 && q[0] == 3, "not SAE's frame: %u bytes, algorithm %u", n, q[0]);
		if (q[2] == 1) {
			T(q[4] == (h2e ? 126 : 0), "the form: status %u", q[4]);
			if (how & kNoCommit) return true;
			if ((how & kLoseCommit) && lost++ < 2) return true;
			if ((how & kTokens) && (tokens < 2 || tokens > 50)) {
				tokens++;
				Bytes t = B({ 3, 0, 1, 0, 76, 0, 19, 0 }) + (h2e ? B({ 255, 9, 93 }) : Bytes()) + Bytes(8, (char)tokens);
				clear(0xb0, t); return true;
			}
			if (how & kTokens) T(n == 104u + 8 + (h2e ? 3 : 0) && q[h2e ? 107 : 8] == 2, "the token is not in the commit");
			if (there) return true;
			there = true;
			answered = false;
			T(!anx_sae_start(&s, h2e, kAp, kUs, (const uint8_t *)"net", 3, pass, strlen(pass)), "start");
			for (auto &x : r) x = (uint8_t)rand();
			r[0] = r[32] = 0x55;
			T(!anx_sae_commit(&s, r), "commit"); l = anx_sae_commit_body(&s, f);
			if (how & kOdd) { Bytes x((const char *)f, l); odd(x); clear(0xb0, x); there = false; return true; }
			if (how & kForged) {                    /* somebody is faster, with nonsense and with our own frame */
				Bytes own((const char *)q, n); own[4] = f[4]; clear(0xb0, own);
				uint8_t x[104]; memcpy(x, f, 104); x[50] ^= 1; say(x, 104);
				clear(0xb0, B({ 0, 0, 2, 0, 0, 0 }));
			}
			if (how & kFlood) for (int i = 0; i < 100; i++) clear(0xb0, Bytes(300, 3));
			if (how & kFlood) { Bytes c((const char *)f, l); there = true; in(100, [this, c] { clear(0xb0, c); }); }
			/* take the commit without the tokens */
			Bytes in_((const char *)q, h2e ? 104 : n);
			if (!h2e && n > 104) in_ = Bytes((const char *)q, 8) + Bytes((const char *)q + n - 96, 96);
			T(anx_sae_input(&s, (const uint8_t *)in_.data(), in_.size()) == ANX_SAE_SEND_CONFIRM, "our commit is not good");
			if (!(how & kFlood)) say(f, l);
			if (how & kAtOnce) confirm();
			return true;
		}
		answered = true;
		if (how & kNoConfirm) return true;
		if (how & kOddConfirm) { Bytes x = B({ 3, 0, 2, 0, 0, 0, 1, 0 }) + Bytes(32, 7); odd(x); clear(0xb0, x); return true; }
		if ((how & kLoseConfirm) && lost++ < 2) return true;
		if (anx_sae_input(&s, q, n) != ANX_SAE_DONE) {
			if (how & kSay15) clear(0xb0, B({ 3, 0, 2, 0, 15, 0 }));
			else confirm();
			return true;
		}
		memcpy(pmk, s.pmk, 32);
		if (how & kForged) { Bytes x = B({ 3, 0, 2, 0, 0, 0, 1, 0 }) + Bytes(32, 7); clear(0xb0, x); clear(0xb0, Bytes((const char *)q, n)); }
		if (!(how & kAtOnce)) { s.state = ANX_SAE_CONFIRMED; confirm(); }
		return true;
	}
	void confirm() { uint8_t f[ANX_SAE_FRAME_MAX]; size_t l = anx_sae_confirm_body(&s, f); T(l, "confirm"); say(f, l); }
	int go(const char *pw = "correct horse") { t0 = nowMs(); return join(0, pw); }
	/* nothing of the password or its keys is left in the driver */
	void clean(const char *what)
	{
		static const uint8_t zero[sizeof(struct anx_sae)] = {};
		T(!memcmp(&b->sae, zero, sizeof zero) && !b->saeWanted, "%s: the exchange is still in memory", what);
		const char *o = (const char *)b; size_t i = 0;
		while (i + 13 <= sizeof *b && memcmp(o + i, "correct horse", 13) && memcmp(o + i, "wrong horse", 11)) i++;
		T(i + 13 > sizeof *b, "%s: the password is still in the driver", what);
		T(!strstr(kitLastLog, "horse"), "%s: the password is in the log", what);
		if (!joined()) T(!memcmp(b->wpa.pmk, zero, 32), "%s: the key is still in memory", what);
	}
};

static void good(const FakeCard &c, bool h, int how, Net n, const char *what)
{
	Wpa3 a(c, h, how, n);
	int r = a.go();
	T(a.answered, "%s: our confirm never went out", what);
	T(r == kWiFiOK && a.joined(), "%s (%s): %d, %s", what, h ? "H2E" : "hunting", r, kitLastLog);
	a.clean(what);
	if (r) return;
	const Sent *s = a.last(0x00);
	const Bytes ie = B({ 48, 26, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 8, n == kRequired ? 0xc0 : 0x80, 0, 0, 0, 0, 0x0f, 0xac, 6 }) + (h ? B({ 244, 1, 0x20 }) : Bytes());
	T(s && s->body.find(ie) != Bytes::npos && (h || s->body.find(B({ 244, 1 })) == Bytes::npos), "%s: the elements in the association request", what);
	T(a.b->pmf.on && a.b->pmfOn(), "%s: without protection", what);
	a.clear(0xc0, kReason7); a.run(200); T(a.joined(), "%s: a forged goodbye", what);
	a.rekeyGroup(); a.run(200); a.rekeyPair(); a.run(300); T(a.joined(), "%s: new keys", what);
	a.ours(0xc0, kReason7); a.run(200); T(!a.joined(), "%s: a real goodbye", what);
	a.clean("after the goodbye");
	a.there = false; a.lost = a.tokens = 0;
	T(a.go() == kWiFiOK, "%s: a second time", what);
}

static void bad_(const FakeCard &c, bool h, int how, int want, const char *what, const char *pw = "correct horse", std::function<void(Bytes &)> odd = nullptr)
{
	Wpa3 a(c, h, how);
	a.odd = odd;
	if (how & kTokens) a.tokens = 100;              /* without end */
	kitAllLog[0] = 0;
	int r = a.go(pw);
	T(r == want && !a.joined(), "%s: %d, not %d (%s)", what, r, want, kitLastLog);
	T(a.cl.reason == (want > 0 ? want : want == kWiFiErrInval ? a.cl.reason : 1), "%s: macOS hears %d", what, a.cl.reason);
	T(!(how & kTokens) || (a.count(0xb0) == 3 && strstr(kitAllLog, "token again and again")), "%s: %u commits, and the log says: %s", what, a.count(0xb0), kitAllLog);
	T(nowMs() - a.t0 < 8000, "%s: %llu ms", what, (unsigned long long)(nowMs() - a.t0));
	T(a.count(0xb0) <= 6 && !a.count(0x00), "%s: %u authentication frames", what, a.count(0xb0));
	a.clean(what);
	a.how = 0; a.there = false;
	T(a.go() == kWiFiOK, "%s: the next join: %s", what, kitLastLog);
}

/* an access point that answers, but nothing that can be used: refusals end it at once, nonsense is passed over until the time is up */
static void nonsense(const FakeCard &c, bool h)
{
	static const uint8_t order[32] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	    0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17, 0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51 };
	const Bytes r((const char *)order, 32);
	auto odd = [&](int how, int want, const char *what, std::function<void(Bytes &)> f) {
		bad_(c, h, how, want, what, "correct horse", f);
	};
	auto status = [](int st) { return [st](Bytes &x) { x[4] = (char)st; x.resize(st == 77 ? 8 : 6); }; };
	odd(kOdd, kWiFiErrAuth, "commit: failure", status(1)); odd(kOdd, 17, "commit: too many stations", status(17));
	odd(kOdd, 77, "commit: group refused", status(77)); odd(kOdd, 30, "commit: try later", status(30));
	odd(kOddConfirm, kWiFiErrAuth, "confirm: failure", status(1)); odd(kOddConfirm, 17, "confirm: too many attempts", status(17));
	odd(kOdd, 16, "group 20", [](Bytes &x) { x[6] = 20; }); odd(kOdd, 16, "group 0", [](Bytes &x) { x[6] = 0; });
	odd(kOdd, 16, "group 65535", [](Bytes &x) { x[6] = x[7] = (char)0xff; });
	odd(kOdd, 16, "scalar 0", [](Bytes &x) { x.replace(8, 32, Bytes(32, 0)); });
	odd(kOdd, 16, "scalar 1", [](Bytes &x) { x.replace(8, 32, Bytes(31, 0) + Bytes(1, 1)); });
	odd(kOdd, 16, "scalar = order", [r](Bytes &x) { x.replace(8, 32, r); });
	odd(kOdd, 16, "scalar all ones", [](Bytes &x) { x.replace(8, 32, Bytes(32, (char)0xff)); });
	odd(kOdd, 16, "a point off the curve", [](Bytes &x) { x[103] ^= 1; });
	odd(kOdd, 16, "the point 0, 0", [](Bytes &x) { x.replace(40, 64, Bytes(64, 0)); });
	odd(kOdd, 16, "half a commit", [](Bytes &x) { x.resize(60); });
	odd(kOddConfirm, kWiFiErrTimeout, "half a confirm", [](Bytes &x) { x.resize(20); });
	odd(kOddConfirm, kWiFiErrAuth, "a wrong confirm", [](Bytes &) {});
	for (int st = 0; st < 2; st++) {        /* the machine goes to sleep in the middle: powerOff() waits 6 s for the join to end */
		Wpa3 a(c, h, st ? kNoConfirm : kNoCommit); a.in(300, [&a] { a.b->up = false; }); int g = a.go();
		T(g == kWiFiErrNotUp && nowMs() - a.t0 < 1100 && !a.joined(), "sleep in the middle (%d): %d, %llu ms", st, g, (unsigned long long)(nowMs() - a.t0));
		a.clean("sleep in the middle"); a.b->up = true; a.how = 0; a.there = false; T(a.go() == kWiFiOK, "the join after the sleep");
	}
	{       /* and while the keys are made: the access point says nothing after the association */
		Wpa3 a(c, h, 0); a.mute = true; a.in(400, [&a] { a.b->up = false; }); int g = a.go();
		T(g == kWiFiErrNotUp && nowMs() - a.t0 < 1500 && !a.joined(), "sleep in the handshake: %d, %llu ms", g, (unsigned long long)(nowMs() - a.t0)); a.clean("sleep in the handshake");
	}
	for (int st = 0; st < 2; st++) {        /* it throws us out in the middle, before and after the commits */
		Wpa3 a(c, h, st ? kNoConfirm : kNoCommit); a.in(300, [&a] { a.clear(0xc0, kReason7); }); int g = a.go();
		T(g == (st ? (int)kWiFiErrAuth : 16) && nowMs() - a.t0 < 1000 && !a.joined(), "goodbye in the middle (%d): %d, %llu ms", st, g, (unsigned long long)(nowMs() - a.t0));
		a.clean("goodbye in the middle"); a.how = 0; a.there = false; T(a.go() == kWiFiOK, "the join after that");
	}
}

/* WPA2 beside WPA3 with one password. HOW: what goes wrong with WPA3; macOS may hear one result, and the network has to come up */
static void mixed(const FakeCard &c)
{
	struct { const char *what; int how; Net net; unsigned sae, assoc; bool wpa3; unsigned refuse; } const k[] = {
		{ "nothing wrong", 0, kOptional, 2, 1, true, 0 },
		{ "no answer to WPA3", kNoCommit, kOptional, 3, 1, false, 0 },
		{ "no answer, protection required", kNoCommit, kRequired, 3, 1, false, 0 },
		{ "the confirm is never answered", kNoConfirm, kOptional, 4, 1, false, 0 },
		{ "tokens without end", kTokens, kOptional, 3, 1, false, 0 },
		{ "WPA3 without protected management frames", 0, kPlain, 0, 1, false, 0 },
		{ "the association is refused after WPA3", 0, kOptional, 2, 2, false, 1 },
	};
	for (auto &m : k) {
		Wpa3 a(c, false, m.how, m.net, "correct horse", -1, false);
		a.both = true;
		if (m.how & kTokens) a.tokens = 100;
		if (m.refuse) { a.refuse = m.refuse; a.refuseSt = 43; }
		a.mixedAp();
		kitAllLog[0] = 0;
		int r = a.go();
		T(r == kWiFiOK && a.joined(), "%s: %d, %s", m.what, r, kitLastLog);
		T(a.sae >= m.sae && (m.sae || !a.sae) && a.count(0x00) == m.assoc, "%s: %u SAE frames, %u association requests", m.what, a.sae, a.count(0x00));
		WiFiLinkInfo li; a.b->getLinkInfo(&li);
		T(li.security == (m.wpa3 ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK), "%s: joined with %x", m.what, li.security);
		T(a.b->pmfOn() == (m.wpa3 || m.net == kRequired), "%s: protection %d", m.what, a.b->pmfOn());
		T(!a.cl.downs, "%s: macOS hears of a failure %u times", m.what, a.cl.downs);
		T(nowMs() - a.t0 < 13000, "%s: %llu ms", m.what, (unsigned long long)(nowMs() - a.t0));
		a.clean(m.what);
		/* the next join: WPA2 at once where WPA3 has failed, for ten minutes; then WPA3 has another chance */
		a.b->doDisconnect(3, true); a.sae = 0; a.there = false; a.how = 0; a.tokens = 0;
		T(a.go() == kWiFiOK && !!a.sae == m.wpa3, "%s: the next join has %u SAE frames", m.what, a.sae);
		a.b->doDisconnect(3, true); a.sae = 0; a.there = false;
		a.b->saeFails.at -= 600001;
		T(a.go() == kWiFiOK && !!a.sae == (m.net != kPlain), "%s: ten minutes later %u SAE frames", m.what, a.sae);
		T(!a.b->saeFails.points || m.net == kPlain, "%s: not forgotten after a success", m.what);
	}
	{       /* a wrong password is told as one, twice; the third time WPA2 has its say */
		Wpa3 a(c, false, kSay15, kOptional, "wrong horse", -1, false); a.both = true; a.mixedAp();
		for (int i = 0; i < 3; i++) {
			a.sae = 0; a.there = false;
			int r = a.go();
			T(i == 2 ? r == kWiFiOK && a.joined() : r == kWiFiErrAuth && a.cl.reason == 1 && a.cl.downs == 1u + i, "refused password %d: %d, reason %d, %u times", i, r, a.cl.reason, a.cl.downs);
		}
	}
	{       /* nothing works: one result, WPA3's reason */
		Wpa3 a(c, false, kNoCommit, kOptional, "correct horse", -1, false); a.both = true; a.dead = true; a.mixedAp();
		int r = a.go();
		T(r == 16 && a.cl.downs == 1 && a.cl.reason == 16 && !a.joined(), "nothing works: %d, reason %d, told %u times", r, a.cl.reason, a.cl.downs);
		T(nowMs() - a.t0 < 15000, "nothing works: %llu ms", (unsigned long long)(nowMs() - a.t0));
		/* a router that starts anew was silent, not bad at WPA3: when it is back, WPA3 at once */
		a.dead = false; a.how = 0; a.sae = 0; a.there = false; a.cl.downs = 0;
		r = a.go(); WiFiLinkInfo li; a.b->getLinkInfo(&li);
		T(r == kWiFiOK && li.security == kWiFiSecWPA3SAE, "the router is back: %d, joined with %x", r, li.security);
		a.clean("nothing works");
	}
	{       /* called off in the middle: no second try, and it isn't held against the network */
		Wpa3 a(c, false, kNoCommit, kOptional, "correct horse", -1, false); a.both = true; a.mixedAp();
		a.in(300, [&a] { a.b->post(EV_QUIT); });
		T(a.go() == kWiFiErrNotUp && nowMs() - a.t0 < 1000 && !a.count(0x00) && !a.b->saeFails.points, "quitting in between");
		a.clean("a mixed network, quit");
	}
	{       /* WPA3 alone: never in another way, however often it fails */
		Wpa3 a(c, false, kNoCommit, kRequired, "correct horse", -1, false);
		for (int i = 0; i < 4; i++) T(a.go() == 16 && !a.count(0x00) && a.b->linkState == kLinkDown, "WPA3 alone, try %d", i);
		a.how = 0; a.there = false;
		T(a.go() == kWiFiOK && a.b->pmfOn(), "WPA3 alone after failures: %s", kitLastLog);
	}
}

int main(int argc, char **argv)
{
	kitQuiet = !getenv("LOUD");
	for (auto &c : cardList(argc > 1 ? argv[1] : nullptr)) {
		card = c.name;
		for (int h = 0; h < 2; h++) {
			good(c, h, 0, kRequired, "a join"); good(c, h, 0, kOptional, "a mixed network"); good(c, h, kAtOnce, kRequired, "both frames at once");
			good(c, h, kLoseCommit, kRequired, "lost commits"); good(c, h, kLoseConfirm, kRequired, "lost confirms");
			good(c, h, kTokens, kRequired, "tokens"); good(c, h, kForged, kRequired, "forged frames"); good(c, h, kFlood, kRequired, "a flood");
			bad_(c, h, kNoCommit, 16, "no answer"); bad_(c, h, kNoConfirm, kWiFiErrTimeout, "no confirm");
			bad_(c, h, kSay15, kWiFiErrAuth, "a wrong password, told", "wrong horse"); bad_(c, h, 0, kWiFiErrAuth, "a wrong password", "wrong horse");
			bad_(c, h, kTokens, 76, "tokens without end"); bad_(c, h, 0, kWiFiErrInval, "no password", "");
			if (c.device == kCards[0].device) nonsense(c, h);    /* the same code for every card */
		}
		mixed(c);
		{ Wpa3 a(c, false, 0, kPlain); T(a.go() == kWiFiErrUnsupported && !a.count(0xb0), "SAE without protected management frames"); }
		{ Wpa3 a(c, false, 0); a.akm = 2; a.first = nullptr; WiFiJoinParams p; memset(&p, 0, sizeof p); a.join(); a.b->doDisconnect(3, true); unsigned n = a.count(0xb0);
		  memcpy(p.ssid, "net", 3); p.ssidLen = 3; p.security = kWiFiSecWPA3SAE; strlcpy(p.passphrase, "correct horse", sizeof p.passphrase);
		  T(a.b->doJoin(p) == kWiFiErrUnsupported && a.count(0xb0) == n, "SAE where it is not offered"); }
		for (int sw = 0; sw < 2; sw++) {        /* either switch at 0 turns it off */
			Ap::swName = sw ? "anxwifi_sae" : "anxwifi_pmf";
			Wpa3 a(c, false, 0, kRequired, "correct horse", 0, !sw);
			Ap::swName = "anxwifi_pmf";
			T(a.go() == kWiFiErrUnsupported && !a.count(0xb0), "switched off (%d)", sw);
			WiFiCapabilities q; a.b->getCapabilities(&q); T(!(q.securities & kWiFiSecWPA3SAE), "announced though switched off (%d)", sw);
		}
		{ Wpa3 a(c, false, 0); a.xe3 = B({ 244, 1, 0x20 }); T(a.go() == kWiFiErrAuth && !a.joined(), "the offer of hash-to-element was taken out of the beacon"); a.clean("downgrade"); }
		{ Wpa3 a(c, true, 0); a.xe3.clear(); T(a.go() == kWiFiErrAuth && !a.joined(), "message 3 has no such offer though the beacon had one"); a.clean("forged offer"); }
		{ Wpa3 a(c, false, kNoCommit); a.in(300, [&a] { a.b->post(EV_QUIT); }); T(a.go() == kWiFiErrNotUp && nowMs() - a.t0 < 1000, "quitting in between"); a.clean("quit"); }
		{ Wpa3 a(c, false, kNoCommit); a.in(300, [&a] { a.b->fwFailed("test"); }); int r = a.go(); T(r != kWiFiOK && nowMs() - a.t0 < 8000, "dead firmware: %d, %llu ms", r, (unsigned long long)(nowMs() - a.t0)); }
	}
	printf("test_sae_drv: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
