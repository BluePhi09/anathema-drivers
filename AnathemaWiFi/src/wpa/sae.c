/*
 * SAE for the Anathema Wi-Fi backends; see sae.h.
 *
 * The steps of anx_sae_pwe_from_pt(), anx_sae_commit_values(), take_commit() and confirm_mac() follow
 * ieee80211_sae_derive_password_elem(), _derive_commit_elem(), _verify_commit_elem(), _derive_shared_secret(),
 * _derive_secret_keys() and _verify_confirm() in OpenBSD sys/net80211/ieee80211_sae.c (rev 1.1). Other than there,
 * numbers modulo the group's order are added at full length whatever their leading zeros, and a coordinate is held
 * against the prime, not the order. The way from a password to its point, the tokens and the order of the frames are
 * our own, from the standard. The OpenBSD copyright and licence follow.
 *
 * Copyright (c) 2026 Stefan Sperling <stsp@openbsd.org>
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
 */
#include "../crypto/obsd_compat.h"
#include "../crypto/sha2.h"
#include "../crypto/sha1.h"
#include "../crypto/hmac.h"
#include "../crypto/ec_p256_m31.h"
#include "sae.h"

enum { ALG_SAE = 3, GROUP = 19, ST_OK = 0, ST_TOKEN = 76, ST_H2E = 126, EL_EXT = 255, EXT_REJECTED = 92, EXT_TOKEN = 93 };
enum { TRIES = 40 };            /* of hunting and pecking: always all of them, 12.4.4.2.2 */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wle16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* numbers of 32 bytes, big endian; none of these branches on their values */
static unsigned sub32(uint8_t *d, const uint8_t *a, const uint8_t *b)   /* d = a - b; 1 when a < b */
{
	unsigned c = 0;

	for (int i = 31; i >= 0; i--) {
		unsigned v = (unsigned)a[i] - b[i] - c;
		d[i] = (uint8_t)v;
		c = v >> 8 & 1;
	}
	return c;
}

static unsigned add32(uint8_t *d, const uint8_t *a, const uint8_t *b)
{
	unsigned c = 0;

	for (int i = 31; i >= 0; i--) {
		c += (unsigned)a[i] + b[i];
		d[i] = (uint8_t)c;
		c >>= 8;
	}
	return c;
}

static void pick(unsigned yes, uint8_t *d, const uint8_t *a, size_t n)  /* d = a when YES is 1 */
{
	uint8_t m = (uint8_t)-yes;

	for (size_t i = 0; i < n; i++)
		d[i] ^= m & (d[i] ^ a[i]);
}

static const uint8_t *order(void)
{
	size_t n;

	return br_ec_p256_m31.order(GROUP, &n);
}

static const uint8_t one[32] = { [31] = 1 };

/* 1 when 1 < a < r */
static int scalar_good(const uint8_t *a)
{
	uint8_t t[32];
	int ok = (int)(sub32(t, one, a) & sub32(t, a, order()));

	explicit_bzero(t, sizeof t);
	return ok;
}

/* d = a + b modulo r, both below r */
static void add_mod(uint8_t *d, const uint8_t *a, const uint8_t *b)
{
	uint8_t s[32], t[32];
	unsigned c = add32(s, a, b), less = sub32(t, s, order());

	pick(c | (less ^ 1), s, t, 32);
	memcpy(d, s, 32);
	explicit_bzero(s, sizeof s);
	explicit_bzero(t, sizeof t);
}

void anx_kdf_sha256(const uint8_t *key, size_t key_len, const char *label, const uint8_t *context, size_t context_len,
    uint8_t *out, size_t len)
{
	HMAC_SHA256_CTX ctx;
	uint8_t digest[32], n[2], bits[2];

	wle16(bits, (uint16_t)(len * 8));
	for (uint16_t i = 1; len; i++) {
		size_t k = len < 32 ? len : 32;

		wle16(n, i);
		HMAC_SHA256_Init(&ctx, key, (u_int)key_len);
		HMAC_SHA256_Update(&ctx, n, 2);
		HMAC_SHA256_Update(&ctx, (const uint8_t *)label, (u_int)strlen(label));
		HMAC_SHA256_Update(&ctx, context, (u_int)context_len);
		HMAC_SHA256_Update(&ctx, bits, 2);
		HMAC_SHA256_Final(digest, &ctx);
		memcpy(out, digest, k);
		out += k;
		len -= k;
	}
	explicit_bzero(&ctx, sizeof ctx);
	explicit_bzero(digest, sizeof digest);
}

static void hmac256(uint8_t out[32], const uint8_t *key, size_t key_len, const void *a, size_t an, const void *b, size_t bn,
    const void *c, size_t cn)
{
	HMAC_SHA256_CTX ctx;

	HMAC_SHA256_Init(&ctx, key, (u_int)key_len);
	HMAC_SHA256_Update(&ctx, (const uint8_t *)a, (u_int)an);
	if (bn)
		HMAC_SHA256_Update(&ctx, (const uint8_t *)b, (u_int)bn);
	if (cn)
		HMAC_SHA256_Update(&ctx, (const uint8_t *)c, (u_int)cn);
	HMAC_SHA256_Final(out, &ctx);
	explicit_bzero(&ctx, sizeof ctx);
}

/* MAX(a, b) || MIN(a, b) */
static void two_macs(uint8_t m[12], const uint8_t a[6], const uint8_t b[6])
{
	int first = memcmp(a, b, 6) > 0;

	memcpy(m, first ? a : b, 6);
	memcpy(m + 6, first ? b : a, 6);
}

/* 12.4.4.2.2, hunting and pecking. Every password takes the same way: all tries are made, the first good one stays */
static int pwe_hunt(uint8_t pwe[65], const uint8_t a[6], const uint8_t b[6], const char *pass, size_t pass_len)
{
	uint8_t macs[12], seed[32], x[32], pt[65], prime[33];
	unsigned found = 0;

	two_macs(macs, a, b);
	memset(prime, 0, sizeof prime);
	br_ec_p256_m31.prime(GROUP, prime, sizeof prime);
	memset(pwe, 0, 65);
	for (uint8_t n = 1; n <= TRIES; n++) {
		hmac256(seed, macs, 12, pass, pass_len, &n, 1, NULL, 0);
		anx_kdf_sha256(seed, 32, "SAE Hunting and Pecking", prime + 1, 32, x, 32);   /* prime() puts a 4 first */
		unsigned good = anx_p256_from_x(pt, x, seed[31] & 1);
		pick(good & (found ^ 1), pwe, pt, 65);
		found |= good;
	}
	explicit_bzero(seed, sizeof seed);
	explicit_bzero(x, sizeof x);
	explicit_bzero(pt, sizeof pt);
	return found ? 0 : -1;
}

int anx_sae_pt(uint8_t pt[65], const uint8_t *ssid, size_t ssid_len, const char *pass, size_t pass_len, const char *id,
    size_t id_len)
{
	static const char label[2][26] = { "SAE Hash to Element u1 P1", "SAE Hash to Element u2 P2" };
	uint8_t seed[32], v[64], p2[65], n;
	int ok;

	hmac256(seed, ssid, ssid_len, pass, pass_len, id, id_len, NULL, 0);
	for (int i = 0; i < 2; i++) {           /* HKDF-Expand to 48 bytes */
		n = 1;
		hmac256(v, seed, 32, label[i], 25, &n, 1, NULL, 0);
		n = 2;
		hmac256(v + 32, seed, 32, v, 32, label[i], 25, &n, 1);
		anx_p256_map(i ? p2 : pt, v);
	}
	ok = (int)br_ec_p256_m31.add(pt, p2, 65, GROUP);
	explicit_bzero(seed, sizeof seed);
	explicit_bzero(v, sizeof v);
	explicit_bzero(p2, sizeof p2);
	return ok ? 0 : -1;
}

int anx_sae_pwe_from_pt(uint8_t pwe[65], const uint8_t pt[65], const uint8_t a[6], const uint8_t b[6])
{
	static const uint8_t salt[32];
	uint8_t macs[12], v[32], r1[32], t[32];

	two_macs(macs, a, b);
	hmac256(v, salt, 32, macs, 12, NULL, 0, NULL, 0);
	/* v modulo (r - 1), plus 1: r - 1 is over half of the range, so taking it off once is enough */
	sub32(r1, order(), one);
	pick(sub32(t, v, r1) ^ 1, v, t, 32);
	add32(v, v, one);
	memcpy(pwe, pt, 65);
	return br_ec_p256_m31.mul(pwe, 65, v, 32, GROUP) ? 0 : -1;
}

int anx_sae_start(struct anx_sae *s, int h2e, const uint8_t own[6], const uint8_t bssid[6], const uint8_t *ssid,
    size_t ssid_len, const char *pass, size_t pass_len)
{
	uint8_t pt[65];
	int r;

	anx_sae_wipe(s);
	if (!pass_len || !ssid_len || ssid_len > 32)
		return -1;
	s->h2e = h2e;
	if (h2e) {
		r = anx_sae_pt(pt, ssid, ssid_len, pass, pass_len, NULL, 0) || anx_sae_pwe_from_pt(s->pwe, pt, own, bssid) ? -1 : 0;
		explicit_bzero(pt, sizeof pt);
	} else {
		r = pwe_hunt(s->pwe, own, bssid, pass, pass_len);
	}
	if (r)
		anx_sae_wipe(s);
	return r;
}

int anx_sae_commit_values(struct anx_sae *s, const uint8_t rand[32], const uint8_t mask[32])
{
	uint8_t e[65];
	int ok;

	if (!scalar_good(rand) || !scalar_good(mask))
		return -1;
	add_mod(s->scalar, rand, mask);
	if (!scalar_good(s->scalar))
		return -1;
	/* the element: minus mask times the password's point */
	memcpy(e, s->pwe, 65);
	ok = (int)br_ec_p256_m31.mul(e, 65, mask, 32, GROUP) & br_ec_p256_m31.invert(GROUP, e, 65);
	if (ok) {
		memcpy(s->element, e + 1, 64);
		memcpy(s->rand, rand, 32);
		s->state = ANX_SAE_COMMITTED;
	}
	explicit_bzero(e, sizeof e);
	return ok ? 0 : -1;
}

int anx_sae_commit(struct anx_sae *s, const uint8_t random[64])
{
	return anx_sae_commit_values(s, random, random + 32);
}

size_t anx_sae_commit_body(const struct anx_sae *s, uint8_t out[ANX_SAE_FRAME_MAX])
{
	size_t o = 8;

	if (s->state != ANX_SAE_COMMITTED)
		return 0;
	wle16(out, ALG_SAE);
	wle16(out + 2, 1);
	wle16(out + 4, s->h2e ? ST_H2E : ST_OK);
	wle16(out + 6, GROUP);
	if (s->token_len && !s->h2e) {
		memcpy(out + o, s->token, s->token_len);
		o += s->token_len;
	}
	memcpy(out + o, s->scalar, 32);
	memcpy(out + o + 32, s->element, 64);
	o += 96;
	if (s->token_len && s->h2e) {
		out[o++] = EL_EXT;
		out[o++] = (uint8_t)(s->token_len + 1);
		out[o++] = EXT_TOKEN;
		memcpy(out + o, s->token, s->token_len);
		o += s->token_len;
	}
	return o;
}

static void confirm_mac(uint8_t out[32], const uint8_t *kck, const uint8_t num[2], const uint8_t *s1, const uint8_t *e1,
    const uint8_t *s2, const uint8_t *e2)
{
	HMAC_SHA256_CTX ctx;

	HMAC_SHA256_Init(&ctx, kck, 32);
	HMAC_SHA256_Update(&ctx, num, 2);
	HMAC_SHA256_Update(&ctx, s1, 32);
	HMAC_SHA256_Update(&ctx, e1, 64);
	HMAC_SHA256_Update(&ctx, s2, 32);
	HMAC_SHA256_Update(&ctx, e2, 64);
	HMAC_SHA256_Final(out, &ctx);
	explicit_bzero(&ctx, sizeof ctx);
}

size_t anx_sae_confirm_body(struct anx_sae *s, uint8_t out[ANX_SAE_FRAME_MAX])
{
	if (s->state != ANX_SAE_CONFIRMED || s->confirms == 0xffff)
		return 0;
	s->confirms++;
	wle16(out, ALG_SAE);
	wle16(out + 2, 2);
	wle16(out + 4, ST_OK);
	wle16(out + 6, s->confirms);
	confirm_mac(out + 8, s->kck, out + 6, s->scalar, s->element, s->peer_scalar, s->peer_element);
	return 40;
}

/* the access point's scalar and element: refuse what is out of range, off the curve or our own sent back, then make the
 * keys. 0 when good */
static int take_commit(struct anx_sae *s, const uint8_t *f)
{
	static const uint8_t salt[32];
	const uint8_t *scalar = f, *element = f + 32;
	uint8_t a[65], b[65], seed[32], context[32], keys[64];
	uint32_t ok;

	if (!scalar_good(scalar) || !timingsafe_bcmp(scalar, s->scalar, 32) || !timingsafe_bcmp(element, s->element, 64))
		return -1;
	b[0] = 4;
	memcpy(b + 1, element, 64);
	memcpy(a, s->pwe, 65);
	/* K = rand (scalar PWE + element); add() says no to an element off the curve and to a sum of nothing */
	ok = br_ec_p256_m31.mul(a, 65, scalar, 32, GROUP);
	ok &= br_ec_p256_m31.add(a, b, 65, GROUP);
	if (ok & 1)
		ok &= br_ec_p256_m31.mul(a, 65, s->rand, 32, GROUP);
	if (ok & 1) {
		hmac256(seed, salt, 32, a + 1, 32, NULL, 0, NULL, 0);
		add_mod(context, s->scalar, scalar);
		anx_kdf_sha256(seed, 32, "SAE KCK and PMK", context, 32, keys, 64);
		memcpy(s->kck, keys, 32);
		memcpy(s->pmk, keys + 32, 32);
		memcpy(s->pmkid, context, 16);
		memcpy(s->peer_scalar, scalar, 32);
		memcpy(s->peer_element, element, 64);
	}
	explicit_bzero(a, sizeof a);
	explicit_bzero(seed, sizeof seed);
	explicit_bzero(keys, sizeof keys);
	return ok & 1 ? 0 : -1;
}

/* behind a commit: elements, whole ones. With rejected groups we would have to answer for groups we don't have */
static int tail_good(const uint8_t *p, size_t n)
{
	while (n) {
		if (n < 2 || n < 2u + p[1])
			return 0;
		if (p[0] == EL_EXT && p[1] && p[2] == EXT_REJECTED)
			return 0;
		n -= 2u + p[1];
		p += 2u + p[1];
	}
	return 1;
}

static enum anx_sae_result take_token(struct anx_sae *s, const uint8_t *p, size_t n)
{
	/* group, then the token: bare, or in an element of its own */
	if (s->state != ANX_SAE_COMMITTED || n < 3 || le16(p) != GROUP)
		return ANX_SAE_IGNORED;
	p += 2;
	n -= 2;
	if (s->h2e) {
		if (n < 4 || p[0] != EL_EXT || p[2] != EXT_TOKEN || p[1] < 2 || n < 2u + p[1])
			return ANX_SAE_IGNORED;
		n = p[1] - 1u;
		p += 3;
	}
	if (n > (s->h2e ? 254 : sizeof s->token))
		return ANX_SAE_IGNORED;
	if (s->tokens >= ANX_SAE_TOKENS)
		return ANX_SAE_REFUSED;
	s->tokens++;
	memcpy(s->token, p, n);
	s->token_len = (unsigned)n;
	return ANX_SAE_SEND_COMMIT;
}

enum anx_sae_result anx_sae_input(struct anx_sae *s, const uint8_t *f, size_t len)
{
	uint8_t mac[32];
	uint16_t seq, st;
	int same;

	if (len < 6 || le16(f) != ALG_SAE || (s->state != ANX_SAE_COMMITTED && s->state != ANX_SAE_CONFIRMED))
		return ANX_SAE_IGNORED;
	seq = le16(f + 2);
	st = le16(f + 4);
	f += 6;
	len -= 6;
	if (seq == 1) {
		if (s->state != ANX_SAE_COMMITTED)
			return ANX_SAE_IGNORED;         /* one commit counts; ours goes on with the first good one */
		if (st == ST_TOKEN) {
			s->status = st;
			return take_token(s, f, len);
		}
		if (st != ST_OK && st != ST_H2E) {
			s->status = st;
			return ANX_SAE_REFUSED;
		}
		/* the other form than ours means that somebody changed what we heard or said */
		if (st != (s->h2e ? ST_H2E : ST_OK) || len < 98 || le16(f) != GROUP || !tail_good(f + 98, len - 98) ||
		    take_commit(s, f + 2))
			return ANX_SAE_IGNORED;
		s->state = ANX_SAE_CONFIRMED;
		return ANX_SAE_SEND_CONFIRM;
	}
	if (seq != 2 || s->state != ANX_SAE_CONFIRMED)
		return ANX_SAE_IGNORED;
	if (st != ST_OK) {
		s->status = st;
		return ANX_SAE_REFUSED;
	}
	if (len < 34)
		return ANX_SAE_IGNORED;
	confirm_mac(mac, s->kck, f, s->peer_scalar, s->peer_element, s->scalar, s->element);
	same = !timingsafe_bcmp(mac, f + 2, 32);
	explicit_bzero(mac, sizeof mac);
	if (!same)
		return ANX_SAE_IGNORED;
	s->state = ANX_SAE_ACCEPTED;
	return ANX_SAE_DONE;
}

void anx_sae_wipe(struct anx_sae *s)
{
	explicit_bzero(s, sizeof *s);
}

int anx_sae_offers_h2e(const uint8_t *d, size_t len, int *only)
{
	int h2e = 0;

	*only = 0;
	while (d && len >= 2 && len >= 2u + d[1]) {
		if (d[0] == 244 && d[1] >= 1 && d[2] & 0x20)
			h2e = 1;
		if (d[0] == 1 || d[0] == 50)            /* a "rate" of 123 is the demand for it */
			for (int i = 0; i < d[1]; i++)
				if ((d[2 + i] & 0x7f) == 123)
					*only = 1;
		len -= 2u + d[1];
		d += 2u + d[1];
	}
	return h2e;
}

static int offers(const uint8_t *r, size_t len, uint8_t akm, int *must)
{
	static const uint8_t ccmp[4] = { 0x00, 0x0f, 0xac, 4 };
	const uint8_t want[4] = { 0x00, 0x0f, 0xac, akm };
	size_t o = 8;
	int found[2] = { 0, 0 };

	*must = 0;
	if (!r || len < 10 || r[0] != 48 || 2 + (size_t)r[1] > len || memcmp(r + 4, ccmp, 4))
		return 0;
	len = 2 + (size_t)r[1];
	for (int k = 0; k < 2; k++) {                   /* the pairwise ciphers, then the key managements */
		if (o + 2 > len)
			return 0;
		size_t n = le16(r + o);
		o += 2;
		if (n > (len - o) / 4)
			return 0;
		for (; n; n--, o += 4)
			found[k] |= !memcmp(r + o, k ? want : ccmp, 4);
	}
	if (o + 2 <= len)
		*must = le16(r + o) >> 6 & 1;
	return found[0] && found[1];
}

int anx_sae_offered(const uint8_t *r, size_t len, int *must) { return offers(r, len, 8, must); }
int anx_rsn_offers_psk(const uint8_t *r, size_t len) { int must; return offers(r, len, 2, &must); }
