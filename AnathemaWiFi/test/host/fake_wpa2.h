/*
 * fake_wpa2.h: what the fake access point and the fake card need for WPA2-PSK with CCMP: SHA-1, HMAC, PBKDF2, the
 * 802.11 PRF, AES-128, the RFC 3394 key wrap, CCM, the CCMP frame format and the authenticator side of the 4-way and
 * group key handshakes. Written from FIPS 180, FIPS 197, RFC 2104, 2898, 3394, 3610 and IEEE 802.11 (the AAD and nonce
 * also checked against OpenBSD's ieee80211_crypto_ccmp.c). Independent of the driver's crypto on purpose. Slow and not
 * constant time: tests only.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>

namespace fw2 {

typedef std::vector<uint8_t> Bytes;

/* ---- SHA-1, HMAC, PBKDF2, PRF ---- */
inline void sha1(const uint8_t *d, size_t n, uint8_t out[20])
{
	uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
	Bytes m(d, d + n);
	m.push_back(0x80);
	while (m.size() % 64 != 56) m.push_back(0);
	for (int i = 7; i >= 0; i--) m.push_back((uint8_t)((uint64_t)n * 8 >> (8 * i)));
	auto rol = [](uint32_t x, int s) { return (uint32_t)(x << s | x >> (32 - s)); };
	for (size_t o = 0; o < m.size(); o += 64) {
		uint32_t w[80];
		for (int i = 0; i < 16; i++)
			w[i] = (uint32_t)m[o + 4 * i] << 24 | m[o + 4 * i + 1] << 16 | m[o + 4 * i + 2] << 8 | m[o + 4 * i + 3];
		for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
		uint32_t a = h[0], b = h[1], c = h[2], x = h[3], e = h[4];
		for (int i = 0; i < 80; i++) {
			uint32_t f, k;
			if (i < 20) { f = (b & c) | (~b & x); k = 0x5a827999; }
			else if (i < 40) { f = b ^ c ^ x; k = 0x6ed9eba1; }
			else if (i < 60) { f = (b & c) | (b & x) | (c & x); k = 0x8f1bbcdc; }
			else { f = b ^ c ^ x; k = 0xca62c1d6; }
			uint32_t t = rol(a, 5) + f + e + k + w[i];
			e = x; x = c; c = rol(b, 30); b = a; a = t;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += x; h[4] += e;
	}
	for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

inline void hmacSha1(const uint8_t *key, size_t kn, const uint8_t *d, size_t n, uint8_t out[20])
{
	uint8_t k[64] = {}, in[20];
	if (kn > 64) sha1(key, kn, k); else if (kn) memcpy(k, key, kn);
	Bytes a(64), b(64);
	for (int i = 0; i < 64; i++) { a[i] = k[i] ^ 0x36; b[i] = k[i] ^ 0x5c; }
	a.insert(a.end(), d, d + n);
	sha1(a.data(), a.size(), in);
	b.insert(b.end(), in, in + 20);
	sha1(b.data(), b.size(), out);
}

inline void pbkdf2Sha1(const std::string &pass, const std::string &salt, int rounds, uint8_t *out, size_t n)
{
	for (uint32_t block = 1; n; block++) {
		Bytes s(salt.begin(), salt.end());
		for (int i = 3; i >= 0; i--) s.push_back((uint8_t)(block >> (8 * i)));
		uint8_t u[20], next[20], t[20];
		hmacSha1((const uint8_t *)pass.data(), pass.size(), s.data(), s.size(), u);
		memcpy(t, u, 20);
		for (int r = 1; r < rounds; r++) {
			hmacSha1((const uint8_t *)pass.data(), pass.size(), u, 20, next);
			memcpy(u, next, 20);
			for (int i = 0; i < 20; i++) t[i] ^= u[i];
		}
		size_t take = n < 20 ? n : 20;
		memcpy(out, t, take);
		out += take; n -= take;
	}
}

/* 802.11 PRF: HMAC-SHA1(K, label || 0 || data || counter), as many blocks as wanted */
inline void prf(const uint8_t *key, size_t kn, const std::string &label, const Bytes &data, uint8_t *out, size_t n)
{
	for (int i = 0; n; i++) {
		Bytes m(label.begin(), label.end());
		m.push_back(0);
		m.insert(m.end(), data.begin(), data.end());
		m.push_back((uint8_t)i);
		uint8_t h[20];
		hmacSha1(key, kn, m.data(), m.size(), h);
		size_t take = n < 20 ? n : 20;
		memcpy(out, h, take);
		out += take; n -= take;
	}
}

/* ---- AES-128 ---- */
struct Aes {
	uint8_t rk[176], sbox[256], inv[256];

	static uint8_t xt(uint8_t x) { return (uint8_t)(x << 1 ^ (x >> 7) * 0x1b); }
	static uint8_t mul(uint8_t a, uint8_t b) { uint8_t r = 0; for (; b; b >>= 1, a = xt(a)) if (b & 1) r ^= a; return r; }

	explicit Aes(const uint8_t key[16])
	{
		/* the S-box from its definition: inverse in GF(2^8), then the affine map */
		for (int i = 0; i < 256; i++) {
			uint8_t q = 0;
			for (int j = 1; j < 256 && i; j++)
				if (mul((uint8_t)i, (uint8_t)j) == 1) { q = (uint8_t)j; break; }
			uint8_t s = q;
			for (int r = 1; r < 5; r++) s ^= (uint8_t)(q << r | q >> (8 - r));
			sbox[i] = s ^ 0x63;
			inv[sbox[i]] = (uint8_t)i;
		}
		memcpy(rk, key, 16);
		uint8_t rcon = 1;
		for (int i = 16; i < 176; i += 4) {
			uint8_t t[4] = { rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1] };
			if (i % 16 == 0) {
				uint8_t a = t[0];
				t[0] = sbox[t[1]] ^ rcon; t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[a];
				rcon = xt(rcon);
			}
			for (int j = 0; j < 4; j++) rk[i + j] = rk[i - 16 + j] ^ t[j];
		}
	}
	void addKey(uint8_t *s, int round) const { for (int i = 0; i < 16; i++) s[i] ^= rk[16 * round + i]; }
	void encrypt(const uint8_t *in, uint8_t *out) const
	{
		uint8_t s[16], t[16];
		memcpy(s, in, 16);
		addKey(s, 0);
		for (int r = 1; r <= 10; r++) {
			for (int c = 0; c < 4; c++)
				for (int row = 0; row < 4; row++) t[4 * c + row] = sbox[s[4 * ((c + row) % 4) + row]];
			if (r < 10)
				for (int c = 0; c < 4; c++) {
					uint8_t *a = &t[4 * c], a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
					a[0] = xt(a0) ^ xt(a1) ^ a1 ^ a2 ^ a3; a[1] = a0 ^ xt(a1) ^ xt(a2) ^ a2 ^ a3;
					a[2] = a0 ^ a1 ^ xt(a2) ^ xt(a3) ^ a3; a[3] = xt(a0) ^ a0 ^ a1 ^ a2 ^ xt(a3);
				}
			memcpy(s, t, 16);
			addKey(s, r);
		}
		memcpy(out, s, 16);
	}
	void decrypt(const uint8_t *in, uint8_t *out) const
	{
		uint8_t s[16], t[16];
		memcpy(s, in, 16);
		for (int r = 10; r >= 1; r--) {
			addKey(s, r);
			if (r < 10)
				for (int c = 0; c < 4; c++) {
					uint8_t *a = &s[4 * c], a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
					a[0] = mul(a0, 14) ^ mul(a1, 11) ^ mul(a2, 13) ^ mul(a3, 9);
					a[1] = mul(a0, 9) ^ mul(a1, 14) ^ mul(a2, 11) ^ mul(a3, 13);
					a[2] = mul(a0, 13) ^ mul(a1, 9) ^ mul(a2, 14) ^ mul(a3, 11);
					a[3] = mul(a0, 11) ^ mul(a1, 13) ^ mul(a2, 9) ^ mul(a3, 14);
				}
			for (int c = 0; c < 4; c++)
				for (int row = 0; row < 4; row++) t[4 * ((c + row) % 4) + row] = inv[s[4 * c + row]];
			memcpy(s, t, 16);
		}
		addKey(s, 0);
		memcpy(out, s, 16);
	}
};

/* ---- RFC 3394 ---- */
inline Bytes keyWrap(const uint8_t kek[16], const Bytes &p)
{
	Aes aes(kek);
	size_t n = p.size() / 8;
	Bytes c(8, 0xa6);
	c.insert(c.end(), p.begin(), p.end());
	for (int j = 0; j < 6; j++)
		for (size_t i = 1; i <= n; i++) {
			uint8_t b[16];
			memcpy(b, &c[0], 8); memcpy(b + 8, &c[8 * i], 8);
			aes.encrypt(b, b);
			uint64_t t = n * j + i;
			for (int k = 0; k < 8; k++) c[k] = b[k] ^ (uint8_t)(t >> (56 - 8 * k));
			memcpy(&c[8 * i], b + 8, 8);
		}
	return c;
}

inline bool keyUnwrap(const uint8_t kek[16], const Bytes &c, Bytes &p)
{
	if (c.size() < 24 || c.size() % 8) return false;
	Aes aes(kek);
	size_t n = c.size() / 8 - 1;
	Bytes r = c;
	for (int j = 5; j >= 0; j--)
		for (size_t i = n; i >= 1; i--) {
			uint8_t b[16];
			uint64_t t = n * j + i;
			for (int k = 0; k < 8; k++) b[k] = r[k] ^ (uint8_t)(t >> (56 - 8 * k));
			memcpy(b + 8, &r[8 * i], 8);
			aes.decrypt(b, b);
			memcpy(&r[0], b, 8); memcpy(&r[8 * i], b + 8, 8);
		}
	for (int k = 0; k < 8; k++)
		if (r[k] != 0xa6) return false;
	p.assign(r.begin() + 8, r.end());
	return true;
}

/* ---- CCM with a 13 byte nonce and an 8 byte tag (RFC 3610, L = 2) ---- */
inline void ccmCtr(const Aes &aes, const uint8_t nonce[13], uint8_t *d, size_t n, uint8_t s0[16])
{
	uint8_t a[16] = { 1 }, s[16];
	memcpy(a + 1, nonce, 13);
	aes.encrypt(a, s0);
	for (size_t i = 0; i < n; i++) {
		if (i % 16 == 0) { size_t c = i / 16 + 1; a[14] = (uint8_t)(c >> 8); a[15] = (uint8_t)c; aes.encrypt(a, s); }
		d[i] ^= s[i % 16];
	}
}

inline void ccmMac(const Aes &aes, const uint8_t nonce[13], const Bytes &aad, const uint8_t *d, size_t n, uint8_t x[16])
{
	uint8_t b[16] = { (uint8_t)((aad.empty() ? 0 : 0x40) | 3 << 3 | 1) };
	memcpy(b + 1, nonce, 13);
	b[14] = (uint8_t)(n >> 8); b[15] = (uint8_t)n;
	aes.encrypt(b, x);
	auto blocks = [&](const uint8_t *p, size_t len) {
		for (size_t i = 0; i < len; i += 16) {
			for (size_t j = 0; j < 16 && i + j < len; j++) x[j] ^= p[i + j];
			aes.encrypt(x, x);
		}
	};
	if (!aad.empty()) {
		Bytes a = { (uint8_t)(aad.size() >> 8), (uint8_t)aad.size() };
		a.insert(a.end(), aad.begin(), aad.end());
		blocks(a.data(), a.size());
	}
	blocks(d, n);
}

/* plaintext -> ciphertext followed by the tag */
inline Bytes ccmEncrypt(const uint8_t key[16], const uint8_t nonce[13], const Bytes &aad, const uint8_t *d, size_t n)
{
	Aes aes(key);
	uint8_t x[16], s0[16];
	ccmMac(aes, nonce, aad, d, n, x);
	Bytes c(d, d + n);
	ccmCtr(aes, nonce, c.data(), n, s0);
	for (int i = 0; i < 8; i++) c.push_back(x[i] ^ s0[i]);
	return c;
}

inline bool ccmDecrypt(const uint8_t key[16], const uint8_t nonce[13], const Bytes &aad, const uint8_t *c, size_t n, Bytes &p)
{
	if (n < 8) return false;
	Aes aes(key);
	uint8_t x[16], s0[16];
	p.assign(c, c + n - 8);
	ccmCtr(aes, nonce, p.data(), p.size(), s0);
	ccmMac(aes, nonce, aad, p.data(), p.size(), x);
	uint8_t diff = 0;
	for (int i = 0; i < 8; i++) diff |= c[n - 8 + i] ^ x[i] ^ s0[i];
	return !diff;
}

/* ---- CCMP on a data frame: header, 8 byte CCMP header, body, 8 byte MIC ---- */
inline size_t dataHdrLen(const uint8_t *f)
{
	return 24 + ((f[1] & 3) == 3 ? 6 : 0) + ((f[0] & 0x8c) == 0x88 ? 2 : 0);
}
inline void ccmpHeader(uint8_t iv[8], uint64_t pn, int keyid)
{
	iv[0] = (uint8_t)pn; iv[1] = (uint8_t)(pn >> 8); iv[2] = 0; iv[3] = (uint8_t)(0x20 | keyid << 6);
	for (int i = 0; i < 4; i++) iv[4 + i] = (uint8_t)(pn >> (16 + 8 * i));
}
inline uint64_t ccmpPn(const uint8_t *iv)
{
	return (uint64_t)iv[0] | (uint64_t)iv[1] << 8 | (uint64_t)iv[4] << 16 | (uint64_t)iv[5] << 24 |
	       (uint64_t)iv[6] << 32 | (uint64_t)iv[7] << 40;
}
inline void ccmpAadNonce(const uint8_t *h, uint64_t pn, Bytes &aad, uint8_t nonce[13])
{
	bool qos = (h[0] & 0x8c) == 0x88, a4 = (h[1] & 3) == 3, data = (h[0] & 0x0c) == 0x08;
	uint8_t tid = qos ? h[a4 ? 30 : 24] & 0x0f : 0;
	aad.clear();
	aad.push_back(data ? h[0] & ~0x70 : h[0]);
	aad.push_back((uint8_t)((h[1] & ~(0x38 | (qos ? 0x80 : 0))) | 0x40));
	aad.insert(aad.end(), h + 4, h + 22);
	aad.push_back(h[22] & 0x0f); aad.push_back(0);
	if (a4) aad.insert(aad.end(), h + 24, h + 30);
	if (qos) { aad.push_back(tid); aad.push_back(0); }
	nonce[0] = (uint8_t)(tid | ((h[0] & 0x0c) == 0 ? 0x10 : 0));
	memcpy(nonce + 1, h + 10, 6);
	for (int i = 0; i < 6; i++) nonce[7 + i] = (uint8_t)(pn >> (40 - 8 * i));
}

/* header + CCMP header + plaintext -> the frame as it goes on the air (the body encrypted, the MIC behind it) */
inline Bytes ccmpSeal(const uint8_t tk[16], const uint8_t *f, size_t n)
{
	size_t h = dataHdrLen(f);
	uint64_t pn = ccmpPn(f + h);
	Bytes aad;
	uint8_t nonce[13];
	ccmpAadNonce(f, pn, aad, nonce);
	Bytes c = ccmEncrypt(tk, nonce, aad, f + h + 8, n - h - 8);
	Bytes out(f, f + h + 8);
	out.insert(out.end(), c.begin(), c.end());
	return out;
}
/* the air frame -> header + CCMP header + plaintext; false if it is too short, has no ExtIV or the MIC is wrong */
inline bool ccmpOpen(const uint8_t tk[16], const uint8_t *f, size_t n, Bytes &out)
{
	size_t h = n >= 2 ? dataHdrLen(f) : 0;
	if (!h || n < h + 16 || !(f[h + 3] & 0x20)) return false;
	uint64_t pn = ccmpPn(f + h);
	Bytes aad, p;
	uint8_t nonce[13];
	ccmpAadNonce(f, pn, aad, nonce);
	if (!ccmDecrypt(tk, nonce, aad, f + h + 8, n - h - 8, p)) return false;
	out.assign(f, f + h + 8);
	out.insert(out.end(), p.begin(), p.end());
	return true;
}

/* ---- the authenticator ---- */
/* EAPOL-Key frame offsets, the 802.1X header included */
enum { K_INFO = 5, K_KEYLEN = 7, K_REPLAY = 9, K_NONCE = 17, K_IV = 49, K_RSC = 65, K_MIC = 81, K_DATALEN = 97, K_DATA = 99 };
enum { KI_PAIRWISE = 0x0008, KI_INSTALL = 0x0040, KI_ACK = 0x0080, KI_MIC = 0x0100, KI_SECURE = 0x0200,
	KI_ERROR = 0x0400, KI_REQUEST = 0x0800, KI_ENCRYPTED = 0x1000 };

inline void eapolMic(const uint8_t kck[16], const uint8_t *f, size_t n, uint8_t out[16])
{
	Bytes c(f, f + n);
	memset(&c[K_MIC], 0, 16);
	uint8_t h[20];
	hmacSha1(kck, 16, c.data(), c.size(), h);
	memcpy(out, h, 16);
}

/* PTK = KCK(16) KEK(16) TK(16) */
inline void derivePtk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6], const uint8_t anonce[32],
	const uint8_t snonce[32], uint8_t ptk[48])
{
	Bytes d;
	const uint8_t *lo = memcmp(aa, spa, 6) < 0 ? aa : spa, *hi = lo == aa ? spa : aa;
	d.insert(d.end(), lo, lo + 6); d.insert(d.end(), hi, hi + 6);
	lo = memcmp(anonce, snonce, 32) < 0 ? anonce : snonce; hi = lo == anonce ? snonce : anonce;
	d.insert(d.end(), lo, lo + 32); d.insert(d.end(), hi, hi + 32);
	prf(pmk, 32, "Pairwise key expansion", d, ptk, 48);
}

/*
 * One station's handshake. The owner gives `send` (an EAPOL frame to put on the air, protected or not), `later` (a
 * timer) and `deauth`, calls start() after association and rx() for every EAPOL frame of the station.
 */
struct Authenticator {
	enum State { Idle, WaitMsg2, WaitMsg4, Done, Failed };

	/* ---- switches of the test (kept over reset) ---- */
	bool wrongPmk = false;          /* the AP has another PMK: message 2's MIC fails */
	bool dropFirstMsg4 = false;     /* the first good message 4 is lost (once; the flag clears itself) */
	bool doubleMsg1 = false;        /* message 1 twice, the second with a new replay counter */
	bool resendMsg3 = false;        /* once, after the handshake: message 3 again (key reinstallation; clears itself) */
	bool resendMsg3Plain = false;   /* that one unprotected instead of under the PTK */
	uint64_t retryUs = 1000000;     /* GUESS: how long an AP waits for an answer */
	int maxRetries = 4;             /* retransmissions of message 1, 3 or group message 1 */

	/* ---- what happened (counters kept over reset) ---- */
	State state = Idle;
	bool groupPending = false;      /* group message 1 sent, no answer yet */
	int msg1Sent = 0, msg2Seen = 0, msg3Sent = 0, msg4Seen = 0, group1Sent = 0, group2Seen = 0;
	int micFailures = 0, staleReplies = 0, deauths = 0, handshakes = 0;
	std::string why;                /* the last thing the AP didn't like */

	/* ---- keys ---- */
	uint8_t pmk[32] = {}, aa[6] = {}, spa[6] = {}, anonce[32] = {}, ptk[48] = {}, gtk[16] = {}, newGtk[16] = {};
	int gtkId = 1;
	bool ptkValid = false;          /* message 2 was good: the AP knows the TK */
	uint64_t txPn = 0, rxPn = 0, gtkTxPn = 0;
	Bytes rsne;                     /* the station's, whole element, from its association request */

	std::function<void(const Bytes &, bool protect)> send;
	std::function<void(uint64_t us, std::function<void()>)> later;
	std::function<void(int reason)> deauth;

	const uint8_t *tk() const { return ptk + 32; }

	void reset() { state = Idle; groupPending = false; ptkValid = false; epoch++; txPn = rxPn = 0; }

	/* the AP's RSN element: CCMP group and pairwise, PSK */
	static Bytes apRsne()
	{
		return { 48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0, 0 };
	}

	/* the status code for a station's association request; rsn is its whole RSN element or empty */
	static int checkRsne(const Bytes &rsn, std::string &why)
	{
		static const uint8_t ccmp[4] = { 0, 0x0f, 0xac, 4 }, psk[4] = { 0, 0x0f, 0xac, 2 };
		auto bad = [&](int code, const char *s) { why = s; return code; };
		if (rsn.empty()) return bad(40, "no RSN element");
		if (rsn.size() < 4) return bad(40, "RSN element too short");
		if (rsn[2] != 1 || rsn[3] != 0) return bad(44, "RSN version is not 1");
		if (rsn.size() < 20) return bad(40, "RSN element lacks group, pairwise or AKM suite");
		if (memcmp(&rsn[4], ccmp, 4)) return bad(41, "group cipher is not CCMP");
		if (rsn[8] != 1 || rsn[9]) return bad(42, "not exactly one pairwise suite");
		if (memcmp(&rsn[10], ccmp, 4)) return bad(42, "pairwise cipher is not CCMP");
		if (rsn[14] != 1 || rsn[15]) return bad(43, "not exactly one AKM suite");
		if (memcmp(&rsn[16], psk, 4)) return bad(43, "AKM is not PSK");
		if (rsn.size() == 21) return bad(40, "RSN capabilities cut off");
		if (rsn.size() >= 22 && (rsn[20] & 0x40)) return bad(31, "station requires management frame protection");
		return 0;
	}

	void start(const std::string &pass, const std::string &ssid, const uint8_t bssid[6], const uint8_t sta[6], const Bytes &staRsne)
	{
		reset();
		why.clear();
		memcpy(aa, bssid, 6); memcpy(spa, sta, 6);
		rsne = staRsne;
		pbkdf2Sha1(pass, ssid, 4096, pmk, 32);
		if (wrongPmk) pmk[0] ^= 1;
		random(anonce, 32);
		random(gtk, 16);
		gtkId = 1; gtkTxPn = 0;
		state = WaitMsg2; tries = 0;
		sendMsg1();
		if (doubleMsg1) sendMsg1();
		arm();
	}

	bool rekeyGroup()
	{
		if (state != Done || groupPending) return false;
		random(newGtk, 16);
		groupPending = true; tries = 0;
		sendGroup1();
		arm();
		return true;
	}

	/* an EAPOL frame (802.1X header first) from the station */
	void rx(const uint8_t *f, size_t n)
	{
		if (n < 4 || f[1] != 3) { why = "EAPOL frame that is no EAPOL-Key"; return; }
		size_t body = f[2] << 8 | f[3];
		if (n < K_DATA || body + 4 > n || body < K_DATA - 4 || f[4] != 2) { why = "malformed EAPOL-Key frame"; return; }
		n = body + 4;
		uint32_t info = f[K_INFO] << 8 | f[K_INFO + 1], dlen = f[K_DATALEN] << 8 | f[K_DATALEN + 1];
		uint64_t rc = 0;
		for (int i = 0; i < 8; i++) rc = rc << 8 | f[K_REPLAY + i];
		if (K_DATA + dlen > n) { why = "EAPOL key data past the frame"; return; }
		if ((info & 7) != 2) { why = "EAPOL-Key descriptor version is not 2"; return; }
		if ((info & (KI_ACK | KI_INSTALL | KI_ERROR | KI_REQUEST | KI_ENCRYPTED)) || !(info & KI_MIC)) {
			why = "EAPOL-Key information bits wrong for a station's answer";
			return;
		}
		uint8_t mic[16];
		if (!(info & KI_PAIRWISE)) {
			group2Seen++;
			if (!groupPending || rc != replay || !(info & KI_SECURE)) { staleReplies++; return; }
			eapolMic(ptk, f, n, mic);
			if (memcmp(mic, f + K_MIC, 16)) { micFailures++; why = "group message 2 MIC"; return; }
			memcpy(gtk, newGtk, 16); gtkId = 3 - gtkId; gtkTxPn = 0;
			groupPending = false; epoch++;
		} else if (!(info & KI_SECURE)) {
			msg2Seen++;
			if (state != WaitMsg2 || rc != replay) { staleReplies++; return; }
			uint8_t t[48];
			derivePtk(pmk, aa, spa, anonce, f + K_NONCE, t);
			eapolMic(t, f, n, mic);
			if (memcmp(mic, f + K_MIC, 16)) { micFailures++; why = "message 2 MIC"; return; }
			if (Bytes(f + K_DATA, f + K_DATA + dlen) != rsne) {
				why = "message 2's RSN element differs from the association request's";
				fail(17);
				return;
			}
			memcpy(ptk, t, 48);
			ptkValid = true; txPn = rxPn = 0;
			state = WaitMsg4; tries = 0;
			sendMsg3(false);
			arm();
		} else {
			msg4Seen++;
			if ((state != WaitMsg4 && state != Done) || rc != msg3Replay) { staleReplies++; return; }
			eapolMic(ptk, f, n, mic);
			if (memcmp(mic, f + K_MIC, 16)) { micFailures++; why = "message 4 MIC"; return; }
			if (state == Done) return;
			if (dropFirstMsg4) { dropFirstMsg4 = false; return; }
			state = Done; handshakes++; epoch++;
			if (resendMsg3) {
				resendMsg3 = false;
				int e = epoch;
				later(5000, [this, e] { if (e == epoch) sendMsg3(!resendMsg3Plain); });
			}
		}
	}

private:
	uint64_t replay = 0, msg3Replay = ~0ull;
	int epoch = 0, tries = 0;
	uint32_t seed = 0;

	/* reproducible "random" bytes */
	void random(uint8_t *p, size_t n)
	{
		while (n) {
			uint8_t h[20];
			seed++;
			sha1((const uint8_t *)&seed, sizeof seed, h);
			size_t take = n < 20 ? n : 20;
			memcpy(p, h, take);
			p += take; n -= take;
		}
	}

	void arm()
	{
		int e = ++epoch;
		later(retryUs, [this, e] {
			if (e != epoch) return;
			if (tries++ >= maxRetries) {
				why = groupPending ? "no answer to group message 1" : state == WaitMsg2 ? "no good message 2" : "no good message 4";
				fail(groupPending ? 16 : 15);
				return;
			}
			if (groupPending) sendGroup1(); else if (state == WaitMsg2) sendMsg1(); else sendMsg3(false);
			arm();
		});
	}

	void fail(int reason)
	{
		state = Failed; groupPending = false; ptkValid = false; epoch++; deauths++;
		deauth(reason);
	}

	Bytes keyFrame(uint32_t info, const uint8_t *nonce, uint64_t rsc, const Bytes &data, bool mic)
	{
		Bytes f(K_DATA, 0);
		f[0] = 2; f[1] = 3;
		f[2] = (uint8_t)((f.size() - 4 + data.size()) >> 8); f[3] = (uint8_t)(f.size() - 4 + data.size());
		f[4] = 2;
		f[K_INFO] = (uint8_t)(info >> 8); f[K_INFO + 1] = (uint8_t)info;
		f[K_KEYLEN + 1] = 16;
		replay++;
		for (int i = 0; i < 8; i++) f[K_REPLAY + i] = (uint8_t)(replay >> (56 - 8 * i));
		if (nonce) memcpy(&f[K_NONCE], nonce, 32);
		for (int i = 0; i < 6; i++) f[K_RSC + i] = (uint8_t)(rsc >> (8 * i));
		f[K_DATALEN] = (uint8_t)(data.size() >> 8); f[K_DATALEN + 1] = (uint8_t)data.size();
		f.insert(f.end(), data.begin(), data.end());
		if (mic) eapolMic(ptk, f.data(), f.size(), &f[K_MIC]);
		return f;
	}

	Bytes wrapped(Bytes d, const uint8_t *key, int id)
	{
		uint8_t kde[8] = { 0xdd, 22, 0x00, 0x0f, 0xac, 1, (uint8_t)id, 0 };
		d.insert(d.end(), kde, kde + 8);
		d.insert(d.end(), key, key + 16);
		if (d.size() % 8 || d.size() < 16) {
			d.push_back(0xdd);
			while (d.size() % 8 || d.size() < 16) d.push_back(0);
		}
		return keyWrap(ptk + 16, d);
	}

	void sendMsg1()
	{
		msg1Sent++;
		send(keyFrame(2 | KI_PAIRWISE | KI_ACK, anonce, 0, Bytes(), false), false);
	}
	void sendMsg3(bool protect)
	{
		msg3Sent++;
		Bytes f = keyFrame(2 | KI_PAIRWISE | KI_INSTALL | KI_ACK | KI_MIC | KI_SECURE | KI_ENCRYPTED, anonce, gtkTxPn,
			wrapped(apRsne(), gtk, gtkId), true);
		msg3Replay = replay;
		send(f, protect);
	}
	void sendGroup1()
	{
		group1Sent++;
		send(keyFrame(2 | KI_ACK | KI_MIC | KI_SECURE | KI_ENCRYPTED, nullptr, 0, wrapped(Bytes(), newGtk, 3 - gtkId), true), true);
	}
};

} /* namespace fw2 */
