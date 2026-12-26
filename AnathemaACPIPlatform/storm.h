// When a level interrupt does not go away: a device that is dead, or that nobody serves, holds its line up, and the
// processor would do nothing else any more. No kernel dependencies: tests/ioapic_test.cpp storm.
// A VM never gets here: KVM's and QEMU's own I/O APIC pause such a line after 10000 in a row. To see it there, build
// with a kAnStormMany of 5000.
#pragma once
#include <stdint.h>

enum {
    kAnStormFar = 20000,        // ns between two interrupts in which the processor came to something else
    kAnStormMany = 20000,       // so many without that are a storm: more than a tenth of a second for nothing
    kAnStormAgain = 1000,       // for a line that was given a pause already
    kAnStormPause = 10,         // ms, and twice that each time,
    kAnStormLongest = 100,      // up to here: the line may be shared with a device that is well
};
struct AnStorm { uint64_t last; uint32_t run, pause; };

// as an interrupt comes: how many ms its line has to be off now, usually 0
static inline uint32_t anStorm(AnStorm *s, uint64_t now) {
    uint64_t gap = now - s->last;
    if (gap > kAnStormFar) {    // one alone may be another interrupt in between
        s->run = s->run > 1000 && gap < 1000000 ? s->run - 1000 : 0;
        if (gap > 1000000000) s->pause = 0;
        return 0;
    }
    if (++s->run < (s->pause ? kAnStormAgain : kAnStormMany)) return 0;
    s->run = 0;
    s->pause = !s->pause ? kAnStormPause : s->pause * 2 < kAnStormLongest ? s->pause * 2 : kAnStormLongest;
    return s->pause;
}
