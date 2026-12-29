/* SAE against published vectors, then against itself as the access point, then against somebody who wants in */
#include <stdio.h>
#include <stdlib.h>
#include "../../src/crypto/obsd_compat.h"
#include "../../src/crypto/sha2.h"
#include "../../src/crypto/sha1.h"
#include "../../src/crypto/hmac.h"
#include "../../src/crypto/ec_p256_m31.h"
#include "../../src/wpa/sae.h"
#include "sae_vectors.h"
static int bad;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); } } while (0)
static void rnd(uint8_t *p, size_t n) { while (n--) *p++ = (uint8_t)(rand() >> 7); }
static const uint8_t NAME[] = "byteme";
static const uint8_t R[32] = { 0xff,0xff,0xff,0xff,0,0,0,0,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xbc,0xe6,0xfa,0xad,0xa7,0x17,0x9e,0x84,0xf3,0xb9,0xca,0xc2,0xfc,0x63,0x25,0x51 };

/* both sides up to their commits */
static void pair(struct anx_sae *a, struct anx_sae *b, int h2e, const char *pa, const char *pb)
{
	uint8_t r[64];
	T(!anx_sae_start(a, h2e, J10_A, J10_B, NAME, 6, pa, strlen(pa)), "start");
	T(!anx_sae_start(b, h2e, J10_B, J10_A, NAME, 6, pb, strlen(pb)), "start");
	rnd(r, 64); r[0] = r[32] = 0x7f; T(!anx_sae_commit(a, r), "commit");
	rnd(r, 64); r[0] = r[32] = 0x7e; T(!anx_sae_commit(b, r), "commit");
}

static void vectors(void)
{
	struct anx_sae s; uint8_t f[ANX_SAE_FRAME_MAX], pt[65], pwe[65], u[48];
	const char *pw = "mekmitasdigoat", *id = "psk4internet";
	T(!anx_sae_start(&s, 0, J10_A, J10_B, NAME, 6, pw, strlen(pw)), "start");
	T(!anx_sae_commit_values(&s, J10_RAND, J10_MASK), "values");
	T(anx_sae_commit_body(&s, f) == 104 && !memcmp(f + 6, J10_COMMIT, 98) && !memcmp(f, "\3\0\1\0\0\0", 6), "J.10: our commit");
	memcpy(f + 6, J10_PEER, 98);
	T(anx_sae_input(&s, f, 104) == ANX_SAE_SEND_CONFIRM, "J.10: its commit");
	T(!memcmp(s.kck, J10_KCK, 32), "J.10: KCK"); T(!memcmp(s.pmk, J10_PMK, 32), "J.10: PMK"); T(!memcmp(s.pmkid, J10_PMKID, 16), "J.10: PMKID");
	T(anx_sae_confirm_body(&s, f) == 40 && !memcmp(f, "\3\0\2\0\0\0\1\0", 8) && !memcmp(f + 8, J10_CONFIRM, 32), "our confirm");
	memcpy(f + 8, J10_PEER_CONFIRM, 32); T(anx_sae_input(&s, f, 40) == ANX_SAE_DONE, "its confirm");
	uint8_t ctx[76], ptk[48]; for (int i = 0; i < 76; i++) ctx[i] = (uint8_t)i;
	anx_kdf_sha256(J10_PMK, 32, "Pairwise key expansion", ctx, 76, ptk, 48); T(!memcmp(ptk, KDF_384, 48), "KDF");
	T(!anx_sae_pt(pt, NAME, 6, pw, strlen(pw), id, strlen(id)) && !anx_sae_pwe_from_pt(pwe, pt, H2E_A, H2E_B) && !memcmp(pwe + 1, H2E_PWE, 64), "hash-to-element");
	T(!anx_sae_pwe_from_pt(pwe, pt, H2E_B, H2E_A) && !memcmp(pwe + 1, H2E_PWE, 64), "the same from the other side");
	for (size_t i = 0; i < sizeof MAP / sizeof *MAP; i++) {
		memset(u, 0, 16); memcpy(u + 16, MAP[i].u, 32);
		anx_p256_map(pt, u);
		T(pt[0] == 4 && !memcmp(pt + 1, MAP[i].p, 64), "RFC 9380 point %zu", i);
	}
	/* u = p + 1 and p^1.5: longer than the prime. u = 0 has a rule of its own (m is 0) */
	static const uint8_t P1[32] = { 0xff,0xff,0xff,0xff,0,0,0,1, [20] = 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
	uint8_t a[65], b[65];
	memset(u, 0, 48); u[47] = 1; anx_p256_map(a, u);
	memcpy(u + 16, P1, 32); for (int i = 47; !++u[i]; i--) ;
	anx_p256_map(b, u); T(!memcmp(a, b, 65), "u modulo p");
	memset(u, 0, 48); anx_p256_map(a, u);
	T(a[0] == 4 && !memcmp(a + 1, MAP_ZERO, 64), "u = 0");
	memcpy(u + 16, P1, 32); anx_p256_map(a, u); memset(u, 0, 48); anx_p256_map(b, u); T(!memcmp(a, b, 65), "u = p is u = 0");
	T(!anx_p256_from_x(a, P1, 0), "x = p is refused");
	for (size_t i = 0; i < sizeof HUNT / sizeof *HUNT; i++)
		T(!anx_sae_start(&s, 0, J10_A, J10_B, NAME, 6, HUNT[i].pass, strlen(HUNT[i].pass)) && !memcmp(s.pwe + 1, HUNT[i].p, 64), "hunting for '%s'", HUNT[i].pass);
	/* SHA-256 of a long text that ends anywhere in a block, against itself in pieces */
	uint8_t text[300], d1[32], d2[32]; SHA2_CTX c; rnd(text, 300);
	for (int n = 0; n < 300; n++) {
		SHA256Init(&c); SHA256Update(&c, text, n); SHA256Final(d1, &c);
		SHA256Init(&c); for (int i = 0; i < n; i++) SHA256Update(&c, text + i, 1); SHA256Final(d2, &c);
		T(!memcmp(d1, d2, 32), "sha256 of %d", n);
	}
	SHA256Init(&c); SHA256Update(&c, "abc", 3); SHA256Final(d1, &c);
	T(!memcmp(d1, "\xba\x78\x16\xbf\x8f\x01\xcf\xea\x41\x41\x40\xde\x5d\xae\x22\x23\xb0\x03\x61\xa3\x96\x17\x7a\x9c\xb4\x10\xff\x61\xf2\x00\x15\xad", 32), "sha256(abc)");
}

static void exchange(int h2e)
{
	struct anx_sae a, b; uint8_t f[ANX_SAE_FRAME_MAX], g[ANX_SAE_FRAME_MAX]; size_t n, m;
	for (int i = 0; i < 40; i++) {
		pair(&a, &b, h2e, "anathema1", "anathema1");
		n = anx_sae_commit_body(&a, f); m = anx_sae_commit_body(&b, g);
		T(f[4] == (h2e ? 126 : 0), "status of the form");
		T(anx_sae_confirm_body(&a, f) == 0, "a confirm before a commit"); anx_sae_commit_body(&a, f);
		T(anx_sae_input(&b, f, n) == ANX_SAE_SEND_CONFIRM && anx_sae_input(&a, g, m) == ANX_SAE_SEND_CONFIRM, "commits");
		T(anx_sae_input(&a, g, m) == ANX_SAE_IGNORED, "a second commit");
		n = anx_sae_confirm_body(&a, f);
		n = anx_sae_confirm_body(&a, f);         /* the first was lost: another number, still good */
		m = anx_sae_confirm_body(&b, g);
		T(f[6] == 2 && n == 40 && m == 40, "confirms");
		T(anx_sae_input(&a, f, n) == ANX_SAE_IGNORED, "our own confirm sent back");
		for (size_t k = 6; k < 40; k++) { g[k] ^= 4; T(anx_sae_input(&a, g, m) == ANX_SAE_IGNORED, "a changed confirm, byte %zu", k); g[k] ^= 4; }
		T(anx_sae_input(&a, g, 39) == ANX_SAE_IGNORED, "a short confirm");
		T(a.state != ANX_SAE_ACCEPTED, "not yet");
		T(anx_sae_input(&b, f, n) == ANX_SAE_DONE && anx_sae_input(&a, g, m) == ANX_SAE_DONE, "done");
		T(!memcmp(a.pmk, b.pmk, 32) && !memcmp(a.pmkid, b.pmkid, 16), "the same PMK");
		T(anx_sae_input(&a, g, m) == ANX_SAE_IGNORED && anx_sae_confirm_body(&a, f) == 0, "after the end");
	}
	/* another password: commits go through, no confirm does */
	pair(&a, &b, h2e, "anathema1", "anathema2");
	n = anx_sae_commit_body(&a, f); m = anx_sae_commit_body(&b, g);
	T(anx_sae_input(&b, f, n) == ANX_SAE_SEND_CONFIRM && anx_sae_input(&a, g, m) == ANX_SAE_SEND_CONFIRM, "commits");
	m = anx_sae_confirm_body(&b, g); T(anx_sae_input(&a, g, m) == ANX_SAE_IGNORED && a.state == ANX_SAE_CONFIRMED, "a wrong password");
	g[4] = 15; T(anx_sae_input(&a, g, m) == ANX_SAE_REFUSED && a.status == 15, "it tells us so");
}

/* what an RSN element says */
static void offers(void)
{
	uint8_t r[] = { 48, 24, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 2, 0, 0, 0x0f, 0xac, 2, 0, 0x0f, 0xac, 8, 0x80, 0 }; int must;
	T(anx_sae_offered(r, 26, &must) && !must, "mixed"); r[24] = 0xc0; T(anx_sae_offered(r, 26, &must) && must, "required");
	for (size_t n = 0; n < 26; n++) { uint8_t *c = malloc(n + !n); memcpy(c, r, n); T(!anx_sae_offered(c, n, &must), "%zu bytes", n); free(c); }
	r[23] = 6; T(!anx_sae_offered(r, 26, &must), "no SAE"); r[23] = 8; r[13] = 2; T(!anx_sae_offered(r, 26, &must), "TKIP"); r[13] = 4; r[7] = 2; T(!anx_sae_offered(r, 26, &must), "TKIP for groups"); r[7] = 4;
	r[14] = 0xff; r[15] = 0xff; T(!anx_sae_offered(r, 26, &must), "65535 key managements"); T(!anx_sae_offered(NULL, 0, &must), "none");
}

static void attacks(int h2e)
{
	struct anx_sae a, b; uint8_t g[ANX_SAE_FRAME_MAX + 8], h[ANX_SAE_FRAME_MAX + 8], x[64]; size_t m;
	pair(&a, &b, h2e, "anathema1", "anathema1");
	m = anx_sae_commit_body(&b, g);
#define NO(what) T(anx_sae_input(&a, h, m) == ANX_SAE_IGNORED && a.state == ANX_SAE_COMMITTED, "%s taken", what); memcpy(h, g, m)
	memcpy(h, g, m); memcpy(h + 8, a.scalar, 32); NO("our own scalar");
	memcpy(h + 40, a.element, 64); NO("our own element");
	memset(h + 8, 0, 32); NO("scalar 0");
	memset(h + 8, 0, 32); h[39] = 1; NO("scalar 1");
	memcpy(h + 8, R, 32); NO("scalar r");
	memcpy(h + 8, R, 32); h[39]++; NO("scalar r + 1");
	memset(h + 8, 0xff, 32); NO("scalar 2^256 - 1");
	memset(h + 40, 0, 64); NO("element 0, 0");
	memset(h + 40, 0xff, 64); NO("element beyond the prime");
	h[103] ^= 1; NO("a point off the curve");
	h[40] ^= 1; NO("a point off the curve (x)");
	h[6] = 20; NO("group 20");
	h[4] = h2e ? 0 : 126; NO("the other form");
	h[0] = 0; NO("open system");
	h[2] = 2; NO("a confirm");
	T(anx_sae_input(&a, g, m - 1) == ANX_SAE_IGNORED, "a short commit");
	for (size_t n = 0; n < m; n++) T(anx_sae_input(&a, g, n) == ANX_SAE_IGNORED, "%zu bytes", n);
	/* element = -(scalar PWE): the sum is nothing, and everybody would know the key */
	uint8_t e[65]; memcpy(e, a.pwe, 65);
	T(br_ec_p256_m31.mul(e, 65, g + 8, 32, 19) && br_ec_p256_m31.invert(19, e, 65), "sum"); memcpy(h + 40, e + 1, 64); NO("a sum of nothing");
	/* element = scalar PWE: the doubling inside the addition; the owner of the password may do that */
	h[m] = 255; h[m + 1] = 1; h[m + 2] = 92; T(anx_sae_input(&a, h, m + 3) == ANX_SAE_IGNORED, "rejected groups");
	h[m + 1] = 9; T(anx_sae_input(&a, h, m + 3) == ANX_SAE_IGNORED, "an element longer than the frame");
	/* tokens: at most two, nothing longer than fits, the scalar stays */
	for (int len = 1; len <= 256; len += 51) {
		uint8_t t[300] = { 3, 0, 1, 0, 76, 0, 19, 0 }, c[ANX_SAE_FRAME_MAX]; size_t o = 8, l;
		pair(&a, &b, h2e, "anathema1", "anathema1");
		if (h2e) { t[o++] = 255; t[o++] = (uint8_t)(len + 1); t[o++] = 93; }
		memset(t + o, 0xa5, len);
		if (len > (h2e ? 254 : 255)) { T(anx_sae_input(&a, t, o + len) == ANX_SAE_IGNORED, "a token too long"); break; }
		memcpy(x, a.element, 64);
		T(anx_sae_input(&a, t, o + len) == ANX_SAE_SEND_COMMIT, "token of %d", len);
		l = anx_sae_commit_body(&a, c); T(l == 104 + (h2e ? 3 : 0) + (size_t)len && !memcmp(x, a.element, 64), "with the token: %zu", l);
		T(h2e ? c[104] == 255 && c[105] == len + 1 && c[106] == 93 && c[107] == 0xa5 && !memcmp(c + 8, a.scalar, 32) : c[8] == 0xa5 && !memcmp(c + 8 + len, a.scalar, 32), "its place");
		T(anx_sae_input(&a, t, o + len) == ANX_SAE_SEND_COMMIT && anx_sae_input(&a, t, o + len) == ANX_SAE_REFUSED, "tokens without end");
	}
	/* a commit that says no */
	pair(&a, &b, h2e, "anathema1", "anathema1"); m = anx_sae_commit_body(&b, g); g[4] = 77;
	T(anx_sae_input(&a, g, m) == ANX_SAE_REFUSED && a.status == 77, "status 77");
	/* noise of every length */
	for (int i = 0; i < 20000; i++) { size_t n = (size_t)rand() % sizeof h; rnd(h, n); if (n > 8) { h[0] = 3; h[1] = h[3] = 0; h[2] = 1; h[5] = 0; h[4] = i & 1 ? 76 : h2e ? 126 : 0; h[6] = 19; h[7] = 0; }
		if (i % 50 == 0) pair(&a, &b, h2e, "x", "x"); T(anx_sae_input(&a, h, n) != ANX_SAE_SEND_CONFIRM, "noise taken"); }
}

int main(void)
{
	static const uint8_t zero[sizeof(struct anx_sae)]; struct anx_sae s; uint8_t r[64]; int only;
	/* Test cleanup before any fixture depends on it for initialization. */
	struct anx_sae scratch;
	memset(&scratch, 0xa5, sizeof scratch);
	anx_sae_wipe(&scratch);
	T(!memcmp(&scratch, zero, sizeof scratch), "scratch state was not cleared");
	if (bad) return 1;
	srand(1); vectors(); offers(); for (int h = 0; h < 2; h++) { exchange(h); attacks(h); }
	T(anx_sae_start(&s, 0, J10_A, J10_B, NAME, 6, "", 0) && anx_sae_start(&s, 0, J10_A, J10_B, NAME, 0, "x", 1), "nothing as a password or name");
	/* random numbers that cannot be used */
	anx_sae_start(&s, 0, J10_A, J10_B, NAME, 6, "x", 1);
	memset(r, 0, 64); T(anx_sae_commit(&s, r), "0"); r[31] = r[63] = 1; T(anx_sae_commit(&s, r), "1"); memset(r, 0xff, 64); T(anx_sae_commit(&s, r), "over r");
	memset(r, 0, 64); r[31] = 5; memcpy(r + 32, R, 32); r[63] -= 5; T(anx_sae_commit(&s, r), "scalar 0"); r[63]++; T(anx_sae_commit(&s, r), "scalar 1");
	r[63]++; T(!anx_sae_commit(&s, r) && s.scalar[31] == 2 && !s.scalar[0], "scalar 2 of a sum over r");
	/* short numbers: 5 + a full one, both ways round */
	memset(r, 0, 64); r[31] = 5; memset(r + 32, 0x70, 32); T(!anx_sae_commit(&s, r) && s.scalar[0] == 0x70 && s.scalar[31] == 0x75, "a short number first");
	anx_sae_wipe(&s); T(!memcmp(&s, zero, sizeof s), "wiped");
	static const uint8_t ies[] = { 0, 1, 'a', 1, 3, 0x82, 0xfb, 0x84, 244, 1, 0x20 };
	T(anx_sae_offers_h2e(ies, sizeof ies, &only) && only, "h2e only"); T(!anx_sae_offers_h2e(ies, 8, &only) && only, "no RSNX");
	T(!anx_sae_offers_h2e(ies, 10, &only), "cut off"); T(!anx_sae_offers_h2e(ies, 3, &only) && !only, "plain");
	printf("test_sae: %d failed\n", bad); return bad != 0;
}
