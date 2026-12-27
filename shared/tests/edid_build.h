// Made-up monitors for tests: an EDID built block by block, checksums included. No real monitor's bytes.
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct { uint8_t b[1024]; int blocks, dtds, at; } EB;
static inline void ebSum(uint8_t *x) { uint8_t s = 0; for (int i = 0; i < 127; i++) s = (uint8_t)(s + x[i]); x[127] = (uint8_t)-s; }
static inline void ebDone(EB *e) { e->b[126] = (uint8_t)(e->blocks - 1); for (int i = 0; i < e->blocks; i++) ebSum(e->b + 128 * i); }
static inline void ebBase(EB *e, int serial)
{
	memset(e, 0, sizeof *e);
	memset(e->b + 1, 255, 6);
	e->b[8] = 0x05; e->b[9] = 0xd4; e->b[10] = 1; e->b[12] = (uint8_t)serial; e->b[18] = 1; e->b[19] = 4; e->b[20] = 0xa5;
	for (int i = 38; i < 54; i++) e->b[i] = 1;
	for (int i = 0; i < 4; i++) e->b[54 + 18 * i + 3] = 0x10;
	e->blocks = 1;
}
static inline void ebDtd(uint8_t *d, int kHz, int h, int hf, int hw, int hb, int v, int vf, int vw, int vb, int flags)
{
	int c = kHz / 10;
	uint8_t x[18] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)h, (uint8_t)hb, (uint8_t)((h >> 8) << 4 | hb >> 8), (uint8_t)v, (uint8_t)vb,
		(uint8_t)((v >> 8) << 4 | vb >> 8), (uint8_t)hf, (uint8_t)hw, (uint8_t)((vf & 15) << 4 | (vw & 15)),
		(uint8_t)((hf >> 8) << 6 | (hw >> 8) << 4 | (vf >> 4) << 2 | vw >> 4), 0, 0, 0, 0, 0, (uint8_t)flags};
	memcpy(d, x, 18);
}
static inline void ebBaseDtd(EB *e, int kHz, int h, int hf, int hw, int hb, int v, int vf, int vw, int vb, int flags) { ebDtd(e->b + 54 + 18 * e->dtds++, kHz, h, hf, hw, hb, v, vf, vw, vb, flags); }
static inline void ebStd(EB *e, int i, int w, int aspect, int hz) { e->b[38 + 2 * i] = (uint8_t)(w / 8 - 31); e->b[39 + 2 * i] = (uint8_t)(aspect << 6 | (hz - 60)); }
// a CTA-861 block with these data blocks; ebCtaDtd puts detailed timings behind them
static inline uint8_t *ebCta(EB *e, const uint8_t *data, int n)
{
	uint8_t *x = e->b + 128 * e->blocks++;
	x[0] = 2; x[1] = 3; x[2] = (uint8_t)(4 + n); x[3] = 0x70; if (n) memcpy(x + 4, data, (size_t)n);
	e->at = 4 + n;
	return x;
}
static inline void ebCtaDtd(EB *e, int kHz, int h, int hf, int hw, int hb, int v, int vf, int vw, int vb) { ebDtd(e->b + 128 * (e->blocks - 1) + e->at, kHz, h, hf, hw, hb, v, vf, vw, vb, 0x1e); e->at += 18; }
// a DisplayID block; ebDid adds a data block to it, ebDidEnd its checksum
static inline void ebDidStart(EB *e, int rev) { uint8_t *x = e->b + 128 * e->blocks++; x[0] = 0x70; x[1] = (uint8_t)rev; e->at = 5; }
static inline void ebDid(EB *e, int tag, int rev, const uint8_t *d, int n) { uint8_t *x = e->b + 128 * (e->blocks - 1); x[e->at] = (uint8_t)tag; x[e->at + 1] = (uint8_t)rev; x[e->at + 2] = (uint8_t)n; memcpy(x + e->at + 3, d, (size_t)n); e->at += 3 + n; }
static inline void ebDidEnd(EB *e) { uint8_t *x = e->b + 128 * (e->blocks - 1), s = 0; x[2] = (uint8_t)(e->at - 5); for (int i = 1; i < e->at; i++) s = (uint8_t)(s + x[i]); x[e->at] = (uint8_t)-s; }
static inline void ebT7(uint8_t *q, int type7, int kHz, int h, int hf, int hw, int hb, int v, int vf, int vw, int vb, int pref)
{
	uint32_t c = (uint32_t)(type7 ? kHz : kHz / 10) - 1;
	uint16_t f[8] = {(uint16_t)(h - 1), (uint16_t)(hb - 1), (uint16_t)((hf - 1) | 0x8000), (uint16_t)(hw - 1), (uint16_t)(v - 1), (uint16_t)(vb - 1), (uint16_t)(vf - 1), (uint16_t)(vw - 1)};
	q[0] = (uint8_t)c; q[1] = (uint8_t)(c >> 8); q[2] = (uint8_t)(c >> 16); q[3] = pref ? 0x80 : 0;
	for (int i = 0; i < 8; i++) { q[4 + 2 * i] = (uint8_t)f[i]; q[5 + 2 * i] = (uint8_t)(f[i] >> 8); }
}
