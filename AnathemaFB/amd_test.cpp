// Host test of hw_amd.cpp itself: a DCN pipe and the card's memory in plain memory, and as much of IOKit as it touches.
#include <stdint.h>
#include <string.h>
#include <vector>
// the chip: what hw_amd.cpp reads and writes is this memory, so frames pass whenever time does
static const uint32_t REGS = 0x80000, WIN = 64u << 20, HOME = 0,             // where the ROG has it
	 OFF = 0x1000000, ROOM = 0x7f0000, W = 1920, H = 1080;
static const uint64_t VRAM = 0xf400000000ULL;
static uint32_t regs[REGS / 4];
static std::vector<uint8_t> mem;
static uint64_t ns, frameAt, oddUntil;
static bool frozen, deaf, gone;
static uint32_t oddWas, tick = 1;               // tick: us between two looks at the clock
static uint32_t &R(uint32_t o) { return regs[0x34c0 + o]; }
static void pass(uint64_t us)
{
	for (ns += us * 1000; ns - frameAt >= 16667000; frameAt += 16667000) {
		if (gone || frozen) continue;
		R(0x1b4c) = (R(0x1b4c) + 1) & 0xffffff;
		if (!deaf) { R(0x625) = R(0x60a); R(0x626) = R(0x60b); }
	}
	if (oddUntil && ns >= oddUntil) { oddUntil = 0; R(0x1b4c) = oddWas; }
	// no access is trapped here: "pending" is what isn't on the screen yet
	if (!gone) R(0x61b) = (R(0x61b) & ~0x100u) | (R(0x625) != R(0x60a) || R(0x626) != R(0x60b) ? 0x100 : 0);
}
#include "amd_kit.h"
class IOService;
#include "hw_amd.cpp"
#ifdef AMD_TEST_OLD          // against the source before these four existed: what AnathemaFB.cpp did then
static uint32_t amdLook(FBHW *) { return 200; }
static void amdFlipPush(FBHW *) {}
static void amdFlipServer(FBHW *h, bool gpu) { if (!gpu) amdFlipHome(h); }
#endif

static IOPCIDevice pci;
static FBHW h;
static uint32_t shot(uint32_t x, uint32_t y) { uint32_t v; memcpy(&v, mem.data() + (((uint64_t)R(0x626) << 32 | R(0x625)) - VRAM) + y * 7680 + x * 4, 4); return v & 0xffffff; }
static bool screenIs(uint32_t c) { for (uint32_t y = 0; y < H; y += 7) for (uint32_t x = 0; x < W; x += 13) if (shot(x, y) != ((c + x * 3 + y * 5) & 0xffffff)) return false; return true; }
static IOBufferMemoryDescriptor *surf;
static AnaScanoutFrame frame(uint32_t c)
{
	for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) ((uint32_t *)surf->p)[y * W + x] = 0xff000000 | ((c + x * 3 + y * 5) & 0xffffff);
	AnaScanoutFrame f = {};
	f.w = W; f.h = H; f.stride = W * 4; f.format = 'BGRA'; f.md = surf;
	return f;
}
static void up(bool give)
{
	memset(regs, 0, sizeof regs);
	mem.assign(WIN, 0);
	frozen = deaf = gone = false; oddUntil = 0;
	logged.clear();
	for (int i = 1; i < 4; i++) R(0x5f3 + 0xdc * i) = 1;
	R(0x5e5) = 8; R(0x5ea) = H << 16 | W; R(0x607) = W; R(0x60a) = R(0x625) = HOME; R(0x60b) = R(0x626) = 0xf4;   // SURFACE_INUSE (0x621, 0x622) reads 0 on the real panel
	R(0x1b41) = 1; R(0x1b2a) = 2199; R(0x1b2f) = 1124; R(0x1b2b) = 192 << 16 | 2112; R(0x1b36) = 41 << 16 | 1121; R(0x1b2c) = 44 << 16; R(0x1b37) = 5 << 16;
	R(0x493) = 0xf400; R(0x494) = 0xf41f;
	h = {}; h.pci = &pci; h.kind = kFBAmd;
	RadeonScreens s = {OFF, ROOM, 3, kRadeonScreensVersion};
	if (!pci.screens) pci.screens = new OSData;
	pci.screens->b.assign((uint8_t *)&s, (uint8_t *)(&s + 1));
	if (!give) { pci.screens->release(); pci.screens = nullptr; }
}
static void down();
static void live(int ms) { for (int next = 0; ms > 0; ms--) { if (--next <= 0) next = (int)amdLook(&h); IOSleep(1); } }      // with AnathemaFB's timer
static void drawIn(uint8_t *to, uint32_t c) { for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) ((uint32_t *)to)[y * W + x] = 0xff000000 | ((c + x * 3 + y * 5) & 0xffffff); }
static void shown(uint32_t i) { AnaScanoutFrame f = frame(i); CHECK(amdFlipShow(&h, &f) == 0); while (!amdFlipDone(&h, f.seq)) IOSleep(1); }
// what a person in front of the panel would take for a crash
static void person()
{
	AnaScanoutFrame f;
	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // flips dead for good, then WindowServer goes back to software
	shown(1); deaf = true;
	f = frame(2); CHECK(amdFlipShow(&h, &f) == 0); while (!amdFlipDone(&h, f.seq)) live(1);
	live(100); CHECK(screenIs(2));
	amdFlipServer(&h, false);
	for (uint32_t i = 10; i < 16; i++) { drawIn(mem.data() + HOME, i * 999); live(60); CHECK(screenIs(i * 999)); }
	deaf = false; live(1100); CHECK(R(0x625) == HOME && screenIs(15 * 999));
	amdFlipServer(&h, true); live(20); shown(20); CHECK(screenIs(20) && R(0x625) != HOME);       // and flips again
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // only the way home is dead
	shown(1); deaf = true; amdFlipServer(&h, false); drawIn(mem.data() + HOME, 77); live(250); CHECK(screenIs(77));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // the last frame before a still picture, right after the pipe came back
	shown(1); amdFlipHome(&h); f = frame(2); CHECK(amdFlipShow(&h, &f) == 0); live(60); CHECK(screenIs(2));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // the way home comes late, with the last frame drawn elsewhere
	shown(1); deaf = true; shown(2); live(30); deaf = false; live(400); CHECK(R(0x625) == HOME && screenIs(2));
	f = frame(3); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == 3); live(20); CHECK(screenIs(3));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // a frame we don't take, copied by the accelerator
	shown(1); f = frame(5); f.compression = 1; CHECK(amdFlipShow(&h, &f) == kIOReturnUnsupported);
	drawIn(amdFlipMemory(&h)->p, 5); amdFlipPush(&h); live(20); CHECK(screenIs(5));
	amdSleep(&h); drawIn(amdFlipMemory(&h)->p, 6); amdFlipPush(&h); CHECK(R(0x60a) == HOME);
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // one odd answer: all ones for half a millisecond
	shown(1); oddWas = R(0x1b4c); R(0x1b4c) = 0xffffffff; oddUntil = ns + 500000;
	f = frame(2); CHECK(amdFlipShow(&h, &f) == 0); live(40); shown(3); CHECK(screenIs(3));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // a frame that was still under way when software took over
	shown(1); amdFlipServer(&h, false); live(30); f = frame(2); CHECK(amdFlipShow(&h, &f) == 0); live(30);
	drawIn(mem.data() + HOME, 88); live(300); CHECK(screenIs(88));
	amdFlipServer(&h, true); shown(3); CHECK(screenIs(3));
	down();
}
static void stuckAgain()
{
	AnaScanoutFrame f;
	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // given up too often: no more flips, until a sleep starts the chip afresh
	for (int i = 0; i < 8; i++) { deaf = false; live(20); f = frame(i); CHECK(amdFlipShow(&h, &f) == 0); deaf = true; R(0x625) = HOME; pass(1); live(300); deaf = false; live(1100); }
	f = frame(9); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == 0 && screenIs(9));
	amdSleep(&h); pass(17000); CHECK(amdWake(&h)); f = frame(10); CHECK(amdFlipShow(&h, &f) == 0 && f.seq && R(0x60a) != HOME); live(20); CHECK(screenIs(10));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // the chip says "still flipping" with nothing under way: the frame is drawn into the picture shown
	shown(1); deaf = true; R(0x60a) += 0x1000; pass(1); f = frame(2); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == 0); live(10); CHECK(screenIs(2));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // the copy takes many turns, and half way through it is another one
	shown(1); deaf = true; amdFlipServer(&h, false); drawIn(mem.data() + HOME, 50); live(130); CHECK(screenIs(50)); drawIn(mem.data() + HOME, 52);
	tick = 500; amdLook(&h); amdLook(&h); tick = 1; CHECK(!screenIs(50) && !screenIs(52));
	amdFlipServer(&h, true); f = frame(51); CHECK(amdFlipShow(&h, &f) == 0 && screenIs(51));
	deaf = false; pass(17000); CHECK(R(0x625) == HOME); live(300); CHECK(screenIs(51));
	CHECK(amdLook(&h) == 200);                                  // copied once, and nothing more to do
	drawIn(amdFlipMemory(&h)->p, 3);
	down();
	up(true); CHECK(amdProbe(&h) && amdStart(&h));
	{ IOMemoryDescriptor *m = amdFlipMemory(&h); bool clean = true; for (uint64_t i = 0; i < m->n; i++) clean &= !m->p[i]; CHECK(clean); }     // the kernel's old memory isn't handed on
	down();
}
// AnathemaRadeon with its copy engine, as strict as xkpi_present.c: one of the three screens, a whole frame, the panel's rows
struct Engine : IOService {
	int asked = 0, copied = 0; IOReturn answer = 0; bool right = true, late = false;
	OSObject *metaCast(const char *n) override { return strcmp(n, "AnathemaRadeon") ? nullptr : this; }
	IOReturn callPlatformFunction(const OSSymbol *n, bool wait, void *p1, void *p2, void *p3, void *p4) override
	{
		const uint64_t to = (uint64_t)p3 >> 32, off = (uint64_t)p2;
		asked++;
		right &= n->s == "AnathemaRadeonPresent" && wait && p1 == surf && (uint32_t)(uint64_t)p3 == W * 4 && (uint64_t)p4 == ((uint64_t)H << 32 | W) &&
		         (to == OFF || to == OFF + ROOM || to == OFF + 2 * ROOM) && surf->wired == 1 && (late || to != (((uint64_t)R(0x626) << 32 | R(0x625)) - VRAM));
		if (answer || !right) return answer;
		copied++;
		memcpy(mem.data() + to, surf->p + off, (size_t)W * 4 * H);
		memcpy(mem.data() + to + W * 4 + 4, "byE", 4);              // whose copy it is
		return 0;
	}
};
static void engine()
{
	AnaScanoutFrame f;
	Engine e;
	up(true); pci.radeon = &e; CHECK(amdProbe(&h) && amdStart(&h));
	for (int i = 1; i <= 8; i++) { shown(i); CHECK(screenIs(i) && shot(1, 1) == 0x457962 && e.asked == i && e.copied == i); }
	CHECK(e.right && e.refs == 2);
	f = frame(9); f.format = 'l10r'; CHECK(amdFlipShow(&h, &f) == 0 && e.asked == 8); live(20);     // 10 bits a channel: the processor's
	f = frame(10); f.h = H - 1; CHECK(amdFlipShow(&h, &f) == 0 && e.asked == 8); live(20);        // so is a frame that doesn't cover the screen
	f = frame(10); f.w = W - 1; CHECK(amdFlipShow(&h, &f) == 0 && e.asked == 8); live(20); CHECK(shot(W - 1, 9) == 0);
	f = frame(10); f.h = H - 1; CHECK(amdFlipShow(&h, &f) == 0 && e.asked == 8); live(20);
	CHECK(shot(0, H - 1) == 0 && shot(5, 0) == ((10 + 15) & 0xffffff));
	e.answer = 7; shown(11); CHECK(screenIs(11) && e.asked == 9 && e.copied == 8);              // it refuses: the picture comes all the same
	shown(12); CHECK(screenIs(12) && e.asked == 9);                                             // and it isn't asked for every frame
	e.answer = 0; live(1100); shown(13); CHECK(screenIs(13) && e.asked == 10 && e.copied == 9);
	live(1100); CHECK(strstr(pci.flips.c_str(), "frames 15, by the copy engine 9, "));
	e.late = deaf = true; shown(14); live(300); f = frame(15); CHECK(amdFlipShow(&h, &f) == 0); live(300); CHECK(screenIs(15));   // no flip comes any more: into the picture shown
	CHECK(e.right && e.refs == 2); down(); CHECK(e.refs == 1);

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // no flip ever comes: frames go into the firmware's screen, which isn't the engine's
	e.late = deaf = true; for (int i = 0; i < 8; i++) { f = frame(1); CHECK(amdFlipShow(&h, &f) == 0); live(300); } e.asked = 0;
	f = frame(2); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == 0 && e.asked == 0); live(10); CHECK(screenIs(2));
	pci.radeon = nullptr; down(); CHECK(e.refs == 1);
}
static void down() { amdStop(&h); amdFree(&h); OSSafeReleaseNULL(h.mmioMap); CHECK(maps == 0 && surf->wired == 0); }

int main()
{
	surf = IOBufferMemoryDescriptor::withOptions(0, W * 4 * H, 4096);
	AnaScanoutFrame f;
	person();
#ifndef AMD_TEST_OLD
	stuckAgain();
	engine();
	for (int have = 0; have < 4; have++) for (int l = 0; l < 2; l++) {
		const RadeonOffer o = radeonDeskOffer(have, l);
		CHECK(o.screens == ((have & 1) && !l) && o.gpu == (have == 3 && !l));
	}
	// Barcelo shares the Cezanne display registers. It still needs its own panel test before taking the desktop.
	const struct { uint16_t vendor, device; bool panel; } cases[] = {
		{0x1002, 0x1638, true}, {0x1002, 0x15e7, false}, {0x1002, 0x1637, false}, {0x1002, 0x1114, false}, {0x8086, 0x1638, false},
	};
	for (auto c : cases) {
		CHECK(radeonPanelChip(c.vendor, c.device) == c.panel);
		CHECK(radeonDeskDefault(c.vendor, c.device) == c.panel);
		for (uint32_t apps = 0; apps <= 3; ++apps)
			CHECK(radeonDeskAsked(c.vendor, c.device, apps) == (c.panel && (apps == 1 || apps == 2)));
	}
#endif

	up(true);                                                   // the desktop, 60 frames, each read back from what the chip shows
	CHECK(amdProbe(&h) && amdStart(&h) && h.surfOffset == HOME && h.stride == 7680 && h.modeCount == 1 && amdFlipMemory(&h));
	for (uint32_t i = 1; i <= 60; i++) {
		f = frame(i * 7919);
		CHECK(amdFlipShow(&h, &f) == 0 && f.seq == i);
		while (!amdFlipDone(&h, f.seq)) IOSleep(1);
		CHECK(screenIs(i * 7919));
	}
	for (uint32_t i = 61; i <= 70; i++) { f = frame(i); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == i); }       // nobody asks between them
	pass(20000); CHECK(screenIs(70));
	amdFlipHome(&h); pass(20000); CHECK(R(0x625) == HOME);
	down(); pass(20000); CHECK(R(0x625) == HOME);

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // a flip that never comes: the frame is on the screen all the same
	f = frame(1); CHECK(amdFlipShow(&h, &f) == 0); while (!amdFlipDone(&h, f.seq)) IOSleep(1);
	deaf = true;
	f = frame(2); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == 2);
	int ms = 0; while (!amdFlipDone(&h, f.seq) && ms < 1000) { IOSleep(1); ms++; }
	live(200); CHECK(ms >= 90 && ms <= 110 && screenIs(2) && logged.find("never came") != std::string::npos);
	for (uint32_t i = 3; i < 8; i++) { f = frame(i); CHECK(amdFlipShow(&h, &f) == 0 && f.seq == 0 && screenIs(i)); }
	deaf = false; pass(20000);
	CHECK(R(0x625) == HOME);
	f = frame(9); CHECK(amdFlipShow(&h, &f) == 0); live(20); CHECK(screenIs(9));
	down();

	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // the card gone with a flip on its way
	f = frame(1); CHECK(amdFlipShow(&h, &f) == 0);
	gone = true; memset(regs, 0xff, sizeof regs);
	const uint64_t t0 = ns;
	CHECK(amdFlipDone(&h, f.seq));
	for (int i = 0; i < 5; i++) { f = frame(i); CHECK(amdFlipShow(&h, &f) == 0 && amdFlipDone(&h, f.seq)); }
	amdFlipHome(&h); amdSleep(&h); CHECK(!amdWake(&h) && ns - t0 < 5000000);
	for (uint32_t r : regs) if (r != 0xffffffff) { CHECK(!"written to a card that is gone"); break; }
	down();

	up(false); CHECK(amdProbe(&h) && amdStart(&h));             // no screens given: the picture stays where it is, the family is told no
	f = frame(1); CHECK(amdFlipShow(&h, &f) == kIOReturnUnsupported && !amdFlipMemory(&h) && R(0x60a) == HOME);
	amdSleep(&h); CHECK(amdWake(&h));                           // sleep: the same picture lit again, or another
	amdSleep(&h); R(0x5f3) = 1; CHECK(!amdWake(&h)); R(0x5f3) = 0;
	R(0x60a) = R(0x625) = HOME + 0x10000; CHECK(!amdWake(&h));
	down();
	up(true); CHECK(amdProbe(&h) && amdStart(&h)); f = frame(1); CHECK(amdFlipShow(&h, &f) == 0); while (!amdFlipDone(&h, f.seq)) IOSleep(1);
	amdSleep(&h); CHECK(R(0x60a) == HOME);
	down();
	up(true); CHECK(amdProbe(&h) && amdStart(&h));              // after a wake that brought nothing: no flips into the dark
	amdSleep(&h); R(0x5f3) = 1; CHECK(!amdWake(&h)); f = frame(1); CHECK(amdFlipShow(&h, &f) == kIOReturnUnsupported && R(0x60a) == HOME);
	down();

	for (int k = 0; k < 3; k++) {                               // another build's idea of the screens, or room that isn't there
		up(true); RadeonScreens w = {OFF, ROOM, 3, kRadeonScreensVersion};
		if (k == 0) w.n = 2; else if (k == 1) w.version++; else w.off = WIN - ROOM;
		memcpy(pci.screens->b.data(), &w, sizeof w);
		CHECK(amdProbe(&h) && amdStart(&h)); f = frame(1); CHECK(amdFlipShow(&h, &f) == kIOReturnUnsupported && !amdFlipMemory(&h) && R(0x60a) == HOME); down();
	}
	// the laptop's own panel as its firmware leaves it (raw registers, 2026-12-27): 1920x1200 at 120 Hz
	up(true); R(0x5f3) = 0x000f0002; R(0x5e7) = 0x80; R(0x5ea) = 0x04b00780; R(0x607) = 0x780; R(0x61b) = 0x04100000; R(0x1b41) = 0x80011301; R(0x1b2a) = 0x81f; R(0x1b2b) = 0x007007f0;
	R(0x1b2c) = 0x00200000; R(0x1b2f) = 0x4f6; R(0x1b36) = 0x004404f4; R(0x1b37) = 0x00060000;
	for (int i = 1; i < 4; i++) { R(0x5f3 + 0xdc * i) = 0x000f000b | i << 4; R(0x1b41 + 0x80 * i) = 0x80000300; }
	{ RadeonScreens w = {OFF, 0x8d0000, 3, kRadeonScreensVersion}; memcpy(pci.screens->b.data(), &w, sizeof w); }
	CHECK(amdProbe(&h) && amdStart(&h) && amdFlipMemory(&h) && h.stride == 7680 && h.native.srcW == 1920 && h.native.srcH == 1200 && h.native.hActive == 1920 && h.native.vActive == 1200 && !h.native.scaled &&
	      h.native.hBlank == 160 && h.native.vBlank == 71 && h.native.hSyncOff == 48 && h.native.vSyncOff == 3 && h.native.hSyncW == 32 && h.native.vSyncW == 6); down();
	up(true); R(0x493) = 0xf401; CHECK(!amdProbe(&h) && R(0x60a) == HOME); down();          // the picture is not in the card's memory
	up(true); R(0x60b) = R(0x626) = 0xf3; CHECK(!amdProbe(&h)); down();
	up(true); R(0x60b) = R(0x626) = 0xf5; CHECK(!amdProbe(&h)); down();
	up(true); R(0x5f3) = 1; CHECK(!amdProbe(&h)); down();                                   // dark panel
	up(true); memset(regs, 0xff, sizeof regs); gone = true; CHECK(!amdProbe(&h)); down();
	printf(bad ? "amd: FAILED\n" : "amd: ok\n");
	return bad != 0;
}
