// VMware's SVGA II card (15ad:0405), and QEMU's -vga vmware: a framebuffer in BAR1 whose changes are announced through a command ring in
// BAR2; registers through an index and a value port in BAR0. The card's rules are in svga_core.h (host test: svga_test.cpp).
#include "hw.h"
#include "svga_core.h"
#include <IOKit/IOLocks.h>

static inline void out32(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p)); }
static inline uint32_t in32(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }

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
	const uint8_t *vram;
	uint32_t *shadow;
	uint64_t shadowBytes;
	uint64_t frames, rects, pixels;
	Svga() : io(), card(io), lock(nullptr), vramMap(nullptr), vram(nullptr), shadow(nullptr), shadowBytes(0), frames(0), rects(0), pixels(0) {}
};

static Svga *S(FBHW *h) { return (Svga *)h->svga; }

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
	s->io.port = (uint16_t)(bar & ~3u);
	s->io.fifo = (volatile uint32_t *)h->mmio;
	s->io.fifoBytes = (uint32_t)h->mmioLen;
	if (!s->lock || !s->card.probe()) { FB_LOG("svga: not a version 2 card"); return false; }
	h->apertureBase = vram->getPhysicalAddress();
	h->apertureLen = vram->getLength() < s->card.vram ? vram->getLength() : s->card.vram;
	h->surfOffset = 0;
	h->surfMax = h->apertureLen;
	FBMode m = {};
	m.hActive = m.srcW = (uint16_t)s->io.rd(kSvgaRegWidth);
	m.vActive = m.srcH = (uint16_t)s->io.rd(kSvgaRegHeight);
	m.preferred = 1;
	const uint32_t bpp = s->io.rd(kSvgaRegBpp), stride = s->io.rd(kSvgaRegStride), off = s->io.rd(kSvgaRegFBOffset);
	FB_LOG("svga: caps 0x%x, vram %llu MiB, ring %u KiB, largest %ux%u, firmware mode %ux%u bpp %u stride %u offset %u", s->card.caps,
	       h->apertureLen >> 20, s->io.rd(kSvgaRegMemSize) >> 10, s->io.rd(kSvgaRegMaxWidth), s->io.rd(kSvgaRegMaxHeight), m.srcW, m.srcH, bpp, stride, off);
	if (!(s->io.rd(kSvgaRegEnable) & 1) || bpp != 32 || off || !s->card.fits(m.srcW, m.srcH) || stride != m.srcW * 4u) return false;
	m.hBlank = (uint16_t)(m.srcW / 5); m.vBlank = (uint16_t)(m.srcH / 25 + 3);
	m.pclkKHz = (uint32_t)((uint64_t)(m.srcW + m.hBlank) * (m.srcH + m.vBlank) * 60 / 1000);
	h->native = m;
	h->stride = stride;
	return true;
}

// With the lock held. Without a ring or a shadow the card watches the memory itself (traces), as the firmware left it: slower, never black.
static bool setMode(FBHW *h, uint32_t idx)
{
	Svga *s = S(h);
	const FBMode &m = h->modes[idx];
	if (!s->card.setMode(m.srcW, m.srcH) || s->card.stride != m.srcW * 4u) { FB_LOG("svga: mode %ux%u refused", m.srcW, m.srcH); return false; }
	h->stride = s->card.stride;
	h->curMode = idx;
	const uint64_t need = (uint64_t)m.srcW * m.srcH * 4;
	if (need != s->shadowBytes) {
		if (s->shadow) IOFreePageable(s->shadow, s->shadowBytes);
		s->shadow = (uint32_t *)IOMallocPageable(need, page_size);
		s->shadowBytes = s->shadow ? need : 0;
	}
	if (!s->shadow || !s->vram) { s->io.wr(kSvgaRegTraces, 1); return true; }
	// everything goes out once: the shadow starts as the picture and the whole screen is announced
	for (uint32_t y = 0; y < m.srcH; y++) memcpy(s->shadow + (uint64_t)y * m.srcW, s->vram + (uint64_t)y * h->stride, m.srcW * 4);
	s->card.update({0, 0, m.srcW, m.srcH});
	s->card.kick();
	return true;
}

bool svgaStart(FBHW *h)
{
	Svga *s = S(h);
	h->modeCount = 0;
	h->modes[h->modeCount++] = h->native;
	addStdModes(h, h->native, false, s->io.rd(kSvgaRegMaxWidth), s->io.rd(kSvgaRegMaxHeight), h->surfMax);
	h->curMode = 0;
	s->vramMap = h->pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
	s->vram = s->vramMap ? (const uint8_t *)s->vramMap->getVirtualAddress() : nullptr;
	IOLockLock(s->lock);
	if (!setMode(h, 0)) s->io.wr(kSvgaRegTraces, 1);
	IOLockUnlock(s->lock);
	FB_LOG("svga: %u modes, updates %s", h->modeCount, s->card.up && s->shadow && s->vram ? "by changed rectangles" : "by the card's own watch");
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

bool svgaWake(FBHW *h)
{
	h->pci->setMemoryEnable(true);
	h->pci->setIOEnable(true);
	Svga *s = S(h);
	IOLockLock(s->lock);
	bool ok = s->card.probe() && setMode(h, h->curMode);
	IOLockUnlock(s->lock);
	return ok;
}

void svgaSleep(FBHW *h)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	s->card.up = false;            // no command until svgaWake has made a new ring
	IOLockUnlock(s->lock);
}

// from the refresh timer
void svgaRefresh(FBHW *h, bool *sent)
{
	Svga *s = S(h);
	IOLockLock(s->lock);
	if (s->card.up && s->shadow && s->vram) {
		SvgaRect r[16];
		const uint32_t n = svgaChanged(s->vram, s->card.stride, s->shadow, s->card.width, s->card.height, r, 16);
		bool ok = true;
		for (uint32_t i = 0; i < n && ok; i++) { ok = s->card.update(r[i]); s->rects++; s->pixels += (uint64_t)r[i].w * r[i].h; }
		if (n && ok) { s->card.kick(); s->frames++; *sent = true; }
		if (!ok) {
			FB_LOG("svga: the card takes no more commands, its own watch takes over");
			s->card.up = false;
			s->io.wr(kSvgaRegTraces, 1);
		}
	}
	IOLockUnlock(s->lock);
}

void svgaStats(FBHW *h, uint64_t *frames, uint64_t *rects, uint64_t *pixels) { *frames = S(h)->frames; *rects = S(h)->rects; *pixels = S(h)->pixels; }

// The picture stays: whoever comes next finds a card that watches its memory by itself.
void svgaStop(FBHW *h)
{
	Svga *s = S(h);
	if (!s) return;
	IOLockLock(s->lock);
	s->card.up = false;
	s->io.wr(kSvgaRegTraces, 1);
	IOLockUnlock(s->lock);
}

void svgaFree(FBHW *h)
{
	Svga *s = S(h);
	if (!s) return;
	h->svga = nullptr;
	if (s->shadow) IOFreePageable(s->shadow, s->shadowBytes);
	if (s->vramMap) s->vramMap->release();
	if (s->lock) IOLockFree(s->lock);
	IOFree(s, sizeof(Svga));
}
