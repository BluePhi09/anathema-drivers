// SPDX-License-Identifier: MIT
// idisp for Gen9 chips (Skylake .. Comet Lake): the running output off and on again, for a display that sleeps, and an output
// started from nothing (gen9Cold, gen9Mode at the end).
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
// Ran on a real chip (HD 530, 8086:1912 rev 6, one DVI monitor on port C, harness/idisp_vfio): off and on of the firmware's picture.
// Everything else, DisplayPort above all, is simulated in idisp_gen9_test.cpp.
#include "idisp_int.h"
#include "idisp_gen9.h"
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

// DPLL 1 to 3 make the ports' clocks, one for each output; DPLL 0 is the display's own
inline uint32_t ownPll(const IDisp *d) { return 1 + d->num; }
const uint32_t kPllOn[4] = {LCPLL1, LCPLL2, WRPLL1, WRPLL2};

// for a word whose other bits must stay: what two reads in a row agree on
bool steady(const IDisp *d, uint32_t reg, uint32_t *v)
{
	for (int i = 0; i < 4; i++) {
		*v = rd(d, reg);
		if (*v == rd(d, reg) && *v != ~0u) return true;
	}
	return false;
}

// Two words have bits of every output, and the other one may have changed its own since this one was read: DPLL_CTRL2 ...
void portClock(IDisp *d, bool run)
{
	uint32_t w = d->g9.v[CTRL2] | (run ? 0 : clockOff(d));
	const uint32_t mine = clockOff(d) | 7u << (3 * d->ddi);
	if (shared(d)) w = idChip(d)->ctrl2 = (idChip(d)->ctrl2 & ~mine) | (w & mine);
	put(d, CTRL2, w);
	flush(d, CTRL2);
}
// ... and the sound's
void sound(IDisp *d, uint32_t w)
{
	const uint32_t mine = 0xfu << (4 * d->trans);
	uint32_t now;
	if (shared(d)) {
		if (!steady(d, at(d, AUDIO), &now)) return;
		w = (now & ~mine) | (w & mine);
	}
	put(d, AUDIO, w);
}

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
	const uint32_t quiet = v[AUDIO] & ~audioBit(d, 0);
	if (v[AUDIO] & audioBit(d, 0)) sound(d, quiet);          // the sound driver hears that its monitor goes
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
	if (quiet & audioBit(d, 2)) sound(d, quiet & ~audioBit(d, 2));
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
	// a write may have been lost and its answer wrong: the clock goes only from what really is off (asked twice: one odd answer is none)
	for (int i = 0;; i++) {
		const uint32_t conf = get(d, CONF), func = get(d, FUNC), buf = get(d, BUF);
		if (!(conf & (ON | CONF_RUNS)) && !(func & ON) && !(buf & ON)) break;
		if (!i) continue;
		if (!gone(d)) LOG(d, "gen9: pipe %08x, transcoder %08x, port %08x still on: their clock stays", conf, func, buf);
		return true;
	}
	portClock(d, false);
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
	portClock(d, true);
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
		sound(d, v[AUDIO] & ~audioBit(d, 0));
		usleep_(d, 45000);
		sound(d, v[AUDIO]);
	}
	return kUp;
}

const uint32_t MAIL = 0x138124, MAIL_LO = 0x138128, MAIL_HI = 0x13812C, MAIL_CDCLK = 7, MAIL_SAGV = 0x21;

// tell the power controller something, again and again until its answer has one of the bits wanted
bool mail(IDisp *d, uint32_t what, uint32_t value, uint32_t wanted)
{
	for (int i = 0; i < 30; i++) {
		if (!wait(d, MAIL, ON, 0, 1000)) return false;
		wr(d, MAIL_LO, value);
		wr(d, MAIL_HI, 0);
		wr(d, MAIL, ON | what);
		if (!wait(d, MAIL, ON, 0, 1000)) return false;
		const uint32_t v = rd(d, MAIL_LO);
		if (v != ~0u && (!wanted || v & wanted)) return true;
		usleep_(d, 100);
	}
	return false;
}

// The chip may stop the memory for up to 30 us to change its clock (SAGV). i915 allows that for one pipe only
// (skl_watermark.c, intel_pcode, both MIT). A chip that doesn't know the request keeps its buffers' 38 us at 4K60, see gen9Mode()
void memoryClock(IDisp *d, bool two)
{
	IDChip *c = idChip(d);
	if (!shared(d) || c->sagvNone || two == c->sagvOff) return;
	c->sagvOff = false;                                           // also if the answer gets lost: the next one asks again
	if (!mail(d, MAIL_SAGV, two ? 0 : 3, two ? 1 : 0)) {
		if (!two || gone(d)) return;
		c->sagvNone = true;
		LOG(d, "gen9: the memory's clock can't be held: two monitors run without that");
		return;
	}
	c->sagvOff = two;
}

bool off(IDisp *d)
{
	if (d->g9.offFails >= 2 || gone(d)) return false;
	const char *why;
	const IDGen9Out was = d->g9;                                  // a bad read mustn't be what gen9Back() turns the picture on with
	bool good = save(d);
	if (good && (why = wrong(d))) { LOG(d, "gen9: %s: the output stays on", why); good = false; }
	if (!good) { d->g9 = was; return false; }
	if (!warm(d)) return false;
	if (down(d)) {
		d->on = false;
		if (!gone(d)) memoryClock(d, othersOn(d) > 1);        // two others may still run
		return !gone(d);
	}
	if (gone(d)) return false;
	d->g9.offFails++;
	put(d, CONF, (d->g9.v[CONF] & ~CONF_RUNS) | ON);
	planesOn(d);
	sound(d, d->g9.v[AUDIO]);
	LOG(d, "gen9: pipe %c doesn't stop (%08x): the picture %s%s", 'A' + d->pipe, get(d, CONF), idRunning(d, nullptr) ? "is back" : "STAYS AWAY",
	    d->g9.offFails >= 2 ? ", the output isn't turned off any more" : "");
	return false;
}

// Intel's PRM vol. 12 (Kaby Lake), "Maximum Memory Read Bandwidth": all planes together at most 60 % of what the memory gives. The
// slowest a Gen9 chip takes is one channel of DDR3-1333, 10.6 GB/s: 6.4 GB/s of 4 byte pixels. Three monitors at 4K60 just fit
const uint32_t kMostPixelsKHz = 1600000;

bool on(IDisp *d)
{
	if (!gen9Fits(d, d->cur.pclkKHz)) return false;
	if (othersOn(d) && !gone(d)) memoryClock(d, true);
	for (int i = 0; i < 2; i++) {
		if (gone(d)) return false;
		Up u = upAgain(d);
		if (u == kUp && !gone(d)) {                           // ones look like a frame counter that moves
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


// ---- from nothing: no picture of the firmware to copy, after a reset for example
const uint32_t RESET_WARN = 0x46408, FUSES = 0x42000, IO_BOOST = 0x6C00C;

bool well(IDisp *d, uint32_t *asked, uint32_t requests)           // a request's state is the bit below it
{
	*asked |= requests;
	put(d, WELLS, *asked);
	if (wait(d, at(d, WELLS), requests >> 1, requests >> 1, 1000)) return true;
	LOG(d, "gen9: power well doesn't come on (asked %08x, is %08x)", *asked, get(d, WELLS));
	return false;
}

bool fuses(IDisp *d, uint32_t group)                              // is the power of this group handed out?
{
	const uint32_t bit = 1u << (27 - group);
	if (wait(d, FUSES, bit, bit, 1000)) return true;
	LOG(d, "gen9: no power for group %u (fuses %08x)", group, rd(d, FUSES));
	return false;
}

// the power controller has to know before the display clock changes, and what it is afterwards
bool clockMail(IDisp *d, uint32_t value, uint32_t wanted) { return mail(d, MAIL_CDCLK, value, wanted); }

// The display clock's rates, by the fuse that limits them (i915_reg.h SKL_DFSM_CDCLK_LIMIT), their select field (CDCLK_CTL) and the
// voltage step the power controller has to hear (intel_cdclk.c skl_calc_voltage_level); all MIT
const uint32_t LIMIT_FUSE = 0x51000, CD_OVERRIDE = 1u << 19;
const struct { uint32_t kHz, select, letter; } kClock[4] = {{675000, 3, 3}, {540000, 1, 2}, {450000, 0, 1}, {337500, 2, 0}};

uint32_t clockRate(uint32_t cdclk)                                // 0: not one of this chip's
{
	const uint32_t kHz = ((cdclk & 0x7ff) + 2) * 500;
	return kHz < 300000 || kHz > 675000 ? 0 : kHz;
}

const uint32_t kPanels[] = {0x64000, 0x64400, 0x6F400, 0x7F008};       // ports A and E, the panel's transcoder and pipe

// The display clock. One that runs stays as it is: what the firmware chose fits this chip. One that is off starts in the order of
// i915's skl_set_cdclk() (MIT) with its workaround 1183 (the override bit)
bool displayClock(IDisp *d)
{
	uint32_t lc, letter;
	if (!steady(d, at(d, LCPLL1), &lc)) return false;
	if ((lc & LOCKED) != LOCKED) {
		uint32_t c1;
		if (lc & ON) { LOG(d, "gen9: the display clock's PLL has no lock (%08x)", lc); return false; }
		if (!steady(d, at(d, CTRL1), &c1) || !clockMail(d, 3, 1)) { LOG(d, "gen9: the display clock may not be started"); return false; }
		// the rate it ran at before the sleep, else the highest this chip's fuse allows: the modes on offer need it
		uint32_t fuse;
		if (!steady(d, LIMIT_FUSE, &fuse)) return false;
		uint32_t pick = fuse >> 23 & 3;
		for (uint32_t i = pick; i < 4; i++) if (kClock[i].kHz == idChip(d)->cdclkSeen) pick = i;
		const uint32_t rate = kClock[pick].select << 26 | (kClock[pick].kHz / 500 - 2);
		letter = kClock[pick].letter;
		put(d, CDCLK, rate);
		put(d, CDCLK, rate | CD_OVERRIDE);
		put(d, CTRL1, (c1 & ~0x3fu) | 2u << 1 | 1);               // DPLL0 at 810 MHz
		if ((get(d, CDCLK) & 0xc0007ff) != rate || (get(d, CTRL1) & 0x3f) != (2u << 1 | 1)) {     // else it runs at nobody knows what
			LOG(d, "gen9: the display clock doesn't take its rate (%08x)", get(d, CDCLK));
			return false;
		}
		put(d, LCPLL1, ON);
		if (!wait(d, at(d, LCPLL1), LOCKED, LOCKED, 5000)) { LOG(d, "gen9: the display clock's PLL doesn't lock"); return false; }
		put(d, CDCLK, CD_OVERRIDE);
		put(d, CDCLK, rate | CD_OVERRIDE);
		put(d, CDCLK, rate);
		flush(d, CDCLK);
		if (!clockMail(d, letter, 0)) LOG(d, "gen9: the power controller doesn't take the display clock");
	}
	uint32_t cd;
	if (!steady(d, at(d, CDCLK), &cd)) return false;
	const uint32_t kHz = clockRate(cd);
	if (!kHz) { LOG(d, "gen9: display clock %08x?", cd); return false; }
	idChip(d)->cdclkKHz = idChip(d)->cdclkSeen = kHz;
	return true;
}

} // namespace

// Every pipe, ports B to D and this output's PLL, whoever set them, but not what another output of ours shows. false: a pipe doesn't stop, its port and clock are left on
bool idi::gen9AllOff(IDisp *d)
{
	uint32_t conf[3], ctrl2;
	bool any = false;
	uint32_t pipes = 0, ports = 0;                                // the other outputs'
	for (uint32_t i = 0; i < kIDOuts; i++)
		if (const IDisp *o = other(d, i)) if (o->on) { pipes |= 1u << o->pipe; ports |= 1u << o->ddi; }
	put(d, FBC, 0);
	if (!pipes) put(d, AUDIO, 0);
	else if (d->trans >= 0) sound(d, 0);
	for (uint32_t p = 0; p < 3; p++) {
		const uint32_t o = p * 0x1000;
		if (pipes & 1u << p) continue;
		if (!steady(d, 0x70008 + o, &conf[p])) return false;
		any = any || conf[p] & (ON | CONF_RUNS);
		wr(d, 0x70080 + o, 0);
		wr(d, 0x70084 + o, 0);
		for (uint32_t i = 0; i < kPlanes; i++) { wr(d, 0x70180 + o + 0x100 * i, 0); wr(d, 0x7019C + o + 0x100 * i, 0); }
	}
	if (any) usleep_(d, 45000);
	for (uint32_t p = 0; p < 3; p++) {
		const uint32_t o = p * 0x1000;
		if (pipes & 1u << p) continue;
		if (conf[p] & (ON | CONF_RUNS)) {
			wr(d, 0x70008 + o, conf[p] & ~(ON | CONF_RUNS));
			for (int i = 0; i < 2; i++)
				if (!wait(d, 0x70008 + o, CONF_RUNS, 0, 100000)) { LOG(d, "gen9: pipe %c doesn't stop", 'A' + (int)p); return false; }
		}
		wr(d, 0x60400 + o, 0);
		wr(d, 0x60200 + o, 0);
		for (uint32_t i = 0; i < (p < 2 ? 2u : 1u); i++)
			for (uint32_t k = kScCtl; k <= kScSize; k++) wr(d, kScale[k] + 0x100 * i + 0x800 * p, 0);
		wr(d, 0x46140 + 4 * p, 0);
	}
	for (uint32_t p = 1; p <= 3; p++) {
		const uint32_t b = 0x64000 + 0x100 * p;
		uint32_t v;
		if (ports & 1u << p) continue;
		if (!steady(d, b, &v)) return false;
		if (!(v & ON)) continue;
		wr(d, b, v & ~(ON | BUF_IDLE));
		wr(d, b + 0x40, 0);
		if (!wait(d, b, BUF_IDLE, BUF_IDLE, 10000)) LOG(d, "gen9: port %c doesn't go idle", 'A' + (int)p);
	}
	if (!steady(d, at(d, CTRL2), &ctrl2)) return false;
	idChip(d)->ctrl2 = ctrl2 | (~ports & 0xe) << 15;
	put(d, CTRL2, idChip(d)->ctrl2);
	flush(d, CTRL2);
	put(d, kPllOn[ownPll(d)], 0);
	d->on = false;
	return true;
}

// Skylake's "sequence to initialize the display": reset handshake, power wells, display clock, data buffer. Then all off
bool idi::gen9Cold(IDisp *d)
{
	uint32_t v, asked;
	if (!steady(d, at(d, LCPLL1), &v)) { LOG(d, "gen9: no answer from the chip"); return false; }
	d->g9 = IDGen9Out{};                                          // not before: with it gen9Back() finds a picture that still runs
	if ((v & LOCKED) != LOCKED) {                                 // a sleep: whatever another output believes, it is off
		for (uint32_t i = 0; i < kIDOuts; i++) if (IDisp *o = other(d, i)) o->on = false;
		idChip(d)->sagvOff = false;
	}
	if (!othersOn(d)) idChip(d)->cdclkKHz = 0;
	if (!steady(d, RESET_WARN, &v)) { LOG(d, "gen9: no answer from the chip"); return false; }
	if (!(v & 1u << 4)) wr(d, RESET_WARN, v | 1u << 4);
	if (!fuses(d, 0)) return false;
	if (!steady(d, at(d, WELLS), &v)) return false;
	asked = v & 0xAAAAAAAA;
	if (!well(d, &asked, 1u << 29 | 1u << 1) || !fuses(d, 1)) return false;
	if (!displayClock(d)) return false;
	// well 2, and the ports' own: the AUX channels and the registers of pipes B and C live there
	if (!well(d, &asked, 1u << 31) || !fuses(d, 2) || !well(d, &asked, 1u << 5 | 1u << 7 | 1u << 9)) return false;
	for (uint32_t a : kPanels) {
		if (!steady(d, a, &v)) return false;
		if (v & ON) { LOG(d, "gen9: a laptop panel or port E is half on: left alone"); return false; }
	}
	if (!gen9AllOff(d) || !steady(d, at(d, DBUF), &v)) return false;
	put(d, DBUF, v | ON);
	if (!wait(d, at(d, DBUF), 3u << 30, 3u << 30, 1000)) { LOG(d, "gen9: the data buffer doesn't come on"); return false; }
	if (!steady(d, at(d, VGA), &v)) return false;
	if (!(v & ON)) put(d, VGA, v | ON);
	LOG(d, "gen9: ready to start from nothing: display clock %u kHz, wells %08x", idChip(d)->cdclkKHz, get(d, WELLS));
	return true;
}

// The Gen9 part of idCompute(), which has done timing, port, infoframe and the DisplayPort link
bool idi::gen9Compute(const IDisp *d, const IDSurface &surf, IDState *s)
{
	// levels as in the PRM's buffer table for S and H chips. Entries 3, 6 and 8 take the I_boost of IO_BOOST
	static const uint32_t dp[9][2] = {{0x2016, 0xA0}, {0x5012, 0x9B}, {0x7011, 0x88}, {0x80009010, 0xC0}, {0x2016, 0x9B}, {0x5012, 0x88},
		{0x80007011, 0xC0}, {0x2016, 0xDF}, {0x80005012, 0xC0}};
	if (surf.ggtt & 0x3ffff) return false;                        // a linear plane wants 256 KB
	if (isDP(d)) {
		for (int i = 0; i < 9; i++) { s->trans[2 * i] = dp[i][0]; s->trans[2 * i + 1] = dp[i][1]; }
		s->pll = s->clkSel = 0;
	} else {
		IDGen9Pll pll;
		if (!idGen9Wrpll(s->pclkKHz, &pll)) return false;
		s->pll = pll.cfgcr1;
		s->clkSel = pll.cfgcr2;
		// the board's own voltage step, if the firmware has put one there
		if (!s->trans[18]) { s->trans[18] = kIDGen9HDMI[8][0]; s->trans[19] = kIDGen9HDMI[8][1]; }
	}
	s->pfCtl = s->pfCtl ? ON : 0;                                 // scaler 1, bound to the pipe
	s->planeCtl = ON | 1u << 26 | 1u << 13;                       // XRGB8888, linear, no gamma table
	s->planeStride = surf.stride / 64;
	s->planeSurf = surf.ggtt;
	s->linetime = smaller(up((uint64_t)((s->htotal >> 16) + 1) * 8000, s->pclkKHz), 0x1ff);
	return true;
}

// May this output run at this pixel clock beside the others that run now? Asked before anything is touched, theirs or its own
bool idi::gen9Fits(IDisp *d, uint32_t kHz)
{
	uint32_t sum = kHz;
	for (uint32_t i = 0; i < kIDOuts; i++) if (const IDisp *o = other(d, i)) if (o->on) sum += o->cur.pclkKHz;
	const bool fits = sum <= kMostPixelsKHz || sum == kHz;
	if (!fits && !d->tight) LOG(d, "gen9: output %u stays as it is: %u kHz and the other monitors' are more than the memory is sure to give", d->num, kHz);
	d->tight = !fits;
	return fits;
}

// The output, off or on, at this mode. false: it is off (or, with d->on, doesn't go off)
bool idi::gen9Mode(IDisp *d, const IDState *s)
{
	uint32_t *v = d->g9.v, c1, c2, boost, chicken;
	const uint32_t PLL = ownPll(d), cfg = 2 * (PLL - 1);
	if (d->dead || (d->on && !off(d) && !gen9Cold(d))) return false;
	d->link = (int)(s->funcCtl >> 24 & 7);
	put(d, kPllOn[PLL], 0);
	if (!wait(d, DPLL_STATUS, 1u << (8 * PLL), 0, 5000) || !steady(d, at(d, CTRL1), &c1) || !steady(d, at(d, CTRL2), &c2) ||
	    !steady(d, IO_BOOST, &boost) || !steady(d, at(d, CHICKEN), &chicken)) {
		if (!gone(d)) LOG(d, "gen9: the port's PLL isn't free");
		return false;
	}
	const uint32_t rate = s->rateKHz == 540000 ? 0 : s->rateKHz == 270000 ? 1 : 2, field = isDP(d) ? rate << 1 | 1 : 1u << 5 | 1;
	c1 = (c1 & ~(0x3fu << (6 * PLL))) | field << (6 * PLL);
	put(d, CTRL1, c1);
	flush(d, CTRL1);
	if (!isDP(d)) {
		put(d, CFG1_1 + cfg, s->pll);
		put(d, CFG2_1 + cfg, s->clkSel);
		flush(d, CFG2_1 + cfg);
	}
	put(d, kPllOn[PLL], ON);
	if (!wait(d, DPLL_STATUS, 1u << (8 * PLL), 1u << (8 * PLL), 5000)) { LOG(d, "gen9: the port's PLL doesn't lock"); return false; }
	const uint32_t step = 8 + 3 * (uint32_t)d->ddi;
	if (!(boost >> step & 7)) wr(d, IO_BOOST, (boost & ~(0x1fu << 23)) | 1u << step);

	for (uint32_t i = 0; i < kRegs; i++) v[i] = 0;
	v[CTRL1] = c1;
	v[CTRL2] = (c2 & ~(clockOff(d) | 3u << (3 * d->ddi + 1))) | (PLL << 1 | 1u) << (3 * d->ddi);
	v[CHICKEN] = chicken & ~CH_OVERRIDE;
	v[FUNC] = s->funcCtl | ON;
	v[CONF] = ON;
	v[HTOTAL] = s->htotal; v[HBLANK] = s->hblank; v[HSYNC] = s->hsync;
	v[VTOTAL] = s->vtotal; v[VBLANK] = s->vblank; v[VSYNC] = s->vsync;
	v[DATA_M] = s->dataM; v[DATA_N] = s->dataN; v[LINK_M] = s->linkM; v[LINK_N] = s->linkN;
	v[MSA] = s->msa;
	v[DIP] = s->dipCtl;
	for (uint32_t i = 0; i < 8; i++) v[AVI + i] = s->avi[i];
	v[PIPESRC] = s->pipesrc;
	v[LINETIME] = s->linetime;
	v[CLKSEL] = (uint32_t)(d->ddi + 1) << 29;
	v[BUF] = s->bufCtl | ON;
	if (isDP(d)) v[TP] = ON | (s->enhanced ? 1u << 18 : 0) | 3u << 8;
	for (uint32_t i = 0; i < 20; i++) v[TRANS + i] = s->trans[i];
	v[SCALER1 + kScCtl] = s->pfCtl;
	v[SCALER1 + kScSize] = s->pfSize;
	// One plane, so nearly the whole data buffer (896 blocks) is its own, less the cursor's. It asks for more at 160 blocks: that is
	// 82 KB, 38 us of the fastest mode (4K60), longer than any wait for memory. No deeper levels, so memory never goes to rest for it
	v[PLANE + 0] = s->planeStride;
	v[PLANE + 2] = (s->pipesrc & 0x1fff) << 16 | s->pipesrc >> 16;
	v[PLANE + 8] = ON | 2u << 14 | 160;
	// Several outputs: each has its fixed part from the first mode on, monitor or not, so that none ever has to shrink while it runs.
	// Equal parts for all pipes are the PRM's own way ("Display Buffer Allocation", multi-pipe); its last 4 blocks are not ours
	const uint32_t part = 892 / kIDOuts, from = part * d->num;
	v[PLANE + 18] = shared(d) ? (from + part - 19) << 16 | from : 859u << 16;
	v[PLANE + kPlaneCtl] = s->planeCtl;
	v[PLANE + kPlaneSurf] = s->planeSurf;
	d->g9.armed = true;
	return on(d);
}

// LCPLL1 is the display clock's own PLL: without it nothing here may be touched
bool idi::gen9ClockOn(const IDisp *d)
{
	if (d->ddi < 0) return false;
	uint32_t lc = rd(d, at(d, LCPLL1)), c2 = rd(d, at(d, CTRL2));
	return lc != ~0u && (lc & LOCKED) == LOCKED && !(c2 & clockOff(d)) && rd(d, DPLL_STATUS) & 1u << (8 * pllOf(d, c2));
}

// Someone wants a picture from a chip that had stopped answering (one asleep, D3, reads as ones too): does it answer again? What
// it was doing then nobody knows, so a picture that doesn't run is first taken down in order
bool idi::gen9Back(IDisp *d)
{
	uint32_t v;
	if (!steady(d, at(d, LCPLL1), &v) || (v & LOCKED) != LOCKED || !steady(d, at(d, WELLS), &v)) return false;
	d->dead = false;
	LOG(d, "gen9: the chip answers again");
	if ((v & wellBits(d)) != wellBits(d)) { d->on = false; return true; }
	// it went away in the middle of a start from nothing: the pipe may still run, and its PLL mustn't go before it
	if (!d->g9.armed) return !d->on || gen9Cold(d);
	d->on = idRunning(d, nullptr) && lit(d);
	if (!d->on && !down(d)) LOG(d, "gen9: pipe %c doesn't stop", 'A' + d->pipe);
	return !d->dead;
}

bool idi::gen9Power(IDisp *d, bool want)
{
	if (want == d->on) return !want || idClockOn(d);
	return want ? on(d) : off(d);
}

// ---- interrupts. Skylake PRM vol. 12, "Interrupt Service Routine", and vol. 2c: MASTER_INT_CTL (what waits, by kind, and one
// switch for all), DE_PIPE_INTERRUPT (ISR, IMR, IIR, IER of each pipe; an IIR keeps a second event and shows it once cleared),
// SDE_INTERRUPT and SHOTPLUG_CTL (ports B to D as on Haswell)
namespace {
const uint32_t MASTER = 0x44200, MASTER_PCH = 1u << 23, VBLANK_EV = 1;
const uint32_t PIPES = 7;                  // of irqBits: bit n = pipe n's vblank is wanted
const uint32_t UNDERRUN = 1u << 31;        // only a pulse: IIR keeps it if IMR lets it through. No interrupt of its own: read with the next vblank
inline uint32_t masterPipe(const IDisp *d) { return 1u << (16 + d->pipe); }
inline uint32_t pipeIrq(const IDisp *d, uint32_t reg) { return 0x44400 + 0x10 * (uint32_t)d->pipe + reg; }
enum { IMR = 4, IIR = 8, IER = 12 };
// the render and the copy engine: they wait in the same word, and their driver clears and switches them itself
const uint32_t MASTER_GT = 3, GT_IER = 0x4430C;
inline uint32_t vblankOf(const IDisp *d) { return idChip(d)->irqBits >> d->pipe & 1 ? VBLANK_EV : 0; }
inline uint32_t masterOn(const IDisp *d) { return idChip(d)->irqBits || idChip(d)->gt ? DE_MASTER : 0; }

void sources(IDisp *d)
{
	const uint32_t want = vblankOf(d);
	wr(d, pipeIrq(d, IER), 0);
	wr(d, pipeIrq(d, IMR), ~(want ? want | UNDERRUN : 0));
	for (int i = 0; i < 2; i++) { wr(d, pipeIrq(d, IIR), ~0u); (void)rd(d, pipeIrq(d, IIR)); }
	wr(d, pipeIrq(d, IER), want);
}
}

void idi::gen9IrqOn(IDisp *d, bool vblank, bool hotplug)
{
	wr(d, MASTER, 0);
	(void)rd(d, MASTER);
	IDChip *c = idChip(d);
	const uint32_t mine = 1u << d->pipe, was = c->irqHpd, ev = (c->irqBits & PIPES & ~mine) | (vblank ? mine : 0);
	c->hpdFor = (c->hpdFor & ~mine) | (hotplug ? mine : 0);
	c->irqHpd = c->hpdFor ? kIDSockets : 0;
	c->irqBits = ev || c->hpdFor ? DE_MASTER | ev | (c->hpdFor ? DE_PCH : 0) : 0;
	sources(d);
	if (!shared(d) || c->irqHpd != was)                // watch() forgets the events that wait: another output may need them
		if (const IDPlug *p = idPlug(d)) p->watch(d, c->irqHpd);
	wr(d, MASTER, masterOn(d));                        // the 3D driver's interrupts go on
	(void)rd(d, MASTER);
}

void idi::gen9IrqOff(IDisp *d)
{
	if (idChip(d)->irqBits) gen9IrqOn(d, false, false);        // never on: the firmware's stay as they are
}

void idi::gen9IrqGT(IDisp *d, void (*fn)(void *), void *ctx)
{
	wr(d, MASTER, 0);
	(void)rd(d, MASTER);
	idChip(d)->gt = fn;
	idChip(d)->gtCtx = ctx;
	idChip(d)->gtOff = idChip(d)->gtPause = 0;
	wr(d, MASTER, masterOn(d));
	(void)rd(d, MASTER);
}

bool idi::gen9IrqCheck(IDisp *d)
{
	const uint32_t m = rd(d, MASTER), hpd = idChip(d)->irqHpd << 20;
	const bool ours = idChip(d)->irqBits != 0;                 // else only the 3D driver's: the pipe's registers may have no power
	const bool sockets = ours && idPlug(d);            // else those registers are the firmware's
	// SDEIMR keeps only the bits the chip has (HD 530: 03020000 after ff1fffff): ours alone count, SDEIER stops the others
	if (m == ~0u) return false;                        // no chip answers: next time
	if (idChip(d)->gt && idChip(d)->gtOff && !--idChip(d)->gtOff) wr(d, GT_IER, idChip(d)->gtIer);
	uint32_t saw[6] = {m, 0, 0, 0, sockets ? rd(d, SDEIMR) : 0, sockets ? rd(d, SDEIER) : hpd}, pipes = 0;
	bool set = true;
	for (uint32_t i = 0; ours && i < kIDOuts; i++) {   // what is kept to be told is the first wrong pipe's, else the last one's
		const IDisp *o = nth(d, i);
		if (!o) continue;
		pipes |= masterPipe(o);
		if (!set) continue;
		const uint32_t want = vblankOf(o);
		saw[1] = rd(d, pipeIrq(o, IMR));
		saw[2] = rd(d, pipeIrq(o, IER));
		saw[3] = rd(d, pipeIrq(o, IIR));
		set = saw[1] == ~(want ? want | UNDERRUN : 0) && saw[2] == want;
	}
	// an event that waits is a lost message only if none came since the last look; else it may just be on its way, and
	// setting up again would swallow it
	const bool waits = m & ((ours ? pipes | MASTER_PCH : 0) | (idChip(d)->gt ? MASTER_GT : 0)), came = idChip(d)->irqs != idChip(d)->irqsLooked;
	idChip(d)->irqsLooked = idChip(d)->irqs;
	const bool good = m >> 31 && set && !(saw[4] & hpd) && saw[5] == hpd;
	if (good && (!waits || came)) return false;
	for (int i = 0; i < 6; i++) idChip(d)->irqSaw[i] = saw[i];
	wr(d, MASTER, 0);
	(void)rd(d, MASTER);
	for (uint32_t i = 0; ours && i < kIDOuts; i++) if (IDisp *o = nth(d, i)) sources(o);
	if (sockets) {                                     // not watch(): an event that waits there is still to come
		wr(d, SDEIMR, ~hpd);
		wr(d, SDEIER, hpd);
	}
	wr(d, MASTER, DE_MASTER);                          // off and on: what stands there makes a new message
	(void)rd(d, MASTER);
	return true;
}

uint32_t idi::gen9Irq(IDisp *d, uint64_t ms)
{
	uint32_t ev = 0, pipes = 0;
	wr(d, MASTER, 0);
	const uint32_t m = rd(d, MASTER);
	const bool gone = m == ~0u;
	if (idChip(d)->irqHpd) wr(d, SDEIER, 0);                   // as in idIrq()
	if (!gone && idChip(d)->irqHpd && m & MASTER_PCH)
		if (const uint32_t at = idPlug(d)->event(d)) { idChip(d)->plugSeen |= at; ev |= kIDEvHotplug; }
	for (uint32_t i = 0; !gone && i < kIDOuts; i++) {
		IDisp *o = nth(d, i);
		if (!o || !(m & masterPipe(o))) continue;
		pipes |= masterPipe(o);
		const uint32_t is = rd(d, pipeIrq(o, IIR));
		wr(d, pipeIrq(o, IIR), is);
		if (is != ~0u && is & vblankOf(o)) ev |= idEvVblank(i);
		if (is != ~0u && is & UNDERRUN) o->dry++;
	}
	if (ms - idChip(d)->irqSince >= 1000) { idChip(d)->irqSince = ms; idChip(d)->irqCount = idChip(d)->irqAll = 0; }
	if (idChip(d)->gt && !gone && m & MASTER_GT) {
		idChip(d)->gt(idChip(d)->gtCtx);
		// As in idIrq(): off, and another try after 1 s, then 2, 4 up to 64. Only what still waits after its handler counts, since
		// many short jobs make 25000 honest ones a second. Also in a pause: an engine reset switches its causes on again
		if (rd(d, MASTER) & MASTER_GT && ++idChip(d)->irqAll > 20000) {
			idChip(d)->gtIer = rd(d, GT_IER);
			wr(d, GT_IER, 0);
			idChip(d)->gtOff = idChip(d)->gtPause = idChip(d)->gtPause ? idChip(d)->gtPause < 64 ? idChip(d)->gtPause * 2 : 64 : 1;
			idChip(d)->irqAll = 0;
			ev |= kIDEvGTStorm;
		}
	}
	if (!gone && m & (pipes | MASTER_PCH) && ++idChip(d)->irqCount > 5000) {
		for (uint32_t i = 0; i < kIDOuts; i++) if (IDisp *o = nth(d, i)) gen9IrqOn(o, false, false);
		idChip(d)->irqOff = true;
		return ev | kIDEvStorm;
	}
	wr(d, MASTER, masterOn(d));
	(void)rd(d, MASTER);
	if (idChip(d)->irqHpd) wr(d, SDEIER, idChip(d)->irqHpd << 20);
	return ev;
}

bool idGen9Arm(IDisp *d)
{
	d->g9 = IDGen9Out{};
	const char *why = nullptr;
	if (d->gen != kIDGen9 || d->dead || !d->on) why = "no running Gen9 output";
	else if (idChip(d)->pipes != 1) why = "more than one pipe runs";
	else if (d->pipe != d->trans || d->trans > 2 || d->ddi < 1 || d->ddi > 3) why = "not an external output (port B to D)";
	else if (d->link != kIDHDMI && d->link != kIDDVI && d->link != kIDDP) why = "neither HDMI, DVI nor DisplayPort";
	else if (!save(d)) return false;                              // has said why
	else why = wrong(d);
	if (!why && !warm(d)) return false;
	if (why) { LOG(d, "gen9: the output can't be turned off: %s", why); return false; }
	d->g9.armed = true;
	return true;
}

bool idFwKeep(IDisp *d, IDisp *was)
{
	*was = *d;
	was->g9 = IDGen9Out{};
	const char *why = nullptr;
	uint32_t v, cd = 0;
	if (d->gen != kIDGen9 || d->lead || d->dead || !d->on || d->cold) why = "no picture runs";
	else if (d->pipe != d->trans || d->trans > 2 || d->ddi < 1 || d->ddi > 3) why = "not an external output (port B to D)";
	else if (d->link != kIDHDMI && d->link != kIDDVI && d->link != kIDDP) why = "neither HDMI, DVI nor DisplayPort";
	for (uint32_t a : kPanels) if (!why && (!steady(d, a, &v) || v & ON)) why = "a laptop panel or port E is on";     // gen9Cold() refuses it too
	if (!why && !save(was)) return false;                         // has said why
	if (!why) why = wrong(was);
	if (!why && !warm(was)) return false;
	if (!why) {
		was->cold = true;                                     // the pins as a start from nothing takes them
		if (!idReadSink(was) || !was->sink.edidLen || was->sink.otherPin) why = "its monitor doesn't say what it is";
		was->cold = false;
	}
	if (!why && (!steady(d, at(d, CDCLK), &cd) || !clockRate(cd))) why = "an unknown display clock";
	if (why) { LOG(d, "gen9: the firmware's picture stays: %s", why); return false; }
	d->sink = was->sink;
	d->cdclkKHz = clockRate(cd);
	return true;
}

namespace {
// what makes the picture: timing, link, scalers, lanes, and if asked the planes' own and the sound. 0: as the firmware had it, else the first register that isn't
uint32_t differs(IDisp *d, bool planes)
{
	const uint32_t *v = d->g9.v;
	for (uint32_t i = HTOTAL; i < CURSOR; i++) {
		if ((i > CLKSEL && i < TRANS) || (isDP(d) && i >= DIP && i < AVI + 8)) continue;
		if (i >= SCALER1 && i < PLANE && (!there(d, i) || !(v[i - (i - SCALER1) % kScalerRegs + kScCtl] & ON))) continue;
		if (i >= PLANE && (!planes || !(v[i - (i - PLANE) % kPlaneRegs + kPlaneCtl] & ON))) continue;
		if (get(d, i) != v[i] && get(d, i) != v[i]) return at(d, i);
	}
	const uint32_t heard = audioBit(d, 0) | audioBit(d, 2);
	return planes && (get(d, AUDIO) ^ v[AUDIO]) & heard && (get(d, AUDIO) ^ v[AUDIO]) & heard ? at(d, AUDIO) : 0;
}

// Is the port still set as the firmware left it? Then at most planes and pipe went off
bool untouched(IDisp *d)
{
	static const uint32_t what[] = {CTRL2, FUNC, BUF};
	const uint32_t *v = d->g9.v;
	for (uint32_t i : what) {
		uint32_t now;
		if (!steady(d, at(d, i), &now) || (i == BUF ? (now ^ v[i]) & ~BUF_IDLE : now ^ v[i])) return false;
	}
	return !differs(d, false) && warm(d);
}

// the PLL as the firmware had it. Only with every user of it off
bool pllBack(IDisp *d)
{
	const uint32_t *v = d->g9.v, n = pllOf(d, v[CTRL2]), field = 0x3fu << (6 * n), lock = 1u << (8 * n);
	uint32_t c1, st, a = 0, b = 0;
	if (!steady(d, at(d, CTRL1), &c1) || !steady(d, DPLL_STATUS, &st)) return false;
	const bool own = n && v[CTRL1] >> (6 * n) & 1u << 5;          // HDMI: a clock of its own numbers
	const uint32_t cfg = CFG1_1 + 2 * (n ? n - 1 : 0);
	if (own && (!steady(d, at(d, cfg), &a) || !steady(d, at(d, cfg + 1), &b))) return false;
	if (st & lock && !((c1 ^ v[CTRL1]) & field) && (!own || (a == v[cfg] && b == v[cfg + 1]))) return true;
	if (!n) return false;                                         // the display clock's: not ours to change
	put(d, kPllOn[n], 0);
	if (!wait(d, DPLL_STATUS, lock, 0, 5000)) return false;
	put(d, CTRL1, (c1 & ~field) | (v[CTRL1] & field));
	flush(d, CTRL1);
	if (own) { back(d, cfg); back(d, cfg + 1); flush(d, cfg + 1); }
	put(d, kPllOn[n], ON);
	return wait(d, DPLL_STATUS, lock, lock, 5000);
}
}

// From wherever the start of our own ended: nothing touched yet, a pipe that doesn't stop, all off, or our PLL in the place of the firmware's
bool idFwBack(IDisp *d, const IDisp *was)
{
	*d = *was;
	uint32_t *v = d->g9.v, conf;
	bool again = false;
	d->on = false;
	for (int i = 0; i < 3 && !gone(d); i++) {
		if (i) usleep_(d, 10000);
		if (d->on) {
			// it shows. What didn't arrive would be taken for the firmware's own by the next idGen9Arm(): once more, but a picture is a picture
			const uint32_t other = differs(d, true);
			if (other) LOG(d, "gen9: register %05x isn't the firmware's yet", other);
			if (!other || again) break;
			again = true;
		}
		d->on = false;
		if (untouched(d)) {
			put(d, CONF, (v[CONF] & ~CONF_RUNS) | ON);
			planesOn(d);
			sound(d, v[AUDIO]);
			d->on = idRunning(d, nullptr) && lit(d);
			if (d->on) continue;
		}
		if (gen9AllOff(d)) {
			v[CTRL2] |= (0xeu & ~(1u << d->ddi)) << 15;       // a second picture of the firmware's is off now, and its clock
		} else if (!steady(d, at(d, CONF), &conf) || conf & CONF_RUNS || !down(d)) continue;      // else another pipe hangs: it keeps its clock
		if (pllBack(d)) (void)on(d);
	}
	if (gone(d)) d->on = false;
	idChip(d)->pipes = d->on;                                     // a second picture of the firmware's may have gone off, and one that hangs still runs
	for (uint32_t p = 0; p < 3; p++)
		if (p != (uint32_t)d->pipe && (rd(d, 0x70008 + 0x1000 * p) & (ON | CONF_RUNS)) != 0) idChip(d)->pipes++;
	LOG(d, "gen9: the firmware's picture %s", d->on ? "is back" : "doesn't come back");
	d->g9 = IDGen9Out{};                                          // idGen9Arm() looks for itself
	return d->on;
}
