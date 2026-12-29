/* SPDX-License-Identifier: MIT
 * Bound a single wait on the one-thread host rig (include after kit.h).
 * The fake clock advances on sleep, but a pending event can make each
 * wait return without sleeping.
 * Watch releases of that event lock at the same instant as well.
 */
#pragma once

class WaitLimit {
	static inline WaitLimit *active;
	const char *name;
	unsigned ms;
	IOLock *events;
	uint64_t start = kitNs, last = kitNs;
	unsigned repeats = 0;
	decltype(kitOnSleep) sleep = kitOnSleep;
	decltype(kitOnUnlock) unlock = kitOnUnlock;

public:
	WaitLimit(const char *name, unsigned ms, IOLock *events = nullptr)
	    : name(name), ms(ms), events(events)
	{
		KIT_CHECK(!active, "nested wait limits");
		active = this;
		kitOnSleep = [] {
			auto &w = *active;
			KIT_CHECK(kitNs - w.start < w.ms * 1000000ull,
			    "%s still waiting after %u simulated ms", w.name, w.ms);
			if (w.sleep) w.sleep();
		};
		if (events) kitOnUnlock = [](IOLock *lock) {
			auto &w = *active;
			if (lock == w.events) {
				if (kitNs != w.last) { w.last = kitNs; w.repeats = 0; }
				++w.repeats;
				KIT_CHECK(w.repeats < 1024,
				    "%s released the event lock %u times without advancing the clock", w.name, w.repeats);
			}
			if (w.unlock) w.unlock(lock);
		};
	}
	WaitLimit(const WaitLimit &) = delete;
	WaitLimit &operator=(const WaitLimit &) = delete;
	void finish()
	{
		if (active != this) return;
		kitOnSleep = sleep;
		if (events) kitOnUnlock = unlock;
		active = nullptr;
	}
	~WaitLimit() { finish(); }
};
