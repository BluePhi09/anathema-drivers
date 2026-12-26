// What AnathemaPlatform does by itself with a closed lid and an empty battery. No IOKit in here: test_policy.cpp runs it on the host.
#pragma once
#include <stdint.h>

// ---- lid. A closed lid darkens the screen and does not put the PC to sleep: whether a PC wakes again is up to its
// firmware, and one that does not takes the unsaved work with it. (boot-arg anlid_sleep=1: the root domain decides.)
enum LidAction { kLidNothing, kLidDark, kLidLight };
struct LidPolicy {
    enum { kAskAgainAfter = 60, kMostAsks = 3 };
    int closed = -1;            // not read yet
    int asks = 0;               // times since the lid closed that the screen was, or could have been, sent dark; 0 = it was closed at the start
    uint64_t last = 0;          // when, in seconds

    // lit: the screen is on. external: there is another display than the laptop's own.
    LidAction step(bool nowClosed, bool lit, bool external, uint64_t seconds) {
        int before = closed;
        closed = nowClosed;
        if (!nowClosed) return before == 1 ? kLidLight : kLidNothing;
        // Closed when the driver started: in a dock, or a switch that always says closed. Leave the screen alone.
        if (before == -1) return kLidNothing;
        if (before == 0) {
            asks = 1; last = seconds;
            return external ? kLidNothing : kLidDark;
        }
        // A key or the pad touched by the lid lights the screen, and nothing would darken it: the installation turns the
        // idle timer off; or the other display was unplugged. Not for ever, since somebody may be using a display that
        // macOS does not know of.
        if (!asks || asks >= kMostAsks || !lit || external || seconds - last < kAskAgainAfter) return kLidNothing;
        asks++; last = seconds;
        return kLidDark;
    }
};

// ---- battery. macOS warns of a low one and leaves the rest to an Apple controller no PC has: it would run until the
// power fails. `empty` is the moment to shut down in order.
struct EmptyPolicy {
    enum { kEmptyPercent = 3, kCriticalPercent = 7, kJump = 15, kReadings = 3, kSeconds = 20, kSecondsAfterJump = 120 };
    int last = -1;              // percent at the last reading
    int low = 0;                // empty readings in a row
    uint64_t since = 0, need = 0;       // when they began, and how long they have to last
    bool empty = false;

    // critical: the firmware's own word for it, believed only of a battery that is low anyway.
    // otherCharge: the highest charge of any other battery, -1 without one: many laptops empty one after the other.
    bool step(bool discharging, bool online, bool critical, int percent, uint32_t millivolt, int otherCharge, uint64_t seconds) {
        int before = last;
        last = percent;
        bool now = discharging && !online && millivolt && otherCharge <= kEmptyPercent
                && (percent <= kEmptyPercent || (critical && percent <= kCriticalPercent));
        if (!now) { low = 0; return empty = false; }
        // From much more to nothing within one reading, or empty at the first one: a controller that answers zeros looks
        // the same, and somebody who has just switched on needs time to connect the charger.
        if (!low) { since = seconds; need = before < 0 || before - percent > kJump ? kSecondsAfterJump : kSeconds; }
        if (low < kReadings) low++;         // firmware events can bring many readings at once: they do not count as time
        return empty = low >= kReadings && seconds - since >= need;
    }
    void unknown() { last = -1; low = 0; empty = false; }     // no battery, or no reading
};
