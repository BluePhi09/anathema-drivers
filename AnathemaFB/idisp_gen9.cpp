// SPDX-License-Identifier: MIT
// idisp: the running output of a Gen9 chip (Skylake .. Comet Lake) off and on again, for a display that sleeps.
//
// The order of the steps and the register bits follow Linux's i915 (intel_ddi.c, intel_dpll_mgr.c, intel_audio.c, skl_scaler.c,
// skl_universal_plane.c, skl_watermark.c, intel_display_regs.h, intel_audio_regs.h, skl_*_regs.h: MIT, Copyright (c) 2006-2024
// Intel Corporation, the notice is in idisp.cpp) and Intel's Skylake PRM, volumes 2c and 12.
//
// What stays on: PLLs, display clock, power wells, the data buffer. Every register of the output is read before it goes off,
// and all of them are written when it comes back, not only the enable bits: a start after a system sleep needs that too, plus
// the clocks and wells, whose values are in the list already. No register is written from what was read a moment before: one
// odd answer must not stay in the chip.
//
// NOT TESTED ON HARDWARE (simulated in idisp_gen9_test.cpp). Reached only after idGen9Arm().
#include "idisp_int.h"
using namespace idi;

namespace {

enum Where : uint8_t {
	kAt,          // one of a kind
	kTrans,       // +0x1000 a transcoder
	kPipe,        // +0x1000 a pipe
	kScaler,      // +0x800 a pipe
	kPort,        // +0x100 a port
	kPortTrans,   // +0x60 a port
	kPortWord,    // +4 a port, from B
	kTransWord,   // +4 a transcoder
	kPipeWord,    // +4 a pipe
};
struct Reg { uint32_t at; uint8_t where, ones; };      // ones: all bits set is a possible value

const uint32_t kPlaneRegs = 21, kPlanes = 3, kScalerRegs = 6;
enum : uint32_t {
	CTRL1, CTRL2, LCPLL1, LCPLL2, WRPLL1, WRPLL2, CFG1_1, CFG2_1, CFG1_2, CFG2_2, CFG1_3, CFG2_3, CDCLK, WELLS, DBUF, VGA, FBC, AUDIO,
	FUNC, CONF, HTOTAL, HBLANK, HSYNC, VTOTAL, VBLANK, VSYNC, MULT, DATA_M, DATA_N, LINK_M, LINK_N, MSA, DIP,
	AVI, PIPESRC = AVI + 8, MISC, LINETIME, CLKSEL, BUF, TP, CHICKEN,
	TRANS, SCALER1 = TRANS + 20, SCALER2 = SCALER1 + kScalerRegs, PLANE = SCALER2 + kScalerRegs, CURSOR = PLANE + kPlanes * kPlaneRegs,
	kRegs = CURSOR + 13
};
static_assert(kRegs <= kIDGen9Regs, "idisp.h: IDGen9Out too small");

// a plane's registers in the order they are written: PLANE_CTL is the last but one, PLANE_SURF makes the chip take them all
const uint16_t kPlane[kPlaneRegs] = {0x188, 0x18C, 0x190, 0x194, 0x198, 0x1A0, 0x1A4, 0x1C0, 0x240, 0x244, 0x248, 0x24C, 0x250, 0x254,
	0x258, 0x25C, 0x268, 0x278, 0x27C, 0x180, 0x19C};
const uint32_t kPlaneCtl = 19, kPlaneSurf = 20;
// CUR_POS, watermarks, buffer; CUR_CTL, CUR_BASE the same way
const uint32_t kCursor[13] = {0x70088, 0x70140, 0x70144, 0x70148, 0x7014C, 0x70150, 0x70154, 0x70158, 0x7015C, 0x70168, 0x7017C, 0x70080, 0x70084};
const uint32_t kCurCtl = 11, kCurBase = 12;
// PS_PWR_GATE, PS_VPHASE, PS_HPHASE, PS_CTRL, PS_WIN_POS; PS_WIN_SZ arms
const uint32_t kScale[kScalerRegs] = {0x68160, 0x68188, 0x68194, 0x68180, 0x68170, 0x68174};
const uint32_t kScCtl = 3, kScPos = 4, kScSize = 5;

const Reg kFixed[TRANS] = {
	{0x6C058, kAt, 0}, {0x6C05C, kAt, 0}, {0x46010, kAt, 0}, {0x46014, kAt, 0}, {0x46040, kAt, 0}, {0x46060, kAt, 0},
	{0x6C040, kAt, 0}, {0x6C044, kAt, 0}, {0x6C048, kAt, 0}, {0x6C04C, kAt, 0}, {0x6C050, kAt, 0}, {0x6C054, kAt, 0},
	{0x46000, kAt, 0}, {0x45404, kAt, 0}, {0x45008, kAt, 0}, {0x41000, kAt, 0}, {0x43208, kAt, 0}, {0x650C0, kAt, 0},
	{0x60400, kTrans, 0}, {0x70008, kTrans, 0},
	{0x60000, kTrans, 0}, {0x60004, kTrans, 0}, {0x60008, kTrans, 0}, {0x6000C, kTrans, 0}, {0x60010, kTrans, 0}, {0x60014, kTrans, 0},
	{0x6002C, kTrans, 0}, {0x60030, kTrans, 0}, {0x60034, kTrans, 0}, {0x60040, kTrans, 0}, {0x60044, kTrans, 0}, {0x60410, kTrans, 0},
	{0x60200, kTrans, 0},
	{0x60220, kTrans, 0}, {0x60224, kTrans, 0}, {0x60228, kTrans, 0}, {0x6022C, kTrans, 0}, {0x60230, kTrans, 0}, {0x60234, kTrans, 0},
	{0x60238, kTrans, 0}, {0x6023C, kTrans, 0},
	{0x6001C, kPipe, 0}, {0x70030, kPipe, 0}, {0x45270, kPipeWord, 0}, {0x46140, kTransWord, 0},
	{0x64000, kPort, 0}, {0x64040, kPort, 0}, {0x420C0, kPortWord, 0},
};

Reg which(uint32_t i)
{
	if (i < TRANS) return kFixed[i];
	if (i < SCALER1) return {0x64E00 + 4 * (i - TRANS), kPortTrans, 0};
	if (i < PLANE) {
		uint32_t k = i - SCALER1;
		return {kScale[k % kScalerRegs] + 0x100 * (k / kScalerRegs), kScaler, 0};
	}
	if (i < CURSOR) {
		uint32_t k = i - PLANE, o = kPlane[k % kPlaneRegs];
		return {0x70000 + o + 0x100 * (k / kPlaneRegs), kPipe, (uint8_t)(o >= 0x194 && o <= 0x1A0 && o != 0x19C)};       // colour keys
	}
	return {kCursor[i - CURSOR], kPipe, 0};
}

uint32_t at(const IDisp *d, uint32_t i)
{
	Reg r = which(i);
	switch (r.where) {
	case kTrans: return r.at + T(d);
	case kPipe: return r.at + P(d);
	case kScaler: return r.at + PF(d);
	case kPort: return r.at + D(d);
	case kPortTrans: return r.at + 0x60 * (uint32_t)d->ddi;
	case kPortWord: return r.at + 4 * (uint32_t)(d->ddi - 1);
	case kTransWord: return r.at + 4 * (uint32_t)d->trans;
	case kPipeWord: return r.at + 4 * (uint32_t)d->pipe;
	default: return r.at;
	}
}
bool there(const IDisp *d, uint32_t i) { return d->pipe < 2 || i < SCALER2 || i >= PLANE; }          // pipe C has one scaler
bool isDP(const IDisp *d) { return d->link == kIDDP; }

inline uint32_t get(const IDisp *d, uint32_t i) { return rd(d, at(d, i)); }
inline void put(const IDisp *d, uint32_t i, uint32_t v) { wr(d, at(d, i), v); }
inline void back(const IDisp *d, uint32_t i) { put(d, i, d->g9.v[i]); }
inline void flush(const IDisp *d, uint32_t i) { (void)get(d, i); }

const uint32_t DPLL_STATUS = 0x6C060, LOCKED = 3u << 30, CONF_RUNS = 1u << 30, BUF_IDLE = 1u << 7;
const uint32_t FUNC_WHO = 7u << 28 | 7u << 24;                    // port, mode
const uint32_t CH_OVERRIDE = 1u << 19 | 1u << 18;                 // DDI_TRAINING_OVERRIDE_ENABLE, _VALUE

inline uint32_t clockOff(const IDisp *d) { return 1u << (15 + d->ddi); }
inline uint32_t pllOf(const IDisp *d, uint32_t ctrl2) { return ctrl2 >> (3 * d->ddi + 1) & 3; }
inline uint32_t wellBits(const IDisp *d) { return 1u << 30 | 1u << 28 | 1u << (2 + 2 * d->ddi); }     // wells 2 and 1, the port's own
inline uint32_t audioBit(const IDisp *d, uint32_t bit) { return 1u << (4 * d->trans + bit); }          // 0: ELD valid, 2: output on

// off the bus: every register reads as ones
bool gone(IDisp *d)
{
	if (d->dead) return true;
	if (rd(d, at(d, LCPLL1)) != ~0u || rd(d, DPLL_STATUS) != ~0u) return false;
	d->dead = true;
	LOG(d, "gen9: the chip doesn't answer any more: the display is left alone from here on");
	return true;
}

// Everything twice: a register that reads differently the second time, or as ones, isn't something to write back
bool save(IDisp *d)
{
	uint32_t *v = d->g9.v;
	for (uint32_t i = 0; i < kRegs; i++) v[i] = there(d, i) ? get(d, i) : 0;
	for (uint32_t i = 0; i < kRegs; i++) {
		if (!there(d, i)) continue;
		uint32_t w = get(d, i);
		if (w == v[i] && (w != ~0u || which(i).ones)) continue;
		if (!gone(d)) LOG(d, "gen9: register %05x reads %08x, then %08x: the output stays on", at(d, i), v[i], w);
		return false;
	}
	return true;
}

// the DisplayPort link the firmware trained. false: one this code doesn't make
bool linkOf(const IDisp *d, IDState *s)
{
	const uint32_t *v = d->g9.v;
	static const uint32_t rate[3] = {540000, 270000, 162000};
	uint32_t pll = v[CTRL1] >> (6 * pllOf(d, v[CTRL2])), code = pll >> 1 & 7, width = v[BUF] >> 1 & 7;
	if (pll & 1u << 5 || code > 2 || (width != 0 && width != 1 && width != 3)) return false;
	*s = IDState{};
	s->rateKHz = rate[code];
	s->lanes = width + 1;
	s->enhanced = v[TP] & 1u << 18;
	s->bufCtl = v[BUF] & (1u << 16 | 1u << 4 | 7u << 1);          // lane reversal, DDI A's 4 lanes, width
	return true;
}

// is what was read an output that this code can bring back? nullptr: yes
const char *wrong(const IDisp *d)
{
	const uint32_t *v = d->g9.v;
	uint32_t mode = v[FUNC] >> 24 & 7, port = v[FUNC] >> 28 & 7;
	if (!(v[FUNC] & ON) || !(v[CONF] & ON) || !(v[CONF] & CONF_RUNS)) return "the pipe isn't running";
	if ((int)port != d->ddi || (int)mode != d->link || v[CLKSEL] >> 29 != port + 1) return "the pipe has another port";
	if (!(v[BUF] & ON)) return "the port is off";
	if (!(v[PLANE + kPlaneCtl] & ON)) return "plane 1 is off";
	if (!(v[VGA] & ON)) return "the VGA plane is on";
	if ((v[WELLS] & wellBits(d)) != wellBits(d)) return "a power well is off";
	if (v[DBUF] >> 30 != 3) return "the data buffer is off";
	if (v[CTRL2] & clockOff(d) || !(v[CTRL2] & 1u << (3 * d->ddi)) || !(v[CTRL1] & 1u << (6 * pllOf(d, v[CTRL2])))) return "the port's clock isn't a fixed one";
	if ((v[HTOTAL] & 0x1fff) < 319 || (v[VTOTAL] & 0x1fff) < 199) return "no timing";
	if (isDP(d)) {
		IDState s;
		if (!linkOf(d, &s) || !(v[TP] & ON)) return "an unusual DisplayPort link";
		for (int i = 0; i < 9; i++)                               // training may pick any of them
			if (!v[TRANS + 2 * i] && !v[TRANS + 2 * i + 1]) return "the firmware left voltage steps of the port empty";
	}
	return nullptr;
}

// the clocks and wells the output had are there and as they were
bool warm(IDisp *d)
{
	const uint32_t *v = d->g9.v, n = pllOf(d, v[CTRL2]);
	uint32_t lc = get(d, LCPLL1), st = rd(d, DPLL_STATUS), wells = get(d, WELLS), buf = get(d, DBUF), c1 = get(d, CTRL1);
	bool ok = (lc & LOCKED) == LOCKED && st & 1u << (8 * n) && (wells & wellBits(d)) == wellBits(d) && buf >> 30 == 3 &&
	          !((c1 ^ v[CTRL1]) >> (6 * n) & 0x3f);
	if (!ok && !gone(d))
		LOG(d, "gen9: no clock or power for the output (LCPLL1 %08x, PLL status %08x, wells %08x, buffer %08x)", lc, st, wells, buf);
	return ok;
}

void planesOn(IDisp *d)
{
	const uint32_t *v = d->g9.v;
	for (uint32_t p = 0; p < kPlanes; p++) {
		uint32_t b = PLANE + p * kPlaneRegs;
		if (!(v[b + kPlaneCtl] & ON)) continue;
		for (uint32_t i = 0; i < kPlaneRegs; i++) back(d, b + i);
	}
	if (v[CURSOR + kCurCtl] & 0x3f)                               // CUR_CTL has a mode, no enable bit
		for (uint32_t i = 0; i < 13; i++) back(d, CURSOR + i);
	flush(d, PLANE + kPlaneSurf);
}

// Planes, pipe, transcoder, port, in that order, whatever is on of them. false: the pipe doesn't stop, and the port and its clock
// are still on, for a pipe that runs without them can hang the machine
bool down(IDisp *d)
{
	const uint32_t *v = d->g9.v;
	uint32_t sound = v[AUDIO] & ~audioBit(d, 0);
	if (v[AUDIO] & audioBit(d, 0)) put(d, AUDIO, sound);          // the sound driver hears that its monitor goes
	if (v[FBC] & ON) put(d, FBC, v[FBC] & ~ON);
	put(d, CURSOR + kCurCtl, 0);
	put(d, CURSOR + kCurBase, 0);
	for (uint32_t p = kPlanes; p--;) {
		uint32_t b = PLANE + p * kPlaneRegs;
		if (!(v[b + kPlaneCtl] & ON)) continue;
		put(d, b + kPlaneCtl, 0);
		put(d, b + kPlaneSurf, 0);
	}
	flush(d, PLANE + kPlaneSurf);
	usleep_(d, 45000);                                            // one frame at 24 Hz, two at 60: the planes are off before the pipe is
	if (sound & audioBit(d, 2)) put(d, AUDIO, sound & ~audioBit(d, 2));
	put(d, CONF, v[CONF] & ~(ON | CONF_RUNS));
	flush(d, CONF);
	for (int i = 0; i < 2; i++)                                   // twice: one wrong "stopped" would take the clock from a running pipe
		if (!wait(d, at(d, CONF), CONF_RUNS, 0, 100000)) return false;
	put(d, FUNC, v[FUNC] & ~(ON | FUNC_WHO));
	for (uint32_t s = SCALER1; s < PLANE; s += kScalerRegs) {
		if (!(v[s + kScCtl] & ON)) continue;
		put(d, s + kScCtl, 0);
		put(d, s + kScPos, 0);
		put(d, s + kScSize, 0);
	}
	uint8_t sleep = 2;
	if (isDP(d)) auxDo(d, 8, 0x600, &sleep, 1);                   // before the port goes off, or the monitor reports a lost link
	else put(d, DIP, 0);
	put(d, CLKSEL, 0);
	put(d, BUF, v[BUF] & ~(ON | BUF_IDLE));
	if (isDP(d)) put(d, TP, v[TP] & ~ON);
	flush(d, BUF);
	if (!wait(d, at(d, BUF), BUF_IDLE, BUF_IDLE, 10000)) LOG(d, "gen9: port %c doesn't go idle", 'A' + d->ddi);
	put(d, CTRL2, v[CTRL2] | clockOff(d));
	flush(d, CTRL2);
	return true;
}

enum Up { kUp, kNoMonitor, kFailed };

// Did what makes the picture stay switched on? Read twice before it counts as off: one odd answer mustn't cost a second start
bool lit(IDisp *d)
{
	const uint32_t *v = d->g9.v;
	const uint32_t what[] = {FUNC, BUF, PLANE + kPlaneCtl, PLANE + kPlaneRegs + kPlaneCtl, PLANE + 2 * kPlaneRegs + kPlaneCtl};
	for (uint32_t i : what) {
		if (!(v[i] & ON) || get(d, i) & ON || get(d, i) & ON) continue;
		LOG(d, "gen9: register %05x didn't switch on", at(d, i));
		return false;
	}
	return true;
}

Up upAgain(IDisp *d)
{
	const uint32_t *v = d->g9.v;
	if (!warm(d)) return kFailed;
	IDState link;
	if (isDP(d)) {
		if (!linkOf(d, &link)) return kFailed;
		uint8_t on = 1, cap[16] = {};
		bool there = false;
		for (int i = 0; i < 3 && !there; i++) {                   // a receiver may need its first call to wake up
			there = auxDo(d, 8, 0x600, &on, 1) && auxDo(d, 9, 0, cap, 16) && cap[0];
			if (!there) usleep_(d, 1000);
		}
		if (!there) return gone(d) ? kFailed : kNoMonitor;
		if (cap[1] * 27000u < link.rateKHz || (cap[2] & 0x1f) < link.lanes) {     // another monitor by now
			LOG(d, "gen9: the monitor takes %u lanes at %u kHz, the output has %u at %u", cap[2] & 0x1f, cap[1] * 27000u, link.lanes, link.rateKHz);
			return kFailed;
		}
		for (int i = 0; i < 16; i++) d->sink.dpcd[i] = cap[i];
	}
	back(d, CTRL2);
	flush(d, CTRL2);
	for (uint32_t i = 0; i < 20; i++) back(d, TRANS + i);
	if (isDP(d) && !dpTrainLink(d, &link)) return kFailed;
	back(d, CLKSEL);
	if (!isDP(d)) {
		for (uint32_t i = 0; i < 8; i++) back(d, AVI + i);
		back(d, DIP);
	}
	for (uint32_t i = HTOTAL; i <= MSA; i++) back(d, i);
	back(d, PIPESRC);
	back(d, MISC);
	put(d, CONF, v[CONF] & ~(ON | CONF_RUNS));
	for (uint32_t s = SCALER1; s < PLANE; s += kScalerRegs)
		if (v[s + kScCtl] & ON)
			for (uint32_t i = 0; i < kScalerRegs; i++) back(d, s + i);
	back(d, LINETIME);
	back(d, FUNC);
	put(d, CONF, (v[CONF] & ~CONF_RUNS) | ON);
	flush(d, CONF);
	if (!isDP(d)) {
		// Skylake's workaround #1143: the port's lanes take the voltage step set above only through the training override
		put(d, CHICKEN, v[CHICKEN] | CH_OVERRIDE);
		flush(d, CHICKEN);
		usleep_(d, 1);
		put(d, CHICKEN, v[CHICKEN] & ~CH_OVERRIDE);
		put(d, BUF, (v[BUF] & ~BUF_IDLE) | ON);
		flush(d, BUF);
		usleep_(d, 600);
	}
	planesOn(d);
	if (!idRunning(d, nullptr)) { if (!gone(d)) LOG(d, "gen9: pipe %c counts no frames", 'A' + d->pipe); return kFailed; }
	if (!lit(d)) return kFailed;
	if (v[AUDIO] & (audioBit(d, 0) | audioBit(d, 2))) {
		put(d, AUDIO, v[AUDIO] & ~audioBit(d, 0));
		usleep_(d, 45000);
		back(d, AUDIO);
	}
	return kUp;
}

bool off(IDisp *d)
{
	if (d->g9.offFails >= 2 || gone(d)) return false;
	const char *why;
	if (!save(d)) return false;
	if ((why = wrong(d))) { LOG(d, "gen9: %s: the output stays on", why); return false; }
	if (!warm(d)) return false;
	if (down(d)) {
		d->on = false;
		return !gone(d);
	}
	if (gone(d)) return false;
	d->g9.offFails++;
	put(d, CONF, (d->g9.v[CONF] & ~CONF_RUNS) | ON);
	planesOn(d);
	back(d, AUDIO);
	LOG(d, "gen9: pipe %c doesn't stop (%08x): the picture %s%s", 'A' + d->pipe, get(d, CONF), idRunning(d, nullptr) ? "is back" : "STAYS AWAY",
	    d->g9.offFails >= 2 ? ", the output isn't turned off any more" : "");
	return false;
}

bool on(IDisp *d)
{
	for (int i = 0; i < 2; i++) {
		if (gone(d)) return false;
		Up u = upAgain(d);
		if (u == kUp) {
			d->on = true;
			d->g9.silent = false;
			d->g9.onFails = 0;
			return true;
		}
		if (gone(d)) return false;
		if (u == kNoMonitor) {
			if (!d->g9.silent) LOG(d, "gen9: the DisplayPort monitor doesn't answer");
			d->g9.silent = true;
			return false;
		}
		if (!warm(d)) break;                                  // nothing was touched, or nothing can be: no clock
		if (!down(d) && !gone(d)) LOG(d, "gen9: pipe %c doesn't stop after a failed start", 'A' + d->pipe);
	}
	if (d->g9.onFails < 255) d->g9.onFails++;
	if (!d->dead) LOG(d, "gen9: the output doesn't come back (try %u)", d->g9.onFails);
	return false;
}

} // namespace

// LCPLL1 is the display clock's own PLL: without it nothing here may be touched
bool idi::gen9ClockOn(const IDisp *d)
{
	if (d->ddi < 0) return false;
	uint32_t lc = rd(d, at(d, LCPLL1)), c2 = rd(d, at(d, CTRL2));
	return lc != ~0u && (lc & LOCKED) == LOCKED && !(c2 & clockOff(d)) && rd(d, DPLL_STATUS) & 1u << (8 * pllOf(d, c2));
}

bool idi::gen9Power(IDisp *d, bool want)
{
	if (want == d->on) return !want || idClockOn(d);
	return want ? on(d) : off(d);
}

bool idGen9Arm(IDisp *d)
{
	d->g9 = IDGen9Out{};
	const char *why = nullptr;
	if (d->gen != kIDGen9 || d->dead || !d->on) why = "no running Gen9 output";
	else if (d->pipes != 1) why = "more than one pipe runs";
	else if (d->pipe != d->trans || d->trans > 2 || d->ddi < 1 || d->ddi > 3) why = "not an external output (port B to D)";
	else if (d->link != kIDHDMI && d->link != kIDDVI && d->link != kIDDP) why = "neither HDMI, DVI nor DisplayPort";
	else if (!save(d)) return false;                              // has said why
	else why = wrong(d);
	if (!why && !warm(d)) return false;
	if (why) { LOG(d, "gen9: the output can't be turned off: %s", why); return false; }
	d->g9.armed = true;
	return true;
}
