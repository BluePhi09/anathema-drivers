// SPDX-License-Identifier: MIT
// idisp: Intel display output, Haswell (Gen7.5). See idisp.h.
//
// Rewritten for Anathema from Linux's i915 driver as OpenBSD carries it (sys/dev/pci/drm/i915/display, revision
// f775298): the PLL search (intel_dpll_mgr.c), DDI buffers and enable/disable order (intel_ddi.c,
// intel_ddi_buf_trans.c, intel_display.c), watermarks (i9xx_wm.c), DisplayPort training (intel_dp_link_training.c) interrupts
// (intel_display_irq.c, intel_hotplug_irq.c), panel fitter (intel_pfit.c), display clock (intel_cdclk.c) and register
// definitions (i915_reg.h, *_regs.h). GMBUS and AUX transfers are Anathema's, from the PRMs. Those files are under MIT:
//
// Copyright (c) 2006-2024 Intel Corporation
// Copyright 2003 Tungsten Graphics, Inc., Cedar Park, Texas (i915_reg.h)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
// documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice (including the next paragraph) shall be included in all copies
// or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
// WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS
// OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#include "idisp_int.h"
using namespace idi;

namespace {

// per transcoder (A 0x60000, B 0x61000, C 0x62000, eDP 0x6F000)
const uint32_t HTOTAL = 0x60000, HBLANK = 0x60004, HSYNC = 0x60008, VTOTAL = 0x6000C, VBLANK = 0x60010, VSYNC = 0x60014,
               MULT = 0x6002C, DATA_M = 0x60030, DATA_N = 0x60034, LINK_M = 0x60040, LINK_N = 0x60044,
               DIP_CTL = 0x60200, DIP_AVI = 0x60220, FUNC_CTL = 0x60400, MSA_MISC = 0x60410, CONF = 0x70008;
// per pipe
const uint32_t PIPESRC = 0x6001C, FRMCNT = 0x70040, FRMSTAMP = 0x70048, CURCNTR = 0x70080, CURBASE = 0x70084,
               PLANE_CTL = 0x70180, PLANE_LINOFF = 0x70184, PLANE_STRIDE = 0x70188, PLANE_SURF = 0x7019C,
               PLANE_OFF = 0x701A4, SPR_CTL = 0x70280, SPR_SURF = 0x7029C;
const uint32_t PF_POS = 0x68070, PF_SIZE = 0x68074, PF_CTL = 0x68080;                      // +0x800 a pipe
const uint32_t WM_PIPE[3] = {0x45100, 0x45104, 0x45200}, WM_LP[3] = {0x45108, 0x4510C, 0x45110},
               WM_SPR[3] = {0x45120, 0x45124, 0x45128}, LINETIME = 0x45270, SSKPD = 0x145D10;
// clocks, power
const uint32_t LCPLL = 0x130040, FUSE_STRAP = 0x42014, WRPLL[2] = {0x46040, 0x46060}, PORT_CLK_SEL = 0x46100,
               TRANS_CLK_SEL = 0x46140, WELL_DRIVER = 0x45404, FBC_CTL = 0x43208, VGA_CTL = 0x41000,
               SPLL = 0x46020;
const uint32_t CLK_NONE = 7u << 29, CLK_WRPLL1 = 4u << 29;
// per port
const uint32_t BUF_CTL = 0x64000, TP_CTL = 0x64040, TP_STATUS = 0x64044, BUF_TRANS = 0x64E00;
const uint32_t BUF_IDLE = 1u << 7, BUF_BOARD = (1u << 16) | (1u << 4);
const uint32_t TP_ENHANCED = 1u << 18, TP_PAT1 = 0, TP_PAT2 = 1u << 8, TP_IDLE = 2u << 8, TP_NORMAL = 3u << 8,
               TP_PAT3 = 4u << 8, TP_IDLE_DONE = 1u << 25;
// interrupts
const uint32_t DEIMR = 0x44004, DEIIR = 0x44008, DEIER = 0x4400C, ERR_INT = 0x44040;
const uint32_t GTIMR = 0x44014, GTIER = 0x4401C, GT_RENDER_USER = 1;

// DDI buffer settings (intel_ddi_buf_trans.c). DisplayPort: one entry per voltage swing and pre-emphasis step.
const uint32_t kDPTrans[9][2] = {
	{0x00FFFFFF, 0x0006000E}, {0x00D75FFF, 0x0005000A}, {0x00C30FFF, 0x00040006}, {0x80AAAFFF, 0x000B0000},
	{0x00FFFFFF, 0x0005000A}, {0x00D75FFF, 0x000C0004}, {0x80C30FFF, 0x000B0000},
	{0x00FFFFFF, 0x00040006}, {0x80D75FFF, 0x000B0000},
};
const uint8_t kDPIndex[4][4] = {{0, 1, 2, 3}, {4, 5, 6, 6}, {7, 8, 8, 8}, {7, 8, 8, 8}};   // [swing][pre-emphasis]
const uint8_t kMaxPre[4] = {3, 2, 1, 0};
const uint32_t kHDMITrans[2] = {0x00FFFFFF, 0x00040006};                                   // 800 mV, no pre-emphasis

// ---- monitor: GMBUS and DP AUX
const uint32_t GMBUS0 = 0xC5100, GMBUS1 = 0xC5104, GMBUS2 = 0xC5108, GMBUS3 = 0xC510C;
const uint32_t GM1_CLR = 1u << 31, GM1_RDY = 1u << 30, GM1_WAIT = 1u << 25, GM1_INDEX = 2u << 25, GM1_STOP = 4u << 25;
const uint32_t GM2_WAITS = 1u << 14, GM2_RDY = 1u << 11, GM2_NAK = 1u << 10, GM2_ACTIVE = 1u << 9;

void gmbusReset(IDisp *d)
{
	wr(d, GMBUS1, GM1_CLR);
	wr(d, GMBUS1, 0);
	wr(d, GMBUS0, 0);
}

// Test builds only (never in one for users): a monitor that isn't there. IDISP_TEST_EDID names a header with the bytes of a
// recorded EDID, answered for port B, so a VM can have the chip as its only display with nothing plugged in.
#ifdef IDISP_TEST_EDID
const uint8_t testEdid[] = {
#include IDISP_TEST_EDID
};
#endif

// len: a multiple of 4, at most 128. seg: the 256 byte page of an EDID; it is told in the same transfer, a stop forgets it
bool gmbusRead(IDisp *d, uint32_t pin, uint8_t addr, uint8_t offset, uint8_t *buf, uint32_t len, uint8_t seg = 0)
{
#ifdef IDISP_TEST_EDID
	if (pin != 5 || addr != 0x50 || seg * 256u + offset + len > sizeof(testEdid)) return false;
	(void)d;
	for (uint32_t i = 0; i < len; i++) buf[i] = testEdid[seg * 256u + offset + i];
	return true;
#endif
	gmbusReset(d);
	wr(d, GMBUS0, pin);                // 100 kHz
	if (seg) {                         // i915 intel_gmbus.c (MIT): the byte, the cycle without a stop, the wait for its end
		wr(d, GMBUS3, seg);
		wr(d, GMBUS1, GM1_RDY | GM1_WAIT | 1u << 16 | 0x30u << 1);
		if (!wait(d, GMBUS2, GM2_WAITS | GM2_NAK, GM2_WAITS, 50000)) { gmbusReset(d); return false; }
	}
	wr(d, GMBUS1, GM1_RDY | GM1_INDEX | GM1_WAIT | (len << 16) | ((uint32_t)offset << 8) | ((uint32_t)addr << 1) | 1);
	for (uint32_t n = 0; n < len; n += 4) {
		uint32_t st = 0;
		for (int t = 0; t < 5000; t++) {
			st = rd(d, GMBUS2);
			if (st & (GM2_RDY | GM2_NAK)) break;
			usleep_(d, 10);
		}
		if (!(st & GM2_RDY) || (st & GM2_NAK)) { gmbusReset(d); return false; }
		uint32_t v = rd(d, GMBUS3);
		for (int i = 0; i < 4; i++) buf[n + i] = (uint8_t)(v >> (8 * i));
	}
	wr(d, GMBUS1, GM1_RDY | GM1_STOP);
	wait(d, GMBUS2, GM2_ACTIVE, 0, 10000);
	wr(d, GMBUS0, 0);
	return true;
}

// one AUX transaction: send tx, receive up to rxMax bytes (the first is the reply code); the count, or -1
int auxXfer(IDisp *d, const uint8_t *tx, int txLen, uint8_t *rx, int rxMax)
{
	// Haswell: channel A on the CPU, B..D on the PCH. Gen9: all on the CPU.
	uint32_t ctl = (d->gen == kIDHaswell && d->ddi > 0 ? 0xE4010u : 0x64010u) + D(d), data = ctl + 4;
	const uint32_t BUSY = 1u << 31, DONE = 1u << 30, ERRS = (1u << 28) | (1u << 25);
	if (!wait(d, ctl, BUSY, 0, 10000)) return -1;
	uint32_t common = DONE | ERRS | (1u << 26) | ((uint32_t)txLen << 20);
	if (d->gen == kIDHaswell) {
		uint32_t div = rd(d, ctl) & 0x7ff;
		if (!div) div = d->ddi ? 63 : 225;     // 2 MHz from the 125 MHz PCH clock / 450 MHz cdclk
		common |= (5u << 16) | div;            // precharge 10 us
	} else {
		common |= (31u << 5) | 31u;            // 32 sync pulses
	}
	for (int attempt = 0; attempt < 5; attempt++) {
		for (int i = 0; i < 20; i += 4) {
			uint32_t v = 0;
			for (int j = 0; j < 4; j++)
				if (i + j < txLen) v |= (uint32_t)tx[i + j] << (24 - 8 * j);
			wr(d, data + i, v);
		}
		wr(d, ctl, common | BUSY);
		wait(d, ctl, BUSY, 0, 10000);
		uint32_t st = rd(d, ctl);
		wr(d, ctl, common);                    // clears done and the error bits
		if (!(st & DONE) || (st & ERRS)) { usleep_(d, 500); continue; }
		int got = (st >> 20) & 0x1f;
		if (got > rxMax) got = rxMax;
		uint32_t v = 0;
		for (int i = 0; i < got; i++) {
			if (!(i & 3)) v = rd(d, data + i);
			rx[i] = (uint8_t)(v >> (24 - 8 * (i & 3)));
		}
		return got;
	}
	return -1;
}

// one AUX request with its retries on "defer". cmd: 0/1 I2C write/read (4: more to come), 8/9 DPCD write/read
bool aux(IDisp *d, uint8_t cmd, uint32_t addr, uint8_t *buf, int len)
{
	bool read = cmd & 1;
	for (int tries = 0; tries < 32; tries++) {
		uint8_t tx[20] = {(uint8_t)((cmd << 4) | (addr >> 16)), (uint8_t)(addr >> 8), (uint8_t)addr, (uint8_t)(len - 1)};
		uint8_t rx[20];
		int txLen = 4;
		if (!read) { for (int i = 0; i < len; i++) tx[4 + i] = buf[i]; txLen += len; }
		int got = auxXfer(d, tx, txLen, rx, read ? len + 1 : 2);
		if (got < 1) return false;
		uint8_t native = (rx[0] >> 4) & 3, i2c = (rx[0] >> 6) & 3;
		if (native == 2 || (!(cmd & 8) && i2c == 2)) { usleep_(d, 500); continue; }
		if (native || (!(cmd & 8) && i2c)) return false;
		if (read) {
			if (got != len + 1) return false;
			for (int i = 0; i < len; i++) buf[i] = rx[1 + i];
		}
		return true;
	}
	return false;
}

bool dpcdWr(IDisp *d, uint32_t addr, uint8_t v) { return aux(d, 8, addr, &v, 1); }

bool isDP(const IDisp *d) { return d->link == kIDDP || d->link == kIDMST; }

bool blockOK(const uint8_t *b)
{
	uint8_t sum = 0;
	for (int i = 0; i < 128; i++) sum = (uint8_t)(sum + b[i]);
	return !sum;
}

bool edidOK(const uint8_t *e) { return e[0] == 0 && e[1] == 0xff && e[6] == 0xff && e[7] == 0 && blockOK(e); }

bool edidBlock(IDisp *d, uint32_t pin, uint32_t n, uint8_t *b)
{
	uint8_t off = (uint8_t)(n * 128), seg = (uint8_t)(n / 2);
	if (!isDP(d)) return gmbusRead(d, pin, 0x50, off, b, 128, seg);
	if (seg && !aux(d, 4, 0x30, &seg, 1)) return false;
	if (!aux(d, 4, 0x50, &off, 1)) return false;
	for (int i = 0; i < 128; i += 16)
		if (!aux(d, i + 16 < 128 ? 5 : 1, 0x50, b + i, 16)) return false;
	return true;
}

bool edidOn(IDisp *d, uint32_t pin)
{
	for (uint8_t &b : d->sink.edid) b = 0;
	d->sink.edidLen = 128;
	for (int tries = 0; tries < 3; tries++) {
		if (!edidBlock(d, pin, 0, d->sink.edid) || !edidOK(d->sink.edid)) continue;
		uint8_t *e = d->sink.edid;
		uint32_t blocks = 1u + e[126];
		for (uint32_t n = 1; n < blocks && n < sizeof(d->sink.edid) / 128; n++) {
			uint8_t *b = e + 128 * n;
			bool ok = false;
			for (int again = 0; again < 3 && !ok; again++) ok = edidBlock(d, pin, n, b) && blockOK(b);
			if (!ok) {                                 // the modes of the blocks before it are still good
				LOG(d, "EDID block %u of %u can't be read", n, blocks);
				for (int i = 0; i < 128; i++) b[i] = 0;
				break;
			}
			d->sink.edidLen = 128 * (n + 1);
			// HDMI Forum: a sink with more blocks than old readers bear says so here
			if (n == 1 && b[0] == 2 && b[4] == 0xe2 && b[5] == 0x78 && b[6]) blocks = 1u + b[6];
		}
		return true;
	}
	d->sink.edidLen = 0;
	return false;
}

// ---- reading the running state back
uint32_t wrpllKHz(uint32_t v)
{
	uint32_t r = v & 0xff, p = (v >> 8) & 0x3f, n = (v >> 16) & 0xff;
	uint32_t ref = ((v >> 28) & 3) == 3 ? 2700000 : 135000;     // the LCPLL, else the 135 MHz reference (not ULT)
	return r && p ? (ref * n / 10) / (p * r) * 2 * (ref == 2700000 ? 1 : 10) : 0;
}

void readState(IDisp *d, IDState *s)
{
	uint32_t t = T(d), p = P(d), pf = PF(d);
	*s = IDState{};
	s->clkSel = rd(d, PORT_CLK_SEL + 4 * d->ddi);
	uint32_t sel = s->clkSel >> 29;
	if (sel == 4 || sel == 5) { s->pll = rd(d, WRPLL[sel - 4]); s->pclkKHz = wrpllKHz(s->pll); }
	s->htotal = rd(d, HTOTAL + t); s->hblank = rd(d, HBLANK + t); s->hsync = rd(d, HSYNC + t);
	s->vtotal = rd(d, VTOTAL + t); s->vblank = rd(d, VBLANK + t); s->vsync = rd(d, VSYNC + t);
	s->pipesrc = rd(d, PIPESRC + p);
	s->mult = d->trans == 3 ? 0 : rd(d, MULT + t);
	s->funcCtl = rd(d, FUNC_CTL + t);
	s->conf = rd(d, CONF + t) & ~(3u << 30);
	s->bufCtl = rd(d, BUF_CTL + D(d)) & ~(ON | BUF_IDLE | 1u);
	s->dpTpCtl = rd(d, TP_CTL + D(d));
	for (int i = 0; i < 20; i++) s->trans[i] = rd(d, BUF_TRANS + 0x60 * d->ddi + 4 * i);
	if (isDP(d)) {
		s->dataM = rd(d, DATA_M + t); s->dataN = rd(d, DATA_N + t);
		s->linkM = rd(d, LINK_M + t); s->linkN = rd(d, LINK_N + t);
		s->msa = rd(d, MSA_MISC + t);
		s->rateKHz = sel == 0 ? 540000 : sel == 1 ? 270000 : sel == 2 ? 162000 : 0;
		s->lanes = ((s->funcCtl >> 1) & 7) + 1;
		if (s->lanes > 4) s->lanes = 4;            // there are no more: the training's tables end there
		s->enhanced = s->dpTpCtl & TP_ENHANCED;
		if (s->linkN) s->pclkKHz = (uint32_t)((uint64_t)s->rateKHz * s->linkM / s->linkN);
	}
	s->pfCtl = rd(d, PF_CTL + pf); s->pfPos = rd(d, PF_POS + pf); s->pfSize = rd(d, PF_SIZE + pf);
	s->planeCtl = rd(d, PLANE_CTL + p); s->planeStride = rd(d, PLANE_STRIDE + p);
	s->planeSurf = rd(d, PLANE_SURF + p); s->planeLinOff = rd(d, PLANE_LINOFF + p); s->planeOff = rd(d, PLANE_OFF + p);
	s->wmPipe = rd(d, WM_PIPE[d->pipe]);
	for (int i = 0; i < 3; i++) { s->wmLP[i] = rd(d, WM_LP[i]); s->wmSpr[i] = rd(d, WM_SPR[i]); }
	s->linetime = rd(d, LINETIME + 4 * d->pipe);
	s->dipCtl = d->trans == 3 ? 0 : rd(d, DIP_CTL + t);
	for (int i = 0; i < 8 && d->trans != 3; i++) s->avi[i] = rd(d, DIP_AVI + t + 4 * i);
}

void timingFrom(const IDState &s, FBMode *m)
{
	*m = FBMode{};
	uint32_t ha = (s.htotal & 0x1fff) + 1, va = (s.vtotal & 0x1fff) + 1;
	m->hActive = (uint16_t)ha;
	m->hBlank = (uint16_t)(((s.htotal >> 16) & 0x1fff) + 1 - ha);
	m->hSyncOff = (uint16_t)((s.hsync & 0x1fff) + 1 - ha);
	m->hSyncW = (uint16_t)(((s.hsync >> 16) & 0x1fff) - (s.hsync & 0x1fff));
	m->vActive = (uint16_t)va;
	m->vBlank = (uint16_t)(((s.vtotal >> 16) & 0x1fff) + 1 - va);
	m->vSyncOff = (uint16_t)((s.vsync & 0x1fff) + 1 - va);
	m->vSyncW = (uint16_t)(((s.vsync >> 16) & 0x1fff) - (s.vsync & 0x1fff));
	m->hSyncPos = (s.funcCtl >> 16) & 1;
	m->vSyncPos = (s.funcCtl >> 17) & 1;
	m->pclkKHz = s.pclkKHz ? s.pclkKHz : (uint32_t)((uint64_t)(ha + m->hBlank) * (va + m->vBlank) * 60 / 1000);
	m->srcW = ((s.pipesrc >> 16) & 0x1fff) + 1;
	m->srcH = (s.pipesrc & 0x1fff) + 1;
	m->scaled = m->srcW != ha || m->srcH != va;
}

// ---- DisplayPort
void dpLink(IDisp *d, IDState *s, const IDDpLink &l)
{
	s->rateKHz = l.rateKHz;
	s->lanes = l.lanes;
	s->clkSel = (l.rateKHz == 540000 ? 0u : l.rateKHz == 270000 ? 1u : 2u) << 29;   // LCPLL 2700, 1350, 810
	s->funcCtl = (s->funcCtl & ~0xeu) | ((l.lanes - 1) << 1);
	s->bufCtl = d->lanesKeep | ((l.lanes - 1) << 1);
	idDpMN(s->pclkKHz, l, &s->dataM, &s->dataN, &s->linkM, &s->linkN);
}

// the receiver's wishes for the next voltage swing and pre-emphasis: every lane gets the highest one asked for
void dpAdjust(const uint8_t st[6], uint32_t lanes, uint8_t *swing, uint8_t *pre)
{
	uint8_t v = 0, p = 0;
	for (uint32_t i = 0; i < lanes; i++) {
		uint8_t a = (uint8_t)(st[4 + i / 2] >> (4 * (i & 1)));
		if ((a & 3) > v) v = a & 3;
		if (((a >> 2) & 3) > p) p = (a >> 2) & 3;
	}
	if (v > 2) v = 2;
	if (p > kMaxPre[v]) p = kMaxPre[v];
	*swing = v;
	*pre = p;
}

bool dpDrive(IDisp *d, const IDState *s, uint8_t pattern, uint8_t swing, uint8_t pre)
{
	wr(d, BUF_CTL + D(d), ON | s->bufCtl | ((uint32_t)kDPIndex[swing][pre] << 24));
	post(d, BUF_CTL + D(d));
	uint8_t b[5] = {pattern};
	uint8_t lane = (uint8_t)(swing | (swing == 2 ? 4 : 0) | (pre << 3) | (pre >= kMaxPre[swing] ? 0x20 : 0));
	for (uint32_t i = 0; i < s->lanes; i++) b[1 + i] = lane;
	return aux(d, 8, 0x102, b, 1 + (int)s->lanes);
}

bool dpLanes(const uint8_t st[6], uint32_t lanes, uint8_t want)
{
	for (uint32_t i = 0; i < lanes; i++)
		if (((st[i / 2] >> (4 * (i & 1))) & want) != want) return false;
	return want == 1 || (st[2] & 1);          // channel equalization also wants the lanes aligned
}

}

bool idLinkLost(IDisp *d)
{
	uint8_t st[6];
	return d->on && d->link == kIDDP && aux(d, 9, 0x202, st, 6) && !dpLanes(st, d->cur.lanes, 7);
}

namespace {
bool dpTrain(IDisp *d, const IDState *s)
{
	uint32_t tp = TP_CTL + D(d);
	uint8_t st[6], swing = 0, pre = 0, cfg[2] = {(uint8_t)(s->rateKHz / 27000), (uint8_t)(s->lanes | (s->enhanced ? 0x80 : 0))};
	uint8_t spread[2] = {0, 1};
	dpcdWr(d, 0x600, 1);                       // receiver to D0
	usleep_(d, 1000);
	if (!aux(d, 8, 0x100, cfg, 2) || !aux(d, 8, 0x107, spread, 2)) { LOG(d, "dp: the monitor doesn't answer"); return false; }
	uint32_t ctl = ON | (s->enhanced ? TP_ENHANCED : 0);
	wr(d, tp, ctl | TP_PAT1);
	post(d, tp);
	wr(d, BUF_CTL + D(d), ON | s->bufCtl);
	post(d, BUF_CTL + D(d));
	usleep_(d, 600);
	bool cr = false;
	int same = 0;
	for (int i = 0; i < 20 && !cr; i++) {
		if (!dpDrive(d, s, 0x21, swing, pre)) return false;
		usleep_(d, 100);
		if (!aux(d, 9, 0x202, st, 6)) return false;
		if (dpLanes(st, s->lanes, 1)) { cr = true; break; }
		uint8_t v = swing, p = pre;
		dpAdjust(st, s->lanes, &swing, &pre);
		same = v == swing && p == pre ? same + 1 : 0;
		if (same >= 4) break;
	}
	bool eq = false;
	if (cr) {
		bool tps3 = d->sink.dpcd[2] & 0x40;
		wr(d, tp, ctl | (tps3 ? TP_PAT3 : TP_PAT2));
		post(d, tp);
		uint32_t w = d->sink.dpcd[14] & 0x7f, us = w ? 4000u * (w < 4 ? w : 4) : 400;      // 4 is the most there is
		for (int i = 0; i < 6 && !eq; i++) {
			if (!dpDrive(d, s, tps3 ? 0x23 : 0x22, swing, pre)) return false;
			usleep_(d, us);
			if (!aux(d, 9, 0x202, st, 6) || !dpLanes(st, s->lanes, 1)) break;
			eq = dpLanes(st, s->lanes, 7);
			if (!eq) dpAdjust(st, s->lanes, &swing, &pre);
		}
	}
	LOG(d, "dp: %u lanes at %u kHz: clock recovery %s, equalization %s (swing %u, pre-emphasis %u)", s->lanes, s->rateKHz,
	    cr ? "ok" : "FAILED", eq ? "ok" : "FAILED", swing, pre);
	if (eq) {
		wr(d, tp, ctl | TP_IDLE);
		if (!wait(d, TP_STATUS + D(d), TP_IDLE_DONE, TP_IDLE_DONE, 2000)) LOG(d, "dp: no idle patterns");
	}
	dpcdWr(d, 0x102, 0);
	if (eq) wr(d, tp, ctl | TP_NORMAL);
	return eq;
}

// ---- the clock
// The display PLL and the port's own, from registers that need neither. Haswell's WRPLL has no lock bit, only the
// enable bit; the display PLL, its reference, has one. DisplayPort takes its clock from the display PLL directly.
bool clockFor(const IDisp *d, uint32_t clkSel)
{
	if ((rd(d, LCPLL) & (3u << 30 | 1u << 21)) != 1u << 30) return false;
	uint32_t sel = clkSel >> 29;
	return sel <= 2 || ((sel == 4 || sel == 5) && rd(d, WRPLL[sel - 4]) & ON);
}

// A pipe somebody else left on, by its transcoder's FUNC_CTL: is it certain that nothing clocks its port? Then its timings, its
// plane and its cursor are not to be touched: such a register may never answer. (CONF and FUNC_CTL are asked of every pipe, on or off)
bool noClock(const IDisp *d, uint32_t trans, uint32_t func)
{
	if (d->gen != kIDHaswell) return false;
	if ((rd(d, LCPLL) & (3u << 30 | 1u << 21)) != 1u << 30) return true;
	const uint32_t port = trans == 3 ? 0 : func >> 28 & 7;
	if (port > 4) return true;
	const uint32_t sel = rd(d, PORT_CLK_SEL + 4 * port) >> 29;
	return sel == 7 || ((sel == 4 || sel == 5) && !(rd(d, WRPLL[sel - 4]) & ON)) || (sel == 3 && !(rd(d, SPLL) & ON));
}

// before an output that is said to run is touched. A PLL that went off gets one try to come back
bool clockSafe(IDisp *d)
{
	if (d->dead) return false;
	if (idClockOn(d)) return true;
	uint32_t sel = d->cur.clkSel >> 29;
	if ((sel == 4 || sel == 5) && d->cur.pll & ON && rd(d, PORT_CLK_SEL + 4 * d->ddi) == d->cur.clkSel) {
		wr(d, WRPLL[sel - 4], d->cur.pll);
		usleep_(d, 20);
		if (idClockOn(d)) { LOG(d, "PLL %u was off under the running pipe, on again", sel - 3); return true; }
	}
	d->dead = true;
	LOG(d, "the clock went off under the running pipe (LCPLL %08x, port clock %08x): the display is left alone from here on",
	    rd(d, LCPLL), rd(d, PORT_CLK_SEL + 4 * d->ddi));
	return false;
}

// ---- off and on
void linkOff(IDisp *d)
{
	uint32_t b = BUF_CTL + D(d);
	wr(d, TRANS_CLK_SEL + 4 * d->trans, 0);
	bool ran = rd(d, b) & ON;
	rmw(d, b, ON, 0);
	if (isDP(d)) rmw(d, TP_CTL + D(d), ON, 0);
	if (ran && !wait(d, b, BUF_IDLE, BUF_IDLE, 1000)) LOG(d, "port %c doesn't go idle", 'A' + d->ddi);
	wr(d, PORT_CLK_SEL + 4 * d->ddi, CLK_NONE);
	post(d, PORT_CLK_SEL + 4 * d->ddi);
}

// Several outputs on Haswell. PRM vol. 11a (display), "Pseudo-code for Recommended PLL Selection": HDMI and DVI take one of the
// two WRPLLs, DisplayPort the display PLL, which any number of ports may use
IDisp *pllUser(const IDisp *d, uint32_t sel)          // another output that runs from this WRPLL
{
	for (uint32_t i = 0; i < kIDOuts; i++) if (IDisp *o = other(d, i)) if (o->on && o->cur.clkSel >> 29 == sel) return o;
	return nullptr;
}

// The table of changes there: a WRPLL's dividers stay while any port runs from it, so a port may join one that has the same.
// That comes first: it leaves the second one for a monitor that needs another rate
bool pickPll(const IDisp *d, IDState *s)
{
	uint32_t sel = s->clkSel >> 29;
	if (sel != 4 && sel != 5) return true;
	int found = -1;
	for (int i = 0; i < 2; i++) if (const IDisp *o = pllUser(d, 4 + i)) if (o->cur.pll == s->pll) found = i;
	if (found < 0 && !pllUser(d, sel)) return true;
	if (found < 0) found = pllUser(d, 9 - sel) ? -1 : (int)(5 - sel);
	if (found < 0) return false;
	s->clkSel = CLK_WRPLL1 + ((uint32_t)found << 29);
	return true;
}

// what the plane reads: more than the pixel clock if the panel fitter makes the picture smaller
uint32_t readsKHz(const IDState &s)
{
	uint64_t k = s.pclkKHz;
	const uint32_t sw = (s.pipesrc >> 16) + 1, sh = (s.pipesrc & 0xffff) + 1, w = s.pfSize >> 16, h = s.pfSize & 0xffff;
	if (s.pfCtl & ON && w && sw > w) k = k * sw / w;
	if (s.pfCtl & ON && h && sh > h) k = k * sh / h;
	return (uint32_t)k;
}

// PRM vol. 11a, "Display Resolution Capabilities": three screens with four 32 bit planes of 3840x2160 at 30 Hz (297 MHz) need no
// more than one channel of DDR3-1333, the slowest memory there is for this chip
const uint32_t kHswPixelsKHz = 4 * 297000;

// may this mode run beside the others? Alone every mode goes, as ever
bool hswFits(IDisp *d, IDState *s)
{
	const char *why = nullptr;
	uint64_t sum = readsKHz(*s);
	if (othersOn(d)) {
		const uint32_t wm = up(up(sum * 4 * idChip(d)->memLat[0], 10000), 64) + 2;       // as idHswWatermarks(), which cuts it off at 127
		for (uint32_t i = 0; i < kIDOuts; i++) if (const IDisp *o = other(d, i)) if (o->on) sum += readsKHz(o->cur);
		if (!pickPll(d, s)) why = "both PLLs run at other rates";
		else if (sum > kHswPixelsKHz || wm > 127) why = "its pixels and the other monitors' are more than the memory is sure to give";
	}
	if (why && !d->tight) LOG(d, "output %u stays as it is: %u kHz: %s", d->num, s->pclkKHz, why);
	d->tight = why;
	return !why;
}

// PRM vol. 11b: with several pipes the low power watermarks' maxima are smaller (primary 256 lines, not 768) and one set has to do for
// all pipes. They stay off then; the pipes' own watermarks (WM_PIPE) are always enough
void lpOff(IDisp *d)
{
	bool was = false;
	for (int i = 2; i >= 0; i--) {
		uint32_t v = rd(d, WM_LP[i]);
		if (v & ON) { wr(d, WM_LP[i], v & ~ON); was = true; }
	}
	if (was) usleep_(d, 45000);                        // a frame at 24 Hz: the running pipe has taken it
}

// one output is left: it may use them again
void lpAlone(IDisp *d)
{
	if (d->on || othersOn(d) != 1) return;
	for (uint32_t n = 0; n < kIDOuts; n++) {
		IDisp *o = other(d, n);
		if (!o || !o->on || !idClockOn(o)) continue;
		for (int i = 0; i < 3; i++) { wr(o, WM_SPR[i], o->cur.wmSpr[i]); wr(o, WM_LP[i], o->cur.wmLP[i]); }
	}
}

// PRM vol. 11a, sequences for HDMI and DisplayPort, notes: from one pipe to several, the new pipe's planes wait for two vertical blanks
// of the pipe that runs already
void firstPipesBlanks(IDisp *d)
{
	if (othersOn(d) != 1) return;
	for (uint32_t i = 0; i < kIDOuts; i++) {
		IDisp *o = other(d, i);
		if (!o || !o->on) continue;
		uint32_t us = 0;
		if (idClockOn(o)) {
			const uint32_t n = rd(o, FRMCNT + P(o));
			while (us < 100000 && idClockOn(o) && rd(o, FRMCNT + P(o)) - n < 2) { usleep_(d, 100); us += 100; }
		} else usleep_(d, 90000);
		if (us >= 100000) LOG(d, "pipe %c gives no vblanks", 'A' + o->pipe);
	}
}

void outputOff(IDisp *d)
{
	uint32_t t = T(d), p = P(d);
	if (d->on) {
		if (!clockSafe(d)) return;
		if (!d->underrun && rd(d, ERR_INT) & 1u << (3 * d->pipe)) LOG(d, "pipe %c: FIFO UNDERRUN while it ran", 'A' + d->pipe);
		// self refresh off before anything that changes what the pipe needs
		for (int i = 2; i >= 0; i--) {
			uint32_t v = rd(d, WM_LP[i]);
			if (v & ON) wr(d, WM_LP[i], v & ~ON);
		}
		if (rd(d, FBC_CTL) & ON) rmw(d, FBC_CTL, ON, 0);
		wr(d, CURCNTR + p, 0);
		wr(d, CURBASE + p, 0);
		if (rd(d, SPR_CTL + p) & ON) { wr(d, SPR_CTL + p, 0); wr(d, SPR_SURF + p, 0); }
		rmw(d, PLANE_CTL + p, ON, 0);
		wr(d, PLANE_SURF + p, rd(d, PLANE_SURF + p));      // latches at the next vblank
		usleep_(d, 45000);                                 // one frame at 24 Hz: the plane is off before the pipe is
		rmw(d, CONF + t, ON, 0);
		if (!wait(d, CONF + t, 1u << 30, 0, 100000)) LOG(d, "pipe %c doesn't stop", 'A' + d->pipe);
		rmw(d, FUNC_CTL + t, ON | (7u << 28) | (7u << 24), 0);
		wr(d, PF_CTL + PF(d), 0);
		wr(d, PF_SIZE + PF(d), 0);
	}
	if (isDP(d)) dpcdWr(d, 0x600, 2);                  // before the port goes off, or the monitor reports a lost link
	else wr(d, DIP_CTL + t, 0);
	linkOff(d);
	if (((d->cur.clkSel >> 29) == 4 || (d->cur.clkSel >> 29) == 5) && !pllUser(d, d->cur.clkSel >> 29)) rmw(d, WRPLL[(d->cur.clkSel >> 29) - 4], ON, 0);
	d->on = false;
}

// The port on its clock, and read back: behind a write that was lost everything after it would run without one
bool portClock(IDisp *d, const IDState *s)
{
	wr(d, PORT_CLK_SEL + 4 * d->ddi, s->clkSel);
	const uint32_t v = rd(d, PORT_CLK_SEL + 4 * d->ddi);
	if (v >> 29 == s->clkSel >> 29) return true;
	LOG(d, "port %c's clock holds %08x, not %08x: the pipe stays off", 'A' + d->ddi, v, s->clkSel);
	return false;
}

bool outputOn(IDisp *d, IDState *s)
{
	uint32_t t = T(d), p = P(d), b = BUF_CTL + D(d), sel = s->clkSel >> 29;
	rmw(d, WELL_DRIVER, 0, ON);
	if (!wait(d, WELL_DRIVER, 1u << 30, 1u << 30, 20000)) { LOG(d, "display power well doesn't come on"); return false; }
	if (!(rd(d, VGA_CTL) & ON)) wr(d, VGA_CTL, ON);
	// right after a system sleep the display PLL may still be locking. If it doesn't get there, clockFor() refuses below
	wait(d, LCPLL, 3u << 30 | 1u << 21, 1u << 30, 5000);
	if (othersOn(d)) lpOff(d);

	if (sel == 4 || sel == 5) {
		if (!pllUser(d, sel)) {                    // else it runs as we need it (pickPll), and must not be written
			wr(d, WRPLL[sel - 4], s->pll);
			usleep_(d, 20);
		}
		// a pipe or port that is switched on without a clock may never answer a register read again, and the CPU that
		// reads hangs with it: no frame counter to watch then. So the PLL is checked before anything uses it
		if (!(s->pll & ON) || rd(d, WRPLL[sel - 4]) != s->pll || !clockFor(d, s->clkSel)) {
			LOG(d, "PLL %u holds %08x, not %08x: the pipe stays off", sel - 3, rd(d, WRPLL[sel - 4]), s->pll);
			return false;
		}
	} else if (!clockFor(d, s->clkSel)) {
		LOG(d, "no clock for port %c (%08x): the pipe stays off", 'A' + d->ddi, s->clkSel);
		return false;
	}
	for (int i = 0; i < 20; i++) wr(d, BUF_TRANS + 0x60 * d->ddi + 4 * i, s->trans[i]);
	if (!portClock(d, s)) return false;
	if (isDP(d)) {
		// the slowest link that is wide enough first; if the cable or monitor doesn't take it, the next one
		for (uint32_t skip = 0;; ) {
			if (dpTrain(d, s)) break;
			linkOff(d);
			IDDpLink l;
			uint32_t rate = d->sink.dpcd[1] * 27000u, lanes = d->sink.dpcd[2] & 0x1f;
			if (s == &d->fw || !idDpPick(s->pclkKHz, rate, lanes, ++skip, &l)) return false;
			dpLink(d, s, l);
			if (!portClock(d, s)) return false;
		}
	}
	wr(d, TRANS_CLK_SEL + 4 * d->trans, (uint32_t)(d->ddi + 1) << 29);
	if (!isDP(d) && s->dipCtl) {
		for (int i = 0; i < 8; i++) wr(d, DIP_AVI + t + 4 * i, s->avi[i]);
		wr(d, DIP_CTL + t, s->dipCtl);
	}

	wr(d, PIPESRC + p, s->pipesrc);
	if (isDP(d)) {
		wr(d, DATA_M + t, s->dataM); wr(d, DATA_N + t, s->dataN);
		wr(d, LINK_M + t, s->linkM); wr(d, LINK_N + t, s->linkN);
		wr(d, MSA_MISC + t, s->msa);
	}
	wr(d, HTOTAL + t, s->htotal); wr(d, HBLANK + t, s->hblank); wr(d, HSYNC + t, s->hsync);
	wr(d, VTOTAL + t, s->vtotal); wr(d, VBLANK + t, s->vblank); wr(d, VSYNC + t, s->vsync);
	wr(d, MULT + t, s->mult);
	wr(d, CONF + t, s->conf);
	wr(d, PF_CTL + PF(d), s->pfCtl); wr(d, PF_POS + PF(d), s->pfPos); wr(d, PF_SIZE + PF(d), s->pfSize);
	wr(d, LINETIME + 4 * d->pipe, s->linetime);
	wr(d, WM_PIPE[d->pipe], s->wmPipe);

	wr(d, ERR_INT, 1u << (3 * d->pipe));               // forget old underruns
	d->on = true;                                      // from here on the pipe needs its clock, also on the way out
	wr(d, FUNC_CTL + t, s->funcCtl | ON);
	wr(d, CONF + t, s->conf | ON);
	post(d, CONF + t);
	if (!isDP(d)) {
		wr(d, b, s->bufCtl | ON);
		post(d, b);
		usleep_(d, 600);
	}
	firstPipesBlanks(d);
	wr(d, PLANE_LINOFF + p, s->planeLinOff);
	wr(d, PLANE_OFF + p, s->planeOff);
	wr(d, PLANE_STRIDE + p, s->planeStride);
	wr(d, PLANE_CTL + p, s->planeCtl | ON);
	wr(d, PLANE_SURF + p, s->planeSurf);
	post(d, PLANE_SURF + p);
	uint32_t mHz = 0;
	if (!idRunning(d, &mHz)) { LOG(d, "pipe %c: no vblank", 'A' + d->pipe); return false; }
	if (!othersOn(d)) for (int i = 0; i < 3; i++) { wr(d, WM_SPR[i], s->wmSpr[i]); wr(d, WM_LP[i], s->wmLP[i]); }
	usleep_(d, 20000);
	bool under = d->underrun = rd(d, ERR_INT) & (1u << (3 * d->pipe));
	LOG(d, "pipe %c on port %c: %ux%u at %u.%03u Hz, %u kHz%s", 'A' + d->pipe, 'A' + d->ddi, (s->htotal & 0x1fff) + 1,
	    (s->vtotal & 0x1fff) + 1, mHz / 1000, mHz % 1000, s->pclkKHz, under ? ", FIFO UNDERRUN" : "");
	return true;
}

} // namespace

bool idi::auxDo(IDisp *d, uint8_t cmd, uint32_t addr, uint8_t *buf, int len) { return aux(d, cmd, addr, buf, len); }
bool idi::dpTrainLink(IDisp *d, const IDState *s) { return dpTrain(d, s); }

// ---- PLL
// Out = 2 * LC * N / (P * R) with LC = 2700 MHz and N, R in halves. The reference (LC / R) must be 48..400 MHz and
// the VCO 2400..4800 MHz. Within the ppm budget of a clock the highest reference * VCO wins, outside it the closest.
// maxPpm: how far from it may a clock land for that's sake: 59.94 beside 60 Hz are 1000 ppm apart
bool idHswWrpll(uint32_t clockHz, IDPll *out, uint32_t maxPpm)
{
	static const uint32_t exact[] = {
		25175000, 25200000, 27000000, 27027000, 37762500, 37800000, 40500000, 40541000, 54000000, 54054000, 59341000,
		59400000, 72000000, 74176000, 74250000, 81000000, 81081000, 89012000, 89100000, 108000000, 108108000, 111264000,
		111375000, 148352000, 148500000, 162000000, 162162000, 222525000, 222750000, 296703000, 297000000,
	};
	static const struct { uint32_t hz, ppm; } loose[] = {
		{233500000, 1500}, {245250000, 1500}, {247750000, 1500}, {253250000, 1500}, {298000000, 1500}, {169128000, 2000},
		{169500000, 2000}, {179500000, 2000}, {202000000, 2000}, {256250000, 4000}, {262500000, 4000}, {270000000, 4000},
		{272500000, 4000}, {273750000, 4000}, {280750000, 4000}, {281250000, 4000}, {286000000, 4000}, {291750000, 4000},
		{267250000, 5000}, {268500000, 5000},
	};
	const uint64_t LC = 2700, LC2K = LC * 2000;
	uint64_t f = clockHz / 100, budget = 1000;
	*out = IDPll{};
	if (clockHz < 20000000 || clockHz > 300000000) return false;
	for (uint32_t c : exact) if (c == clockHz) budget = 0;
	for (const auto &c : loose) if (c.hz == clockHz) budget = c.ppm;
	if (budget > maxPpm) budget = maxPpm;
	uint64_t bp = 0, bn = 0, br = 0;
	for (uint64_t r = LC * 2 / 400 + 1; r <= LC * 2 / 48; r++)
		for (uint64_t n = 2400 * r / LC + 1; n <= 4800 * r / LC; n++)
			for (uint64_t p = 2; p <= 64; p += 2) {
				bool take = !bp;
				if (!take) {
					uint64_t want = f * p * r, got = LC2K * n, bwant = f * bp * br, bgot = LC2K * bn;
					uint64_t diff = want > got ? want - got : got - want, bdiff = bwant > bgot ? bwant - bgot : bgot - bwant;
					bool ok = want * budget >= 1000000 * diff, bok = bwant * budget >= 1000000 * bdiff;
					if (!ok && !bok) take = bp * br * diff < p * r * bdiff;
					else if (ok && !bok) take = true;
					else if (ok && bok) take = n * br * br > bn * r * r;
				}
				if (take) { bp = p; bn = n; br = r; }
			}
	out->ctl = ON | (3u << 28) | (uint32_t)(bn << 16) | (uint32_t)((bp & 0x3f) << 8) | (uint32_t)br;
	out->kHz = wrpllKHz(out->ctl);
	return bp < 64;
}

// ---- watermarks
void idHswLatencies(uint32_t lo, uint32_t hi, uint16_t lat[5])
{
	// level 0 in 0.1 us, the others in 0.5 us; everything to 0.1 us
	uint32_t wm0 = hi >> 24;
	lat[0] = (uint16_t)(wm0 ? wm0 : lo & 0xf);
	lat[1] = (uint16_t)(((lo >> 4) & 0xff) * 5);
	lat[2] = (uint16_t)(((lo >> 12) & 0xff) * 5);
	lat[3] = (uint16_t)(((lo >> 20) & 0x1ff) * 5);
	lat[4] = (uint16_t)((hi & 0x1ff) * 5);
}

// one pipe, one 32 bpp plane and, if asked, a 64 pixel cursor; the whole FIFO (768 lines of 64 bytes) is that pipe's
void idHswWatermarks(uint32_t pclk, uint32_t htotal, uint32_t width, const uint16_t lat[5], bool cursor, IDWm *out)
{
	uint32_t pri[5], cur[5], fbc[5];
	bool ok[5], fbcOK = true, run = true;
	for (int l = 0; l < 5; l++) {
		uint32_t byRate = up(up((uint64_t)pclk * 4 * lat[l], 10000), 64) + 2;
		uint32_t lines = (uint32_t)((uint64_t)lat[l] * pclk / ((uint64_t)htotal * 10000)) + 1;
		uint32_t byLine = up((uint64_t)lines * width * 4, 64) + 2;
		pri[l] = l ? smaller(byRate, byLine) : byRate;
		cur[l] = cursor ? up((uint64_t)lines * 64 * 4, 64) + 2 : 0;
		fbc[l] = up((uint64_t)pri[l] * 64, width * 4) + 2;
		ok[l] = lat[l] && pri[l] <= (l ? 768u : 127u) && cur[l] <= (l ? 255u : 63u);
		if (!l) continue;
		run = run && ok[l];                        // a level is only usable if all below it are
		ok[l] = run;
		if (fbc[l] > 15) { if (run) fbcOK = false; fbc[l] = 0; }
	}
	(void)fbcOK;                                   // frame buffer compression is never on
	out->pipe = smaller(pri[0], 127) << 16 | smaller(cur[0], 63);
	for (int i = 1; i <= 3; i++) {
		int l = i + (i >= 2 && ok[4] ? 1 : 0);     // levels 1, 2, 3 or, with level 4 usable, 1, 3, 4
		out->lp[i - 1] = (ok[l] ? ON | (uint32_t)(2 * l) << 24 | fbc[l] << 20 | pri[l] << 8 | cur[l] : 0);
	}
}

// ---- DisplayPort link
bool idDpPick(uint32_t pclk, uint32_t maxRate, uint32_t maxLanes, uint32_t skip, IDDpLink *out)
{
	static const uint32_t rates[3] = {162000, 270000, 540000};
	if (maxLanes > 4) maxLanes = 4;
	for (uint32_t r : rates)
		for (uint32_t l = 1; l <= maxLanes; l *= 2) {
			if (r > maxRate || (uint64_t)pclk * 3 > (uint64_t)r * l) continue;   // 24 bpp, a byte per symbol
			if (skip) { skip--; continue; }
			out->rateKHz = r;
			out->lanes = l;
			return true;
		}
	return false;
}

static void ratio(uint64_t m, uint64_t n, uint32_t *om, uint32_t *on)
{
	uint64_t N = 1;
	while (N < n && N < 0x800000) N <<= 1;
	uint64_t M = m * N / n;
	while (M > 0xffffff || N > 0xffffff) { M >>= 1; N >>= 1; }
	*om = (uint32_t)M;
	*on = (uint32_t)N;
}

void idDpMN(uint32_t pclk, const IDDpLink &l, uint32_t *dataM, uint32_t *dataN, uint32_t *linkM, uint32_t *linkN)
{
	ratio((uint64_t)pclk * 24, (uint64_t)l.rateKHz * l.lanes * 8, dataM, dataN);
	*dataM |= 63u << 25;                           // transfer unit of 64
	ratio(pclk, l.rateKHz, linkM, linkN);
}

// ---- HDMI
void idAviInfoframe(const FBMode &m, uint8_t vic, bool fullRangeSel, uint32_t dw[8])
{
	uint8_t b[32] = {0x82, 2, 13, 0};              // b[3]: the hardware's ECC
	uint8_t *p = b + 4;                            // p[0] checksum, p[1].. data
	bool wide = (uint32_t)m.hActive * 9 == (uint32_t)m.vActive * 16;
	bool four3 = (uint32_t)m.hActive * 3 == (uint32_t)m.vActive * 4;
	p[1] = 0x10 | 0x02;                            // RGB, active format valid, no overscan
	p[2] = (uint8_t)((wide ? 0x20 : four3 ? 0x10 : 0) | 0x08);
	p[3] = fullRangeSel ? 0x08 : 0;                // full range
	p[4] = vic;
	uint8_t sum = 0;
	for (uint8_t v : b) sum = (uint8_t)(sum + v);
	p[0] = (uint8_t)(0x100 - sum);
	for (int i = 0; i < 8; i++)
		dw[i] = b[4 * i] | (uint32_t)b[4 * i + 1] << 8 | (uint32_t)b[4 * i + 2] << 16 | (uint32_t)b[4 * i + 3] << 24;
}

// ---- the output
static void readLimits(IDisp *d)
{
	uint32_t lc = rd(d, LCPLL);
	idChip(d)->cdclkKHz = (rd(d, FUSE_STRAP) & (1u << 24)) || !(lc & (3u << 26)) ? 450000 : 540000;
	// off, not locked, or the display runs from the FCLK: a low power state that is not ours to end
	if ((lc & (3u << 30 | 3u << 21)) != 1u << 30) idChip(d)->cdclkKHz = 0;
	idHswLatencies(rd(d, SSKPD), rd(d, SSKPD + 4), idChip(d)->memLat);
}

// for a chip in a state nobody knows, a driver that died in the middle of a mode set for example. The order is
// outputOff()'s, for everything at once: planes, pipes, transcoders, ports, their clocks, PLLs. The laptop panel (its
// power has an order of its own) and the PCH's VGA link are left out.
void idAllOff(IDisp *d)
{
	if (d->gen == kIDGen9) gen9AllOff(d);
	if (d->gen != kIDHaswell || d->ultULX) return;
	bool any = false;
	for (int i = 2; i >= 0; i--) if (rd(d, WM_LP[i]) & ON) wr(d, WM_LP[i], rd(d, WM_LP[i]) & ~ON);
	if (rd(d, FBC_CTL) & ON) rmw(d, FBC_CTL, ON, 0);
	for (uint32_t p = 0; p < 0x3000; p += 0x1000) {
		if (!(rd(d, CONF + p) & ON)) continue;
		any = true;
		if (noClock(d, p >> 12, rd(d, FUNC_CTL + p))) { LOG(d, "pipe %c is on without a clock", 'A' + (int)(p >> 12)); continue; }
		wr(d, CURCNTR + p, 0);
		wr(d, CURBASE + p, 0);
		if (rd(d, SPR_CTL + p) & ON) { wr(d, SPR_CTL + p, 0); wr(d, SPR_SURF + p, 0); }
		rmw(d, PLANE_CTL + p, ON, 0);
		wr(d, PLANE_SURF + p, rd(d, PLANE_SURF + p));
	}
	if (any) usleep_(d, 45000);
	for (uint32_t t = 0; t < 3; t++) {
		uint32_t o = t * 0x1000;
		if (rd(d, CONF + o) & ON) {
			rmw(d, CONF + o, ON, 0);
			if (!wait(d, CONF + o, 1u << 30, 0, 100000)) LOG(d, "pipe %c doesn't stop", 'A' + (int)t);
		}
		if (rd(d, FUNC_CTL + o) & ON) rmw(d, FUNC_CTL + o, ON | (7u << 28) | (7u << 24), 0);
		wr(d, PF_CTL + t * 0x800, 0);
		wr(d, PF_SIZE + t * 0x800, 0);
		wr(d, TRANS_CLK_SEL + 4 * t, 0);
	}
	for (uint32_t p = 1; p <= 3; p++) {
		uint32_t b = BUF_CTL + p * 0x100;
		if (rd(d, b) & ON) {
			rmw(d, b, ON, 0);
			if (rd(d, TP_CTL + p * 0x100) & ON) rmw(d, TP_CTL + p * 0x100, ON, 0);
			if (!wait(d, b, BUF_IDLE, BUF_IDLE, 1000)) LOG(d, "port %c doesn't go idle", 'A' + (int)p);
		}
		wr(d, PORT_CLK_SEL + 4 * p, CLK_NONE);
	}
	post(d, PORT_CLK_SEL);
	for (uint32_t w : WRPLL) if (rd(d, w) & ON) rmw(d, w, ON, 0);
	d->on = false;
}

static bool hswCold(IDisp *d)
{
	if (d->gen != kIDHaswell || d->ultULX) return false;
	rmw(d, WELL_DRIVER, 0, ON);
	if (!wait(d, WELL_DRIVER, 1u << 30, 1u << 30, 20000)) { LOG(d, "display power well doesn't come on"); return false; }
	readLimits(d);
	if (!idChip(d)->cdclkKHz) { LOG(d, "the display clock is off (LCPLL %08x)", rd(d, LCPLL)); return false; }
	if (rd(d, CONF + 0xF000) & ON || rd(d, BUF_CTL) & ON || rd(d, BUF_CTL + 0x400) & ON || rd(d, SPLL) & ON) {
		LOG(d, "a laptop panel or VGA is half on: left alone");
		return false;
	}
	idAllOff(d);
	return true;
}

// Skylake PRM vol. 12, display initialization sequence: after S3 all of it is due again, also well 2 and the data buffer
bool idResume(IDisp *d)
{
	if (d->gen != kIDGen9 || !d->cold || d->on) { d->asleep = false; return true; }
	const bool dead = d->dead;
	d->dead = false;
	d->asleep = !gen9Cold(d);
	if (d->asleep) { d->dead = dead; return false; }
	rmw(d, SHOTPLUG, 0, 0x101010);
	return true;
}

bool idColdStart(IDisp *d)
{
	if (!(d->gen == kIDGen9 ? gen9Cold(d) : hswCold(d))) return false;
	idChip(d)->pipes = 0;
	d->pipe = d->trans = 0;
	d->cold = true;
	d->fw = d->cur = IDState{};
	rmw(d, SHOTPLUG, 0, 0x101010);                // the live state follows the detection
	usleep_(d, 100000);
	d->ddi = 1;
	d->link = kIDDVI;
	d->sink = IDSink{};
	if (!idFindMonitor(d, idPlugged(d))) LOG(d, "no monitor yet");
	return true;
}

bool idJoin(IDisp *d, IDisp *lead)
{
	uint32_t n = 1;
	// Haswell's pipes share no buffer that a running one would have to give up: there the first output may run already
	const bool hsw = lead->gen == kIDHaswell && idCanSetModes(lead) && lead->pipe == lead->trans;
	if (lead->lead || lead->dead || !(hsw || (lead->gen == kIDGen9 && lead->cold && !lead->on))) return false;
	while (n < kIDOuts && lead->out[n]) n++;
	if (n == kIDOuts) return false;
	*d = IDisp{};
	d->io = lead->io;
	d->gen = lead->gen;
	d->ultULX = lead->ultULX;
	d->lead = lead;
	d->num = n;
	d->pipe = d->trans = (int)n - (lead->pipe && (int)n <= lead->pipe);      // the n-th of those the first output doesn't have
	d->ddi = 1;
	d->link = kIDDVI;
	d->cold = true;
	lead->out[0] = lead;
	lead->out[n] = d;
	return true;
}

uint32_t idTaken(const IDisp *d)
{
	uint32_t m = 0;
	for (uint32_t i = 0; i < kIDOuts; i++)
		if (const IDisp *o = other(d, i)) if (o->on || o->sink.edidLen) m |= 1u << o->ddi;
	return m;
}

bool idFwOnly(IDisp *d, IDisp *o)
{
	if (d->gen != kIDHaswell || idChip(d)->out[0] || d->cold || !d->on || d->pipes < 2 || d->pipe != d->trans || !d->sink.edidLen) return false;
	if (rd(d, CONF + 0xF000) & ON || rd(d, BUF_CTL) & ON || rd(d, BUF_CTL + 0x400) & ON || rd(d, SPLL) & ON) return false;      // a laptop panel or VGA
	const int had = d->pipes;
	d->pipes = 1;
	const char *why = idCanSetModes(d) ? nullptr : "the first can't be";
	d->out[0] = d;                                     // for as long as this takes, so that the other's PLL is known to be ours too
	for (int go = 0; go < 2 && !why; go++)             // looks at all of them before the first goes off
		for (int t = 0; t < 3 && !why; t++) {
			const uint32_t to = (uint32_t)t * 0x1000, func = rd(d, FUNC_CTL + to);
			if (t == d->trans || !(func & ON) || !(rd(d, CONF + to) & ON)) continue;
			*o = IDisp{};
			o->io = d->io;
			o->gen = d->gen;
			o->lead = d;
			o->num = 1;
			o->pipe = o->trans = t;
			o->ddi = (int)(func >> 28 & 7);
			o->link = (int)(func >> 24 & 7);
			o->on = true;
			if (func == ~0u || o->ddi < 1 || o->ddi > 3 || (o->link != kIDHDMI && o->link != kIDDVI && o->link != kIDDP)) { why = "one is on a port of another kind"; break; }
			if (!idClockOn(o)) { why = "one has no clock"; break; }
			readState(o, &o->fw);
			o->cur = o->fw;
			if (!go && (!idReadSink(o) || !o->sink.edidLen || o->sink.otherPin)) why = "one doesn't say what it is";
			else if (go) { outputOff(o); if (o->on) why = "one doesn't go off"; }
		}
	d->out[0] = nullptr;
	if (why) { d->pipes = had; LOG(d, "the firmware's %d pictures stay: the monitors can't all be ours, %s", had, why); return false; }
	LOG(d, "the firmware lit %d monitors: all but the one on port %c start anew", had, 'A' + d->ddi);
	return true;
}

void idDrop(IDisp *d) { d->sink = IDSink{}; }

bool idFindMonitor(IDisp *d, uint32_t sockets)
{
	sockets &= ~idTaken(d);
	const int ddi = d->ddi, link = d->link;
	const uint32_t keep = d->lanesKeep;
	const IDSink sink = d->sink;
	for (int port = 1; port <= 3; port++) {
		if (!(sockets & 1u << port)) continue;
		d->ddi = port;
		static const int links[2] = {kIDDP, kIDDVI};
		for (int l : links) {
			d->link = l;
			if (!idReadSink(d) || d->sink.otherPin) continue;
			d->lanesKeep = rd(d, BUF_CTL + D(d)) & BUF_BOARD;
			for (int i = 0; i < 20; i++) d->fw.trans[i] = rd(d, BUF_TRANS + 0x60 * port + 4 * i);
			LOG(d, "monitor on port %c, %s", 'A' + port, l == kIDDP ? "DisplayPort" : "HDMI or DVI");
			return true;
		}
	}
	d->ddi = ddi;
	d->link = link;
	d->lanesKeep = keep;
	d->sink = sink;
	return false;
}

void idTake(IDisp *d, const IDisp *found)
{
	d->ddi = found->ddi;
	d->link = found->link;
	d->lanesKeep = found->lanesKeep;
	d->sink = found->sink;
	for (int i = 0; i < 20; i++) d->fw.trans[i] = found->fw.trans[i];
	d->cold = true;
}

bool idProbe(IDisp *d)
{
	static const int order[4] = {3, 0, 1, 2};      // a laptop panel first
	d->pipe = d->trans = -1;
	idChip(d)->pipes = 0;
	for (int t : order) {
		uint32_t to = t == 3 ? 0xF000 : (uint32_t)t * 0x1000, func = rd(d, FUNC_CTL + to);
		if (func == 0xffffffff || !(func & ON) || !(rd(d, CONF + to) & ON)) continue;
		if (t != 3 && ((func >> 28) & 7) > 4) continue;      // ports A to E
		uint32_t in = (func >> 12) & 7;
		int p = t < 3 ? t : in == 5 ? 1 : in == 6 ? 2 : 0;
		idChip(d)->pipes++;
		if (d->pipe >= 0 || noClock(d, (uint32_t)t, func) || !(rd(d, PLANE_CTL + (uint32_t)p * 0x1000) & ON)) continue;
		d->pipe = p;
		d->trans = t;
		d->ddi = t == 3 ? 0 : (int)((func >> 28) & 7);
		d->link = (int)((func >> 24) & 7);
	}
	if (d->pipe < 0) return false;
	d->on = true;
	if (d->gen == kIDHaswell) {
		readState(d, &d->fw);
		timingFrom(d->fw, &d->fwMode);
		d->cur = d->fw;
		d->lanesKeep = d->fw.bufCtl & BUF_BOARD;
		readLimits(d);
		uint32_t sel = d->fw.clkSel >> 29;
		d->wrpll = sel == 5 ? 1 : 0;
		if (sel != 4 && sel != 5)
			for (int p = 0; p < 5; p++)
				if (p != d->ddi && rd(d, PORT_CLK_SEL + 4 * p) == CLK_WRPLL1) d->wrpll = 1;
	} else {                                       // idReadSink looks for the monitor with this size
		uint32_t to = T(d);
		d->fwMode.hActive = (uint16_t)((rd(d, HTOTAL + to) & 0x1fff) + 1);
		d->fwMode.vActive = (uint16_t)((rd(d, VTOTAL + to) & 0x1fff) + 1);
	}
	return true;
}

bool idReadSink(IDisp *d)
{
	d->sink = IDSink{};
	if (isDP(d)) {
		if (!aux(d, 9, 0, d->sink.dpcd, 16)) { LOG(d, "dp: no answer from the monitor"); return false; }
		if (!edidOn(d, 0)) return false;
	} else {
		// the usual wiring is B on 5, C on 4, D on 6. A board may differ: then any pin, best the monitor whose own size
		// is on screen
		static const uint8_t usual[3] = {5, 4, 6};
		// (Gen9 with the firmware's picture: always so, Cannon Point numbers the pins differently)
		uint32_t pin = (d->gen == kIDHaswell || d->cold) && d->ddi >= 1 && d->ddi <= 3 ? usual[d->ddi - 1] : 0, theirs = 0;
		for (uint32_t i = 0; i < kIDOuts; i++) if (const IDisp *o = other(d, i)) if (o->sink.pin) theirs |= 1u << o->sink.pin;
		if (pin && theirs & 1u << pin) pin = 0;
		if (!pin || !edidOn(d, pin)) {
			IDSink first = IDSink{};
			uint32_t firstPin = 0, answers = 0;
			for (pin = 1; pin <= 6; pin++) {
				if (theirs & 1u << pin || !edidOn(d, pin)) continue;
				answers++;
				uint32_t w, h;
				if (idEdidFirst(d->sink.edid, d->sink.edidLen, &w, &h) && w == d->fwMode.hActive && h == d->fwMode.vActive &&
				    !d->cold) break;
				if (!firstPin) { firstPin = pin; first = d->sink; }
			}
			if (pin > 6) { pin = firstPin; d->sink = first; }
			if (!pin) return false;
			// one monitor and one answer belong together, whatever the pin's number
			d->sink.otherPin = d->gen != kIDGen9 || !d->cold || answers != 1 || (idPlugged(d) & ~idTaken(d)) != 1u << d->ddi;
		}
		idEdidSink(&d->sink);
		d->sink.pin = (uint8_t)pin;
		// a DisplayPort-to-HDMI adapter names itself at 0x40: one without its own limit is good for 165 MHz
		uint8_t id[32];
		static const char name[] = "DP-HDMI ADAPTOR\x04";
		if (gmbusRead(d, pin, 0x40, 0, id, 32)) {
			bool adapter = true;
			for (int k = 0; k < 16; k++) adapter = adapter && id[k] == (uint8_t)name[k];
			uint32_t max = (id[16] & 0xf0) == 0xa0 && id[29] ? id[29] * 2500u : 165000;
			if (adapter && max < d->sink.maxTMDSkHz) d->sink.maxTMDSkHz = max;
			if (adapter) LOG(d, "DisplayPort adapter, up to %u kHz", max);
		}
		LOG(d, "EDID %u bytes on GMBUS pin %u, %s, up to %u kHz", d->sink.edidLen, pin, d->sink.hdmi ? "HDMI" : "DVI",
		    d->sink.maxTMDSkHz);
		return true;
	}
	idEdidSink(&d->sink);
	LOG(d, "EDID %u bytes over AUX %c, receiver: %u lanes at %u kHz", d->sink.edidLen, 'A' + d->ddi,
	    d->sink.dpcd[2] & 0x1f, d->sink.dpcd[1] * 27000);
	return true;
}

bool idCanSetModes(const IDisp *d)
{
	return (d->gen == kIDHaswell ? !d->ultULX && idChip(d)->memLat[0] : d->cold) && idChip(d)->pipes < 2 && !d->sink.otherPin && d->trans >= 0 && d->trans < 3 && d->ddi >= 1 && d->ddi <= 3 &&
	       (d->link == kIDHDMI || d->link == kIDDVI || d->link == kIDDP) && idChip(d)->cdclkKHz;
}

bool idModeOK(const IDisp *d, const FBMode &m)
{
	// one linear 32 bpp plane as wide as the mode: Gen9 5120 (i915 skl_universal_plane.c skl_plane_max_width), Haswell's pipe 4096;
	// lines, totals and blanks: i915 intel_display.c intel_mode_valid(), intel_cpu_transcoder_mode_valid() (both MIT)
	if (m.hActive < 640 || m.vActive < 400 || m.hActive > (d->gen == kIDGen9 ? 5120 : 4096) || m.vActive > 4096) return false;
	if ((uint32_t)m.hActive + m.hBlank > 8192 || (uint32_t)m.vActive + m.vBlank > 8192) return false;
	if (m.hBlank < 32 || m.vBlank < 5 || !m.hSyncOff || !m.hSyncW || !m.vSyncW) return false;
	if ((uint32_t)m.hSyncOff + m.hSyncW > m.hBlank || (uint32_t)m.vSyncOff + m.vSyncW > m.vBlank) return false;
	// a pixel per display clock: i915 intel_cdclk.c intel_pixel_rate_to_cdclk() (MIT; the 95 % there are Broadwell's), Skylake PRM
	// vol. 12 "Pipe maximum pixel rate". 4K60 (533.25 MHz) over DisplayPort at 540 MHz is what Intel promises for both
	if (m.pclkKHz > idChip(d)->cdclkKHz) return false;
	// the scaler takes and makes at most 4096 pixels a line: i915 skl_scaler.c skl_scaler_max_src_size(), _max_dst_size() (MIT)
	if ((m.srcW != m.hActive || m.srcH != m.vActive) && (m.srcW > 4096 || m.hActive > 4096)) return false;
	if (d->link == kIDDP) {
		IDDpLink l;
		return idDpPick(m.pclkKHz, d->sink.dpcd[1] * 27000u, d->sink.dpcd[2] & 0x1f, 0, &l);
	}
	// 300 MHz: i915 intel_hdmi.c intel_hdmi_source_max_tmds_clock() (MIT); so 4K ends at 30 Hz on this port
	return m.pclkKHz >= 25000 && m.pclkKHz <= 300000 && m.pclkKHz <= d->sink.maxTMDSkHz;
}

bool idCompute(const IDisp *d, const FBMode &m, const IDSurface &surf, IDState *s)
{
	*s = IDState{};
	if (!idModeOK(d, m) || surf.ggtt & 0xfff || surf.stride & 63 || surf.stride < m.srcW * 4) return false;
	s->pclkKHz = m.pclkKHz;
	uint32_t ht = m.hActive + m.hBlank, vt = m.vActive + m.vBlank, hs = m.hActive + m.hSyncOff, vs = m.vActive + m.vSyncOff;
	s->htotal = s->hblank = (ht - 1) << 16 | (uint32_t)(m.hActive - 1);
	s->hsync = (hs + m.hSyncW - 1) << 16 | (hs - 1);
	s->vtotal = s->vblank = (vt - 1) << 16 | (uint32_t)(m.vActive - 1);
	s->vsync = (vs + m.vSyncW - 1) << 16 | (vs - 1);
	s->pipesrc = (m.srcW - 1) << 16 | (m.srcH - 1);
	s->funcCtl = (uint32_t)d->ddi << 28 | (m.vSyncPos ? 1u << 17 : 0) | (m.hSyncPos ? 1u << 16 : 0);   // 8 bpc
	for (int i = 0; i < 20; i++) s->trans[i] = d->fw.trans[i];
	if (d->link == kIDDP) {
		IDDpLink l;
		if (!idDpPick(m.pclkKHz, d->sink.dpcd[1] * 27000u, d->sink.dpcd[2] & 0x1f, 0, &l)) return false;
		s->funcCtl |= (uint32_t)kIDDP << 24;
		s->msa = 1u | 1u << 5;                     // clocks from one source, 8 bpc
		s->enhanced = d->sink.dpcd[2] & 0x80;
		for (int i = 0; i < 9; i++) { s->trans[2 * i] = kDPTrans[i][0]; s->trans[2 * i + 1] = kDPTrans[i][1]; }
		dpLink(const_cast<IDisp *>(d), s, l);
	} else {
		IDPll pll = {0, m.pclkKHz};
		// within 20 mHz of the rate asked for: what the mode list calls the same rate
		const uint32_t mHz = m.refreshMilliHz();
		if (d->gen == kIDHaswell && (!mHz || !idHswWrpll(m.pclkKHz * 1000, &pll, 20000000 / mHz))) return false;
		s->pll = pll.ctl;
		s->pclkKHz = pll.kHz;
		s->clkSel = CLK_WRPLL1 + ((uint32_t)d->wrpll << 29);
		s->bufCtl = d->lanesKeep;
		if (d->gen == kIDHaswell) { s->trans[18] = kHDMITrans[0]; s->trans[19] = kHDMITrans[1]; }
		s->funcCtl |= (uint32_t)(d->sink.hdmi ? kIDHDMI : kIDDVI) << 24;
		if (d->sink.hdmi) {
			s->dipCtl = 1u << 12;                  // the AVI infoframe, every frame
			idAviInfoframe(m, idAviVic(d->sink, idVic(m)), d->sink.fullRangeSel, s->avi);
		}
	}
	if (m.srcW != m.hActive || m.srcH != m.vActive) {
		s->pfCtl = ON | (1u << 23) | (uint32_t)d->pipe << 29;
		s->pfSize = (uint32_t)m.hActive << 16 | m.vActive;
	}
	if (d->gen == kIDGen9) return gen9Compute(d, surf, s);
	s->planeCtl = ON | 6u << 26;                   // XRGB8888, linear, no gamma table
	s->planeStride = surf.stride;
	s->planeSurf = surf.ggtt;
	IDWm wm;
	idHswWatermarks(s->pclkKHz, ht, m.srcW, idChip(d)->memLat, d->cursor, &wm);
	s->wmPipe = wm.pipe;
	// scaled: the pipe reads faster than the formulas assume, so no self refresh
	for (int i = 0; i < 3; i++) s->wmLP[i] = s->pfCtl ? 0 : wm.lp[i];
	uint32_t lt = (ht * 8000 + s->pclkKHz / 2) / s->pclkKHz;
	s->linetime = lt < 0x1ff ? lt : 0x1ff;
	return true;
}

bool idClockOn(IDisp *d)
{
	if (d->gen != kIDHaswell) return !d->dead && gen9ClockOn(d);
	return !d->dead && clockFor(d, rd(d, PORT_CLK_SEL + 4 * d->ddi));
}

bool idRunning(IDisp *d, uint32_t *milliHz)
{
	if (!idClockOn(d)) return false;
	uint32_t p = P(d), n = rd(d, FRMCNT + p);
	uint32_t n0 = 0, t0 = 0;
	bool first = false;
	for (uint32_t us = 0; us < 250000; us += 100) {
		usleep_(d, 100);
		if (!idClockOn(d)) return false;
		uint32_t c = rd(d, FRMCNT + p);
		if (c == n) continue;
		uint32_t t = rd(d, FRMSTAMP + p);          // microseconds, taken at the vblank
		if (!first) { first = true; n = n0 = c; t0 = t; continue; }
		n = c;
		if (c - n0 < 4) continue;
		if (milliHz) *milliHz = t != t0 ? (uint32_t)((uint64_t)(c - n0) * 1000000000ULL / (t - t0)) : 0;
		return true;
	}
	return false;
}

static bool gen9On(IDisp *d, IDState *s)
{
	for (uint32_t skip = 0;; ) {
		if (gen9Mode(d, s)) return true;
		IDDpLink l;                                // as in outputOn(): the next wider link, if a monitor is there at all
		if (d->on || d->dead || !isDP(d) || d->g9.silent ||
		    !idDpPick(s->pclkKHz, d->sink.dpcd[1] * 27000u, d->sink.dpcd[2] & 0x1f, ++skip, &l)) return false;
		dpLink(d, s, l);
	}
}

static uint32_t hswVblank(const IDisp *d) { return 1u << (5 * d->pipe); }
static void hswIrqNone(IDisp *d);

bool idSetMode(IDisp *d, IDState *s)
{
	if (!idCanSetModes(d)) return false;
	if (d->asleep && !idResume(d)) return false;
	if (d->gen == kIDGen9 && !gen9Fits(d, s->pclkKHz)) return false;
	if (d->gen == kIDHaswell && !hswFits(d, s)) {
		if (!d->on && !d->cold) idRestoreFirmware(d);
		return false;
	}
	uint32_t irq = idChip(d)->irqBits, hpd = idChip(d)->irqHpd;
	const uint32_t wants = idChip(d)->hpdFor;
	if (irq && (d->gen == kIDGen9 ? shared(d) : othersOn(d))) {            // the other output's vblanks and the sockets' events go on
		irq = irq & (d->gen == kIDGen9 ? 1u << d->pipe : hswVblank(d)) ? 1 : 0;
		hpd = wants & 1u << d->pipe;
		if (irq) idIrqEnable(d, false, hpd);
	}
	else if (irq && d->gen == kIDHaswell) {        // as for a chip with one output, but the others' wish for the sockets' events stays
		hswIrqNone(d);
		idChip(d)->hpdFor = wants;
		if (shared(d)) { irq &= hswVblank(d) | DE_MASTER; hpd = wants & 1u << d->pipe; }
	}
	else if (irq) idIrqDisable(d);
	if (d->on && d->gen == kIDHaswell) outputOff(d);
	bool ok = !d->dead;
	if (ok) {
		d->cur = *s;
		ok = d->gen == kIDGen9 ? gen9On(d, &d->cur) : outputOn(d, &d->cur);
	}
	if (ok) *s = d->cur;
	else if (!d->dead) {
		LOG(d, "the mode didn't come up, %s", d->cold || d->gen == kIDGen9 ? "the output goes off" : "back to the firmware's");
		idRestoreFirmware(d);
	}
	if (irq) idIrqEnable(d, irq & ~(DE_MASTER | DE_PCH), hpd);
	return ok;
}

bool idRestoreFirmware(IDisp *d)
{
	if (!idCanSetModes(d)) return true;            // never changed
	if (d->gen == kIDGen9) { gen9Power(d, false); return false; }
	outputOff(d);
	if (d->cold || d->dead) { lpAlone(d); return false; }
	bool ok = hswFits(d, &d->fw);
	d->cur = d->fw;
	ok = ok && outputOn(d, &d->fw);
	lpAlone(d);
	if (!ok) LOG(d, "the firmware's mode doesn't come back either");
	return ok;
}

bool idSetPower(IDisp *d, bool on)
{
	if (on && d->asleep && !idResume(d)) return false;
	if (d->dead && !(on && d->gen == kIDGen9 && gen9Back(d))) return false;
	if (d->gen != kIDHaswell && !idCanSetModes(d)) return !d->g9.armed || gen9Power(d, on);
	if (!idCanSetModes(d) || on == d->on) return true;
	if (!on && d->gen == kIDGen9) return gen9Power(d, false);
	if (!on) { outputOff(d); lpAlone(d); return !d->dead; }
	IDState s = d->cur;
	return idSetMode(d, &s);
}

// ---- interrupts and hot plug
#if defined(IDISP_TEST_LATE) || defined(IDISP_TEST_AWAY)
bool idTestPlugged(uint32_t seconds);          // hw_intel.cpp
#endif
static uint32_t hswLive(IDisp *d)
{
#ifdef IDISP_TEST_LATE                             // plugged in so many seconds after the machine's start
	if (!idTestPlugged(IDISP_TEST_LATE)) return 0;
#endif
#ifdef IDISP_TEST_AWAY                             // pulled at that second, back at IDISP_TEST_BACK
	if (idTestPlugged(IDISP_TEST_AWAY) && !idTestPlugged(IDISP_TEST_BACK)) return 0;
#endif
#ifdef IDISP_TEST_EDID
	(void)d;
	return 1u << 1;
#endif
	const uint32_t s = rd(d, SDEISR);
	return s == ~0u ? 0 : s >> 20 & kIDSockets;    // all ones: no chip answers
}

// detection on in these sockets, their events cleared; the bits are set, never taken from what was read: a wrong read would turn
// detection off for good
static void detect(IDisp *d, uint32_t on)
{
	uint32_t bits = 0;
	for (int p = 1; p <= 3; p++) if (on & 1u << p) bits |= 0x13u << (8 * (p - 1));
	if (bits) wr(d, SHOTPLUG, rd(d, SHOTPLUG) | bits);
}

static void hswWatch(IDisp *d, uint32_t on)
{
	wr(d, SDEIER, 0);
	wr(d, SDEIMR, ~(on << 20));
	wr(d, SDEIIR, rd(d, SDEIIR));
	detect(d, on);
	if (on) wr(d, SDEIER, on << 20);
}

static uint32_t hswEvent(IDisp *d)
{
	const uint32_t s = rd(d, SDEIIR), at = s >> 20 & idChip(d)->irqHpd;
	if (s == ~0u) return 0;
	if (at) detect(d, idChip(d)->irqHpd);
	wr(d, SDEIIR, s);
	return at;
}

const IDPlug *idPlug(const IDisp *d)
{
	static const IDPlug hsw = {hswLive, hswWatch, hswEvent};
	// Sunrise Point and its successors have these bits of ports B to D where Lynx Point has them
	return d->gen == kIDHaswell || d->cold ? &hsw : nullptr;
}

bool idAnswers(IDisp *d) { return d->gen == kIDHaswell && rd(d, SDEISR) != ~0u; }

uint32_t idPlugged(IDisp *d)
{
	const IDPlug *p = idPlug(d);
	return p ? p->live(d) & kIDSockets : d->ddi >= 0 ? 1u << d->ddi : 0;
}

bool idConnected(IDisp *d) { return !idPlug(d) || d->ddi < 1 || d->ddi > 3 || idPlugged(d) & 1u << d->ddi; }

static uint32_t hswVblanks(IDisp *d)             // of all outputs
{
	uint32_t m = 0;
	for (uint32_t i = 0; i < kIDOuts; i++) if (const IDisp *o = nth(d, i)) m |= hswVblank(o);
	return m;
}

static uint32_t gtMaster(const IDisp *d) { return idChip(d)->gt ? DE_MASTER : 0; }

void idIrqEnable(IDisp *d, bool vblank, bool hotplug)
{
	if (d->pipe < 0 || idChip(d)->irqOff) return;
	hotplug = hotplug && idPlug(d) && d->ddi >= 1 && d->ddi <= 3;         // every socket: the cable may come back in another one
	if (d->gen == kIDGen9) { gen9IrqOn(d, vblank, hotplug); return; }
	IDChip *c = idChip(d);
	const uint32_t mine = 1u << d->pipe, was = c->irqHpd;
	c->hpdFor = (c->hpdFor & ~mine) | (hotplug ? mine : 0);
	const uint32_t de = (c->irqBits & hswVblanks(d) & ~hswVblank(d)) | (vblank ? hswVblank(d) : 0) | (c->hpdFor ? DE_PCH : 0);
	wr(d, DEIER, 0);
	post(d, DEIER);
	wr(d, DEIMR, ~de);
	// what waits for the other outputs is still to come, the sockets' too: watch() forgets those
	const bool more = othersOn(d);
	wr(d, DEIIR, more ? hswVblank(d) : rd(d, DEIIR));
	c->irqHpd = c->hpdFor ? kIDSockets : 0;
	if (!more || c->irqHpd != was) idPlug(d)->watch(d, c->irqHpd);
	idChip(d)->irqBits = de ? de | DE_MASTER : 0;
	wr(d, DEIER, idChip(d)->irqBits | gtMaster(d));
	post(d, DEIER);
}

void idIrqDisable(IDisp *d)
{
	if (d->gen == kIDGen9) { gen9IrqOff(d); return; }
	if (shared(d) && (idChip(d)->irqBits & hswVblanks(d) & ~hswVblank(d) || idChip(d)->hpdFor & ~(1u << d->pipe))) { idIrqEnable(d, false, false); return; }
	hswIrqNone(d);
}

static void hswIrqNone(IDisp *d)
{
	idChip(d)->hpdFor = 0;
	wr(d, DEIER, 0);
	post(d, DEIER);
	idPlug(d)->watch(d, 0);
	wr(d, DEIMR, ~0u);
	idChip(d)->irqBits = idChip(d)->irqHpd = 0;
	wr(d, DEIER, gtMaster(d));                     // the 3D driver's interrupts go on
}

void idIrqGT(IDisp *d, void (*fn)(void *), void *ctx)
{
	if (d->gen == kIDGen9) { gen9IrqGT(d, fn, ctx); return; }
	if (d->gen != kIDHaswell) return;
	wr(d, DEIER, 0);
	post(d, DEIER);
	idChip(d)->gt = fn;
	idChip(d)->gtCtx = ctx;
	idChip(d)->gtOff = idChip(d)->gtPause = 0;
	if (fn) {
		wr(d, GTIMR, rd(d, GTIMR) & ~GT_RENDER_USER);
		wr(d, GTIER, rd(d, GTIER) | GT_RENDER_USER);
	} else {
		wr(d, GTIER, rd(d, GTIER) & ~GT_RENDER_USER);
		wr(d, GTIMR, rd(d, GTIMR) | GT_RENDER_USER);
	}
	wr(d, DEIER, idChip(d)->irqBits | gtMaster(d));
	post(d, DEIER);
}

// idIrq turns the master bit off and on: lose the second write once, or the message itself, and no interrupt comes again
bool idIrqCheck(IDisp *d)
{
	if (d->gen == kIDGen9) return (idChip(d)->irqBits || idChip(d)->gt) && gen9IrqCheck(d);
	const uint32_t want = idChip(d)->irqBits | gtMaster(d), de = idChip(d)->irqBits & ~DE_MASTER;
	if (d->gen != kIDHaswell || !want) return false;
	if (idChip(d)->gt && idChip(d)->gtOff && !--idChip(d)->gtOff) {        // whole words, as below
		wr(d, GTIMR, ~GT_RENDER_USER);
		wr(d, GTIER, GT_RENDER_USER);
	}
	const uint32_t ier = rd(d, DEIER);
	if (ier == ~0u) return false;                  // no chip answers: next time
	bool bad = ier != want;
	if (idChip(d)->irqBits) bad = bad || rd(d, DEIMR) != ~de || (rd(d, SDEIMR) & idChip(d)->irqHpd << 20) || rd(d, SDEIER) != idChip(d)->irqHpd << 20;
	if (idChip(d)->gt && !idChip(d)->gtOff) bad = bad || (rd(d, GTIMR) & GT_RENDER_USER) || !(rd(d, GTIER) & GT_RENDER_USER);
	// an event that waits is a lost message only if none came since the last look; else it may just be on its way
	const bool waits = rd(d, DEIIR) & want & ~DE_MASTER, came = idChip(d)->irqs != idChip(d)->irqsLooked;
	idChip(d)->irqsLooked = idChip(d)->irqs;
	if (!bad && !waits) return false;
	wr(d, DEIER, 0);
	post(d, DEIER);
	if (idChip(d)->irqBits) {
		wr(d, DEIMR, ~de);
		wr(d, SDEIMR, ~(idChip(d)->irqHpd << 20));
		wr(d, SDEIER, idChip(d)->irqHpd << 20);
	}
	if (idChip(d)->gt && !idChip(d)->gtOff) {                      // whole words, nothing made from what was read
		wr(d, GTIMR, ~GT_RENDER_USER);
		wr(d, GTIER, GT_RENDER_USER);
	}
	wr(d, DEIER, want);                            // off and on: what stands there makes a new message
	post(d, DEIER);
	return bad || !came;
}

uint32_t idIrq(IDisp *d, uint64_t ms)
{
	uint32_t ev = 0, ier = idChip(d)->irqBits | gtMaster(d);
	if (!ier) return 0;
	idChip(d)->irqs++;
	if (d->gen == kIDGen9) return gen9Irq(d, ms);
	wr(d, DEIER, ier & ~DE_MASTER);
	post(d, DEIER);
	// the PCH interrupt is one level into the CPU's: off while its cause is cleared, or an edge can get lost
	if (idChip(d)->irqHpd) wr(d, SDEIER, 0);
	const uint32_t raw = rd(d, DEIIR), iir = raw & ier;
	const bool gone = raw == ~0u;                  // no chip answers: these are no events
	if (iir && !gone) {
		if (iir & DE_PCH) {
			const uint32_t at = idPlug(d)->event(d);
			idChip(d)->plugSeen |= at;
			if (at) ev |= kIDEvHotplug;
		}
		wr(d, DEIIR, iir);
		for (uint32_t i = 0; i < kIDOuts; i++) if (const IDisp *o = nth(d, i)) if (iir & hswVblank(o)) ev |= idEvVblank(i);
	}
	if (idChip(d)->gt && !gone) idChip(d)->gt(idChip(d)->gtCtx);
	if (ms - idChip(d)->irqSince >= 1000) { idChip(d)->irqSince = ms; idChip(d)->irqCount = idChip(d)->irqAll = 0; }
	// A 3D interrupt that doesn't stop: its cause off, the 3D driver looks by itself when none come. Not for good, since very many
	// very short jobs could look the same: another try after 1 s, then 2, 4 up to 64
	if (idChip(d)->gt && !gone && ++idChip(d)->irqAll > 30000 && !idChip(d)->gtOff) {
		wr(d, GTIER, 0);
		wr(d, GTIMR, ~0u);
		idChip(d)->gtOff = idChip(d)->gtPause = idChip(d)->gtPause ? idChip(d)->gtPause < 64 ? idChip(d)->gtPause * 2 : 64 : 1;
		idChip(d)->irqAll = 0;
		ev |= kIDEvGTStorm;
	}
	if (iir && !gone && ++idChip(d)->irqCount > 5000) {    // vblanks come 240 times a second at most: rather none than a CPU that does nothing else
		hswIrqNone(d);
		idChip(d)->irqOff = true;
		return kIDEvStorm;
	}
	wr(d, DEIER, ier);
	post(d, DEIER);
	if (idChip(d)->irqHpd) wr(d, SDEIER, idChip(d)->irqHpd << 20);
	return ev;
}
