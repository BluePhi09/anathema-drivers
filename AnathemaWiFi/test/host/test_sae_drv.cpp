/*
 * WPA3-Personal in the Intel driver (host test, the driver's own source): whole joins with both password elements, then
 * lost, repeated, late, forged and refused frames. Every join has to end in time and leave no password behind.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main pmf_main
#include "test_pmf_drv.cpp"
#undef main

enum { kAtOnce = 1, kNoCommit = 2, kNoConfirm = 4, kLoseCommit = 8, kLoseConfirm = 16, kTokens = 32, kForged = 64, kFlood = 128, kSay15 = 256 };
struct Wpa3 : Ap {
	struct anx_sae s; bool h2e; int how; const char *pass; bool there = false, answered = false; int lost = 0, tokens = 0; uint64_t t0 = 0;
	Wpa3(const FakeCard &c, bool h, int w, Net n = kRequired, const char *pw = "correct horse", int sw = 1, bool sw2 = true)
	    : Ap(((kitBootArg2 = sw2 ? "anxwifi_sae" : nullptr), c), n, sw), h2e(h), how(w), pass(pw)
	{
		akm = 8;
		if (h) xe = xe3 = B({ 244, 1, 0x20 });
		first = [this](uint8_t sub, const uint8_t *q, uint32_t n) { return sub == 0xb0 && auth(q, n); };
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

static void bad_(const FakeCard &c, bool h, int how, int want, const char *what, const char *pw = "correct horse")
{
	Wpa3 a(c, h, how);
	if (how & kTokens) a.tokens = 100;              /* without end */
	int r = a.go(pw);
	T(r == want && !a.joined(), "%s: %d, not %d (%s)", what, r, want, kitLastLog);
	T(nowMs() - a.t0 < 8000, "%s: %llu ms", what, (unsigned long long)(nowMs() - a.t0));
	T(a.count(0xb0) <= 6 && !a.count(0x00), "%s: %u authentication frames", what, a.count(0xb0));
	a.clean(what);
	a.how = 0; a.there = false;
	T(a.go() == kWiFiOK, "%s: the next join: %s", what, kitLastLog);
}

int main()
{
	kitQuiet = !getenv("LOUD");
	for (auto &c : kCards) {
		card = c.name;
		for (int h = 0; h < 2; h++) {
			good(c, h, 0, kRequired, "a join"); good(c, h, 0, kOptional, "a mixed network"); good(c, h, kAtOnce, kRequired, "both frames at once");
			good(c, h, kLoseCommit, kRequired, "lost commits"); good(c, h, kLoseConfirm, kRequired, "lost confirms");
			good(c, h, kTokens, kRequired, "tokens"); good(c, h, kForged, kRequired, "forged frames"); good(c, h, kFlood, kRequired, "a flood");
			bad_(c, h, kNoCommit, kWiFiErrTimeout, "no answer"); bad_(c, h, kNoConfirm, kWiFiErrTimeout, "no confirm");
			bad_(c, h, kSay15, kWiFiErrAuth, "a wrong password, told", "wrong horse"); bad_(c, h, 0, kWiFiErrAuth, "a wrong password", "wrong horse");
			bad_(c, h, kTokens, kWiFiErrAuth, "tokens without end"); bad_(c, h, 0, kWiFiErrInval, "no password", "");
		}
		{ Wpa3 a(c, false, 0, kPlain); T(a.go() == kWiFiErrUnsupported && !a.count(0xb0), "SAE without protected management frames"); }
		{ Wpa3 a(c, false, 0); a.akm = 2; a.first = nullptr; WiFiJoinParams p; memset(&p, 0, sizeof p); a.join(); a.b->doDisconnect(3, true); unsigned n = a.count(0xb0);
		  memcpy(p.ssid, "net", 3); p.ssidLen = 3; p.security = kWiFiSecWPA3SAE; strlcpy(p.passphrase, "correct horse", sizeof p.passphrase);
		  T(a.b->doJoin(p) == kWiFiErrUnsupported && a.count(0xb0) == n, "SAE where it is not offered"); }
		for (int sw = -1; sw < 2; sw++) {       /* only with both switches */
			Wpa3 a(c, false, 0, kRequired, "correct horse", sw, sw < 1);
			T(a.go() == kWiFiErrUnsupported && !a.count(0xb0), "without the switches (%d)", sw);
			WiFiCapabilities q; a.b->getCapabilities(&q); T(!(q.securities & kWiFiSecWPA3SAE), "announced without the switches (%d)", sw);
		}
		{ Wpa3 a(c, false, 0); a.xe3 = B({ 244, 1, 0x20 }); T(a.go() == kWiFiErrAuth && !a.joined(), "the offer of hash-to-element was taken out of the beacon"); a.clean("downgrade"); }
		{ Wpa3 a(c, true, 0); a.xe3.clear(); T(a.go() == kWiFiErrAuth && !a.joined(), "message 3 has no such offer though the beacon had one"); a.clean("forged offer"); }
		{ Wpa3 a(c, false, kNoCommit); a.in(300, [&a] { a.b->post(EV_QUIT); }); T(a.go() == kWiFiErrNotUp && nowMs() - a.t0 < 1000, "quitting in between"); a.clean("quit"); }
		{ Wpa3 a(c, false, kNoCommit); a.in(300, [&a] { a.b->fwFailed("test"); }); int r = a.go(); T(r != kWiFiOK && nowMs() - a.t0 < 8000, "dead firmware: %d, %llu ms", r, (unsigned long long)(nowMs() - a.t0)); }
	}
	printf("test_sae_drv: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
