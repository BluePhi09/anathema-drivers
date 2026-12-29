// VMware's SVGA II card (15ad:0405), and QEMU's -vga vmware: a framebuffer in BAR1 whose changes are announced through a command ring in
// BAR2; registers through an index and a value port in BAR0. The card's rules are in svga_core.h (host test: svga_test.cpp).
#include "hw.h"
#include "svga_core.h"
#include "svga3d.h"
#include "edid_make.h"
#include "flip.h"
#include "AnaScanout.h"
#include "AnaBusyMarks.h"
#include "../shared/pci_back.h"
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>

#ifndef SVGA_TEST_PORTS          // hw_test.cpp plays the card behind them
static inline void out32(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p)); }
static inline uint32_t in32(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
#endif

struct SvgaPorts {
	uint16_t port;
	volatile uint32_t *fifo;
	uint32_t fifoBytes;
	uint32_t rd(uint32_t r) { out32(port, r); return in32((uint16_t)(port + 1)); }        // yes: the value port is 32 bits wide at +1
	void wr(uint32_t r, uint32_t v) { out32(port, r); out32((uint16_t)(port + 1), v); }
	void barrier() { __sync_synchronize(); }
	void wait() { IODelay(10); }
};

struct Svga {
	SvgaPorts io;
	SvgaCore<SvgaPorts> card;
	IOLock *lock;                  // the port pair, the ring and the shadow
	IOMemoryMap *vramMap;
	uint8_t *vram;
	uint32_t drawnW, drawnH;       // the size the picture in memory was drawn for
	uint32_t *shadow;
	uint64_t shadowBytes;
	bool wasOn, compare, watching; // the card was in its own mode at the start; compare with the shadow; the card watches by itself
	uint32_t asked;                // first of the three mode places for sizes asked for
	uint32_t last;                 // which of them was used last
	uint32_t again, resets;        // looks until a stuck ring is set up again, and how often it was without a long good time between
	uint32_t good;                 // looks since the last trouble
	uint32_t wakes;                // tries left for a card that did not come back after a sleep
	bool away;                     // said that it did not come back
	bool dark;                     // woke without the card: what its memory still shows is from before the screen was locked
	SvgaStats st;
	uint32_t *band;                // 16 rows of a display pipe frame on their way
	uint32_t bandW;
	IOBufferMemoryDescriptor *wire; // what the pipe copies into when show() declines a frame
	uint64_t frames, changed, frameNS, frameWorst;    // changed: of frames, those that differed from what the screen showed
	AnaPCIBack back;               // the card's config space as it was while it ran
	IOLock *markLock;              // the five below, and one frame at a time to the screen; taken before `lock`
	AnaBusyMarks marks;            // surfaces WindowServer's 3D work still draws into
	const void *server;            // WindowServer's task
	uint32_t late;                 // the surface whose frame the pipe asked for last, if its drawing was not done
	AnaScanoutFrame lateFrame;     // md retained: that frame, once it was shown; shown again when the drawing is done
	IOService *markService;
	Svga() : io(), card(io), lock(nullptr), vramMap(nullptr), vram(nullptr), drawnW(0), drawnH(0), shadow(nullptr), shadowBytes(0), wasOn(false), compare(false),
	         watching(false), asked(0), last(2), again(0), resets(0), good(0), wakes(0), away(false), dark(false), st(), band(nullptr), bandW(0), wire(nullptr), frames(0), frameNS(0), frameWorst(0), back(),
	         markLock(nullptr), marks(), server(nullptr), late(0), lateFrame(), markService(nullptr) {}
};

static Svga *S(FBHW *h) { return (Svga *)h->svga; }

static FBMode sizeMode(uint32_t w, uint32_t h)
{
	FBMode m = {};
	m.hActive = m.srcW = (uint16_t)w;
	m.vActive = m.srcH = (uint16_t)h;
	m.hBlank = (uint16_t)(w / 5); m.hSyncOff = (uint16_t)(w / 40); m.hSyncW = (uint16_t)(w / 20);
	m.vBlank = (uint16_t)(h / 25 + 3); m.vSyncOff = 3; m.vSyncW = 5;
	m.pclkKHz = (uint32_t)((uint64_t)(w + m.hBlank) * (h + m.vBlank) * 60 / 1000);
	return m;
}

bool svgaProbe(FBHW *h)
{
	const uint32_t bar = h->pci->configRead32(kIOPCIConfigBaseAddress0);
	if (!(bar & 1)) { FB_LOG("svga: BAR0 is not ports (0x%x)", bar); return false; }
	h->pci->setIOEnable(true);
	IOPhysicalAddress pa;
	if (!fbMapBar(h, kIOPCIConfigBaseAddress2, &h->mmioMap, &h->mmio, &pa, &h->mmioLen)) { FB_LOG("svga: no command ring BAR"); return false; }
	IODeviceMemory *vram = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
	if (!vram) { FB_LOG("svga: no picture memory BAR"); return false; }
	void *mem = IOMalloc(sizeof(Svga));
	if (!mem) return false;
	bzero(mem, sizeof(Svga));
	Svga *s = new (mem) Svga();
	h->svga = s;
	s->lock = IOLockAlloc();
	s->markLock = IOLockAlloc();
	s->io.port = (uint16_t)(bar & ~3u);
	s->io.fifo = (volatile uint32_t *)h->mmio;
	s->io.fifoBytes = (uint32_t)h->mmioLen;
	if (!s->lock || !s->card.probe()) { FB_LOG("svga: not a version 2 card"); return false; }
	h->apertureBase = vram->getPhysicalAddress();
	h->apertureLen = vram->getLength() < s->card.vram ? vram->getLength() : s->card.vram;
	h->surfOffset = 0;
	h->surfMax = h->apertureLen;
	s->card.vram = (uint32_t)h->apertureLen;
	// The size the console has now. A card in VGA mode (QEMU's firmware leaves it there) says nothing useful in its own registers.
	uint32_t w = 0, hh = 0;
	PE_Video v = {};
	const char *from = "a default";
	s->wasOn = s->io.rd(kSvgaRegEnable) & 1;
	if (IOService::getPlatform()->getConsoleInfo(&v) == kIOReturnSuccess && ((uint64_t)v.v_baseAddr & ~3ULL) == h->apertureBase &&
	    v.v_width < 0x10000 && v.v_height < 0x10000) {
		w = (uint32_t)v.v_width; hh = (uint32_t)v.v_height; from = "the boot screen";
	} else if (s->wasOn) {
		w = s->io.rd(kSvgaRegWidth); hh = s->io.rd(kSvgaRegHeight); from = "the card";
	}
	if (s->card.fits(w, hh)) { s->drawnW = w; s->drawnH = hh; }
	else { w = 1024; hh = 768; from = "a default"; }
	FB_LOG("svga: caps 0x%x, vram %llu MiB, ring %u KiB, largest %ux%u, %s; %ux%u from %s", s->card.caps, h->apertureLen >> 20,
	       s->io.rd(kSvgaRegMemSize) >> 10, s->io.rd(kSvgaRegMaxWidth), s->io.rd(kSvgaRegMaxHeight), s->wasOn ? "on" : "in VGA mode", w, hh, from);
	// what a 3D driver would have to work with (host-side memory in KiB); only said by cards that have it
	if (s->card.caps & 0x08000000u)
		FB_LOG("svga: 3d side: abilities 0x%x, largest object %u, objects %u, wanted %u, screen %u", s->card.caps >> 31 ? s->io.rd(59) : 0,
		       s->io.rd(57), s->io.rd(76), s->io.rd(51), s->io.rd(50));
	if (!s->card.fits(w, hh)) return false;
	h->native = sizeMode(w, hh);
	h->native.preferred = 1;
	h->stride = w * 4;
	return true;
}

// With the lock held. Without a shadow the card watches its memory itself, or gets the whole screen each time: slower, never black.
static bool setMode(FBHW *h, uint32_t idx)
{
	Svga *s = S(h);
	const FBMode &m = h->modes[idx];
	if (!s->card.setMode(m.srcW, m.srcH)) { FB_LOG("svga: mode %ux%u refused", m.srcW, m.srcH); return false; }
	h->stride = s->card.stride;
	h->curMode = idx;
	s->wakes = 0;
	s->away = false;
	// Rows of another width would stand there torn until WindowServer draws, and with the display dark it doesn't.
	// Waking up in the same size keeps the picture, unless the card missed the wake: the family could not write the locked screen's.
	if (s->vram && (s->dark || s->drawnW != m.srcW || s->drawnH != m.srcH)) bzero(s->vram, (size_t)m.srcW * m.srcH * 4);
	s->drawnW = m.srcW;
	s->drawnH = m.srcH;
	s->dark = false;
	const uint64_t need = s->compare ? (uint64_t)m.srcW * m.srcH * 4 : 0;
	if (need != s->shadowBytes) {
		if (s->shadow) IOFreePageable(s->shadow, s->shadowBytes);
		s->shadow = need ? (uint32_t *)IOMallocPageable(need, page_size) : nullptr;
		s->shadowBytes = s->shadow ? need : 0;
	}
	// everything goes out once: the shadow starts as the picture and the whole screen is announced
	s->watching = false;
	if (s->shadow) memcpy(s->shadow, s->vram, need);
	else s->watching = s->card.watch(true);
	s->card.update({0, 0, m.srcW, m.srcH});
	s->card.kick();
	return true;
}

// Comparing pays only where reading the picture memory is fast (it is RAM in QEMU; a card may map it uncached).
static bool readsFast(Svga *s)
{
	uint32_t buf[256], sum = 0;
	const uint32_t bytes = 1u << 20;
	const uint64_t t0 = mach_absolute_time();
	for (uint32_t o = 0; o < bytes; o += sizeof(buf)) { memcpy(buf, s->vram + o, sizeof(buf)); sum += buf[7]; }
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	const bool fast = ns < 2500000;                               // 400 MB/s
	FB_LOG("svga: picture memory reads at %llu MB/s (%x): %s", ns ? bytes * 1000ull / ns : 0, sum & 15, fast ? "compared for changes" : "not compared");
	return fast;
}

bool svgaStart(FBHW *h)
{
	Svga *s = S(h);
	h->modeCount = 0;
	h->modes[h->modeCount++] = h->native;
	addStdModes(h, h->native, false, s->io.rd(kSvgaRegMaxWidth), s->io.rd(kSvgaRegMaxHeight), h->surfMax);
	if (h->modeCount > FB_MAX_MODES - 2) h->modeCount = FB_MAX_MODES - 2;
	s->asked = h->modeCount;                                       // three places behind the list for sizes asked for at run time
	edidMake(h->edid, h->modes, h->modeCount);
	h->edidLen = 128;
	h->curMode = 0;
	s->vramMap = h->pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1, kIOMapWriteCombineCache);
	s->vram = s->vramMap && s->vramMap->getLength() >= h->surfMax ? (uint8_t *)s->vramMap->getVirtualAddress() : nullptr;
	IOLockLock(s->lock);
	s->compare = s->vram && h->surfMax >= 1u << 20 && readsFast(s);
	const bool ok = setMode(h, 0);
	if (!ok && !s->wasOn) s->card.off();                           // back to the firmware's picture for whoever takes the card then
	IOLockUnlock(s->lock);
	if (!ok) return false;
	anaPCIBack(&s->back, h->pci, kIOPCIConfigBaseAddress1, true);
	FB_LOG("svga: %u modes, updates %s", h->modeCount, s->shadow ? "by changed rectangles" : s->watching ? "by the card's own watch" : "of the whole screen");
	return true;
}

bool svgaSetMode(FBHW *h, uint32_t idx)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const uint32_t was = h->curMode;
	bool ok = setMode(h, idx);
	if (!ok) setMode(h, was);
	IOLockUnlock(s->lock);
	return ok;
}

// A size from outside (the VM's window). It becomes the default mode; neither the entry in use nor the one
// offered last is changed (WindowServer may be about to set it), hence three places in turn.
// Called with IOFramebuffer's gate held. false: the card can't, nothing changed.
bool svgaAskSize(FBHW *h, uint32_t w, uint32_t hh)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const bool ok = s->card.fits(w, hh);
	IOLockUnlock(s->lock);
	if (!ok) return false;
	for (uint32_t i = 0; i < h->modeCount; i++)
		if (h->modes[i].srcW == w && h->modes[i].srcH == hh) { h->defMode = i; return true; }
	uint32_t n = (s->last + 1) % 3;
	if (h->curMode == s->asked + n) n = (n + 1) % 3;
	const uint32_t i = s->asked + n;
	if (i >= FB_MAX_MODES) return false;
	for (; h->modeCount <= i; h->modeCount++) h->modes[h->modeCount] = sizeMode(w, hh);
	h->modes[i] = sizeMode(w, hh);
	s->last = n;
	h->defMode = i;
	return true;
}

// All ones: no card at these ports. Off: it was reset behind our back.
static bool lost(Svga *s) { const uint32_t on = s->io.rd(kSvgaRegEnable); return on == ~0u || !(on & 1); }

// Never while the machine goes to sleep or wakes the bus. A card that was away for a moment has no addresses any more, and after
// a wake that found no card IOPCIFamily does not write them back either, at this wake and every later one.
static bool wakeCard(FBHW *h)
{
	Svga *s = S(h);
	if (s->io.rd(kSvgaRegEnable) == ~0u && anaPCIBack(&s->back, h->pci, kIOPCIConfigBaseAddress1, false)) {
		if (s->back.command & 4) h->pci->setBusMasterEnable(true);     // no ring of ours lies in RAM: nothing to wait for
		FB_LOG("svga: the card had lost its addresses, written back");
	}
	const uint32_t vram = s->card.vram;
	const bool ok = s->card.probe() && s->card.vram >= vram;
	s->card.vram = vram;                                           // never more than what was mapped at the start
	return ok && setMode(h, h->curMode);
}

bool svgaWake(FBHW *h)
{
	h->pci->setMemoryEnable(true);
	h->pci->setIOEnable(true);
	Svga *s = S(h);
	IOLockLock(s->lock);
	const bool set = wakeCard(h);
	// macOS sets no mode after a wake, so without another try the picture stood still from here on
	s->wakes = set ? 0 : 10;
	s->dark = !set;
	s->again = set ? 0 : 60;
	IOLockUnlock(s->lock);
	return set;
}

bool svgaAnswers(FBHW *h)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const bool ok = s->io.rd(kSvgaRegEnable) != ~0u;
	IOLockUnlock(s->lock);
	return ok;
}

void svgaSleep(FBHW *h)
{
	Svga *s = S(h);
	s3dSleep(h);                   // while the card still answers
	IOLockLock(s->lock);
	s->card.up = false;            // no command until svgaWake has made a new ring
	s->again = s->wakes = 0;
	IOLockUnlock(s->lock);
}

// Looks until the next try: about 1 s, doubled each time up to a minute. Never the end: nobody else would bring the picture back.
static uint32_t pause(uint32_t tries) { return tries < 6 ? 60u << tries : 3600; }

// from the refresh timer
void svgaRefresh(FBHW *h, bool *sent)
{
	Svga *s = S(h);
	bool gone = false;
	IOLockLock(s->lock);
	// before the picture is compared: memory that is not on the bus takes seconds to read through in a VM, at every look
	if (s->card.up && lost(s)) {
		gone = true;
		s->card.up = false;
		s->wakes = 10;
		s->again = 60;
		s->good = 0;
		if (s->resets++ < 8) FB_LOG("svga: the card is gone or was reset, asked again every second");
	}
	if (!s->card.up && s->again && !--s->again) {
		if (!s->wakes) { if (!setMode(h, h->curMode)) s->again = pause(++s->resets); }
		else if (wakeCard(h)) { FB_LOG("svga: the card is back"); }
		else if (s->wakes > 1) { s->wakes--; s->again = 60; }
		else {
			if (!s->away) FB_LOG("svga: the card did not come back, still asked");
			s->away = true;
			// one port read while nothing answers there; a card that answers and refuses its mode costs more
			s->again = s->io.rd(kSvgaRegEnable) == ~0u ? 120 : 3600;
		}
	}
	if (s->card.up && !s->watching) {
		const uint64_t t0 = mach_absolute_time();
		SvgaRect r[16] = {{0, 0, s->card.width, s->card.height}};
		const uint32_t n = s->shadow ? svgaLook(s->vram, s->card.stride, s->shadow, s->card.width, s->card.height, r, 16, [](uint32_t) {}) : 1;
		bool ok = true;
		for (uint32_t i = 0; i < n && ok; i++) { ok = s->card.update(r[i]); s->st.rects++; s->st.pixels += (uint64_t)r[i].w * r[i].h; }
		if (n && ok) { s->card.kick(); s->st.frames++; *sent = true; }
		if (ok && s->resets && ++s->good >= 36000) s->resets = 0;      // about ten minutes
		if (!ok) {
			s->card.up = false;
			s->again = pause(s->resets);
			s->good = 0;
			if (s->resets++) s->card.watch(true);                 // until then, if it has a watch of its own
			if (s->resets <= 8) FB_LOG("svga: the card takes no more commands (%u. time), a new ring follows", s->resets);
		}
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		s->st.looks++;
		s->st.us += ns / 1000;
	}
	IOLockUnlock(s->lock);
	if (gone) s3dGone(h);
	s3dTend(h);
}

// ---- the display pipe: WindowServer's frame, drawn by the card, comes here as a surface's pages and goes the way software's picture goes.
// What is shown is always the picture memory, so there is no way back to software to get wrong: it draws on into the same place.
struct SvgaFrameSource {
	IOMemoryDescriptor *md;
	uint64_t at, len;
	uint32_t stride, w, h, dw;
	int format;
	bool operator()(uint32_t y, uint32_t *to) const
	{
		const uint32_t n = y >= h ? 0 : w < dw ? w : dw;
		if (n && md->readBytes(at + (uint64_t)y * stride, to, (uint64_t)n * 4) != (uint64_t)n * 4) return false;
		if (format == 2)
			for (uint32_t x = 0; x < n; x++) { const uint32_t v = to[x]; to[x] = 0xff000000u | (v >> 22 & 0xff) << 16 | (v >> 12 & 0xff) << 8 | (v >> 2 & 0xff); }
		if (n < dw) memset(to + n, 0, (dw - n) * 4);
		return true;
	}
};

// lock held. false: the frame can't be read, nothing or only its first rows are shown
static bool svgaPut(Svga *s, SvgaFrameSource &src)
{
	const uint32_t w = s->card.width, h = s->card.height;
	if (!s->vram || !src.w || !src.h || (uint64_t)src.w * 4 > src.stride || (uint64_t)src.stride * (src.h - 1) + (uint64_t)src.w * 4 > src.len) return false;
	if (!s->card.up) return true;           // a card that is gone takes frames and shows none: nothing waits for it
	if (s->bandW != w) {
		if (s->band) IOFree(s->band, (size_t)s->bandW * 16 * 4);
		s->band = (uint32_t *)IOMalloc((size_t)w * 16 * 4);
		s->bandW = s->band ? w : 0;
	}
	if (!s->band) return false;
	const uint64_t t0 = mach_absolute_time();
	src.dw = w;
	SvgaRect r[16];
	bool whole, ok = true;
	const uint32_t n = svgaFrame(src, s->vram, s->card.stride, s->shadow, w, h, s->band, r, 16, &whole);
	__asm__ volatile("sfence" ::: "memory");
	for (uint32_t i = 0; i < n && ok && !s->watching; i++) { ok = s->card.update(r[i]); s->st.rects++; s->st.pixels += (uint64_t)r[i].w * r[i].h; }
	if (n && !s->watching) s->card.kick();
	if (!ok) { s->card.up = false; s->again = 1; s->good = 0; s->resets++; }       // the next look makes a new ring and sends the whole screen
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	s->frames++;
	if (n) s->changed++;
	s->frameNS += ns;
	if (ns > s->frameWorst) s->frameWorst = ns;
	if (s->frames == 1 || s->frames % 3600 == 0)
		FB_LOG("svga: display pipe: %llu frames, %llu us each, worst %llu us", s->frames, s->frameNS / s->frames / 1000, s->frameWorst / 1000);
	return whole;
}

static IOReturn flipPut(Svga *s, const AnaScanoutFrame *f)
{
	const int format = flipFormat(f->format);
	if (!format || f->addressFormat || f->compression || !f->md || f->md->prepare(kIODirectionOut) != kIOReturnSuccess) return kIOReturnUnsupported;
	const uint64_t len = f->md->getLength();
	SvgaFrameSource src = { f->md, f->mdOffset, f->mdOffset < len ? len - f->mdOffset : 0, f->stride, f->w, f->h, 0, format };
	IOLockLock(s->lock);
	const bool ok = svgaPut(s, src);
	IOLockUnlock(s->lock);
	f->md->complete(kIODirectionOut);
	return ok ? kIOReturnSuccess : kIOReturnUnsupported;
}

IOReturn svgaFlipShow(FBHW *h, AnaScanoutFrame *f)
{
	Svga *s = S(h);
	IOLockLock(s->markLock);
	const IOReturn rc = flipPut(s, f);
	OSSafeReleaseNULL(s->lateFrame.md);
	if (s->late == f->sid && f->sid && rc == kIOReturnSuccess) { s->lateFrame = *f; f->md->retain(); }
	IOLockUnlock(s->markLock);
	return rc;
}

// ---- WindowServer's marks (AnaBusyMarks.h): its Metal reports a frame "scheduled" when it is handed to the card, and the display pipe
// waits for the card here. WindowServer waited itself before, twice a frame, and drew nothing meanwhile.
static uint64_t markStale()
{
	static uint64_t t;
	if (!t) nanoseconds_to_absolutetime(1000000000ull, &t);
	return t;
}

static IOReturn svgaMark(Svga *s, uint32_t sid, uint64_t seq, bool start)
{
	if (!seq) return kIOReturnBadArgument;
	IOReturn rc = kIOReturnSuccess;
	IOLockLock(s->markLock);
	if (start) {
		if (!s->marks.add(sid, seq, mach_absolute_time(), markStale())) rc = kIOReturnNoResources;
	} else {
		s->marks.remove(sid, seq);
		// the pipe holds a frame 250 ms at most, and a renderer on a busy PC takes longer: what it showed then was the
		// surface before the drawing, and nothing else would come to put that right
		uint64_t left = 0;
		if (s->lateFrame.md && s->lateFrame.sid == sid && !s->marks.busy(sid, &left, mach_absolute_time(), markStale())) {
			flipPut(s, &s->lateFrame);
			OSSafeReleaseNULL(s->lateFrame.md);
		}
	}
	IOLockUnlock(s->markLock);
	return rc;
}

bool svgaSurfaceBusy(FBHW *h, uint32_t sid, uint64_t *mark)
{
	Svga *s = S(h);
	if (!s || !s->markService) return false;
	IOLockLock(s->markLock);
	const bool b = s->marks.busy(sid, mark, mach_absolute_time(), markStale());
	s->late = b ? sid : 0;
	if (!b) OSSafeReleaseNULL(s->lateFrame.md);      // a newer frame, whole
	IOLockUnlock(s->markLock);
	return b;
}

static void marksFor(Svga *s, const void *task)
{
	IOLockLock(s->markLock);
	s->marks.reset();
	s->late = 0;
	OSSafeReleaseNULL(s->lateFrame.md);
	s->server = task;
	IOLockUnlock(s->markLock);
}

void svgaServer(FBHW *h, const void *task) { if (Svga *s = S(h)) marksFor(s, task); }

void svgaMarksPublish(IOService *fb, FBHW *h)
{
	Svga *s = S(h);
	uint32_t on = 1;
	if (!s || !h->svga3d || s->markService) return;
	PE_parse_boot_argn("ansvgamarks", &on, sizeof on);                     // 0: WindowServer waits for the card itself, as before (to compare)
	if (!on) return;
	s->markService = anaMarksPublish(fb, {s, [](void *c, const void *t) {
		Svga *v = (Svga *)c;
		IOLockLock(v->markLock);
		const bool is = t && t == v->server;
		IOLockUnlock(v->markLock);
		return is;
	}, [](void *c, uint32_t sid, uint64_t seq, bool start) -> int { return svgaMark((Svga *)c, sid, seq, start); }});
}

// Ordinary pages: the accelerator's family can't wire the card's own memory. Asked again after each mode set.
uint64_t svgaFrames(FBHW *h) { Svga *s = S(h); return s ? s->frames : 0; }
uint64_t svgaFramesChanged(FBHW *h) { Svga *s = S(h); return s ? s->changed : 0; }

IOMemoryDescriptor *svgaFlipMemory(FBHW *h)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const uint64_t need = round_page((uint64_t)s->card.stride * s->card.height);
	if (need && (!s->wire || s->wire->getLength() != need)) {
		OSSafeReleaseNULL(s->wire);
		if ((s->wire = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, need, page_size))) memset(s->wire->getBytesNoCopy(), 0, need);
	}
	IOMemoryDescriptor *md = s->wire;
	IOLockUnlock(s->lock);
	return md;
}

// the pipe copied a frame we didn't take into svgaFlipMemory's
void svgaFlipPush(FBHW *h)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	if (s->wire) {
		SvgaFrameSource src = { s->wire, 0, s->wire->getLength(), s->card.stride, s->card.width, s->card.height, 0, 1 };
		svgaPut(s, src);
	}
	IOLockUnlock(s->lock);
}

// ---- for the 3D side (svga3d.cpp); its commands do not go through the ring
uint32_t svgaReg(FBHW *h, uint32_t reg)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const uint32_t v = s->io.rd(reg);
	IOLockUnlock(s->lock);
	return v;
}

void svgaSetReg(FBHW *h, uint32_t reg, uint32_t v)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	s->io.wr(reg, v);
	IOLockUnlock(s->lock);
}

uint32_t svgaDevCap(FBHW *h, uint32_t i)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	s->io.wr(52, i);               // SVGA_REG_DEV_CAP: the number goes in, the value comes out
	const uint32_t v = s->io.rd(52);
	IOLockUnlock(s->lock);
	return v;
}

void svgaCommand(FBHW *h, uint64_t v)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	s->io.barrier();
	s->io.wr(49, (uint32_t)(v >> 32));     // SVGA_REG_COMMAND_HIGH, then _LOW starts it
	s->io.wr(48, (uint32_t)v);
	IOLockUnlock(s->lock);
}

uint32_t svgaFence(FBHW *h) { return S(h)->io.fifo[6]; }       // SVGA_FIFO_FENCE, in front of the ring's commands

bool svgaReset(FBHW *h)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const bool was = s->card.up;
	s->card.off();
	const uint32_t on = s->io.rd(kSvgaRegEnable);
	const bool off = on == ~0u || !(on & 1);
	FB_LOG("svga: switched off and on for the 3D side: %s", on == ~0u ? "no card there" : off ? "done" : "it stays on");
	if (was && !setMode(h, h->curMode)) { s->wakes = 10; s->again = 60; }
	IOLockUnlock(s->lock);
	return off;
}

// Who looks for changes: the card by itself (it has to be able to), or we by comparing. While running, for measuring one against the other.
bool svgaOwnWatch(FBHW *h, bool on)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	const bool ok = s->card.up && (s->card.caps & kSvgaCapTraces);
	if (ok) {
		s->compare = !on;
		setMode(h, h->curMode);
	}
	IOLockUnlock(s->lock);
	return ok;
}

void svgaStats(FBHW *h, SvgaStats *st)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	*st = s->st;
	IOLockUnlock(s->lock);
}

// The picture stays: whoever comes next finds a card that watches its memory by itself, or one in VGA mode as the firmware left it.
void svgaStop(FBHW *h)
{
	Svga *s = S(h);
	if (!s) return;
	if (IOService *m = s->markService) { s->markService = nullptr; m->terminate(kIOServiceSynchronous); m->release(); }
	marksFor(s, nullptr);
	s3dUnpublish(h);
	IOLockLock(s->lock);
	if (!s->card.watch(true) && !s->wasOn) s->card.off();
	s->card.up = false;
	s->again = 0;
	IOLockUnlock(s->lock);
}

void svgaFree(FBHW *h)
{
	Svga *s = S(h);
	if (!s) return;
	h->svga = nullptr;
	if (s->shadow) IOFreePageable(s->shadow, s->shadowBytes);
	if (s->band) IOFree(s->band, (size_t)s->bandW * 16 * 4);
	OSSafeReleaseNULL(s->wire);
	if (s->vramMap) s->vramMap->release();
	if (s->lock) IOLockFree(s->lock);
	if (s->markLock) IOLockFree(s->markLock);
	IOFree(s, sizeof(Svga));
}
