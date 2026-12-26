// A virtio GPU that loses its state in a system sleep (no No_Soft_Reset, virtio_park.h): every open program's 3D
// context would be gone after the wake, and the next release of a buffer ends loginwindow, and the session with it.
// So the machine stays awake while a program holds a 3D context, and only then: without 3D there is nothing to lose.
// What decides that, without IOKit, so that awake_test.cpp can count along.
// IO: prevent(bool) (the kernel's assertion against sleep; true: it is as asked), say() (the log line)
#pragma once
#include <stdint.h>

struct AwakeHold {
	uint32_t users;                  // 3D contexts there are
	bool held;                       // sleep is refused now
	bool said;                       // logged already: once per boot
};

template <class IO> void awakeSettle(IO &io, AwakeHold &h, bool keepsState)
{
	const bool want = h.users && !keepsState;
	if (want == h.held || !io.prevent(want)) return;
	h.held = want;
	if (want && !h.said) { h.said = true; io.say(); }
}

// before the device is asked for the context: a sleep in between would lose it
template <class IO> void awakeTake(IO &io, AwakeHold &h, bool keepsState) { h.users++; awakeSettle(io, h, keepsState); }

template <class IO> void awakeDrop(IO &io, AwakeHold &h, bool keepsState)
{
	if (h.users) h.users--;
	awakeSettle(io, h, keepsState);
}
