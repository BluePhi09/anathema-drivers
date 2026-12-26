// SPDX-License-Identifier: MIT
// AnathemaSD's portable part against a strict pretend controller and card. Written from the SD specifications' public
// simplified texts and the driver's own headers. A step the standard forbids ends the test at once.
#include "../src/sdhc.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static const char *test = "";
#define FAULTS_FIRST
#include "faults.h"

struct sd_os {
	// what this machine is like
	uint32_t caps = 0x01e80000 | 50 << 8, version = 1;
	bool in = true, writable = true, sdhc = true, v2 = true, mmc = false, locked = false, tmpWP = false, hs = true, hsNot = false;
	bool lostIrq = false, noStop = false, swap = false;
	int crc = 0, crcAt50 = 0, wpHit = 0, eccHit = 0, timeoutBit = 0, pullIn = -1, slowWrite = 0, lateBuffer = 0, hang = 0;
	bool csdLies = false, statusStays = false, noReset = false, oneReset = false, stuck = false, asked = false; int oddSwitch = 0, oddCSD = 0, oddCID = 0; bool zero = false, taken = false;
	uint32_t serial = 0x1234;
	// state
	uint32_t r[64] = {}, sen = 0, sig = 0, status = 0, adma = 0, blk = 0, arg = 0;
	uint32_t clk = 0, pwr = 0, hc = 0, mode = 0, state = 0, busy = 0, cfg[1024] = {};
	bool app = false, hsOn = false, wide = false, inhibit = false, selected = false, gone = false;
	std::vector<uint8_t> mem = std::vector<uint8_t>(64 << 20), fifo;
	size_t pos = 0;
	bool pioWrite = false; uint32_t pioBlocks = 0; uint64_t pioAt = 0;
	uint32_t writes = 0, cmds = 0, waits = 0, maxKHz = 0, last = 0;
	uint8_t *data; uint32_t *desc;
	uint32_t kHz() const { if (!(clk & 4)) return 0; uint32_t d = clk >> 8, b = (caps >> 8 & (version >= 2 ? 255 : 63)) * 1000;
		if (version >= 2) { d = (d & 255) | (clk >> 6 & 3) << 8; } return d ? b / (2 * d) : b; }
	uint64_t blocks() const { return sdhc ? 131072 : 65536; }
};
static uint64_t now = 1;
static int said;
static const uint32_t DATAPA = 0x10000000, DESCPA = 0x20000000;
uint64_t sdNow() { return now; }
static uint64_t spun;                                   // microseconds of processor taken by waiting
void sdDelay(uint32_t us) { now += us; spun += us; }
void sdSleep(uint32_t ms) { now += ms * 1000; }
void sdWaitIrq(struct sd_os *o, uint32_t ms) {
	o->waits++;
	if (!o->lostIrq && (o->status & o->sig)) { o->sig = 0; now += 5; return; }
	o->sig = 0; now += ms * 1000;
}
void sdLog(const char *f, ...) { said++; if (getenv("V")) { va_list a; va_start(a, f); vprintf(f, a); puts(""); va_end(a); } }
uint32_t sdCfgRead(sd_os *o, uint32_t reg, int) { return o->cfg[reg / 4]; }
void sdCfgWrite(sd_os *o, uint32_t reg, int n, uint32_t v) { if (n == 4) { if (reg != 0x800) NEED(o->cfg[0x200] & 1); o->cfg[reg / 4] = v; } }

static void raise(sd_os *o, uint32_t b) { if (b >> 16) b |= 0x8000; o->status |= b & (o->sen | 0x8000); }
static void pull(sd_os *o) { o->in = false; o->selected = false; o->state = 0; o->fifo.clear(); o->pioBlocks = 0; raise(o, 1 << 7); if (o->swap) { o->in = true; o->serial++; o->pullIn = -1; } }
static void put(uint32_t *r, int start, int len, uint32_t v) { for (int i = 0; i < len; i++) { int b = start + i - 8; if (v >> i & 1) r[b / 32] |= 1U << b % 32; } }
static uint32_t r1(sd_os *o) { return o->state << 9 | (o->busy ? 0 : 1 << 8) | (o->app ? 1 << 5 : 0) | (o->locked ? 1 << 25 : 0); }

static void command(sd_os *o, uint32_t v) {
	uint32_t op = v >> 8 & 63, *r = &o->r[4], blklen = o->blk & 0xfff, n = o->blk >> 16, kHz = o->kHz();
	bool data = v & 32, app = o->app, rd = o->mode & 16;
	if (!(o->mode & 32)) n = 1;
	o->cmds++; o->app = false; o->last = op;
	NEED(o->pwr & 1); NEED(kHz); NEED(!o->inhibit || op == 12);
	if (o->state < 3) NEED(kHz <= 400);
	NEED(kHz <= (o->hsOn ? 50000u : 25000u)); if (kHz > o->maxKHz) o->maxKHz = kHz;
	if (!o->in) { raise(o, 1 << 16); return; }
	if (o->pullIn == 0) { pull(o); return; }
	if (o->pullIn > 0) o->pullIn--;
	memset(r, 0, 16);
	auto done = [&](uint32_t resp, uint32_t kind) { NEED((v & 3) == (kind & 3)); NEED((v & 0x18) == (kind & 0x18)); r[0] = resp; raise(o, 1); };
	const uint32_t R1 = 0x1a, R2 = 0x09, R3 = 2;
	auto silent = [&]() { raise(o, 1 << 16); o->inhibit = true; };
	auto bytes = [&](const uint8_t *p, uint32_t len) { NEED(data && rd && blklen == len && n == 1);
		if (o->mode & 1) { NEED(o->desc[1] == DATAPA); memcpy(o->data, p, len); raise(o, 2); } else { o->fifo.assign(p, p + len); o->pos = 0; o->pioBlocks = 1; raise(o, 32); } };
	if (op == 0) { o->state = 1; o->hsOn = o->wide = o->selected = false; done(0, 0); return; }
	if (op == 8) { if (!o->v2 || o->mmc) return silent(); done(o->arg & 0xfff, R1); return; }
	if (op == 55) { if (o->mmc) return silent(); o->app = true; done(r1(o), R1); return; }
	if (app && op == 41) { bool ready = o->arg && now > 300000; if (ready && o->sdhc && !(o->arg >> 30 & 1)) ready = false;
		if (ready) o->state = 2;
		done(0x00ff8000 | (ready ? 1U << 31 | (o->sdhc ? 1U << 30 : 0) : 0), R3); return; }
	if (op == 2) { NEED(o->state == 2); o->state = 3; put(r, 120, 8, 3); const char *nm = "SD64M"; for (int i = 0; i < 5; i++) put(r, 96 - 8 * i, 8, nm[i]); put(r, 24, 32, o->serial);
		NEED((v & 0x1b) == R2); raise(o, 1); return; }
	if (op == 3) { done(0xabcd << 16 | 0x500, R1); return; }
	if (op == 9) { NEED(o->arg >> 16 == 0xabcd); if (o->sdhc != o->csdLies) { put(r, 126, 2, 1); put(r, 48, 22, 127); put(r, 80, 4, 9); } else { put(r, 80, 4, 10); put(r, 62, 12, 63); put(r, 47, 3, 7); }
		put(r, 84, 12, 0x5b5); put(r, 12, 1, o->tmpWP); if (o->oddCSD && !--o->oddCSD) r[1] ^= 0x4000; NEED((v & 0x1b) == R2); raise(o, 1); return; }
	if (op == 10) { NEED(o->arg >> 16 == 0xabcd && o->state == 3); put(r, 120, 8, 3); const char *nm = "SD64M"; for (int i = 0; i < 5; i++) put(r, 96 - 8 * i, 8, nm[i]); put(r, 24, 32, o->serial); o->asked = true; if (o->oddCID && !--o->oddCID) r[2] ^= 4; NEED((v & 0x1b) == R2); raise(o, 1); return; }
	if (op == 7) { NEED(o->arg >> 16 == 0xabcd); o->selected = true; done(r1(o), R1); o->state = 4; return; }
	NEED(o->selected);
	if (op == 13) { NEED(o->arg >> 16 == 0xabcd); done(r1(o), R1); if (o->busy && !--o->busy) o->state = 4; return; }
	if (op == 12) { o->state = 4; o->pioBlocks = 0; o->fifo.clear(); done(r1(o), R1); return; }
	NEED(!o->busy && o->state == 4);
	if (op == 16) { NEED(!o->sdhc && o->arg == 512); done(r1(o), R1); return; }
	if (app && op == 51) { uint8_t scr[8] = { (uint8_t)(o->v2 ? 2 : 1), 5 }; done(r1(o), R1); bytes(scr, 8); return; }
	if (app && op == 6) { o->wide = o->arg == 2; done(r1(o), R1); return; }
	if (op == 6) { uint8_t s[64] = {}; s[13] = o->hs ? 3 : 1; s[16] = o->hs && !o->hsNot ? 1 : 15; if (o->hs && !o->hsNot && o->arg >> 31) o->hsOn = true; done(r1(o), R1); bytes(s, 64); return; }
	NEED(!app); NEED(op == 17 || op == 18 || op == 24 || op == 25); NEED(data && blklen == 512 && n >= 1 && n <= 512);
	NEED(rd == (op < 20)); NEED((n > 1) == (op & 1) || op == 18 || op == 17); NEED(op == 17 || op == 24 ? n == 1 : (o->mode & 0x26) == 0x26);
	NEED(!!(o->hc & 2) == o->wide); NEED(!o->locked);
	uint64_t at = o->sdhc ? (uint64_t)o->arg * 512 : o->arg; NEED(at % 512 == 0 && at / 512 + n <= o->blocks());
	if (!rd) { NEED(o->writable && !o->tmpWP); o->writes++; }
	done(r1(o), R1);
	if (o->pullIn == 0) { pull(o); return; }
	if (o->crc || (o->crcAt50 && kHz > 25000)) { if (o->crc) o->crc--; o->state = rd ? 5 : 6; o->inhibit = true; if (rd) memset(o->data, 0xee, 4096); raise(o, 1 << 21); return; }
	uint32_t stop = (rd ? 5 : 6) << 9 | 1 << 8;
	if (o->wpHit) { o->wpHit--; stop |= 1 << 26; }
	if (o->eccHit) { o->eccHit--; stop |= 1 << 21; }
	if (o->noStop) stop = 0xffffffff & ~(15 << 9);
	if (n > 1) r[3] = stop;
	if (o->hang) { o->hang--; return; }
	if (o->mode & 1) {
		uint32_t left = n * 512, *d = o->desc; NEED(o->adma == DESCPA && (o->hc & 0x18) == 0x10);
		for (;; d += 2) { uint32_t len = d[0] >> 16; NEED((d[0] & 0x31) == 0x21 && len && len <= left && d[1] >= DATAPA && d[1] + len <= DATAPA + SDCARD_CHUNK);
			uint8_t *h = o->data + (d[1] - DATAPA); if (rd) memcpy(h, &o->mem[at], len); else memcpy(&o->mem[at], h, len);
			at += len; left -= len; if (d[0] & 2) break; }
		NEED(!left);
		if (!rd) { o->state = 7; o->busy = 1 + o->slowWrite; }
		raise(o, 2 | (o->timeoutBit ? 1 << 20 : 0));
		return;
	}
	o->pioBlocks = n; o->pioWrite = !rd; o->pioAt = at; o->pos = 0; o->state = rd ? 5 : 6;
	if (rd) { o->fifo.assign(&o->mem[at], &o->mem[at] + n * 512); raise(o, 32); } else { o->fifo.clear(); raise(o, 16); }
}

uint32_t sdRead(sd_os *o, uint32_t reg, int n) {
	if (o->gone) return 0xffffffffU >> (32 - 8 * n);
	if (o->zero) return 0;
	switch (reg) {
	case 0x10: case 0x14: case 0x18: case 0x1c: return o->r[reg / 4];
	case 0x20: { NEED(!o->pioWrite && o->pos + 4 <= o->fifo.size() && o->pioBlocks); uint32_t v; memcpy(&v, &o->fifo[o->pos], 4); o->pos += 4;
		if (o->pos == o->fifo.size()) { o->pioBlocks = 0; if (o->state == 5) o->state = 4; raise(o, 2); } return v; }
	case 0x24: if (o->oddSwitch && o->asked && !--o->oddSwitch) return 1 << 16 | 1 << 17 | 1 << 18;
		return (o->in ? 3 << 16 : 0) | (o->writable ? 1 << 19 : 0) | (o->inhibit || o->taken || o->stuck ? 2 : 0) |
		(o->pioBlocks && o->in ? (o->pioWrite ? 1 << 10 : 1 << 11) : 0);
	case 0x28: return o->hc;
	case 0x29: return o->pwr;
	case 0x2c: return o->clk | (o->clk & 1 ? 2 : 0);
	case 0x2f: return o->noReset ? 1 : 0;
	case 0x30: return o->status;
	case 0x34: return o->sen;
	case 0x38: return o->sig;
	case 0x40: return o->caps;
	case 0xfe: return o->version;
	}
	printf("FAIL %s: read of 0x%x\n", test, reg); exit(1);
}
void sdWrite(sd_os *o, uint32_t reg, int n, uint32_t v) {
	if (o->gone) return;
	switch (reg) {
	case 0x04: NEED(n == 2); o->blk = (o->blk & 0xffff0000) | v; return;
	case 0x06: NEED(n == 2); o->blk = (o->blk & 0xffff) | v << 16; return;
	case 0x08: o->arg = v; return;
	case 0x0c: NEED(n == 2); o->mode = v; return;
	case 0x0e: NEED(n == 2); command(o, v); return;
	case 0x20: { NEED(o->pioWrite && o->pioBlocks); uint8_t *p = (uint8_t *)&v; o->fifo.insert(o->fifo.end(), p, p + 4);
		if (o->fifo.size() == 512u * o->pioBlocks) { memcpy(&o->mem[o->pioAt], o->fifo.data(), o->fifo.size()); o->pioBlocks = 0; o->pioWrite = false; o->state = 7; o->busy = 1; raise(o, 2); } return; }
	case 0x28: o->hc = v; return;
	case 0x29: if (!(v & 1) && o->pwr) { o->state = 0; o->selected = o->hsOn = o->wide = false; } o->pwr = v; return;
	case 0x2c: o->clk = v; return;
	case 0x2e: NEED(v == 14); return;
	case 0x2f: if ((o->oneReset && v == 6) || (o->stuck && !(v & 1))) return;
		if (v & 1) { o->stuck = false; o->pwr = o->clk = o->hc = o->sen = o->sig = o->status = 0; o->state = 0; } o->inhibit = false; o->fifo.clear(); o->pioBlocks = 0; o->pioWrite = false; return;
	case 0x30: o->status &= ~(o->statusStays ? v & ~1U : v); if (!(o->status >> 16)) o->status &= 0x7fff; return;
	case 0x34: o->sen = v; return;
	case 0x38: o->sig = v; return;
	case 0x58: o->adma = v; return;
	case 0x5c: NEED(v == 0); return;
	}
	printf("FAIL %s: write to 0x%x\n", test, reg); exit(1);
}

struct Bench {
	sd_os o; SDHCHost h; SDCard c;
	alignas(8) uint32_t desc[SDHC_ADMA_BYTES / 4]; std::vector<uint8_t> buf = std::vector<uint8_t>(SDCARD_CHUNK);
	uint32_t flags = 0;
	int up() {
		now = 1; o.data = buf.data(); o.desc = desc;
		for (size_t i = 0; i < o.mem.size(); i += 4) { uint32_t v = (uint32_t)i * 2654435761u; memcpy(&o.mem[i], &v, 4); }
		h.init(&o, flags, buf.data(), DATAPA, desc, DESCPA); c.init(&h);
		SDHCHost::pciQuirks(&o, flags);
		int e = h.attach(); if (e) return e;
		if ((e = h.start())) return e;
		return c.identify();
	}
	void sweep() {                          // reads, writes, reads again; all sizes, both ends of the card
		for (uint32_t n : { 1u, 2u, 7u, 64u, 65u, 512u }) for (uint64_t b : { (uint64_t)0, (uint64_t)4097, o.blocks() - n }) {
			memset(buf.data(), 0, buf.size()); NEED(c.transfer(false, b, n) == 0); NEED(!memcmp(buf.data(), &o.mem[b * 512], n * 512));
			std::vector<uint8_t> w(n * 512); for (auto &x : w) x = (uint8_t)rand();
			memcpy(buf.data(), w.data(), w.size()); NEED(c.transfer(true, b, n) == 0); NEED(!memcmp(w.data(), &o.mem[b * 512], w.size()));
		}
		NEED(c.transfer(false, o.blocks(), 1) == SD_EINVAL); NEED(c.transfer(false, o.blocks() - 1, 2) == SD_EINVAL);
		NEED(c.transfer(true, ~0ULL, 2) == SD_EINVAL); NEED(c.transfer(false, 0, 513) == SD_EINVAL);
	}
};
#define T(name) test = name; for (Bench *B = new Bench; B; delete B, B = nullptr, printf("ok   %s\n", name))

#define MEMORY B->desc
#include "faults.h"
static void lost(sd_os *o) { (void)o; }
static void restart(sd_os *o) { o->pwr = o->clk = o->hc = o->sen = o->sig = o->status = o->state = o->busy = 0; o->inhibit = o->selected = o->hsOn = o->wide = o->app = o->pioWrite = false; o->pioBlocks = 0; o->fifo.clear(); }

int main() {
	T("sdhc, dma, high speed") { NEED(B->up() == 0); NEED(B->c.blocks() == 131072 && B->c.khz() == 50000 && B->c.wide() && !strcmp(B->c.name(), "SD64M")); NEED(B->o.writes == 0); NEED(B->h.usesDMA()); B->sweep(); NEED(B->o.maxKHz == 50000 && B->c.retries() == 0); }
	T("no dma") { B->flags = SDHC_F_NODMA; NEED(B->up() == 0); NEED(!B->h.usesDMA()); B->sweep(); NEED(B->c.retries() == 0); }
	T("version 3 clock, 200 MHz base") { B->o.version = 2; B->o.caps = 0x01e80000 | 200 << 8; NEED(B->up() == 0); B->sweep(); NEED(B->o.maxKHz == 50000); }
	T("odd base clock") { B->o.version = 2; B->o.caps = 0x01e80000 | 208 << 8; NEED(B->up() == 0); NEED(B->o.maxKHz <= 50000 && B->o.maxKHz == 34666); }
	T("sdsc, spec 1") { B->o.sdhc = B->o.v2 = false; NEED(B->up() == 0); NEED(B->c.blocks() == 65536); B->sweep(); }
	T("no high speed in the card") { B->o.hs = false; NEED(B->up() == 0); NEED(B->c.khz() == 25000); B->sweep(); }
	T("the card offers high speed and then refuses it") { B->o.hsNot = true; NEED(B->up() == 0); NEED(B->c.khz() == 25000); B->sweep(); }
	T("gl9755") { B->flags = SDHC_F_GL9755; NEED(B->up() == 0); NEED((B->o.cfg[0x64 / 4] & 0xffff) == (0x244 | 3 << 12 | 1 << 15)); NEED(B->o.cfg[0x200] == 0); B->sweep(); }
	T("interrupt never comes") { B->o.lostIrq = true; NEED(B->up() == 0); B->sweep(); }
	T("mmc is left alone") { B->o.mmc = true; NEED(B->up() == SD_EINVAL); NEED(B->o.writes == 0 && B->c.blocks() == 0); }
	T("soldered in is left alone") { B->o.caps |= 1 << 30; NEED(B->up() == SD_ENXIO); NEED(B->o.cmds == 0); }
	for (int k = 0; k < 2; k++) { T("size and answer disagree about blocks or bytes") { B->o.sdhc = k; B->o.csdLies = true; NEED(B->up() == SD_EIO); NEED(B->c.blocks() == 0 && B->o.writes == 0); } }
	T("a status bit that stays up doesn't take the processor") { NEED(B->up() == 0); B->o.statusStays = true; B->o.hang = 1; uint32_t w = B->o.waits; uint64_t t = now; (void)B->c.transfer(false, 0, 8); NEED(B->o.waits - w < 20000 && now - t < 30000000); }
	T("a busy that stays up doesn't take the processor") { NEED(B->up() == 0); B->o.taken = true; uint64_t t = now, s = spun; NEED(B->c.transfer(false, 0, 8)); NEED(now - t > 900000 && spun - s < (now - t) / 20); }
	T("lines are freed one after the other") { B->o.oneReset = true; NEED(B->up() == 0); B->o.crc = 1; uint64_t t = now; NEED(B->c.transfer(true, 77, 8) == 0); NEED(now - t < 500000); }
	S("a line that stays busy needs a whole start, and says so") { NEED(B->up() == 0); B->o.stuck = true; uint64_t t = now; NEED(B->c.transfer(false, 0, 8)); NEED(now - t < 2000000 && !B->h.started()); NEED(B->h.start() == 0 && B->h.started()); }
	S("a line that is busy for a while needs no whole start") { NEED(B->up() == 0); B->o.taken = true; hurry = now + 100000; NEED(B->c.transfer(false, 0, 8)); hurry = 0; B->o.taken = false; NEED(B->h.started()); NEED(B->c.transfer(false, 0, 8) == 0); }
	T("sleep doesn't wait for a controller that stays busy") { NEED(B->up() == 0); B->o.taken = true; uint64_t t = now; hurry = now + 100000; NEED(B->c.transfer(false, 0, 8)); hurry = 0; NEED(now - t < 400000); }
	T("locked card") { B->o.locked = true; NEED(B->up() == SD_EINVAL); }
	T("switch says read only") { B->o.writable = false; NEED(B->up() == 0); NEED(B->c.readOnly()); NEED(B->c.transfer(false, 5, 9) == 0); NEED(B->c.transfer(true, 5, 9) == SD_EROFS); NEED(B->o.writes == 0); }
	T("csd says read only") { B->o.tmpWP = true; NEED(B->up() == 0); NEED(B->c.readOnly() && B->c.transfer(true, 5, 1) == SD_EROFS); }
	T("one crc error, read and write") { NEED(B->up() == 0); B->o.crc = 1; NEED(B->c.transfer(false, 77, 64) == 0); NEED(!memcmp(B->buf.data(), &B->o.mem[77 * 512], 64 * 512));
		B->o.crc = 1; memset(B->buf.data(), 0x5a, 4096); NEED(B->c.transfer(true, 77, 8) == 0); NEED(B->o.mem[77 * 512] == 0x5a && B->c.khz() == 50000 && B->c.retries() == 2); }
	T("crc errors at 50 MHz") { B->o.crcAt50 = 1; NEED(B->up() == 0); NEED(B->c.khz() == 25000); uint32_t r = B->c.retries(); B->sweep(); NEED(B->c.retries() == r); }
	T("crc errors for ever") { NEED(B->up() == 0); B->o.crc = 1000; uint64_t t = now; NEED(B->c.transfer(false, 0, 8) == SD_EIO); NEED(now - t < 5000000); B->o.crc = 0; NEED(B->c.transfer(false, 0, 8) == 0); }
	T("cmd12 is told: write protected") { NEED(B->up() == 0); B->o.wpHit = 1; NEED(B->c.transfer(true, 100, 16) == SD_EROFS); }
	T("cmd12 is told: ecc error") { NEED(B->up() == 0); B->o.eccHit = 9; NEED(B->c.transfer(false, 100, 16) == SD_EIO); B->o.eccHit = 1; NEED(B->c.transfer(false, 100, 16) == 0); }
	T("controller without cmd12's answer") { B->o.noStop = true; NEED(B->up() == 0); B->sweep(); NEED(B->c.retries() == 0); }
	T("complete and timeout together") { B->o.timeoutBit = 1; NEED(B->up() == 0); B->sweep(); NEED(B->c.retries() == 0); }
	T("slow write") { B->o.slowWrite = 300; NEED(B->up() == 0); NEED(B->c.transfer(true, 0, 8) == 0); NEED(!B->o.busy); }
	T("card never ready again") { NEED(B->up() == 0); B->o.slowWrite = 1 << 30; uint64_t t = now; NEED(B->c.transfer(true, 0, 8) == SD_ETIMEDOUT); NEED(now - t < 30000000); }
	for (int dma = 0; dma < 2; dma++) for (int k = 0; k < 40; k++) { test = "pulled"; Bench *B = new Bench; B->flags = dma ? 0 : SDHC_F_NODMA; B->o.pullIn = k; int e = B->up();
		uint64_t t = now; if (!e) { for (int i = 0; i < 40 && !e; i++) e = B->c.transfer(i & 1, i * 64, 64); }
		NEED(e == SD_ENXIO); NEED(now - t < 1000000); NEED(B->h.cardChanged()); delete B; }
	printf("ok   pulled at 80 places\n");
	T("another card in at once") { NEED(B->up() == 0); NEED(!B->h.cardChanged()); uint32_t cid[4]; memcpy(cid, B->c.cid(), 16); pull(&B->o); B->o.in = true; B->o.serial = 99;
		NEED(B->c.transfer(true, 0, 8) == SD_ENXIO); NEED(B->o.writes == 0); NEED(B->h.present() && B->h.cardChanged()); NEED(B->c.identify() == 0); NEED(!B->c.sameCard(cid)); }
	for (int k = 0; k < 12; k++) { test = "swapped inside a command"; Bench *B = new Bench; NEED(B->up() == 0); B->o.swap = true; B->o.pullIn = k; int e = 0; uint32_t w = 0; uint64_t t = now;
		for (int i = 0; i < 40 && !e; i++) { w = B->o.writes; e = B->c.transfer(i & 1, i * 64, 64); } NEED(e == SD_ENXIO && B->o.writes - w <= 1); NEED(now - t < 900000); delete B; }
	printf("ok   swapped inside a command\n");
	T("controller gone") { NEED(B->up() == 0); B->o.gone = true; uint64_t t = now; NEED(B->c.transfer(false, 0, 8) == SD_ENXIO); NEED(!B->h.present()); B->h.quiet(); NEED(now - t < 1000000); }
	T("sleep and wake") { NEED(B->up() == 0); uint32_t cid[4]; memcpy(cid, B->c.cid(), 16); B->h.quiet(); NEED(!B->o.pwr && !B->o.sig && !B->o.clk); NEED(B->h.start() == 0); NEED(B->c.identify() == 0); NEED(B->c.sameCard(cid)); B->sweep(); }
	faults();
	S("a bus of zeros never looks started, also not after a try") { NEED(B->up() == 0); B->o.zero = true; NEED(!B->h.started()); for (int i = 0; i < 3; i++) { NEED(B->h.start()); NEED(!B->h.started()); } B->o.zero = false; restart(&B->o); B->well(67); }
	T("one misread size or name isn't believed") { for (int i : {1, 2}) { B->o.oddCSD = i; NEED(B->up() == SD_EIO); NEED(B->up() == 0 && B->c.blocks() == B->o.blocks()); } B->o.oddCID = 1; NEED(B->up() == SD_EIO); NEED(B->up() == 0); }
	T("one misread switch isn't believed") { for (int i = 1; i < 8; i++) { B->o.asked = false; B->o.oddSwitch = i; NEED(B->up() == 0); NEED(!B->o.oddSwitch && !B->c.readOnly()); } }
	S("a card that comes and goes gets slower") {
		SDFlap f; f.init(); uint64_t t = 5000000; NEED(f.ready(t));
		for (int i = 0; i < 3; i++) { f.online(t); f.offline(t += 400000); NEED(f.ready(t)); }
		for (uint64_t want : {2, 4, 8, 8, 8}) { f.online(t); f.offline(t += 400000); NEED(!f.ready(t + want * 1000000 - 1) && f.ready(t + want * 1000000)); t += want * 1000000; }
		f.online(t); f.offline(t += 3000000); NEED(f.ready(t)); f.online(t); f.offline(t += 1000); NEED(f.ready(t));
	}
	S("a card that failed gets three more tries, then waits to be pulled out") {
		SDRetry a; a.init(); NEED(!a.due());
		for (int want : {20, 60, 180}) { a.failed(); for (int i = 1; i < want; i++) NEED(!a.due()); NEED(a.due()); NEED(!a.due()); }
		a.failed(); for (int i = 0; i < 1000; i++) NEED(!a.due());
		a.init(); a.failed(); for (int i = 1; i < 20; i++) NEED(!a.due()); NEED(a.due());
	}
	S("tries that repeat themselves say nothing") { NEED(B->up() == 0); B->o.noReset = true; B->alive.lost(); said = 0; for (int i = 0; i < 40; i++) NEED(B->look() == SDAlive::DOWN); NEED(!said); NEED(B->h.start() && said == 1); B->o.noReset = false; restart(&B->o); B->well(66); }
	puts("all good");
}
