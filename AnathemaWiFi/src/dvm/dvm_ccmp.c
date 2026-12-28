/*
 * dvm_ccmp.c: opens frames for many (IEEE 802.11, CCMP-128). These cards know one key per station they talk to; the group keys are the
 * driver's own work, in iwn(4) too. The cipher is ours alone here because the station code expects opened frames.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "dvm_ccmp.h"
#include "../crypto/obsd_compat.h"
#include "../crypto/aes.h"

static void put(AES_CTX *c, uint8_t x[16], const uint8_t *p, uint32_t n)	/* the check sum over N more bytes, filled up with zeros */
{
	for (uint32_t i = 0; i < n; i++) {
		x[i & 15] ^= p[i];
		if ((i & 15) == 15 || i + 1 == n)
			AES_Encrypt(c, x, x);
	}
}

bool dvm_ccmp_open(const uint8_t key[16], uint8_t *f, uint32_t len)
{
	const bool qos = (f[0] & 0x8c) == 0x88, four = (f[1] & 3) == 3;
	const uint32_t hl = 24 + (four ? 6 : 0) + (qos ? 2 : 0);
	uint8_t aad[32] = { 0 }, a[16] = { 0 }, x[16], s[16], wrong = 0, *iv = f + hl, *p = iv + 8;
	uint32_t n, m = 22, tid = 0;
	AES_CTX c;
	if (len < hl + 16 || !(iv[3] & 0x20))
		return false;
	n = len - hl - 16;
	if (qos)
		tid = f[hl - 2] & 15;
	/* what the header may not have had changed: without the bits that change with a second try */
	aad[2] = f[0] & 0x8f;
	aad[3] = (uint8_t)((f[1] & 0xc7) | 0x40);
	if (qos)
		aad[3] &= 0x7f;
	for (int i = 0; i < 18; i++)
		aad[4 + i] = f[4 + i];
	aad[22] = f[22] & 15;
	if (four) {
		for (int i = 0; i < 6; i++)
			aad[24 + i] = f[24 + i];
		m += 6;
	}
	if (qos) {
		aad[2 + m] = (uint8_t)tid;
		m += 2;
	}
	aad[1] = (uint8_t)m;
	a[1] = (uint8_t)tid;
	for (int i = 0; i < 6; i++)
		a[2 + i] = f[10 + i];
	a[8] = iv[7]; a[9] = iv[6]; a[10] = iv[5]; a[11] = iv[4]; a[12] = iv[1]; a[13] = iv[0];
	AES_Setkey(&c, key, 16);
	for (int i = 0; i < 16; i++)
		x[i] = a[i];
	x[0] = 0x59;
	x[14] = (uint8_t)(n >> 8);
	x[15] = (uint8_t)n;
	AES_Encrypt(&c, x, x);
	put(&c, x, aad, 2 + m);
	a[0] = 1;
	for (uint32_t i = 0; i < n; i++) {
		if (!(i & 15)) {
			a[14] = (uint8_t)((i / 16 + 1) >> 8);
			a[15] = (uint8_t)(i / 16 + 1);
			AES_Encrypt(&c, a, s);
		}
		p[i] ^= s[i & 15];
	}
	put(&c, x, p, n);
	a[14] = a[15] = 0;
	AES_Encrypt(&c, a, s);
	for (int i = 0; i < 8; i++)
		wrong |= (uint8_t)(p[n + i] ^ x[i] ^ s[i]);
	return !wrong;
}
