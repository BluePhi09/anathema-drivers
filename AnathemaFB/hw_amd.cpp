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
	IOBufferMemoryDescriptor *wire;                 // the accelerator family wants pages it can wire; nothing is drawn there
	uint32_t *line;
	bool stopped, tried;                            // tried: there are no screens to be had, said once
	uint64_t said;
};
static Amd *A(FBHW *h) { return (Amd *)h->amd; }

static uint32_t rd(void *c, uint32_t r)
{
	FBHW *h = (FBHW *)c;
	return (uint64_t)r * 4 + 4 <= h->mmioLen ? *(volatile uint32_t *)(h->mmio + (uint64_t)r * 4) : 0xffffffffu;
}
static void wr(void *c, uint32_t r, uint32_t v)
{
	FBHW *h = (FBHW *)c;
	if ((uint64_t)r * 4 + 4 <= h->mmioLen) *(volatile uint32_t *)(h->mmio + (uint64_t)r * 4) = v;
}
static void wait(void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }
static uint64_t nowNS() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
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
	if (r == kADOk) r = adMeasure(&d, nowUs);
	if (r != kADOk) { FB_LOG("radeon: no picture of the firmware's to take over (%d)", r); return false; }
	const uint32_t lo = rd(h, kVramBase), hi = rd(h, kVramTop);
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
	FB_LOG("radeon: pipe %d, %ux%u, %u kHz, row %u, picture at 0x%llx of the window", d.pipe, d.mode.srcW, d.mode.srcH, d.mode.pclkKHz, h->stride, h->surfOffset);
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
	if (a->tried || a->p.stuck) return false;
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

IOReturn amdFlipShow(FBHW *h, AnaScanoutFrame *f)
{
	Amd *a = A(h);
	const int format = flipFormat(f->format);
	if (!format || f->addressFormat || f->compression || !f->md || f->md->prepare(kIODirectionOut) != kIOReturnSuccess) return kIOReturnUnsupported;
	IOReturn r = kIOReturnUnsupported;
	uint32_t to = 0;
	bool busy = false;
	IOLockLock(a->lock);
	if (f->mdOffset < f->md->getLength() && (screens(h) || (a->p.stuck && a->homeMap))) {
		for (int i = 0; a->p.front >= 0 && i < 120 && apDone(&a->p, a->p.seq, nowNS()) == kAPWait; i++) IOSleep(1);
		const FBMode &m = h->modes[0];
		Surface src = {f->md, f->mdOffset};
		const FlipSource from = {&src, readSurface, f->md->getLength() - f->mdOffset};
		// a card that is gone takes frames and shows none: nothing waits for it
		if (!apTarget(&a->p, &to)) { f->seq = 0; r = kIOReturnSuccess; }
		else if (flipCopy(at(h, to), h->stride, m.srcW, m.srcH, &from, f->stride, f->w, f->h, format, a->line)) {
			__asm__ volatile("sfence" ::: "memory");
			f->seq = apShow(&a->p, to, nowNS(), &busy);
			r = kIOReturnSuccess;
		}
	}
	IOLockUnlock(a->lock);
	f->md->complete(kIODirectionOut);
	return r;
}

bool amdFlipDone(FBHW *h, uint64_t seq)
{
	Amd *a = A(h);
	if (!seq) return true;
	IOLockLock(a->lock);
	const int was = a->p.front;
	const APDone d = apDone(&a->p, seq, nowNS());
	uint32_t to;
	if (d == kAPStuck) {
		FB_LOG("radeon: frame %llu never came on the screen: no more flips, frames are drawn into the picture shown", seq);
		// that frame, drawn where the chip looks: it may be the last one for a while
		if (apTarget(&a->p, &to) && to != a->p.scr[was])
			for (uint32_t y = 0; y < h->native.srcH; y++) {
				memcpy(a->line, at(h, a->p.scr[was]) + (uint64_t)y * h->stride, h->native.srcW * 4);
				memcpy(at(h, to) + (uint64_t)y * h->stride, a->line, h->native.srcW * 4);
			}
	}
	const bool say = d == kAPDone && a->p.shown == seq && (seq == 1 || seq % 3600 == 0) && a->said != seq;
	if (say) a->said = seq;
	IOLockUnlock(a->lock);
	if (say) FB_LOG("radeon: %llu frames of the display pipe shown", seq);
	return d != kAPWait;
}

void amdFlipHome(FBHW *h)
{
	Amd *a = A(h);
	if (!a || !a->lock) return;
	IOLockLock(a->lock);
	if (!a->stopped) apHome(&a->p);
	IOLockUnlock(a->lock);
}

IOMemoryDescriptor *amdFlipMemory(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	if (screens(h) && !a->wire) a->wire = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, round_page(h->surfMax), page_size);
	IOMemoryDescriptor *md = a->p.n ? a->wire : nullptr;
	IOLockUnlock(a->lock);
	return md;
}

void amdSleep(FBHW *h)
{
	amdFlipHome(h);
	IOLockLock(A(h)->lock);
	A(h)->stopped = true;
	IOLockUnlock(A(h)->lock);
}

// The picture is back only if the firmware lit the same one again
bool amdWake(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	ADisp d = {};
	d.io = a->p.d.io;
	d.base = a->p.d.base;
	const bool ok = adTakeOver(&d) == kADOk && d.pipe == a->p.d.pipe && d.fwAddr == a->p.d.fwAddr && d.strideBytes == h->stride && d.mode.srcW == h->native.srcW && d.mode.srcH == h->native.srcH;
	if (ok) { d.mode = a->p.d.mode; a->p.d = d; a->p.front = -1; }
	a->stopped = !ok;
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
	if (a->line) IOFree(a->line, kLine);
	if (a->lock) IOLockFree(a->lock);
	IODelete(a, Amd, 1);
	h->amd = nullptr;
}
