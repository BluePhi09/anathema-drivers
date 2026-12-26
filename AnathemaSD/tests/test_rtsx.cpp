// SPDX-License-Identifier: MIT
// AnathemaSD's Realtek part against a strict pretend reader and card. Written from src/rtsxreg.h, from what OpenBSD's driver expects
// of the chip and from the SD specifications' public simplified texts. A step the chip would not take ends the test at once.
#include "../src/rtsx.h"
#include "../src/rtsxreg.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static const char *test = "";
#define FAULTS_FIRST
#include "faults.h"
static const uint32_t DATAPA = 0x10000000, LISTPA = 0x20000000;
static const uint64_t NEVER = ~0ULL;

struct sd_os {
	// what this machine is like
	uint32_t flags = RTSX_F_525A | RTSX_F_BOARD, cfg1c = 0, board = 0, wiring = 0;   // wiring: what config 0x814 says
	uint8_t rev = 0;
	bool in = true, writable = true, sdhc = true, v2 = true, hs = true, hsNot = false, okTwice = false, noDone = false, busyStays = false, lostIrq = false, swap = false;
	int crcAnswer = 0, crcRead = 0, crcWrite = 0, quietCrc = 0, hang = 0, noOk = 0, spurious = 0, otherAnswer = 0, eccHit = 0, wpHit = 0, refuse = 0, pullIn = -1, slowWrite = 0, stuckIn = -1;
	bool stuckForEver = false; int fresh = 0;
	uint32_t serial = 0x1234, dmaLag = 30;
	// the chip
	uint8_t r[0x10000];
	uint32_t bipr = 0, bier = 0, hcbar = 0, hdbar = 0, hdctl = 0, haimr = 0;
	uint64_t haimrAt = 0, moveAt = NEVER, dmaAt = NEVER, listAt = NEVER;
	bool stuck = false, listOn = false, dmaOn = false, error = false, partial = false, gone = false, off = false, blank = false;
	std::vector<uint32_t> l; size_t at = 0; std::vector<uint8_t> back, fifo;
	uint8_t *data; uint32_t *list;
	// the card
	uint32_t state = 0, busy = 0, cmds = 0, writes = 0, stops = 0, waits = 0, maxKHz = 0, left = 0, want = 0;
	uint64_t pos = 0; bool app = false, hsOn = false, wide = false, selected = false, rd = false, multi = false;
	std::vector<uint8_t> mem = std::vector<uint8_t>(32 << 20);
	uint32_t blocks() const { return 65536; }
	bool cdWired = false, wpWired = false;                                  // how the switches really are
	uint8_t turned() const { return r[0xff03]; }
	bool pinCard() const { return in ^ cdWired ^ !!(turned() & 0x20); }
	bool pinLock() const { return !writable ^ wpWired ^ !!(turned() & 0x10); }
	uint32_t kHz() const {
		if (!(r[RTSX_SSC_CTL1] & 0x80) || (r[RTSX_FPDCTL] & 1) || !(r[RTSX_CARD_CLK_EN] & 4)) return 0;
		uint32_t f = r[RTSX_SSC_DIV_N_0] * 1000 >> ((r[RTSX_CLK_DIV] >> 4) - 1);
		return r[RTSX_SD_CFG1] >> 6 == 2 ? f / 128 : r[RTSX_SD_CFG1] >> 6 ? f / 256 : f;
	}
	bool powered() const { return !(r[RTSX_CARD_PWR_CTL] & 3) && (flags & RTSX_F_5209 ? !(r[RTSX_PWR_GATE_CTRL] & 6) : (r[RTSX_PWR_GATE_CTRL] & 6) == 6); }
	void reset() {
		memset(r, 0, sizeof(r)); bipr = bier = haimr = 0; listOn = dmaOn = error = partial = false; moveAt = dmaAt = listAt = NEVER;
		r[RTSX_NFTS_TX_CTRL] = RTSX_INT_READ_CLR; r[RTSX_FPDCTL] = 1; r[RTSX_CARD_PWR_CTL] = 3; r[RTSX_DUMMY_REG] = 0xa0 | rev; r[RTSX_LDO_VCC_CFG1] = 0x24;
		r[RTSX_PWR_GATE_CTRL] = flags & RTSX_F_5209 ? 6 : 0; r[RTSX_HOST_SLEEP_STATE] = 3; r[RTSX_CHANGE_LINK_STATE] = 0x0e; cardOff();
	}
	void cardOff() { state = busy = 0; hsOn = wide = selected = app = false; fifo.clear(); }
};
static uint64_t now = 1;
static int said;

static void raise(sd_os *o, uint32_t b) { o->bipr |= b; }
static void pull(sd_os *o) { o->in = false; o->cardOff(); raise(o, RTSX_SD_INT); if (o->swap) { o->in = true; o->fresh = 1; o->serial++; o->pullIn = -1; } }
static void fail(sd_os *o) { o->r[RTSX_SD_TRANSFER] |= RTSX_SD_TRANSFER_ERR; o->error = true; o->listOn = false; o->listAt = NEVER; raise(o, RTSX_TRANS_FAIL_INT); }
static uint32_t r1(sd_os *o) { return o->state << 9 | (o->busy ? 0 : 1 << 8) | (o->app ? 1 << 5 : 0); }
static void put(uint8_t *b, int start, int len, uint32_t v) { for (int i = 0; i < len; i++) { int p = start + i; if (v >> i & 1) b[15 - p / 8] |= 1 << p % 8; } }

static void cardCommand(sd_os *o) {
	uint8_t kind = o->r[RTSX_SD_CFG2], *q = &o->r[RTSX_SD_CMD0];
	uint32_t op = q[0] & 63, arg = (uint32_t)q[1] << 24 | q[2] << 16 | q[3] << 8 | q[4], kHz = o->kHz();
	bool app = o->app;
	NEED(q[0] >> 6 == 1); NEED(o->r[RTSX_CARD_DATA_SOURCE] & 1);
	o->cmds++; o->app = false;
	NEED(o->powered() && kHz); NEED(o->r[RTSX_CARD_SELECT] == 2 && o->r[RTSX_CARD_SHARE_MODE] == 4 && o->r[RTSX_CARD_OE] == 4);
	NEED(o->r[RTSX_CARD_PULL_CTL1] == 0xaa && o->r[RTSX_CARD_PULL_CTL2] == 0xaa && o->r[RTSX_CARD_PULL_CTL3] == (o->rev == 2 && (o->flags & RTSX_F_5229) ? 0xd9 : 0xe9));
	if (o->flags & RTSX_F_525A) NEED((o->r[RTSX_LDO_VCC_CFG1] & 7) == 7);
	NEED(kHz <= (o->state < 3 ? 400u : o->hsOn ? 50000u : 25000u)); if (kHz > o->maxKHz) o->maxKHz = kHz;
	NEED(!!(o->r[RTSX_SD_CFG1] & 3) == o->wide || (app && op == 6));
	o->r[RTSX_SD_STAT1] = o->r[RTSX_SD_STAT2] = 0;
	if (o->in && o->pullIn == 0) pull(o); else if (o->pullIn > 0) o->pullIn--;
	auto silent = [&]() { o->r[RTSX_SD_STAT2] |= 1; fail(o); };
	auto done = [&](uint32_t resp, uint8_t k) { NEED(kind == k); if (o->crcAnswer && op != 0) { o->crcAnswer--; o->r[RTSX_SD_STAT1] |= RTSX_SD_CRC7_ERR; return fail(o); }
		if (k != 4) { q[0] = k == 5 ? 0x3f : op; if (o->otherAnswer && op == 13) { o->otherAnswer--; q[0] = 55; } q[1] = resp >> 24; q[2] = resp >> 16; q[3] = resp >> 8; q[4] = resp; }
		o->r[RTSX_SD_TRANSFER] = 0x60 | 8; };
	auto lng = [&](uint8_t *b) { NEED(kind == 2); o->r[RTSX_PPBUF_BASE2] = 0x3f; memcpy(&o->r[RTSX_PPBUF_BASE2 + 1], b, 15); o->r[RTSX_SD_CMD5] = 0x77; o->r[RTSX_SD_TRANSFER] = 0x60 | 8; };
	auto send = [&](const uint8_t *p, uint32_t len) { o->fifo.assign(p, p + len); o->want = len; o->rd = true; o->state = 5; o->multi = false; };
	const uint8_t R0 = 4, R1 = 1, R1B = 9, R3 = 5;
	if (!o->in) return silent();
	if (op == 0) { o->cardOff(); o->state = 1; return done(0, R0); }
	if (op == 8) { if (!o->v2) return silent(); return done(arg & 0xfff, R1); }
	if (op == 55) { o->app = true; return done(r1(o), R1); }
	if (app && op == 41) { bool ready = arg && (!o->sdhc || arg >> 30 & 1); if (ready) o->state = 2;
		return done(0x00ff8000 | (ready ? 1U << 31 | (o->sdhc ? 1U << 30 : 0) : 0), R3); }
	uint8_t b[16] = {};
	if (op == 2) { NEED(o->state == 2); o->state = 3; put(b, 120, 8, 3); const char *nm = "SD32M"; for (int i = 0; i < 5; i++) put(b, 96 - 8 * i, 8, nm[i]); put(b, 24, 32, o->serial); return lng(b); }
	if (op == 10) { NEED(o->state == 3); put(b, 120, 8, 3); const char *nm = "SD32M"; for (int i = 0; i < 5; i++) put(b, 96 - 8 * i, 8, nm[i]); put(b, 24, 32, o->serial); return lng(b); }
	if (op == 3) return done(0xabcd << 16 | 0x500, R1);
	if (op == 9) { if (o->sdhc) { put(b, 126, 2, 1); put(b, 48, 22, 63); put(b, 80, 4, 9); } else { put(b, 80, 4, 10); put(b, 62, 12, 63); put(b, 47, 3, 7); } put(b, 84, 12, 0x5b5); return lng(b); }
	if (op == 7) { o->selected = true; done(r1(o), R1B); o->state = 4; return; }
	if (!o->selected) { NEED(o->fresh && o->fresh-- == 1); return silent(); }   // a swapped card may see the one command under way, no more
	if (op == 13) { done(r1(o), R1); if (o->busy && !--o->busy) o->state = 4; return; }
	if (op == 12) { uint32_t s = r1(o); if (o->state == 5 || o->state == 6) o->stops++; if (o->wpHit) { o->wpHit--; s |= 1 << 26; } if (o->eccHit) { o->eccHit--; s |= 1 << 21; }
		if (o->state == 6) { o->state = 7; o->busy = 1 + o->slowWrite; } else if (o->state == 5) o->state = 4; o->fifo.clear(); return done(s, R1B); }
	NEED(!o->busy && o->state == 4);
	if (op == 16) { NEED(!o->sdhc && arg == 512); return done(r1(o), R1); }
	if (app && op == 51) { uint8_t scr[8] = { (uint8_t)(o->v2 ? 2 : 1), 5 }; done(r1(o), R1); return send(scr, 8); }
	if (app && op == 6) { o->wide = arg == 2; return done(r1(o), R1); }
	if (op == 6) { uint8_t s[64] = {}; s[13] = o->hs ? 3 : 1; s[16] = o->hs && !o->hsNot ? 1 : 15; if (o->hs && !o->hsNot && arg >> 31) o->hsOn = true; done(r1(o), R1); return send(s, 64); }
	NEED(!app); NEED(op == 17 || op == 18 || op == 24 || op == 25);
	if (o->refuse) { o->refuse--; return done(r1(o) | 1U << 19, R1); }
	o->pos = o->sdhc ? (uint64_t)arg * 512 : arg; NEED(o->pos % 512 == 0 && o->pos / 512 < o->blocks());
	o->rd = op < 20; o->multi = op & 1 ? op == 25 : op == 18; o->fifo.clear(); o->want = 0;
	if (!o->rd) { NEED(o->writable); o->writes++; }
	done(r1(o), R1); o->state = o->rd ? 5 : 6;
}

static void innerWrite(sd_os *o, uint16_t reg, uint8_t mask, uint8_t v) {
	uint8_t &x = o->r[reg], was = x;
	NEED(reg >= 0xfa00);
	if (reg == RTSX_IRQSTAT0) { x &= ~(v & mask); return; }                 // ones clear
	x = (x & ~mask) | (v & mask);
	switch (reg) {
	case RTSX_CARD_PWR_CTL: if ((x & 3) == 1) { NEED(o->r[RTSX_CARD_PULL_CTL1] == 0xaa); o->partial = true; } if ((x & 3) == 3) { o->partial = false; o->cardOff(); }
		if (!(x & 3) && (was & 3)) NEED(o->partial); break;
	case RTSX_SSC_DIV_N_0: case RTSX_SSC_CTL2: if (o->r[RTSX_CARD_SELECT]) NEED(!(o->r[RTSX_SSC_CTL1] & 0x80)); break;
	case RTSX_PHY_RWCTL: NEED(o->r[RTSX_PHY_ADDR] == 0 && (o->r[RTSX_PHY_DATA1] << 8 | o->r[RTSX_PHY_DATA0]) == (o->flags & RTSX_F_5209 ? 0xb966 : 0xba42)); NEED(!(o->r[RTSX_FPDCTL] & 1)); x &= 0x7f; break;
	case RTSX_CARD_STOP: if ((x & 0x44) == 0x44) { o->error = false; o->moveAt = NEVER; o->r[RTSX_SD_STAT1] = o->r[RTSX_SD_STAT2] = 0; o->r[RTSX_SD_TRANSFER] = 0x20; } x = 0; break;
	case RTSX_DMACTL: if (x & 0x80) { o->dmaOn = false; o->dmaAt = NEVER; x = 0; } else if (x & 1) x |= RTSX_DMA_BUSY; break;
	case RTSX_RBCTL: x &= 0x7f; break;
	case RTSX_SD_TRANSFER:
		NEED(x & 0x80); NEED(o->listOn);
		if ((x & 15) == 8) { x = 0x80; cardCommand(o); break; }
		{ uint32_t len = (o->r[RTSX_SD_BYTE_CNT_H] << 8 | o->r[RTSX_SD_BYTE_CNT_L]) * (o->r[RTSX_SD_BLOCK_CNT_H] << 8 | o->r[RTSX_SD_BLOCK_CNT_L]);
		uint32_t tc = (uint32_t)o->r[RTSX_DMATC3] << 24 | o->r[RTSX_DMATC2] << 16 | o->r[RTSX_DMATC1] << 8 | o->r[RTSX_DMATC0];
		NEED(!(o->r[RTSX_CARD_DATA_SOURCE] & 1)); NEED((x & 15) == (o->rd ? 5 : 1)); NEED(o->r[RTSX_SD_CFG2] == (o->rd ? 0x20 : 0xa4));
		NEED(len == tc && len); NEED((o->r[RTSX_DMACTL] & 0x33) == (o->rd ? 0x23 : 0x21));
		if (o->want) NEED(o->want == len); else { NEED(o->r[RTSX_SD_BYTE_CNT_H] == 2 && !o->r[RTSX_SD_BYTE_CNT_L]); NEED(o->multi == (len > 512)); NEED(o->pos + len <= (uint64_t)o->blocks() * 512); }
		o->left = len; x = 0x80;
		o->moveAt = o->in && !(o->hang && o->hang--) ? now + 20 + len / 20 : NEVER; }
		break;
	}
}

static void runList(sd_os *o) {
	while (o->listOn && o->at < o->l.size()) {
		uint32_t e = o->l[o->at]; uint16_t reg = 0xc000 | (e >> 16 & 0x3fff); uint8_t m = e >> 8, v = e;
		if (e >> 30 == 1) innerWrite(o, reg, m, v);
		else if (e >> 30 == 2) { if ((o->r[reg] & m) != v) return; o->back.push_back(o->r[reg]); }
		else if (e >> 30 == 0) o->back.push_back(o->r[reg]);
		else NEED(!"kind of entry");
		o->at++;
	}
	if (o->listOn && o->listAt == NEVER) o->listAt = now + 3;
}

static void tick(sd_os *o) {
	if (o->gone || o->off) return;
	if (o->listOn) runList(o);
	if (now >= o->moveAt) {
		o->moveAt = NEVER;
		if (!o->in) return;
		if (!o->dmaOn) { o->moveAt = now + 1; return; }
		NEED((o->hdctl & 0xffffff) == o->left && !!(o->hdctl & RTSX_DMA_READ) == o->rd && o->hdbar == DATAPA);
		int *crc = o->rd ? &o->crcRead : &o->crcWrite;
		if (*crc) { --*crc; o->r[RTSX_SD_STAT1] |= o->rd ? RTSX_SD_CRC16_ERR : RTSX_SD_CRC_WRITE_ERR; if (o->rd) memset(o->data, 0xee, o->left); return fail(o); }
		if (o->quietCrc) { o->quietCrc--; o->r[RTSX_SD_STAT1] |= o->rd ? RTSX_SD_CRC16_ERR : RTSX_SD_CRC_WRITE_ERR; }
		if (o->rd && o->want) o->state = 4;
		if (!o->rd) { memcpy(&o->mem[o->pos], o->data, o->left); if (!o->multi) { o->state = 7; o->busy = 1 + o->slowWrite; } }
		if (o->rd && !o->want && !o->multi) o->state = 4;
		o->r[RTSX_SD_TRANSFER] = 0x40 | 0x20; o->dmaAt = now + o->dmaLag; runList(o);
	}
	if (now >= o->dmaAt) {                                                  // only now is all of it in memory
		o->dmaAt = NEVER; o->dmaOn = false; if (!o->busyStays) o->r[RTSX_DMACTL] &= ~RTSX_DMA_BUSY; if (!o->noDone) o->r[RTSX_IRQSTAT0] |= RTSX_DMA_DONE_INT;
		if (o->rd) memcpy(o->data, o->want ? o->fifo.data() : &o->mem[o->pos], o->left);
		if (o->okTwice && !o->listOn) { if (o->noOk) o->noOk--; else raise(o, RTSX_TRANS_OK_INT); }
	}
	if (now >= o->listAt && o->listOn && (o->okTwice || !o->dmaOn)) {
		memcpy(o->list, o->back.data(), o->back.size()); o->listOn = false; o->listAt = NEVER;
		if (o->noOk && !o->okTwice) o->noOk--; else raise(o, RTSX_TRANS_OK_INT);
	}
}

uint64_t sdNow() { return now; }
static sd_os *here;
void sdDelay(uint32_t us) {                                                // from event to event
	for (uint64_t end = now + us; now < end; tick(here)) {
		uint64_t next = end;
		for (uint64_t t : { here->moveAt, here->dmaAt, here->listAt }) if (t > now && t < next) next = t;
		now = next;
	}
}
void sdSleep(uint32_t ms) { NEED(ms); now += ms * 1000; tick(here); }
void sdWaitIrq(sd_os *o, uint32_t ms) {
	o->waits++;
	for (uint64_t end = now + ms * 1000; now < end; now++) { tick(o); if (!o->lostIrq && (o->bipr & o->bier)) { o->bier = 0; now += 5; return; } }
}
void sdLog(const char *f, ...) { said++; if (getenv("V")) { va_list a; va_start(a, f); vprintf(f, a); puts(""); va_end(a); } }
uint32_t sdCfgRead(sd_os *o, uint32_t reg, int n) { NEED(n == 4); if (reg == 0x1c) return o->cfg1c; NEED(o->flags & RTSX_F_BOARD); if (reg == 0x724) return o->board; NEED(reg == 0x814); return o->wiring; }
void sdCfgWrite(sd_os *, uint32_t, int, uint32_t) { NEED(!"config write"); }

uint32_t sdRead(sd_os *o, uint32_t reg, int n) {
	NEED(n == 4); now++; tick(o);
	if (o->gone) return 0xffffffff;
	if (o->blank) return 0;         /* no addresses, on a bus that gives zeros */
	if (reg == RTSX_HAIMR) { if (o->stuck || now < o->haimrAt) return RTSX_HAIMR_BUSY; return o->haimr; }
	if (reg == RTSX_BIER) return o->bier;
	if (reg == RTSX_BIPR) { uint32_t v = o->bipr | (o->pinCard() ? RTSX_SD_EXIST : 0) | (o->pinLock() ? RTSX_SD_WRITE_PROTECT : 0); if (o->r[RTSX_NFTS_TX_CTRL] & 2) o->bipr = 0; return v; }
	printf("FAIL %s: read of 0x%x\n", test, reg); exit(1);
}
void sdWrite(sd_os *o, uint32_t reg, int n, uint32_t v) {
	NEED(n == 4); now++; tick(o);
	if (o->gone || o->blank) return;
	switch (reg) {
	case RTSX_BIER: o->bier = v; return;
	case RTSX_BIPR: o->bipr &= ~v; return;
	case RTSX_HAIMR: {
		NEED(v >> 31); NEED(!o->stuck && now >= o->haimrAt); uint16_t a = 0xc000 | (v >> 16 & 0x3fff);
		if (o->stuckIn == 0) { o->stuck = true; if (!o->stuckForEver) o->stuckIn = -1; return; }
		if (o->stuckIn > 0) o->stuckIn--;
		o->haimrAt = now + 3;
		if (v & RTSX_HAIMR_WRITE) { innerWrite(o, a, v >> 8, v); o->haimr = v & 0xff; } else o->haimr = o->r[a];
		return; }
	case RTSX_HCBAR: NEED(!o->listOn); o->hcbar = v; return;
	case RTSX_HCBCTLR:
		if (v == RTSX_STOP_CMD) { o->listOn = false; o->listAt = NEVER; return; }
		NEED(v >> 30 == 3); NEED(!o->listOn && !o->error); NEED(!(o->bipr & (RTSX_TRANS_OK_INT | RTSX_TRANS_FAIL_INT)));
		{ uint32_t len = v & 0xffffff; NEED(o->hcbar == LISTPA && len && len % 4 == 0 && len <= RTSX_LIST_BYTES); o->l.assign(o->list, o->list + len / 4); }
		o->listOn = true; o->at = 0; o->back.clear(); o->listAt = NEVER;
		if (o->spurious) { o->spurious--; raise(o, RTSX_TRANS_OK_INT); }
		return;
	case RTSX_HDBAR: NEED(!o->dmaOn); o->hdbar = v; return;
	case RTSX_HDBCTLR:
		if (v == RTSX_STOP_DMA) { o->dmaOn = false; o->dmaAt = NEVER; return; }
		NEED((v & RTSX_TRIG_DMA) && !(v & 0x1f000000 & ~RTSX_DMA_READ)); o->hdctl = v; o->dmaOn = true; return;
	}
	printf("FAIL %s: write to 0x%x\n", test, reg); exit(1);
}

struct Bench {
	sd_os o; RTSXHost h; SDCard c;
	alignas(8) uint32_t list[RTSX_LIST_BYTES / 4]; std::vector<uint8_t> buf = std::vector<uint8_t>(RTSX_DATA_BYTES);
	int up() {
		now = 1; said = 0; here = &o; o.data = buf.data(); o.list = list; o.reset();
		for (size_t i = 0; i < o.mem.size(); i += 4) { uint32_t v = (uint32_t)i * 2654435761u; memcpy(&o.mem[i], &v, 4); }
		h.init(&o, o.flags, buf.data(), DATAPA, list, LISTPA); c.init(&h);
		int e = h.attach(); if (e) return e;
		if ((e = h.start())) return e;
		return c.identify();
	}
	void sweep() {                          // reads, writes, reads again; all sizes, both ends of the card
		for (uint32_t n : { 1u, 2u, 7u, 64u, 65u, 128u }) for (uint64_t b : { (uint64_t)0, (uint64_t)4097, (uint64_t)(o.blocks() - n) }) {
			memset(buf.data(), 0, buf.size()); NEED(c.transfer(false, b, n) == 0); NEED(!memcmp(buf.data(), &o.mem[b * 512], n * 512));
			std::vector<uint8_t> w(n * 512); for (auto &x : w) x = (uint8_t)rand();
			memcpy(buf.data(), w.data(), w.size()); NEED(c.transfer(true, b, n) == 0); NEED(!memcmp(w.data(), &o.mem[b * 512], w.size()));
		}
		NEED(c.transfer(false, 0, 129) == SD_EINVAL); NEED(c.transfer(false, o.blocks() - 1, 2) == SD_EINVAL);
	}
};
#define T(name) test = name; for (Bench *B = new Bench; B; delete B, B = nullptr, printf("ok   %s\n", name))

#define MEMORY B->list
#include "faults.h"
static void lost(sd_os *o) { fail(o); }
static void restart(sd_os *o) { o->reset(); o->stuck = false; o->haimrAt = 0; o->error = false; }

int main() {
	T("525A, high speed") { NEED(B->up() == 0); NEED(B->c.blocks() == 65536 && B->c.khz() == 50000 && B->c.wide() && !strcmp(B->c.name(), "SD32M")); NEED(!B->o.writes);
		NEED(B->c.cid()[0] >> 16 == 0x1234); B->sweep(); NEED(B->o.maxKHz == 50000 && !B->c.retries() && !said); NEED(B->o.stops == 30); }
	struct { uint32_t id; uint8_t rev; } all[] = { {0x5209,0}, {0x5227,0}, {0x5229,0}, {0x5229,1}, {0x5229,2}, {0x5229,3}, {0x522a,0}, {0x5249,2}, {0x525a,1}, {0x5286,0}, {0x5287,0}, {0x5289,0} };
	for (auto &x : all) { static char nm[32]; const RTSXChip *c = RTSXHost::find(x.id); NEED(c); NEED(c->bar == (x.id == 0x525a ? 0x14 : 0x10)); NEED(!!(c->flags & RTSX_F_BOARD) == (x.id == 0x5227 || x.id == 0x522a || x.id == 0x5249 || x.id == 0x525a)); snprintf(nm, sizeof(nm), "%s revision %u", c->name, x.rev);
		T(nm) { B->o.flags = c->flags; B->o.rev = x.rev; NEED(B->up() == 0); B->sweep(); NEED(!B->c.retries()); B->h.quiet(); NEED(!B->o.powered() && !B->o.bier && !B->o.r[RTSX_CARD_OE]); } }
	NEED(!RTSXHost::find(0x5260) && !RTSXHost::find(0x8168));
	T("unknown revision") { B->o.flags = RTSX_F_5229; B->o.rev = 9; NEED(B->up() == SD_ENXIO); NEED(!B->o.cmds); }
	T("no asic") { B->o.cfg1c = 0x10; NEED(B->up() == SD_ENXIO); }
	T("sdsc, spec 1") { B->o.sdhc = B->o.v2 = false; NEED(B->up() == 0); NEED(B->c.blocks() == 65536); B->sweep(); }
	T("no high speed in the card") { B->o.hs = false; NEED(B->up() == 0); NEED(B->c.khz() == 25000); B->sweep(); }
	T("the card offers high speed and then refuses it") { B->o.hsNot = true; NEED(B->up() == 0); NEED(B->c.khz() == 25000); B->sweep(); }
	T("write protected") { B->o.writable = false; NEED(B->up() == 0); NEED(B->c.readOnly() && B->c.transfer(true, 5, 9) == SD_EROFS && !B->o.writes); NEED(B->c.transfer(false, 5, 9) == 0); }
	for (uint32_t f : { (uint32_t)RTSX_F_BOARD, (uint32_t)RTSX_F_5229 | RTSX_F_BOARD, (uint32_t)RTSX_F_525A | RTSX_F_BOARD }) for (int k = 0; k < 16; k++) {
		static char nm[96]; snprintf(nm, sizeof(nm), "switches: chip %u, wp %s, cd %s, lock %s, slot %s", f, k & 1 ? "reversed" : "normal", k & 2 ? "reversed" : "normal", k & 4 ? "on" : "off", k & 8 ? "empty" : "full");
		T(nm) { B->o.flags = f; B->o.wpWired = k & 1; B->o.cdWired = k & 2; B->o.writable = !(k & 4); B->o.in = !(k & 8); B->o.wiring = 0x00300000 | (k & 1) << 22 | (k >> 1 & 1) << 23;
			int e = B->up(); NEED(B->h.present() == !(k & 8)); NEED(B->h.writable() == !(k & 4)); NEED(k & 8 ? e == SD_ENXIO || e == SD_ETIMEDOUT : e == 0 && B->c.readOnly() == !!(k & 4)); NEED(said == !!(k & 3) || k & 8);
			if (!e) { B->h.quiet(); B->o.reset(); NEED(B->h.start() == 0 && B->h.present() && B->h.writable() == !(k & 4)); } } }
	T("the maker said nothing about the switches") { B->o.board = 1 << 24; B->o.wiring = 0xffffffff; NEED(B->up() == 0); NEED(!B->c.readOnly()); B->o.wiring = 0x00c00000; B->o.haimrAt = 0; NEED(B->up() == 0); NEED(!B->c.readOnly() && !said); }
	T("somebody turned a switch before us") { B->o.reset(); B->o.r[0xff03] = 0x30; now = 1; here = &B->o; B->o.data = B->buf.data(); B->o.list = B->list; B->h.init(&B->o, B->o.flags, B->buf.data(), DATAPA, B->list, LISTPA); B->c.init(&B->h);
		NEED(B->h.attach() == 0 && B->h.start() == 0 && B->h.present() && B->h.writable()); }
	T("ok for the list and ok for the data") { B->o.okTwice = true; B->o.dmaLag = 400; NEED(B->up() == 0); B->sweep(); NEED(!B->c.retries()); }
	T("the same, no DMA done bit") { B->o.okTwice = B->o.noDone = true; B->o.dmaLag = 4000; NEED(B->up() == 0); B->sweep(); NEED(!B->c.retries()); }
	T("the same, DMA done and still busy") { B->o.busyStays = true; NEED(B->up() == 0); B->sweep(); NEED(!B->c.retries()); }
	T("ok left over from before") { B->o.spurious = 1 << 30; NEED(B->up() == 0); B->sweep(); NEED(!B->c.retries()); }
	T("interrupt never comes") { B->o.lostIrq = true; NEED(B->up() == 0); B->sweep(); NEED(!B->c.retries()); }
	T("interrupts are used") { NEED(B->up() == 0); uint64_t t = now; for (int i = 0; i < 20; i++) NEED(B->c.transfer(i & 1, i * 128, 128) == 0); NEED(now - t < 20 * 6000); }
	T("ok gets lost") { NEED(B->up() == 0); B->o.noOk = 1; NEED(B->c.transfer(false, 9, 64) == 0); NEED(!memcmp(B->buf.data(), &B->o.mem[9 * 512], 64 * 512)); NEED(B->c.retries() == 1); }
	T("one checksum error of each kind") { NEED(B->up() == 0); int *k[] = { &B->o.crcAnswer, &B->o.crcRead, &B->o.crcWrite, &B->o.quietCrc, &B->o.hang, &B->o.refuse, &B->o.otherAnswer };
		uint32_t n = 0; for (int *x : k) for (int w = 0; w < 2; w++) { if ((x == &B->o.crcRead) == (w == 1) && (x == &B->o.crcRead || x == &B->o.crcWrite)) continue; if (x == &B->o.crcWrite && !w) continue;
			*x = 1; std::vector<uint8_t> v(64 * 512, (uint8_t)(0x40 + n)); if (w) memcpy(B->buf.data(), v.data(), v.size()); NEED(B->c.transfer(w, 700, 64) == 0); NEED(!*x); NEED(!memcmp(B->buf.data(), &B->o.mem[700 * 512], 64 * 512)); if (w) NEED(B->o.mem[700 * 512] == 0x40 + n); NEED(B->c.retries() == ++n); } }
	T("checksum errors for ever") { NEED(B->up() == 0); B->o.crcRead = 1000; uint64_t t = now; NEED(B->c.transfer(false, 0, 8) == SD_EIO); NEED(now - t < 5000000); B->o.crcRead = 0; NEED(B->c.transfer(false, 0, 8) == 0); }
	T("cmd12 is told") { NEED(B->up() == 0); B->o.wpHit = 1; NEED(B->c.transfer(true, 100, 16) == SD_EROFS); B->o.eccHit = 9; NEED(B->c.transfer(false, 100, 16) == SD_EIO); B->o.eccHit = 0; NEED(B->c.transfer(false, 100, 16) == 0); }
	T("slow write") { B->o.slowWrite = 300; NEED(B->up() == 0); NEED(B->c.transfer(true, 0, 8) == 0); NEED(!B->o.busy); }
	T("data never ends") { NEED(B->up() == 0); B->o.hang = 1 << 30; uint64_t t = now; NEED(B->c.transfer(false, 0, 8) == SD_ETIMEDOUT); NEED(now - t < 20000000); }
	for (int k = 0; k < 60; k++) { test = "a register access that never ends"; Bench *B = new Bench; B->o.stuckIn = k; B->o.stuckForEver = true; uint64_t t = now = 1; int e = B->up(); if (!e) e = B->c.transfer(true, 0, 8); NEED(e || k > 55);
		B->h.quiet(); NEED(now - t < 5000000); delete B; }
	printf("ok   a register access that never ends, at 60 places\n");
	T("started again while an access hangs") { NEED(B->up() == 0); B->o.stuck = true; uint64_t t = now; NEED(B->h.start() == SD_ETIMEDOUT && said == 1); NEED(now - t < 50000); NEED(B->c.identify() != 0); B->o.reset(); B->o.stuck = false; NEED(B->h.start() == 0 && B->c.identify() == 0); B->sweep(); }
	T("an access hangs, ends, and another one hangs") { NEED(B->up() == 0); for (int i = 1; i < 4; i++) { B->o.stuckIn = 0; B->o.stuckForEver = true; NEED(B->h.clock(25000, false) != 0); NEED(said == i);
		B->o.stuck = B->o.stuckForEver = false; B->o.stuckIn = -1; NEED(B->h.clock(25000, false) == 0); } }
	for (int k = 0; k < 40; k++) { test = "no word while it is only tried again"; Bench *B = new Bench; NEED(B->up() == 0); said = 0; B->h.hush(true); B->o.stuckForEver = true; B->o.stuckIn = k; (void)B->h.start(); NEED(!said); delete B; }
	printf("ok   no word while it is only tried again\n");
	T("a command over an error that couldn't be cleared") { NEED(B->up() == 0); B->o.stuckIn = 0; B->o.noOk = 1000; NEED(B->c.transfer(false, 9, 64) != 0); int n = B->o.noOk; uint64_t t = now; NEED(B->c.transfer(false, 9, 64) != 0); if (getenv("SHOW")) printf("%d %llu\n", n - B->o.noOk, (unsigned long long)(now - t)); NEED(B->o.noOk == n && now - t < 300000); }
	T("somebody else's access is running at the start") { B->o.haimrAt = 3000; NEED(B->up() == 0); B->sweep(); NEED(!said); }
	for (int k = 0; k < 40; k++) { test = "pulled"; Bench *B = new Bench; B->o.pullIn = k; int e = B->up(); uint64_t t = now; if (!e) for (int i = 0; i < 40 && !e; i++) e = B->c.transfer(i & 1, i * 64, 64);
		NEED(e == SD_ENXIO); NEED(now - t < 1000000); NEED(B->h.cardChanged() && !B->h.present()); delete B; }
	for (int k = 0; k < 20; k++) { test = "swapped inside a command"; Bench *B = new Bench; NEED(B->up() == 0); B->o.swap = true; B->o.pullIn = k; int e = 0; uint32_t w = 0;
		for (int i = 0; i < 40 && !e; i++) { w = B->o.writes; e = B->c.transfer(i & 1, i * 64, 64); } NEED(e == SD_ENXIO && B->o.writes - w <= 1); uint32_t cid[4]; memcpy(cid, B->c.cid(), 16); NEED(B->c.identify() == 0 && !B->c.sameCard(cid)); delete B; }
	printf("ok   pulled and swapped at 60 places\n");
	T("pulled in the middle of the data") { NEED(B->up() == 0); B->o.hang = 1; B->o.lostIrq = true; struct Out { static void cut(sd_os *o) { o->in = false; } }; NEED(B->c.transfer(false, 0, 1) == 0 || true);
		Out::cut(&B->o); uint64_t t = now; NEED(B->c.transfer(false, 0, 64) == SD_ENXIO); NEED(now - t < 100000); }
	T("addresses lost, bus gives zeros") { SDAlive a; a.init(); NEED(B->up() == 0 && a.fit(&B->h)); B->o.blank = true; NEED(B->h.start() != 0); a.lost();
		NEED(!a.fit(&B->h) && a.look(&B->h) == SDAlive::DOWN && !a.fit(&B->h));         /* so AnathemaSD.cpp puts the addresses back */
		B->o.blank = false; NEED(!a.fit(&B->h)); int n = 0; while (a.look(&B->h) != SDAlive::AGAIN) NEED(++n < 5); NEED(a.fit(&B->h)); }
	T("reader gone") { NEED(B->up() == 0); B->o.gone = true; uint64_t t = now; NEED(B->c.transfer(false, 0, 8) == SD_ENXIO); NEED(!B->h.present() && !B->h.interrupted()); B->h.quiet(); B->h.idleWait(500); NEED(now - t > 400000 && now - t < 700000); }
	T("interrupt: ours, once") { NEED(B->up() == 0); (void)B->h.cardChanged(); B->h.idleWait(1); NEED(!B->h.interrupted()); B->o.bier = 0; pull(&B->o); NEED(!B->h.interrupted()); B->o.bier = RTSX_SD_INT; NEED(B->h.interrupted()); NEED(!B->o.bier && !B->h.interrupted()); NEED(B->h.cardChanged()); }
	T("sleep and wake") { NEED(B->up() == 0); uint32_t cid[4]; memcpy(cid, B->c.cid(), 16); B->h.quiet(); B->o.reset(); NEED(B->h.start() == 0); NEED(B->c.identify() == 0 && B->c.sameCard(cid)); B->sweep(); }
	T("somebody else's transfer is running") { B->o.reset(); NEED(B->up() == 0); B->o.listOn = B->o.dmaOn = true; NEED(B->h.start() == 0); NEED(!B->o.listOn && !B->o.dmaOn); NEED(B->c.identify() == 0); }
	faults();
	puts("all good");
}
