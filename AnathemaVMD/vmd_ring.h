/* SPDX-License-Identifier: BSD-2-Clause */
/* Who may touch a child's interrupt vector when. One of our own vectors stands for several devices, so it can fire for one of them while
 * macOS switches off, unregisters or frees another's. IOPCIFamily's bookkeeping relies on a device that has stopped sending; here that
 * says nothing. No macOS type in here: test_ring.cpp runs it with threads. V is an IOInterruptVector. */
#pragma once
#include <stdint.h>
/* A store must be seen by the others before the next load: x86 does that only when told. */
static inline void vmdFence() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

/* The marks "switched off" and "one came meanwhile" change together, under a lock with take() and drop(), never with it held into a handler.
 * Without it a ring that is still writing them down crosses the enable that takes them away: the device's interrupts stay out for good. */

/* In the handler of an own vector. A switched-off user is remembered: the call may not be for it, and if it was, vmdOn() makes up for it.
 * The compare and swap keeps a vector that is just being unregistered from coming back to life. */
template<class V, class L> static inline void vmdRing(V *v, L &lock) {
	v->interruptActive = 1;
	vmdFence();
	if (v->interruptRegistered) {
		bool off = v->interruptDisabledSoft || v->interruptDisabledHard;
		if (off) {
			lock.take();
			off = v->interruptDisabledSoft || v->interruptDisabledHard;     /* still? */
			if (off) {
				v->interruptDisabledHard = 1;
				char one = 1;
				__atomic_compare_exchange_n(&v->interruptRegistered, &one, (char)3, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
			}
			lock.drop();
		}
		if (!off) {
			auto h = __atomic_load_n(&v->handler, __ATOMIC_ACQUIRE);        /* once: vmdSilence() or the family may change it */
			if (h) h(v->target, v->refCon, v->nub, v->source);
		}
	}
	__atomic_store_n(&v->interruptActive, (char)0, __ATOMIC_RELEASE);
}
/* After the family's disableInterrupt(): returns when no handler runs any more. Not from a handler. */
template<class V> static inline void vmdOff(V *v) {
	vmdFence();
	while (v->interruptActive) __builtin_ia32_pause();
}
/* After the family's enableInterrupt(): true if a call was missed on the way, the family's enableVector() is then due. Waits for no handler:
 * a ring that comes after this one's turn with the lock sees the device switched on. */
template<class V, class L> static inline bool vmdOn(V *v, L &lock) {
	lock.take();
	const bool due = !v->interruptDisabledSoft && (v->interruptDisabledHard || v->interruptRegistered == 3);
	if (due) v->interruptDisabledHard = 0;
	lock.drop();
	return due;
}
/* Switched off and quiet already: whatever fires while the family wipes the vector gets a handler that does nothing.
 * True for the one caller who took the device's handler away, however many come. */
template<class V, class H> static inline bool vmdSilence(V *v, H nothing) { const H was = __atomic_exchange_n(&v->handler, nothing, __ATOMIC_SEQ_CST); return was && was != nothing; }

/* Which own vector is inside its handler: odd = inside. The memory of a list may go once its route is gone and gone() came back. */
struct VMDInside {
	uint32_t turn[8];
	void enter(unsigned own) { __atomic_fetch_add(&turn[own], 1, __ATOMIC_SEQ_CST); }
	void leave(unsigned own) { __atomic_fetch_add(&turn[own], 1, __ATOMIC_SEQ_CST); }
	void gone(unsigned own) {
		vmdFence();
		const uint32_t t = __atomic_load_n(&turn[own], __ATOMIC_SEQ_CST);
		if (t & 1) while (__atomic_load_n(&turn[own], __ATOMIC_SEQ_CST) == t) __builtin_ia32_pause();
	}
};
