// SPDX-License-Identifier: MIT
// The list of modes a monitor offers, from its whole EDID: one list for every graphics driver. Plain C, no allocation, no IOKit; tested on the
// host with made-up monitors (shared/tests/edid_modes_test.c). It takes: the detailed timings of the base block, every CTA-861 block (video
// codes incl. the 4K ones, 4:2:0 only codes, HDMI's own 4K codes, detailed timings), DisplayID blocks (types I, VII, IX, X), VESA's standard,
// established and CVT-free codes. For CTA codes of 24, 30, 60, 120, 240 Hz also the rate a thousandth lower (59.94 beside 60), as CTA-861 has it.
// A block with a wrong checksum counts as not there; interlaced and pixel-doubled timings are never offered. No usable base block: 0 modes, and
// the driver takes its own fallback. What the link and the card can carry is the driver's decision: it filters by kHz and flags.
#pragma once
#include "edid_timings.h"
#include <stddef.h>

enum { AN_PREFERRED = 1,      // the monitor's own first choice; at most one, always first in the list
       AN_DETAILED = 2,       // spelled out by the monitor, not a code
       AN_420_ONLY = 4,       // this monitor takes it in YCbCr 4:2:0 only: drop it unless the driver can send that
       AN_CTA = 8, AN_NTSC = 16 };   // from a CTA code; the rate a thousandth lower

struct AnMode { struct AnTiming t; uint8_t flags, vic; };

struct AnEdidInfo {
	uint8_t valid, blocks, badBlocks;          // blocks = all that were read, badBlocks = wrong checksum or missing
	uint8_t hdmi, tiled;                       // the sink says HDMI; the picture is made of two halves (early 5K), not one stream
	uint32_t tmdsKHz;                          // highest TMDS rate by the HDMI blocks, 0 = not said
	uint32_t maxKHz; uint16_t minHz, maxHz;    // range limits, 0 = not said
};

static inline uint32_t anMilliHz(const struct AnTiming *t) {
	uint64_t n = (uint64_t)t->ht * t->vt;
	return n ? (uint32_t)(((uint64_t)t->kHz * 1000000ull + n / 2) / n) : 0;
}
static inline int anTimingOk(const struct AnTiming *t) {
	return t->kHz >= 10000 && t->h >= 320 && t->v >= 200 && t->hs >= t->h && t->he > t->hs && t->ht >= t->he && t->vs >= t->v && t->ve > t->vs &&
	       t->vt >= t->ve && t->ht > t->h && t->vt > t->v && !(t->bits & 4) && anMilliHz(t) >= 20000 && anMilliHz(t) <= 1000000;
}

// CVT with reduced blanking, version 1 or 2, whole numbers only; the timing DisplayID's formula codes and odd standard codes stand for
static inline struct AnTiming anCvtRB(uint32_t w, uint32_t h, uint32_t hz, int v2) {
	struct AnTiming t = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	if (w < 320 || w > 16384 || h < 200 || h > 16384 || hz < 20 || hz > 1000) return t;
	uint32_t vs = v2 ? 8 : h * 4 == w * 3 ? 4 : h * 16 == w * 9 ? 5 : h * 16 == w * 10 ? 6 : h * 5 == w * 4 || h * 15 == w * 9 ? 7 : 10;
	uint32_t hb = v2 ? 80 : 160, least = v2 ? 15 : 3 + vs + 6;
	uint64_t active = 1000000ull - 460ull * hz;                   // microseconds of a second's frames that carry lines, 460 us of blank each
	uint32_t vb = (uint32_t)(460ull * hz * h / active) + 1;
	if (vb < least) vb = least;
	uint64_t kHz = ((uint64_t)hz * (h + vb) * (w + hb)) / 1000;
	if (!v2) kHz -= kHz % 250;
	t.kHz = (uint32_t)kHz; t.h = (uint16_t)w; t.v = (uint16_t)h;
	t.hs = (uint16_t)(w + (v2 ? 8 : 48)); t.he = (uint16_t)(t.hs + 32); t.ht = (uint16_t)(w + hb);
	t.vs = (uint16_t)(h + (v2 ? vb - 14 : 3)); t.ve = (uint16_t)(t.vs + vs); t.vt = (uint16_t)(h + vb);
	t.bits = 1 | 8;
	return t;
}

struct AnList { struct AnMode *m; int max, n; };

// The same picture twice (size and rate within 0.02 Hz): the first one stays, with the flags of both; so 59.94 and 60 are two modes.
static inline void anAdd(struct AnList *l, struct AnTiming t, uint8_t flags, uint8_t vic) {
	if (!anTimingOk(&t)) return;
	uint32_t r = anMilliHz(&t);
	for (int i = 0; i < l->n; i++) {
		struct AnMode *o = &l->m[i]; uint32_t q = anMilliHz(&o->t);
		if (o->t.h != t.h || o->t.v != t.v || (q > r ? q - r : r - q) > 20) continue;
		if ((o->flags & AN_420_ONLY) && !(flags & AN_420_ONLY)) o->flags &= (uint8_t)~AN_420_ONLY;
		if (!o->vic) o->vic = vic;
		return;
	}
	if (l->n >= l->max) return;
	struct AnMode *m = &l->m[l->n++];
	m->t = t; m->flags = flags; m->vic = vic;
}

static inline const struct AnTiming *anVic(uint32_t vic) {
	return vic >= 1 && vic <= 127 ? &kAnCTA[vic - 1] : vic >= 193 && vic <= 219 ? &kAnCTA[127 + vic - 193] : NULL;
}
static inline void anAddVic(struct AnList *l, uint32_t vic, uint8_t flags) {
	const struct AnTiming *t = anVic(vic); struct AnTiming u;
	if (!t) return;
	anAdd(l, *t, (uint8_t)(flags | AN_CTA), (uint8_t)vic);
	uint32_t hz = (anMilliHz(t) + 500) / 1000;
	if (hz % 6 || vic == 1) return;                               // 25, 50, 100: no lower twin; code 1 is 59.94 already
	u = *t;
	if (t->v == 480) u.kHz = (uint32_t)(((uint64_t)t->kHz * 1001 + 500) / 1000);   // the table has 480 lines at 59.94: its twin is 60
	else u.kHz = (uint32_t)(((uint64_t)t->kHz * 1000 + 500) / 1001);
	anAdd(l, u, (uint8_t)(flags | AN_CTA | AN_NTSC), (uint8_t)vic);
}

// an 18-byte detailed timing
static inline int anDtd(const uint8_t *d, struct AnTiming *t) {
	uint32_t clk = d[0] | (uint32_t)d[1] << 8, ha = d[2] | (d[4] & 0xf0u) << 4, hb = d[3] | (d[4] & 0x0fu) << 8, va = d[5] | (d[7] & 0xf0u) << 4,
	         vb = d[6] | (d[7] & 0x0fu) << 8, hf = d[8] | (d[11] & 0xc0u) << 2, hw = d[9] | (d[11] & 0x30u) << 4,
	         vf = d[10] >> 4 | (d[11] & 0x0cu) << 2, vw = (d[10] & 0x0fu) | (d[11] & 0x03u) << 4;
	if (!clk) return 0;
	if (hf + hw > hb) hb = hf + hw + 1;                             // monitors that get their own blanking wrong (as Linux: total after sync)
	if (vf + vw > vb) vb = vf + vw + 1;
	t->kHz = clk * 10; t->h = (uint16_t)ha; t->hs = (uint16_t)(ha + hf); t->he = (uint16_t)(t->hs + hw); t->ht = (uint16_t)(ha + hb);
	t->v = (uint16_t)va; t->vs = (uint16_t)(va + vf); t->ve = (uint16_t)(t->vs + vw); t->vt = (uint16_t)(va + vb);
	int sep = (d[17] & 0x18) == 0x18;
	t->bits = (uint8_t)((sep && (d[17] & 2) ? 1 : 0) | (sep && (d[17] & 4) ? 2 : 0) | (d[17] & 0x80 ? 4 : 0));
	return anTimingOk(t);
}

static inline void anStd(struct AnList *l, uint8_t a, uint8_t b, int rev) {
	if (a < 1 || (a == 1 && b == 1)) return;
	uint32_t w = (a + 31u) * 8, k = b >> 6, h = k == 0 ? (rev < 3 ? w : w * 10 / 16) : k == 1 ? w * 3 / 4 : k == 2 ? w * 4 / 5 : w * 9 / 16, hz = (b & 0x3fu) + 60;
	if (w == 1360 && h == 765) h = 768;
	int found = 0;
	for (int rb = 0; rb < 2 && !found; rb++)                        // the full blanking form first, a code can't ask for the reduced one
		for (size_t i = 0; i < sizeof kAnDMT / sizeof kAnDMT[0]; i++) {
			const struct AnTiming *t = &kAnDMT[i];
			if (t->h != w || t->v != h || ((t->bits & 8) != 0) != rb || (anMilliHz(t) + 500) / 1000 != hz) continue;
			anAdd(l, *t, 0, 0); found = 1; break;
		}
	if (!found && hz == 60) anAdd(l, anCvtRB(w, h, hz, 0), 0, 0);
}

static inline void anDmt(struct AnList *l, uint32_t w, uint32_t h, uint32_t hz, uint32_t rb) {
	for (size_t i = 0; i < sizeof kAnDMT / sizeof kAnDMT[0]; i++) {
		const struct AnTiming *t = &kAnDMT[i]; uint32_t r = (anMilliHz(t) + 500) / 1000;
		if (t->h == w && t->v == h && (r > hz ? r - hz : hz - r) <= 1 && ((t->bits >> 3) & 1) == rb) { anAdd(l, *t, 0, 0); return; }
	}
}

// the data blocks of a CTA block, or of a CTA block inside DisplayID
static inline void anCtaBlocks(struct AnList *l, struct AnEdidInfo *in, const uint8_t *p, uint32_t len) {
	static const uint8_t hdmi4k[5] = {0, 95, 94, 93, 98};
	for (uint32_t i = 0; i < len;) {
		uint32_t tag = p[i] >> 5, n = p[i] & 31u; const uint8_t *d = p + i + 1;
		if (i + 1 + n > len) return;
		if (tag == 2) for (uint32_t k = 0; k < n; k++) anAddVic(l, (d[k] & 127) >= 1 && d[k] > 128 && d[k] < 193 ? d[k] & 127u : d[k], 0);
		else if (tag == 3 && n >= 5 && d[0] == 0x03 && d[1] == 0x0c && d[2] == 0x00) {
			in->hdmi = 1;
			if (n >= 7 && d[6] * 5000u > in->tmdsKHz) in->tmdsKHz = d[6] * 5000u;
			if (n >= 8 && (d[7] & 0x20)) {
				uint32_t o = 8 + (d[7] & 0x80 ? 2 : 0) + (d[7] & 0x40 ? 2 : 0);
				if (o + 1 < n) for (uint32_t k = 0, c = d[o + 1] >> 5; k < c && o + 2 + k < n; k++)
					if (d[o + 2 + k] >= 1 && d[o + 2 + k] <= 4) anAddVic(l, hdmi4k[d[o + 2 + k]], 0);
			}
		} else if (tag == 3 && n >= 7 && d[0] == 0xd8 && d[1] == 0x5d && d[2] == 0xc4) {
			in->hdmi = 1;
			if (d[4] * 5000u > in->tmdsKHz) in->tmdsKHz = d[4] * 5000u;
		} else if (tag == 7 && n >= 2 && d[0] == 14)
			for (uint32_t k = 1; k < n; k++) anAddVic(l, d[k] > 128 && d[k] < 193 ? d[k] & 127u : d[k], AN_420_ONLY);
		i += 1 + n;
	}
}

// one DisplayID section: header (revision, bytes, product, extensions), data blocks (tag, revision, bytes), checksum
static inline void anDisplayId(struct AnList *l, struct AnEdidInfo *in, const uint8_t *p, uint32_t len) {
	uint8_t sum = 0;
	if (len < 5 || p[1] + 5u > len) { in->badBlocks++; return; }
	for (uint32_t i = 0; i < p[1] + 5u; i++) sum = (uint8_t)(sum + p[i]);
	if (sum) { in->badBlocks++; return; }
	uint32_t end = 4u + p[1];
	for (uint32_t i = 4; i + 3 <= end;) {
		uint32_t tag = p[i], rev = p[i + 1], n = p[i + 2]; const uint8_t *d = p + i + 3;
		if (i + 3 + n > end) return;
		if (tag == 0x03 || tag == 0x22) for (uint32_t k = 0; k + 20 <= n; k += 20) {
			const uint8_t *q = d + k; struct AnTiming t;
			#define AN16(o) ((uint32_t)q[o] | (uint32_t)q[(o) + 1] << 8)
			uint32_t clk = (AN16(0) | (uint32_t)q[2] << 16) + 1, h = AN16(4) + 1, hb = AN16(6) + 1, hf = (AN16(8) & 0x7fff) + 1, hw = AN16(10) + 1,
			         v = AN16(12) + 1, vb = AN16(14) + 1, vf = (AN16(16) & 0x7fff) + 1, vw = AN16(18) + 1;
			if (h + hb > 65535 || v + vb > 65535 || hf + hw > hb || vf + vw > vb) continue;
			t.kHz = tag == 0x22 ? clk : clk * 10; t.h = (uint16_t)h; t.hs = (uint16_t)(h + hf); t.he = (uint16_t)(h + hf + hw); t.ht = (uint16_t)(h + hb);
			t.v = (uint16_t)v; t.vs = (uint16_t)(v + vf); t.ve = (uint16_t)(v + vf + vw); t.vt = (uint16_t)(v + vb);
			t.bits = (uint8_t)((q[9] & 0x80 ? 1 : 0) | (q[17] & 0x80 ? 2 : 0) | (q[3] & 0x10 ? 4 : 0));
			#undef AN16
			anAdd(l, t, (uint8_t)(AN_DETAILED | (q[3] & 0x80 ? AN_PREFERRED : 0)), 0);
		}
		else if (tag == 0x24 || tag == 0x2a) {
			uint32_t each = 6 + ((rev >> 4) & 7);
			for (uint32_t k = 0; k + each <= n; k += each) {
				const uint8_t *q = d + k; uint32_t f = q[0] & 7, hz = q[5] + 1u;
				if (tag == 0x2a && each > 6) hz = (q[5] | (q[6] & 3u) << 8) + 1;
				if (f == 1 || f == 2) anAdd(l, anCvtRB((q[1] | (uint32_t)q[2] << 8) + 1, (q[3] | (uint32_t)q[4] << 8) + 1, hz, f == 2), 0, 0);
			}
		}
		else if (tag == 0x81) anCtaBlocks(l, in, d, n);
		else if (tag == 0x12 || tag == 0x28) in->tiled = 1;
		i += 3 + n;
	}
}

static inline int anSum(const uint8_t *b) {
	uint8_t s = 0;
	for (int i = 0; i < 128; i++) s = (uint8_t)(s + b[i]);
	return s == 0;
}

// The modes of a monitor whose EDID has `len` bytes at `e`; at most `max` into `out`. Returns how many. `in` is always filled.
static inline int anEdidModes(const uint8_t *e, size_t len, struct AnMode *out, int max, struct AnEdidInfo *in) {
	static const uint8_t head[8] = {0, 255, 255, 255, 255, 255, 255, 0};
	// Established timings older than VESA's DMT (640x480 at 67, 720x400 at 88 and 70, 832x624 at 75), numbers as in edid_timings.h's source, with
	// their bit in bytes 35 and 36. Not offered: 1024x768 at 87 (interlaced) and byte 37's 1152x870 (the source has no numbers for it).
	static const struct { uint8_t bit; struct AnTiming t; } old[4] = {{4, {30240, 640, 704, 768, 864, 480, 483, 486, 525, 0}},
		{6, {35500, 720, 738, 846, 900, 400, 421, 423, 449, 0}}, {7, {28320, 720, 738, 846, 900, 400, 412, 414, 449, 2}},
		{13, {57284, 832, 864, 928, 1152, 624, 625, 628, 667, 0}}};
	static const uint16_t est[17][4] = {{800, 600, 60, 0}, {800, 600, 56, 0}, {640, 480, 75, 0}, {640, 480, 73, 0}, {0, 0, 0, 0}, {640, 480, 60, 0},
		{0, 0, 0, 0}, {0, 0, 0, 0}, {1280, 1024, 75, 0}, {1024, 768, 75, 0}, {1024, 768, 70, 0}, {1024, 768, 60, 0}, {0, 0, 0, 0}, {0, 0, 0, 0},
		{800, 600, 75, 0}, {800, 600, 72, 0}, {0, 0, 0, 0}};
	struct AnList l = {out, max, 0}; struct AnTiming t; uint32_t blocks;
	struct AnEdidInfo zero = {0, 0, 0, 0, 0, 0, 0, 0, 0};
	*in = zero;
	if (!e || len < 128 || max < 1) return 0;
	for (int i = 0; i < 8; i++) if (e[i] != head[i]) return 0;
	if (!anSum(e)) { in->badBlocks = 1; return 0; }
	in->valid = 1;
	int rev = e[18] == 1 ? e[19] : 4;
	for (int i = 0; i < 4; i++) {
		const uint8_t *d = e + 54 + 18 * i;
		if (d[0] || d[1]) { if (anDtd(d, &t)) anAdd(&l, t, (uint8_t)(AN_DETAILED | (i == 0 ? AN_PREFERRED : 0)), 0); continue; }
		if (d[3] == 0xfd) {
			in->minHz = (uint16_t)(d[5] + (d[4] & 1 ? 255 : 0)); in->maxHz = (uint16_t)(d[6] + (d[4] & 2 ? 255 : 0));
			in->maxKHz = d[9] == 255 ? 0 : d[9] * 10000u;
		}
	}
	// HDMI Forum's count of extension blocks, for sinks with more than the base block may say; it stands first in the first CTA block
	blocks = 1u + e[126];
	if (e[126] && len >= 256 && e[128] == 2 && e[132] == 0xe2 && e[133] == 0x78 && e[134] && anSum(e + 128)) blocks = 1u + e[134];
	for (uint32_t b = 1; b < blocks; b++) {
		const uint8_t *x = e + 128 * b;
		if (128u * (b + 1) > len || !anSum(x)) { in->badBlocks++; continue; }
		if (x[0] == 2) {
			uint32_t dt = x[2];
			if (x[1] >= 2 && dt >= 4 && dt <= 127)                    // 18-byte timings behind the data blocks: the monitor's own, before codes
				for (uint32_t k = dt; k + 18 <= 127 && (x[k] || x[k + 1]); k += 18) if (anDtd(x + k, &t)) anAdd(&l, t, AN_DETAILED, 0);
			if (x[1] >= 3 && dt > 4 && dt <= 127) anCtaBlocks(&l, in, x + 4, dt - 4);
		} else if (x[0] == 0x70) anDisplayId(&l, in, x + 1, 126);
	}
	in->blocks = (uint8_t)(blocks > 255 ? 255 : blocks);
	for (int i = 0; i < 8; i++) anStd(&l, e[38 + 2 * i], e[39 + 2 * i], rev);
	for (int i = 0; i < 4; i++) {
		const uint8_t *d = e + 54 + 18 * i;
		if (d[0] || d[1]) continue;
		if (d[3] == 0xfa) for (int k = 0; k < 6; k++) anStd(&l, d[5 + 2 * k], d[6 + 2 * k], rev);
		if (d[3] == 0xf7) for (int k = 0; k < 44; k++) if (d[6 + k / 8] & (0x80 >> (k % 8))) anDmt(&l, kAnEst3[k][0], kAnEst3[k][1], kAnEst3[k][2], kAnEst3[k][3]);
	}
	uint32_t bits = (uint32_t)e[35] | (uint32_t)e[36] << 8;
	for (int i = 0; i < 16; i++) if ((bits >> i & 1) && est[i][0]) anDmt(&l, est[i][0], est[i][1], est[i][2], est[i][3]);
	for (int i = 0; i < 4; i++) if (bits >> old[i].bit & 1) anAdd(&l, old[i].t, 0, 0);

	// one first choice, in front: the base block's first timing, else DisplayID's, else the largest
	int best = -1;
	for (int i = 0; i < l.n && best < 0; i++) if (out[i].flags & AN_PREFERRED) best = i;
	for (int i = 0; best < 0 && i < l.n; i++) {
		int big = 1;
		for (int k = 0; k < l.n; k++) if ((uint32_t)out[k].t.h * out[k].t.v > (uint32_t)out[i].t.h * out[i].t.v) big = 0;
		if (big) best = i;
	}
	for (int i = 0; i < l.n; i++) out[i].flags &= (uint8_t)~AN_PREFERRED;
	if (best >= 0) {
		struct AnMode p = out[best]; p.flags |= AN_PREFERRED;
		for (int i = best; i > 0; i--) out[i] = out[i - 1];
		out[0] = p;
	}
	return l.n;
}
