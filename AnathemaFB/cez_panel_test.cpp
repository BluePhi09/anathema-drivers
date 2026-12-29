// Host test of hw_amd.cpp, apanel.h and adisp.cpp on the pretend Cezanne (AnathemaRadeon/tests/cez): that one says what the chip would not forgive, and what
// somebody in front of the panel sees. Built by cez_panel.sh; the rules the model follows are its own, not this driver's.
extern "C" {
#include "cez.h"
}
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
static const uint32_t REGS = 0x80000, WIN = 256u << 20, HOME = 0, OFF = 0x1000000;
static uint32_t W, H, ROW, ROOM;                         // the panel's (PANEL=): its rows may be longer than the picture is wide
static const uint64_t VRAM = 0xf400000000ULL;
static uint32_t regs[1];
static struct { uint8_t *p; uint8_t *data() { return p; } } mem;
static uint64_t ns = 1000000000;
static uint32_t tick = 1, writes, lampWrites, stallAt, stallMS;        // the stallAt. register write from now takes stallMS: a virtual machine's host is busy
static struct cez *chip;
static void pass(uint64_t us) { ns += us * 1000; }
struct Reg {
	uint32_t o;
	operator uint32_t() const { return cez_mmio_read(chip, o * 4); }
	void operator=(uint32_t v) const { writes++; lampWrites += o == 0x2883 + 0x34c0; if (stallAt && !--stallAt) pass(stallMS * 1000); cez_mmio_write(chip, o * 4, v); }
};
#define AMD_REG(h, r) (Reg{r})
#include "amd_kit.h"
class IOService;
#include "hw_amd.cpp"

static const char *scene = "";
static int noDma(void *, uint64_t, void *, unsigned, int) { return -1; }
static void nothing(void *) {}
static void error(void *, const char *t) { printf("%s: CHIP ERROR %.300s\n", scene, t); bad++; }
static uint64_t now(void *) { return ns; }
static IOPCIDevice pci;
static FBHW h;
static IOBufferMemoryDescriptor *surf;
static struct cez_panel panel() { struct cez_panel p; ::cez_panel(chip, &p); return p; }
#define OK(x) do { if (!(x)) { printf("%s: line %d: %s\n", scene, __LINE__, #x); bad++; } } while (0)

static uint32_t dot(uint32_t c, uint32_t x, uint32_t y) { return 0xff000000 | ((c * 77777 + x * 3 + y * 5) & 0xffffff); }
static void draw(uint8_t *to, uint32_t c, uint32_t row) { for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) ((uint32_t *)(to + (uint64_t)y * row))[x] = dot(c, x, y); }
static bool seen(uint32_t c)          // the picture on the panel, by its rows as the panel reads them
{
	const struct cez_panel p = panel();
	if (!p.lit || p.width != W || p.height != H) return false;
	for (uint32_t y = 0; y < H; y += 7) for (uint32_t x = 0; x < W; x += 13) {
		uint32_t v; memcpy(&v, mem.data() + p.offset + (uint64_t)y * p.stride + x * 4, 4);
		if ((v ^ dot(c, x, y)) & 0xffffff) return false;
	}
	return true;
}
static bool black() { const struct cez_panel p = panel(); for (uint64_t i = 0; i < (uint64_t)H * p.stride; i += 4096 - 4) if (mem.data()[p.offset + i]) return false; return true; }
static AnaScanoutFrame frame(uint32_t c)
{
	draw(surf->p, c, W * 4);
	AnaScanoutFrame f = {};
	f.w = W; f.h = H; f.stride = W * 4; f.format = 'BGRA'; f.md = surf;
	return f;
}
static void light(const char *sw)
{
	static const struct cez_ops ops = {noDma, nothing, error, nothing, now};
	mem.p = (uint8_t *)calloc(1, CEZ_VRAM);
	chip = cez_new(&ops, nullptr, mem.p, 0x3f0000000ULL);
	cez_firmware_picture(chip);
	static const char *const which = getenv("PANEL");             // PANEL=panel=1: all of it on another panel
	if (which) OK(cez_panel_set(chip, which) == 0);
	const struct cez_panel p = panel();
	W = p.width; H = p.height; ROW = p.stride; ROOM = (ROW * H + 0xffff) & ~0xffffu;
	cez_panel_surfaces(chip, OFF, ROOM, 3);
	if (!surf) surf = IOBufferMemoryDescriptor::withOptions(0, (uint64_t)W * H * 4, 4096);
	if (*sw) OK(cez_panel_set(chip, sw) == 0);
	h = {}; h.pci = &pci; h.kind = kFBAmd;
	RadeonScreens s = {OFF, ROOM, 3, kRadeonScreensVersion};
	if (!pci.screens) pci.screens = new OSData;
	pci.screens->b.assign((uint8_t *)&s, (uint8_t *)(&s + 1));
	writes = 0; tick = 1;
}
static bool up(const char *name, const char *sw = "")
{
	scene = name; light(sw);
	const bool ok = amdProbe(&h);
	OK(writes == 0);                                     // looking changes nothing on the chip
	// the rate is the clock the firmware set, to the kHz (DP_DTO0_PHASE)
	if (ok && !*sw) OK(h.native.pclkKHz == rd(&h, 0x141) / 1000 && A(&h)->p.d.measuredKHz * 100ull / h.native.pclkKHz - 98 < 4);
	return ok && amdStart(&h) && amdFlipMemory(&h);
}
static void down()
{
	amdStop(&h); pass(100000); amdFree(&h); OSSafeReleaseNULL(h.mmioMap);
	cez_panel_end(chip);
	OK(!cez_stats(chip)->errors && !maps);
	free(chip); free(mem.p);
}
static void live(int ms) { for (int next = 0; ms > 0; ms--) { if (--next <= 0) next = (int)amdLook(&h); IOSleep(1); } }
static bool show(uint32_t c, bool wait = true)
{
	const uint64_t t0 = ns;
	AnaScanoutFrame f = frame(c);
	if (amdFlipShow(&h, &f)) return false;
	while (wait && !amdFlipDone(&h, f.seq)) IOSleep(1);
	OK(ns - t0 < 1000000000);                            // WindowServer is never held for a second
	return true;
}
static void sw(const char *t) { OK(cez_panel_set(chip, t) == 0); }
static void software(uint32_t c) { draw(mem.p + HOME, c, ROW); }

// the state registers answer with nonsense, for a while or for good: nothing wrong is written to the chip, nobody waits long, and the picture is right
// once the answers are
static int oddCases;
static void odd(const char *only)
{
	static char t[80];
	const int regs[] = {0, 1, 2, 4, 8, 16, 32, 1 | 4, 2 | 4, 8 | 2}, times[] = {1, 2, 3, 6, 9, 25, 400, -1};
	for (int kind = 1; kind <= 5; kind++) if (!only || atoi(only) == kind) for (int reg : regs) for (int n : times) for (int when = 0; when < 5; when++) {
		if (kind >= 4 && reg && reg != 1) continue;
		snprintf(t, sizeof t, "odd=%d oddreg=%d oddn=%d", kind, reg, n);
		static char name[100]; snprintf(name, sizeof name, "%s %s", t, when == 0 ? "at the start" : when == 1 ? "running" : when == 2 ? "in a flip" : when == 3 ? "display off and on" : "stuck");
		oddCases++;
		if (when == 0) {
			if (!up(name, t)) {                     // refused: the firmware's picture stays with IONDRV
				OK(writes == 0); amdFree(&h); OSSafeReleaseNULL(h.mmioMap); cez_panel_end(chip);
				OK(!cez_stats(chip)->errors && !maps && n != 1); free(chip); free(mem.p); continue;
			}
		} else { OK(up(name)); OK(show(1) && seen(1)); }
		if (when == 2) OK(show(2, false));
		if (when == 4) { sw("noflip=-1"); OK(show(2)); }
		if (when) sw(t);
		for (int i = 3; i < 8; i++) { OK(show(i)); live(i * 7); }
		if (when == 3) { amdPower(&h, false); live(50); amdPower(&h, true); live(50); }
		amdFlipServer(&h, false); software(20); live(40); amdFlipServer(&h, true); OK(show(9)); live(30);
		sw("odd=0"); sw("noflip=0");
		live(2500); OK(show(10)); live(700); OK(seen(10) && panel().lamp);
		for (int i = 11; i < 14; i++) { OK(show(i)); live(20); }
		live(300); OK(seen(13));
		down();
	}
	printf("odd answers: %d cases\n", oddCases);
}

// the display goes off or on while the chip answers with nonsense or not at all: once the answers are right the lamp is as macOS wants it, within 2 s,
// and the rest of its register as the firmware had it
static void lampLater()
{
	static const char *const sick[] = {"odd=1", "odd=2", "odd=3", "odd=4", "odd=5", "gone=1"};
	for (const char *how : sick) for (int when = 0; when < 3; when++) for (int ms : {3, 400, 3000}) {
		static char name[100]; snprintf(name, sizeof name, "lamp, %s for %d ms when it goes %s", how, ms, when == 0 ? "off" : when == 1 ? "on" : "off and on");
		OK(up(name)); const uint32_t l0 = panel().lamp, r0 = rd(&h, 0x2883 + 0x34c0); OK(show(1)); live(300);
		if (when == 1) { amdPower(&h, false); live(300); OK(!panel().lamp); }
		sw(how); live(ms);
		if (when != 1) amdPower(&h, false);
		live(ms); const bool s2 = show(2); if (getenv("SAY")) printf("%s: show(2) %d\n", name, s2);
		if (when) amdPower(&h, true);
		live(ms); sw(*how == 'g' ? "gone=0" : "odd=0"); live(2000);
		if (when) { OK(panel().lamp == l0); OK(show(3)); live(700); OK(seen(3) && rd(&h, 0x2883 + 0x34c0) == r0); }
		else { OK(!panel().lamp && black()); amdPower(&h, true); live(500); OK(panel().lamp == l0); OK(rd(&h, 0x2883 + 0x34c0) == r0); OK(seen(2)); OK(!seen(1)); OK(!black()); }
		down();
	}
}

// WindowServer goes on drawing while the flips' register answers with nonsense, from the start on or later: the frames go into the picture shown, and
// once the answers are right the flips come back within 5 s. A chip that really takes no flip any more is asked now and then only
static uint64_t flips() { return A(&h)->p.shown; }
static int until(int ms, bool (*done)())     // 60 frames a second
{
	static uint32_t c;
	for (int t = 0; t < ms; t += 16) {
		if (done && done()) return t;
		AnaScanoutFrame f = {}; f.w = W; f.h = H; f.stride = W * 4; f.format = 'BGRA'; f.md = surf;
		if (c++ % 32 == 0) f = frame(1 + c % 60);               // painting them all takes too long
		OK(!amdFlipShow(&h, &f));
		live(16);
	}
	return ms;
}
static uint64_t had;
static bool flipping() { return !A(&h)->p.stuck && flips() > had + 20; }
static void comesBack(int part)              // 1 to 7: one kind of nonsense, 8: no flip any more, 0: all
{
	static const char *const how[] = {"odd=3 oddreg=2", "odd=2 oddreg=2", "odd=1 oddreg=2", "odd=3 oddreg=6", "odd=2 oddreg=6", "odd=3 oddreg=4", "odd=3"};
	int worst = 0;
	int k = 0;
	for (const char *sick : how) if (++k == part || !part) for (int s : {1, 7, 40}) for (int start = 0; start < 2; start++) {
		static char name[100]; snprintf(name, sizeof name, "flips again after %s for %d s %s", sick, s, start ? "from the start" : "later");
		if (!up(name, start ? sick : "")) { amdFree(&h); OSSafeReleaseNULL(h.mmioMap); cez_panel_end(chip); OK(writes == 0); free(chip); free(mem.p); continue; }
		if (!start) { until(500, nullptr); OK(flips() > 20); sw(sick); }
		until(s * 1000, nullptr);
		sw("odd=0"); had = ~0ull >> 1;
		until(100, nullptr); had = flips();
		const int ms = until(8000, flipping);
		if (ms > worst) worst = ms;
		OK(ms < 5000);
		down();
	}
	if (part != 8) printf("flips again after at most %d ms\n", worst);
	if (part && part != 8) return;
	OK(up("a chip that takes no flip any more")); sw("noflip=-1"); until(20000, nullptr);
	OK(A(&h)->p.gaveUps == 1);                           // it isn't even at home yet
	sw("noflip=0"); had = flips(); OK(until(8000, flipping) < 5000);
	down();
	OK(up("a chip that takes only the way home"));
	until(180000, [] { if (!A(&h)->p.stuck) sw("noflip=1"); return false; });
	OK(A(&h)->p.gaveUps >= 8 && A(&h)->p.gaveUps <= 13); printf("every flip lost for 180 s: tried %d times\n", A(&h)->p.gaveUps);
	sw("noflip=0"); had = flips(); OK(until(70000, flipping) < 65000);
	down();
}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	if (getenv("LAMP")) { lampLater(); printf("cez panel: %s\n", bad ? "FAILED" : "ok"); return bad != 0; }
	if (getenv("BACK")) { comesBack(atoi(getenv("BACK"))); printf("cez panel: %s\n", bad ? "FAILED" : "ok"); return bad != 0; }
	if (getenv("ODD")) { odd(getenv("ODD")); printf("cez panel: %s\n", bad ? "FAILED" : "ok"); return bad != 0; }
	OK(up("frames")); OK(h.stride == ROW && h.surfOffset == HOME && panel().offset == HOME);
	for (int i = 1; i <= 60; i++) { OK(show(i)); OK(seen(i)); live(i % 23); }
	amdFlipServer(&h, false); software(99); live(100); OK(seen(99) && panel().offset == HOME);
	amdFlipServer(&h, true); OK(show(61) && seen(61));
	down();

	// the next frame while the last one is only asked for, at every point of a frame
	OK(up("two at once"));
	for (int i = 1; i <= 90; i++) { pass(i * 371 % 16667); OK(show(i, false) && show(i + 1000, false)); live(40); OK(seen(i + 1000)); }
	down();

	// back to software, or to sleep, while a flip is only asked for
	for (int i = 0; i < 40; i++) {
		OK(up("home while a flip is under way")); OK(show(1)); pass(i * 431); OK(show(2, false)); pass(i * 97 % 900);
		if (i & 1) { amdFlipServer(&h, false); software(5); live(700); OK(seen(5) && panel().offset == HOME); }
		down(); 
	}

	// a flip that lands late, never, or not any more
	const char *late[] = {"noflip=1", "noflip=2", "noflip=3", "noflip=8", "noflip=-1"};
	for (const char *n : late) {
		OK(up(n)); OK(show(1) && seen(1)); sw(n);
		for (int i = 2; i < 12; i++) { OK(show(i)); live(300); OK(seen(i)); }                          // each picture is seen, whichever screen it takes
		amdFlipServer(&h, false); software(50); live(400); OK(seen(50)); software(51); live(400); OK(seen(51));       // software's too
		sw("noflip=0"); live(1500); software(52); live(400); OK(seen(52));
		amdFlipServer(&h, true); live(1200); for (int i = 20; i < 24; i++) { OK(show(i)); live(300); OK(seen(i)); }
		down();
	}

	// a host that is busy for a while in the middle of a flip is no dead flip: no give-up, as often as it happens
	OK(up("busy host"));
	for (int i = 1; i <= 60; i++) { stallAt = 1 + i % 2; stallMS = 90 + i * 7; AnaScanoutFrame f = frame(i); OK(!amdFlipShow(&h, &f)); while (!amdFlipDone(&h, f.seq)) IOSleep(1); OK(seen(i)); live(i % 9); }
	OK(!A(&h)->p.gaveUps && !A(&h)->p.stuck);
	down();

	// flips that are lost now and then are forgiven after good ones; five in a row end the flips for a minute, not for good
	OK(up("now and then"));
	for (int k = 0; k < 12; k++) { sw("noflip=1"); OK(show(5000 + k)); live(1200); OK(seen(5000 + k)); for (int i = 0; i < 610; i++) { AnaScanoutFrame f = {}; f.w = W; f.h = H; f.stride = W * 4; f.format = 'BGRA'; f.md = surf; OK(!amdFlipShow(&h, &f)); while (!amdFlipDone(&h, f.seq)) IOSleep(1); } }
	OK(A(&h)->p.gaveUps == 12 && !A(&h)->p.stuck); down();
	OK(up("a bad minute"));
	for (int k = 0; k < 5; k++) { sw("noflip=1"); OK(show(k)); live(1200); OK(show(k + 100)); }
	OK(A(&h)->p.stuck); OK(show(200)); live(300); OK(seen(200) && A(&h)->p.stuck);
	live(61500); OK(show(201) && show(202)); OK(seen(202) && !A(&h)->p.stuck); down();

	// display sleep: dark, no flips, and the newest picture when it comes back, whoever drew it
	for (int k = 0; k < 6; k++) {
		OK(up("screen off")); const uint32_t l0 = panel().lamp;
		for (int i = 1; i < 4 + k; i++) OK(show(i));
		if (k & 1) OK(show(50, false));                                        // one on its way
		OK(amdPower(&h, false)); OK(!amdPower(&h, false)); OK(black() && !panel().lamp);
		live(300);
		for (int i = 60; i < 60 + k; i++) { OK(show(i)); live(k * 9); }        // drawn while it is off
		uint32_t want = k ? 59 + k : 3;
		if (k == 3) { amdFlipServer(&h, false); software(want = 77); live(100); }
		if (k == 4) { amdFlipServer(&h, false); software(76); amdFlipServer(&h, true); live(600); OK(show(want = 78)); }
		OK(black() && !panel().lamp);
		if (k == 5) sw("noflip=-1");
		OK(amdPower(&h, true)); OK(panel().lamp == l0); live(300); OK(seen(want));
		if (k == 3) amdFlipServer(&h, true);
		if (k == 5) { sw("noflip=0"); live(1500); }
		for (int i = 90; i < 99; i++) { OK(show(i)); OK(seen(i)); }
		if (k & 1) amdPower(&h, false);                                        // unloaded while it is off: the panel is left lit
		amdStop(&h); OK(panel().lamp == l0); down();
	}
	// the PC's sleep with the chip's power on: dark all the time, not a register touched, then the same picture; or dark until the display is asked for
	for (int k = 0; k < 8; k++) {
		static char name[32]; snprintf(name, sizeof name, "power stays %d", k);
		OK(up(name)); const uint32_t l0 = panel().lamp;
		for (int i = 1; i < 4; i++) OK(show(i));
		for (int n = 0; n < 3; n++) {
			if (k & 1) OK(amdPower(&h, false));                            // the display slept before
			if (k == 2) OK(show(40, false));
			OK(amdRest(&h)); OK(black() && !panel().lamp);
			const uint32_t w = writes; live(3000); OK(writes == w); OK(black() && !panel().lamp);
			if (k >= 6) { sw("gone=1"); OK(!amdRise(&h, true)); live(2500); OK(writes == w); sw("gone=0"); live(2500); }   // the chip is late
			else if (k >= 4) { OK(amdRise(&h, false)); live(1500); OK(black() && !panel().lamp); OK(amdPower(&h, true)); }
			else OK(amdRise(&h, true));
			OK(panel().lamp == l0 && panel().lit); live(300); OK(seen(k == 2 ? 40 : n ? 90 + n : 3));
			OK(show(91 + n)); OK(seen(91 + n));
		}
		down();
	}
	{ OK(up("power stays, gone for good")); OK(show(1)); OK(amdRest(&h)); sw("gone=1"); OK(!amdRise(&h, true)); show(2); live(5000); OK(amdRest(&h) == false); OK(!amdRise(&h, true)); down(); }
	{ OK(up("power stays, back without its mode")); OK(show(1)); OK(amdRest(&h)); sw("dark=1"); const uint32_t w = writes; OK(!amdRise(&h, true)); live(3000); OK(writes == w); down(); }
	OK(up("asleep while the screen is off")); OK(show(1)); OK(amdPower(&h, false)); amdSleep(&h); OK(amdWake(&h)); OK(panel().lit && panel().lamp); OK(!amdPower(&h, true)); amdFlipServer(&h, true); OK(show(2) && seen(2)); down();
	OK(up("gone while the screen is off")); OK(show(1)); OK(amdPower(&h, false)); sw("gone=1"); show(2); OK(!amdPower(&h, true)); show(3); live(200); down();
	OK(up("counter stands still when it comes back")); OK(show(1)); OK(amdPower(&h, false)); sw("nocount=1"); amdPower(&h, true); OK(panel().lamp); down();

	// no answer for a while, then the same card again: the picture goes on, whatever was drawn meanwhile and wherever it stopped
	const char *away[] = {"gone=1", "goneflip=1", "goneflip=2", "gonehalf=1"};
	for (const char *n : away) for (int k = 0; k < 2; k++) {
		OK(up("away for a while")); for (int i = 1; i < 5; i++) OK(show(i)); sw(n);
		for (int i = 5; i < 9; i++) { show(i); live(30); } live(1500); OK(A(&h)->p.d.dead);
		if (k) amdFlipServer(&h, false);
		sw("gone=0"); if (k) software(20); live(1500); OK(!A(&h)->p.d.dead);
		if (k) { live(700); OK(seen(20)); amdFlipServer(&h, true); }
		for (int i = 30; i < 40; i++) { OK(show(i)); OK(seen(i)); }
		amdFlipServer(&h, false); software(41); live(700); OK(seen(41) && panel().offset == HOME); amdStop(&h); OK(panel().offset == HOME); down();
	}
	// away while the screen is off, and while flips were given up
	{ OK(up("away while the screen is off")); const uint32_t l0 = panel().lamp; OK(show(1)); OK(amdPower(&h, false)); sw("gone=1"); show(2); live(1500); OK(A(&h)->p.d.dead);
	  sw("gone=0"); live(1500); OK(!A(&h)->p.d.dead && black() && !panel().lamp); show(3); OK(black()); OK(amdPower(&h, true)); live(300); OK(seen(3) && panel().lamp == l0); OK(show(4) && seen(4)); down(); }
	OK(up("away while stuck")); OK(show(1)); sw("noflip=-1"); show(2, false); live(300); OK(A(&h)->p.stuck); sw("gone=1"); show(3); live(1500); sw("noflip=0"); sw("gone=0"); live(300); live(1500);
	OK(!A(&h)->p.d.dead); for (int i = 4; i < 9; i++) { OK(show(i)); OK(seen(i)); } OK(!A(&h)->p.stuck); down();      // frame 3 had no card to go to
	// the pipe switched off under the desktop, and on again: no flip to it meanwhile (down() wants no complaint of the chip)
	const char *off[] = {"dark=1", "dark=2"};
	for (const char *n : off) for (int k = 0; k < 3; k++) {
		OK(up(n)); OK(show(1)); if (k == 1) OK(show(2, false)); if (k == 2) { sw("noflip=-1"); show(2, false); }
		sw(n); for (int i = 5; i < 9; i++) { show(i); live(90); } amdFlipServer(&h, false); live(200); amdFlipServer(&h, true); show(9); live(300); OK(A(&h)->p.d.dead);
		sw("noflip=0"); sw("dark=0"); live(1500); OK(!A(&h)->p.d.dead); for (int i = 10; i < 20; i++) { OK(show(i)); OK(seen(i)); } down();
	}
	// it comes back dark: nothing is written to it
	OK(up("back, but dark")); OK(show(1)); sw("gone=1"); show(2); live(1500); sw("gone=0"); sw("dark=1"); { const uint32_t w = writes; live(3000); show(3); OK(writes == w && A(&h)->p.d.dead); } down();

	// the card gone: before a flip, between its halves, right after, for good and for a moment
	const char *lost[] = {"gone=1", "goneflip=1", "goneflip=2", "gonehalf=1"};
	for (const char *n : lost) for (int back = 0; back < 2; back++) {
		OK(up(n)); OK(show(1) && seen(1)); sw(n);
		for (int i = 2; i < 6; i++) { show(i); live(30); }
		amdFlipServer(&h, false); live(50); amdSleep(&h);
		if (back) sw("gone=0");
		amdWake(&h); amdFlipServer(&h, true); show(9); live(300);
		down();
	}

	// other rates, places of the latch, the counter's end, a counter that stands still under way, underflow, immediate flips
	const char *kinds[] = {"hz=48", "hz=144", "vstartup=1", "vstartup=45", "count=16777200", "pitch=1919", "pitch=1920", "underflow=7", "underflow=15", "immediate=1"};
	for (const char *n : kinds) {
		if (W != 1920 && (strstr(n, "pitch") || !strcmp(n, "hz=144") || !strcmp(n, "vstartup=45"))) continue;     // not on every panel
		OK(up(n, n)); for (int i = 1; i < 30; i++) { OK(show(i)); OK(seen(i)); live(i % 7); } down(); }
	OK(up("nocount=1 under way")); OK(show(1)); sw("nocount=1"); for (int i = 2; i < 9; i++) { OK(show(i)); live(300); OK(seen(i)); } down();
	OK(up("nocount=2 under way")); OK(show(1)); sw("nocount=2"); for (int i = 2; i < 9; i++) { OK(show(i)); live(300); } down();

	// dark at the start: hands off
	const char *dark[] = {"dark=1", "dark=2", "dark=3", "gone=1", "nocount=1"};
	for (const char *n : dark) { const bool ok = up(n, n); if (strcmp(n, "dark=3")) OK(!ok); down(); }

	// sleep: what the firmware leaves
	for (int k = 0; k < 4; k++) {
		char t[16]; snprintf(t, sizeof t, "s3=%d", k);
		OK(up(t, t)); OK(show(1)); amdSleep(&h); pass(100000); cez_reset(chip, 1);
		const bool ok = amdWake(&h);
		printf("%s: wake %d, lit %d\n", t, ok, panel().lit);
		if (!k) { OK(ok); amdFlipServer(&h, true); for (int i = 2; i < 9; i++) { OK(show(i)); OK(seen(i)); } }
		down();
	}

	// the PC's sleep with the chip's power off (dark at once, home for the firmware), and one that is called off: k & 1: the display slept
	// before; k & 2: called off; k & 4: the chip takes no flip, so the picture can't go home
	for (int k = 0; k < 8; k++) {
		static char name[32]; snprintf(name, sizeof name, "power goes %d", k);
		OK(up(name)); const int l0 = panel().lamp;
		for (int n = 0; n < 2; n++) {
			OK(show(1 + n)); live(300);
			if (k & 1) { OK(amdPower(&h, false)); live(300); }
			if (k & 4) sw("noflip=-1");
			lampWrites = 0; OK(amdSleep(&h, true)); OK(!panel().lamp); OK(lampWrites == !(k & 1));      // it never flashes
			const uint32_t w = writes; live(3000); OK(writes == w);
			if (k & 4) sw("noflip=0");
			if (!(k & 2)) { pass(100000); cez_reset(chip, 1); }
			const bool ok = amdWake(&h);
			OK(panel().lamp == l0); OK(ok || (k & 4));
			if (!ok) break;
			amdFlipServer(&h, true); live(300); OK(show(50 + n)); live(700); OK(seen(50 + n)); OK(panel().lamp == l0);
		}
		amdStop(&h); OK(panel().lamp == l0); down();
	}
	{ OK(up("power goes, a silent chip")); OK(show(1)); sw("gone=1"); OK(!amdSleep(&h, true)); OK(!amdWake(&h)); sw("gone=0"); down(); }

	// WindowServer went over to software while the panel slept, and the way home comes late: the picture in between must not come back over software's
	OK(up("software since the sleep")); OK(show(1)); sw("noflip=-1"); OK(show(2, false)); amdSleep(&h); amdFlipServer(&h, false);
	OK(amdWake(&h)); software(5); live(700); OK(seen(5)); software(6); live(300); OK(seen(6)); software(7); sw("noflip=0"); live(1500); OK(seen(7)); down();

	// anything in any order, then quiet: the newest picture is on the panel
	const int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 40;
	for (int r = 0; r < rounds; r++) {
		static char name[32]; snprintf(name, sizeof name, "random %d", r); srand(r + 1);
		OK(up(name));
		bool gpu = true, off = false; uint32_t c = 1;
		for (int i = 0, k; i < 40; i++) switch (k = rand() % 9, getenv("SAY") ? (void)printf("%d:%d ", i, k) : (void)0, k) {
		case 0: case 1: case 2: if (gpu && !off) OK(show(++c, rand() & 1)); break;
		case 3: live(rand() % 200); break;
		case 4: pass(rand() % 20000); break;
		case 5: gpu = !gpu; amdFlipServer(&h, gpu); if (!gpu) software(++c); break;
		case 6: { char t[16]; snprintf(t, sizeof t, "noflip=%d", rand() % 5 - 1); sw(t); break; }
		case 7: if (!off && rand() % 3 == 0) { amdSleep(&h); off = true; } break;
		case 8: if (off) { live(rand() % 50); off = !amdWake(&h); if (!off && gpu) amdFlipServer(&h, true); } break;
		}
		sw("noflip=0"); if (off) { pass(200000); OK(amdWake(&h)); }
		live(1500);
		if (gpu) OK(show(++c)); else software(++c);
		live(700); OK(seen(c));
		if (getenv("SAY")) printf("round %d: gpu %d, stuck %d, gave up %d, going %d, front %d, newest %x, shown at %x\n", r, gpu, A(&h)->p.stuck, A(&h)->p.gaveUp, A(&h)->p.going, A(&h)->p.front, A(&h)->p.newest, panel().offset);
		down();
	}
	printf("cez panel: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
