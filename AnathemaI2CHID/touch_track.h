/* Between a precision touchpad's frames and whoever makes something of them: frames that can be relied on, whatever the pad.
 *  - time: ours where the pad's scan time stands still or only counts its reports, and it never goes back;
 *  - fingers: numbered 0 to 9, the lowest that is free, whatever contact IDs the pad gives (the specification leaves them
 *    open, some pads count up for ever);
 *  - rest: a pad may say nothing while fingers rest, or repeat its last report. Both keep the fingers and the button down.
 * From the HID usage tables and Microsoft's description of precision touchpads. No kernel dependencies: test_touchpad.cpp. */
#pragma once
#include "touchpad.h"

struct TouchTrack {
    enum { kPlaces = 10 };
    enum : uint32_t {                       // 100 us
        kGap = 2000,                        // the longest step told while something is down
        kKeep = 1500,                       // so often a resting finger is told again
        kWrap = 60000,                      // the scan time may have gone round
        kQuickest = 40, kLeast = 10,
        kAfterEnd = 210,                    // the end of a touch is told with stamps up to 20 ms ahead
        kSilent = 5000, kSteadyFor = 10000,
    };
    enum { kNear = 300, kStill = 20 };      // 3 mm, 0.2 mm in 0.01 mm
    enum { kSlow = 8, kSlowFrames = 4 };

    Touchpad pad;
    struct Place { uint32_t id; int32_t x, y; } place[kPlaces];
    uint16_t mask;                          // the places that are taken
    TouchFrame told;                        // the last frame handed on
    bool started, ended;                    // ended: told was the end of a touch
    uint16_t lastScan;
    uint32_t lastClock, toldClock, heardClock;
    uint32_t credit;                        // time given while the scan time stood still
    uint32_t ahead;                         // time given since the pad's last frame
    unsigned slow;                          // frames in a row whose scan time went far slower than the clock
    // what the pad does while a finger rests: known only once one did
    enum Rest : uint8_t { kUnknown, kReports, kSays0 } rest;
    uint16_t doubt;                         // places given up because the pad fell silent
    uint32_t stillSince;
    int32_t stillX, stillY;

    bool down() const { return mask || told.button; }

    // a frame of the pad. hand(const TouchFrame &) gets one or more
    template <class Hand> void take(const TouchFrame &in, Hand hand) {
        heardClock = in.clock;
        uint32_t t = started ? passed(in) : (uint32_t)kLeast;
        if (!started) { lastScan = in.scan; lastClock = in.clock; }
        started = true;
        if (doubt && continues(doubt, false, in)) rest = kSays0;      // it was not gone
        const uint32_t gap = t + ahead;
        ahead = 0;
        if (down() && in.count && gap > kGap) {
            if (continues(mask, told.button, in)) { if (rest == kUnknown) rest = kSays0; }
            else { giveUp(hand); t = kAfterEnd; }                           // the lift was lost: end that touch, begin this one
        }
        if (in.count) doubt = 0;
        while (down() && t > kGap) { step(told, kGap, hand); t -= kGap; }

        // fingers that are there keep their places; new ones get what is free, or wait for the next frame
        TouchFrame out = {};
        uint16_t cur = 0, fresh = 0;
        for (int pass = 0; pass < 2; pass++)
            for (unsigned i = 0; i < in.count; i++) {
                const auto &f = in.finger[i];
                if (!f.tip || f.palm) continue;
                unsigned k = 0;
                while (k < kPlaces && !(((mask | fresh) >> k & 1) && place[k].id == f.id)) k++;
                if (k == kPlaces && pass) {
                    for (k = 0; k < kPlaces && ((mask | fresh) >> k & 1); k++) {}
                    if (k < kPlaces) fresh |= (uint16_t)(1u << k);
                }
                if (k == kPlaces) continue;
                cur |= (uint16_t)(1u << k);
                place[k] = {f.id, f.x, f.y};
            }
        watchRest(in.clock, gap, in.count == 1 ? cur : 0);
        for (unsigned k = 0; k < kPlaces; k++)
            if (cur >> k & 1) out.finger[out.count++] = {k, true, false, place[k].x, place[k].y};
        out.button = in.button;
        const bool end = mask && !cur;
        mask = cur;
        toldClock = in.clock;
        step(out, t, hand);
        ended = end;
    }

    // It was read and had nothing new. repeats: it said its last report again. gone: it does not answer any more.
    // Fingers at rest, or was the report of their end lost? Only a pad known to go on while they rest tells by its silence;
    // on the others the next touch ends the lost one. Never with the button held: some report for a while, then fall asleep, and a
    // drag dropped halfway is worse than a button that the next touch lets go
    template <class Hand> void nothing(uint32_t clock, bool repeats, bool gone, Hand hand) {
        if (repeats) heardClock = clock;
        if (!down()) return;
        if (clock - heardClock > kSilent && (gone || (rest == kReports && !told.button))) {
            const uint16_t was = mask;
            giveUp(hand);
            if (!gone) doubt = was;
            return;
        }
        // still there: without a word for long the touch would count as over
        uint32_t t = clock - toldClock;
        if (t < kKeep) return;
        if (t > kWrap) t = kWrap;
        ahead += t;
        toldClock = clock;
        for (; t > kGap; t -= kGap) step(told, kGap, hand);
        step(told, t, hand);
    }

    // the pad was reset: nothing stays down
    template <class Hand> void reset(Hand hand) { doubt = 0; if (down()) giveUp(hand); }

private:
    template <class Hand> void step(const TouchFrame &f, uint32_t t, Hand &hand) {
        const uint32_t least = ended ? kAfterEnd : kLeast;
        const uint16_t scan = (uint16_t)(told.scan + (t < least ? least : t));
        if (&f != &told) told = f;
        told.scan = scan;
        ended = false;
        hand((const TouchFrame &)told);
    }
    template <class Hand> void giveUp(Hand &hand) {
        const TouchFrame none = {};
        const bool end = mask;
        mask = 0;
        step(none, kLeast, hand);
        ended = end;
    }
    // Time since the last frame told. The pad's scan time is better than the clock, which also has our own delays in it
    uint32_t passed(const TouchFrame &in) {
        const uint32_t scan = (uint16_t)(in.scan - lastScan), clock = in.clock - lastClock;
        lastScan = in.scan;
        lastClock = in.clock;
        slow = scan * kSlow >= clock ? 0 : slow < kSlowFrames ? slow + 1 : slow;
        uint32_t all, given = ahead;
        if (clock >= kWrap) {
            all = clock < kWrap + given ? clock : kWrap + given;
            credit = 0;
        } else if (!scan || slow == kSlowFrames) {
            all = clock > kQuickest ? clock : (uint32_t)kQuickest;
            credit += all;
        } else {
            all = scan;                     // it may go in steps of several frames
            given += credit;
            credit = 0;
        }
        return all > given + kLeast ? all - given : given ? (uint32_t)kQuickest : (uint32_t)kLeast;
    }
    bool within(int32_t a, int32_t b, int32_t from, int32_t to, uint32_t size, int most) const {
        const int64_t d = (int64_t)a - b;
        return (d < 0 ? -d : d) * size <= (int64_t)most * ((int64_t)to - from);
    }
    bool near(const Place &p, int32_t x, int32_t y, int most) const {
        return within(p.x, x, pad.minX, pad.maxX, pad.width, most) && within(p.y, y, pad.minY, pad.maxY, pad.height, most);
    }
    // After a gap: are these the fingers from before it? A button still held says so too: a new touch has a frame before it presses
    bool continues(uint16_t before, bool held, const TouchFrame &in) const {
        unsigned known = 0;
        for (unsigned i = 0; i < in.count; i++) {
            const auto &f = in.finger[i];
            if (!f.tip || f.palm) continue;
            unsigned k = 0;
            while (k < kPlaces && !((before >> k & 1) && place[k].id == f.id)) k++;
            if (k == kPlaces || (!(held && in.button) && !near(place[k], f.x, f.y, kNear))) return false;
            known++;
        }
        return known || in.count;           // only lifts: the end of what was there
    }
    // One finger, alone, that rests while the reports go on: this pad's silence is no rest. Beside another that moves, or a
    // palm, it proves nothing (cur is 0 then)
    void watchRest(uint32_t clock, uint32_t gap, uint16_t cur) {
        unsigned k = 0;
        while (k < kPlaces && !(cur >> k & 1)) k++;
        if (k == kPlaces || cur != mask || gap > kGap || !near(place[k], stillX, stillY, kStill)) {
            stillSince = clock;
            if (k < kPlaces) { stillX = place[k].x; stillY = place[k].y; }
        } else if (rest == kUnknown && clock - stillSince >= kSteadyFor) {
            rest = kReports;
        }
    }
};
