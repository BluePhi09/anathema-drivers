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
    // the card hangs in its start: 100 s, then the short limit, then it is left alone at every start
    r = {};
    CHECK(accelCardAtStart(r, true, false, false) == kCardStart && accelAtStart(r, true, false));
    CHECK(accelCardOver(r, true)); accelFailed(r);
    CHECK(accelCardAtStart(r, true, false, false) == kCardShort && accelAtStart(r, true, false));
    CHECK(accelCardOver(r, true)); accelFailed(r);
    for (int i = 0; i < 5; i++) CHECK(accelCardAtStart(r, true, false, false) == kCardLeave && r.state == kAccelOff && !accelAtStart(r, true, false));
    AccelRecord again = r;
    CHECK(accelCardAtStart(again, false, false, false) == kCardStart && accelAtStart(again, true, false));      // another build or card
    CHECK(accelCardAtStart(r, true, true, false) == kCardStart && r.hung == 0);                                 // by hand
    // it hangs for good, and the user resets the machine after the limit: one hang, not two; before it: one as well
    r = {};
    accelCardAtStart(r, true, false, false); accelAtStart(r, true, false); accelCardOver(r, true); accelFailed(r);
    CHECK(accelCardAtStart(r, true, false, true) == kCardShort && r.hung == 1);
    CHECK(accelCardAtStart(r, true, false, true) == kCardLeave);
    // the machine stops in the card's start each time: rest, try, never again
    r = {};
    accelCardAtStart(r, true, false, false); accelAtStart(r, true, false);
    CHECK(accelCardAtStart(r, true, false, true) == kCardStart && !accelAtStart(r, true, false) && r.state == kAccelRest);
    CHECK(accelCardAtStart(r, true, false, false) == kCardStart && accelAtStart(r, true, false));
    CHECK(accelCardAtStart(r, true, false, true) == kCardLeave);
    // one slow start and then good ones: forgotten, the full limit again; a card that says no at once does not hang
    r = {};
    accelCardOver(r, true);
    CHECK(accelCardAtStart(r, true, false, false) == kCardShort && accelCardOver(r, false) && !accelCardOver(r, false));
    CHECK(accelCardAtStart(r, true, false, false) == kCardStart && r.hung == 0);
    // the desktop fails twice on a card that starts: off, but the card still lights the screen
    r = {};
    for (int i = 0; i < 2; i++) { CHECK(accelCardAtStart(r, true, false, false) == kCardStart && accelAtStart(r, true, false)); accelCardOver(r, false); accelFailed(r); }
    CHECK(accelCardAtStart(r, true, false, false) == kCardStart && !accelAtStart(r, true, false) && r.state == kAccelOff);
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
    // who draws: a mouse pointer or a few lines are not a desktop, a login screen is; a black screen that stays black is nobody
    uint32_t a[576] = {}, b[576] = {};
    CHECK(!accelDrawnPlain(a, b, 576));
    for (int i = 0; i < 143; i++) b[i] = 1 + i % 7;
    CHECK(!accelDrawnPlain(a, b, 576));
    b[143] = 1;
    CHECK(accelDrawnPlain(a, b, 576));
    for (int i = 0; i < 576; i++) { a[i] = 0xd1d1d1; b[i] = 0; }     // a grey boot screen that was cleared
    CHECK(!accelDrawnPlain(a, b, 576));
    uint32_t lives = 0;
    CHECK(!accelServerGone(lives, 5000000000ULL) && accelServerGone(lives, 5000000000ULL));
    lives = 0;
    CHECK(!accelServerGone(lives, 5000000000ULL) && !accelServerGone(lives, 600000000000ULL) && !accelServerGone(lives, 5000000000ULL));
    // the wait for the first picture: 45 s on a PC that got to WindowServer within 90 s, longer on a slow one, never without an end
    const uint64_t second = 1000000000ULL;
    CHECK(accelPictureLimitNs(0) == 45 * second && accelPictureLimitNs(20 * second) == 45 * second && accelPictureLimitNs(90 * second) == 45 * second);
    CHECK(accelPictureLimitNs(307 * second) > 150 * second && accelPictureLimitNs(307 * second) < 155 * second);
    CHECK(accelPictureLimitNs(3600 * second) == 300 * second && accelPictureLimitNs(~0ULL) == 300 * second);
    if (!fails) printf("accelstatecheck: ok\n");
    return fails != 0;
}
