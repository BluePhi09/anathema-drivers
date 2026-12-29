// SPDX-License-Identifier: MIT
// hw_amd.cpp: the picture the firmware left running on an AMD laptop's panel (DCN 2.1), and the display pipe's frames on it. The registers are
// in adisp.cpp, which frame goes where in apanel.h. No mode sets: a panel that is dark when this starts is left to IONDRV.
#include "hw.h"
#include "apanel.h"
#include "flip.h"
#include "AnaScanout.h"
#include "../shared/radeon_desk.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>

enum : uint32_t { kDcnSeg2 = 0x34c0, kVramBase = 0x34c0 + 0x493, kVramTop = 0x34c0 + 0x494 };       // DCN_VM_FB_LOCATION_BASE, _TOP: 16 MB units
static const uint32_t kLine = 8192 * 4;

struct Amd {
	APanel p;
	IOLock *lock;
	IOMemoryMap *homeMap, *scrMap;                  // write combined
	IOBufferMemoryDescriptor *wire;                 // the accelerator family wants pages it can wire, and copies frames there that we don't take (amdFlipPush)
	uint32_t *line;
	bool stopped, tried;                            // tried: there are no screens to be had, said once
	bool away;                                      // the card was given up, and amdLook has seen it
	uint64_t backNS;                                // when a card that was given up was asked last
	uint64_t said, softNS;                          // softNS: when WindowServer said that software draws now
	uint32_t row, from, to;                         // the copy into the screen shown (amdLook)
	IOService *engine;                              // AnathemaRadeon, whose copy engine takes the frames to the screens
	uint64_t engineNS;                              // not asked again before then
	struct { uint64_t frames, engine, waitNS, copyNS, worstNS, saidNS, said; } n;   // kFlipsKey
	bool dark, due;                                 // the screen is to be off; due: the chip gave no sense when it was to go off or on, amdLook does the rest
	uint64_t dueNS;
};
static const uint64_t kDueNS = 500000000;        // the lamp is tried again this much later
static Amd *A(FBHW *h) { return (Amd *)h->amd; }

#ifndef AMD_REG                                         // the test on the pretend chip has registers that are no memory
#define AMD_REG(h, r) (*(volatile uint32_t *)((h)->mmio + (uint64_t)(r) * 4))
#endif
static uint32_t rd(void *c, uint32_t r)
{
	FBHW *h = (FBHW *)c;
	return (uint64_t)r * 4 + 4 <= h->mmioLen ? (uint32_t)AMD_REG(h, r) : 0xffffffffu;
}
static void wr(void *c, uint32_t r, uint32_t v)
{
	FBHW *h = (FBHW *)c;
	if ((uint64_t)r * 4 + 4 <= h->mmioLen) AMD_REG(h, r) = v;
}
static void wait(void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }
static uint64_t nowNS() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
static const uint64_t kLateFrameNS = 500000000, kLookNS = 5000000, kBackNS = 1000000000;
static const char kFlipsKey[] = "AnathemaRadeonFlips";  // how the frames got to the screens, for whoever asks why drawing is slow
static uint64_t nowUs(void *) { return nowNS() / 1000; }

static IOMemoryMap *window(FBHW *h, uint64_t off, uint64_t len)
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withAddressRange(h->apertureBase + off, len, kIODirectionInOut, TASK_NULL);
	IOMemoryMap *m = d ? d->map(kIOMapWriteCombineCache) : nullptr;
	OSSafeReleaseNULL(d);
	return m;
}

bool amdProbe(FBHW *h)
{
	IODeviceMemory *vram = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	h->mmioMap = h->pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
	if (!vram || !h->mmioMap) { FB_LOG("radeon: no memory or register window"); return false; }
	h->mmio = (volatile uint8_t *)h->mmioMap->getVirtualAddress();
	h->mmioLen = h->mmioMap->getLength();
	h->apertureBase = vram->getPhysicalAddress();
	h->apertureLen = vram->getLength();
	if (!(h->amd = IONewZero(Amd, 1))) return false;
	Amd *a = A(h);
	ADisp &d = a->p.d;
	if (!(a->lock = IOLockAlloc()) || !(a->line = (uint32_t *)IOMalloc(kLine))) return false;
	d.io = {h, rd, wr, wait};
	d.base = kDcnSeg2;
	ADResult r = adTakeOver(&d);
	for (int i = 0; i < 3 && r == kADOk && (r = adMeasure(&d, nowUs)) == kADStuck && i < 2; i++) r = kADOk;
	if (r != kADOk) { FB_LOG("radeon: no picture of the firmware's to take over (%d)", r); return false; }
	uint32_t lo = rd(h, kVramBase), hi = rd(h, kVramTop);
	for (int i = 0; i < 8 && (lo != rd(h, kVramBase) || hi != rd(h, kVramTop)); i++) lo = rd(h, kVramBase), hi = rd(h, kVramTop);
	const uint64_t base = (uint64_t)(lo & 0xffffff) << 24, bytes = (uint64_t)d.strideBytes * d.mode.srcH;
	if (lo == 0xffffffffu || hi == 0xffffffffu || !(hi & 0xffffff) || d.fwAddr - base > h->apertureLen ||
	    bytes > h->apertureLen - (d.fwAddr - base) || d.mode.srcW * 4 > kLine) {
		FB_LOG("radeon: the picture at 0x%llx is not in the window (memory 0x%x to 0x%x, window %llu)", d.fwAddr, lo, hi, h->apertureLen);
		return false;
	}
	h->surfOffset = d.fwAddr - base;
	h->surfMax = bytes;
	h->stride = d.strideBytes;
	h->pipe = d.pipe;
	h->native = d.mode;
	apInit(&a->p, base);
	FB_LOG("radeon: pipe %d, %ux%u, %u kHz (counted: %u), row %u, picture at 0x%llx of the window", d.pipe, d.mode.srcW, d.mode.srcH, d.mode.pclkKHz, d.measuredKHz, h->stride, h->surfOffset);
	return true;
}

bool amdStart(FBHW *h)
{
	h->modes[0] = h->native;
	h->modeCount = 1;
	h->curMode = 0;
	return true;
}

// lock held. The screens AnathemaRadeon set aside, as long as it says they are there
static bool screens(FBHW *h)
{
	Amd *a = A(h);
	OSData *o = OSDynamicCast(OSData, h->pci->getProperty(kRadeonScreensKey));
	if (a->stopped || !o || o->getLength() != sizeof(RadeonScreens)) return false;
	if (a->p.n) return true;
	if (a->tried) return false;
	a->tried = true;
	RadeonScreens s;
	memcpy(&s, o->getBytesNoCopy(), sizeof s);
	if (!a->homeMap) a->homeMap = window(h, h->surfOffset, h->surfMax);
	if (s.version != kRadeonScreensVersion || s.n != 3 || !a->homeMap || !apScreens(&a->p, s.off, s.room, h->surfMax, h->apertureLen)) {
		FB_LOG("radeon: no room for the display pipe's screens (%u of %llu at 0x%llx)", s.n, s.room, s.off);
		return false;
	}
	if (!(a->scrMap = window(h, s.off, 3 * s.room))) { a->p.n = 0; FB_LOG("radeon: the screens can't be mapped"); return false; }
	FB_LOG("radeon: 3 screens of %llu KB for the display pipe at 0x%llx", h->surfMax >> 10, s.off);
	return true;
}

static uint8_t *at(FBHW *h, uint32_t off)
{
	Amd *a = A(h);
	return off == a->p.home ? (uint8_t *)a->homeMap->getVirtualAddress() : (uint8_t *)a->scrMap->getVirtualAddress() + (off - a->p.scr[0]);
}

struct Surface { IOMemoryDescriptor *md; uint64_t base; };
static bool readSurface(void *c, uint64_t from, void *to, uint32_t n) { Surface *s = (Surface *)c; return s->md->readBytes(s->base + from, to, n) == n; }

// lock held. A whole frame by the card's copy engine; false: the processor copies it. The processor reads a surface that is write combined
// far slower than the engine does.
static bool engineCopy(FBHW *h, const AnaScanoutFrame *f, uint32_t to)
{
	Amd *a = A(h);
	const FBMode *m = &h->modes[0];
	if (to == a->p.home || f->stride != h->stride || f->w != m->srcW || f->h != m->srcH || nowNS() < a->engineNS) return false;
	if (!a->engine) {
		OSIterator *it = h->pci->getClientIterator();
		while (OSObject *o = it ? it->getNextObject() : nullptr)
			if (o->metaCast("AnathemaRadeon")) { a->engine = (IOService *)o; o->retain(); break; }
		OSSafeReleaseNULL(it);
	}
	const OSSymbol *call = a->engine ? OSSymbol::withCString("AnathemaRadeonPresent") : nullptr;
	const IOReturn r = call ? a->engine->callPlatformFunction(call, true, f->md, (void *)f->mdOffset,
	                              (void *)((uint64_t)to << 32 | f->stride), (void *)((uint64_t)f->h << 32 | f->w)) : kIOReturnNotReady;
	OSSafeReleaseNULL(call);
	if (r != kIOReturnSuccess) a->engineNS = nowNS() + kBackNS;     // asking costs time too
	return r == kIOReturnSuccess;
}

static APDone look(Amd *a)       // lock held
{
	const uint64_t frame = a->p.seq;
	const bool home = a->p.front < 0;
	const APDone d = apLook(&a->p, nowNS());
	if (d != kAPStuck) return d;
	ADState s;
	const bool known = adState(&a->p.d, &s) == kADOk;
	if (home) FB_LOG("radeon: the way back to the firmware's screen never came: software's picture is copied into the one shown");
	else FB_LOG("radeon: frame %llu never came on the screen (%d. time, %d count): frames are drawn into the picture shown (0x%llx, panel's frame %u)", frame,
	            a->p.gaveUps, a->p.gaveUp, known ? s.inUse : 0ull, known ? s.frame : 0u);
	return d;
}

// lock held, screens there. A frame on its way to the panel; false: the surface can't be read
static bool put(FBHW *h, const FlipSource *from, uint32_t stride, uint32_t w, uint32_t rows, int format, uint64_t *seq,
                const AnaScanoutFrame *f = nullptr)
{
	Amd *a = A(h);
	uint32_t to;
	const uint64_t t0 = nowNS();
	*seq = 0;
	// The frame before, or the way home, comes first. The others may have the lock meanwhile; it ends when that is given up
	while (look(a) == kAPWait && !a->p.stuck) {
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
	// a last frame that comes after software took over would hide everything software draws from then on
	if (a->stopped || (a->softNS && nowNS() - a->softNS < kLateFrameNS)) return true;
	apAgain(&a->p, nowNS());
	const uint64_t t1 = nowNS();
	bool engine = false;
	// a card that is gone takes frames and shows none: nothing waits for it
	for (int i = 0; i < 2 && (apTarget(&a->p, &to) || apSpare(&a->p, &to)); i++) {
		bool busy;
		engine = f && format == 1 && !a->p.d.dead && engineCopy(h, f, to);   // no order to a card that gives no sense
		if (!engine && !flipCopy(at(h, to), h->stride, h->modes[0].srcW, h->modes[0].srcH, from, stride, w, rows, format, a->line)) return false;
		__asm__ volatile("sfence" ::: "memory");
		*seq = apShow(&a->p, to, nowNS(), &busy);
		if (!busy) break;
	}
	const uint64_t copy = nowNS() - t1;
	a->n.frames++;
	a->n.engine += engine;
	a->n.waitNS += t1 - t0;
	a->n.copyNS += copy;
	if (copy > a->n.worstNS) a->n.worstNS = copy;
	return true;
}

IOReturn amdFlipShow(FBHW *h, AnaScanoutFrame *f)
{
	Amd *a = A(h);
	const int format = flipFormat(f->format);
	if (!format || f->addressFormat || f->compression || !f->md || f->md->prepare(kIODirectionOut) != kIOReturnSuccess) return kIOReturnUnsupported;
	IOReturn r = kIOReturnUnsupported;
	IOLockLock(a->lock);
	if (f->mdOffset < f->md->getLength() && screens(h)) {
		Surface src = {f->md, f->mdOffset};
		const FlipSource from = {&src, readSurface, f->md->getLength() - f->mdOffset};
		if (put(h, &from, f->stride, f->w, f->h, format, &f->seq, f)) r = kIOReturnSuccess;
	}
	IOLockUnlock(a->lock);
	f->md->complete(kIODirectionOut);
	return r;
}

// The display pipe copied a frame we didn't take into amdFlipMemory's
void amdFlipPush(FBHW *h)
{
	Amd *a = A(h);
	uint64_t seq;
	IOLockLock(a->lock);
	if (screens(h) && a->wire) {
		Surface src = {a->wire, 0};
		const FlipSource from = {&src, readSurface, a->wire->getLength()};
		put(h, &from, h->stride, h->modes[0].srcW, h->modes[0].srcH, 1, &seq);
	}
	IOLockUnlock(a->lock);
}

bool amdFlipDone(FBHW *h, uint64_t seq)
{
	Amd *a = A(h);
	if (!seq) return true;
	IOLockLock(a->lock);
	const bool wait = look(a) == kAPWait && seq == a->p.seq && a->p.front >= 0;
	const bool say = !wait && a->p.shown == seq && (seq == 1 || seq % 3600 == 0) && a->said != seq;
	if (say) a->said = seq;
	IOLockUnlock(a->lock);
	if (say) FB_LOG("radeon: %llu frames of the display pipe shown", seq);
	return !wait;
}

void amdFlipHome(FBHW *h)
{
	Amd *a = A(h);
	if (!a || !a->lock) return;
	IOLockLock(a->lock);
	if (!a->stopped) apHome(&a->p, nowNS());
	// asked for once the frame under way is there (or given up): after a stop nobody else would do it
	while (!a->stopped && a->p.homeNext && look(a) == kAPWait && a->p.homeNext) {
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
	IOLockUnlock(a->lock);
}

// WindowServer says who draws from now on
void amdFlipServer(FBHW *h, bool gpu)
{
	Amd *a = A(h);
	if (!a || !a->lock) return;
	IOLockLock(a->lock);
	a->softNS = gpu ? 0 : nowNS();
	IOLockUnlock(a->lock);
	if (!gpu) amdFlipHome(h);
}

static bool goDark(FBHW *h)      // lock held; then wait for the black picture
{
	Amd *a = A(h);
	uint32_t to;
	screens(h);
	if (!apDark(&a->p, &to)) return false;
	if (apBlack(&a->p, to)) memset(at(h, to), 0, h->surfMax);
	__asm__ volatile("sfence" ::: "memory");
	return apOff(&a->p, to, nowNS());
}

// Every so many ms (the answer): did the last flip come through, and if none does any more, the newest picture into the screen that is shown.
// 5 ms at a time: the processor reads that memory slowly
uint32_t amdLook(FBHW *h)
{
	Amd *a = A(h);
	uint32_t ms = 200, from, to;
	IOLockLock(a->lock);
	// first after as long as any flip gets: the one under way when the card fell silent may still be waiting in it
	if (a->p.d.dead && !a->away) a->backNS = nowNS() - kBackNS + kAPGiveUpNS;
	a->away = a->p.d.dead;
	if (!a->stopped && a->p.d.dead && nowNS() - a->backNS >= kBackNS) {
		a->backNS = nowNS();
		if (apBack(&a->p, a->backNS)) {
			FB_LOG("radeon: the card answers again: the picture goes on");
			a->due = true;                  // the screen went off or on meanwhile, or half of it was done when the card fell silent
		}
	}
	// a chip that takes no flip shows the last picture, dark only by its lamp: black as soon as it takes one (apAgain says when to try)
	const bool bright = a->dark && a->p.off && a->p.stuck && a->p.n;
	if (!a->stopped && (a->due || bright) && !a->p.d.dead && (!a->p.going || a->p.stuck) && nowNS() - a->dueNS >= kDueNS) {
		a->dueNS = nowNS();
		apAgain(&a->p, a->dueNS);
		if (a->dark && (a->due || !a->p.stuck)) a->p.off = false;       // from the beginning
		const bool done = a->dark ? goDark(h) : adLamp(&a->p.d, true);
		if (a->due && done) FB_LOG("radeon: the display is %s after all", a->dark ? "asleep" : "on");
		a->due = !done;
	}
	if (!a->stopped) {
		look(a);
		if (a->p.going) ms = 10;
		if (a->homeMap && a->scrMap && apBehind(&a->p, &from, &to)) {
			ms = 10;
			if (from != a->from || to != a->to) { a->from = from; a->to = to; a->row = 0; }
			const uint32_t bytes = h->native.srcW * 4, rows = h->native.srcH;
			for (const uint64_t t0 = nowNS(); a->row < rows && nowNS() - t0 < kLookNS;)
				for (uint32_t i = 0; i < 16 && a->row < rows; i++, a->row++) {
					memcpy(a->line, at(h, from) + (uint64_t)a->row * h->stride, bytes);
					memcpy(at(h, to) + (uint64_t)a->row * h->stride, a->line, bytes);
				}
			__asm__ volatile("sfence" ::: "memory");
			if (a->row >= rows) { a->row = 0; apCopied(&a->p, to); }
		} else a->row = 0;
	}
	char text[160] = "";
	if (a->n.frames != a->n.said && nowNS() - a->n.saidNS >= kBackNS) {
		a->n.said = a->n.frames;
		a->n.saidNS = nowNS();
		snprintf(text, sizeof text, "frames %llu, by the copy engine %llu, us waited %llu, us copied %llu, longest %llu", a->n.frames, a->n.engine,
		         a->n.waitNS / 1000, a->n.copyNS / 1000, a->n.worstNS / 1000);
		a->n.worstNS = 0;
	}
	IOLockUnlock(a->lock);
	if (text[0]) h->pci->setProperty(kFlipsKey, text);
	return ms;
}

IOMemoryDescriptor *amdFlipMemory(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	if (screens(h) && !a->wire && (a->wire = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, round_page(h->surfMax), page_size)))
		memset(a->wire->getBytesNoCopy(), 0, a->wire->getLength());
	IOMemoryDescriptor *md = a->p.n ? a->wire : nullptr;
	IOLockUnlock(a->lock);
	return md;
}

static void settle(Amd *a)       // lock held, but not all the time: until the flip under way is there or given up
{
	while (!a->stopped && look(a) == kAPWait && !a->p.stuck) {
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
}

// Display sleep and back. What the firmware set stays as it is: timing, clocks, link, brightness
bool amdPower(FBHW *h, bool on)
{
	Amd *a = A(h);
	if (!a || !a->lock) return false;
	IOLockLock(a->lock);
	a->dark = !on;
	if (!a->stopped && a->p.off == on) settle(a);
	bool ok = !a->stopped && a->p.off == on;
	if (ok && on) {
		apOn(&a->p, nowNS());
		settle(a);                              // the lamp once the newest picture is there
		a->due = !adLamp(&a->p.d, true);
	} else if (ok) {
		a->due = !goDark(h);
		if ((ok = a->p.off)) settle(a);
	}
	a->dueNS = nowNS();
	ok = ok && !a->p.d.dead;
	IOLockUnlock(a->lock);
	return ok;
}

bool amdSleep(FBHW *h, bool dark)
{
	Amd *a = A(h);
	if (dark) {                                     // first, or the firmware's picture is seen on the way
		IOLockLock(a->lock);
		if (!a->stopped) adLamp(&a->p.d, false);
		IOLockUnlock(a->lock);
	}
	amdFlipHome(h);
	if (!dark) amdPower(h, true);                   // the lamp as the firmware had it
	IOLockLock(a->lock);
	if (dark) {
		a->dark = a->due = false;
		if (!a->stopped && a->p.off) {
			settle(a);
			apOn(&a->p, nowNS());
			settle(a);
		}
		dark = !a->stopped && adLamp(&a->p.d, false);
	}
	a->stopped = true;
	IOLockUnlock(a->lock);
	return dark;
}

// The picture is back only if the firmware lit the same one again
bool amdWake(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	// the PC's sleep was called off and the chip never lost its power: nobody else lights the lamp, whatever becomes of the picture
	const bool left = adLampLeft(&a->p.d);
	if (left) adLamp(&a->p.d, true);
	ADisp d = {};
	d.io = a->p.d.io;
	d.base = a->p.d.base;
	const bool ok = adTakeOver(&d) == kADOk && d.pipe == a->p.d.pipe && d.fwAddr == a->p.d.fwAddr && d.strideBytes == h->stride && d.mode.srcW == h->native.srcW && d.mode.srcH == h->native.srcH;
	if (ok) {
		d.mode = a->p.d.mode;
		if (left) d.fwLamp = a->p.d.fwLamp;
		a->p.d = d;
		a->due = left && !adLamp(&a->p.d, true);
		a->dueNS = nowNS();
		a->p.front = -1;
		a->p.stuck = a->p.homeNext = false;
		a->p.going = true;                      // the way home from before may still be under way: the chip takes one at a time
		apAsked(&a->p, nowNS());
		a->p.gaveUp = 0;                        // it starts afresh
		a->p.pauseNS = kAPRetryNS;
		a->p.newest = a->p.home;
	}
	a->stopped = !ok;
	IOLockUnlock(a->lock);
	return ok;
}

// The PC sleeps, but the chip keeps its power and its mode, and nobody turns the picture off for us: dark as for display sleep, then
// no register is touched until amdRise. false: the panel may still be lit
bool amdRest(FBHW *h)
{
	Amd *a = A(h);
	amdPower(h, false);
	IOLockLock(a->lock);
	const bool dark = a->p.off && !a->p.d.dead && !a->due;
	a->stopped = true;
	IOLockUnlock(a->lock);
	return dark;
}

// The chip counts as gone until it shows the picture it was left with. One that is late, or away for good, is asked again by amdLook
bool amdRise(FBHW *h, bool lit)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	a->stopped = false;
	a->dark = !lit;
	a->p.d.dead = a->away = true;
	a->backNS = nowNS();
	const bool there = apBack(&a->p, a->backNS);
	a->away = !there;
	if (!there) a->due = true;
	IOLockUnlock(a->lock);
	if (lit) amdPower(h, true);                     // also without the chip: apBack goes on from there
	IOLockLock(a->lock);
	const bool ok = there && !a->p.d.dead && !a->due;
	IOLockUnlock(a->lock);
	return ok;
}

void amdStop(FBHW *h) { if (h->amd) amdSleep(h); }

void amdFree(FBHW *h)
{
	Amd *a = A(h);
	if (!a) return;
	OSSafeReleaseNULL(a->homeMap);
	OSSafeReleaseNULL(a->scrMap);
	OSSafeReleaseNULL(a->wire);
	OSSafeReleaseNULL(a->engine);
	if (a->line) IOFree(a->line, kLine);
	if (a->lock) IOLockFree(a->lock);
	IODelete(a, Amd, 1);
	h->amd = nullptr;
}
