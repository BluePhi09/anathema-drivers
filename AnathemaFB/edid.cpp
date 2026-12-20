// EDID 1.3/1.4 parsing (VESA E-EDID) and the mode list builder.
#include "hw.h"

bool edidValid(const uint8_t *e)
{
	static const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
	for (int i = 0; i < 8; i++)
		if (e[i] != hdr[i]) return false;
	uint8_t sum = 0;
	for (int i = 0; i < 128; i++) sum += e[i];
	return sum == 0;
}

// one 18-byte detailed timing descriptor
static bool dtd(const uint8_t *d, FBMode *m)
{
	uint32_t pclk10k = d[0] | (d[1] << 8);
	if (!pclk10k) return false;          // display descriptor, not a timing
	if (d[17] & 0x80) return false;      // interlaced: not offered
	FBMode t = {};
	t.pclkKHz = pclk10k * 10;
	t.hActive = d[2] | ((d[4] >> 4) << 8);
	t.hBlank = d[3] | ((d[4] & 0xf) << 8);
	t.vActive = d[5] | ((d[7] >> 4) << 8);
	t.vBlank = d[6] | ((d[7] & 0xf) << 8);
	t.hSyncOff = d[8] | (((d[11] >> 6) & 3) << 8);
	t.hSyncW = d[9] | (((d[11] >> 4) & 3) << 8);
	t.vSyncOff = (d[10] >> 4) | (((d[11] >> 2) & 3) << 4);
	t.vSyncW = (d[10] & 0xf) | ((d[11] & 3) << 4);
	if (((d[17] >> 3) & 3) == 3) {       // digital separate sync
		t.vSyncPos = (d[17] >> 2) & 1;
		t.hSyncPos = (d[17] >> 1) & 1;
	}
	if (!t.hActive || !t.vActive || !t.hBlank || !t.vBlank) return false;
	t.srcW = t.hActive;
	t.srcH = t.vActive;
	*m = t;
	return true;
}

// detailed timings from the base block and from CTA-861 extensions. The first DTD of the base block is the
// preferred timing (EDID 1.4 always, 1.3 when feature bit 1 is set, which every real monitor sets).
uint32_t edidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max, FBMode *preferred)
{
	uint32_t n = 0;
	bool havePref = false;
	for (int i = 0; i < 4 && n < max; i++) {
		FBMode m;
		if (!dtd(e + 54 + 18 * i, &m)) continue;
		if (!havePref) { m.preferred = 1; *preferred = m; havePref = true; }
		out[n++] = m;
	}
	for (uint32_t b = 128; b + 128 <= len && n < max; b += 128) {
		const uint8_t *x = e + b;
		if (x[0] != 0x02) continue;          // CTA-861 extension
		uint8_t off = x[2];
		if (off < 4 || off > 127) continue;
		for (uint32_t p = off; p + 18 <= 127 && n < max; p += 18) {
			FBMode m;
			if (dtd(x + p, &m)) out[n++] = m;
		}
	}
	return n;
}

// An EDID of our own for a screen only the firmware knows: its one timing and its size in millimetres, no maker's
// name and no serial number. macOS works out from the size how dense the panel is, and offers the sharp double-density
// (HiDPI) sizes for a dense one.
bool edidMake(const FBMode &m, uint32_t mmW, uint32_t mmH, uint8_t *e)
{
	const uint32_t clk = m.pclkKHz / 10;
	if (!clk || clk > 0xffff || m.hActive > 4095 || m.vActive > 4095 || m.hBlank > 4095 || m.vBlank > 4095 ||
	    m.hSyncOff > 1023 || m.hSyncW > 1023 || m.vSyncOff > 63 || m.vSyncW > 63 || !mmW || !mmH || mmW > 4095 || mmH > 4095)
		return false;
	static const uint8_t head[54] = {
		0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0,
		0x05, 0xc1, 0x01, 0x00, 0, 0, 0, 0,      // maker "ANA", product 1, no serial number
		0, 36, 1, 4,                             // 2026, EDID 1.4
		0xa5, 0, 0, 0x78, 0x02,                  // digital, 8 bits a colour, DisplayPort; size below; gamma 2.2; preferred timing
		0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54,      // sRGB
		0, 0, 0,
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	};
	for (int i = 0; i < 128; i++) e[i] = i < 54 ? head[i] : 0;
	e[21] = (uint8_t)((mmW + 5) / 10 > 255 ? 0 : (mmW + 5) / 10);
	e[22] = (uint8_t)((mmH + 5) / 10 > 255 ? 0 : (mmH + 5) / 10);
	uint8_t *d = e + 54;
	d[0] = (uint8_t)clk; d[1] = (uint8_t)(clk >> 8);
	d[2] = (uint8_t)m.hActive; d[3] = (uint8_t)m.hBlank; d[4] = (uint8_t)((m.hActive >> 8) << 4 | m.hBlank >> 8);
	d[5] = (uint8_t)m.vActive; d[6] = (uint8_t)m.vBlank; d[7] = (uint8_t)((m.vActive >> 8) << 4 | m.vBlank >> 8);
	d[8] = (uint8_t)m.hSyncOff; d[9] = (uint8_t)m.hSyncW;
	d[10] = (uint8_t)((m.vSyncOff & 15) << 4 | (m.vSyncW & 15));
	d[11] = (uint8_t)((m.hSyncOff >> 8) << 6 | (m.hSyncW >> 8) << 4 | (m.vSyncOff >> 4) << 2 | m.vSyncW >> 4);
	d[12] = (uint8_t)mmW; d[13] = (uint8_t)mmH; d[14] = (uint8_t)((mmW >> 8) << 4 | mmH >> 8);
	d[17] = 0x18 | (m.vSyncPos ? 4 : 0) | (m.hSyncPos ? 2 : 0);
	static const char name[13] = {'B','u','i','l','t','-','i','n',' ','L','C','D','\n'};
	e[75] = 0xfc;                                // 72..: the name
	for (int i = 0; i < 13; i++) e[77 + i] = (uint8_t)name[i];
	e[93] = e[111] = 0x10;                       // 90.., 108..: unused
	uint8_t sum = 0;
	for (int i = 0; i < 127; i++) sum += e[i];
	e[127] = (uint8_t)-sum;
	return true;
}

static bool haveSize(FBHW *h, uint32_t w, uint32_t hh)
{
	for (uint32_t i = 0; i < h->modeCount; i++)
		if (h->modes[i].srcW == w && h->modes[i].srcH == hh) return true;
	return false;
}

// common desktop sizes. Intel (scaledOnly): every size that fits inside the native timing, scanned out at that
// timing through the pipe scaler. Bochs: a synthetic 60 Hz timing per size, limited by VRAM.
void addStdModes(FBHW *h, const FBMode &native, bool scaledOnly, uint32_t maxW, uint32_t maxH, uint64_t maxBytes)
{
	static const uint16_t sizes[][2] = {
		{640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 960}, {1280, 1024},
		{1360, 768}, {1366, 768}, {1440, 900}, {1600, 900}, {1600, 1200}, {1680, 1050}, {1920, 1080},
		{1920, 1200}, {2048, 1152}, {2560, 1080}, {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 2160},
	};
	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]) && h->modeCount < FB_MAX_MODES; i++) {
		uint32_t w = sizes[i][0], hh = sizes[i][1];
		if (w > maxW || hh > maxH) continue;
		if ((uint64_t)((w * 4 + 63) & ~63u) * hh > maxBytes) continue;
		if (haveSize(h, w, hh)) continue;
		FBMode m;
		if (scaledOnly) {
			m = native;
			m.preferred = 0;
			m.scaled = (w != native.hActive || hh != native.vActive);
		} else {
			m = FBMode{};
			m.hActive = w; m.vActive = hh;
			m.hBlank = (uint16_t)(w / 5); m.hSyncOff = (uint16_t)(w / 40); m.hSyncW = (uint16_t)(w / 20);
			m.vBlank = (uint16_t)(hh / 25 + 3); m.vSyncOff = 3; m.vSyncW = 5;
			m.pclkKHz = (uint32_t)((uint64_t)(w + m.hBlank) * (hh + m.vBlank) * 60 / 1000);
		}
		m.srcW = w;
		m.srcH = hh;
		h->modes[h->modeCount++] = m;
	}
}
