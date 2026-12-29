/* test_ccmp.c: CCMP for one management frame (802.11 12.5.3) against RFC 3610's vectors and against changed frames.
 * SPDX-License-Identifier: BSD-3-Clause. Copyright (c) 2026 the Anathema project. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/crypto/ccmp.h"
static int bad;
#define T(c, ...) do { if (!(c)) { printf("FAIL ccmp: " __VA_ARGS__); puts(""); bad++; } } while (0)
static void hex(uint8_t *o, const char *h) { for (unsigned v; *h; h += 2) { sscanf(h, "%2x", &v); *o++ = (uint8_t)v; } }

int main(void)
{
	/* RFC 3610, packet vectors 1, 2 and 4 */
	static const struct { const char *nonce, *out; unsigned aad, n; } v[] = {
		{ "00000003020100a0a1a2a3a4a5", "588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0", 8, 23 },
		{ "00000004030201a0a1a2a3a4a5", "72c91a36e135f8cf291ca894085c87e3cc15c439c9e43a3ba091d56e10400916", 8, 24 },
		{ "00000006050403a0a1a2a3a4a5", "a28c6865939a9a79faaa5c4c2a9d4a91cdac8c96c861b9c9e61ef1", 12, 19 } };
	/* a deauthentication, reason 7, packet number 0x0102030405a6, made with Python's cryptography (AESCCM) */
	static const char *ref = "c040000000e04c123456020000000001020000000001301aa605002004030201a256f65c2de13f2b89b9";
	uint8_t key[16], nonce[13], p[64], want[64], f[64], g[64], t[300];
	for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
		uint8_t aad[16];
		for (int k = 0; k < 16; k++) key[k] = (uint8_t)(0xc0 + k);
		for (unsigned k = 0; k < 16; k++) aad[k] = (uint8_t)k;
		for (unsigned k = 0; k < v[i].n; k++) p[k] = (uint8_t)(v[i].aad + k);
		hex(nonce, v[i].nonce); hex(want, v[i].out);
		anx_ccm(key, nonce, aad, v[i].aad, p, v[i].n, p + v[i].n, 1);
		T(!memcmp(p, want, v[i].n + 8), "vector %u", i);
		T(anx_ccm(key, nonce, aad, v[i].aad, p, v[i].n, p + v[i].n, 0) && p[0] == v[i].aad, "vector %u, opened", i);
	}
	for (int k = 0; k < 16; k++) key[k] = (uint8_t)k;
	hex(want, ref);
	memcpy(f, want, 24); f[1] = 0; f[24] = 7; f[25] = 0;
	T(anx_ccmp_mgmt_seal(key, 0x0102030405a6ull, f, 26) == 42 && !memcmp(f, want, 42), "the sealed frame");
	T(anx_ccmp_mgmt_open(key, f, 42) && f[32] == 7 && !f[33], "opened");
	/* one bit changed anywhere: only what changes on the way (repeated, power save, more data, the sequence number, the duration, the
	 * reserved byte and the key number, which are the caller's) may pass */
	for (int bit = 0; bit < 42 * 8; bit++) {
		const int at = bit / 8, b = 1 << (bit & 7);
		memcpy(g, want, 42); g[at] ^= (uint8_t)b;
		const int free = (at == 1 && (b & 0x38)) || at == 2 || at == 3 || (at == 22 && (b & 0xf0)) || at == 23 || at == 26 || (at == 27 && b != 0x20);
		const int ok = anx_ccmp_mgmt_open(key, g, 42);
		T(ok == free, "bit %d of byte %d changed: %s", bit & 7, at, ok ? "taken" : "refused");
		T(ok || (at == 0 && (b & 0x0c)) || (at == 1 && (b & 0xc0)) || at == 27 || (!g[32] && !g[33]), "what is not genuine stays readable (byte %d)", at);
	}
	for (size_t n = 0; n < 42; n++) { memcpy(g, want, 42); T(!anx_ccmp_mgmt_open(key, g, n), "cut to %zu bytes", n); }
	for (size_t n = 0; n < 24; n++) { memset(g, 0, sizeof g); g[0] = 0xc0; T(!anx_ccmp_mgmt_seal(key, 1, g, n), "%zu bytes sealed", n); }
	memcpy(g, want, 42); T(!anx_ccmp_mgmt_seal(key, 1, g, 26), "sealed twice"); g[0] = 0x88; g[1] = 0; T(!anx_ccmp_mgmt_seal(key, 1, g, 26), "a data frame sealed");
	for (size_t n = 0; n < 250; n++) {                      /* every length, and a wrong key */
		uint8_t *q = malloc(24 + n + 16);
		for (size_t k = 0; k < 24 + n; k++) t[k] = (uint8_t)(k * 7);
		t[0] = 0xd0; t[1] = 0; memcpy(q, t, 24 + n);
		T(anx_ccmp_mgmt_seal(key, n, q, 24 + n) == 40 + n, "%zu", n);
		key[3] ^= 1; uint8_t *r = malloc(40 + n); memcpy(r, q, 40 + n); T(!anx_ccmp_mgmt_open(key, r, 40 + n), "a wrong key, %zu", n); key[3] ^= 1;
		T(anx_ccmp_mgmt_open(key, q, 40 + n) && !memcmp(q + 32, t + 24, n), "back again, %zu", n);
		free(r); free(q);
	}
	puts(bad ? "test_ccmp: FAILED" : "test_ccmp: ok");
	return bad != 0;
}
