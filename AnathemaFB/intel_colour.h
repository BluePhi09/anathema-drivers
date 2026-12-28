// SPDX-License-Identifier: MIT
// macOS's colour table in the pipe's own table: Haswell and Gen9, ten bits a colour, 1024 entries the pixel picks directly. From Intel's
// manuals (PRM Haswell vol. 2c and 12, "Pipe Palette and Gamma"; Skylake vol. 2c PAL_PREC_*, GAMMA_MODE, PLANE_CTL, CUR_CTL, and vol. 12).
// The twelve bit mode takes no curve that falls, so no inverted colours. Haswell has no index that counts by itself.
// Nothing here is written while the output does not run: a pipe's register without its clock may never answer.
#pragma once
#include "../shared/colour_table.h"

struct ICOp {
	enum Do : uint8_t { kRead, kWrite, kSet, kClear, kSetCursor };      // kSet, kClear: bits; kSetCursor: only where a cursor is on
	uint32_t reg, val;
	Do what;
};

struct ICIO {
	void *ctx;
	// all of them in one go, nobody else at the registers meanwhile. false: the output does not run (or is being set up), nothing was done
	bool (*run)(void *ctx, ICOp *op, uint32_t n);
	void (*wait)(void *ctx, uint32_t ms);
};

struct IntelColour {
	enum { kTaken, kLater, kNever };
	static const uint32_t kPlaneCtl = 0x70180, kPlaneSurf = 0x7019C, kCurCtl = 0x70080, kCurBase = 0x70084;
	static const uint32_t kIndex = 0x4A400, kData = 0x4A404, kExtMax = 0x4A420, kMode = 0x4A480;     // + 0x800 a pipe
	static const uint32_t kPlaneGamma = 1u << 30, kCursorGamma = 1u << 26, kTenBit = 1;
	int pipe;                       // whose state this is, -1: none yet
	uint32_t was;                   // GAMMA_MODE as it was found
	bool wasOn;                     // the plane went through somebody's table
	volatile bool on;               // the planes go through ours

	void init() { pipe = -1; was = 0; wasOn = on = false; }
	uint32_t cursorBits() const { return on ? kCursorGamma : 0; }

	static uint32_t entry(const AnaRamp &t, uint32_t i)
	{
		return AnaRamp::to(t.v[0][i], 10) << 20 | AnaRamp::to(t.v[1][i], 10) << 10 | AnaRamp::to(t.v[2][i], 10);
	}
	// null: the plain picture. all: write it in any case, else look first whether the chip still has it
	int load(const ICIO &io, int p, const AnaRamp *t, bool all)
	{
		if (p < 0 || p > 2) return kLater;
		if (!t && (pipe != p || !on)) return kTaken;            // never touched, or gone from there
		const uint32_t o = (uint32_t)p * 0x1000, q = (uint32_t)p * 0x800;
		if (pipe != p) {
			ICOp r[] = {{kMode + q, 0, ICOp::kRead}, {kPlaneCtl + o, 0, ICOp::kRead}};
			if (!io.run(io.ctx, r, 2) || r[1].val == ~0u) return kLater;
			was = r[0].val; wasOn = r[1].val & kPlaneGamma; on = false; pipe = p;
		}
		if (!t && !wasOn) return plain(io, o, q);
		if (!all && on) {
			const int r = holds(io, o, q, *t);
			if (r != kNever) return r;
		}
		ICOp m = {kMode + q, 0, ICOp::kRead};
		if (!io.run(io.ctx, &m, 1) || m.val == ~0u) return kLater;
		if ((m.val & 3) != kTenBit) {
			ICOp w = {kMode + q, kTenBit, ICOp::kWrite};
			if (!io.run(io.ctx, &w, 1)) return kLater;
			io.wait(io.ctx, 20);                                // the chip takes it at its next blank
		}
		for (uint32_t i = 0; i < AnaRamp::kSize; i += 32) {
			ICOp w[64];
			for (uint32_t k = 0; k < 32; k++) {
				w[2 * k] = {kIndex + q, i + k, ICOp::kWrite};
				w[2 * k + 1] = {kData + q, t ? entry(*t, i + k) : (i + k) * 0x100401u, ICOp::kWrite};
			}
			if (!io.run(io.ctx, w, 64)) return kLater;
		}
		ICOp e[3];                                              // above full white: as full white, 3.16
		for (uint32_t c = 0; c < 3; c++) {
			const uint32_t v = t ? t->v[c][AnaRamp::kSize - 1] : 65535;
			e[c] = {kExtMax + q + 4 * c, v + (v >> 15), ICOp::kWrite};
		}
		if (!io.run(io.ctx, e, 3)) return kLater;
		if (!t) { on = false; return kTaken; }                  // the plane stays on a table that changes nothing
		const int r = holds(io, o, q, *t, false);
		if (r == kNever) { on = true; plain(io, o, q); }
		if (r != kTaken) return r;
		on = true;                                              // before the planes: the cursor may move at any time
		ICOp s[] = {{kPlaneCtl + o, kPlaneGamma, ICOp::kSet}, {kPlaneSurf + o, 0, ICOp::kSet},
		            {kCurCtl + o, kCursorGamma, ICOp::kSetCursor}, {kCurBase + o, 0, ICOp::kSet}};
		return io.run(io.ctx, s, 4) ? kTaken : kLater;
	}
	// entries of the table as the chip has them, and its mode and plane bit; false: the output does not run
	bool back(const ICIO &io, int p, const uint32_t at[3], uint32_t out[3], bool *through) const
	{
		if (p < 0 || p > 2) return false;
		const uint32_t q = (uint32_t)p * 0x800;
		ICOp r[8];
		for (uint32_t i = 0; i < 3; i++) { r[2 * i] = {kIndex + q, at[i], ICOp::kWrite}; r[2 * i + 1] = {kData + q, 0, ICOp::kRead}; }
		r[6] = {kMode + q, 0, ICOp::kRead};
		r[7] = {kPlaneCtl + (uint32_t)p * 0x1000, 0, ICOp::kRead};
		if (!io.run(io.ctx, r, 8)) return false;
		for (uint32_t i = 0; i < 3; i++) out[i] = r[2 * i + 1].val;
		*through = (r[6].val & 3) == kTenBit && (r[7].val & kPlaneGamma);
		return true;
	}

private:
	int plain(const ICIO &io, uint32_t o, uint32_t q)
	{
		on = false;
		ICOp s[] = {{kPlaneCtl + o, kPlaneGamma, ICOp::kClear}, {kPlaneSurf + o, 0, ICOp::kSet},
		            {kCurCtl + o, kCursorGamma, ICOp::kClear}, {kCurBase + o, 0, ICOp::kSet}};
		if (!io.run(io.ctx, s, 4)) return kTaken;               // off: it comes on again without the table
		io.wait(io.ctx, 20);
		ICOp m = {kMode + q, was, ICOp::kWrite};
		io.run(io.ctx, &m, 1);
		return kTaken;
	}
	// kNever: it has something else than what was written
	int holds(const ICIO &io, uint32_t o, uint32_t q, const AnaRamp &t, bool plane = true)
	{
		static const uint32_t at[] = {1, 341, 682, 1022};
		ICOp r[10];
		for (uint32_t i = 0; i < 4; i++) {
			r[2 * i] = {kIndex + q, at[i], ICOp::kWrite};
			r[2 * i + 1] = {kData + q, 0, ICOp::kRead};
		}
		r[8] = {kMode + q, 0, ICOp::kRead};
		r[9] = {kPlaneCtl + o, 0, ICOp::kRead};
		if (!io.run(io.ctx, r, 10) || r[9].val == ~0u) return kLater;   // off, or the card is gone
		if ((r[8].val & 3) != kTenBit || (plane && !(r[9].val & kPlaneGamma))) return kNever;
		for (uint32_t i = 0; i < 4; i++) if ((r[2 * i + 1].val ^ entry(t, at[i])) & 0x3fffffff) return kNever;
		return kTaken;
	}
};
