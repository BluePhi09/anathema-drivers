// When an unmanaged framebuffer (nothing has opened it: a headless machine) goes off and on with the machine.
// macOS sleeps in two steps: first the dark wake, in which programs run on without a picture, then the processors off.
// A driver's assertion against sleep holds the machine in that first step, for as long as it likes. The clients of
// registerSleepWakeInterest hear "will sleep" before the first step already, and "has powered on" only with the next
// full wake: a card switched off then answered no new program any more, though nothing slept. So this listens as a
// priority client, and to the processors only, as IOGraphicsFamily does for the framebuffers it manages.
// No IOKit here, so that sleep_order_test.cpp can play the kernel.
#pragma once
#include <stdint.h>

enum class PowerStep { none, off, on };
enum { CAP_CPU = 1, CAP_WILL = 1, CAP_DID = 2 };      // kIOPMSystemCapabilityCPU, ...WillChange, ...DidChange

// kIOMessageSystemCapabilityChange
inline PowerStep powerStep(uint32_t flags, uint32_t from, uint32_t to)
{
	const bool was = from & CAP_CPU, is = to & CAP_CPU;
	if ((flags & CAP_WILL) && was && !is) return PowerStep::off;
	if ((flags & CAP_DID) && !was && is) return PowerStep::on;
	return PowerStep::none;
}
