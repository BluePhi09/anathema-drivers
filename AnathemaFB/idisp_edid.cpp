// SPDX-License-Identifier: MIT
// Anathema's own code, no driver's source was used.
//
// EDID for idisp: every progressive mode a monitor lists (detailed, CTA-861 video codes, standard and established
// timings) and what the link may carry. Timings are VESA DMT 1.13 and CTA-861's published tables.
#include "idisp.h"

namespace {

struct Timing { uint32_t kHz; uint16_t h, hs, he, ht, v, vs, ve, vt; uint8_t hp, vp; };

// the timings the standard and established codes stand for. Of two for one size and rate the first is taken: reduced
// blanking comes first where it is what fits a single DVI link.
const Timing kDMT[] = {
	{25175, 640, 656, 752, 800, 480, 490, 492, 525, 0, 0},       {30240, 640, 704, 768, 864, 480, 483, 486, 525, 0, 0},
	{31500, 640, 664, 704, 832, 480, 489, 492, 520, 0, 0},       {31500, 640, 656, 720, 840, 480, 481, 484, 500, 0, 0},
	{28320, 720, 738, 846, 900, 400, 412, 414, 449, 0, 1},       {36000, 800, 824, 896, 1024, 600, 601, 603, 625, 1, 1},
	{40000, 800, 840, 968, 1056, 600, 601, 605, 628, 1, 1},      {50000, 800, 856, 976, 1040, 600, 637, 643, 666, 1, 1},
	{49500, 800, 816, 896, 1056, 600, 601, 604, 625, 1, 1},      {57284, 832, 864, 928, 1152, 624, 625, 628, 667, 0, 0},
	{65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, 0, 0},   {75000, 1024, 1048, 1184, 1328, 768, 771, 777, 806, 0, 0},
	{78750, 1024, 1040, 1136, 1312, 768, 769, 772, 800, 1, 1},   {108000, 1152, 1216, 1344, 1600, 864, 865, 868, 900, 1, 1},
	{74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, 1, 1},   {83500, 1280, 1352, 1480, 1680, 800, 803, 809, 831, 0, 1},
	{106500, 1280, 1360, 1488, 1696, 800, 803, 809, 838, 0, 1},  {108000, 1280, 1376, 1488, 1800, 960, 961, 964, 1000, 1, 1},
	{108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, 1, 1}, {135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, 1, 1},
	{85500, 1360, 1424, 1536, 1792, 768, 771, 777, 795, 1, 1},   {85500, 1366, 1436, 1579, 1792, 768, 771, 774, 798, 1, 1},
	{121750, 1400, 1488, 1632, 1864, 1050, 1053, 1057, 1089, 0, 1}, {106500, 1440, 1520, 1672, 1904, 900, 903, 909, 934, 0, 1},
	{136750, 1440, 1536, 1688, 1936, 900, 903, 909, 942, 0, 1},  {108000, 1600, 1624, 1704, 1800, 900, 901, 904, 1000, 1, 1},
	{162000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, 1, 1}, {146250, 1680, 1784, 1960, 2240, 1050, 1053, 1059, 1089, 0, 1},
	{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1}, {154000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1235, 1, 0},
	{193250, 1920, 2056, 2256, 2592, 1200, 1203, 1209, 1245, 0, 1},
};

const struct { uint8_t vic; Timing t; } kCTA[] = {
	{1, {25175, 640, 656, 752, 800, 480, 490, 492, 525, 0, 0}},      {2, {27000, 720, 736, 798, 858, 480, 489, 495, 525, 0, 0}},
	{3, {27000, 720, 736, 798, 858, 480, 489, 495, 525, 0, 0}},      {4, {74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, 1, 1}},
	{16, {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1}}, {17, {27000, 720, 732, 796, 864, 576, 581, 586, 625, 0, 0}},
	{18, {27000, 720, 732, 796, 864, 576, 581, 586, 625, 0, 0}},     {19, {74250, 1280, 1720, 1760, 1980, 720, 725, 730, 750, 1, 1}},
	{31, {148500, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125, 1, 1}}, {32, {74250, 1920, 2558, 2602, 2750, 1080, 1084, 1089, 1125, 1, 1}},
	{33, {74250, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125, 1, 1}}, {34, {74250, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1}},
	{47, {148500, 1280, 1390, 1430, 1650, 720, 725, 730, 750, 1, 1}}, {63, {297000, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1}},
	{64, {297000, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125, 1, 1}}, {93, {297000, 3840, 5116, 5204, 5500, 2160, 2168, 2178, 2250, 1, 1}},
	{94, {297000, 3840, 4896, 4984, 5280, 2160, 2168, 2178, 2250, 1, 1}}, {95, {297000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250, 1, 1}},
};

FBMode mode(const Timing &t)
{
	FBMode m = {};
	m.pclkKHz = t.kHz;
	m.srcW = m.hActive = t.h; m.hSyncOff = (uint16_t)(t.hs - t.h); m.hSyncW = (uint16_t)(t.he - t.hs); m.hBlank = (uint16_t)(t.ht - t.h);
	m.srcH = m.vActive = t.v; m.vSyncOff = (uint16_t)(t.vs - t.v); m.vSyncW = (uint16_t)(t.ve - t.vs); m.vBlank = (uint16_t)(t.vt - t.v);
	m.hSyncPos = t.hp; m.vSyncPos = t.vp;
	return m;
}

// an 18-byte detailed timing
bool detailed(const uint8_t *d, FBMode *m)
{
	uint32_t clk = d[0] | d[1] << 8;
	if (!clk || d[17] & 0x80) return false;       // a descriptor, or interlaced
	*m = FBMode{};
	m->pclkKHz = clk * 10;
	m->srcW = m->hActive = (uint16_t)(d[2] | (d[4] >> 4) << 8);
	m->hBlank = (uint16_t)(d[3] | (d[4] & 15) << 8);
	m->srcH = m->vActive = (uint16_t)(d[5] | (d[7] >> 4) << 8);
	m->vBlank = (uint16_t)(d[6] | (d[7] & 15) << 8);
	m->hSyncOff = (uint16_t)(d[8] | (d[11] >> 6) << 8);
	m->hSyncW = (uint16_t)(d[9] | ((d[11] >> 4) & 3) << 8);
	m->vSyncOff = (uint16_t)((d[10] >> 4) | ((d[11] >> 2) & 3) << 4);
	m->vSyncW = (uint16_t)((d[10] & 15) | (d[11] & 3) << 4);
	if ((d[17] & 0x18) == 0x18) { m->vSyncPos = (d[17] >> 2) & 1; m->hSyncPos = (d[17] >> 1) & 1; }
	return m->hActive && m->vActive && m->hBlank && m->vBlank;
}

struct List { FBMode *out; uint32_t max, n; };

void add(List *l, FBMode m)
{
	if (l->n >= l->max) return;
	if (l->n) {                                   // more than the panel has would only be shrunk by the monitor
		if (m.hActive > l->out[0].hActive || m.vActive > l->out[0].vActive) return;
	} else {
		m.preferred = 1;
	}
	uint32_t hz = m.refreshMilliHz();
	for (uint32_t i = 0; i < l->n; i++) {
		uint32_t o = l->out[i].refreshMilliHz();
		if (l->out[i].hActive == m.hActive && l->out[i].vActive == m.vActive && (hz > o ? hz - o : o - hz) < 500) return;
	}
	l->out[l->n++] = m;
}

void addDMT(List *l, uint32_t w, uint32_t h, uint32_t hz)
{
	for (const Timing &t : kDMT) {
		FBMode m = mode(t);
		if (t.h == w && t.v == h && (m.refreshMilliHz() + 500) / 1000 == hz) { add(l, m); return; }
	}
}

} // namespace

uint32_t idEdidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max)
{
	List l = {out, max, 0};
	FBMode m;
	for (int i = 0; i < 4; i++)
		if (detailed(e + 54 + 18 * i, &m)) add(&l, m);
	if (len >= 256 && e[128] == 2) {
		const uint8_t *x = e + 128;
		uint32_t end = x[2] >= 4 && x[2] <= 127 ? x[2] : 4;
		for (uint32_t p = end; end > 4 && p + 18 <= 127; p += 18)
			if (detailed(x + p, &m)) add(&l, m);
		for (uint32_t p = 4; p < end; p += 1 + (x[p] & 31)) {
			if (x[p] >> 5 != 2) continue;            // video data block
			for (uint32_t i = 1; i <= (x[p] & 31u) && p + i < end; i++) {
				uint8_t v = x[p + i];
				if (v >= 129 && v <= 192) v &= 127;  // "native" flag on the first 64 codes
				for (const auto &c : kCTA) if (c.vic == v) add(&l, mode(c.t));
			}
		}
	}
	static const uint16_t aspect[4][2] = {{16, 10}, {4, 3}, {5, 4}, {16, 9}};
	for (int i = 38; i < 54; i += 2) {
		if (e[i] <= 1) continue;
		uint32_t w = (e[i] + 31u) * 8, a = e[i + 1] >> 6;
		addDMT(&l, w, w * aspect[a][1] / aspect[a][0], (e[i + 1] & 63u) + 60);
	}
	static const uint16_t est[17][3] = {          // bytes 35..37, highest bit first; 0: not offered
		{720, 400, 70}, {0, 0, 0}, {640, 480, 60}, {640, 480, 67}, {640, 480, 73}, {640, 480, 75}, {800, 600, 56}, {800, 600, 60},
		{800, 600, 72}, {800, 600, 75}, {832, 624, 75}, {0, 0, 0}, {1024, 768, 60}, {1024, 768, 70}, {1024, 768, 75},
		{1280, 1024, 75}, {1152, 864, 75},
	};
	for (int i = 0; i < 17; i++)
		if (est[i][0] && e[35 + i / 8] & (0x80 >> (i % 8))) addDMT(&l, est[i][0], est[i][1], est[i][2]);
	return l.n;
}

void idEdidSink(IDSink *s)
{
	s->hdmi = s->fullRangeSel = false;
	s->maxTMDSkHz = 165000;                       // one DVI link
	const uint8_t *x = s->edid + 128;
	if (s->edidLen < 256 || x[0] != 2 || x[2] < 4 || x[2] > 127) return;
	for (uint32_t p = 4; p < x[2]; p += 1 + (x[p] & 31)) {
		uint32_t tag = x[p] >> 5, n = x[p] & 31;
		if (p + n >= 127) return;
		if (tag == 3 && n >= 5 && x[p + 1] == 0x03 && x[p + 2] == 0x0C && x[p + 3] == 0) {
			s->hdmi = true;
			if (n >= 7 && x[p + 7]) s->maxTMDSkHz = x[p + 7] * 5000u;
		} else if (tag == 7 && n >= 2 && x[p + 1] == 0) {
			s->fullRangeSel = x[p + 2] & 0x40;
		}
	}
}

uint8_t idVic(const FBMode &m)
{
	for (const auto &c : kCTA) {
		FBMode t = mode(c.t);
		uint32_t a = m.pclkKHz, b = t.pclkKHz;
		if (t.hActive == m.hActive && t.vActive == m.vActive && t.hBlank == m.hBlank && t.vBlank == m.vBlank &&
		    (a > b ? a - b : b - a) * 200 < b) return c.vic;
	}
	return 0;
}
