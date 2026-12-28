// host test: g++ -std=gnu++17 -Wall -o t wake_light_test.cpp && ./t
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "../wake_light.h"
int main() {
    enum { kWill = 1, kDid = 2, kAsleep = 0, kDark = 0x9, kFull = 0xf };
    WakeLight w;
    assert(!w.light(0, false));                                              // no wake yet
    assert(w.changed(kWill, kAsleep, kFull) == WakeLight::kNothing && !w.full);
    assert(w.changed(kDid, kAsleep, kFull) == WakeLight::kLookLater);
    assert(w.light(0, false) && w.light(1, false) && !w.light(3, false) && !w.light(4, false));
    assert(!w.light(0, true));                                               // the lid is closed
    assert(w.changed(kWill, kFull, kDark) == WakeLight::kDontLook && !w.light(0, false));      // asleep again before the look
    assert(w.changed(kDid, kFull, kDark) == WakeLight::kDontLook);
    assert(w.changed(kDid, kDark, kAsleep) == WakeLight::kNothing);
    assert(w.changed(kDid, kAsleep, kDark) == WakeLight::kNothing && !w.light(0, false));      // Power Nap stays dark
    assert(w.changed(kDid, kDark, kFull) == WakeLight::kLookLater && w.light(0, false));       // the user comes during it
    puts("ok");
}
