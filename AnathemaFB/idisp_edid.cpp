// SPDX-License-Identifier: MIT
// Anathema's own code, no driver's source was used.
//
// EDID for idisp: the modes come from the list all our graphics drivers share (shared/edid_modes.h); here they get this
// driver's form, and what the link may carry is read.
#include "idisp.h"
#include "../shared/edid_modes.h"

static_assert(sizeof(AnMode) * 128 <= sizeof(IDEdidWork), "128 modes");

uint32_t idEdidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max, IDEdidWork *w)
{
	AnMode *a = (AnMode *)w->room;
	AnEdidInfo in;
	const int got = anEdidModes(e, len, a, 128, &in);
	uint32_t n = 0;
	for (int i = 0; i < got && n < max; i++) {
		const AnTiming &t = a[i].t;
		if (a[i].flags & AN_420_ONLY) continue;       // neither Haswell nor Gen9 (before Kaby Lake's successors) sends 4:2:0
		FBMode m = {};
		m.srcW = m.hActive = t.h;
		m.srcH = m.vActive = t.v;
		m.pclkKHz = t.kHz;
		m.hBlank = (uint16_t)(t.ht - t.h);
		m.hSyncOff = (uint16_t)(t.hs - t.h);
		m.hSyncW = (uint16_t)(t.he - t.hs);
		m.vBlank = (uint16_t)(t.vt - t.v);
		m.vSyncOff = (uint16_t)(t.vs - t.v);
		m.vSyncW = (uint16_t)(t.ve - t.vs);
		m.hSyncPos = t.bits & 1;
		m.vSyncPos = t.bits >> 1 & 1;
		m.preferred = a[i].flags & AN_PREFERRED;
		out[n++] = m;
	}
	return n;
}

bool idEdidFirst(const uint8_t *e, uint32_t len, uint32_t *width, uint32_t *height)
{
	AnMode a[8];
	AnEdidInfo in;
	if (anEdidModes(e, len, a, 8, &in) < 1) return false;
	*width = a[0].t.h;
	*height = a[0].t.v;
	return true;
}

void idEdidSink(IDSink *s)
{
	AnMode one[1];
	AnEdidInfo in;
	anEdidModes(s->edid, s->edidLen, one, 1, &in);
	s->hdmi = in.hdmi;
	s->hdmi2 = in.tmdsKHz > 340000;               // HDMI 1.4 ends there
	// i915 intel_hdmi.c hdmi_port_clock_limit() (MIT): a sink that isn't HDMI gets one DVI link's 165 MHz; an HDMI one that
	// doesn't name its limit gets the port's
	s->maxTMDSkHz = in.tmdsKHz ? in.tmdsKHz : in.hdmi ? 300000 : 165000;
	s->fullRangeSel = false;
	for (uint32_t b = 128; b + 128 <= s->edidLen; b += 128) {
		const uint8_t *x = s->edid + b;
		if (x[0] != 2 || x[1] < 3 || x[2] < 4 || x[2] > 127 || !anSum(x)) continue;
		for (uint32_t p = 4; p < x[2]; p += 1 + (x[p] & 31)) {
			const uint32_t n = x[p] & 31;
			if (p + n >= x[2]) break;
			if (x[p] >> 5 == 7 && n >= 2 && x[p + 1] == 0) s->fullRangeSel = x[p + 2] & 0x40;
		}
	}
}

// CTA-861 code of a timing, at its own rate or the one a thousandth beside it. Two codes for one timing (4:3 and 16:9): the first
uint8_t idVic(const FBMode &m)
{
	for (uint32_t c = 1; c <= 219; c++) {
		const AnTiming *t = anVic(c);
		if (!t || t->bits & 4) continue;
		const uint32_t a = m.pclkKHz, b = t->kHz;
		if (t->h == m.hActive && t->v == m.vActive && t->ht == m.hActive + m.hBlank && t->vt == m.vActive + m.vBlank &&
		    t->hs == m.hActive + m.hSyncOff && (uint64_t)(a > b ? a - b : b - a) * 2000 < 3ull * b) return (uint8_t)c;
	}
	return 0;
}

// drm_edid.c vic_for_avi_infoframe() (MIT): HDMI 1.4 knows codes up to 64 and names its four 4K modes elsewhere, never here
uint8_t idAviVic(const IDSink &s, uint8_t vic)
{
	if (vic == 93 || vic == 94 || vic == 95 || vic == 98) return 0;
	return vic <= 64 || s.hdmi2 ? vic : 0;
}
