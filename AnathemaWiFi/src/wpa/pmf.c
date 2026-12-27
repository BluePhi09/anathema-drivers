/*
 * anx_bip_mic() and the receive side of BIP are ported from OpenBSD's ieee80211_crypto_bip.c and ieee80211_crypto.c:
 *
 * Copyright (c) 2008 Damien Bergamini <damien.bergamini@free.fr>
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
 * The SA Query answer is ported from OpenBSD's ieee80211_input.c:
 *
 * Copyright (c) 2001 Atsushi Onoe
 * Copyright (c) 2002, 2003 Sam Leffler, Errno Consulting
 * Copyright (c) 2007-2009 Damien Bergamini
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * The rules (what is robust, what is believed when, the running SA Query): Copyright (c) 2026 the Anathema project.
 */
#include "../crypto/crypto.h"
#include "../crypto/cmac.h"
#include "pmf.h"

enum { SUB_DISASSOC = 0xa0, SUB_DEAUTH = 0xc0, SUB_ACTION = 0xd0, SUB_ACTION_NOACK = 0xe0 };
enum { CAT_SA_QUERY = 8, SA_QUERY_REQ = 0, SA_QUERY_RESP = 1 };
enum { HDR = 24, ELEM_MMIE = 76, ELEM_TIMEOUT = 56, TIMEOUT_COMEBACK = 3, FC1_PROTECTED = 0x40, FC1_ORDER = 0x80 };
enum { RSNCAP_MFPR = 0x40, RSNCAP_MFPC = 0x80 };

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint64_t le48(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 5; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

/* the capabilities of an RSN element; *OK becomes 0 for a group management cipher we can't check */
static unsigned rsn_caps(const uint8_t *r, size_t len, int *ok)
{
	static const uint8_t bip[4] = { 0x00, 0x0f, 0xac, 6 };
	size_t o = 2 + 2 + 4, n;
	unsigned caps = 0;

	if (r && len >= 2 && r[0] == 48 && 2 + (size_t)r[1] <= len) {
		len = 2 + (size_t)r[1];
		for (int i = 0; i < 2 && o + 2 <= len; i++) { /* over the pairwise ciphers and the key managements */
			n = le16(r + o);
			o += 2 + 4 * n;
		}
		if (o + 2 <= len) {
			caps = le16(r + o);
			o += 2;
			if (o + 2 <= len) {                     /* PMKIDs, then the cipher for group management frames */
				o += 2 + 16 * (size_t)le16(r + o);
				if (o + 4 <= len && memcmp(r + o, bip, 4) != 0)
					*ok = 0;                /* one that we can't check: as good as none */
			}
		}
	}
	return caps;
}

int anx_pmf_required(const uint8_t *r, size_t len)
{
	int ok = 1;
	return !!(rsn_caps(r, len, &ok) & RSNCAP_MFPR);
}

int anx_pmf_negotiate(const uint8_t *r, size_t len, int can, int must)
{
	int ok = can;
	const unsigned caps = rsn_caps(r, len, &ok);

	/* "required" without "capable" is not allowed (table 12-3); it asks for protection all the same */
	if (caps & (RSNCAP_MFPC | RSNCAP_MFPR)) {
		if (ok && (caps & RSNCAP_MFPC))
			return 1;
		return (caps & RSNCAP_MFPR) || must ? -1 : 0;
	}
	return must ? -1 : 0;
}

void anx_pmf_start(struct anx_pmf *p, const uint8_t own[6], const uint8_t bssid[6], int on)
{
	explicit_bzero(p, sizeof *p);
	memcpy(p->own, own, 6);
	memcpy(p->bssid, bssid, 6);
	p->on = on;
}

void anx_pmf_keyed(struct anx_pmf *p) { p->keyed = 1; }

int anx_pmf_set_igtk(struct anx_pmf *p, unsigned kid, const uint8_t ipn[6], const uint8_t *key, size_t len)
{
	if (!p->on || (kid != 4 && kid != 5) || len != ANX_IGTK_LEN)
		return -1;
	/* the same key again must not set its counter back: old frames would pass a second time (CVE-2017-13081) */
	if (p->igtk[kid - 4].set && !timingsafe_bcmp(p->igtk[kid - 4].key, key, len))
		return 0;
	memcpy(p->igtk[kid - 4].key, key, len);
	p->igtk[kid - 4].ipn = le48(ipn);
	p->igtk[kid - 4].set = 1;
	return 1;
}

int anx_pmf_is_robust(const uint8_t *f, size_t len)
{
	if (len < HDR || (f[0] & 0x0c) != 0)
		return 0;
	switch (f[0] & 0xf0) {
	case SUB_DEAUTH:
	case SUB_DISASSOC:
		return 1;
	case SUB_ACTION:
	case SUB_ACTION_NOACK:
		break;
	default:
		return 0;
	}
	if (len < HDR + 1)
		return 1;
	/* table 9-51: the categories that are not robust. One we don't know counts as robust */
	switch (f[HDR]) {
	case 4:         /* public */
	case 7:         /* HT */
	case 11:        /* unprotected WNM */
	case 15:        /* self-protected */
	case 20:        /* unprotected DMG */
	case 21:        /* VHT */
	case 22:        /* unprotected S1G */
	case 30:        /* HE */
	case 36:        /* EHT */
	case 127:       /* vendor-specific */
		return 0;
	}
	return 1;
}

void anx_bip_mic(const uint8_t key[ANX_IGTK_LEN], const uint8_t *f, size_t len, uint8_t mic[8])
{
	static const uint8_t zero[8];
	AES_CMAC_CTX ctx;
	uint8_t aad[2 + 3 * 6], full[AES_CMAC_DIGEST_LENGTH];

	/* construct AAD (additional authenticated data): frame control without retry, power management and more data,
	 * and the three addresses */
	aad[0] = f[0];
	aad[1] = f[1] & ~(0x08 | 0x10 | 0x20);
	memcpy(aad + 2, f + 4, 3 * 6);
	AES_CMAC_SetKey(&ctx, key);
	AES_CMAC_Init(&ctx);
	AES_CMAC_Update(&ctx, aad, sizeof aad);
	AES_CMAC_Update(&ctx, f + HDR, (u_int)(len - HDR - 8));
	AES_CMAC_Update(&ctx, zero, 8);         /* the MIC field counts as zero */
	AES_CMAC_Final(full, &ctx);
	memcpy(mic, full, 8);                   /* truncate AES-128-CMAC to 64 bits */
	explicit_bzero(&ctx, sizeof ctx);
}

/* a group addressed robust frame: 1 if its MMIE is good (and taken off LEN) */
static int bip_open(struct anx_pmf *p, const uint8_t *f, size_t *len)
{
	const uint8_t *e;
	uint8_t mic[8];
	uint64_t ipn;
	unsigned kid;

	/* an HT control field would move the body: nobody sends one with a group addressed management frame */
	if (*len < HDR + ANX_MMIE_LEN || (f[1] & (FC1_PROTECTED | FC1_ORDER))) {
		p->clear++;
		return 0;
	}
	e = f + *len - ANX_MMIE_LEN;
	if (e[0] != ELEM_MMIE || e[1] != 16) {
		p->clear++;
		return 0;
	}
	kid = le16(e + 2);
	if ((kid != 4 && kid != 5) || !p->igtk[kid - 4].set) {
		p->forged++;
		return 0;
	}
	anx_bip_mic(p->igtk[kid - 4].key, f, *len, mic);
	if (timingsafe_bcmp(mic, e + 10, 8) != 0) {
		p->forged++;
		return 0;
	}
	ipn = le48(e + 4);
	if (ipn <= p->igtk[kid - 4].ipn) {
		p->replayed++;
		return 0;
	}
	p->igtk[kid - 4].ipn = ipn;             /* only a frame with a good MIC moves the counter */
	*len -= ANX_MMIE_LEN;
	return 1;
}

static void query_body(const struct anx_pmf *p, uint8_t out[4])
{
	out[0] = CAT_SA_QUERY;
	out[1] = SA_QUERY_REQ;
	out[2] = (uint8_t)p->trid;
	out[3] = (uint8_t)(p->trid >> 8);
}

enum anx_pmf_verdict anx_pmf_rx(struct anx_pmf *p, const uint8_t *f, size_t *len, int decrypted, uint64_t now,
    uint16_t trid, uint8_t out[4])
{
	const unsigned sub = f[0] & 0xf0;
	const uint8_t *b = f + HDR;

	if (!p->on || !p->keyed || !anx_pmf_is_robust(f, *len))
		return ANX_PMF_PASS;
	if (memcmp(f + 10, p->bssid, 6) != 0 || memcmp(f + 16, p->bssid, 6) != 0)
		return ANX_PMF_DROP;
	if (f[4] & 1)
		return bip_open(p, f, len) ? ANX_PMF_PASS : ANX_PMF_DROP;
	if (memcmp(f + 4, p->own, 6) != 0)
		return ANX_PMF_DROP;
	if (!decrypted) {
		p->clear++;
		/* An access point that restarted has no key and answers our data with a clear "class 2/3 frame" (reasons 6
		 * and 7). Anybody can forge that, so it is not believed: ask the access point (11.13). One question in
		 * 10 s, or forged frames without end would keep us asking. */
		if ((sub != SUB_DEAUTH && sub != SUB_DISASSOC) || *len < HDR + 2 || (le16(b) != 6 && le16(b) != 7) ||
		    (p->queried && now - p->query_start < ANX_PMF_QUERY_PAUSE_MS))
			return ANX_PMF_DROP;
		p->query = p->queried = p->asked = 1;
		p->trid = trid;
		p->query_start = p->query_sent = now;
		query_body(p, out);
		return ANX_PMF_ASK;
	}
	if (sub == SUB_ACTION && b[0] == CAT_SA_QUERY) {
		if (*len < HDR + 4)
			return ANX_PMF_DROP;
		if (b[1] == SA_QUERY_REQ) {
			memcpy(out, b, 4);              /* the same transaction identifier */
			out[1] = SA_QUERY_RESP;
			return ANX_PMF_REPLY;
		}
		/* one identifier serves all the questions of a query */
		if (b[1] == SA_QUERY_RESP && p->query && le16(b + 2) == p->trid)
			p->query = 0;
		return ANX_PMF_DROP;
	}
	return ANX_PMF_PASS;
}

enum anx_pmf_tick anx_pmf_poll(struct anx_pmf *p, uint64_t now, uint8_t out[4])
{
	if (!p->query)
		return ANX_PMF_IDLE;
	if (now - p->query_sent < ANX_PMF_QUERY_RETRY_MS)
		return ANX_PMF_WAIT;
	/* the questions are counted, not the time: during a scan nobody asks and nobody hears, and a forged frame at its
	 * start would end the association with it */
	if (p->asked >= ANX_PMF_QUERY_TRIES) {
		p->query = 0;
		return ANX_PMF_LOST;
	}
	p->asked++;
	p->query_sent = now;
	query_body(p, out);
	return ANX_PMF_SEND;
}

uint32_t anx_pmf_comeback_ms(const uint8_t *e, size_t len)
{
	for (; len >= 2 && len >= 2 + (size_t)e[1]; len -= 2 + (size_t)e[1], e += 2 + (size_t)e[1])
		if (e[0] == ELEM_TIMEOUT && e[1] == 5 && e[2] == TIMEOUT_COMEBACK) {
			uint64_t tu = e[3] | e[4] << 8 | e[5] << 16 | (uint64_t)e[6] << 24;
			uint64_t ms = tu * 1024 / 1000;
			return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
		}
	return 0;
}
