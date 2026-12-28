// Is the display dark after a full wake only because of an order from before the sleep? Kept apart from sleep.cpp for the host
// test (tests/wake_light_test.cpp).
//
// Whoever turns the display off (the kernel at the start of a sleep; the lock screen 30 s after a wake nobody answered, through
// WindowServer) also has IODisplayWrangler ignore activity for 1000 ms. Those times, and the lock screen's 30 s, run in uptime,
// which stands still while the machine sleeps. So an order given less than a second before the sleep is still in force at the wake:
// the kernel's report that the user is back is ignored, and the display stays dark until a key is pressed. If the 30 s end just
// after the wake, the display lights and goes dark again at once. Lighting it straight at the wake doesn't help: WindowServer
// repeats its unfinished order about half a second after the first one (seen in QEMU, 12-28).
// So: look once, when all of that has run out, and light the display if it is dark then.
#pragma once
#include <stdint.h>

struct WakeLight {
    enum : uint32_t { kGraphics = 0x02, kDidChange = 0x02 };      // kIOPMSystemCapabilityGraphics, kIOPMSystemCapabilityDidChange
    enum { kLookAfterMs = 1500, kDimmed = 3 };                     // IODisplayWrangler's power states: 4 lit, 3 dimmed, below: dark
    enum Step { kNothing, kLookLater, kDontLook };
    bool full = false;                                             // a dark wake (Power Nap, network) has no graphics

    Step changed(uint32_t changeFlags, uint32_t from, uint32_t to) {
        if ((from & kGraphics) && !(to & kGraphics)) { full = false; return kDontLook; }      // already when it is about to change
        if (!(changeFlags & kDidChange) || !(to & kGraphics) || (from & kGraphics)) return kNothing;
        full = true; return kLookLater;
    }
    bool light(unsigned displayState, bool lidMeansSleep) const { return full && !lidMeansSleep && displayState < kDimmed; }
};
