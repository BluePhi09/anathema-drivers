// QEMU stdvga (-vga std, 1234:1111) backend. It exists to test the IOFramebuffer side in a VM, where there is
// no Intel GPU: EDID, the mode list, mode switching and the console handover all run through the same code.
// Interface (QEMU docs/specs/standard-vga.rst): BAR0 = VRAM, BAR2 = MMIO with the EDID blob at 0x000,
// Bochs DISPI registers at 0x500 (16-bit, index * 2).
#include "hw.h"
#include "../shared/pci_back.h"

enum {
	DISPI = 0x500,
	ID = 0, XRES = 1, YRES = 2, BPP = 3, ENABLE = 4, VIRT_W = 6, VIRT_H = 7, X_OFF = 8, Y_OFF = 9, VMEM64K = 10,
	EN_ON = 0x01, EN_LFB = 0x40, EN_NOCLEAR = 0x80,
};

static uint16_t dr(FBHW *h, int i) { return rd16(h, DISPI + i * 2); }
static void dw(FBHW *h, int i, uint16_t v) { wr16(h, DISPI + i * 2, v); }
static bool answers(FBHW *h) { const uint16_t id = dr(h, ID); return id >= 0xB0C0 && id <= 0xB0CF; }

// Never while the machine goes to sleep or wakes the bus. A card that was away for a moment has no addresses any more, and after
// a wake that found no card IOPCIFamily does not write them back either, at this wake and every later one.
static bool there(FBHW *h)
{
	if (answers(h)) return true;
	if (!h->bochsBack || !anaPCIBack(h->bochsBack, h->pci, kIOPCIConfigBaseAddress0, false)) return false;
	const bool ok = answers(h);
	FB_LOG("bochs: the card had lost its addresses, written back%s", ok ? "" : ", but it does not answer");
	return ok;
}

bool bochsProbe(FBHW *h)
{
	IOPhysicalAddress pa;
	if (!fbMapBar(h, kIOPCIConfigBaseAddress2, &h->mmioMap, &h->mmio, &pa, &h->mmioLen) || h->mmioLen < 0x1000) {
		FB_LOG("bochs: no MMIO BAR (old QEMU or -vga cirrus?)");
		return false;
	}
	uint16_t id = dr(h, ID);
	if (id < 0xB0C0 || id > 0xB0CF) { FB_LOG("bochs: DISPI id 0x%x", id); return false; }
	IODeviceMemory *vram = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!vram) return false;
	h->apertureBase = vram->getPhysicalAddress();
	h->apertureLen = vram->getLength();
	uint64_t v64 = (uint64_t)dr(h, VMEM64K) * 65536;
	if (v64 && v64 < h->apertureLen) h->apertureLen = v64;
	h->surfOffset = 0;
	h->surfMax = h->apertureLen;
	FBMode m = {};
	m.hActive = m.srcW = dr(h, XRES);
	m.vActive = m.srcH = dr(h, YRES);
	m.preferred = 1;
	if (!(dr(h, ENABLE) & EN_ON) || dr(h, BPP) != 32 || !m.srcW || !m.srcH) {
		FB_LOG("bochs: firmware mode not 32 bpp linear (en 0x%x bpp %u)", dr(h, ENABLE), dr(h, BPP));
		return false;
	}
	m.hBlank = (uint16_t)(m.srcW / 5); m.vBlank = (uint16_t)(m.srcH / 25 + 3);
	m.pclkKHz = (uint32_t)((uint64_t)(m.srcW + m.hBlank) * (m.srcH + m.vBlank) * 60 / 1000);
	h->native = m;
	h->stride = dr(h, VIRT_W) * 4;
	if (h->stride < m.srcW * 4 || (uint64_t)h->stride * m.srcH > h->apertureLen) {
		FB_LOG("bochs: firmware mode %ux%u with stride %u is not inside the memory", m.srcW, m.srcH, h->stride);
		return false;
	}
	FB_LOG("bochs: id 0x%x, vram %llu MiB at 0x%llx, firmware mode %ux%u stride %u", id,
	       h->apertureLen >> 20, (unsigned long long)h->apertureBase, m.srcW, m.srcH, h->stride);
	return true;
}

bool bochsStart(FBHW *h)
{
	// QEMU always provides an EDID block (edid=on is the default since 5.0); its preferred mode is xres x yres
	for (uint32_t i = 0; i < 256; i++) h->edid[i] = *(volatile uint8_t *)(h->mmio + i);
	h->edidLen = edidValid(h->edid) ? (h->edid[126] ? 256 : 128) : 0;
	FBMode pref = {};
	h->modeCount = 0;
	// the boot mode first, so it stays mode 1 even if the EDID prefers another size
	h->modes[h->modeCount++] = h->native;
	if (h->edidLen) {
		FBMode em[8];
		uint32_t n = edidModes(h->edid, h->edidLen, em, 8, &pref);
		for (uint32_t i = 0; i < n && h->modeCount < FB_MAX_MODES; i++) {
			if (em[i].srcW == h->native.srcW && em[i].srcH == h->native.srcH) continue;
			if ((uint64_t)em[i].srcW * 4 * em[i].srcH > h->surfMax) continue;
			em[i].preferred = 0;
			h->modes[h->modeCount++] = em[i];
		}
	}
	addStdModes(h, h->native, false, 4096, 2160, h->surfMax);
	h->curMode = 0;
	h->bochsLock = IOLockAlloc();
	if (!h->bochsLock) return false;
	h->bochsUp = true;
	h->bochsBack = (AnaPCIBack *)IOMalloc(sizeof(AnaPCIBack));
	if (h->bochsBack) { bzero(h->bochsBack, sizeof(AnaPCIBack)); anaPCIBack(h->bochsBack, h->pci, kIOPCIConfigBaseAddress0, true); }
	FB_LOG("bochs: EDID %u bytes, %u modes", h->edidLen, h->modeCount);
	return true;
}

// rowPixels: distance between rows. The memory is cleared only with EN_NOCLEAR missing from flags.
static bool program(FBHW *h, const FBMode &m, uint32_t rowPixels, uint16_t flags)
{
	dw(h, ENABLE, 0);
	dw(h, XRES, (uint16_t)m.srcW);
	dw(h, YRES, (uint16_t)m.srcH);
	dw(h, BPP, 32);
	dw(h, VIRT_W, (uint16_t)rowPixels);
	dw(h, VIRT_H, (uint16_t)m.srcH);
	dw(h, X_OFF, 0);
	dw(h, Y_OFF, 0);
	dw(h, ENABLE, EN_ON | EN_LFB | flags);
	return dr(h, XRES) == m.srcW && dr(h, YRES) == m.srcH;
}

// The card says only after it was switched on whether it takes a mode. macOS goes on with the old one after a refusal, so the
// old size, row length and picture have to be there again: nothing is cleared before the new mode is taken.
static bool setMode(FBHW *h, uint32_t idx, uint16_t flags)
{
	const FBMode &m = h->modes[idx];
	if (!program(h, m, m.srcW, EN_NOCLEAR)) {
		const bool back = idx != h->curMode && program(h, h->modes[h->curMode], h->stride / 4, EN_NOCLEAR);
		FB_LOG("bochs: mode %ux%u refused%s", m.srcW, m.srcH, back ? ", the previous one is back" : "");
		return false;
	}
	if (!(flags & EN_NOCLEAR)) {
		dw(h, ENABLE, 0);
		dw(h, ENABLE, EN_ON | EN_LFB);
	}
	h->stride = m.srcW * 4;
	h->curMode = idx;
	return true;
}

bool bochsSetMode(FBHW *h, uint32_t idx)
{
	IOLockLock(h->bochsLock);
	const bool ok = setMode(h, idx, 0);
	IOLockUnlock(h->bochsLock);
	return ok;
}

// after S3: the registers are gone and nothing has run the firmware's display driver. The picture is still in VRAM, which
// QEMU keeps; the kernel's console would not draw it again.
bool bochsWake(FBHW *h)
{
	IOLockLock(h->bochsLock);
	h->pci->setMemoryEnable(true);
	const FBMode &m = h->modes[h->curMode];
	const bool on = there(h);
	const bool ok = on && program(h, m, h->stride / 4, EN_NOCLEAR);      // the row length macOS draws with, the firmware's too
	if (!ok) FB_LOG("bochs: %s after the sleep, looked at again every %u s", on ? "mode refused" : "no answer from the card", kBochsLookMs / 1000);
	h->bochsUp = true;
	h->bochsDark = !ok;
	IOLockUnlock(h->bochsLock);
	return ok;
}

void bochsSleep(FBHW *h)
{
	IOLockLock(h->bochsLock);
	h->bochsUp = false;
	IOLockUnlock(h->bochsLock);
}

// macOS sets no mode after a wake, and hears nothing of a card that lost its registers and came back: without this the screen
// stayed dark until somebody chose another mode. A card that missed the wake missed the locked screen's picture too: its memory is
// cleared, or the desktop from before the sleep would stand there until WindowServer draws. Four reads when all is well; config space only when the card does not answer.
void bochsLook(FBHW *h)
{
	IOLockLock(h->bochsLock);
	const FBMode &m = h->modes[h->curMode];
	if (h->bochsUp && there(h) && (h->bochsDark || (dr(h, ENABLE) & (EN_ON | EN_LFB)) != (EN_ON | EN_LFB) || dr(h, XRES) != m.srcW || dr(h, YRES) != m.srcH)) {
		const bool ok = program(h, m, h->stride / 4, h->bochsDark ? 0 : EN_NOCLEAR);
		if (ok) h->bochsDark = false;
		if (h->bochsLost < 8 && ++h->bochsLost) FB_LOG("bochs: the card had lost its mode, %ux%u %s", m.srcW, m.srcH, ok ? "set again" : "refused");
	}
	IOLockUnlock(h->bochsLock);
}

// The lock isn't taken: one read, for the thread that has just woken the card.
bool bochsAnswers(FBHW *h) { return answers(h); }

void bochsStop(FBHW *h)
{
	if (h->bochsBack) IOFree(h->bochsBack, sizeof(AnaPCIBack));
	h->bochsBack = nullptr;
	if (h->bochsLock) IOLockFree(h->bochsLock);
	h->bochsLock = nullptr;
}
