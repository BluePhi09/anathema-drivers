/* host test: protected management frames (src/wpa/pmf.c) and the IGTK from the 4-way and group key handshakes (wpa.c)
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/crypto/crypto.h"
#include "../src/crypto/cmac.h"
#include "../src/wpa/pmf.h"
#include "../src/wpa/wpa.h"

static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "ok  " : "FAIL", what); fails += !ok_; } while (0)

static const uint8_t own[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 }, bss[6] = { 2, 0, 0, 0, 0, 0 };
static const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 };
/* IEEE 802.11-2012 M.9.1: the IGTK, key id 4, packet number 4, a broadcast deauthentication with reason 2 */
static const uint8_t igtk[16] = { 0x4e, 0xa9, 0x54, 0x3e, 0x09, 0xcf, 0x2b, 0x1e, 0xca, 0x66, 0xff, 0xc5, 0x8b, 0xde, 0xcb, 0xcf };

static size_t frame(uint8_t *f, uint8_t sub, const uint8_t *to, const uint8_t *body, size_t n)
{
	memset(f, 0, 24);
	f[0] = sub; memcpy(f + 4, to, 6); memcpy(f + 10, bss, 6); memcpy(f + 16, bss, 6); f[22] = 0x90;
	memcpy(f + 24, body, n);
	return 24 + n;
}
static size_t bip(uint8_t *f, size_t n, const uint8_t *key, unsigned kid, uint64_t ipn)
{
	uint8_t *e = f + n;
	e[0] = 76; e[1] = 16; e[2] = (uint8_t)kid; e[3] = (uint8_t)(kid >> 8);
	for (int i = 0; i < 6; i++) e[4 + i] = (uint8_t)(ipn >> (8 * i));
	anx_bip_mic(key, f, n + 18, e + 10);
	return n + 18;
}
static enum anx_pmf_verdict rx(struct anx_pmf *p, const uint8_t *f, size_t n, int dec, uint64_t now, uint8_t out[4])
{ return anx_pmf_rx(p, f, &n, dec, now, 0x1234, out); }

static void cmac(void)          /* RFC 4493 section 4 */
{
	static const uint8_t k[16] = { 0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c };
	static const uint8_t m[64] = { 0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
		0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
		0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
		0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10 };
	static const struct { size_t n; uint8_t t[16]; } v[4] = {
		{ 0, { 0xbb, 0x1d, 0x69, 0x29, 0xe9, 0x59, 0x37, 0x28, 0x7f, 0xa3, 0x7d, 0x12, 0x9b, 0x75, 0x67, 0x46 } },
		{ 16, { 0x07, 0x0a, 0x16, 0xb4, 0x6b, 0x4d, 0x41, 0x44, 0xf7, 0x9b, 0xdd, 0x9d, 0xd0, 0x4a, 0x28, 0x7c } },
		{ 40, { 0xdf, 0xa6, 0x67, 0x47, 0xde, 0x9a, 0xe6, 0x30, 0x30, 0xca, 0x32, 0x61, 0x14, 0x97, 0xc8, 0x27 } },
		{ 64, { 0x51, 0xf0, 0xbe, 0xbf, 0x7e, 0x3b, 0x9d, 0x92, 0xfc, 0x49, 0x74, 0x17, 0x79, 0x36, 0x3c, 0xfe } } };
	for (int i = 0; i < 4; i++)
		for (size_t cut = 0; cut <= v[i].n; cut += 7) {
			AES_CMAC_CTX c; uint8_t t[16];
			AES_CMAC_SetKey(&c, k); AES_CMAC_Init(&c);
			AES_CMAC_Update(&c, m, (unsigned)cut); AES_CMAC_Update(&c, m + cut, (unsigned)(v[i].n - cut));
			AES_CMAC_Final(t, &c);
			if (memcmp(t, v[i].t, 16)) CHECK(0, "AES-CMAC, RFC 4493");
		}
	CHECK(1, "AES-CMAC, RFC 4493 examples 1 to 4, in one and in two pieces");
}

static void setup(struct anx_pmf *p)
{
	static const uint8_t pn[6] = { 3 };
	anx_pmf_start(p, own, bss, 1);
	CHECK(anx_pmf_set_igtk(p, 4, pn, igtk, 16) == 1, "IGTK taken");
	anx_pmf_keyed(p);
}

static void group(void)
{
	/* the MIC for the frame of M.9.1, computed with another program: openssl mac -cipher AES-128-CBC CMAC */
	static const uint8_t mic[8] = { 0x48, 0xdf, 0xbf, 0xa7, 0xb8, 0x27, 0x88, 0x72 }, reason[2] = { 2, 0 };
	static const uint8_t zero[6] = { 0 }, csa[6] = { 0, 4, 37, 3, 1, 11 };
	uint8_t f[64], g[64], out[4];
	struct anx_pmf p;
	size_t n, l;

	setup(&p);
	n = bip(f, frame(f, 0xc0, all, reason, 2), igtk, 4, 4);
	CHECK(!memcmp(f + n - 8, mic, 8), "BIP MIC of the broadcast deauthentication in 802.11 M.9.1");
	l = n;
	CHECK(anx_pmf_rx(&p, f, &l, 0, 0, 1, out) == ANX_PMF_PASS && l == 26, "genuine broadcast deauthentication is believed, MMIE taken off");
	CHECK(rx(&p, f, n, 0, 0, out) == ANX_PMF_DROP && p.replayed == 1, "the same frame again is a replay");
	CHECK(anx_pmf_set_igtk(&p, 4, zero, igtk, 16) == 0 && rx(&p, f, n, 0, 0, out) == ANX_PMF_DROP, "the same IGTK again does not set its counter back");
	n = bip(f, frame(f, 0xc0, all, reason, 2), igtk, 4, 9);
	for (size_t i = 0; i < n; i++) {        /* a flipped bit anywhere that counts */
		if (i == 1 || i == 2 || i == 3 || i == 22 || i == 23) continue;
		memcpy(g, f, n); g[i] ^= 0x01;
		if (i == 0) continue;           /* another version of the protocol: never comes here */
		if (rx(&p, g, n, 0, 0, out) != ANX_PMF_DROP) { printf("byte %zu: ", i); CHECK(0, "changed frame dropped"); }
	}
	CHECK(p.igtk[0].ipn == 4, "no forged frame moved the packet number");
	memcpy(g, f, n); g[1] |= 0x08;
	CHECK(rx(&p, g, n, 0, 0, out) == ANX_PMF_PASS, "a repeated transmission (retry bit) has the same MIC");
	CHECK(rx(&p, f, frame(f, 0xc0, all, reason, 2), 0, 0, out) == ANX_PMF_DROP, "forged broadcast deauthentication without MMIE");
	CHECK(rx(&p, f, frame(f, 0xc0, all, reason, 2), 1, 0, out) == ANX_PMF_DROP, "... nor when the card calls it decrypted");
	CHECK(rx(&p, f, frame(f, 0xa0, all, reason, 2), 0, 0, out) == ANX_PMF_DROP, "forged broadcast disassociation");
	CHECK(rx(&p, f, frame(f, 0xd0, all, csa, 6), 0, 0, out) == ANX_PMF_DROP, "forged broadcast channel switch");
	n = bip(f, frame(f, 0xc0, all, reason, 2), igtk, 5, 20);
	CHECK(rx(&p, f, n, 0, 0, out) == ANX_PMF_DROP, "a key id we have no key for");
	n = bip(f, frame(f, 0xc0, all, reason, 2), igtk, 6, 20);
	CHECK(rx(&p, f, n, 0, 0, out) == ANX_PMF_DROP, "key id 6 (beacon protection)");
	CHECK(anx_pmf_set_igtk(&p, 6, zero, igtk, 16) < 0 && anx_pmf_set_igtk(&p, 3, zero, igtk, 16) < 0 && anx_pmf_set_igtk(&p, 4, zero, igtk, 8) < 0, "wrong key ids and lengths refused");
	g[0] = 0x77;
	memcpy(g + 16, igtk, 16); g[16] ^= 1;
	CHECK(anx_pmf_set_igtk(&p, 5, zero, g + 16, 16) == 1, "the next IGTK goes in beside the old one");
	n = bip(f, frame(f, 0xc0, all, reason, 2), g + 16, 5, 1);
	CHECK(rx(&p, f, n, 0, 0, out) == ANX_PMF_PASS, "... and is used with its own packet numbers");
}

static void single(void)
{
	static const uint8_t r7[2] = { 7, 0 }, r3[2] = { 3, 0 }, ask[4] = { 8, 0, 0xcd, 0xab }, delba[4] = { 3, 2, 0, 0 };
	static const uint8_t ht[2] = { 7, 0 }, pub[2] = { 4, 9 };
	uint8_t f[64], out[4], a[4] = { 8, 1, 0x34, 0x12 };
	struct anx_pmf p;

	setup(&p);
	CHECK(rx(&p, f, frame(f, 0xc0, own, r3, 2), 0, 0, out) == ANX_PMF_DROP && !p.query, "forged deauthentication, reason 3: nothing happens");
	CHECK(rx(&p, f, frame(f, 0xc0, own, r3, 2), 1, 0, out) == ANX_PMF_PASS, "protected deauthentication is believed");
	CHECK(rx(&p, f, frame(f, 0xd0, own, delba, 4), 0, 0, out) == ANX_PMF_DROP, "forged DELBA");
	CHECK(rx(&p, f, frame(f, 0xd0, own, delba, 4), 1, 0, out) == ANX_PMF_PASS, "protected DELBA");
	CHECK(rx(&p, f, frame(f, 0xd0, own, ht, 2), 0, 0, out) == ANX_PMF_PASS && rx(&p, f, frame(f, 0xd0, own, pub, 2), 0, 0, out) == ANX_PMF_PASS, "HT and public action frames need no protection");
	CHECK(rx(&p, f, frame(f, 0xd0, own, pub, 0), 0, 0, out) == ANX_PMF_DROP, "an action frame without a body");
	CHECK(rx(&p, f, frame(f, 0x80, all, pub, 2), 0, 0, out) == ANX_PMF_PASS, "a beacon");
	frame(f, 0xc0, own, r3, 2); f[10] ^= 4;
	CHECK(rx(&p, f, 26, 1, 0, out) == ANX_PMF_DROP, "another sender");
	CHECK(rx(&p, f, frame(f, 0xd0, own, ask, 4), 0, 0, out) == ANX_PMF_DROP, "an SA Query in the clear gets no answer");
	CHECK(rx(&p, f, frame(f, 0xd0, own, ask, 4), 1, 0, out) == ANX_PMF_REPLY && !memcmp(out, "\x08\x01\xcd\xab", 4), "a protected SA Query is answered with its identifier");
	CHECK(rx(&p, f, frame(f, 0xd0, own, ask, 3), 1, 0, out) == ANX_PMF_DROP, "a short SA Query");

	/* the access point still knows us: the reason 7 frame was forged */
	CHECK(rx(&p, f, frame(f, 0xc0, own, r7, 2), 0, 1000, out) == ANX_PMF_ASK && !memcmp(out, "\x08\x00\x34\x12", 4), "clear deauthentication, reason 7: ask");
	CHECK(rx(&p, f, frame(f, 0xc0, own, r7, 2), 0, 1010, out) == ANX_PMF_DROP, "one question at a time");
	CHECK(anx_pmf_poll(&p, 1100, out) == ANX_PMF_WAIT && anx_pmf_poll(&p, 1210, out) == ANX_PMF_SEND && anx_pmf_poll(&p, 1220, out) == ANX_PMF_WAIT, "asked again after 201 TU");
	CHECK(rx(&p, f, frame(f, 0xd0, own, a, 4), 0, 1300, out) == ANX_PMF_DROP && p.query, "a forged answer doesn't end the query");
	a[2] ^= 1;
	CHECK(rx(&p, f, frame(f, 0xd0, own, a, 4), 1, 1300, out) == ANX_PMF_DROP && p.query, "nor one to another question");
	a[2] ^= 1;
	CHECK(rx(&p, f, frame(f, 0xd0, own, a, 4), 1, 1300, out) == ANX_PMF_DROP && !p.query && anx_pmf_poll(&p, 5000, out) == ANX_PMF_IDLE, "the right answer keeps the association");
	CHECK(rx(&p, f, frame(f, 0xc0, own, r7, 2), 0, 9000, out) == ANX_PMF_DROP, "no new question within 10 s");
	/* it has forgotten us */
	CHECK(rx(&p, f, frame(f, 0xa0, own, r7, 2), 0, 12000, out) == ANX_PMF_ASK, "... after that again");
	for (int i = 1; i < 5; i++)
		CHECK(anx_pmf_poll(&p, 12000 + i * 206, out) == ANX_PMF_SEND, "asked again");
	CHECK(anx_pmf_poll(&p, 13029, out) == ANX_PMF_WAIT && anx_pmf_poll(&p, 13030, out) == ANX_PMF_LOST && anx_pmf_poll(&p, 13031, out) == ANX_PMF_IDLE, "no answer in 1000 TU: the association is over, once");
	/* a scan of four seconds: nobody could ask */
	CHECK(rx(&p, f, frame(f, 0xc0, own, r7, 2), 0, 30000, out) == ANX_PMF_ASK, "a third query");
	for (int i = 0; i < 4; i++)
		CHECK(anx_pmf_poll(&p, 34000 + i * 206, out) == ANX_PMF_SEND, "not over before it was asked five times");
	CHECK(anx_pmf_poll(&p, 34824, out) == ANX_PMF_LOST, "asked five times");

	anx_pmf_start(&p, own, bss, 1);
	CHECK(rx(&p, f, frame(f, 0xc0, own, r3, 2), 0, 0, out) == ANX_PMF_PASS, "before the keys a clear deauthentication counts");
	anx_pmf_start(&p, own, bss, 0); anx_pmf_keyed(&p);
	CHECK(rx(&p, f, frame(f, 0xc0, own, r3, 2), 0, 0, out) == ANX_PMF_PASS && anx_pmf_set_igtk(&p, 4, own, igtk, 16) < 0, "without protection everything is as before");
}

static void comeback(void)
{
	static const uint8_t ies[] = { 1, 2, 0x82, 0x84, 56, 5, 2, 9, 0, 0, 0, 56, 5, 3, 0xe8, 3, 0, 0 }, far[] = { 56, 5, 3, 255, 255, 255, 255 };
	CHECK(anx_pmf_comeback_ms(ies, sizeof ies) == 1024, "come back in 1000 TU, not another kind of time");
	for (size_t n = 0; n < sizeof ies; n++) {       /* cut anywhere, in memory that ends there */
		uint8_t *c = malloc(n ? n : 1);
		memcpy(c, ies, n);
		CHECK(anx_pmf_comeback_ms(c, n) == 0, "an element cut short");
		free(c);
	}
	uint8_t *s = malloc(3);
	memcpy(s, "\x38\x01\x03", 3);
	CHECK(anx_pmf_comeback_ms(s, 3) == 0, "a whole element too short for a time");
	free(s);
	CHECK(anx_pmf_comeback_ms(far, sizeof far) == UINT32_MAX, "an endless time");
}

static void negotiate(void)
{
	uint8_t r[64] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0, 0, 0, 0, 0x0f, 0xac, 6 };
	struct anx_wpa w;

	CHECK(anx_pmf_negotiate(r, 22, 1, 0) == 0 && anx_pmf_negotiate(r, 22, 1, 1) == -1, "access point without protection: off; refused if we insist");
	r[20] = 0x80;
	CHECK(anx_pmf_negotiate(r, 22, 1, 0) == 1 && anx_pmf_negotiate(r, 22, 0, 0) == 0 && anx_pmf_negotiate(r, 22, 0, 1) == -1, "optional: on if we can");
	r[20] = 0xc0;
	CHECK(anx_pmf_negotiate(r, 22, 1, 0) == 1 && anx_pmf_negotiate(r, 22, 0, 0) == -1, "required: never joined without it");
	r[20] = 0x40;
	CHECK(anx_pmf_negotiate(r, 22, 1, 0) == -1, "required without capable: refused");
	r[20] = 0xc0; r[1] = 26;
	CHECK(anx_pmf_negotiate(r, 28, 1, 0) == 1, "BIP-CMAC-128 named");
	r[27] = 12;
	CHECK(anx_pmf_negotiate(r, 28, 1, 0) == -1, "required with a cipher we can't check: refused");
	r[20] = 0x80;
	CHECK(anx_pmf_negotiate(r, 28, 1, 0) == 0, "optional with a cipher we can't check: off");
	for (size_t n = 0; n < 28; n++) { r[1] = (uint8_t)(n > 2 ? n - 2 : 0); anx_pmf_negotiate(r, n, 1, 0); }
	r[8] = r[9] = 0xff; r[1] = 26;
	CHECK(anx_pmf_negotiate(r, 28, 1, 1) == -1 && anx_pmf_negotiate(NULL, 0, 1, 1) == -1 && anx_pmf_negotiate(NULL, 0, 1, 0) == 0, "broken or missing elements");
	memset(&w, 0, sizeof w);
	anx_wpa_pmf_ie(&w);
	CHECK(w.ie_len == 28 && w.ie[1] == 26 && anx_pmf_negotiate(w.ie, 28, 1, 0) == 1, "our own element promises protection");
}

/* IGTK out of message 3 and out of a group key message: an authenticator with the RFC-tested parts */
static size_t kde(uint8_t *d, uint8_t type, const uint8_t *body, uint8_t n)
{
	const uint8_t h[6] = { 0xdd, (uint8_t)(4 + n), 0, 0x0f, 0xac, type };
	memcpy(d, h, 6); memcpy(d + 6, body, n);
	return 6 + n;
}
static size_t packet(uint8_t pkt[512], const uint8_t *ptk, uint16_t info, uint8_t replay, const uint8_t *anonce, const uint8_t *kd, size_t n)
{
	uint8_t pad[256] = { 0 }, d[20]; aes_key_wrap_ctx c; HMAC_SHA1_CTX h;
	memcpy(pad, kd, n); if (n % 8) pad[n] = 0xdd;
	n = (n + 7) & ~(size_t)7;
	memset(pkt, 0, 512);
	aes_key_wrap_set_key(&c, ptk + 16, 16); aes_key_wrap(&c, pad, n / 8, pkt + 99); n += 8;
	pkt[0] = 2; pkt[1] = 3; pkt[2] = (uint8_t)((95 + n) >> 8); pkt[3] = (uint8_t)(95 + n); pkt[4] = 2;
	pkt[5] = (uint8_t)(info >> 8); pkt[6] = (uint8_t)info; pkt[8] = 16; pkt[16] = replay;
	if (anonce) memcpy(pkt + 17, anonce, 32);
	pkt[98] = (uint8_t)n;
	HMAC_SHA1_Init(&h, ptk, 16); HMAC_SHA1_Update(&h, pkt, 99 + n); HMAC_SHA1_Final(d, &h);
	memcpy(pkt + 81, d, 16);
	return 99 + n;
}
static void handshake(void)
{
	static const uint8_t rsn[28] = { 48, 26, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0xc0, 0, 0, 0, 0, 0x0f, 0xac, 6 };
	uint8_t m1[128] = { 2, 3, 0, 95, 2, 0, 0x8a, 0, 16 }, pkt[512], out[256], kd[128], g[18] = { 1, 0 }, ig[24] = { 4, 0, 7 };
	struct anx_wpa w;
	size_t n, l;
	int ev;

	memset(&w, 0, sizeof w);
	memset(w.pmk, 0x11, 32); memcpy(w.spa, own, 6); memset(w.snonce, 0x22, 32); memset(m1 + 17, 0x33, 32); m1[16] = 1;
	anx_wpa_pmf_ie(&w);
	anx_wpa_reset(&w, bss, rsn, sizeof rsn);
	ev = anx_wpa_input(&w, m1, 99, out, &l);
	CHECK(ev == ANX_WPA_EV_SEND && l == 99 + 28 && !memcmp(out + 99, w.ie, 28), "message 2 repeats the element with the promise");
	memset(g + 2, 0x44, 16); memcpy(ig + 8, igtk, 16);
	memcpy(kd, rsn, 28); n = 28; n += kde(kd + n, 1, g, 18); n += kde(kd + n, 9, ig, 24);
	ev = anx_wpa_input(&w, pkt, packet(pkt, w.tptk, 0x13ca, 2, w.anonce, kd, n), out, &l);
	CHECK((ev & ANX_WPA_EV_DONE) && (ev & ANX_WPA_EV_INSTALL_IGTK) && w.igtk_id == 4 && w.igtk_ipn[0] == 7 && !memcmp(w.igtk, igtk, 16), "IGTK out of message 3");
	ig[0] = 5; ig[2] = 0; ig[8] ^= 1; g[0] = 2; g[2] ^= 1; n = kde(kd, 1, g, 18); n += kde(kd + n, 9, ig, 24);
	ev = anx_wpa_input(&w, pkt, packet(pkt, w.ptk, 0x1382, 3, NULL, kd, n), out, &l);
	CHECK((ev & ANX_WPA_EV_INSTALL_IGTK) && w.igtk_id == 5 && w.igtk_ipn[0] == 0 && !memcmp(w.igtk, ig + 8, 16), "IGTK out of a group key message");
	ig[0] = 9; g[2] ^= 2; n = kde(kd, 1, g, 18); n += kde(kd + n, 9, ig, 24);
	ev = anx_wpa_input(&w, pkt, packet(pkt, w.ptk, 0x1382, 4, NULL, kd, n), out, &l);
	CHECK((ev & ANX_WPA_EV_SEND) && !(ev & ANX_WPA_EV_INSTALL_IGTK), "an IGTK with an impossible id is left out");
}

int main(void)
{
	cmac(); group(); single(); negotiate(); comeback(); handshake();
	printf(fails ? "test_pmf: %d FAILED\n" : "test_pmf: all ok\n", fails);
	return fails != 0;
}
