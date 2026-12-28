/*
 * See ccmp.h.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#endif
#include "obsd_compat.h"
#include "aes.h"
#include "ccmp.h"

static void wipe(void *p, size_t n)
{
	for (volatile uint8_t *q = p; n--; )
		*q++ = 0;
}

static void mix(AES_CTX *c, uint8_t x[16], const uint8_t *p, size_t n)	/* the last block is filled up with zeros */
{
	for (size_t i = 0; i < n; i++) {
		x[i & 15] ^= p[i];
		if ((i & 15) == 15 || i + 1 == n)
			AES_Encrypt(c, x, x);
	}
}

int anx_ccm(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len, uint8_t *p, size_t n,
    uint8_t mic[8], int seal)
{
	AES_CTX c;
	uint8_t x[16], a[16], s[16], first[48], bad = 0;
	if (n > 0xffff || !aad_len || aad_len > sizeof first - 2)
		return 0;
	AES_Setkey(&c, key, 16);
	x[0] = 0x59;                                    /* additional data, 8 bytes of MIC, 2 of length */
	memcpy(x + 1, nonce, 13);
	x[14] = (uint8_t)(n >> 8);
	x[15] = (uint8_t)n;
	AES_Encrypt(&c, x, x);
	first[0] = 0;
	first[1] = (uint8_t)aad_len;
	memcpy(first + 2, aad, aad_len);
	mix(&c, x, first, aad_len + 2);
	if (seal)
		mix(&c, x, p, n);
	a[0] = 0x01;
	memcpy(a + 1, nonce, 13);
	for (size_t i = 0; i < n; i++) {
		if (!(i & 15)) {
			const size_t k = i / 16 + 1;
			a[14] = (uint8_t)(k >> 8);
			a[15] = (uint8_t)k;
			AES_Encrypt(&c, a, s);
		}
		p[i] ^= s[i & 15];
	}
	if (!seal)
		mix(&c, x, p, n);
	a[14] = a[15] = 0;
	AES_Encrypt(&c, a, s);
	for (int i = 0; i < 8; i++) {
		if (seal)
			mic[i] = x[i] ^ s[i];
		else
			bad |= mic[i] ^ x[i] ^ s[i];
	}
	wipe(&c, sizeof c);
	wipe(x, sizeof x);
	wipe(s, sizeof s);
	return !bad;
}

/* what the MIC covers of the header (12.5.2.3.3, no QoS, three addresses), and the nonce with its bit for management frames */
static void around(const uint8_t *f, uint8_t aad[22], uint8_t nonce[13])
{
	aad[0] = f[0];
	aad[1] = (uint8_t)((f[1] & 0xc7) | 0x40);       /* repeated, power save, more data: may change on the way */
	memcpy(aad + 2, f + 4, 18);
	aad[20] = f[22] & 0x0f;
	aad[21] = 0;
	nonce[0] = 0x10;
	memcpy(nonce + 1, f + 10, 6);
	nonce[7] = f[31]; nonce[8] = f[30]; nonce[9] = f[29]; nonce[10] = f[28];
	nonce[11] = f[25]; nonce[12] = f[24];
}

size_t anx_ccmp_mgmt_number(uint64_t pn, uint8_t *f, size_t len)
{
	if (len < 24 || len > 0xffff || (f[0] & 0x0c) || (f[1] & 0xc0))
		return 0;
	memmove(f + 32, f + 24, len - 24);
	f[1] |= 0x40;
	f[24] = (uint8_t)pn; f[25] = (uint8_t)(pn >> 8); f[26] = 0; f[27] = 0x20;
	for (int k = 4; k < 8; k++)
		f[24 + k] = (uint8_t)(pn >> 8 * (k - 2));
	return len + 8;
}

size_t anx_ccmp_mgmt_seal(const uint8_t key[16], uint64_t pn, uint8_t *f, size_t len)
{
	uint8_t aad[22], nonce[13];
	if (!anx_ccmp_mgmt_number(pn, f, len))
		return 0;
	around(f, aad, nonce);
	anx_ccm(key, nonce, aad, sizeof aad, f + 32, len - 24, f + 8 + len, 1);
	return len + ANX_CCMP_MORE;
}

int anx_ccmp_mgmt_open(const uint8_t key[16], uint8_t *f, size_t len)
{
	uint8_t aad[22], nonce[13];
	if (len < 24 + ANX_CCMP_MORE || (f[0] & 0x0c) || (f[1] & 0xc0) != 0x40 || !(f[27] & 0x20))
		return 0;
	around(f, aad, nonce);
	if (anx_ccm(key, nonce, aad, sizeof aad, f + 32, len - 40, f + len - 8, 0))
		return 1;
	wipe(f + 32, len - 40);
	return 0;
}
