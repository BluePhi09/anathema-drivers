// Somebody who wants to hear of an interrupt (vblank, hot plug), called from an interrupt or a timer while another CPU may take
// them off the list. Host test: glue_test.cpp.
#pragma once
#include <stdint.h>

template <typename Proc, typename Target> struct FBIrqClient {
	Proc volatile proc;
	Target *target;
	void *ref;
	volatile bool on;
	volatile int32_t running;      // calls on their way

	void call()
	{
		__sync_fetch_and_add(&running, 1);      // before proc is read: who clears proc then sees either us or that we see it
		const Proc p = proc;                    // read once
		if (p && on) p(target, ref);
		__sync_fetch_and_sub(&running, 1);
	}
	bool take(Proc p, Target *t, void *r)
	{
		if (proc) return false;
		target = t;
		ref = r;
		on = true;
		__sync_synchronize();
		proc = p;
		return true;
	}
	// The target may be freed after this: a call on its way is waited for, but not for ever, as the call itself may be what lets
	// go. false: one still ran after 10 ms
	template <typename Delay> bool drop(Delay delay)
	{
		on = false;
		proc = nullptr;
		__sync_synchronize();
		for (int i = 0; running && i < 1000; i++) delay(10);
		return !running;
	}
};
