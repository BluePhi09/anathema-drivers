// accelstatecheck.cpp: host check of src/kext/accelstate.h (build.sh runs it): sequences of starts, never more than two bad ones.
// SPDX-License-Identifier: MIT
#include "../src/kext/accelstate.h"
#include "../src/kext/cardlost.h"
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
    // the card is lost under the desktop, after an hour as after a minute: a plain start, then one more try; the second time within a day off, for
    // good, whatever was good in between; the same before the first picture
    for (int good = 0; good < 3; good++) {
        uint32_t at = 1800000000u;
        r = {};
        CHECK(accelAtStart(r, true, false)); if (good) accelGood(r); accelLost(r, at, true);
        CHECK(r.state == kAccelLost && r.bad == 1 && !r.lostOff && !accelServerThere(r, false, good) && !accelServerThere(r, true, false));   // WindowServer ends in the restart
        CHECK(!accelAtStart(r, true, false) && r.state == kAccelGone && r.bad == 1);
        CHECK(accelAtStart(r, true, false));
        if (good == 2) { accelGood(r); CHECK(accelAtStart(r, true, false) && r.bad == 0); }     // a whole good start between the two
        if (good) accelGood(r);
        accelLost(r, at + 86399, true);
        CHECK(r.state == kAccelOff && r.lostOff && !accelAtStart(r, true, false) && !accelAtStart(r, true, false));
        accelCardAtStart(r, false, false, false); CHECK(!r.lostOff && !r.lostAt && accelAtStart(r, true, false));      // another card, or the user
    }
    r = { kAccelTrying, 0 }; accelLost(r, 5, false);
    CHECK(r.state == kAccelOff && r.lostOff && !accelAtStart(r, true, false));
    r = { kAccelTrying, 0 }; r.lostAt = 1800000000u; accelLost(r, 1800086400u, true);       // the day after
    CHECK(r.state == kAccelLost);
    r = { kAccelTrying, 0 }; r.lostAt = 1800000000u; accelLost(r, 1000, true);              // the clock is wrong: careful
    CHECK(r.state == kAccelOff);
    r = {}; accelAtStart(r, true, false); accelFailed(r); accelLost(r, 7, true);     // switched off first, then the display did not answer: once
    CHECK(r.state == kAccelLost && r.bad == 1);
    // RM's word counts at once; its own look: one or two silent reads are nothing, three a second apart are the end, however often it asks
    CardWatch w; uint64_t now = 5000000000ULL; int looks = 0; uint32_t says = 0xffffffffu;
    const auto look = [&] { looks++; return says; };
    CHECK(cardWatch(w, now, true, look) == kCardGivenUp && looks == 0);
    for (int i = 0; i < 9; i++) CHECK(cardWatch(w, now + i * 200000000ULL, false, look) == kCardAnswers);
    CHECK(looks == 2);
    says = 0x172000a1; CHECK(cardWatch(w, now += 2000000000ULL, false, look) == kCardAnswers);
    says = 0xffffffffu;
    CHECK(cardWatch(w, now += 1000000000ULL, false, look) == kCardAnswers && cardWatch(w, now += 1000000000ULL, false, look) == kCardAnswers &&
          cardWatch(w, now += 1000000000ULL, false, look) == kCardSilent && cardWatch(w, now + 1, false, look) == kCardSilent);
    // a WindowServer that lost its channel is ended once; the next one's loss is the second; another process's channel is nobody's business
    uint32_t times = 0; int ended = 0;
    CHECK(serverLost(times, 0, 100, ended) == kServerWell && serverLost(times, 90, 100, ended) == kServerWell);
    CHECK(serverLost(times, 100, 100, ended) == kServerAgain && serverLost(times, 100, 100, ended) == kServerWell);
    CHECK(serverLost(times, 100, 200, ended) == kServerWell && serverLost(times, 200, 200, ended) == kServerPlain);
    // whatever happens, no more than two bad starts between two good ones with the same build
    srand(1);
    for (int run = 0; run < 100000; run++) {
        AccelRecord x = { kAccelNew, 0 };
        int bad = 0;
        for (int i = 0; i < 12; i++) {
            if (!accelAtStart(x, true, false)) continue;
            switch (rand() % 4) {
            case 0: bad++; break;                                   // hang
            case 2: bad++; accelLost(x, 1 + (uint32_t)i * 90000, true); break;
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
    // the wait for the first picture: twice the time to WindowServer's first open, 45 s at least, never without an end
    const uint64_t second = 1000000000ULL;
    CHECK(accelPictureLimitNs(0) == 45 * second && accelPictureLimitNs(20 * second) == 45 * second && accelPictureLimitNs(22 * second) == 45 * second);
    CHECK(accelPictureLimitNs(91 * second) == 182 * second && accelPictureLimitNs(149 * second) == 298 * second && accelPictureLimitNs(150 * second) == 300 * second);
    CHECK(accelPictureLimitNs(20 * second, 180 * second) == 180 * second && accelPictureLimitNs(91 * second, 180 * second) == 182 * second);
    CHECK(accelPictureLimitNs(3600 * second) == 300 * second && accelPictureLimitNs(~0ULL) == 300 * second);
    // WindowServer's jobs in one word: "not looked yet", "none out" and "out for 0 ms" are three things; every field stops at its end
    AccelJobs j = accelJobsUnpack(0);
    CHECK(!j.known && !j.out);
    j = accelJobsUnpack(accelJobsPack(false, 5 * second, 7, 7)); CHECK(j.known && !j.out && !j.ageMs && j.submitted == 7 && j.finished == 7);
    j = accelJobsUnpack(accelJobsPack(true, 0, 1, 0)); CHECK(j.known && j.out && !j.ageMs && j.submitted == 1 && !j.finished);
    j = accelJobsUnpack(accelJobsPack(true, 1001 * 1000000ULL, 1048574, 1048573)); CHECK(j.out && j.ageMs == 1001 && j.submitted == 1048574 && j.finished == 1048573);
    j = accelJobsUnpack(accelJobsPack(true, 16777213ULL * 1000000, 1048575, 1048576)); CHECK(j.ageMs == 16777213 && j.submitted == 1048575 && j.finished == 1048575);
    j = accelJobsUnpack(accelJobsPack(true, 16777214ULL * 1000000, 0, ~0ULL)); CHECK(j.known && j.out && j.ageMs == 16777213 && !j.submitted && j.finished == 1048575);
    j = accelJobsUnpack(accelJobsPack(true, 0, 1048576, 0)); CHECK(j.out && !j.ageMs && j.submitted == 1048575 && !j.finished);
    j = accelJobsUnpack(accelJobsPack(true, ~0ULL, ~0ULL, 0)); CHECK(j.known && j.out && j.ageMs == 16777213 && j.submitted == 1048575 && !j.finished);
    // no picture: a job that is out for longer than a job may take is a stuck card, from 45 s on; everything else is a slow PC, at the limit
    const auto wait = [&](uint64_t waited, uint64_t word) { return accelNoPicture(waited * second, 45 * second, 182 * second, accelJobsUnpack(word), 1000); };
    const uint64_t none = accelJobsPack(false, 0, 40, 40), brief = accelJobsPack(true, second, 40, 39), hung = accelJobsPack(true, 1001 * 1000000ULL, 40, 39);
    CHECK(wait(44, hung) == kAccelWaits && wait(45, hung) == kAccelStuck && wait(500, hung) == kAccelStuck);
    const uint64_t well[] = { 0, none, brief };
    for (uint64_t w : well) CHECK(wait(45, w) == kAccelWaits && wait(181, w) == kAccelWaits && wait(182, w) == kAccelTooSlow);
    CHECK(wait(182, accelJobsPack(false, 0, 900, 1)) == kAccelTooSlow);     // the counts decide nothing
    // too slow ten times in a row is never off; one failure before it stays what it was, and a second one is still the second
    r = {};
    for (int i = 0; i < 10; i++) { CHECK(accelAtStart(r, true, false)); accelSlow(r); CHECK(r.state == kAccelEnded && !r.bad); }
    r = {}; accelAtStart(r, true, false); accelFailed(r);
    for (int i = 0; i < 3; i++) { CHECK(accelAtStart(r, true, false)); accelSlow(r); CHECK(r.state == kAccelEnded && r.bad == 1); }
    CHECK(accelAtStart(r, true, false)); accelFailed(r); CHECK(r.state == kAccelOff);
    r = {}; accelAtStart(r, true, false); accelGood(r); accelSlow(r); CHECK(r.state == kAccelGood);
    if (!fails) printf("accelstatecheck: ok\n");
    return fails != 0;
}
