// sleepcheck.cpp: host check of src/kext/cardsleep.h (build.sh runs it): the order, and every step failing once, twice or for good
// on a made-up card that refuses what a real one would not survive. SPDX-License-Identifier: MIT
#include "../src/kext/cardsleep.h"
#include <stdio.h>
#include <string.h>
static int fails;
static char now[64];
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "sleepcheck: FAILED %s (line %d, %s)\n", #c, __LINE__, now); fails++; } } while (0)

struct Card {
    bool started = true, shown = true, there = true, held = false, late = false, asleep = false;
    int startFails = 0, showFails = 0, awayFor = 0;     // how often each step fails from here on; ms until the card answers
    bool lateAtStart = false, lateAtShow = false;
    int starts = 0, stops = 0, looks = 0, lostSaid = 0, awaySaid = 0, redraws = 0, waited = 0, surface = 1, server = 1;
    const CardState *state = nullptr;
    bool lit() { CHECK(!state || *state == kCardAwake); return started && (shown || kept); }
    void hold() { CHECK(!held); held = true; }
    void release() { CHECK(held && (shown || kept)); held = false; }
    void displayOff() { CHECK(held && started && shown && !asleep); shown = false; }
    void cardStop() { CHECK(held && started && !shown && !late); started = false; stops++; }
    bool answers() { if (awayFor > 0) return false; return there; }
    bool cardStart()
    {
        CHECK(held && !started && !shown && there && awayFor <= 0 && !late);        // twice, or on a card that is away: a dead machine
        starts++;
        if (lateAtStart) { late = true; return false; }
        if (startFails) { startFails--; return false; }
        return started = true;
    }
    bool displayOn()
    {
        CHECK(held && started && !shown);
        if (lateAtShow) { late = true; return false; }
        if (showFails) { showFails--; return false; }
        surface++;
        return shown = true;
    }
    bool mayRetry() { return !late; }
    CardState *of = nullptr;        // the mode of before is set again from redraw, and only an awake card is asked for one (fb.cpp)
    void redraw() { CHECK(shown && held && (!of || *of == kCardAwake)); redraws++; server = surface; }
    bool look() { CHECK(started && there && awayFor <= 0); looks++; return true; }      // plugWatch asks for monitors
    void away() { CHECK(held && !started && !shown); awaySaid++; }
    void lost() { lostSaid++; }
    void ms(unsigned n) { waited += n; awayFor -= (int)n; }
    bool kept = false, restFails = false, againFails = false, saved = false;       // nvc_sleep=2
    int rests = 0, agains = 0;
    bool keeps() { return kept; }
    void rest() { CHECK(kept && held && started); rests++; started = false; saved = !restFails; }
    bool again(bool here)
    {
        CHECK(kept && held && !started && here == (there && awayFor <= 0));
        agains++;
        return started = here && saved && !againFails;
    }
};
typedef CardSleep<Card> S;
// a look for monitors at any time: only an awake card is asked
static void look(S &s, Card &c) { const int n = c.looks; CHECK(s.asks([&c] { return c.look(); }) == (s.state == kCardAwake) && c.looks - n == (s.state == kCardAwake)); }

// plugWatch's round, with anything going on while it waits for the gate
template <class Meanwhile> struct Watch {
    S &s; Card &c; Meanwhile meanwhile;
    bool gone = false, held = false, found = true, lights = true;
    int lit = 0, told = 0, surface = 0;
    bool look() { CHECK(!held); return c.look() && found; }         // reads EDIDs, which takes long: never with the gate
    template <class Do> bool gated(Do go) { meanwhile(); held = true; const bool r = go(); held = false; return r; }
    bool leaving() { CHECK(held); return gone; }
    bool light() { CHECK(held && !gone && c.started && c.shown && c.there && c.awayFor <= 0 && !c.held); lit++; surface = c.surface; return lights; }
    void tell() { CHECK(held && c.surface == surface); told++; }
};
template <class M> static Watch<M> watch(S &s, Card &c, M m) { return { s, c, m }; }

static void plugs()
{
    const auto quiet = [] {};
    snprintf(now, sizeof(now), "a monitor comes");
    { Card c; S s; auto w = watch(s, c, quiet); CHECK(s.monitors(w) && w.lit == 1 && w.told == 1); }
    { Card c; S s; auto w = watch(s, c, quiet); w.found = false; CHECK(!s.monitors(w) && c.looks == 1 && !w.lit && !w.told); }
    { Card c; S s; auto w = watch(s, c, quiet); w.lights = false; CHECK(!s.monitors(w) && w.lit == 1 && !w.told); }
    { Card c; S s; auto w = watch(s, c, quiet); w.gone = true; CHECK(!s.monitors(w) && !w.lit && !w.told); }
    snprintf(now, sizeof(now), "a monitor comes, the card sleeps");
    { Card c; S s; CHECK(s.down(c)); auto w = watch(s, c, quiet); CHECK(!s.monitors(w) && !c.looks && !w.lit && !w.told); }
    { Card c; S s; auto w = watch(s, c, [&] { CHECK(s.down(c)); }); CHECK(!s.monitors(w) && c.looks == 1 && !w.lit && !w.told); }
    { Card c; S s; auto w = watch(s, c, [&] { CHECK(s.down(c) && s.up(c)); }); CHECK(s.monitors(w) && w.lit == 1 && w.told == 1 && w.surface == 2); }
    snprintf(now, sizeof(now), "a monitor comes, the card is away");
    { Card c; S s; CHECK(s.down(c)); c.there = false; CHECK(!s.up(c) && s.state == kCardAway);
      auto w = watch(s, c, quiet); CHECK(!s.monitors(w) && !c.looks && !w.lit && !w.told);
      c.there = true; CHECK(s.up(c)); auto v = watch(s, c, quiet); CHECK(s.monitors(v) && v.told == 1); }
    { Card c; S s; auto w = watch(s, c, [&] { CHECK(s.down(c)); c.there = false; CHECK(!s.up(c)); }); CHECK(!s.monitors(w) && c.looks == 1 && !w.lit && !w.told); }
    snprintf(now, sizeof(now), "a monitor comes, the card is lost");
    { Card c; S s; CHECK(s.down(c)); c.startFails = 9; CHECK(!s.up(c) && s.state == kCardLost); auto w = watch(s, c, quiet); CHECK(!s.monitors(w) && !c.looks && !w.lit); }
}

// n sleeps; the card loses everything in each
static void naps(S &s, Card &c, int n)
{
    c.state = &s.state;
    for (int i = 0; i < n; i++) {
        const bool stopped = s.down(c);
        CHECK(stopped == (s.state == kCardResting));
        CHECK(s.state == kCardLost || (!c.started && !c.shown));   // nothing runs on the card when its power goes
        CHECK(!s.down(c));                                         // told twice
        look(s, c);
        c.asleep = true; c.asleep = false;
        const bool lit = s.up(c);
        CHECK(lit == (s.state == kCardAwake));
        CHECK(!s.up(c));
        look(s, c);
        if (lit) CHECK(c.started && c.shown && !c.held && c.server == c.surface);
        else CHECK(c.held && c.lostSaid == 1);
    }
}

int main()
{
    // the switch: off by default, and never under somebody who draws on the card
    for (int i = 0; i < 8; i++) CHECK(sleepAllowed({(i & 1) != 0, (i & 2) != 0, (i & 4) != 0}) == (i == 1));

    for (int i = 0; i < 8; i++) CHECK(sleepAllowed({(i & 1) != 0, (i & 2) != 0, (i & 4) != 0, true}) == ((i & 5) == 1));   // nvc_sleep=2: under whoever draws, too

    plugs();
    // nvc_sleep=2: RM and its clients stay; decided at the wake, one way or the other, and never twice
    for (int i = 0; i < 16; i++) {
        snprintf(now, sizeof(now), "kept, case %d", i);
        Card c; S s; c.kept = true; c.shown = i & 8 ? false : true; c.restFails = i == 1; c.againFails = i == 2;
        const bool well = i != 1 && i != 2 && i != 3 && i != 4;
        for (int n = 0; n < 3; n++) {
            c.awayFor = i == 3 ? 1 << 30 : i == 4 ? kWakeKeptMs + 100 : i == 5 ? kWakeKeptMs - 100 : 0;
            const bool down = s.down(c), up = s.up(c);
            CHECK(down == (well || !n) && up == well && s.state == (well ? kCardAwake : kCardLost));
            CHECK(!s.up(c));
            look(s, c);
        }
        CHECK(!c.starts && !c.stops && c.rests == (well ? 3 : 1) && c.agains == c.rests && c.lostSaid == !well && !c.awaySaid && c.held == !well);
    }
    snprintf(now, sizeof(now), "well"); { Card c; S s; c.of = &s.state; naps(s, c, 10); CHECK(s.state == kCardAwake && c.starts == 10 && c.stops == 10 && c.redraws == 10 && !c.lostSaid); }
    snprintf(now, sizeof(now), "never lit"); { Card c; S s; c.shown = false; CHECK(!s.down(c) && !s.up(c) && !c.starts && !c.stops && !c.held && s.state == kCardAwake); }

    // every step failing 0 to 3 times, together
    for (int a = 0; a <= 3; a++) for (int b = 0; b <= 3; b++) {
        snprintf(now, sizeof(now), "start fails %d, display %d", a, b);
        Card c; S s; c.startFails = a; c.showFails = b;
        naps(s, c, 1);
        CHECK((s.state == kCardAwake) == (a + b < kWakeTries));
        CHECK(c.starts == (a + b < kWakeTries ? a + b + 1 : kWakeTries));
        if (s.state == kCardLost) { const int n = c.starts; c.startFails = c.showFails = 0; naps(s, c, 5); CHECK(c.starts == n && c.lostSaid == 1); }     // left alone from then on
        else { naps(s, c, 3); CHECK(s.state == kCardAwake); }
    }
    snprintf(now, sizeof(now), "one failure"); { Card c; S s; c.startFails = 1; naps(s, c, 1); CHECK(s.state == kCardAwake); }
    // the time limit passed: whatever is stuck may still be on the card, so it is neither stopped nor started again
    snprintf(now, sizeof(now), "late at the start"); { Card c; S s; c.lateAtStart = true; naps(s, c, 3); CHECK(s.state == kCardLost && c.starts == 1 && c.stops == 1); }
    snprintf(now, sizeof(now), "late at the display"); { Card c; S s; c.lateAtShow = true; naps(s, c, 3); CHECK(s.state == kCardLost && c.starts == 1 && c.stops == 1); }
    // slow to come back, and gone
    snprintf(now, sizeof(now), "slow"); { Card c; S s; c.awayFor = 700; naps(s, c, 1); CHECK(s.state == kCardAwake && c.waited == 700); }
    snprintf(now, sizeof(now), "gone"); { Card c; S s; CHECK(s.down(c)); c.there = false; CHECK(!s.up(c) && !c.starts && c.waited == kWakeAnswerMs && c.held);
        for (int i = 0; i < 5; i++) { c.asleep = true; CHECK(!s.down(c)); c.asleep = false; CHECK(!s.up(c) && !c.starts && c.held); }     // the machine sleeps on without it
        CHECK(c.awaySaid + c.lostSaid == 1); }
    snprintf(now, sizeof(now), "back after 5 s"); { Card c; S s; CHECK(s.down(c)); c.awayFor = 5000; CHECK(!s.up(c) && !c.starts); while (c.awayFor > 0) { look(s, c); c.ms(1000); }
        CHECK(s.up(c) && c.starts == 1 && c.shown && !c.held && !c.lostSaid); naps(s, c, 3); CHECK(s.state == kCardAwake && !c.lostSaid); }
    snprintf(now, sizeof(now), "back at the second wake"); { Card c; S s; CHECK(s.down(c)); c.there = false; CHECK(!s.up(c) && !s.down(c)); look(s, c); c.there = true;
        CHECK(s.up(c) && c.starts == 1 && c.shown && !c.held); }
    snprintf(now, sizeof(now), "back, but it does not start"); { Card c; S s; CHECK(s.down(c)); c.awayFor = 5000; CHECK(!s.up(c)); c.awayFor = 0; c.startFails = 9;
        CHECK(!s.up(c) && c.starts == kWakeTries && c.lostSaid == 1 && c.held); CHECK(!s.up(c) && c.starts == kWakeTries); }

    if (fails) return 1;
    printf("sleepcheck: all ok\n");
    return 0;
}
