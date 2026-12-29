/*
 * CCMP in software, reading only: for frames that the card hands over as they were on the air. Ported from OpenBSD's
 * sys/net80211/ieee80211_crypto_ccmp.c (ieee80211_ccmp_phase1, ieee80211_ccmp_decrypt; 1.22), for one flat buffer and
 * data frames with three addresses. Whether the packet number is new is the caller's to check, after this.
 *
 * Copyright (c) 2008 Damien Bergamini <damien.bergamini@free.fr>
 * Copyright (c) 2026 the Anathema project
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * SPDX-License-Identifier: ISC
 */
#ifndef ANX_CCMP_SOFT_H
#define ANX_CCMP_SOFT_H
#include "ccmp_replay.h"

/* f, len: a protected data frame (header of hl bytes, CCMP header, ciphertext, MIC), hl 24, 26 or 30. out gets the header and
 * the CCMP header as they are and the plain text behind them: len - 8 bytes, which is also what is returned. 0: not this
 * key's, or changed on the way; out is zeroed then */
static inline uint32_t anx_ccmp_soft_open(AES_CTX *ctx, const uint8_t *f, uint32_t len, uint32_t hl, uint8_t *out)
{
	uint8_t auth[32] = {0}, a[16], b[16], s0[16], s[16], bad = 0;
	const uint32_t from = hl + 8;
	const int qos = (f[0] & 0x80) != 0;
	const uint8_t tid = qos ? f[24] & 0x0f : 0;
	uint32_t i, j = 0, n, ctr = 1;
	uint64_t pn;

	if (hl < (qos ? 26u : 24u) || len < from + 8 || !(f[hl + 3] & 0x20))    /* the last: an extended IV, as CCMP has */
		return 0;
	n = len - from - 8;
	pn = anx_ccmp_hdr_pn(f + hl);

	/* the authenticated part of the header, behind its length: what may change on the way is masked */
	auth[1] = qos ? 24 : 22;
	auth[2] = f[0] & (uint8_t)(~0xf0 | 0x80);
	auth[3] = f[1] & (uint8_t)~(0x08 | 0x10 | 0x20);
	if (qos)
		auth[3] &= (uint8_t)~0x80;
	memcpy(auth + 4, f + 4, 18);
	auth[22] = f[22] & 0x0f;
	auth[24] = tid;

	b[0] = 89;                                      /* 64 (header authenticated) + 8 * ((8 - 2) / 2) + 2 - 1 */
	b[1] = tid;
	memcpy(b + 2, f + 10, 6);
	for (i = 0; i < 6; i++)
		b[8 + i] = (uint8_t)(pn >> (40 - 8 * i));
	memcpy(a, b, 16);
	b[14] = (uint8_t)(n >> 8);
	b[15] = (uint8_t)n;
	AES_Encrypt(ctx, b, b);
	for (i = 0; i < 32; i += 16) {
		uint32_t k;
		for (k = 0; k < 16; k++)
			b[k] ^= auth[i + k];
		AES_Encrypt(ctx, b, b);
	}
	a[0] = 1;
	a[14] = a[15] = 0;
	AES_Encrypt(ctx, a, s0);
	a[15] = 1;
	AES_Encrypt(ctx, a, s);

	memcpy(out, f, from);
	for (i = 0; i < n; i++) {
		out[from + i] = f[from + i] ^ s[j];
		b[j] ^= out[from + i];
		if (++j < 16)
			continue;
		AES_Encrypt(ctx, b, b);
		ctr++;
		a[14] = (uint8_t)(ctr >> 8);
		a[15] = (uint8_t)ctr;
		AES_Encrypt(ctx, a, s);
		j = 0;
	}
	if (j)
		AES_Encrypt(ctx, b, b);
	for (i = 0; i < 8; i++)
		bad |= (uint8_t)(b[i] ^ s0[i] ^ f[from + n + i]);
	if (bad) {
		memset(out, 0, from + n);
		return 0;
	}
	return from + n;
}
#endif
