// When to stop trying to sleep. No IOKit in here: tests/sleep_guard_test.cpp runs it on the host.
#pragma once

// A closed lid asks for sleep again and again. Firmware that never gets there would be put through it every time, warm and
// in a bag; one failure can be a device that was busy.
struct SleepGuard {
    enum { kMostFailures = 2 };
    int failed = 0;             // in a row
    bool gaveUp = false;
    // after every try; true: the moment to give up, until the next start
    bool tried(bool slept) {
        if (slept) { failed = 0; return false; }
        if (gaveUp || ++failed < kMostFailures) return false;
        return gaveUp = true;
    }
};
