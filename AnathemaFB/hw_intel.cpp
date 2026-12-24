// Intel display engine, Gen7.5 (Haswell) and Gen9 (Skylake .. Comet Lake).
//
// v1 adopts what the firmware (GOP) left running: it never reprograms a PLL, the DDI buffers or the transcoder
// timing, so the link stays exactly as the firmware trained it. On top of that it
//   - finds the active pipe / transcoder / port and reads the native timing back
//   - reads the monitor's EDID over GMBUS (HDMI, DVI, VGA) or DP AUX
//   - offers smaller resolutions, scaled to the native timing by the panel fitter (HSW) / pipe scaler (Gen9)
//   - drives the hardware cursor plane (Haswell only: Gen9 needs data buffer allocation first)
// Register definitions follow Intel's public PRMs (Haswell and Skylake display volumes). No GPL code.
#include "hw.h"
#include <libkern/OSAtomic.h>

namespace {

// ---- pipes and transcoders
enum { TRANS_EDP = 3 };
inline uint32_t transOff(int t) { return t == TRANS_EDP ? 0xF000 : (uint32_t)t * 0x1000; }
inline uint32_t pipeOff(int p) { return (uint32_t)p * 0x1000; }

const uint32_t HTOTAL = 0x60000, HBLANK = 0x60004, HSYNC = 0x60008;
const uint32_t VTOTAL = 0x6000C, VBLANK = 0x60010, VSYNC = 0x60014;
const uint32_t PIPESRC = 0x6001C;       // per pipe
const uint32_t DDI_FUNC_CTL = 0x60400;  // per transcoder
const uint32_t TRANSCONF = 0x70008;     // per transcoder
const uint32_t PLANE_CTL = 0x70180, PLANE_LINOFF = 0x70184, PLANE_STRIDE = 0x70188, PLANE_POS = 0x7018C,
               PLANE_SIZE = 0x70190, PLANE_SURF = 0x7019C;
const uint32_t CUR_CTL = 0x70080, CUR_BASE = 0x70084, CUR_POS = 0x70088;
const uint32_t PF_CTL = 0x68080, PF_WIN_POS = 0x68070, PF_WIN_SZ = 0x68074;   // HSW, +0x800 per pipe
const uint32_t PS_CTRL = 0x68180, PS_WIN_POS = 0x68170, PS_WIN_SZ = 0x68174;  // Gen9, +0x800 per pipe
const uint32_t WM_PIPE[3] = {0x45100, 0x45104, 0x45200};                      // HSW pipe watermarks
const uint32_t WM_LP[3] = {0x45108, 0x4510C, 0x45110};
const uint32_t GFX_FLSH_CNTL = 0x101008;

const uint32_t ENABLE = 1u << 31;

// ---- GMBUS (PCH)
const uint32_t GMBUS0 = 0xC5100, GMBUS1 = 0xC5104, GMBUS2 = 0xC5108, GMBUS3 = 0xC510C;
const uint32_t GM1_CLR_INT = 1u << 31, GM1_SW_RDY = 1u << 30, GM1_CYCLE_WAIT = 1u << 25,
               GM1_CYCLE_INDEX = 2u << 25, GM1_CYCLE_STOP = 4u << 25;
const uint32_t GM2_HW_RDY = 1u << 11, GM2_NAK = 1u << 10, GM2_ACTIVE = 1u << 9;

bool waitSet(FBHW *h, uint32_t reg, uint32_t mask, uint32_t val, uint32_t us)
{
	for (uint32_t t = 0; t <= us; t += 10) {
		if ((rd32(h, reg) & mask) == val) return true;
		IODelay(10);
	}
	return false;
}

void gmbusReset(FBHW *h)
{
	wr32(h, GMBUS1, GM1_CLR_INT);
	wr32(h, GMBUS1, 0);
	wr32(h, GMBUS0, 0);
}

// read len bytes (a multiple of 4, at most 128) from the EDID eeprom at 0x50 on a GMBUS pin pair
bool gmbusRead(FBHW *h, uint32_t pin, uint8_t offset, uint8_t *buf, uint32_t len)
{
	gmbusReset(h);
	wr32(h, GMBUS0, pin);              // 100 kHz
	wr32(h, GMBUS1, GM1_SW_RDY | GM1_CYCLE_INDEX | GM1_CYCLE_WAIT | (len << 16) | ((uint32_t)offset << 8) |
	                (0x50 << 1) | 1);
	for (uint32_t n = 0; n < len; n += 4) {
		uint32_t st = 0;
		for (int t = 0; t < 5000; t++) {
			st = rd32(h, GMBUS2);
			if (st & (GM2_HW_RDY | GM2_NAK)) break;
			IODelay(10);
		}
		if (!(st & GM2_HW_RDY) || (st & GM2_NAK)) { gmbusReset(h); return false; }
		uint32_t d = rd32(h, GMBUS3);
		for (int i = 0; i < 4; i++) buf[n + i] = (uint8_t)(d >> (8 * i));
	}
	wr32(h, GMBUS1, GM1_SW_RDY | GM1_CYCLE_STOP);
	waitSet(h, GMBUS2, GM2_ACTIVE, 0, 10000);
	wr32(h, GMBUS0, 0);
	return true;
}

// ---- DP AUX
// Haswell: channel A on the CPU, B..D on the PCH. Gen9: all on the CPU.
uint32_t auxBase(FBHW *h, int port)
{
	if (h->kind == kFBIntelHSW && port > 0) return 0xE4010 + 0x100 * port;
	return 0x64010 + 0x100 * port;
}

// one AUX transaction: send tx (3..20 bytes), receive up to rxMax bytes (the first is the reply code).
// returns the number of bytes received, or -1
int auxXfer(FBHW *h, int port, const uint8_t *tx, int txLen, uint8_t *rx, int rxMax)
{
	uint32_t ctl = auxBase(h, port), data = ctl + 4;
	const uint32_t BUSY = 1u << 31, DONE = 1u << 30, TIMEOUT_ERR = 1u << 28, RX_ERR = 1u << 25;
	if (!waitSet(h, ctl, BUSY, 0, 10000)) return -1;
	uint32_t common = DONE | TIMEOUT_ERR | RX_ERR | (1u << 26) | ((uint32_t)txLen << 20);
	if (h->kind == kFBIntelHSW) {
		uint32_t div = rd32(h, ctl) & 0x7ff;
		if (!div) div = port ? 62 : 225;       // 2 MHz from the 125 MHz PCH raw clock / 450 MHz cdclk
		common |= (5u << 16) | div;            // precharge 10 us
	} else {
		common |= (31u << 5) | 31u;            // 32 sync pulses
	}
	for (int attempt = 0; attempt < 5; attempt++) {
		for (int i = 0; i < 20; i += 4) {
			uint32_t d = 0;
			for (int j = 0; j < 4; j++)
				if (i + j < txLen) d |= (uint32_t)tx[i + j] << (24 - 8 * j);
			wr32(h, data + i, d);
		}
		wr32(h, ctl, common | BUSY);
		waitSet(h, ctl, BUSY, 0, 10000);
		uint32_t st = rd32(h, ctl);
		wr32(h, ctl, common);                  // clear done / error bits
		if (!(st & DONE) || (st & (TIMEOUT_ERR | RX_ERR))) { IODelay(500); continue; }
		int got = (st >> 20) & 0x1f;
		if (got > rxMax) got = rxMax;
		uint32_t d = 0;
		for (int i = 0; i < got; i++) {
			if (!(i & 3)) d = rd32(h, data + i);
			rx[i] = (uint8_t)(d >> (24 - 8 * (i & 3)));
		}
		return got;
	}
	return -1;
}

// one I2C-over-AUX message with defer retries. cmd: 0 write / 1 read, | 4 = more to come
bool auxI2C(FBHW *h, int port, uint8_t cmd, uint8_t *buf, int len)
{
	for (int tries = 0; tries < 32; tries++) {
		uint8_t tx[20] = {(uint8_t)(cmd << 4), 0, 0x50, (uint8_t)(len - 1)};
		int txLen = 4;
		if (!(cmd & 1)) { for (int i = 0; i < len; i++) tx[4 + i] = buf[i]; txLen += len; }
		uint8_t rx[20];
		int got = auxXfer(h, port, tx, txLen, rx, (cmd & 1) ? len + 1 : 2);
		if (got < 1) return false;
		uint8_t reply = rx[0];
		if ((reply & 0x30) == 0x20 || (reply & 0xC0) == 0x80) { IODelay(500); continue; }   // defer
		if (reply & 0xF0) return false;                                                     // nack
		if (cmd & 1) {
			if (got != len + 1) return false;
			for (int i = 0; i < len; i++) buf[i] = rx[1 + i];
		}
		return true;
	}
	return false;
}

bool auxReadEDIDBlock(FBHW *h, int port, uint8_t offset, uint8_t *buf)
{
	uint8_t off = offset;
	if (!auxI2C(h, port, 0x4, &off, 1)) return false;
	for (int n = 0; n < 128; n += 16)
		if (!auxI2C(h, port, n + 16 < 128 ? 0x5 : 0x1, buf + n, 16)) return false;
	return true;
}

bool isDP(FBHW *h) { return h->ddiMode == 2 || h->ddiMode == 3; }

bool readEDIDOn(FBHW *h, bool aux, uint32_t chan, uint8_t *e, uint32_t *len)
{
	bool ok = aux ? auxReadEDIDBlock(h, (int)chan, 0, e) : gmbusRead(h, chan, 0, e, 128);
	if (!ok || !edidValid(e)) return false;
	*len = 128;
	if (e[126] && (aux ? auxReadEDIDBlock(h, (int)chan, 128, e + 128) : gmbusRead(h, chan, 128, e + 128, 128)))
		*len = 256;
	return true;
}

// DP/eDP: the AUX channel of the active DDI. HDMI/DVI/VGA: the GMBUS pin numbering differs between PCHs, so try
// them all and prefer the monitor whose preferred timing is the one on screen.
void readEDID(FBHW *h)
{
	h->edidLen = 0;
	if (isDP(h)) {
		if (readEDIDOn(h, true, (uint32_t)h->ddi, h->edid, &h->edidLen)) {
			FB_LOG("EDID %u bytes over AUX %c", h->edidLen, 'A' + h->ddi);
			return;
		}
		FB_LOG("no EDID over AUX %c", 'A' + h->ddi);
		return;
	}
	for (uint32_t pin = 1; pin <= 6; pin++) {
		uint8_t e[256];
		uint32_t len = 0;
		if (!readEDIDOn(h, false, pin, e, &len)) continue;
		FBMode m[8], pref = {};
		edidModes(e, len, m, 8, &pref);
		bool match = pref.hActive == h->native.hActive && pref.vActive == h->native.vActive;
		FB_LOG("EDID %u bytes on GMBUS pin %u, preferred %ux%u", len, pin, pref.hActive, pref.vActive);
		if (!h->edidLen || match) {
			memcpy(h->edid, e, len);
			h->edidLen = len;
		}
		if (match) return;
	}
	if (!h->edidLen) FB_LOG("no EDID on any GMBUS pin");
}

// ---- GGTT: bind the cursor buffer. Entries sit just under the end of the CPU aperture, which nothing uses
// while no graphics driver is running; the old entries are put back on stop.
const int CUR_PAGES = (FB_CURSOR_DIM * FB_CURSOR_DIM * 4) / 4096;
uint64_t gSavedPTE[CUR_PAGES];

bool ggttBindCursor(FBHW *h)
{
	h->curGGTT = (uint32_t)(h->apertureLen - 32 * 4096);
	uint64_t gttBase = (h->kind == kFBIntelHSW) ? 0x200000 : (h->mmioLen / 2);
	uint32_t first = h->curGGTT / 4096;
	for (int i = 0; i < CUR_PAGES; i++) {
		addr64_t pa = h->curBuf->getPhysicalSegment(i * 4096, nullptr, kIOMemoryMapperNone);
		if (!pa) return false;
		if (h->kind == kFBIntelHSW) {
			uint32_t off = (uint32_t)gttBase + (first + i) * 4;
			gSavedPTE[i] = rd32(h, off);
			// address 31:12, address 39:32 in bits 11:4, valid, uncached
			wr32(h, off, (uint32_t)pa | (uint32_t)((pa >> 28) & 0xff0) | 1);
			(void)rd32(h, off);
		} else {
			uint32_t off = (uint32_t)gttBase + (first + i) * 8;
			gSavedPTE[i] = rd32(h, off) | ((uint64_t)rd32(h, off + 4) << 32);
			uint64_t pte = (pa & 0x7FFFFFF000ULL) | 3;      // present, writable, PAT 0
			wr32(h, off, (uint32_t)pte);
			wr32(h, off + 4, (uint32_t)(pte >> 32));
			(void)rd32(h, off + 4);
		}
	}
	wr32(h, GFX_FLSH_CNTL, 1);
	return true;
}

void ggttUnbindCursor(FBHW *h)
{
	uint64_t gttBase = (h->kind == kFBIntelHSW) ? 0x200000 : (h->mmioLen / 2);
	uint32_t first = h->curGGTT / 4096;
	for (int i = 0; i < CUR_PAGES; i++) {
		if (h->kind == kFBIntelHSW) {
			wr32(h, (uint32_t)gttBase + (first + i) * 4, (uint32_t)gSavedPTE[i]);
		} else {
			uint32_t off = (uint32_t)gttBase + (first + i) * 8;
			wr32(h, off, (uint32_t)gSavedPTE[i]);
			wr32(h, off + 4, (uint32_t)(gSavedPTE[i] >> 32));
		}
	}
	wr32(h, GFX_FLSH_CNTL, 1);
}

// LP watermarks let the memory controller sleep between FIFO refills; after we add a cursor or a scaler the
// firmware's values may no longer cover the pipe, so run on the (always valid) pipe watermark only.
void hswSafeWatermarks(FBHW *h)
{
	for (int i = 0; i < 3; i++) {
		uint32_t v = rd32(h, WM_LP[i]);
		if (v & ENABLE) wr32(h, WM_LP[i], v & ~ENABLE);
	}
	uint32_t w = rd32(h, WM_PIPE[h->pipe]);
	if (!(w & 0x3f)) wr32(h, WM_PIPE[h->pipe], w | 8);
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

	// the first running transcoder; eDP is checked first (laptop panel)
	static const int order[4] = {TRANS_EDP, 0, 1, 2};
	h->pipe = h->trans = -1;
	for (int i = 0; i < 4; i++) {
		int t = order[i];
		uint32_t func = rd32(h, DDI_FUNC_CTL + transOff(t));
		uint32_t conf = rd32(h, TRANSCONF + transOff(t));
		if (func == 0xffffffff || !(func & ENABLE) || !(conf & ENABLE)) continue;
		int p = t;
		if (t == TRANS_EDP) {
			uint32_t sel = (func >> 12) & 7;
			p = sel == 5 ? 1 : sel == 6 ? 2 : 0;
		}
		if (!(rd32(h, PLANE_CTL + pipeOff(p)) & ENABLE)) continue;
		h->pipe = p;
		h->trans = t;
		h->ddi = t == TRANS_EDP ? 0 : (int)((func >> 28) & 7);
		h->ddiMode = (int)((func >> 24) & 7);
		break;
	}
	if (h->pipe < 0) { FB_LOG("intel: the firmware left no pipe running"); return false; }

	uint32_t to = transOff(h->trans), po = pipeOff(h->pipe);
	uint32_t ht = rd32(h, HTOTAL + to), hb = rd32(h, HBLANK + to), hs = rd32(h, HSYNC + to);
	uint32_t vt = rd32(h, VTOTAL + to), vb = rd32(h, VBLANK + to), vs = rd32(h, VSYNC + to);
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

	uint32_t src = rd32(h, PIPESRC + po);
	m.srcW = ((src >> 16) & 0x1fff) + 1;
	m.srcH = (src & 0x1fff) + 1;
	m.scaled = (m.srcW != m.hActive || m.srcH != m.vActive);

	uint32_t cntl = rd32(h, PLANE_CTL + po);
	uint32_t surf = rd32(h, PLANE_SURF + po) & ~0xfffu;
	if (h->kind == kFBIntelHSW) {
		uint32_t fmt = (cntl >> 26) & 0xf;
		if (fmt != 6 || (cntl & (1u << 10))) {   // BGRX8888, linear
			FB_LOG("intel: firmware plane is not linear 32 bpp (ctl 0x%x)", cntl);
			return false;
		}
		h->stride = rd32(h, PLANE_STRIDE + po) & 0xffc0;
		h->surfOffset = (uint64_t)surf + rd32(h, PLANE_LINOFF + po);
	} else {
		uint32_t fmt = (cntl >> 24) & 0xf;
		if (fmt != 4 || ((cntl >> 10) & 7)) {    // XRGB8888, linear
			FB_LOG("intel: firmware plane is not linear 32 bpp (ctl 0x%x)", cntl);
			return false;
		}
		h->stride = (rd32(h, PLANE_STRIDE + po) & 0x3ff) * 64;
		h->surfOffset = surf;
	}
	if (!h->stride || h->surfOffset + (uint64_t)h->stride * m.srcH > h->apertureLen) {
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

bool intelStart(FBHW *h)
{
	readEDID(h);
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
	FB_LOG("intel: %u modes, hardware cursor %s", h->modeCount, h->hwCursor ? "on" : "off");
	return true;
}

// Only the source size, the plane and the scaler change; the link keeps running at the native timing.
bool intelSetMode(FBHW *h, uint32_t idx)
{
	const FBMode &m = h->modes[idx];
	uint32_t po = pipeOff(h->pipe), pf = (uint32_t)h->pipe * 0x800;
	uint32_t stride = idx == 0 ? h->modes[0].srcW * 4 : m.srcW * 4;
	stride = (stride + 63) & ~63u;
	if ((uint64_t)stride * m.srcH > h->surfMax) return false;
	bool scale = m.srcW != m.hActive || m.srcH != m.vActive;
	if (scale && h->kind == kFBIntelHSW) hswSafeWatermarks(h);

	fbClearSurface(h, (uint64_t)stride * m.srcH);
	wr32(h, PIPESRC + po, ((m.srcW - 1) << 16) | (m.srcH - 1));
	if (h->kind == kFBIntelHSW) {
		wr32(h, PLANE_STRIDE + po, stride);
		wr32(h, PF_CTL + pf, scale ? ENABLE | (1u << 23) | ((uint32_t)h->pipe << 29) : 0);
		wr32(h, PF_WIN_POS + pf, 0);
		wr32(h, PF_WIN_SZ + pf, scale ? ((uint32_t)m.hActive << 16) | m.vActive : 0);   // arms the fitter
		wr32(h, PLANE_SURF + po, rd32(h, PLANE_SURF + po));                              // arms the plane
	} else {
		wr32(h, PLANE_STRIDE + po, stride / 64);
		wr32(h, PLANE_POS + po, 0);
		wr32(h, PLANE_SIZE + po, ((m.srcH - 1) << 16) | (m.srcW - 1));
		wr32(h, PS_CTRL + pf, scale ? ENABLE : 0);                                       // scaler 1, pipe bound
		wr32(h, PS_WIN_POS + pf, 0);
		wr32(h, PS_WIN_SZ + pf, scale ? ((uint32_t)m.hActive << 16) | m.vActive : 0);    // arms the scaler
		wr32(h, PLANE_SURF + po, rd32(h, PLANE_SURF + po));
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
	uint32_t po = pipeOff(h->pipe);
	if (visible && !h->curVisible) hswSafeWatermarks(h);
	uint32_t pos = 0;
	pos |= x < 0 ? 0x8000u | ((uint32_t)-x & 0x7fff) : (uint32_t)x & 0x7fff;
	pos |= (y < 0 ? 0x8000u | ((uint32_t)-y & 0x7fff) : (uint32_t)y & 0x7fff) << 16;
	wr32(h, CUR_CTL + po, visible ? 0x27 : 0);       // 64x64 ARGB
	wr32(h, CUR_POS + po, pos);
	wr32(h, CUR_BASE + po, h->curGGTT);              // arms the update
	h->curVisible = visible;
}

void intelStop(FBHW *h)
{
	if (h->hwCursor) {
		intelCursorState(h, 0, 0, false);
		ggttUnbindCursor(h);
		h->hwCursor = false;
	}
	OSSafeReleaseNULL(h->curBuf);
}
