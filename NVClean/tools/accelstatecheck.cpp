// accelstatecheck.cpp: host check of src/kext/accelstate.h (build.sh runs it): sequences of starts, never more than two bad ones.
// SPDX-License-Identifier: MIT
#include "../src/kext/accelstate.h"
#include <stdio.h>
#include <stdlib.h>
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "accelstatecheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
int main()
{
    AccelRecord r = { kAccelNew, 0 };
    // hang, plain, hang, plain for good
    CHECK(accelAtStart(r, true, false));
    CHECK(!accelAtStart(r, true, false) && r.state == kAccelRest);
    CHECK(accelAtStart(r, true, false));
    for (int i = 0; i < 5; i++) CHECK(!accelAtStart(r, true, false) && r.state == kAccelOff);
    AccelRecord off = r;
    CHECK(accelAtStart(off, false, false) && off.bad == 0);         // another build
    CHECK(accelAtStart(r, true, true) && r.bad == 0);               // asked for
    // hang, plain, good: forgotten, and the next hang is a first one again
    r = { kAccelTrying, 0 };
    CHECK(!accelAtStart(r, true, false) && accelAtStart(r, true, false));
    accelGood(r);
    CHECK(accelAtStart(r, true, false) && r.bad == 0);
    CHECK(!accelAtStart(r, true, false) && r.state == kAccelRest);
    // switched off by itself twice; and once after a hang
    r = { kAccelNew, 0 };
    CHECK(accelAtStart(r, true, false)); accelFailed(r);
    CHECK(r.state == kAccelFailed && accelAtStart(r, true, false)); accelFailed(r);
    CHECK(r.state == kAccelOff && !accelAtStart(r, true, false));
    r = { kAccelTrying, 0 };
    CHECK(!accelAtStart(r, true, false) && accelAtStart(r, true, false)); accelFailed(r);
    CHECK(r.state == kAccelOff);
    // late in a good start: counted, and the second such start in a row is the last
    r = { kAccelNew, 0 };
    CHECK(accelAtStart(r, true, false)); accelGood(r); accelFailed(r);
    CHECK(r.state == kAccelFailed && r.bad == 1);
    CHECK(accelAtStart(r, true, false)); accelGood(r); accelFailed(r);
    CHECK(r.state == kAccelOff && !accelAtStart(r, true, false));
    // shut down in order before it was good: no verdict, and what was counted before stays
    r = { kAccelNew, 0 };
    for (int i = 0; i < 5; i++) CHECK(accelAtStart(r, true, false) && accelServerThere(r, false, false) && r.bad == 0);
    r = { kAccelFailed, 1 };
    CHECK(accelAtStart(r, true, false) && accelServerThere(r, false, false) && r.bad == 1);
    // WindowServer came back, and then the machine stopped
    CHECK(accelAtStart(r, true, false) && accelServerThere(r, false, false) && accelServerThere(r, true, false) && !accelAtStart(r, true, false));
    CHECK(r.state == kAccelOff);
    // it hangs some minutes after each login: two such starts, then plain ones
    r = { kAccelNew, 0 };
    int hangs = 0;
    for (int i = 0; i < 20; i++) hangs += accelAtStart(r, true, false);
    CHECK(hangs == 2 && r.state == kAccelOff);
    // the same with a WindowServer that was started again in between (a log out)
    r = { kAccelNew, 0 }; hangs = 0;
    for (int i = 0; i < 20; i++) if (accelAtStart(r, true, false)) { hangs++; accelServerThere(r, false, true); accelServerThere(r, true, false); }
    CHECK(hangs == 2 && r.state == kAccelOff);
    // an ordinary short day is a good one: a bad start before it is forgotten
    r = { kAccelFailed, 1 };
    CHECK(accelAtStart(r, true, false) && accelServerThere(r, false, true) && r.state == kAccelGood && accelAtStart(r, true, false) && r.bad == 0);
    for (int st = 0; st < kAccelStates; st++) {                     // it never touches a verdict against the card
        AccelRecord x = { (AccelState)st, 1 };
        CHECK(accelServerThere(x, false, st & 1) == (st == kAccelTrying) && x.bad == 1);
        x = { (AccelState)st, 1 };
        CHECK(accelServerThere(x, true, false) == (st == kAccelEnded || st == kAccelGood) && x.bad == 1);
    }
    // whatever happens, no more than two bad starts between two good ones with the same build
    srand(1);
    for (int run = 0; run < 100000; run++) {
        AccelRecord x = { kAccelNew, 0 };
        int bad = 0;
        for (int i = 0; i < 12; i++) {
            if (!accelAtStart(x, true, false)) continue;
            switch (rand() % 3) {
            case 0: bad++; break;                                   // hang
            case 1: bad++; accelFailed(x); break;
            default: bad = 0; accelGood(x);
            }
            if (bad > 2) { CHECK(bad <= 2); run = 100000; break; }
        }
    }
    for (int i = 0; i < kAccelStates; i++) CHECK(accelStateOf(kAccelName[i]) == i);
    CHECK(accelStateOf("") == kAccelNew && accelStateOf("rubbish") == kAccelNew);
    uint32_t lives = 0;
    CHECK(!accelServerGone(lives, 5000000000ULL) && accelServerGone(lives, 5000000000ULL));
    lives = 0;
    CHECK(!accelServerGone(lives, 5000000000ULL) && !accelServerGone(lives, 600000000000ULL) && !accelServerGone(lives, 5000000000ULL));
    if (!fails) printf("accelstatecheck: ok\n");
    return fails != 0;
}
