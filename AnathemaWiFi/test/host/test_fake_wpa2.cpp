/*
 * test_fake_wpa2.cpp: fake_wpa2.h alone, against published vectors (FIPS 180 and 197, RFC 2202, 3394 and 3610, the
 * IEEE 802.11 annex's PSK, PRF and CCMP vectors), then the authenticator against a few lines of a station.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "fake_wpa2.h"
#include <stdio.h>
#include <stdlib.h>

using namespace fw2;

static int faults = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "test_fake_wpa2:%d: FAIL %s\n", __LINE__, #c); faults++; } } while (0)

static Bytes hex(const char *s)
{
	Bytes b;
	int n = 0, v = 0;
	for (; *s; s++) {
		if (*s == ' ') continue;
		v = v * 16 + (*s <= '9' ? *s - '0' : (*s | 32) - 'a' + 10);
		if (++n == 2) { b.push_back(v); n = v = 0; }
	}
	return b;
}
static Bytes str(const char *s) { return Bytes(s, s + strlen(s)); }
static bool is(const uint8_t *p, const char *h) { Bytes b = hex(h); return !memcmp(p, b.data(), b.size()); }

static void vectors()
{
	uint8_t o[64];
	sha1((const uint8_t *)"abc", 3, o);
	CHECK(is(o, "a9993e364706816aba3e25717850c26c9cd0d89d"));

	Bytes k(20, 0x0b), d = str("Hi There");                                 /* RFC 2202 1, 2, 3, 6 */
	hmacSha1(k.data(), k.size(), d.data(), d.size(), o);
	CHECK(is(o, "b617318655057264e28bc0b6fb378c8ef146be00"));
	k = str("Jefe"); d = str("what do ya want for nothing?");
	hmacSha1(k.data(), k.size(), d.data(), d.size(), o);
	CHECK(is(o, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"));
	k.assign(20, 0xaa); d.assign(50, 0xdd);
	hmacSha1(k.data(), k.size(), d.data(), d.size(), o);
	CHECK(is(o, "125d7342b9ac11cd91a39af48aa17b4f63f175d3"));
	k.assign(80, 0xaa); d = str("Test Using Larger Than Block-Size Key - Hash Key First");
	hmacSha1(k.data(), k.size(), d.data(), d.size(), o);
	CHECK(is(o, "aa4ae5e15272d00e95705637ce8a3b55ed402112"));

	pbkdf2Sha1("password", "IEEE", 4096, o, 32);                            /* 802.11 passphrase mapping */
	CHECK(is(o, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e"));
	pbkdf2Sha1("ThisIsAPassword", "ThisIsASSID", 4096, o, 32);
	CHECK(is(o, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af"));

	k.assign(20, 0x0b);                                                     /* 802.11 PRF */
	prf(k.data(), k.size(), "prefix", str("Hi There"), o, 24);
	CHECK(is(o, "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606"));

	k = hex("000102030405060708090a0b0c0d0e0f");
	Bytes p = hex("00112233445566778899aabbccddeeff");                     /* FIPS 197 C.1 */
	Aes aes(k.data());
	aes.encrypt(p.data(), o);
	CHECK(is(o, "69c4e0d86a7b0430d8cdb78070b4c55a"));
	aes.decrypt(o, o);
	CHECK(!memcmp(o, p.data(), 16));

	Bytes w = keyWrap(k.data(), p), u;                                      /* RFC 3394 4.1 */
	CHECK(w == hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"));
	CHECK(keyUnwrap(k.data(), w, u) && u == p);
	w[3] ^= 1;
	CHECK(!keyUnwrap(k.data(), w, u));

	k = hex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf");                            /* RFC 3610 packet vector 1 */
	Bytes nonce = hex("00000003020100a0a1a2a3a4a5"), aad = hex("0001020304050607");
	p = hex("08090a0b0c0d0e0f101112131415161718191a1b1c1d1e");
	Bytes c = ccmEncrypt(k.data(), nonce.data(), aad, p.data(), p.size());
	CHECK(c == hex("588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0"));
	CHECK(ccmDecrypt(k.data(), nonce.data(), aad, c.data(), c.size(), u) && u == p);
	c[0] ^= 1;
	CHECK(!ccmDecrypt(k.data(), nonce.data(), aad, c.data(), c.size(), u));

	/* the 802.11 annex's CCMP vector: PN B5039776E70C, key index 0 */
	k = hex("c97c1f67ce371185514a8a19f2bdd52f");
	Bytes h = hex("0848c32c 0fd2e128a57c 5030f1844408 abaea5b8fcba 8033"),
	      body = hex("f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050");
	uint8_t iv[8];
	ccmpHeader(iv, 0xB5039776E70Cull, 0);
	CHECK(is(iv, "0ce70020769703b5"));
	CHECK(ccmpPn(iv) == 0xB5039776E70Cull);
	Bytes f = h;
	f.insert(f.end(), iv, iv + 8);
	f.insert(f.end(), body.begin(), body.end());
	Bytes air = ccmpSeal(k.data(), f.data(), f.size());
	Bytes exp = hex("f3d0a2fe9a3dbf2342a643e43246e80c3c04d019 7845ce0b16f97623");
	CHECK(air.size() == 24 + 8 + 28 && Bytes(air.begin() + 32, air.end()) == exp);
	CHECK(ccmpOpen(k.data(), air.data(), air.size(), u) && u == f);
	air[1] ^= 0x08;                                                         /* the retry bit is not covered */
	CHECK(ccmpOpen(k.data(), air.data(), air.size(), u));
	air[4] ^= 1;                                                            /* the addresses are */
	CHECK(!ccmpOpen(k.data(), air.data(), air.size(), u));
}

/* ---- the authenticator against a station ---- */
struct Rig {
	Authenticator a;
	std::vector<std::pair<Bytes, bool>> sent;
	std::vector<std::function<void()>> timers;
	int reason = 0;
	uint8_t bssid[6] = { 2, 1, 1, 1, 1, 1 }, sta[6] = { 2, 2, 2, 2, 2, 2 }, snonce[32] = { 7 }, pmk[32], ptk[48], gtk[16];
	Bytes rsne = Authenticator::apRsne();
	Rig()
	{
		pbkdf2Sha1("password", "IEEE", 4096, pmk, 32);
		a.send = [this](const Bytes &f, bool p) { sent.push_back({ f, p }); };
		a.later = [this](uint64_t, std::function<void()> fn) { timers.push_back(fn); };
		a.deauth = [this](int r) { reason = r; };
	}
	void start() { a.start("password", "IEEE", bssid, sta, rsne); }
	void timeout() { auto fn = timers.back(); timers.clear(); fn(); }
	void reply(uint32_t info, const Bytes &to, const uint8_t *nonce, const Bytes &data)
	{
		Bytes f(K_DATA, 0);
		f[0] = 1; f[1] = 3; f[3] = K_DATA - 4 + data.size(); f[4] = 2;
		f[K_INFO] = info >> 8; f[K_INFO + 1] = info;
		memcpy(&f[K_REPLAY], &to[K_REPLAY], 8);
		if (nonce) memcpy(&f[K_NONCE], nonce, 32);
		f[K_DATALEN + 1] = data.size();
		f.insert(f.end(), data.begin(), data.end());
		eapolMic(ptk, f.data(), f.size(), &f[K_MIC]);
		a.rx(f.data(), f.size());
	}
	void msg2()
	{
		Bytes m1 = sent.back().first;
		derivePtk(pmk, bssid, sta, &m1[K_NONCE], snonce, ptk);
		reply(0x010a, m1, snonce, rsne);
	}
	/* the GTK KDE out of the key data of message 3 or group message 1 */
	bool takeGtk(const Bytes &m)
	{
		uint8_t mic[16];
		eapolMic(ptk, m.data(), m.size(), mic);
		Bytes d;
		if (memcmp(mic, &m[K_MIC], 16) || !keyUnwrap(ptk + 16, Bytes(m.begin() + K_DATA, m.end()), d)) return false;
		for (size_t o = 0; o + 2 <= d.size() && o + 2 + d[o + 1] <= d.size(); o += 2 + d[o + 1])
			if (d[o] == 0xdd && d[o + 1] == 22 && d[o + 5] == 1) { memcpy(gtk, &d[o + 8], 16); return true; }
		return false;
	}
};

static void handshake()
{
	std::string why;
	Bytes r = Authenticator::apRsne();
	CHECK(Authenticator::checkRsne(r, why) == 0);
	CHECK(Authenticator::checkRsne(Bytes(), why) == 40);
	r[13] = 2;
	CHECK(Authenticator::checkRsne(r, why) == 42);

	Rig g;
	g.a.dropFirstMsg4 = true;
	g.start();
	CHECK(g.sent.size() == 1 && !g.sent[0].second);
	g.msg2();
	CHECK(g.a.state == Authenticator::WaitMsg4 && g.a.msg3Sent == 1);
	Bytes m3 = g.sent.back().first;
	CHECK(g.takeGtk(m3) && !memcmp(g.gtk, g.a.gtk, 16) && !memcmp(g.ptk, g.a.ptk, 48));
	g.reply(0x030a, m3, nullptr, Bytes());
	CHECK(g.a.state == Authenticator::WaitMsg4);
	g.timeout();
	CHECK(g.a.msg3Sent == 2 && g.sent.back().first[K_REPLAY + 7] != m3[K_REPLAY + 7]);
	g.reply(0x030a, g.sent.back().first, nullptr, Bytes());
	CHECK(g.a.state == Authenticator::Done);
	CHECK(g.a.rekeyGroup() && g.sent.back().second);
	CHECK(g.takeGtk(g.sent.back().first) && !memcmp(g.gtk, g.a.newGtk, 16));
	g.reply(0x0302, g.sent.back().first, nullptr, Bytes());
	CHECK(!g.a.groupPending && g.a.gtkId == 2 && !memcmp(g.gtk, g.a.gtk, 16));

	Rig bad;                                    /* wrong PMK: message 1 five times in all, then reason 15 */
	bad.a.wrongPmk = true;
	bad.start();
	for (int i = 0; i < 5; i++) { bad.msg2(); bad.timeout(); }
	CHECK(bad.a.msg1Sent == 5 && bad.a.micFailures == 5 && bad.reason == 15 && bad.a.state == Authenticator::Failed);
}

int main()
{
	vectors();
	handshake();
	if (faults) return 1;
	printf("test_fake_wpa2: all passed\n");
	return 0;
}
