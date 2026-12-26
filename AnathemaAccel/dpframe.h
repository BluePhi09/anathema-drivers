// The rules by which a display pipe shows its frames (AnathemaGA.cpp), apart from the kernel's calls. Header-only so the host
// test (faulttest.cpp) checks the code the kext runs.
#pragma once
#include <stdint.h>

// A bool the family returns in a register: only the low byte counts, the rest is whatever was there.
static inline bool anaFamilyBool(uintptr_t r) { return (r & 0xff) != 0; }

// A frame held back while the GPU still draws its surface. Two threads may want to show it: the family's and our poll's. The
// family drops the transaction it came with whenever it likes (a mode change, sleep, its watchdog), so what is held is the
// surface, with a reference, never the transaction; and one thread at a time shows anything on a pipe.
//   Env: lock(), tryLock(), unlock(); show(surface); ready(surface), whether it may be shown now
template <class Surface> struct AnaHeld {
	Surface *volatile surface;
};
// a new frame: shown at once, or held (hold). One held before is not shown any more.
template <class Surface, class Env> static inline void anaFrameComes(AnaHeld<Surface> &h, Env &env, Surface *s, bool hold)
{
	env.lock();
	Surface *const old = h.surface;
	if (hold) s->retain();
	h.surface = hold ? s : nullptr;
	if (!hold) env.show(s);
	env.unlock();
	if (old) old->release();
}
// true once nothing is held any more; false: ask again (it is not ready, or the other thread is showing it)
template <class Surface, class Env> static inline bool anaFrameTry(AnaHeld<Surface> &h, Env &env)
{
	if (!h.surface) return true;
	if (!env.tryLock()) return false;
	Surface *const s = h.surface;
	const bool go = s && env.ready(s);
	if (go) {
		env.show(s);
		h.surface = nullptr;    // only now: until then the other thread must not take the frame for shown
	}
	env.unlock();
	if (go) s->release();
	return go || !s;
}
// the pipe's framebuffer or the pipe itself goes: the held frame is not shown any more, and nobody is showing one afterwards
template <class Surface, class Env> static inline void anaFrameDrop(AnaHeld<Surface> &h, Env &env)
{
	env.lock();
	Surface *const s = h.surface;
	h.surface = nullptr;
	env.unlock();
	if (s) s->release();
}

// A frame the framebuffer never says is shown: after this long it counts as shown, else our poll would ask 2000 times a second
// for ever. Our framebuffers give up by themselves before (500 ms). now may be a little older than at: another thread's clock.
static const uint64_t kAnaFlipMaxNs = 1000000000ull;
static inline bool anaFlipOver(bool done, uint64_t nowNs, uint64_t atNs)
{
	return done || (nowNs > atNs && nowNs - atNs >= kAnaFlipMaxNs);
}
