// Host test of adisp.cpp on a made-up DCN 2.1: the numbers are spelled out here, so a wrong constant can't agree with itself.
#include "adisp.h"
#include "apanel.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } } while (0)

struct Chip {
	int late;
	int zero;                            // so many reads of the frame counter give 0
	uint32_t skew;                       // the processor's clock, in hundredths of the real one
	uint32_t stop, seed;                 // the processor is taken away before or after any step, one time in `stop`, for up to 40 ms
	uint32_t r[0x6000]; uint64_t us, frameAt; int writes; bool gone, frozen, deaf; uint32_t oddAt; int odd; int pipe; uint64_t next, early; uint32_t earlyIn, highIs; bool armed, held;
	uint32_t &hubp(uint32_t o) { return r[0x34c0 + o + 0xdc * pipe]; }
	uint32_t &otg(uint32_t o) { return r[0x34c0 + o + 0x80 * pipe]; }
};
static void scanned(Chip *c)       // the first line of the new picture: the old one is out of use only now
{
	c->hubp(0x625) = (uint32_t)c->early; c->hubp(0x626) = (uint32_t)(c->early >> 32);
}
static void frame(Chip *c)
{
	scanned(c);
	c->otg(0x1b4c) = (c->otg(0x1b4c) + 1) & 0xffffff;
	if (c->armed && !c->deaf) { c->hubp(0x621) = (uint32_t)c->next; c->hubp(0x622) = (uint32_t)(c->next >> 32); c->hubp(0x61b) &= ~0x100u; c->armed = false; c->early = c->next; if (!c->earlyIn) scanned(c); }
	// an empty window sees no picture: the number stands still
	const bool sees = c->otg(0x1b6a) == 1920u << 16 && c->otg(0x1b6b) == 1080u << 16 && c->otg(0x1b6c) == 1920u << 16 && c->otg(0x1b6d) == 1080u << 16;
	if (c->otg(0x1b68) & 1) { c->otg(0x1b6e) = sees ? c->hubp(0x621) * 3 : 0; c->otg(0x1b6f) = 7; }
}
static void away(Chip *c);
static uint32_t rd1(void *x, uint32_t o) { Chip *c = (Chip *)x; if (c->odd && o == c->oddAt) { c->odd--; return 0xffffffff; }
	if (c->gone || o >= 0x6000) return 0xffffffff;
	if (c->zero && o == 0x34c0 + 0x1b4cu + 0x80 * c->pipe) { c->zero--; return 0; }
	// a low half read holds its high half still for the next read of that one
	if (o == 0x34c0 + 0x621u + 0xdc * c->pipe || o == 0x34c0 + 0x622u + 0xdc * c->pipe) return 0;      // SURFACE_INUSE on a laptop's panel the firmware lit (read 2026-12-27)
	if (o == 0x34c0 + 0x625u + 0xdc * c->pipe) { c->highIs = c->hubp(0x626); c->held = true; }
	if (o == 0x34c0 + 0x626u + 0xdc * c->pipe && c->held) { c->held = false; return c->highIs; }
	return c->r[o]; }
static void wr(void *x, uint32_t o, uint32_t v)
{
	Chip *c = (Chip *)x;
	c->writes++;
	if (c->gone) return;
	if (o >= 0x6000) { bad++; return; }
	c->r[o] = v;
	if (o == 0x34c0 + 0x60au + 0xdc * c->pipe) {          // the low half counts, with the high half as it is then
		c->next = (uint64_t)c->hubp(0x60b) << 32 | v;
		c->armed = true;
		c->hubp(0x61b) |= 0x100;
	}
}
static void dly(void *x, uint32_t us)
{
	Chip *c = (Chip *)x;
	static int waits;
	if (c->late && ++waits % c->late == 0) us += 3000;        // the processor was elsewhere
	for (c->us += us; !c->frozen && c->us - c->frameAt >= 16667; c->frameAt += 16667) frame(c);
	if (!c->frozen && c->us - c->frameAt >= c->earlyIn) scanned(c);
}
static void away(Chip *c)
{
	if (!c->stop || (c->seed = c->seed * 1103515245u + 12345) / 65536 % c->stop) return;
	const int late = c->late;
	c->late = 0; dly(c, 200 + (c->seed >> 8) % 40000); c->late = late;
}
static uint32_t rd(void *x, uint32_t o) { away((Chip *)x); const uint32_t v = rd1(x, o); away((Chip *)x); return v; }
static uint64_t now(void *x) { away((Chip *)x); const uint64_t t = ((Chip *)x)->us * (((Chip *)x)->skew ? ((Chip *)x)->skew : 100) / 100; away((Chip *)x); return t; }

static Chip c;
static ADisp d;
static void lit(int pipe)          // 1920x1080, 2200x1125, as a firmware leaves it
{
	memset(&c, 0, sizeof c);
	for (int i = 0; i < 4; i++) { c.pipe = i; c.hubp(0x5f3) = 1; }
	c.pipe = pipe;
	c.hubp(0x5f3) = 0; c.hubp(0x5e5) = 8; c.hubp(0x5ea) = 1080 << 16 | 1920; c.hubp(0x607) = 1919;
	c.hubp(0x60a) = c.hubp(0x621) = 0x00100000; c.hubp(0x60b) = c.hubp(0x622) = 0xf4; c.hubp(0x625) = 0x00100000; c.hubp(0x626) = 0xf4; c.early = 0xf400100000ULL;
	c.otg(0x1b41) = 1; c.otg(0x1b2a) = 2199; c.otg(0x1b2f) = 1124;
	c.otg(0x1b2b) = 192 << 16 | 2112; c.otg(0x1b36) = 41 << 16 | 1121; c.otg(0x1b2c) = 44 << 16; c.otg(0x1b37) = 5 << 16;
	memset(&d, 0, sizeof d);
	d.io = { &c, rd, wr, dly };
	d.base = 0x34c0;
}

// the display pipe's frames: apanel.h
static const uint64_t VRAM = 0xf400000000ULL, OFF = 0x1000000, ROOM = 0x7f0000, NEED = 7680 * 1080, WIN = 256u << 20;
static uint64_t ns() { return c.us * 1000; }
static uint64_t inUse() { return (uint64_t)c.hubp(0x622) << 32 | c.hubp(0x621); }
static void panelUp(APanel *p) { lit(1); CHECK(adTakeOver(&d) == kADOk); p->d = d; apInit(p, VRAM); CHECK(apScreens(p, OFF, ROOM, NEED, WIN) && p->n == 3); }
static void panel()
{
	APanel p;
	uint32_t at = 0;
	bool busy;
	panelUp(&p);
	CHECK(p.home == 0x100000 && c.writes == 0);
	for (int i = 1; i <= 50; i++) {                             // never into what is on the screen or on its way to it
		CHECK(apTarget(&p, &at) && at != p.home && VRAM + at != inUse());
		const uint64_t q = apShow(&p, at, ns(), &busy);
		CHECK(q == (uint64_t)i && !busy && apDone(&p, q, ns()) == kAPWait);
		uint32_t next = 0;
		CHECK(apTarget(&p, &next) && next != at && VRAM + next != inUse());
		dly(&c, 17000);
		CHECK(apDone(&p, q, ns()) == kAPDone && p.shown == q && inUse() == VRAM + at);
	}
	apHome(&p, ns()); dly(&c, 17000);
	CHECK(inUse() == VRAM + p.home && p.front == -1);
	const int w = c.writes;
	CHECK(apLook(&p, ns()) == kAPDone && !p.going);
	apHome(&p, ns());
	CHECK(c.writes == w);

	// a flip that never comes through: said once, the old picture stays, and the next frames go where the chip looks
	panelUp(&p);
	CHECK(apTarget(&p, &at)); uint64_t q = apShow(&p, at, ns(), &busy); dly(&c, 17000); CHECK(apDone(&p, q, ns()) == kAPDone);
	const uint32_t seen = at;
	c.deaf = true;
	CHECK(apTarget(&p, &at)); q = apShow(&p, at, ns(), &busy);
	for (int i = 0; i < 99; i++) { dly(&c, 1000); CHECK(apDone(&p, q, ns()) == kAPWait); }
	dly(&c, 2000); CHECK(apDone(&p, q, ns()) == kAPStuck && p.stuck && apDone(&p, q, ns()) == kAPDone);
	CHECK(apTarget(&p, &at) && at == seen && apShow(&p, at, ns(), &busy) == 0 && !busy);
	uint32_t from = 0, to = 0;
	CHECK(!apBehind(&p, &from, &to) && p.newest == seen);
	c.deaf = false; dly(&c, 17000);                             // the way home came through late: the picture has to follow it
	CHECK(inUse() == VRAM + p.home && apTarget(&p, &at) && at == p.home);
	CHECK(apLook(&p, ns()) == kAPDone && apBehind(&p, &from, &to) && from == seen && to == p.home);
	apCopied(&p, to); CHECK(!apBehind(&p, &from, &to));
	for (int i = 2; i <= kAPGiveUps + 1; i++) {                 // flips again, but not for ever
		apAgain(&p, ns()); CHECK(p.stuck == (i > kAPGiveUps));
		if (p.stuck) break;
		CHECK(apTarget(&p, &at) && at != p.home); q = apShow(&p, at, ns(), &busy); CHECK(q);
		c.deaf = true; for (int k = 0; k < 9; k++) { dly(&c, 11000); CHECK(apDone(&p, q, ns()) == kAPWait); }
		dly(&c, 2000); CHECK(apDone(&p, q, ns()) == kAPStuck && p.gaveUp == i);
		c.deaf = false; dly(&c, 17000); CHECK(apLook(&p, ns()) == kAPDone);
	}
	// a flip while one is on its way, waited for by nobody: the frame goes where the chip looks
	panelUp(&p);
	CHECK(apTarget(&p, &at) && apShow(&p, at, ns(), &busy) == 1 && apTarget(&p, &at) && apShow(&p, at, ns(), &busy) == 0 && busy && p.stuck);
	CHECK(apTarget(&p, &at) && at == p.home && apShow(&p, at, ns(), &busy) == 0 && !busy && p.newest == p.home);
	dly(&c, 17000);
	panelUp(&p); c.deaf = true; adFlip(&p.d, VRAM + p.scr[1]);  // the same with nothing under way that we know of
	CHECK(!p.going && apShow(&p, p.scr[0], ns(), &busy) == 0 && busy && apLook(&p, ns()) == kAPWait);
	apAgain(&p, ns()); CHECK(p.stuck);                                // no flip before the way home came through
	c.deaf = false; dly(&c, 17000);
	// software draws and the way home never comes through: its screen is to be copied, again and again; the way home is asked for once a second
	panelUp(&p);
	CHECK(apTarget(&p, &at)); q = apShow(&p, at, ns(), &busy); dly(&c, 17000); CHECK(apDone(&p, q, ns()) == kAPDone);
	const uint32_t last = at;
	c.deaf = true; apHome(&p, ns());
	CHECK(apLook(&p, ns()) == kAPWait && !apBehind(&p, &from, &to));
	for (int i = 0; i < 9; i++) { dly(&c, 11000); CHECK(apLook(&p, ns()) == kAPWait); }
	dly(&c, 2000); CHECK(apLook(&p, ns()) == kAPStuck);
	for (int i = 0; i < 3; i++) { CHECK(apBehind(&p, &from, &to) && from == p.home && to == last); apCopied(&p, to); }
	const int n0 = c.writes;
	for (int i = 0; i < 300; i++) { dly(&c, 10100); CHECK(apLook(&p, ns()) == kAPWait); }
	CHECK(c.writes == n0 + 6);                                  // two registers each time
	c.deaf = false; dly(&c, 17000); CHECK(apLook(&p, ns()) == kAPDone && !apBehind(&p, &from, &to));

	// the card is gone in the middle of a flip: nobody waits, nothing is drawn or written
	panelUp(&p);
	CHECK(apTarget(&p, &at)); q = apShow(&p, at, ns(), &busy);
	c.gone = true;
	const int g = c.writes;
	CHECK(apDone(&p, q, ns()) == kAPDone && !apTarget(&p, &at) && apShow(&p, at, ns(), &busy) == 0 && !busy);
	apHome(&p, ns());
	CHECK(c.writes == g);

	// one odd answer from any register, at any moment: the card isn't given up, nothing odd is written, the frame comes on the screen
	const uint32_t regs[] = {0x34c0 + 0x1b4c + 0x80, 0x34c0 + 0x61b + 0xdc, 0x34c0 + 0x60a + 0xdc, 0x34c0 + 0x60b + 0xdc, 0x34c0 + 0x607 + 0xdc, 0x34c0 + 0x621 + 0xdc, 0x34c0 + 0x622 + 0xdc, 0x34c0 + 0x5f3 + 0xdc, 0x34c0 + 0x1b2a + 0x80};
	for (uint32_t o : regs) {
		lit(1); c.oddAt = o; c.odd = 1;
		CHECK(adTakeOver(&d) == kADOk && d.strideBytes == 7680 && d.fwAddr == VRAM + 0x100000 && !d.fwFlip);
		p.d = d; apInit(&p, VRAM); CHECK(apScreens(&p, OFF, ROOM, NEED, WIN));
		for (int i = 1; i < 8; i++) {
			if (i & 1) c.odd = 1;
			CHECK(apTarget(&p, &at)); if (i & 2) c.odd = 1;
			q = apShow(&p, at, ns(), &busy); CHECK(q == (uint64_t)i && !busy);
			dly(&c, 17000); if (i & 4) c.odd = 1;
			while (apDone(&p, q, ns()) == kAPWait) dly(&c, 1000);
			CHECK(!p.stuck && !p.d.dead && inUse() == VRAM + at && c.hubp(0x61b) == 0);
		}
	}

	// screens that can't be: over the firmware's, past the window, too small, crooked; without any, frames go to the firmware's
	const uint64_t no[][3] = {{0x100000, ROOM, WIN}, {0x8e8000, ROOM, WIN}, {OFF, ROOM, OFF + 3 * ROOM - 1}, {OFF, NEED - 0x1000, WIN}, {OFF + 1, ROOM, WIN}, {~0xfffull, ROOM, WIN}, {OFF, ~0xfffull, WIN}};
	for (auto &n : no) {
		lit(0); CHECK(adTakeOver(&d) == kADOk); p.d = d; apInit(&p, VRAM);
		CHECK(!apScreens(&p, n[0], n[1], NEED, n[2]) && p.n == 0 && apTarget(&p, &at) && at == p.home && apShow(&p, at, ns(), &busy) == 0 && !busy);
	}
}

int main()
{
	panel();
	ADState s;
	uint32_t rg, b, rg2;
	for (int p = 0; p < 4; p++) {
		lit(p);
		CHECK(adTakeOver(&d) == kADOk && d.pipe == p && c.writes == 0);
		CHECK(d.mode.srcW == 1920 && d.mode.srcH == 1080 && d.mode.hActive == 1920 && d.mode.vActive == 1080 && !d.mode.scaled);
		CHECK(d.mode.hBlank == 280 && d.mode.vBlank == 45 && d.mode.hSyncOff == 88 && d.mode.hSyncW == 44 && d.mode.vSyncOff == 4 && d.mode.vSyncW == 5);
		CHECK(d.strideBytes == 7680 && d.fwAddr == 0xf400100000ULL);
		CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 147000 && d.mode.pclkKHz < 150000 && c.writes == 0);
		for (c.late = 100; c.late < 400; c.late += 7) CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148000 && d.mode.pclkKHz < 149000);
		c.late = 0;
		for (c.seed = 1, c.stop = 2000; c.stop > 20; c.stop -= c.stop / 8) for (int i = 0; i < 40; i++) {
			CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > (c.stop > 90 ? 147600 : 146700) && d.mode.pclkKHz < (c.stop > 90 ? 149400 : 150300));
		}
		c.stop = 0;
		for (int i = 1; i < 300; i++) {                      // one to three odd answers in the middle of it
			c.oddAt = 0x34c0 + 0x1b4c + 0x80 * p; c.odd = 0; dly(&c, i * 77); c.odd = 1 + i % 3;
			CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148000 && d.mode.pclkKHz < 149000);
		}
		// the firmware's own number, whatever this processor's clock says; not when it can't be true, isn't in use, or is an odd answer
		uint32_t *dto = &c.r[0x140 + 4 * p];
		dto[0] = 0x10; dto[1] = 148500000; dto[2] = 598875000;
		for (c.skew = 70; c.skew <= 145; c.skew++) CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz == 148500 && d.measuredKHz * (uint64_t)c.skew > 14700000 && d.measuredKHz * (uint64_t)c.skew < 15000000);
		c.skew = 100; dto[1] = 74250000; CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148000 && d.mode.pclkKHz < 149000);
		dto[1] = 148000000; dto[0] = 0; CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148100);
		dto[0] = 0x10; dto[2] = 100000000; CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148100);
		dto[2] = 600000000;
		for (uint32_t i = 0; i < 3; i++) { c.oddAt = 0x140 + 4 * p + i; c.odd = 1; CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148100 && !c.odd); }
		dto[0] = dto[1] = dto[2] = 0; c.skew = 0;
		c.otg(0x1b4c) = 5000;                               // a number that stands for a while: zero at the start
		for (int i = 20; i < 2000; i += 90) { c.zero = i; CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 148000 && d.mode.pclkKHz < 149000); }
		c.zero = 0;
		c.late = 1;                                         // never on time: a rate all the same
		CHECK(adMeasure(&d, now) == kADOk && d.mode.pclkKHz > 100000 && d.mode.pclkKHz < 200000);
		c.late = 0;
		CHECK(adCrc(&d, &rg, &b) == kADOk && c.otg(0x1b68) == 0);
		CHECK(adFlip(&d, 0xf512345000ULL) == kADOk && !adFlipDone(&d));
		CHECK(adFlip(&d, 0xf412346000ULL) == kADBusy);
		CHECK(adFlipWait(&d, 50000) == kADOk && adState(&d, &s) == kADOk && s.inUse == 0xf512345000ULL && s.running && !s.blank && !s.underflow);
		CHECK(adCrc(&d, &rg2, &b) == kADOk && rg2 != rg);
		c.hubp(0x5f3) |= 0x20000000;
		CHECK(adState(&d, &s) == kADOk && s.underflow);
		adHome(&d);
		CHECK(adFlipWait(&d, 50000) == kADOk && adState(&d, &s) == kADOk && s.inUse == 0xf400100000ULL);
	}
	// the flip has landed, but the panel still reads the old screen until the new picture's first line: not done, the old one isn't free
	lit(0); adTakeOver(&d); c.earlyIn = 900;
	CHECK(adFlip(&d, 0xf412346000ULL) == kADOk); dly(&c, 16667 - (uint32_t)(c.us - c.frameAt));
	CHECK(!(c.hubp(0x61b) & 0x100) && c.hubp(0x621) == 0x12346000 && !adFlipDone(&d));
	dly(&c, 900); CHECK(adFlipDone(&d));
	// the two halves belong together, also when the last look was long ago
	CHECK(adState(&d, &s) == kADOk); (void)rd(&c, 0x34c0 + 0x625);
	CHECK(adFlip(&d, 0xf612347000ULL) == kADOk); dly(&c, 20000); CHECK(adState(&d, &s) == kADOk && s.inUse == 0xf612347000ULL);
	// the check sum looks at the whole picture, and leaves the firmware's windows as they were
	lit(0); adTakeOver(&d); c.otg(0x1b6a) = 5; c.otg(0x1b6d) = 6;
	CHECK(adCrc(&d, &rg, &b) == kADOk && rg == 0x00300000 && c.otg(0x1b6a) == 5 && !c.otg(0x1b6b) && !c.otg(0x1b6c) && c.otg(0x1b6d) == 6 && !c.otg(0x1b68));
	// a flip that never comes through: back to the firmware's address, then hands off
	lit(1); adTakeOver(&d); c.deaf = true;
	CHECK(adFlip(&d, 0xf412345000ULL) == kADOk && adFlipWait(&d, 100000) == kADStuck && c.hubp(0x60a) == 0x00100000 && c.hubp(0x60b) == 0xf4);
	int w = c.writes;
	CHECK(adFlip(&d, 0xf412345000ULL) == kADGone && c.writes == w);
	// "pending" went away but another picture is on the screen: not done
	lit(0); adTakeOver(&d); c.deaf = true; adFlip(&d, 0xf412345000ULL); c.hubp(0x61b) &= ~0x100u;
	CHECK(!adFlipDone(&d));
	// no frames, chip gone at each moment, addresses that can't be
	lit(0); adTakeOver(&d); c.frozen = true;
	CHECK(adMeasure(&d, now) == kADStuck && adCrc(&d, &rg, &b) == kADStuck && c.otg(0x1b68) == 0);
	lit(0); c.gone = true; CHECK(adTakeOver(&d) == kADGone && c.writes == 0);
	lit(0); adTakeOver(&d); c.gone = true;
	CHECK(adFlip(&d, 0xf412345000ULL) == kADGone && adState(&d, &s) == kADGone && !adFlipDone(&d) && c.writes == 0);
	adHome(&d); adUnderflowClear(&d); CHECK(c.writes == 0);
	lit(0); adTakeOver(&d);
	CHECK(adFlip(&d, 0) == kADBadArg && adFlip(&d, 0xf412345100ULL) == kADBadArg && adFlip(&d, 1ULL << 48) == kADBadArg && c.writes == 0);
	// what isn't a plain picture is left alone
	lit(0); c.otg(0x1b41) = 0; CHECK(adTakeOver(&d) == kADNoPicture && adFlip(&d, 0x1000) == kADNoPicture);
	lit(0); c.r[0x34c0 + 0x1b41 + 0x80] = 1; CHECK(adTakeOver(&d) == kADNotPlain);
	lit(0); c.r[0x34c0 + 0x5f3 + 0xdc] = 0; CHECK(adTakeOver(&d) == kADNotPlain);
	lit(0); c.hubp(0x5e5) = 10; CHECK(adTakeOver(&d) == kADNotPlain);
	lit(0); c.hubp(0x5e7) = 9; CHECK(adTakeOver(&d) == kADNotPlain);
	lit(0); c.hubp(0x5e9) = 64; CHECK(adTakeOver(&d) == kADNotPlain);
	lit(0); c.hubp(0x61a) = 2; CHECK(adTakeOver(&d) == kADNotPlain);
	lit(0); c.otg(0x1b2b) = 2112 << 16 | 192; CHECK(adTakeOver(&d) == kADNotPlain);
	// the field is "pixels - 1", but the ROG's firmware leaves 1920 there for rows of 1920 (seen 2026-12-27): rows are whole 64 pixels, so both are the same
	lit(0); c.hubp(0x607) = 1920; CHECK(adTakeOver(&d) == kADOk && d.strideBytes == 7680);
	lit(0); c.hubp(0x607) = 1983; CHECK(adTakeOver(&d) == kADOk && d.strideBytes == 7936);
	lit(0); c.hubp(0x607) = 100; CHECK(adTakeOver(&d) == kADNotPlain);
	CHECK(c.writes == 0);
	// random registers: it ends, and a refused output is never written
	uint32_t x = 12345; int ok = 0;
	for (int n = 0; n < 20000; n++) {
		lit(n & 3);
		for (int k = 0; k < 3; k++) { x = x * 1664525 + 1013904223; uint32_t o = x >> 8; uint32_t &v = (o & 1) ? c.hubp(0x5e5 + (o >> 1) % 0x40) : c.otg(0x1b2a + (o >> 1) % 0x30); x = x * 1664525 + 1013904223; v = (o & 0x10000) ? 0xffffffff : x; }
		if (adTakeOver(&d) == kADOk) { ok++; CHECK(d.strideBytes >= d.mode.srcW * 4 && d.mode.hActive >= 640); }
		CHECK(c.writes == 0);
	}
	printf("adisp: %s, %d of 20000 random ones taken\n", bad ? "FAILED" : "ok", ok);
	return bad != 0;
}
