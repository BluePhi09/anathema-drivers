// What the 3D side (virtgpu3d.cpp) makes of the device's answers, and of no answer. Plain code, checked on the build machine by
// v3d_checks_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Asks for the capsets the device says it has (n: its config register, all ones when it is gone) and keeps at most max of them.
// ask(i, k) puts capset i in place k: 1 yes, 0 refused, below 0 no answer. Each question that gets none takes 2 s, and whoever
// starts or wakes the display waits: the first of them is the last. Returns how many were kept.
enum { CAPSETS_ASKED = 32 };
template <class F> static inline uint32_t askCapsets(uint32_t n, uint32_t max, F ask)
{
	uint32_t kept = 0;
	for (uint32_t i = 0; i < n && i < CAPSETS_ASKED && kept < max; i++) {
		const int r = ask(i, kept);
		if (r < 0) break;
		if (r) kept++;
	}
	return kept;
}

// What becomes of a range of the host-visible region. hostHas: an unmap or a map was not answered, so the host may have, or yet get,
// the old blob there: nobody may have the range again. taskHas: a program may still have it mapped, so it waits for that to end.
enum VRangeNext { RANGE_FREE, RANGE_WAITS, RANGE_LOST };
static inline VRangeNext rangeNext(bool hostHas, bool taskHas)
{
	return hostHas ? RANGE_LOST : taskHas ? RANGE_WAITS : RANGE_FREE;
}

// Is [off, off + need) in the blob at [at, at + len)? Then where in it, for SET_SCANOUT_BLOB, which has 32 bits for that.
static inline bool blobOffset(uint64_t off, uint64_t need, uint64_t at, uint64_t len, uint32_t *where)
{
	if (off < at || need > len || off - at > len - need || off - at > 0xffffffffull) return false;
	*where = (uint32_t)(off - at);
	return true;
}

// The place for a new entry of a table that was unlocked while the entry was made: the one that was chosen, another one when
// something is there by now, n when all are taken.
template <class T> static inline uint32_t placeFor(const T *t, uint32_t n, uint32_t chosen)
{
	if (chosen < n && !t[chosen].surface) return chosen;
	uint32_t i = 0;
	while (i < n && t[i].surface) i++;
	return i;
}

// Closes a connection once: the program can close it while the device goes away. The second caller returns when the first is through,
// as what the connection uses may be freed after that. Called with the connection's lock; wait and wake are for &gate->closed.
struct VCloseGate { volatile bool closing; bool closed; };
template <class W, class C, class K> static inline void closeOnce(VCloseGate *gate, W wait, C close, K wake)
{
	if (gate->closing) {
		while (!gate->closed) wait();
		return;
	}
	gate->closing = true;
	close();
	gate->closed = true;
	wake();
}

// Seconds until the device is asked again about a resource it did not answer for. Each question without an answer holds whoever asks,
// the display's frames among them, for 2 s: the pause doubles up to about 17 minutes; any answer starts it over (answered).
static inline uint32_t askAgainIn(uint32_t pause, bool answered)
{
	return answered || !pause ? 2 : pause < 1024 ? pause * 2 : 1024;
}

// Lines a program can cause as often as it likes (a refused command, a full queue): the log takes 200 of them, then one a second.
// at: starts at 0, what the lines so far have used up, a second each.
static inline bool progMayLog(uint64_t *at, uint64_t nowNs)
{
	const uint64_t s = 1000000000ull, now = nowNs + 200 * s;
	uint64_t was = __atomic_load_n(at, __ATOMIC_RELAXED), next;
	do {
		next = (was + 200 * s < now ? now - 200 * s : was) + s;
		if (next > now) return false;
	} while (!__atomic_compare_exchange_n(at, &was, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
	return true;
}
