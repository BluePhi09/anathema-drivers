/* SPDX-License-Identifier: MIT */
/* Host test of front.c: a made-up chip that forgets everything at each loss, a made-up service, random order. The rule: after every
 * return the chip has exactly the settings the service was told it has, every command got one answer, no connection stays open. */
#include "front.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned long checks, bad; static struct front F; static uint64_t T;
#define CK(x) do { checks++; if (!(x)) { if (bad++ < 12) printf("line %d: %s (time %lu)\n", __LINE__, #x, (unsigned long)T); } } while (0)
/* chip */
static struct { bool on; uint8_t mask[8], name, addr[6], scan, set[3]; int nal; uint8_t al[8][7]; int conns; } chip, want;
static uint8_t q[64][300]; static size_t ql[64]; static int qn, silent, replies[65536], asked[65536], hostconn, hostacl; static uint16_t hc[8];
static void answer(uint16_t op, uint8_t st) { uint8_t e[] = { 0x0e, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), st }; if (qn < 64) { memcpy(q[qn], e, 6); ql[qn++] = 6; } }
static uint8_t apply(typeof(chip) *c, const uint8_t *p) {
	switch (p[0] | p[1] << 8) {
	case 0x0c03: { bool on = c->on; memset(c, 0, sizeof *c); c->on = on; return 0; }
	case 0x2001: memcpy(c->mask, p + 3, 8); return 0; case 0x0c13: c->name = p[3]; return 0; case 0x2005: if (c->scan) return 0x0c; memcpy(c->addr, p + 3, 6); return 0;
	case 0x200c: if (c->scan == p[3] && 0) return 0x0c; c->scan = p[3]; return 0; case 0x2036: c->set[p[3] % 3] = p[4]; return 0;
	case 0x2010: c->nal = 0; memset(c->al, 0, sizeof c->al); return 0;
	case 0x2011: for (int i = 0; i < c->nal; i++) if (!memcmp(c->al[i], p + 3, 7)) return 0; if (c->nal == 8) return 7; memcpy(c->al[c->nal++], p + 3, 7); return 0;
	case 0x2012: for (int i = 0; i < c->nal; i++) if (!memcmp(c->al[i], p + 3, 7)) { memmove(c->al[i], c->al[i + 1], (size_t)(--c->nal - i) * 7); memset(c->al[c->nal], 0, 7); return 0; } return 2;
	case 0x1001: return 0; }
	return 1;
}
static void to_chip(void *x, const uint8_t *p, size_t l) { (void)x; CK(l == 3u + p[2]); CK(chip.on); if (silent) return; uint8_t c[300]; memcpy(c, p, l); answer((uint16_t)(p[0] | p[1] << 8), apply(&chip, c)); }
static uint8_t sent[300]; static bool busy;
static void to_host(void *x, bool acl, const uint8_t *p, size_t l) { (void)x;
	if (acl) { CK(l == 4u + (p[2] | p[3] << 8)); hostacl++; return; }
	CK(l == 2u + p[1]);
	if (p[0] == 0x0e) { uint16_t op = (uint16_t)(p[3] | p[4] << 8); replies[op]++; CK(replies[op] == asked[op]); CK(busy && op == (sent[0] | sent[1] << 8)); busy = false; if (!p[5]) { uint8_t r = apply(&want, sent); CK(!r); if (op == 0x0c03) hostconn = 0; } }
	if (p[0] == 0x05) { CK(p[2] == 0); for (int i = 0; i < hostconn; i++) if (hc[i] == (p[3] | p[4] << 8)) { hc[i] = hc[--hostconn]; return; } CK(!"unknown connection ended"); }
	if (p[0] == 0x03 && !p[2]) hc[hostconn++] = (uint16_t)(p[3] | p[4] << 8);

}
static void run(void) { while (qn) { uint8_t e[300]; size_t l = ql[0]; memcpy(e, q[0], l); memmove(q, q + 1, sizeof q - sizeof *q); memmove(ql, ql + 1, sizeof ql - sizeof *ql); qn--;
	size_t a = 0; while (a < l) { size_t n = 1 + (size_t)rand() % 16; if (n > l - a) n = l - a; front_event(&F, e + a, n, T); a += n; } } }
static void ask(uint16_t op, const uint8_t *d, uint8_t n) { if (busy) return; sent[0] = (uint8_t)op; sent[1] = (uint8_t)(op >> 8); sent[2] = n; memcpy(sent + 3, d, n); asked[op]++; busy = true; uint8_t c[300]; memcpy(c, sent, 3u + n); front_command(&F, c, 3u + n, T); }
static void order(unsigned seed) {
	srand(seed); memset(&chip, 0, sizeof chip); memset(&want, 0, sizeof want); memset(replies, 0, sizeof replies); memset(asked, 0, sizeof asked); chip.on = true; want.on = true; qn = silent = hostconn = 0; busy = false; T = 1;
	front_init(&F, 0, to_chip, to_host); front_back(&F, T); uint16_t h = 1;
	for (int i = 0; i < 400; i++) { T += (unsigned)rand() % 400; uint8_t d[32]; for (int k = 0; k < 32; k++) d[k] = (uint8_t)rand();
		switch (rand() % 14) {
		case 0: ask(0x2001, d, 8); break; case 1: ask(0x0c13, d, 1); break; case 2: ask(0x2005, d, 6); break; case 3: d[0] &= 1; ask(0x200c, d, 2); break;
		case 4: d[0] %= 3; ask(0x2036, d, 25); break; case 5: case 6: memset(d, 0, 7); d[1] = (uint8_t)(rand() % 6); ask(rand() % 3 ? 0x2011 : 0x2012, d, 7); break;
		case 7: if (!(rand() % 4)) ask(0x2010, d, 0); break; case 8: if (!(rand() % 8)) ask(0x0c03, d, 0); break; case 9: ask(0x1001, d, 0); break;
		case 10: if (chip.on && F.here && hostconn < 6 && qn < 60) { uint8_t e[13] = { 3, 11, 0, (uint8_t)h++, 0 }; memcpy(q[qn], e, 13); ql[qn++] = 13; } break;
		case 11: if (chip.on) { front_acl(&F, (uint8_t[]){ 1, 0x20, 3, 0, 9 }, 5, T); front_acl(&F, d, 2, T); } break;
		case 12: if (rand() % 3 == 0 && chip.on) { bool half = rand() % 2; if (half) { uint8_t e = 0x0e; front_event(&F, &e, 1, T); } chip.on = false; qn = 0; front_lost(&F, T); CK(!hostconn); } break;
		case 13: if (!chip.on) { memset(&chip, 0, sizeof chip); chip.on = true; front_back(&F, T); } break; }
		if (rand() % 3) run();
		CK(front_tick(&F, T) || qn);
	}
	if (!chip.on) { memset(&chip, 0, sizeof chip); chip.on = true; front_back(&F, T); }
	run(); front_tick(&F, T); run(); CK(!busy); CK(F.here); CK(!F.refused);
	CK(!memcmp(chip.mask, want.mask, 8)); CK(chip.name == want.name); CK(!memcmp(chip.addr, want.addr, 6)); CK(chip.scan == want.scan); CK(!memcmp(chip.set, want.set, 3)); CK(chip.nal == want.nal);
	for (int i = 0; i < want.nal; i++) { bool f = false; for (int k = 0; k < chip.nal; k++) f |= !memcmp(chip.al[k], want.al[i], 7); CK(f); }
}
static void hands(void) {
	uint8_t v[] = { 0x01, 0x10, 0 }, cc[] = { 0x05, 0x04, 13, 1,2,3,4,5,6, 0,0,0,0,0,0,1 };
	order(0); T += 10; silent = 1; ask(0x1001, v, 0); T += 4000; CK(front_tick(&F, T)); T += 2000; CK(!front_tick(&F, T)); silent = 0;     /* no answer: said after 5 s */
	chip.on = false; front_lost(&F, T); CK(!busy);                                          /* a question is answered at once with a failure */
	ask(0x2005, v, 0); CK(busy); T += 3000; CK(front_tick(&F, T)); CK(!busy);                /* away too long */
	front_command(&F, cc, 5, T); CK(F.odd);                                                  /* length wrong */
	chip.on = true; front_back(&F, T); run(); CK(F.here); (void)cc;
}
static void noise(unsigned seed) { srand(seed); for (int i = 0; i < 3000; i++) { uint8_t d[600]; size_t n = (size_t)rand() % sizeof d; for (size_t k = 0; k < n; k++) d[k] = (uint8_t)(rand() % 5 ? rand() : 0x0e); T += (unsigned)rand() % 700;
	switch (rand() % 6) { case 0: case 1: front_event(&F, d, n, T); break; case 2: front_acl(&F, d, n, T); break; case 3: front_command(&F, d, n % 260, T); break; case 4: front_lost(&F, T); break; case 5: front_back(&F, T); } front_tick(&F, T);
	checks++; if (F.nkept > FRONT_KEPT || F.nheld > FRONT_HELD || F.nopen > FRONT_HELD || F.nconn > FRONT_CONNS) bad++; } }
static void nochip(void *x, const uint8_t *p, size_t l) { (void)x; (void)p; (void)l; } static void nohost(void *x, bool a, const uint8_t *p, size_t l) { (void)x; (void)a; (void)p; (void)l; }
int main(int c, char **v) { unsigned n = c > 1 ? (unsigned)atoi(v[1]) : 2000; for (unsigned i = 1; i <= n; i++) order(i); hands(); for (unsigned i = 1; i <= n / 10; i++) { front_init(&F, 0, nochip, nohost); noise(i); }
	printf("%lu checks, %lu failed (%d data packets)\n", checks, bad, hostacl); return bad != 0; }
