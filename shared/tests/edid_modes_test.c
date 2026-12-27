// SPDX-License-Identifier: MIT
// shared/edid_modes.h against a set of made-up monitors: what each one must offer and must not. Args: EDID files to print instead.
//   cc -std=c11 -Wall -Wextra -fsanitize=address,undefined shared/tests/edid_modes_test.c -o t && ./t
#include "../edid_modes.h"
#include "edid_build.h"
#include <stdio.h>
#include <stdlib.h>

static struct AnMode m[128]; static struct AnEdidInfo in; static int n, bad; static const char *who;
static void take(const EB *e, const char *name) {
	who = name;
	if (getenv("EDIDS")) { char p[256]; snprintf(p, sizeof p, "%s/%s.bin", getenv("EDIDS"), name); FILE *f = fopen(p, "wb"); if (f) { fwrite(e->b, 128, (size_t)e->blocks, f); fclose(f); } }
	n = anEdidModes(e->b, 128u * (size_t)e->blocks, m, 128, &in); }
static const struct AnMode *find(int w, int h, int mHz) {
	for (int i = 0; i < n; i++) { int d = (int)anMilliHz(&m[i].t) - mHz; if (m[i].t.h == w && m[i].t.v == h && d >= -12 && d <= 12) return &m[i]; }
	return NULL;
}
#define CHECK(x) do { if (!(x)) { printf("FAIL %s, line %d: %s\n", who, __LINE__, #x); bad++; } } while (0)
static void show(void) { for (int i = 0; i < n; i++) printf("  %ux%u %u.%03u Hz, %u kHz%s%s%s\n", m[i].t.h, m[i].t.v, anMilliHz(&m[i].t) / 1000, anMilliHz(&m[i].t) % 1000, m[i].t.kHz, m[i].flags & AN_PREFERRED ? " first" : "", m[i].flags & AN_420_ONLY ? " 4:2:0" : "", m[i].vic ? " code" : ""); }
static void first(int w, int h, int mHz) {
	CHECK(n > 0); if (!n) return;
	int d = (int)anMilliHz(&m[0].t) - mHz, k = 0;
	CHECK(m[0].t.h == w && m[0].t.v == h && d >= -12 && d <= 12 && (m[0].flags & AN_PREFERRED));
	for (int i = 0; i < n; i++) { k += m[i].flags & AN_PREFERRED ? 1 : 0; CHECK(anTimingOk(&m[i].t)); for (int j = 0; j < i; j++) CHECK(memcmp(&m[i].t, &m[j].t, sizeof m[i].t)); }
	CHECK(k == 1);
}
#define P1080 148500, 1920, 88, 44, 280, 1080, 4, 5, 45

int main(int c, char **v)
{
	for (int i = 1; i < c; i++) {
		static uint8_t b[32768]; FILE *f = fopen(v[i], "rb"); if (!f) return 2;
		size_t l = fread(b, 1, sizeof b, f); fclose(f);
		n = anEdidModes(b, l, m, 128, &in); printf("%s: %zu bytes, %d modes, %d blocks (%d bad), TMDS %u kHz, %u-%u Hz\n", v[i], l, n, in.blocks, in.badBlocks, in.tmdsKHz, in.minHz, in.maxHz); show();
	}
	if (c > 1) return 0;
	EB e; uint8_t d[64];

	ebBase(&e, 1); ebBaseDtd(&e, P1080, 0x1e); ebStd(&e, 0, 1280, 3, 60); ebStd(&e, 1, 1680, 0, 60); e.b[35] = 0x21; e.b[36] = 8; ebDone(&e);
	take(&e, "1080p 60"); first(1920, 1080, 60000);
	CHECK(find(1280, 720, 60000)); CHECK(find(1680, 1050, 59954)); CHECK(find(800, 600, 60317)); CHECK(find(640, 480, 59940)); CHECK(find(1024, 768, 60004)); CHECK(n == 6);

	// all of bytes 35 to 37: every established timing but the interlaced one and 1152x870
	ebBase(&e, 1); ebBaseDtd(&e, P1080, 0x1e); e.b[35] = 0xff; e.b[36] = 0xff; e.b[37] = 0x80; ebDone(&e);
	take(&e, "established"); first(1920, 1080, 60000);
	CHECK(find(640, 480, 66667)); CHECK(find(720, 400, 87849)); CHECK(find(720, 400, 70082)); CHECK(find(832, 624, 74551));
	CHECK(find(1280, 1024, 75025)); CHECK(find(800, 600, 56250)); CHECK(n == 16);

	{ // 144 Hz in the base block's second timing, 119.88 and 120 by a code
	static const uint8_t cta[] = {0x42, 16, 63};
	ebBase(&e, 2); ebBaseDtd(&e, P1080, 0x1e); ebBaseDtd(&e, 325670, 1920, 48, 32, 160, 1080, 3, 5, 53, 0x1a); ebCta(&e, cta, 3); ebDone(&e);
	take(&e, "1080p 144"); first(1920, 1080, 60000);
	CHECK(find(1920, 1080, 59940)); CHECK(find(1920, 1080, 120000)); CHECK(find(1920, 1080, 119880)); CHECK(find(1920, 1080, 138191)); CHECK(n == 5); }

	{ // 240 Hz only in the DisplayID block, and that one preferred there: the base block's own first choice still wins
	ebBase(&e, 3); ebBaseDtd(&e, P1080, 0x1e); ebDidStart(&e, 0x20); ebT7(d, 1, 593000, 1920, 48, 32, 160, 1080, 3, 5, 108, 1); ebDid(&e, 0x22, 0, d, 20); ebDidEnd(&e); ebDone(&e);
	take(&e, "1080p 240"); first(1920, 1080, 60000); CHECK(find(1920, 1080, 239980)); CHECK(n == 2); CHECK(in.badBlocks == 0); }

	ebBase(&e, 4); ebBaseDtd(&e, 241500, 2560, 48, 32, 160, 1440, 3, 5, 41, 0x1a); ebDidStart(&e, 0x12); ebT7(d, 0, 645000, 2560, 48, 32, 160, 1440, 3, 5, 157, 0); ebDid(&e, 3, 0, d, 20); ebDidEnd(&e); ebDone(&e);
	take(&e, "1440p 165"); first(2560, 1440, 59951); CHECK(n == 2);
	{ int hz = (int)anMilliHz(&m[1].t); CHECK(hz > 148000 && m[1].t.kHz == 645000); }

	{ // ultrawide: 60 in the base block, 100 behind the codes, 144 by DisplayID's formula (CVT with reduced blanking, version 2)
	static const uint8_t cta[] = {0x41, 16}, f[6] = {2, 0x6f, 0x0d, 0x9f, 0x05, 143};
	ebBase(&e, 5); ebBaseDtd(&e, 319750, 3440, 48, 32, 160, 1440, 3, 10, 41, 0x1a); ebCta(&e, cta, 2); ebCtaDtd(&e, 543500, 3440, 48, 32, 160, 1440, 3, 10, 69);
	ebDidStart(&e, 0x20); ebDid(&e, 0x24, 0, f, 6); ebDidEnd(&e); ebDone(&e);
	take(&e, "3440x1440"); first(3440, 1440, 59973); int a = 0, b = 0; for (int i = 0; i < n; i++) if (m[i].t.h == 3440) { int hz = (int)anMilliHz(&m[i].t) / 1000; a += hz == 100 || hz == 99; b += hz == 143 || hz == 144; }
	CHECK(a == 1); CHECK(b == 1); }

	{ // 4K 60 over HDMI: the link's 600 MHz in the HDMI Forum block, 4K60 by code 97
	static const uint8_t cta[] = {0x44, 97, 95, 16, 4, 0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x00, 60, 0x67, 0xd8, 0x5d, 0xc4, 0x01, 120, 0x80, 0};
	ebBase(&e, 6); ebBaseDtd(&e, 594000, 3840, 176, 88, 560, 2160, 8, 10, 90, 0x1e); ebCta(&e, cta, sizeof cta); ebDone(&e);
	take(&e, "4K 60"); first(3840, 2160, 60000);
	CHECK(find(3840, 2160, 59940)); CHECK(find(3840, 2160, 30000)); CHECK(find(3840, 2160, 29970)); CHECK(find(1920, 1080, 60000)); CHECK(find(1280, 720, 59940));
	CHECK(in.hdmi && in.tmdsKHz == 600000); CHECK(!(find(3840, 2160, 60000)->flags & AN_420_ONLY)); }

	{ // an older 4K set: 4K60 in 4:2:0 only, 4K30 by HDMI's own code
	static const uint8_t cta[] = {0x42, 16, 31, 0x6b, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x00, 60, 0x20, 0x00, 0x20, 0x01, 0xe2, 0x0e, 97};
	ebBase(&e, 7); ebBaseDtd(&e, P1080, 0x1e); ebCta(&e, cta, sizeof cta); ebDone(&e);
	take(&e, "4K in 4:2:0"); first(1920, 1080, 60000); CHECK(find(3840, 2160, 30000)); CHECK(find(3840, 2160, 60000) && (find(3840, 2160, 60000)->flags & AN_420_ONLY)); CHECK(find(1920, 1080, 50000)); }

	{ // 4K 120 by code 118 in the third block of an EDID whose base block can only say one (HDMI Forum's count)
	static const uint8_t a[] = {0xe2, 0x78, 2, 0x41, 97}, b[] = {0x42, 118, 117};
	ebBase(&e, 8); ebBaseDtd(&e, 594000, 3840, 176, 88, 560, 2160, 8, 10, 90, 0x1e); ebCta(&e, a, 5); ebCta(&e, b, 3); ebDone(&e); e.b[126] = 1; ebSum(e.b);
	take(&e, "4K 120"); first(3840, 2160, 60000); CHECK(in.blocks == 3 && in.badBlocks == 0); CHECK(find(3840, 2160, 120000)); CHECK(find(3840, 2160, 119880)); CHECK(find(3840, 2160, 100000)); }

	{ // 5K: too wide for an 18-byte timing (4095), only DisplayID has it; the base block shows a smaller first choice
	ebBase(&e, 9); ebBaseDtd(&e, 241500, 2560, 48, 32, 160, 1440, 3, 5, 41, 0x1a); ebDidStart(&e, 0x20); ebT7(d, 1, 938250, 5120, 48, 32, 160, 2880, 3, 5, 82, 1); ebDid(&e, 0x22, 0, d, 20); ebDidEnd(&e); ebDone(&e);
	take(&e, "5K"); first(2560, 1440, 59951); int k = 0; for (int i = 0; i < n; i++) k += m[i].t.h == 5120 && m[i].t.v == 2880; CHECK(k == 1); }

	{ // a TV: codes with the native bit, 50 and 24 Hz beside 60, interlaced ones that must not come up
	static const uint8_t cta[] = {0x4a, 0x90, 5, 20, 31, 32, 34, 4, 19, 3, 1};
	ebBase(&e, 10); ebBaseDtd(&e, P1080, 0x1e); ebCta(&e, cta, sizeof cta); ebCtaDtd(&e, 74250, 1280, 110, 40, 370, 720, 5, 5, 30); ebDone(&e);
	take(&e, "a TV"); first(1920, 1080, 60000);
	CHECK(find(1920, 1080, 59940)); CHECK(find(1920, 1080, 50000)); CHECK(find(1920, 1080, 24000)); CHECK(find(1920, 1080, 23976)); CHECK(find(1920, 1080, 30000)); CHECK(find(1920, 1080, 29970));
	CHECK(find(1280, 720, 60000)); CHECK(find(1280, 720, 59940)); CHECK(find(1280, 720, 50000)); CHECK(find(720, 480, 59940)); CHECK(find(720, 480, 60000)); CHECK(find(640, 480, 59940));
	for (int i = 0; i < n; i++) CHECK(m[i].t.v != 540 && !(m[i].t.bits & 4)); }

	ebBase(&e, 11); ebBaseDtd(&e, 162000, 1920, 48, 32, 160, 1200, 3, 6, 97, 0x18); ebBaseDtd(&e, 129600, 1920, 48, 32, 160, 1200, 3, 6, 97, 0x18); ebDone(&e);
	take(&e, "a laptop panel"); CHECK(n == 2); CHECK(m[0].t.h == 1920 && m[0].t.v == 1200); CHECK(anMilliHz(&m[1].t) < anMilliHz(&m[0].t));

	// broken ones: a wrong sum in the base block, no header, cut short, a wrong sum in an extension, data blocks that reach out of theirs
	ebBase(&e, 12); ebBaseDtd(&e, P1080, 0x1e); ebDone(&e); e.b[60] ^= 4; take(&e, "a wrong sum"); CHECK(n == 0 && !in.valid);
	ebBase(&e, 12); ebBaseDtd(&e, P1080, 0x1e); ebDone(&e); e.b[1] = 0; ebSum(e.b); take(&e, "no header"); CHECK(n == 0);
	who = "none"; n = anEdidModes(NULL, 0, m, 128, &in); CHECK(n == 0 && !in.valid); n = anEdidModes(e.b, 100, m, 128, &in); CHECK(n == 0);
	{ static const uint8_t cta[] = {0x42, 97, 16};
	ebBase(&e, 13); ebBaseDtd(&e, P1080, 0x1e); ebCta(&e, cta, 3); ebDone(&e); e.b[128 + 50] ^= 1; take(&e, "a broken extension"); first(1920, 1080, 60000); CHECK(n == 1 && in.badBlocks == 1);
	who = "a missing extension"; n = anEdidModes(e.b, 128, m, 128, &in); CHECK(n == 1 && in.badBlocks == 1);
	ebBase(&e, 13); ebBaseDtd(&e, P1080, 0x1e); ebCta(&e, cta, 3); e.b[128 + 4] = 0x5f; ebDone(&e); take(&e, "a data block that is too long"); CHECK(n == 1); }
	// 200,000 EDIDs with random bytes and right sums: never outside the buffer (sanitizers), never a timing no monitor has
	who = "random";
	srand(1);
	for (int i = 0; i < 200000; i++) {
		static uint8_t r[512]; int bl = 1 + rand() % 4;
		uint8_t *x = malloc(128u * (size_t)bl);
		for (int k = 0; k < 128 * bl; k++) r[k] = (uint8_t)(rand() >> 7);
		static const uint8_t head[8] = {0, 255, 255, 255, 255, 255, 255, 0}; memcpy(r, head, 8);
		for (int k = 1; k < bl; k++) r[128 * k] = rand() & 1 ? 2 : 0x70;
		if (rand() & 1) for (int k = 1; k < bl; k++) if (r[128 * k] == 0x70) { r[128 * k + 2] %= 122; uint8_t s = 0; int end = 5 + r[128 * k + 2]; r[128 * k + 5] = (uint8_t[]){3, 0x22, 0x24, 0x81}[rand() & 3]; for (int j = 1; j < end; j++) s = (uint8_t)(s + r[128 * k + j]); r[128 * k + end] = (uint8_t)-s; }
		r[126] = (uint8_t)(rand() & 1 ? bl - 1 : r[126]);
		for (int k = 0; k < bl; k++) ebSum(r + 128 * k);
		memcpy(x, r, 128u * (size_t)bl);
		n = anEdidModes(x, 128u * (size_t)bl, m, 1 + rand() % 128, &in);
		for (int k = 0; k < n; k++) if (!anTimingOk(&m[k].t)) { CHECK(!"odd timing"); break; }
		free(x);
	}
	printf(bad ? "edid_modes: %d FAILED\n" : "edid_modes: ok\n", bad);
	return bad != 0;
}
