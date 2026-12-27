// SPDX-License-Identifier: MIT
// What idisp's own files share: register access, a bounded wait, DisplayPort's AUX channel and link training.
#pragma once
#include "idisp.h"

#define LOG(d, ...) (d)->io.log((d)->io.ctx, __VA_ARGS__)

namespace idi {

const uint32_t ON = 1u << 31;

inline uint32_t rd(const IDisp *d, uint32_t r) { return d->io.rd(d->io.ctx, r); }
inline void wr(const IDisp *d, uint32_t r, uint32_t v) { d->io.wr(d->io.ctx, r, v); }
inline void post(const IDisp *d, uint32_t r) { (void)rd(d, r); }
inline void rmw(const IDisp *d, uint32_t r, uint32_t clr, uint32_t set) { wr(d, r, (rd(d, r) & ~clr) | set); post(d, r); }
inline void usleep_(const IDisp *d, uint32_t us) { d->io.delay(d->io.ctx, us); }
inline uint32_t T(const IDisp *d) { return d->trans == 3 ? 0xF000 : (uint32_t)d->trans * 0x1000; }
inline uint32_t P(const IDisp *d) { return (uint32_t)d->pipe * 0x1000; }
inline uint32_t PF(const IDisp *d) { return (uint32_t)d->pipe * 0x800; }
inline uint32_t D(const IDisp *d) { return (uint32_t)d->ddi * 0x100; }
inline uint32_t up(uint64_t a, uint32_t b) { return (uint32_t)((a + b - 1) / b); }
inline uint32_t smaller(uint32_t a, uint32_t b) { return a < b ? a : b; }

inline bool wait(const IDisp *d, uint32_t reg, uint32_t mask, uint32_t val, uint32_t us)
{
	for (uint32_t t = 0;; t += 10) {
		uint32_t v = rd(d, reg);
		if (v != ~0u && (v & mask) == val) return true;            // all ones is no answer
		if (t >= us) return false;
		usleep_(d, 10);
	}
}

// idisp.cpp
bool auxDo(IDisp *d, uint8_t cmd, uint32_t addr, uint8_t *buf, int len);   // cmd 8/9: DPCD write/read
bool dpTrainLink(IDisp *d, const IDState *s);      // needs rateKHz, lanes, enhanced, bufCtl; the port's clock runs. Leaves the port on

// idisp_gen9.cpp
bool gen9ClockOn(const IDisp *d);
bool gen9Power(IDisp *d, bool on);
bool gen9Cold(IDisp *d);                           // clocks and power for a start from nothing, everything else off
bool gen9AllOff(IDisp *d);
bool gen9Compute(const IDisp *d, const IDSurface &surf, IDState *s);
bool gen9Mode(IDisp *d, const IDState *s);

} // namespace idi
