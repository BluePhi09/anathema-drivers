// Intel display engine, Gen7.5 (Haswell) and Gen9 (Skylake .. Comet Lake): the kext's side of idisp.
//
// Haswell with an external HDMI, DVI or DisplayPort monitor and anfb bit 5 (anfb=33): idisp sets every mode the
// monitor's EDID lists, turns the output off and on, and reports vblanks and hot plug. The screen is then our own memory,
// mapped into the GGTT in the middle of the CPU's aperture; the firmware's framebuffer stays as it is, and a mode without
// a vblank goes back to it. Where nothing runs (a chip passed through to a VM) idisp starts the output itself.
//
// Everything else (no bit 5, laptop panels, VGA, Gen9) keeps what the firmware (GOP) left running: no PLL, DDI buffer
// or transcoder timing is touched. There this driver
//   - finds the active pipe / transcoder / port and reads the native timing back
//   - reads the monitor's EDID over GMBUS (HDMI, DVI, VGA) or DP AUX
//   - offers smaller resolutions, scaled to the native timing by the panel fitter (HSW) / pipe scaler (Gen9)
//   - drives the hardware cursor plane (Haswell only: Gen9 needs data buffer allocation first)
// Register definitions here follow Intel's public PRMs (Haswell and Skylake display volumes); idisp is ported from i915's
// MIT-licensed files (see idisp.cpp). No GPL code.
#include "hw.h"
#include "panel_pwm.h"
#include "flip.h"
#include "AnaBusyMarks.h"
#include "AnaScanout.h"
#include "intel_colour.h"
#include "idisp.h"
#include <libkern/OSAtomic.h>
#include <stdarg.h>

namespace {

// ---- pipes and transcoders
enum { TRANS_EDP = 3 };
inline uint32_t transOff(int t) { return t == TRANS_EDP ? 0xF000 : (uint32_t)t * 0x1000; }
inline uint32_t pipeOff(int p) { return (uint32_t)p * 0x1000; }

const uint32_t HTOTAL = 0x60000, HBLANK = 0x60004, HSYNC = 0x60008;
const uint32_t VTOTAL = 0x6000C, VBLANK = 0x60010, VSYNC = 0x60014;
const uint32_t PIPESRC = 0x6001C;       // per pipe
const uint32_t PLANE_CTL = 0x70180, PLANE_LINOFF = 0x70184, PLANE_STRIDE = 0x70188, PLANE_POS = 0x7018C,
               PLANE_SIZE = 0x70190, PLANE_SURF = 0x7019C;
const uint32_t PLANE_OFFSET = 0x701A4, PLANE_SURFLIVE = 0x701AC;               // HSW
const uint32_t CUR_CTL = 0x70080, CUR_BASE = 0x70084, CUR_POS = 0x70088;
const uint32_t PF_CTL = 0x68080, PF_WIN_POS = 0x68070, PF_WIN_SZ = 0x68074;   // HSW, +0x800 per pipe
const uint32_t PS_CTRL = 0x68180, PS_WIN_POS = 0x68170, PS_WIN_SZ = 0x68174;  // Gen9, +0x800 per pipe
const uint32_t WM_PIPE[3] = {0x45100, 0x45104, 0x45200};                      // HSW pipe watermarks
const uint32_t WM_LP[3] = {0x45108, 0x4510C, 0x45110};
const uint32_t GFX_FLSH_CNTL = 0x101008;

const uint32_t ENABLE = 1u << 31;

static const uint32_t FLIP_LINE = 8192 * 4;     // the plane's widest

// ---- idisp's way to the hardware
struct Intel {
	IDisp d;
	// Several outputs of one chip: the first one's state has the locks, and owns the others' (made before its first mode, idJoin)
	Intel *lead, *more[kIDOuts - 1];
	IOLock *chipLock;                      // around everything idisp does for any of them, but for the interrupt
	thread_t chipOwner;
	uint32_t plugSeen;                     // sockets with an event this output hasn't looked at
	bool setsModes;                        // idisp programs this output; else the firmware's timing stays
	IOBufferMemoryDescriptor *fb;          // our screen memory, bound at fbGGTT
	uint32_t fbGGTT;
	uint64_t fbBytes;
	uint32_t fwMode;                       // index of the mode the firmware left
	FBMode all[128];                       // listModes: everything the monitor says
	IDEdidWork edidWork;
	FBMode pref;                           // the timing the monitor likes best of those this output can make
	bool none;                             // no monitor yet: a screen in memory, the output off
	bool asleep;                           // macOS has turned the output off
	bool gone;                             // it was pulled, and macOS has been told. The output runs on
	uint64_t awayAt;                       // since when its socket is empty; 0: it isn't
	uint64_t litAt;                        // when macOS turned the output on last
	uint32_t relit;                        // so often since the socket is empty
	uint32_t live;                         // sockets that have shown a monitor: only there does an empty one mean anything
	uint32_t sockets;                      // with something in them at the last look without an interrupt
	uint32_t looks;                        // at sockets with something in them that says nothing, in a row
	uint32_t late;                         // looks at a chip that hasn't come up after a system sleep
	uint64_t fwSurf, fwMax;                // its surface in the aperture
	uint32_t fwStride;
	bool ours;                             // our memory is on screen
	IOSimpleLock *lock;                    // around every register access, and around the whole interrupt
	thread_t owner;                        // who holds it: the interrupt's own accesses don't take it again
	// the display pipe's screens (flip.h), made when the pipe first asks
	IOLock *flipLock;                      // around flip and the plane's address: the pipe's thread and mode sets
	Flip flip;
	IOBufferMemoryDescriptor *flipMem[3];
	uint64_t flipBytes, flipSaid;
	uint32_t *flipLine;                    // a row on its way when its colours change
	bool flipAsked;
	uint64_t copied;                       // frames the accelerator copied into software's screen: outputs after the first have no other
	uint32_t flipLost;                     // the tick's alone
	bool stopped;                          // under flipLock: intelStop has taken the screens away, no new ones
	IOLock *markLock;
	AnaBusyMarks marks;                    // surfaces the 3D side still draws into
	IntelColour colour;                    // the pipe's own colour table
	uint32_t colourSaid; uint64_t colourAt; // lines about it, and when the last one came
	uint32_t changing;                     // under RegLock: an output is being set up or turned off, its colour table is not to be touched
};
Intel *I(FBHW *h) { return (Intel *)h->intel; }
Intel *nthHead(Intel *in, uint32_t i) { return i ? in->lead->more[i - 1] : in->lead; }         // nullptr: there is none
uint32_t socketsFor(IDisp *d) { return idPlugged(d) & ~idTaken(d); }          // with something in them that isn't another output's

// Clocks, wells and the monitors' data lines are the chip's: one output at a time. Nothing to take where there is one output
struct ChipLock {
	Intel *c;
	explicit ChipLock(FBHW *h) : c(I(h) ? I(h)->lead : nullptr)
	{
		if (c && (!c->more[0] || c->chipOwner == current_thread())) c = nullptr;
		if (!c) return;
		IOLockLock(c->chipLock);
		c->chipOwner = current_thread();
	}
	~ChipLock()
	{
		if (!c) return;
		c->chipOwner = nullptr;
		IOLockUnlock(c->chipLock);
	}
	ChipLock(const ChipLock &) = delete;
};

// Gen7 hangs the machine when two CPUs access registers of one cache line at the same moment (i915: intel_uncore.h,
// intel_de.h). The cursor, a mode set and the interrupt run on different CPUs, so one lock serializes them all.
struct RegLock {
	Intel *in;
	IOInterruptState st;
	bool took;
	explicit RegLock(FBHW *h) : in(I(h) ? I(h)->lead : nullptr), st(0), took(false)
	{
		if (!in || !in->lock || in->owner == current_thread()) return;
		st = IOSimpleLockLockDisableInterrupt(in->lock);
		in->owner = current_thread();
		took = true;
	}
	~RegLock()
	{
		if (!took) return;
		in->owner = nullptr;
		IOSimpleLockUnlockEnableInterrupt(in->lock, st);
	}
};

struct Changing {
	FBHW *h;
	explicit Changing(FBHW *h_) : h(I(h_) ? h_ : nullptr) { if (h) { RegLock l(h); I(h)->changing++; } }
	~Changing() { if (h) { RegLock l(h); I(h)->changing--; } }
};
uint32_t iRd(FBHW *h, uint32_t r) { RegLock l(h); return rd32(h, r); }
void iWr(FBHW *h, uint32_t r, uint32_t v) { RegLock l(h); wr32(h, r, v); }

uint32_t ioRd(void *c, uint32_t r) { return iRd((FBHW *)c, r); }
void ioWr(void *c, uint32_t r, uint32_t v) { iWr((FBHW *)c, r, v); }
void ioDelay(void *, uint32_t us) { if (us >= 2000) IOSleep((us + 999) / 1000); else IODelay(us); }
void __attribute__((format(printf, 2, 3))) ioLog(void *, const char *fmt, ...)
{
	char b[192];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	FB_LOG("intel: %s", b);
}

// ---- GGTT. The firmware maps its framebuffer at the start; our screen goes to the middle of the CPU aperture and the
// cursor just under its end, which nothing uses while no graphics driver is running. The cursor's old entries are put
// back on stop. A 3D driver that owns the GGTT will do these two bindings instead.
const int CUR_PAGES = (FB_CURSOR_DIM * FB_CURSOR_DIM * 4) / 4096;
// The display engine reads ahead over the ends of a surface. Behind an IOMMU (a VM's passed-through chip, VT-d) a read
// through an unmapped entry is a fault, so real mode sets put valid entries around the screen and the cursor. For the
// screen i915's vtd_guard of 128 pages (i9xx_plane.c) is enough. For the cursor i915 has 2 (intel_cursor.c), but all its
// other entries are valid too: measured on an HD 4600 (harness, "cursor"), the cursor's read-ahead goes 128 KB from its
// base, 28 pages behind its own 4. With 60 it has all of the last 256 KB of the aperture.
const uint32_t SCREEN_GUARD = 128, CUR_GUARD = 60;
uint64_t gSavedPTE[kIDOuts][CUR_PAGES + 2 * CUR_GUARD];

void ggttWrite(FBHW *h, uint32_t page, uint64_t pte)
{
	if (h->kind == kFBIntelHSW) {
		iWr(h, 0x200000 + page * 4, (uint32_t)pte);
	} else {
		iWr(h, (uint32_t)(h->mmioLen / 2) + page * 8, (uint32_t)pte);
		iWr(h, (uint32_t)(h->mmioLen / 2) + page * 8 + 4, (uint32_t)(pte >> 32));
	}
}

uint64_t ggttRead(FBHW *h, uint32_t page)
{
	if (h->kind == kFBIntelHSW) return iRd(h, 0x200000 + page * 4);
	uint32_t off = (uint32_t)(h->mmioLen / 2) + page * 8;
	return iRd(h, off) | ((uint64_t)iRd(h, off + 4) << 32);
}

bool ggttBind(FBHW *h, uint32_t ggtt, IOMemoryDescriptor *md, uint32_t pages, uint32_t guard)
{
	uint32_t first = ggtt / 4096 - guard;
	for (uint32_t i = 0; i < pages + 2 * guard; i++) {
		uint32_t p = i < guard ? 0 : i - guard < pages ? i - guard : pages - 1;
		uint64_t pa = md->getPhysicalSegment((IOByteCount)p * 4096, nullptr, kIOMemoryMapperNone);
		if (!pa || pa >> 39) return false;
		// Haswell: address 38:32 in bits 10:4, valid, uncached. Gen9: present, writable, PAT 0
		ggttWrite(h, first + i, h->kind == kFBIntelHSW ? (uint32_t)pa | ((pa >> 28) & 0x7f0) | 1 : pa | 3);
	}
	(void)ggttRead(h, first + pages + 2 * guard - 1);
	iWr(h, GFX_FLSH_CNTL, 1);
	return true;
}

void ggttUnbind(FBHW *h, uint32_t ggtt, uint32_t pages, uint32_t guard)
{
	for (uint32_t i = 0; i < pages + 2 * guard; i++) ggttWrite(h, ggtt / 4096 - guard + i, 0);
	iWr(h, GFX_FLSH_CNTL, 1);
}

uint32_t curGuard(FBHW *h) { return I(h)->setsModes ? CUR_GUARD : 0; }

bool ggttBindCursor(FBHW *h)
{
	uint32_t g = curGuard(h);
	// one after the other down from the end, 124 pages each with what is read ahead: the pipe's screens (flipMake) end 4 MiB below it
	h->curGGTT = (uint32_t)(h->apertureLen - (g ? 64 : 32) * 4096 - 512 * 1024 * I(h)->d.num);
	for (uint32_t i = 0; i < CUR_PAGES + 2 * g; i++) gSavedPTE[I(h)->d.num][i] = ggttRead(h, h->curGGTT / 4096 - g + i);
	return ggttBind(h, h->curGGTT, h->curBuf, CUR_PAGES, g);
}

void ggttUnbindCursor(FBHW *h)
{
	uint32_t g = curGuard(h);
	for (uint32_t i = 0; i < CUR_PAGES + 2 * g; i++) ggttWrite(h, h->curGGTT / 4096 - g + i, gSavedPTE[I(h)->d.num][i]);
	iWr(h, GFX_FLSH_CNTL, 1);
}

// LP watermarks let the memory controller sleep between FIFO refills; after we add a cursor or a scaler the
// firmware's values may no longer cover the pipe, so run on the (always valid) pipe watermark only.
void hswSafeWatermarks(FBHW *h)
{
	for (int i = 0; i < 3; i++) {
		uint32_t v = iRd(h, WM_LP[i]);
		if (v & ENABLE) iWr(h, WM_LP[i], v & ~ENABLE);
	}
	uint32_t w = iRd(h, WM_PIPE[h->pipe]);
	if (!(w & 0x3f)) iWr(h, WM_PIPE[h->pipe], w | 8);
}

} // namespace

// Haswell and the Gen9 family, by device id. Atom parts (BXT, GLK, CHV) are not covered.
FBKind intelKind(uint16_t did)
{
	uint16_t hi = did & 0xff00;
	if (hi == 0x0400 || hi == 0x0a00 || hi == 0x0c00 || hi == 0x0d00) return kFBIntelHSW;
	if (hi == 0x1900 || hi == 0x5900 || hi == 0x3e00 || hi == 0x9b00 || hi == 0x8700) return kFBIntelGen9;
	return kFBNone;
}

bool intelProbe(FBHW *h)
{
	IOPhysicalAddress pa;
	if (!fbMapBar(h, kIOPCIConfigBaseAddress0, &h->mmioMap, &h->mmio, &pa, &h->mmioLen) || h->mmioLen < 0x400000) {
		FB_LOG("intel: cannot map GTTMMADR");
		return false;
	}
	IODeviceMemory *ap = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	if (!ap) { FB_LOG("intel: no aperture BAR"); return false; }
	h->apertureBase = ap->getPhysicalAddress();
	h->apertureLen = ap->getLength();

	Intel *in = IONew(Intel, 1);
	if (!in) return false;
	bzero(in, sizeof(*in));
	h->intel = in;
	in->lead = in;
	if (!(in->lock = IOSimpleLockAlloc()) || !(in->flipLock = IOLockAlloc()) || !(in->markLock = IOLockAlloc())) return false;
	in->colour.init();
	in->d.io = IDIO{h, ioRd, ioWr, ioDelay, ioLog};
	in->d.gen = h->kind == kFBIntelHSW ? kIDHaswell : kIDGen9;
	in->d.ultULX = h->kind == kFBIntelHSW && (h->deviceID & 0xff00) == 0x0a00;
	if (!idProbe(&in->d)) {
		// nothing on screen: a chip handed to a VM. Turning it on writes registers, so that waits for start()
		in->d.cold = h->kind == kFBIntelHSW ? !in->d.ultULX && (h->flags & kANFBModes) : h->flags & (kANFBModes | kANFBGen9Off);
		FB_LOG("intel: the firmware left no pipe running%s", in->d.cold ? ": starting one" : "");
		return in->d.cold;
	}
	h->pipe = in->d.pipe;
	h->trans = in->d.trans;
	h->ddi = in->d.ddi;
	h->ddiMode = in->d.link;

	uint32_t to = transOff(h->trans), po = pipeOff(h->pipe);
	uint32_t ht = iRd(h, HTOTAL + to), hb = iRd(h, HBLANK + to), hs = iRd(h, HSYNC + to);
	uint32_t vt = iRd(h, VTOTAL + to), vb = iRd(h, VBLANK + to), vs = iRd(h, VSYNC + to);
	(void)hb; (void)vb;
	FBMode m = {};
	m.hActive = (uint16_t)((ht & 0x1fff) + 1);
	m.hBlank = (uint16_t)(((ht >> 16) & 0x1fff) + 1 - m.hActive);
	m.hSyncOff = (uint16_t)((hs & 0x1fff) + 1 - m.hActive);
	m.hSyncW = (uint16_t)(((hs >> 16) & 0x1fff) - (hs & 0x1fff));
	m.vActive = (uint16_t)((vt & 0x1fff) + 1);
	m.vBlank = (uint16_t)(((vt >> 16) & 0x1fff) + 1 - m.vActive);
	m.vSyncOff = (uint16_t)((vs & 0x1fff) + 1 - m.vActive);
	m.vSyncW = (uint16_t)(((vs >> 16) & 0x1fff) - (vs & 0x1fff));
	m.pclkKHz = (uint32_t)((uint64_t)(m.hActive + m.hBlank) * (m.vActive + m.vBlank) * 60 / 1000);  // EDID refines
	m.preferred = 1;

	uint32_t src = iRd(h, PIPESRC + po);
	m.srcW = ((src >> 16) & 0x1fff) + 1;
	m.srcH = (src & 0x1fff) + 1;
	m.scaled = (m.srcW != m.hActive || m.srcH != m.vActive);

	uint32_t cntl = iRd(h, PLANE_CTL + po);
	uint32_t surf = iRd(h, PLANE_SURF + po) & ~0xfffu;
	if (h->kind == kFBIntelHSW) {
		uint32_t fmt = (cntl >> 26) & 0xf;
		if (fmt != 6 || (cntl & (1u << 10))) {   // BGRX8888, linear
			FB_LOG("intel: firmware plane is not linear 32 bpp (ctl 0x%x)", cntl);
			return false;
		}
		h->stride = iRd(h, PLANE_STRIDE + po) & 0xffc0;
		h->surfOffset = (uint64_t)surf + iRd(h, PLANE_LINOFF + po);
	} else {
		uint32_t fmt = (cntl >> 24) & 0xf;
		if (fmt != 4 || ((cntl >> 10) & 7)) {    // XRGB8888, linear
			FB_LOG("intel: firmware plane is not linear 32 bpp (ctl 0x%x)", cntl);
			return false;
		}
		h->stride = (iRd(h, PLANE_STRIDE + po) & 0x3ff) * 64;
		h->surfOffset = surf;
	}
	if (h->stride < m.srcW * 4 || h->surfOffset + (uint64_t)h->stride * m.srcH > h->apertureLen) {
		FB_LOG("intel: firmware surface outside the aperture (off 0x%llx stride %u)", h->surfOffset, h->stride);
		return false;
	}
	// only the firmware's own allocation is known to be mapped in the GGTT
	h->surfMax = (uint64_t)h->stride * m.srcH;
	h->native = m;
	FB_LOG("intel: %s %04x, pipe %c transcoder %d ddi %c mode %d, timing %ux%u (total %ux%u), source %ux%u, "
	       "surface 0x%llx stride %u", h->kind == kFBIntelHSW ? "haswell" : "gen9", h->deviceID, 'A' + h->pipe,
	       h->trans, 'A' + h->ddi, h->ddiMode, m.hActive, m.vActive, m.hActive + m.hBlank, m.vActive + m.vBlank,
	       m.srcW, m.srcH, h->surfOffset, h->stride);
	return true;
}

static uint32_t strideFor(const FBMode &m) { return (m.srcW * 4 + 63) & ~63u; }
static uint64_t screenBytes(const FBMode &m) { return (uint64_t)strideFor(m) * m.srcH; }
static uint32_t rateApart(const FBMode &x, const FBMode &y)
{
	const uint32_t a = x.refreshMilliHz(), b = y.refreshMilliHz();
	return a > b ? a - b : b - a;
}

// more modes than macOS is told of: which one goes. Never the preferred one (0) and the one the firmware shows
static uint32_t smallest(const FBHW *h)
{
	uint32_t s = I((FBHW *)h)->fwMode == 1 ? 2 : 1;
	for (uint32_t i = s + 1; i < h->modeCount; i++)
		if (i != I((FBHW *)h)->fwMode && screenBytes(h->modes[i]) <= screenBytes(h->modes[s])) s = i;
	return s;
}

// Sizes for text drawn sharp, at twice the size ("looks like" 1920x1080 on a 4K monitor): macOS makes none itself. Entries of their
// own, because macOS no longer gives programs an entry with this flag at one to one: System Settings still has the monitor's 1:1
// size then, a program's list of screen modes doesn't, so only where the sharp size is a desktop (900 lines). The monitor's largest
// size, and two below it: with a timing of the monitor's own where there's one as fast, else scaled up to the largest timing. None
// above it: Haswell's scaler can't make a picture that much smaller. all has room for SHARP_SIZES more
enum { SHARP_SIZES = 3 };
static uint32_t sharpSizes(const IDisp *d, FBMode *all, uint32_t n)
{
	const FBMode *big = nullptr;
	const auto better = [](const FBMode &x, const FBMode *y) {      // larger, or as large and faster
		const uint64_t a = screenBytes(x), b = y ? screenBytes(*y) : 0;
		return a > b || (a == b && x.refreshMilliHz() > y->refreshMilliHz());
	};
	for (uint32_t i = 0; i < n; i++) {
		if (all[i].hActive == 4096 && all[i].vActive == 2160) continue;      // cinema's size: the TVs that list it have 3840 pixels
		if (idModeOK(d, all[i]) && better(all[i], big)) big = &all[i];
	}
	uint32_t k = n;
	static const uint8_t part[SHARP_SIZES][2] = {{1, 1}, {7, 8}, {5, 6}};
	for (auto &p : part) {
		if (!big) break;
		FBMode m = *big;
		m.srcW = (big->hActive * p[0] / p[1] + 4) & ~7u;
		m.srcH = (big->vActive * p[0] / p[1] + 1) & ~1u;
		if (p[0] == p[1]) { m.srcW = big->hActive; m.srcH = big->vActive; }
		if (m.srcH < 1800) break;
		for (uint32_t i = 0; i < n; i++)
			if (all[i].srcW == m.srcW && all[i].srcH == m.srcH && all[i].refreshMilliHz() >= m.refreshMilliHz() && idModeOK(d, all[i])) m = all[i];
		m.scaled = m.srcW != m.hActive || m.srcH != m.vActive;
		if (!idModeOK(d, m)) continue;
		m.sharp = 1;
		m.preferred = 0;
		all[k++] = m;
	}
	return k;
}

// the monitor's modes that this output can make, the preferred one first, and where the firmware's is among them
static void listModes(FBHW *h)
{
	Intel *in = I(h);
	const FBMode *all = in->all;
	uint32_t n = idEdidModes(in->d.sink.edid, in->d.sink.edidLen, in->all, sizeof(in->all) / sizeof(in->all[0]) - SHARP_SIZES, &in->edidWork);
	n = sharpSizes(&in->d, in->all, n);
	FBMode fw = h->native;
	if (in->d.fwMode.pclkKHz) fw.pclkKHz = in->d.fwMode.pclkKHz;      // intelProbe had to take 60 Hz for granted
	uint32_t near = 500;
	// the screen memory is as large as the first monitor's modes needed: another one gets what fits into it
	const uint64_t room = in->fb ? in->fbBytes : h->apertureLen / 4;
	h->modeCount = 0;
	in->pref = FBMode{};
	in->fwMode = in->d.cold ? 0 : ~0u;              // cold: the firmware has none
	for (uint32_t i = 0; i < n; i++) {
		const bool can = idModeOK(&in->d, all[i]);
		if (can && !in->pref.hActive) in->pref = all[i];
		if (!can || (uint64_t)strideFor(all[i]) * all[i].srcH > room) continue;
		uint32_t at = h->modeCount;
		if (at == FB_MAX_MODES - 1) {             // one place stays free for the firmware's
			at = smallest(h);
			if (screenBytes(all[i]) <= screenBytes(h->modes[at])) continue;
		} else h->modeCount++;
		h->modes[at] = all[i];
		const uint32_t apart = rateApart(all[i], fw);     // 59.94 and 60 are both there: the nearer one
		if (!fw.scaled && !all[i].sharp && all[i].hActive == fw.hActive && all[i].vActive == fw.vActive && apart < near && !in->d.cold) {
			in->fwMode = at;
			near = apart;
		}
	}
	if (in->fwMode == ~0u) {
		in->fwMode = h->modeCount;
		h->modes[h->modeCount] = fw;
		h->modes[h->modeCount++].preferred = 0;
	}
}

// what a monitor plugged in later may need at least: the screen memory can't grow under a running WindowServer
static const uint8_t QUARTER[kIDOuts] = {2, 3, 1};      // of the aperture, for each output's screen. The first quarter has the firmware's picture
static const uint64_t LATER = 4096 * 2304 * 4;
// Haswell: the first one's screen is in the middle and the display pipe's are above it, so the others go below it
static const uint64_t BELOW = 40ull << 20;
static uint64_t screenAt(const FBHW *h, uint32_t i) { return h->kind == kFBIntelHSW ? h->apertureLen / 2 - BELOW * i : h->apertureLen / 4 * QUARTER[i]; }
static uint64_t screenRoom(const FBHW *h) { return h->kind == kFBIntelHSW ? BELOW : h->apertureLen / 4; }

static bool startModeSets(FBHW *h)
{
	Intel *in = I(h);
	if (!(h->flags & kANFBModes) && !in->d.cold) return false;
	// the firmware's picture with nothing in any socket: it stays as it is, and the first monitor that says what it is takes over
	const bool alone = !in->d.sink.edidLen && !in->d.cold && idCanSetModes(&in->d) && !idPlugged(&in->d);
	if (!idCanSetModes(&in->d) || (!in->d.sink.edidLen && !in->none && !alone)) {
		FB_LOG("intel: anfb bit 5 without effect here (%d pipes, port %c, link %d, EDID %u bytes): the firmware's timing stays",
		       idChip(&in->d)->pipes, 'A' + in->d.ddi, in->d.link, in->d.sink.edidLen);
		return false;
	}
	listModes(h);
	if (in->none) h->modes[h->modeCount++] = h->native;
	if (h->modeCount < (in->d.cold || alone ? 1u : 2u)) return false;
	in->fbBytes = LATER <= h->apertureLen / 4 ? LATER : h->apertureLen / 4;
	for (uint32_t i = 0; i < h->modeCount; i++) {
		uint64_t b = (uint64_t)strideFor(h->modes[i]) * h->modes[i].srcH;
		if (b > in->fbBytes) in->fbBytes = b;
	}
	in->fbBytes = round_page(in->fbBytes);
	in->fbGGTT = (uint32_t)screenAt(h, in->d.num);
	if (in->lead->more[0] && in->fbBytes + 2 * SCREEN_GUARD * 4096 > screenRoom(h)) { FB_LOG("intel: no room for a screen of %llu bytes", in->fbBytes); return false; }
	if (h->surfOffset + h->surfMax > in->fbGGTT - SCREEN_GUARD * 4096) return false;
	in->fb = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIOMapInhibitCache, in->fbBytes, 0x7FFFFFF000ULL);
	if (!in->fb) { FB_LOG("intel: no memory for the screen (%llu bytes)", in->fbBytes); return false; }
	// the CPU only writes it through the aperture from here on: nothing of it may stay in the caches
	in->fb->performOperation(kIOMemoryIncoherentIOFlush, 0, in->fbBytes);
	if (!ggttBind(h, in->fbGGTT, in->fb, (uint32_t)(in->fbBytes / 4096), SCREEN_GUARD)) { FB_LOG("intel: screen memory out of the GGTT's reach"); return false; }
	in->fwSurf = h->surfOffset;
	in->fwMax = h->surfMax;
	in->fwStride = h->stride;
	h->curMode = in->fwMode;
	return true;
}

static bool setReal(FBHW *h, uint32_t idx);

// what macOS is told while no monitor is there: 1920x1080 at 60 Hz (CTA-861 code 16)
static FBMode noMonitorMode()
{
	FBMode m = {};
	m.hActive = m.srcW = 1920;
	m.vActive = m.srcH = 1080;
	m.hBlank = 280;
	m.hSyncOff = 88;
	m.hSyncW = 44;
	m.vBlank = 45;
	m.vSyncOff = 4;
	m.vSyncW = 5;
	m.pclkKHz = 148500;
	m.hSyncPos = m.vSyncPos = 1;
	return m;
}

static uint32_t ownSocket(const Intel *in) { return in->d.ddi < 1 || in->none ? 0 : 1u << in->d.ddi & kIDSockets; }

static void freeState(Intel *in)
{
	if (!in) return;
	for (Intel *m : in->more) freeState(m);
	if (in->lock) IOSimpleLockFree(in->lock);
	if (in->flipLine) IOFree(in->flipLine, FLIP_LINE);
	if (in->flipLock) IOLockFree(in->flipLock);
	if (in->markLock) IOLockFree(in->markLock);
	if (in->chipLock) IOLockFree(in->chipLock);
	IODelete(in, Intel, 1);
}

// The further outputs, with monitors or without: all share the data buffer from the first mode on, so none can come later.
// Only where this driver started the chip: beside a picture of the firmware's there is one output, as before
static void makeMore(FBHW *h)
{
	Intel *in = I(h);
	if (h->apertureLen < (256ull << 20)) return;
	if (!(in->chipLock = IOLockAlloc())) return;
	for (uint32_t i = 1; i < kIDOuts; i++) {
		// its screen would lie on the firmware's picture, which may have to come back
		if (h->surfOffset + h->surfMax + SCREEN_GUARD * 4096 > screenAt(h, i) - (h->kind == kFBIntelHSW ? SCREEN_GUARD * 4096 : 0)) { FB_LOG("intel: no room for output %u", i); return; }
		Intel *m = IONew(Intel, 1);
		if (!m) return;
		bzero(m, sizeof(*m));
		m->lead = in;
		m->colour.init();
		if (!(m->flipLock = IOLockAlloc()) || !(m->markLock = IOLockAlloc()) || !idJoin(&m->d, &in->d)) {
			FB_LOG("intel: %u output%s only", i, i > 1 ? "s" : "");
			freeState(m);
			return;
		}
		in->more[i - 1] = m;
	}
}

uint32_t intelHeads(FBHW *h)
{
	uint32_t n = 1;
	while (I(h) && n < kIDOuts && nthHead(I(h), n)) n++;
	return n;
}

bool intelAttachHead(FBHW *h, FBHW *primary, uint32_t index)
{
	Intel *lead = I(primary);
	if (!index || index >= kIDOuts || !lead || !nthHead(lead, index)) return false;
	h->kind = primary->kind;
	h->pci = primary->pci;
	h->deviceID = primary->deviceID;
	h->flags = primary->flags;
	h->mmio = primary->mmio;
	h->mmioLen = primary->mmioLen;
	h->apertureBase = primary->apertureBase;
	h->apertureLen = primary->apertureLen;
	h->head = index;
	h->intel = nthHead(lead, index);
	return true;
}

// a monitor in a socket the first output has left
static void firstLook(IDisp *d)
{
	IDisp *now = IONew(IDisp, 1);
	if (!now) return;
	*now = *d;
	const uint32_t there = socketsFor(d);
	if (there && idFindMonitor(now, there)) idTake(d, now);
	IODelete(now, IDisp, 1);
}

// a screen in memory for macOS, until a monitor comes
static void withoutMonitor(FBHW *h)
{
	idDrop(&I(h)->d);
	I(h)->none = true;
	h->native = noMonitorMode();
	h->edidLen = 0;
	h->modes[0] = h->native;
	h->modeCount = 1;
	h->curMode = 0;
}

// what the firmware showed, while a start of our own is tried
struct Firmware {
	IDisp d;
	FBMode native;
	uint64_t surfOffset, surfMax;
	uint32_t stride;
};

// Gen9: may the firmware's picture give way to modes of our own? nullptr: no, and nothing has changed on screen
static Firmware *firmwareGivesWay(FBHW *h)
{
	Intel *in = I(h);
	if (h->kind != kFBIntelGen9 || !(h->flags & kANFBGen9Take) || in->d.cold || in->lead != in) return nullptr;
	Firmware *was = IONew(Firmware, 1);
	if (!was) return nullptr;
	bool ok = idFwKeep(&in->d, &was->d);
	if (ok) {
		listModes(h);
		if (!(ok = in->pref.hActive)) FB_LOG("intel: the firmware's picture stays: no mode of the monitor's can be made");
		h->modeCount = 0;
	}
	if (!ok) {
		IODelete(was, Firmware, 1);
		return nullptr;
	}
	was->native = h->native;
	was->surfOffset = h->surfOffset;
	was->surfMax = h->surfMax;
	was->stride = h->stride;
	return was;
}

static bool firmwareBack(FBHW *h, const Firmware *was)
{
	Intel *in = I(h);
	for (Intel *&m : in->more) { freeState(m); m = nullptr; }
	const bool up = idFwBack(&in->d, &was->d);
	in->none = in->ours = in->setsModes = false;
	h->native = was->native;
	h->surfOffset = was->surfOffset;                // its GGTT entries were never touched
	h->surfMax = was->surfMax;
	h->stride = was->stride;
	h->pipe = in->d.pipe;
	h->trans = in->d.trans;
	h->ddi = in->d.ddi;
	h->ddiMode = in->d.link;
	h->curMode = 0;
	OSSafeReleaseNULL(h->apertureMap);
	return up;
}

static bool startOutput(FBHW *h, bool taken);

bool intelStart(FBHW *h)
{
	ChipLock c(h);
	Firmware *was = firmwareGivesWay(h);
	bool ok = startOutput(h, was);
	if (!was) return ok;
	if (!ok) ok = firmwareBack(h, was) && startOutput(h, false);
	IODelete(was, Firmware, 1);
	return ok;
}

// Haswell starts beside the firmware's picture. Has the firmware lit several monitors, the others go off and start anew
static void firmwareOnly(FBHW *h)
{
	Intel *in = I(h);
	if (in->d.pipes < 2) return;
	IDisp *work = IONew(IDisp, 1);
	if (!work) return;
	(void)idFwOnly(&in->d, work);
	IODelete(work, IDisp, 1);
}

// taken: the firmware's picture gives way
static bool startOutput(FBHW *h, bool taken)
{
	Intel *in = I(h);
	const bool beside = h->kind == kFBIntelHSW && in->lead == in && !in->d.cold && h->flags & kANFBModes && h->apertureLen >= 256ull << 20;
	if (in->d.cold || taken) {
		if (in->lead != in) firstLook(&in->d);
		else {
			if (!idColdStart(&in->d)) { FB_LOG("intel: the output can't be started"); return false; }
			makeMore(h);
		}
		// no monitor: start all the same, or macOS has nothing it can open and stays black until a restart
		in->none = !in->d.sink.edidLen;
		// (one that is there and has just stopped saying what it is: better the firmware's picture on it)
		if (taken && in->none && idPlugged(&in->d)) return false;
		if (in->none) h->native = noMonitorMode();
		h->pipe = in->d.pipe;
		h->trans = in->d.trans;
		h->ddi = in->d.ddi;
		h->ddiMode = in->d.link;
	} else {
		idReadSink(&in->d);
		if (beside) firmwareOnly(h);
	}
	h->edidLen = in->d.sink.edidLen;
	memcpy(h->edid, in->d.sink.edid, sizeof(h->edid));
	if (in->none) FB_LOG("intel: no monitor: waiting for one in any socket");
	else if (!h->edidLen) FB_LOG("intel: no EDID");
	in->setsModes = startModeSets(h);
	if (beside && in->setsModes) makeMore(h);
	if (in->setsModes) in->live = idPlugged(&in->d) & ownSocket(in);
	if (in->d.cold) {
		// the screen must be there before IOFramebuffer starts: the monitor's own mode, or the first that comes up
		bool up = false;
		for (uint32_t i = 0; in->setsModes && !up && i < h->modeCount && i < 4; i++) up = setReal(h, i);
#ifdef ANFB_TEST_TAKE_FAILS                             // test builds only: our mode was there, and counts as failed
		if (taken && up) { IOSleep(3000); up = false; idSetPower(&in->d, false); }
#endif
		if (!up && in->setsModes && in->lead != in) {       // later looks try again; the first output goes on
			FB_LOG("intel: no mode comes up on output %u", in->d.num);
			withoutMonitor(h);
			up = setReal(h, 0);
		}
		if (!up) {
			FB_LOG("intel: no mode comes up");
			in->setsModes = false;
			if (in->fb) ggttUnbind(h, in->fbGGTT, (uint32_t)(in->fbBytes / 4096), SCREEN_GUARD);
			OSSafeReleaseNULL(in->fb);
			return false;
		}
		h->native = h->modes[h->curMode];
	}
	if (!in->setsModes) {
		OSSafeReleaseNULL(in->fb);
		FBMode pref = {};
		if (h->edidLen) {
			FBMode em[8];
			uint32_t n = edidModes(h->edid, h->edidLen, em, 8, &pref);
			// take the pixel clock and sync polarity of the EDID timing that matches what is on screen
			for (uint32_t i = 0; i < n; i++) {
				if (em[i].hActive != h->native.hActive || em[i].vActive != h->native.vActive) continue;
				if (em[i].hActive + em[i].hBlank != h->native.hActive + h->native.hBlank) continue;
				h->native.pclkKHz = em[i].pclkKHz;
				h->native.hSyncPos = em[i].hSyncPos;
				h->native.vSyncPos = em[i].vSyncPos;
				break;
			}
		}
		h->modeCount = 0;
		h->modes[h->modeCount++] = h->native;          // mode 1: exactly what the firmware set
		if (h->flags & kANFBScaled)
			addStdModes(h, h->native, true, h->native.srcW, h->native.srcH, h->surfMax);
		h->curMode = 0;
	}

	if (h->kind == kFBIntelGen9 && h->flags & kANFBGen9Off && !in->setsModes)
		FB_LOG("intel: the output %s while the display sleeps", idGen9Arm(&in->d) ? "goes off" : "stays on");

	if (h->kind == kFBIntelHSW && !(h->flags & kANFBNoCursor)) {
		h->curBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIOMemoryPhysicallyContiguous | kIOMapInhibitCache, FB_CURSOR_DIM * FB_CURSOR_DIM * 4,
		    0x00000000FFFFF000ULL);
		if (h->curBuf) {
			h->curPixels = (volatile uint32_t *)h->curBuf->getBytesNoCopy();
			bzero((void *)h->curPixels, FB_CURSOR_DIM * FB_CURSOR_DIM * 4);
			h->hwCursor = ggttBindCursor(h);
		}
	}
	in->d.cursor = h->hwCursor;
	if (in->setsModes) in->sockets = socketsFor(&in->d);
	FB_LOG("intel: %u modes%s, hardware cursor %s", h->modeCount, in->setsModes ? " from the monitor" : " at the firmware's timing",
	       h->hwCursor ? "on" : "off");
	return true;
}

static void showing(FBHW *h, bool ours, uint32_t idx, uint32_t stride)
{
	Intel *in = I(h);
	in->ours = ours;
	h->surfOffset = ours ? in->fbGGTT : in->fwSurf;
	h->surfMax = ours ? in->fbBytes : in->fwMax;
	h->stride = stride;
	h->curMode = idx;
	OSSafeReleaseNULL(h->apertureMap);             // it covers the other surface
}

// ---- the display pipe's frames (flip.h): Haswell only
static bool planeRuns(FBHW *h) { return I(h)->setsModes ? I(h)->d.on && idClockOn(&I(h)->d) : I(h)->d.on; }
// Another CPU may turn the display off at any time, and a register of a pipe without a clock may never answer: the look at the
// clock and the access are one, under the lock
static uint32_t planeRd(FBHW *h, uint32_t r) { RegLock l(h); return planeRuns(h) ? iRd(h, r + pipeOff(h->pipe)) : (uint32_t)h->surfOffset; }
static uint32_t planeLive(void *c) { return planeRd((FBHW *)c, PLANE_SURFLIVE); }
static void planeSet(void *c, uint32_t a)
{
	FBHW *h = (FBHW *)c;
	RegLock l(h);
	if (planeRuns(h)) iWr(h, PLANE_SURF + pipeOff(h->pipe), a);
}
static FlipPlane plane(FBHW *h) { return FlipPlane{h, planeLive, planeSet}; }
static uint64_t nowNS() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }

struct Surface { IOMemoryDescriptor *md; uint64_t base; };
static bool readSurface(void *c, uint64_t at, void *to, uint32_t n)     // by the kernel's own, cached view of the pages
{
	Surface *s = (Surface *)c;
	return s->md->readBytes(s->base + at, to, n) == n;
}

// is the plane's picture moved inside its memory? A screen that is off has no clock to ask with: then what it comes back with
static uint32_t planeMoved(FBHW *h, uint32_t r)
{
	const IDState &s = I(h)->d.cur;
	if (I(h)->none) return 0;
	RegLock l(h);
	return planeRuns(h) ? iRd(h, r + pipeOff(h->pipe)) : r == PLANE_LINOFF ? s.planeLinOff : s.planeOff;
}

static bool flipMake(FBHW *h)          // flipLock held
{
	Intel *in = I(h);
	if (in->stopped) return false;
	if (in->flip.n) return true;
	if (h->kind != kFBIntelHSW || in->flipBytes || in->d.num) return false;            // tried before; there is room for the first output's only
	if (!in->flipLine && !(in->flipLine = (uint32_t *)IOMalloc(FLIP_LINE))) return false;
	// as large as this monitor's largest mode (4K fits twice, anything up to 3840x1600 three times); one plugged in later that needs
	// more gets its frames through software's screen
	uint64_t bytes = h->surfMax;
	if (in->setsModes) {
		bytes = 2560 * 1600 * 4;
		for (uint32_t i = 0; i < h->modeCount; i++) if (screenBytes(h->modes[i]) > bytes) bytes = screenBytes(h->modes[i]);
		if (bytes > in->fbBytes) bytes = in->fbBytes;
	}
	bytes = in->flipBytes = round_page(bytes);
	const int n = bytes + 2 * SCREEN_GUARD * 4096 <= 28ull << 20 ? 3 : 2;        // 87 MiB are free there
	const uint64_t room = (n == 3 ? 28ull : 40ull) << 20;
	// behind idisp's own screen, below the cursor
	const uint32_t at = (uint32_t)(h->apertureLen / 2 + (40ull << 20));
	if (bytes + 2 * SCREEN_GUARD * 4096 > room || at + n * room > h->apertureLen - (1u << 20) || h->surfOffset + h->surfMax > at - SCREEN_GUARD * 4096 ||
	    planeMoved(h, PLANE_LINOFF) || planeMoved(h, PLANE_OFFSET)) {
		if (in->none) FB_LOG("intel: no room for the display pipe's screens (%llu bytes)", bytes);
		else FB_LOG("intel: no room for the display pipe's screens (%llu bytes, aperture %llu, plane offset 0x%x 0x%x)", bytes, h->apertureLen,
		       planeMoved(h, PLANE_LINOFF), planeMoved(h, PLANE_OFFSET));
		return false;
	}
	for (int i = 0; i < n; i++) {
		in->flipMem[i] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut | kIOMapWriteCombineCache, bytes, 0x7FFFFFF000ULL);
		if (in->flipMem[i]) {
			in->flipMem[i]->performOperation(kIOMemoryIncoherentIOFlush, 0, bytes);     // nothing of it may stay in the caches
			bzero(in->flipMem[i]->getBytesNoCopy(), bytes);
			if (ggttBind(h, at + (uint32_t)(i * room), in->flipMem[i], (uint32_t)(bytes / 4096), SCREEN_GUARD)) continue;
		}
		FB_LOG("intel: no memory for the display pipe's screens");
		for (int k = 0; k <= i; k++) {
			if (in->flipMem[k]) ggttUnbind(h, at + (uint32_t)(k * room), (uint32_t)(bytes / 4096), SCREEN_GUARD);
			OSSafeReleaseNULL(in->flipMem[k]);
		}
		return false;
	}
	flipInit(&in->flip, n, at, (uint32_t)room);
	FB_LOG("intel: %d screens of %llu KB for the display pipe at 0x%x", n, bytes >> 10, at);
	return true;
}

static void flipBindAgain(FBHW *h)     // the entries are gone after a system sleep
{
	Intel *in = I(h);
	for (int i = 0; i < in->flip.n; i++)
		ggttBind(h, in->flip.addr[i], in->flipMem[i], (uint32_t)(in->flipBytes / 4096), SCREEN_GUARD);
}

// Back to the screen software draws into. program false: the caller sets the plane next
void intelFlipHome(FBHW *h, bool program)
{
	Intel *in = I(h);
	if (!in || !in->flipLock) return;
	FlipPlane p = plane(h);
	IOLockLock(in->flipLock);
	flipHome(&in->flip, planeRuns(h) ? &p : nullptr, program);
	IOLockUnlock(in->flipLock);
}

void intelFlipCheck(FBHW *h)
{
	Intel *in = I(h);
	if (!in || !in->flipLock) return;
	FlipPlane p = plane(h);
	IOLockLock(in->flipLock);
	const bool again = !in->stopped && planeRuns(h) && flipAgain(&in->flip, &p), home = in->flip.front < 0;
	IOLockUnlock(in->flipLock);
	if (again && in->flipLost++ % 60 == 0) FB_LOG("intel: the plane doesn't show %s: asked again", home ? "software's screen" : "the last frame");
}

// The family needs memory of every output: a pipe without it never becomes active and its screen stays black under Metal. An output
// without screens of its own to flip (all but the first) gives software's, where the accelerator copies what show() declines.
IOMemoryDescriptor *intelFlipMemory(FBHW *h)
{
	Intel *in = I(h);
	if (!in) return nullptr;
	IOLockLock(in->flipLock);
	in->flipAsked = true;
	IOMemoryDescriptor *md = flipMake(h) ? in->flipMem[0] : !in->stopped && in->fb && h->surfOffset == in->fbGGTT ? in->fb : nullptr;
	IOLockUnlock(in->flipLock);
	return md;
}

uint64_t intelFlipFrames(FBHW *h) { return I(h) ? I(h)->flip.seq + I(h)->copied : 0; }
void intelCopied(FBHW *h) { if (I(h) && I(h)->d.num) I(h)->copied++; }
bool intelFlipAsked(FBHW *h, bool forget)
{
	const bool was = I(h) && I(h)->flipAsked;
	if (forget && I(h)) I(h)->flipAsked = false;
	return was;
}

static const uint64_t kMarkStaleNS = 1000000000;       // of a WindowServer that died: not for ever
bool intelMark(FBHW *h, uint32_t sid, uint64_t seq, bool start)
{
	bool r = true;
	IOLockLock(I(h)->markLock);
	if (start) r = I(h)->marks.add(sid, seq, nowNS(), kMarkStaleNS);
	else I(h)->marks.remove(sid, seq);
	IOLockUnlock(I(h)->markLock);
	return r;
}
bool intelSurfaceBusy(FBHW *h, uint32_t sid, uint64_t *mark)
{
	IOLockLock(I(h)->markLock);
	const bool b = I(h)->marks.busy(sid, mark, nowNS(), kMarkStaleNS);
	IOLockUnlock(I(h)->markLock);
	return b;
}
void intelMarksReset(FBHW *h)
{
	IOLockLock(I(h)->markLock);
	I(h)->marks.reset();
	IOLockUnlock(I(h)->markLock);
}

IOReturn intelFlipShow(FBHW *h, AnaScanoutFrame *f)
{
	Intel *in = I(h);
	const int format = flipFormat(f->format);
	if (!in || !format || f->addressFormat || f->compression || !f->md) return kIOReturnUnsupported;
	if (f->md->prepare(kIODirectionOut) != kIOReturnSuccess) return kIOReturnUnsupported;
	IOReturn r = kIOReturnUnsupported;
	IOLockLock(in->flipLock);
	const FBMode &m = h->modes[h->curMode];
	if (f->mdOffset < f->md->getLength() && m.srcW * 4 <= FLIP_LINE && flipMake(h) && (uint64_t)h->stride * m.srcH <= in->flipBytes) {
		FlipPlane p = plane(h);
		const int i = flipBack(&in->flip, planeRuns(h) ? &p : nullptr);
		Surface src = {f->md, f->mdOffset};
		const FlipSource from = {&src, readSurface, f->md->getLength() - f->mdOffset};
		if (flipCopy((uint8_t *)in->flipMem[i]->getBytesNoCopy(), h->stride, m.srcW, m.srcH, &from, f->stride, f->w, f->h, format, in->flipLine)) {
			OSSynchronizeIO();                                              // write combining buffers out before the plane may read
			__asm__ volatile("sfence" ::: "memory");
			// monitor off: nothing to show it on, and the mode set that turns it on begins with software's screen
			f->seq = planeRuns(h) ? flipTo(&in->flip, &p, i, (uint32_t)h->surfOffset, nowNS()) : 0;
			r = kIOReturnSuccess;
		}
	}
	IOLockUnlock(in->flipLock);
	f->md->complete(kIODirectionOut);
	return r;
}

bool intelFlipDone(FBHW *h, uint64_t seq)
{
	Intel *in = I(h);
	if (!in || !seq) return true;
	FlipPlane p = plane(h);
	IOLockLock(in->flipLock);
	const bool d = !planeRuns(h) || flipDone(&in->flip, &p, seq, nowNS());
	const bool say = d && in->flip.told == seq && in->flip.seq == seq && (seq == 1 || seq % 3600 == 0) && in->flipSaid != seq;
	if (say) in->flipSaid = seq;
	const uint64_t late = in->flip.late;
	IOLockUnlock(in->flipLock);
	if (say) FB_LOG("intel: %llu frames of the display pipe shown, %llu of them never on the screen", seq, late);
	return d;
}

static bool setReal(FBHW *h, uint32_t idx)
{
	Intel *in = I(h);
	const FBMode &m = h->modes[idx];
	uint32_t stride = strideFor(m), was = h->curMode;
	if (in->none) {                                // the screen is there, nobody sees it
		showing(h, true, idx, stride);
		fbClearSurface(h, (uint64_t)stride * m.srcH);
		return true;
	}
	bool wasOurs = in->ours, wasOn = in->d.on;
	IDState st, old = in->d.cur;
	if (!idCompute(&in->d, m, IDSurface{in->fbGGTT, stride}, &st)) return false;
	showing(h, true, idx, stride);
	if (!wasOurs || was != idx) fbClearSurface(h, (uint64_t)stride * m.srcH);
	h->curVisible = false;
	if (idSetMode(&in->d, &st)) return true;
	if (!in->d.cold) {                             // idisp shows the firmware's mode now; the one before is what the user had
		if (wasOurs && wasOn && was != idx && idSetMode(&in->d, &old)) showing(h, true, was, strideFor(h->modes[was]));
		else showing(h, false, in->fwMode, in->fwStride);
		return false;
	}
	// no firmware mode to go back to: the one before
	showing(h, true, was, strideFor(h->modes[was]));
	if (wasOn && !idSetMode(&in->d, &old)) FB_LOG("intel: the mode before doesn't come back either: the output is off");
	return false;
}

// idisp has given up on the current mode: it shows the firmware's, or, where there is none, nothing
static void gaveUp(FBHW *h)
{
	intelFlipHome(h, false);
	if (!I(h)->d.cold) showing(h, false, I(h)->fwMode, I(h)->fwStride);
}

bool intelSetsModes(FBHW *h) { return I(h) && I(h)->setsModes; }
bool intelSwitches(FBHW *h) { return I(h) && I(h)->d.g9.armed; }
bool intelInterrupts(FBHW *h) { return intelSetsModes(h) || intelSwitches(h); }
bool intelDark(FBHW *h) { return intelSwitches(h) && !I(h)->d.on && !I(h)->d.dead && I(h)->d.g9.onFails < 6; }

// the output off (monitor sleeps) and on again. false: it came back at the firmware's mode, not at the current one
bool intelPower(FBHW *h, bool on)
{
	Intel *in = I(h);
	if (!in) return true;
	ChipLock c(h);
	Changing ch(h);
	if (!in->setsModes) return !in->d.g9.armed || idSetPower(&in->d, on);
	intelFlipHome(h, false);
	h->curVisible = false;
	in->asleep = !on;
	in->late = 0;
	if (on && (!in->awayAt || ++in->relit <= 3)) in->litAt = nowNS();     // a WindowServer that starts over and over would put off the answer for ever
	if (on) flipBindAgain(h);
	if (on && in->fb) ggttBind(h, in->fbGGTT, in->fb, (uint32_t)(in->fbBytes / 4096), SCREEN_GUARD);   // gone after a system sleep
	if (on && h->hwCursor) ggttBind(h, h->curGGTT, h->curBuf, CUR_PAGES, curGuard(h));
	if (in->none || idSetPower(&in->d, on)) return true;
	gaveUp(h);
	return false;
}

bool intelWake(FBHW *h)
{
	Intel *in = I(h);
	ChipLock c(h);
	Changing ch(h);
	// go on all the same: turning it on tries once more, and so does every later look at the sockets
	if (in && in->setsModes && !idResume(&in->d)) FB_LOG("intel: the display engine doesn't start after the sleep");
	return intelPower(h, true);
}

void intelIrqEnable(FBHW *h, bool on)
{
	if (!intelInterrupts(h)) return;
	ChipLock c(h);
	RegLock l(h);                                  // intelIrqCheck looks at the same registers
	if (on) idIrqEnable(&I(h)->d, true, true);
	else {
		idIrqDisable(&I(h)->d);
		idChip(&I(h)->d)->gtOff = 0;                         // a sleep: the 3D driver sets its own up again, nothing is put back into it
	}
}

uint32_t intelIrq(FBHW *h) { RegLock l(h); return idIrq(&I(h)->d, nowNS() / 1000000); }     // interrupt context

bool intelIrqCheck(FBHW *h) { ChipLock c(h); RegLock l(h); return I(h) && idIrqCheck(&I(h)->d); }
uint32_t intelDry(FBHW *h) { return I(h) ? I(h)->d.dry : 0; }
const uint32_t *intelIrqSaw(FBHW *h) { return idChip(&I(h)->d)->irqSaw; }

// the 3D driver's share of the device's one interrupt (callPlatformFunction "AnathemaIntelGTInterrupt")
bool intelIrqOff(FBHW *h) { return I(h) && idChip(&I(h)->d)->irqOff; }

void intelGTInterrupt(FBHW *h, void (*fn)(void *), void *ctx)
{
	RegLock l(h);
	idIrqGT(&I(h)->d, fn, ctx);
}

#if defined(IDISP_TEST_LATE) || defined(IDISP_TEST_AWAY)
bool idTestPlugged(uint32_t seconds) { return nowNS() > seconds * 1000000000ull; }
#endif
bool intelNoMonitor(FBHW *h) { return I(h) && (I(h)->none || I(h)->gone); }

// does an empty socket say that the monitor was pulled? Not where nothing shows it, and not with an adapter that never did
bool intelSeesUnplug(FBHW *h) { return intelSetsModes(h) && idPlug(&I(h)->d) && I(h)->live & ownSocket(I(h)); }

bool intelMonitorThere(FBHW *h) { ChipLock c(h); return intelSeesUnplug(h) && !intelNoMonitor(h) && idAnswers(&I(h)->d); }

// The monitor's socket is empty: is that the moment to tell macOS? Not for a cable that is only moved, and not while the screen
// is off or has just come on: many monitors leave the socket when they sleep and need seconds to come back. macOS would take
// the display away and move every window for that
static bool pulled(FBHW *h)
{
	Intel *in = I(h);
	if (in->gone || !intelSeesUnplug(h)) return false;
	const uint64_t now = nowNS();
	if (!in->awayAt) {
		in->awayAt = now;
		in->relit = 0;
		FB_LOG("intel: the monitor's socket is empty%s", in->asleep ? " while the screen is off" : "");
	}
	if (in->asleep || now - in->awayAt < 1500000000ull || now - in->litAt < 10000000000ull) return false;
	return in->gone = true;
}

// How long until the next look at the sockets, ms; 0: the interrupt says when. Without a monitor there is always a next one: an
// edge may be lost, and a monitor that wakes up may be in its socket for seconds before it says what it is. One that never does
// isn't asked for ever at that pace
uint32_t intelLookAgain(FBHW *h)
{
	Intel *in = I(h);
	if (!in->setsModes) return 0;                  // the firmware's output stays on its socket
#ifdef IDISP_TEST_AWAY                             // no interrupt tells of that one
	return 1000;
#endif
	if (in->awayAt && !in->gone && !in->asleep) return 1000;
	const bool waiting = in->none || in->looks || in->awayAt;
	// a monitor that can be pulled is looked at all the time: one lost edge, and a closed laptop would stay on without a screen
	return in->looks >= 30 && !(in->live & ownSocket(in)) ? 30000 : waiting || !idChip(&in->d)->irqHpd || intelSeesUnplug(h) ? 2000 : 0;
}

// for the looks nobody asked for (no interrupt here, or it was turned off): is there anything to do for intelReplug?
static bool lateWake(const Intel *in) { return in->d.asleep && !in->asleep && in->late < 30; }

bool intelSocketsChanged(FBHW *h)
{
	Intel *in = I(h);
	ChipLock c(h);
	const uint32_t known = in->sockets;
	in->sockets = socketsFor(&in->d);
	const uint32_t was = known & ~idTaken(&in->d);
	in->live |= in->sockets & ownSocket(in);
	return in->none || in->looks || in->awayAt || in->sockets != was || (in->live & ownSocket(in) & ~in->sockets) || lateWake(in);
}

// The mode for a monitor that has just come: as large as what macOS shows now if it can, else its own
static uint32_t modeFor(FBHW *h, const FBMode &was)
{
	Intel *in = I(h);
	if (in->none) return 0;
	uint32_t best = ~0u;
	for (uint32_t i = 0; i < h->modeCount; i++)
		if (h->modes[i].srcW == was.srcW && h->modes[i].srcH == was.srcH && (best == ~0u || rateApart(h->modes[i], was) < rateApart(h->modes[best], was))) best = i;
	if (best != ~0u) return best;
	// macOS still draws in the old size until it has asked for the new list: scaled up to the monitor's own timing
	FBMode m = in->pref;
	if (!m.hActive || was.srcW > m.hActive || was.srcH > m.vActive) return 0;
	m.srcW = was.srcW;
	m.srcH = was.srcH;
	m.scaled = 1;
	m.preferred = 0;
	if (h->modeCount == FB_MAX_MODES) h->modeCount--;
	h->modes[h->modeCount] = m;
	return h->modeCount++;
}

// after a hot plug event has settled. 1: unplugged, 2: the same monitor is back and macOS never knew, 3: a monitor macOS has to
// ask about, the mode list may be new, 4: nothing to tell (still none, or not yet sure that it is gone)
int intelReplug(FBHW *h, bool probe)
{
	Intel *in = I(h);
	IDisp *d = &in->d;
	ChipLock c(h);
	Changing ch(h);
	if (lateWake(in)) { in->late++; if (idResume(d)) FB_LOG("intel: the display engine is up after all"); }
	const uint32_t plugged = socketsFor(d), here = in->none || d->ddi < 0 ? 0 : plugged & 1u << d->ddi;
	uint32_t seen;
	{
		RegLock l(h);
		seen = idChip(d)->plugSeen;
		idChip(d)->plugSeen = 0;
		for (uint32_t i = 0; i < kIDOuts; i++) if (Intel *o = nthHead(in, i)) if (o != in) o->plugSeen |= seen;    // each output looks for itself
		seen |= in->plugSeen;
		in->plugSeen = 0;
	}
	in->live |= here;
	if (here && !in->gone) in->awayAt = 0;
	if (!plugged) { in->looks = 0; return pulled(h) ? 1 : 4; }
	IDisp *now = IONew(IDisp, 1);                  // the output runs on while the sockets are asked
	if (!now) return in->none || in->gone || !here ? 4 : 2;
	*now = *d;
	bool found = idFindMonitor(now, here ? here : plugged);
	// another output's monitor in another socket: macOS knows it there, with its place and its windows
	for (uint32_t i = 0; found && !here && i < kIDOuts; i++) {
		const Intel *o = nthHead(in, i);
		if (o && o != in && o->gone && !memcmp(now->sink.edid, o->d.sink.edid, sizeof(d->sink.edid)) &&
		    memcmp(now->sink.edid, d->sink.edid, sizeof(d->sink.edid))) found = false;
	}
	if (!found && !here) {
		in->looks++;
		IODelete(now, IDisp, 1);
		return pulled(h) ? 1 : 4;
	}
	// the firmware's picture, and something in the socket that doesn't talk yet; or a monitor that was pulled, and what is there
	// now may be another one: it gets some looks to say so
	if (!found && (!d->sink.edidLen || (in->gone && in->looks < 5))) {
		in->looks++;
		IODelete(now, IDisp, 1);
		return 4;
	}
	const bool told = in->gone;                    // then macOS has to hear of the same one too
	in->gone = false;
	in->awayAt = 0;
	const bool same = !in->none && (!found || !memcmp(now->sink.edid, d->sink.edid, sizeof(d->sink.edid)));
	const bool moved = found && (now->ddi != d->ddi || (now->link == kIDDP) != (d->link == kIDDP));
	if (same && !moved) {
		IODelete(now, IDisp, 1);
		if (told) in->looks = 0;
		if (in->asleep) return told ? 3 : 2;       // turning it on trains the link anyway
		// a DisplayPort receiver lost its training with the cable; and an output that didn't come up without its monitor
		// (screen on again before the monitor was) gets its next chance now
		if (d->on ? d->link == kIDDP && (probe ? idLinkLost(d) : !seen || seen & here) : true) {
			intelFlipHome(h, false);
			IDState st = d->cur;
			if (!idSetMode(d, &st)) gaveUp(h);
		}
		return told ? 3 : 2;
	}
	const FBMode was = h->modes[h->curMode];
	const uint32_t wasIdx = h->curMode, wasCount = h->modeCount;
	intelFlipHome(h, false);
	if (d->on) idSetPower(d, false);
	{
		RegLock l(h);
		idTake(d, now);
	}
	IODelete(now, IDisp, 1);
	h->ddi = d->ddi;
	h->ddiMode = d->link;
	h->edidLen = d->sink.edidLen;
	memcpy(h->edid, d->sink.edid, sizeof(h->edid));
	listModes(h);
	if (!h->modeCount) {                           // nothing this output can make
		FB_LOG("intel: no mode for this monitor");
		h->modes[h->modeCount++] = was;
		h->curMode = 0;
		return 3;
	}
	uint32_t idx = modeFor(h, was);
	in->none = false;
	in->looks = 0;
	h->native = in->pref;
	h->curMode = idx;
	in->live |= ownSocket(in);
	const bool kept = same && !told && idx == wasIdx && h->modeCount == wasCount;       // macOS needs to hear nothing
	const bool resized = h->modes[idx].srcW != was.srcW || h->modes[idx].srcH != was.srcH;
	showing(h, true, idx, strideFor(h->modes[idx]));
	if (resized) fbClearSurface(h, (uint64_t)h->stride * h->modes[idx].srcH);
	if (in->asleep) {                              // for the moment macOS turns it on
		IDState st;
		if (idCompute(d, h->modes[idx], IDSurface{in->fbGGTT, h->stride}, &st)) d->cur = st;
		return kept ? 2 : 3;
	}
	bool lit = setReal(h, idx);
	for (uint32_t i = 0; !lit && i < h->modeCount && i < 4; i++) lit = i != idx && setReal(h, i);
	if (!lit) FB_LOG("intel: no mode comes up on this monitor");
	return kept && h->curMode == idx ? 2 : 3;
}

// Firmware timing: only the source size, the plane and the scaler change; the link keeps running as it is.
bool intelSetMode(FBHW *h, uint32_t idx)
{
	ChipLock c(h);
	Changing ch(h);
	intelFlipHome(h, !I(h)->setsModes);
	if (I(h)->setsModes) return setReal(h, idx);
	if (!I(h)->d.on && !intelPower(h, true)) return false;         // else the output would come back with the old mode's registers
	const FBMode &m = h->modes[idx];
	uint32_t po = pipeOff(h->pipe), pf = (uint32_t)h->pipe * 0x800;
	uint32_t stride = idx == 0 ? h->modes[0].srcW * 4 : m.srcW * 4;
	stride = (stride + 63) & ~63u;
	if ((uint64_t)stride * m.srcH > h->surfMax) return false;
	bool scale = m.srcW != m.hActive || m.srcH != m.vActive;
	if (scale && h->kind == kFBIntelHSW) hswSafeWatermarks(h);

	fbClearSurface(h, (uint64_t)stride * m.srcH);
	iWr(h, PIPESRC + po, ((m.srcW - 1) << 16) | (m.srcH - 1));
	if (h->kind == kFBIntelHSW) {
		iWr(h, PLANE_STRIDE + po, stride);
		iWr(h, PF_CTL + pf, scale ? ENABLE | (1u << 23) | ((uint32_t)h->pipe << 29) : 0);
		iWr(h, PF_WIN_POS + pf, 0);
		iWr(h, PF_WIN_SZ + pf, scale ? ((uint32_t)m.hActive << 16) | m.vActive : 0);   // arms the fitter
		iWr(h, PLANE_SURF + po, iRd(h, PLANE_SURF + po));                              // arms the plane
	} else {
		iWr(h, PLANE_STRIDE + po, stride / 64);
		iWr(h, PLANE_POS + po, 0);
		iWr(h, PLANE_SIZE + po, ((m.srcH - 1) << 16) | (m.srcW - 1));
		iWr(h, PS_CTRL + pf, scale ? ENABLE : 0);                                       // scaler 1, pipe bound
		iWr(h, PS_WIN_POS + pf, 0);
		iWr(h, PS_WIN_SZ + pf, scale ? ((uint32_t)m.hActive << 16) | m.vActive : 0);    // arms the scaler
		iWr(h, PLANE_SURF + po, iRd(h, PLANE_SURF + po));
	}
	h->stride = stride;
	h->curMode = idx;
	return true;
}

bool intelCursorImage(FBHW *h, const uint32_t *argb)
{
	if (!h->hwCursor) return false;
	for (int i = 0; i < FB_CURSOR_DIM * FB_CURSOR_DIM; i++) h->curPixels[i] = argb[i];
	OSSynchronizeIO();
	return true;
}

void intelCursorState(FBHW *h, int32_t x, int32_t y, bool visible)
{
	if (!h->hwCursor) return;
	Intel *in = I(h);
	RegLock l(h);                                  // the clock must not go between the look at it and the last access
	if (!in->d.on || (in->setsModes && !idClockOn(&in->d))) return;         // monitor off: the pipe has no clock
	uint32_t po = pipeOff(h->pipe);
	if (visible && !h->curVisible && !in->ours) hswSafeWatermarks(h);     // ours count the cursor in
	uint32_t pos = 0;
	pos |= x < 0 ? 0x8000u | ((uint32_t)-x & 0x7fff) : (uint32_t)x & 0x7fff;
	pos |= (y < 0 ? 0x8000u | ((uint32_t)-y & 0x7fff) : (uint32_t)y & 0x7fff) << 16;
	iWr(h, CUR_CTL + po, visible ? 0x27 | in->colour.cursorBits() : 0);       // 64x64 ARGB
	iWr(h, CUR_POS + po, pos);
	iWr(h, CUR_BASE + po, h->curGGTT);              // arms the update
	h->curVisible = visible;
}

// ---- the pipe's colour table (intel_colour.h)
static bool colourOps(void *c, ICOp *op, uint32_t n)
{
	FBHW *h = (FBHW *)c;
	Intel *in = I(h);
	RegLock l(h);
	if (in->changing || !in->d.on || ((in->setsModes || in->d.g9.armed) && !idClockOn(&in->d))) return false;
	for (; n--; op++) {
		if (op->what == ICOp::kWrite) { iWr(h, op->reg, op->val); continue; }
		const uint32_t v = iRd(h, op->reg);
		if (op->what == ICOp::kRead) { op->val = v; continue; }
		if (v == ~0u) return false;                // the card is gone
		if (op->what == ICOp::kSetCursor && !(v & 0x3f)) continue;
		iWr(h, op->reg, op->what == ICOp::kClear ? v & ~op->val : v | op->val);     // also with no bit at all: that arms the others
	}
	return true;
}
static void colourWait(void *, uint32_t ms) { IOSleep(ms); }

int intelColour(FBHW *h, const AnaRamp *t, bool all)
{
	const ICIO io = {h, colourOps, colourWait};
	if (!I(h)) return IntelColour::kNever;
	IntelColour &c = I(h)->colour;
	const int r = c.load(io, h->pipe, t, all);
	static const uint32_t at[3] = {0, 512, 1023};
	uint32_t v[3];
	bool through;
	const uint64_t now = nowNS();                                   // a fade is up to 60 tables a second
	if (all && c.pipe >= 0 && I(h)->colourSaid < 200 && (!t || !I(h)->colourAt || now - I(h)->colourAt > 1000000000ull) && c.back(io, h->pipe, at, v, &through)) {
		I(h)->colourSaid++; I(h)->colourAt = now;
		FB_LOG("intel: colour table %s: the chip's black %08x, middle %08x, white %08x, %s", !t ? "none" : r == IntelColour::kTaken ? "set" : "not taken",
		       v[0], v[1], v[2], through ? "in use" : "passed by");
	}
	return r;
}
PanelIO intelPanelIO(FBHW *h) { return PanelIO{h, ioRd, ioWr}; }

void intelStop(FBHW *h)
{
	if (h->hwCursor) {
		intelCursorState(h, 0, 0, false);
		ggttUnbindCursor(h);
		h->hwCursor = false;
	}
	OSSafeReleaseNULL(h->curBuf);
	Intel *in = I(h);
	if (!in) return;
	ChipLock c(h);
	if (!in->flipLock) return;
	// the pipe's thread may still come: from here on it finds no screens
	FlipPlane p = plane(h);
	IOLockLock(in->flipLock);
	flipHome(&in->flip, &p, planeRuns(h));
	const int n = in->flip.n;
	in->flip.n = 0;
	in->stopped = true;
	IOLockUnlock(in->flipLock);
	if (n) {
		IOSleep(50);                               // three blanks: the chip has left our screens
		for (int i = 0; i < n; i++) {
			ggttUnbind(h, in->flip.addr[i], (uint32_t)(in->flipBytes / 4096), SCREEN_GUARD);
			OSSafeReleaseNULL(in->flipMem[i]);
		}
	}
	if (in->setsModes) {
		idIrqDisable(&in->d);
		if (in->ours && idRestoreFirmware(&in->d)) showing(h, false, in->fwMode, in->fwStride);
	}
	else if (in->d.g9.armed && !in->d.on) idSetPower(&in->d, true);                  // Gen9: whoever draws next expects a picture
	// memory the pipe may still read stays
	if (in->fb && (!in->ours || !in->d.on)) {
		ggttUnbind(h, in->fbGGTT, (uint32_t)(in->fbBytes / 4096), SCREEN_GUARD);
		OSSafeReleaseNULL(in->fb);
	}
}

void intelFree(FBHW *h)
{
	if (I(h) && I(h)->lead == I(h)) freeState(I(h));
	h->intel = nullptr;
}
