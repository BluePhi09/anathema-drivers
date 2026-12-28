/*
 * An access point with WPA3, WPA2 and protected management frames for host tests, the same for every maker: whole 802.11 frames in and
 * out, the real exchange and the real 4-way handshake; and somebody who writes frames in its name. What carries the frames to the driver
 * and back is the test's (To, in()).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <unistd.h>
#include <functional>
#include <string>
#include <vector>
#include "../../src/crypto/crypto.h"
#include "../../src/crypto/cmac.h"
#include "../../src/crypto/ccmp.h"
#include "../../src/wpa/sae.h"
#include "../../src/wpa/pmf.h"
#include "../../src/wpa/wpa.h"

static int bad;
static const char *what = "";
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", what); printf(__VA_ARGS__); putchar('\n'); if (getenv("STOP")) { fflush(stdout); _exit(1); } } } while (0)

typedef std::string Bytes;
static Bytes B(std::initializer_list<int> l) { Bytes s; for (int i : l) s += (char)i; return s; }
enum Net { kPlain, kOptional, kRequired };
enum How { kAtOnce = 1, kNoCommit = 2, kNoConfirm = 4, kLoseCommit = 8, kLoseConfirm = 16, kTokens = 32, kForged = 64, kFlood = 128, kSay15 = 256,
	kOdd = 512, kOddConfirm = 1024 };
static const uint8_t kAll[6] = { 255, 255, 255, 255, 255, 255 };

#ifndef WPA3_CARD_OPENS
#define WPA3_CARD_OPENS true	/* false: a card that never opens protected management frames */
#endif
struct Ap {
	struct Sent { uint8_t sub; bool marked, open; Bytes body; uint64_t at; };       /* OPEN: it was protected and its MIC is right */
	struct Heard { Bytes f; bool dec; };
	uint8_t mac[6], us[6];
	std::function<void(const Bytes &, bool dec)> to;                                /* a frame on the air; DEC: the card has decrypted it */
	std::function<uint64_t()> now;
	Bytes ies;                                                                      /* the rest of its beacon */

	/* the network */
	Net net = kRequired;
	int akm = 8;                                                                    /* 8: WPA3, 2: WPA2 */
	bool both = false, h2e = false;                                                 /* ... and WPA2 beside it: the authentication decides */
	Bytes xe, xe3;                                                                  /* the RSN extension: in the beacon, in message 3 */
	const char *pass = "correct horse";
	/* its manners */
	int how = 0;
	std::function<void()> atAssoc;                                                  /* the exchange is over by then */
	bool dead = false, mute = false, answers = true;                                /* no WPA2 either; no word about keys; answers our questions */
	bool tokensForEver = false;
	bool cardOpens = WPA3_CARD_OPENS;                                                 /* protected management frames come decrypted by the card */
	unsigned refuse = 0, refuseSt = 30; Bytes refuseIes;
	std::function<void(Bytes &)> odd;
	bool withIgtk = true; int igtkLen = 16;
	/* what happened */
	std::vector<Sent> sent;
	std::vector<std::pair<uint64_t, std::function<void()>>> later;
	bool there = false, answered = false, up = false, wideOpen = false;
	unsigned sae = 0, lost = 0, tokens = 0, forgedPn = 0;
	uint8_t pmk[32], ptk[48], igtk[2][16];
	uint64_t pn = 0, ipn[2] = { 6, 0 }, theirs = 0;
	uint8_t replay = 0; unsigned kid = 0; uint16_t seq = 0;
	struct anx_sae s;

	void anew() { there = answered = up = false; sae = lost = tokens = 0; replay = 0; kid = 0; theirs = 0; later.clear(); }
	void setH2e(bool on) { h2e = on; xe = xe3 = on ? B({ 244, 1, 0x20 }) : Bytes(); }
	void in(unsigned ms, std::function<void()> f) { later.push_back({ now() + ms, f }); }
	void tick()
	{
		for (size_t i = 0; i < later.size(); i++)
			if (later[i].first && now() >= later[i].first) { later[i].first = 0; auto f = later[i].second; f(); }
	}

	/* ---- frames ---- */
	Bytes frame(uint8_t sub, const Bytes &body, const uint8_t *dst = nullptr, uint8_t fl = 0)
	{
		seq++;
		return B({ sub, fl, 0, 0 }) + Bytes((const char *)(dst ? dst : us), 6) + Bytes((const char *)mac, 6) + Bytes((const char *)mac, 6) +
		    B({ seq << 4 & 0xf0, seq >> 4 & 0xff }) + body;
	}
	void clear(uint8_t sub, const Bytes &body, const uint8_t *dst = nullptr) { to(frame(sub, body, dst), false); }
	/* DEC: the card opened it (it leaves the header and the MIC where they are) */
	Bytes sealed(uint8_t sub, const Bytes &body, uint64_t n, bool dec, const uint8_t *key = nullptr)
	{
		Bytes f = frame(sub, body);
		size_t len = f.size();
		f.resize(len + ANX_CCMP_MORE);
		T(anx_ccmp_mgmt_seal(key ? key : ptk + 32, n, (uint8_t *)&f[0], len) == f.size(), "seal");
		if (dec) f.replace(32, body.size(), body);
		return f;
	}
	void ours(uint8_t sub, const Bytes &body) { to(sealed(sub, body, ++pn, cardOpens), cardOpens); }        /* genuine: under the pairwise key */
	Bytes signedGroup(uint8_t sub, const Bytes &body, unsigned id, uint64_t n)
	{
		Bytes f = frame(sub, body, kAll) + B({ 76, 16, (int)id, 0, (int)n, (int)(n >> 8), 0, 0, 0, 0 }) + Bytes(8, 0);
		anx_bip_mic(igtk[(id - 4) & 1], (const uint8_t *)f.data(), f.size(), (uint8_t *)&f[f.size() - 8]);
		return f;
	}

	/* ---- WPA3's authentication ---- */
	void say(const uint8_t *p, size_t n) { clear(0xb0, Bytes((const char *)p, n)); }
	void confirm() { uint8_t f[ANX_SAE_FRAME_MAX]; size_t l = anx_sae_confirm_body(&s, f); T(l, "confirm"); say(f, l); }
	void auth(const uint8_t *q, uint32_t n)
	{
		uint8_t f[ANX_SAE_FRAME_MAX], r[64]; size_t l;
		sae++;
		T(n >= 40, "a short commit or confirm: %u", n);
		if (q[2] == 1) {
			T(q[4] == (h2e ? 126 : 0), "the form: status %u", q[4]);
			if (how & kNoCommit) return;
			if ((how & kLoseCommit) && lost++ < 2) return;
			if ((how & kTokens) && (tokens < 2 || tokensForEver)) {
				tokens++;
				clear(0xb0, B({ 3, 0, 1, 0, 76, 0, 19, 0 }) + (h2e ? B({ 255, 9, 93 }) : Bytes()) + Bytes(8, (char)tokens));
				return;
			}
			if (how & kTokens) T(n == 104u + 8 + (h2e ? 3 : 0) && q[h2e ? 107 : 8] == 2, "the token is not in the commit");
			if (there) return;
			there = true; answered = false;
			T(!anx_sae_start(&s, h2e, mac, us, (const uint8_t *)"net", 3, pass, strlen(pass)), "start");
			for (auto &x : r) x = (uint8_t)rand();
			r[0] = r[32] = 0x55;
			T(!anx_sae_commit(&s, r), "commit"); l = anx_sae_commit_body(&s, f);
			if (how & kOdd) { Bytes x((const char *)f, l); odd(x); clear(0xb0, x); there = false; return; }
			if (how & kForged) {                    /* somebody is faster, with nonsense and with our own frame */
				Bytes own((const char *)q, n); own[4] = f[4]; clear(0xb0, own);
				uint8_t x[104]; memcpy(x, f, 104); x[50] ^= 1; say(x, 104);
				clear(0xb0, B({ 0, 0, 2, 0, 0, 0 }));
			}
			if (how & kFlood) {
				for (int i = 0; i < 100; i++) clear(0xb0, Bytes(300, 3));
				Bytes c((const char *)f, l); in(100, [this, c] { clear(0xb0, c); });
			}
			Bytes in_((const char *)q, h2e ? 104 : n);      /* take the commit without the tokens */
			if (!h2e && n > 104) in_ = Bytes((const char *)q, 8) + Bytes((const char *)q + n - 96, 96);
			T(anx_sae_input(&s, (const uint8_t *)in_.data(), in_.size()) == ANX_SAE_SEND_CONFIRM, "our commit is not good");
			if (!(how & kFlood)) say(f, l);
			if (how & kAtOnce) confirm();
			return;
		}
		answered = true;
		if (how & kNoConfirm) return;
		if (how & kOddConfirm) { Bytes x = B({ 3, 0, 2, 0, 0, 0, 1, 0 }) + Bytes(32, 7); odd(x); clear(0xb0, x); return; }
		if ((how & kLoseConfirm) && lost++ < 2) return;
		if (anx_sae_input(&s, q, n) != ANX_SAE_DONE) {
			if (how & kSay15) clear(0xb0, B({ 3, 0, 2, 0, 15, 0 }));
			else confirm();
			return;
		}
		memcpy(pmk, s.pmk, 32);
		if (how & kForged) { clear(0xb0, B({ 3, 0, 2, 0, 0, 0, 1, 0 }) + Bytes(32, 7)); clear(0xb0, Bytes((const char *)q, n)); }
		if (!(how & kAtOnce)) { s.state = ANX_SAE_CONFIRMED; confirm(); }
	}

	/* ---- keys ---- */
	Bytes rsn()
	{
		Bytes r = B({ 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4 }) + (both ? B({ 2, 0, 0, 0x0f, 0xac, 2, 0, 0x0f, 0xac, 8 }) :
		    B({ 1, 0, 0, 0x0f, 0xac, akm })) + B({ net == kRequired ? 0xc0 : net ? 0x80 : 0, 0 });
		if (net) r += B({ 0, 0, 0, 0x0f, 0xac, 6 });
		return B({ 48, (int)r.size() }) + r;
	}
	static Bytes kde(int type, const Bytes &d) { return B({ 0xdd, (int)d.size() + 4, 0, 0x0f, 0xac, type }) + d; }
	Bytes groupKeys()
	{
		return kde(1, B({ 1 + (int)kid, 0 }) + Bytes(16, (char)(0x61 + kid))) + (pmf && withIgtk ?
		    kde(9, B({ 4 + (int)kid, 0, (int)ipn[kid], 0, 0, 0, 0, 0 }) + Bytes((char *)igtk[kid], (size_t)igtkLen)) : Bytes());
	}
	bool pmf = false;                               /* the station's association asked for it, and so do we */
	void eapol(uint16_t info, bool nonce, Bytes kd)
	{
		if (mute) return;
		uint8_t p[512] = { 2, 3 }, d[20];
		size_t n = 0;
		const bool three = akmNow == 8;
		if (!kd.empty()) {
			if (kd.size() % 8) kd += (char)0xdd;
			kd.resize((kd.size() + 7) & ~(size_t)7);
			aes_key_wrap_ctx c; aes_key_wrap_set_key(&c, ptk + 16, 16);
			aes_key_wrap(&c, (const uint8_t *)kd.data(), kd.size() / 8, p + 99);
			n = kd.size() + 8;
		}
		if (three) info &= ~7;
		p[3] = (uint8_t)(95 + n); p[4] = 2; p[5] = (uint8_t)(info >> 8); p[6] = (uint8_t)info; p[8] = 16; p[16] = ++replay;
		if (nonce) memset(p + 17, 0x33 + kid, 32);
		p[98] = (uint8_t)n;
		if ((info & 0x100) && three) {
			AES_CMAC_CTX h; AES_CMAC_Init(&h); AES_CMAC_SetKey(&h, ptk); AES_CMAC_Update(&h, p, (unsigned)(99 + n)); AES_CMAC_Final(p + 81, &h);
		} else if (info & 0x100) {
			HMAC_SHA1_CTX h; HMAC_SHA1_Init(&h, ptk, 16); HMAC_SHA1_Update(&h, p, (unsigned)(99 + n)); HMAC_SHA1_Final(d, &h);
			memcpy(p + 81, d, 16);
		}
		Bytes b = B({ 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e }) + Bytes((char *)p, 99 + n);
		if (!keyedUp) { to(frame(0x08, b, nullptr, 0x02), false); return; }
		pn++;                                   /* once there are keys the card gets it encrypted */
		to(frame(0x08, B({ (int)pn, (int)(pn >> 8), 0, 0x20, 0, 0, 0, 0 }) + b + Bytes(8, 0), nullptr, 0x42), true);
	}
	bool keyedUp = false; int akmNow = 2;
	void rekeyGroup() { kid ^= 1; eapol(0x1382, false, groupKeys()); }
	void rekeyPair() { up = false; eapol(0x008a, true, {}); }

	/* ---- a frame of the station. ENC: the card puts the pairwise key on it, and it is seen here before that ---- */
	void heard(const Bytes &whole, bool enc)
	{
		const uint8_t *f = (const uint8_t *)whole.data();
		const uint8_t sub = f[0];
		if ((sub & 0x0c) == 8) {
			const size_t h = (sub & 0x80 ? 26 : 24) + (f[1] & 0x40 && f[(sub & 0x80 ? 26 : 24) + 3] == 0x20 ? 8 : 0);
			if (whole.size() > h + 8) data(f + h, (uint32_t)(whole.size() - h), enc);
			return;
		}
		if (sub & 0x0c) return;
		Bytes w = whole;
		bool open = false;
		if (f[1] & 0x40) {
			uint64_t n = 0;
			T(w.size() > 40, "a protected frame of %zu bytes", w.size());
			if (w.size() <= 40) return;
			for (int i : { 7, 6, 5, 4, 1, 0 }) n = n << 8 | f[24 + i];
			open = !enc && anx_ccmp_mgmt_open(ptk + 32, (uint8_t *)&w[0], w.size());
			T(open, "a protected frame we cannot open (%02x)", sub);
			T(n > theirs, "packet number %llu after %llu", (unsigned long long)n, (unsigned long long)theirs);
			theirs = n;
			w = w.substr(0, 24) + w.substr(32, w.size() - 40);
		}
		const uint8_t *q = (const uint8_t *)w.data() + 24;
		const uint32_t n = (uint32_t)w.size() - 24;
		sent.push_back({ sub, (f[1] & 0x40) != 0, open, w.substr(24), now() });
		if (sub == 0xb0) {
			keyedUp = up = false;
			akmNow = q[0] == 3 ? 8 : 2;
			if (q[0] == 3) { auth(q, n); return; }
			if (dead) return;
			if (both || akm == 2) anx_wpa_pmk_from_passphrase(pmk, pass, (const uint8_t *)"net", 3);
			clear(0xb0, B({ 0, 0, 2, 0, 0, 0 }));
		} else if (sub == 0x00) {
			if (atAssoc) atAssoc();
			if (refuse) { refuse--; clear(0x10, B({ 0x11, 0, (int)refuseSt, 0, 0, 0 }) + refuseIes); return; }
			const size_t at = w.find(B({ 48, 26 }), 28), old = w.find(B({ 48, 20 }), 28);
			pmf = net && at != Bytes::npos && (w[at + 20] & 0x80);
			T(at != Bytes::npos || old != Bytes::npos, "no RSN element in the association request");
			T(net != kRequired || pmf, "the association does not ask for protected management frames");
			clear(0x10, B({ 0x11, 0, 0, 0, 5, 0xc0 }) + ies);
			pn = 0; eapol(0x008a, true, {});
		} else if (sub == 0xd0 && n >= 4 && q[0] == 8 && q[1] == 0 && open && answers) {
			ours(0xd0, B({ 8, 1, q[2], q[3] }));
		}
	}
	void data(const uint8_t *q, uint32_t n, bool enc)
	{
		if (n <= 8 + 99 || q[6] != 0x88 || q[7] != 0x8e || up) return;
		if (!q[8 + 98]) return;                                                 /* message 2 has data */
		uint8_t an[32], ctx[76];
		memset(an, 0x33 + kid, 32);
		const uint8_t *sn = q + 8 + 17;
		const bool low = memcmp(us, mac, 6) < 0, less = memcmp(sn, an, 32) < 0;
		memcpy(ctx, low ? us : mac, 6); memcpy(ctx + 6, low ? mac : us, 6);
		memcpy(ctx + 12, less ? sn : an, 32); memcpy(ctx + 44, less ? an : sn, 32);
		if (akmNow == 8) anx_kdf_sha256(pmk, 32, "Pairwise key expansion", ctx, 76, next, 48);
		else anx_wpa_prf(pmk, 32, (const uint8_t *)"Pairwise key expansion", 23 /* with its 0 */, ctx, 76, next, 48);
		up = true;
		/* message 3 goes out under the key before (if there is one), signed with the new one */
		memcpy(ptk, next, 48);
		eapol(0x13ca, true, rsn() + xe3 + groupKeys());
		keyedUp = true; pn = 0; theirs = 0;
	}
	uint8_t next[48];
	unsigned count(uint8_t sub) { unsigned n = 0; for (auto &x : sent) n += x.sub == sub; return n; }
	const Sent *last(uint8_t sub) { for (size_t i = sent.size(); i--;) if (sent[i].sub == sub) return &sent[i]; return nullptr; }
};
