// When does a wake have to end macOS's "display stays dark" time? Kept apart from sleep.cpp for the host test (tests/wake_light_test.cpp).
//
// Whoever turns the display off (the kernel at the start of a sleep, the lock screen 30 s after a wake nobody answered) also asks
// IODisplayWrangler to ignore activity for 1000 ms, so the click that chose it doesn't light the display again. That time is counted
// in uptime, which stands still while the machine sleeps. If the machine is asleep within that second, the rest of it is left over at
// the wake: the kernel's own report that the user is back is ignored, and the display stays dark until a key is pressed.
#pragma once
#include <stdint.h>

struct WakeLight {
    enum : uint32_t { kGraphics = 0x02, kDidChange = 0x02 };      // kIOPMSystemCapabilityGraphics, kIOPMSystemCapabilityDidChange
    // Only a full wake has graphics; a dark wake (Power Nap, network) hasn't. A closed lid that means sleep stays dark.
    static bool endsDarkTime(uint32_t changeFlags, uint32_t from, uint32_t to, bool lidMeansSleep) {
        return (changeFlags & kDidChange) && (to & kGraphics) && !(from & kGraphics) && !lidMeansSleep;
    }
};
