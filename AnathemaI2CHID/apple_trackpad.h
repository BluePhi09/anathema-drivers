/* Frames of fingers (touchpad.h) -> the reports of an Apple trackpad, so that Apple's own multitouch stack (AppleMultitouchDriver,
 * AppleTopCaseHIDEventDriver, hidd's multitouch filter, all in the 27 image) makes the gestures: scrolling, zoom, swipes, tap to
 * click, secondary click. Nothing here makes a gesture. No kernel dependencies: test_touchpad.cpp.
 *
 * The reports, their feature answers and the way a touch ends are goldenarmyrebel's ZenTrackpad.h (pull request 396), worked out
 * for one pad, a Zenbook's ASUF1209, from the x86_64 half of the 26C60 KDK's drivers; here for a pad of any size and number of
 * fingers. What Apple's driver takes:
 *   - input report 2: ID, buttons, dx, dy, 3 bytes, the touch state, then from byte 8 the multitouch frame: 0x31, a 3 byte time
 *     stamp and 9 bytes for each finger (a Magic Trackpad 2's over USB; Linux's hid-magicmouse.c describes the same bytes)
 *   - feature report 1 as a question ("how long is report N?") and the feature reports below, read when it starts
 *   - a report descriptor with a report longer than any it is sent */
#pragma once
#include "touchpad.h"

struct AppleTrackpad {
    enum : unsigned { kFrameFingers = Touchpad::kSlots, kHeader = 12, kFinger = 9,
                      kReportSize = kHeader + kFinger * kFrameFingers, kMaxReports = 6, kFeatureMax = 80 };
    enum : uint8_t { kInactive = 0, kStart = 3, kActive = 4, kStop = 7 };    // near = 2, transition = 1, contact = 4
    // a Magic Trackpad 2: its surface, and the rectangle its sensor covers of it, in 0.01 mm. A finger's place is in 0.02 mm
    enum : int { kWidth = 15600, kHeight = 11040, kLeft = -7356, kRight = 7869, kBottom = -174, kTop = 9956,
                 kFingerBottom = -4956, kFingerTop = 5174 };
    enum : uint16_t { kVendor = 0x5ac, kProduct = 0x340 };                   // "Trackpad Intel MT2" of AppleTopCaseDriverV2
    enum : uint32_t { kLongestGap = 2000, kWrap = 60000, kQuickest = 40,     // 200 ms, 6 s, 4 ms in 100 us ticks
                      kSlow = 8, kSlowFrames = 4 };
    enum : uint32_t { kSilentMs = 500, kRestTicks = 10000 };
    enum : int { kNear = 150, kSteady = 10 };                                // 3 mm, 0.2 mm in 0.02 mm

    struct Reports {
        uint8_t bytes[kMaxReports][kReportSize];
        uint8_t length[kMaxReports];
        unsigned count;
    };

    Touchpad pad = {};
    // A finger has a place while it is down, the lowest that was free. The pad's own contact IDs may be any number (some pads
    // count up for ever), Apple's are 4 bits and say which finger it is.
    struct Place { uint32_t id; int16_t x, y; };
    Place place[kFrameFingers] = {};
    uint16_t mask = 0;                  // the places Apple was told are down
    bool pressed = false, started = false;
    uint16_t lastScan = 0;
    uint32_t lastClock = 0;
    uint64_t ticks = 1000;              // our time for Apple, 100 us
    uint64_t sent = 0;                  // the last stamp, ms: none may be older than the one before it
    uint32_t credit = 0;                // what the clock added while the scan time stood still
    unsigned slow = 0;                  // frames in a row whose scan time went far slower than the clock
    // what the pad does while a finger rests: known only once one did
    enum Rest : uint8_t { kUnknown, kReports, kSilent } rest = kUnknown;
    uint16_t doubt = 0;                 // places lifted because the pad fell silent
    bool doubtPressed = false;
    uint32_t steadySince = 0;
    int16_t steadyX = 0, steadyY = 0;
    uint64_t heardMs = 0;               // when the pad last said something

    // a mouse (report 2), and a vendor report of 1387 bytes that is never sent and only sets the longest report
    static constexpr uint8_t kDescriptor[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xa1, 0x00,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x02,   // 3 buttons
        0x75, 0x05, 0x95, 0x01, 0x81, 0x03,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06,   // X, Y
        0x75, 0x08, 0x95, 0x04, 0x81, 0x03, 0xc0, 0xc0,                                                   // the touch state
        0x05, 0x0d, 0x09, 0x05, 0xa1, 0x01,                                                               // never sent
        0x06, 0x00, 0xff, 0x09, 0x0c, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x10, 0x85, 0x3f, 0x81, 0x22, 0xc0,
        0x06, 0x00, 0xff, 0x09, 0x0c, 0xa1, 0x01,
        0x85, 0x44, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x96, 0x6b, 0x05, 0x81, 0x00, 0xc0,
    };

    static void le16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
    int wide(int v) const { return (int)((int64_t)v * pad.width / kWidth); }
    int high(int v) const { return (int)((int64_t)v * pad.height / kHeight); }

    // ---- feature reports: the answer to GET_REPORT id, with its ID first; 0 for one there is not
    size_t feature(uint8_t id, uint8_t *out) const {        // out: kFeatureMax bytes
        static const uint8_t fixed[][17] = {                // length, bytes
            {2, 0x00, 0x01}, {2, 0x02, 0x01}, {5, 0x7f, 0, 0, 0, 0}, {2, 0xc8, 0x08}, {2, 0xd1, 0x81},
            {16, 0xd0, 0x02, 0x01, 0x00, 0x14, 0x01, 0x00, 0x1e, 0x00, 0x02, 0x14, 0x02, 0x01, 0x0e, 0x02, 0x00},
            {13, 0xd3, 0x01, 0x16, 0x1e, 0x03, 0x95, 0x00, 0x14, 0x1e, 0x62, 0x05, 0x00, 0x00},
            {7, 0xa1, 0x00, 0x00, 0x05, 0x00, 0xfc, 0x01},
        };
        if (id == 0xd9) {                                   // the surface, and the sensor's rectangle on it
            for (unsigned i = 0; i < 17; i++) out[i] = 0;
            out[0] = id;
            le16(out + 1, (int)pad.width); le16(out + 5, (int)pad.height);
            le16(out + 9, wide(kLeft)); le16(out + 11, high(kBottom)); le16(out + 13, wide(kRight)); le16(out + 15, high(kTop));
            return 17;
        }
        if (id == 0xdb) {                                   // several in one, each behind its length: asked first
            static const uint8_t list[] = {0xd1, 0xd3, 0xd0, 0xa1, 0xd9, 0x7f};
            size_t at = 0;
            out[at++] = 0xdb; out[at++] = 0x01;
            for (uint8_t one : list) {
                const size_t n = feature(one, out + at + 2);
                le16(out + at, (int)n);
                at += 2 + n;
            }
            return at;
        }
        for (const auto &f : fixed) {
            if (f[1] != id) continue;
            for (unsigned i = 0; i < f[0]; i++) out[i] = f[1 + i];
            return f[0];
        }
        return 0;
    }
    // GET_REPORT 1 after SET_REPORT {1, asked}: {1, asked, status, length of that report without its ID}
    size_t answer(uint8_t asked, uint8_t out[5]) const {
        uint8_t scratch[kFeatureMax];
        const size_t n = feature(asked, scratch);
        out[0] = 1; out[1] = asked; out[2] = 0;
        le16(out + 3, n ? (int)(asked == 0xdb ? n + 1 : n - 1) : 0);    // DB: one more than its bytes is what Apple's driver takes
        return 5;
    }

    // ---- fingers: the pad's edges are the sensor's
    static int between(int v, int from, int to, int low, int high) {
        v = v < from ? from : v > to ? to : v;
        return low + (int)((int64_t)(v - from) * (high - low) / (to - from));
    }
    static int limit(int v) { return v < -4095 ? -4095 : v > 4095 ? 4095 : v; }     // 13 bits
    int unitsX(int x) const { return limit(between(x, pad.minX, pad.maxX, wide(kLeft) / 2, wide(kRight) / 2)); }
    int unitsY(int y) const { return limit(between(y, pad.minY, pad.maxY, high(kFingerTop) / 2, high(kFingerBottom) / 2)); }

    struct Finger { uint8_t id, state; int16_t x, y; };

    void frame(Reports &r, const Finger *f, unsigned nf, uint64_t ms, bool button, bool zero) {
        if (r.count >= kMaxReports) return;
        if (ms <= sent) ms = sent + 1;
        sent = ms;
        uint8_t *b = r.bytes[r.count];
        for (unsigned i = 0; i < kReportSize; ++i) b[i] = 0;
        b[0] = 2;                                           // the mouse report: no movement, the button, the state
        b[1] = button;
        b[7] = (nf || button) && !zero ? 3 : 2;
        b[8] = 0x31;
        const uint32_t t = (uint32_t)(ms << 3) | 4;                   // 21 bits of milliseconds above a constant 100
        b[9] = (uint8_t)t; b[10] = (uint8_t)(t >> 8); b[11] = (uint8_t)(t >> 16);
        for (unsigned i = 0; i < nf; ++i) {
            uint8_t *p = b + kHeader + kFinger * i;
            const bool touching = !zero && f[i].state != kStop && f[i].state != kInactive;
            const unsigned type = f[i].id % 5 == 4 ? 1 : 2 + f[i].id % 5;       // index to little finger, the fifth is the thumb
            const uint32_t v = (uint32_t)(f[i].x & 0x1fff) | (uint32_t)(f[i].y & 0x1fff) << 13 | (uint32_t)type << 26 |
                               (uint32_t)(zero ? kInactive : f[i].state) << 29;
            p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
            if (touching) { p[4] = p[5] = 20; p[6] = 10; p[7] = button ? 120 : 5; }     // a finger's size and pressure
            p[8] = (uint8_t)((f[i].id + 1) & 15) | (4 << 5);    // contact ID, and an angle of a quarter turn
        }
        r.length[r.count++] = (uint8_t)(kHeader + kFinger * nf);
    }

    // Time since the frame before, 100 us. The pad's scan time is better than the clock, which also has our own delays in it,
    // but on some pads it never changes or only counts the reports: macOS makes no movement out of frames with one stamp.
    uint32_t passed(const TouchFrame &in) {
        uint32_t scan = (uint16_t)(in.scan - lastScan);
        const uint32_t clock = in.clock - lastClock;
        lastScan = in.scan;
        lastClock = in.clock;
        if (clock >= kWrap) { credit = 0; return clock; }       // the scan time may have gone round
        slow = scan * kSlow >= clock ? 0 : slow < kSlowFrames ? slow + 1 : slow;
        if (!scan || slow == kSlowFrames) {
            const uint32_t t = clock > kQuickest ? clock : (uint32_t)kQuickest;
            credit += t;
            return t;
        }
        const uint32_t t = scan > credit ? scan - credit : (uint32_t)kQuickest;     // it goes in steps of several frames
        credit = 0;
        return t;
    }
    static bool near(int a, int b, int most) { return a - b <= most && b - a <= most; }
    // After a gap: are these the fingers that were there before it? A pad may say nothing while they rest, and reports get lost.
    // A button still held says so too: a new touch has a frame before it presses.
    bool continues(uint16_t before, bool held, const TouchFrame &in) const {
        unsigned known = 0;
        for (unsigned i = 0; i < in.count; ++i) {
            const auto &f = in.finger[i];
            if (!f.tip || f.palm) continue;
            unsigned k = 0;
            while (k < kFrameFingers && !((before >> k & 1) && place[k].id == f.id)) ++k;
            if (k == kFrameFingers) return false;
            if (!(held && in.button) && !(near(unitsX(f.x), place[k].x, kNear) && near(unitsY(f.y), place[k].y, kNear))) return false;
            ++known;
        }
        return known;
    }
    // a finger that rests while the reports go on: this pad's silence is no rest
    void watchRest(const TouchFrame &in, uint32_t gap, uint16_t cur) {
        unsigned k = 0;
        while (k < kFrameFingers && !(cur >> k & 1)) ++k;
        if (k == kFrameFingers || cur != mask || gap > kLongestGap || !near(place[k].x, steadyX, kSteady) || !near(place[k].y, steadyY, kSteady)) {
            steadySince = in.clock;
            if (k < kFrameFingers) { steadyX = place[k].x; steadyY = place[k].y; }
        } else if (rest == kUnknown && in.clock - steadySince >= kRestTicks) {
            rest = kReports;
        }
    }

    // One frame of the pad as a trackpad's, none if there is nothing to say. A finger that goes is told once as leaving (7); when
    // the last goes, as not touching (0), and then an empty frame ends the touch. A palm counts as a lift.
    void convert(const TouchFrame &in, Reports &out) {
        out.count = 0;
        const uint32_t gap = started ? passed(in) : 0;
        if (!started) { lastScan = in.scan; lastClock = in.clock; }
        started = true;
        ticks += gap;
        if (ticks / 10 <= sent) ticks = (sent + 1) * 10;        // the end of a touch is stamped ahead: go on from there
        if (doubt && continues(doubt, doubtPressed, in)) rest = kSilent;    // it was not gone
        if (mask && gap > kLongestGap && in.count) {
            if (continues(mask, pressed, in)) rest = kSilent;
            else lift(out);                                     // the lift was lost: end that touch, begin this one
        }
        if (in.count) doubt = 0;
        // fingers that are there keep their places; new ones get what is free, or wait for the next frame
        uint16_t cur = 0, fresh = 0;
        for (int pass = 0; pass < 2; ++pass)
            for (unsigned i = 0; i < in.count; ++i) {
                const auto &f = in.finger[i];
                if (!f.tip || f.palm) continue;
                unsigned k = 0;
                while (k < kFrameFingers && !(((mask | fresh) >> k & 1) && place[k].id == f.id)) ++k;
                if (k == kFrameFingers && pass) {
                    for (k = 0; k < kFrameFingers && ((mask | fresh) >> k & 1); ++k) {}
                    if (k == kFrameFingers) continue;
                    fresh |= (uint16_t)(1u << k);
                }
                if (k == kFrameFingers) continue;
                cur |= (uint16_t)(1u << k);
                place[k] = {f.id, (int16_t)unitsX(f.x), (int16_t)unitsY(f.y)};
            }
        watchRest(in, gap, cur);
        if (!cur && !mask && in.button == pressed) return;
        Finger f[kFrameFingers];
        unsigned nf = 0;
        const uint16_t leaving = (uint16_t)(mask & ~cur);
        for (unsigned k = 0; k < kFrameFingers; ++k)
            if ((cur | leaving) >> k & 1)
                f[nf++] = {(uint8_t)k, (uint8_t)(leaving >> k & 1 ? kStop : mask >> k & 1 ? kActive : kStart), place[k].x, place[k].y};
        frame(out, f, nf, ticks / 10, in.button, false);
        if (!cur && leaving) ended(out, f, nf, in.button);
        pressed = in.button;
        mask = cur;
    }
    void ended(Reports &out, Finger *f, unsigned nf, bool button) {
        for (unsigned i = 0; i < nf; ++i) f[i].state = kInactive;
        frame(out, f, nf, sent + 10, button, true);
        frame(out, f, 0, sent + 10, button, false);
    }
    // everything that is down goes up
    void lift(Reports &out) {
        Finger f[kFrameFingers];
        unsigned nf = 0;
        for (unsigned k = 0; k < kFrameFingers; ++k)
            if (mask >> k & 1) f[nf++] = {(uint8_t)k, kStop, place[k].x, place[k].y};
        frame(out, f, nf, ticks / 10, false, false);
        ended(out, f, nf, false);
        if (ticks / 10 <= sent) ticks = (sent + 1) * 10;
        pressed = false;
        mask = 0;
    }
    bool down() const { return mask || pressed; }
    // the pad was reset, or is gone: nothing stays down. False if nothing was
    bool expire(Reports &out) {
        out.count = 0;
        doubt = 0;
        if (!down()) return false;
        lift(out);
        return true;
    }
    // the pad said something, if only what it said before
    void heard(uint64_t ms) { heardMs = ms; }
    // It was asked and has nothing to say (gone: does not answer). Fingers at rest, or was the report of their end lost? Only
    // a pad that is known to go on while they rest tells by its silence; on the others the next touch ends the lost one.
    bool silent(uint64_t ms, bool gone, Reports &out) {
        out.count = 0;
        if (!down() || ms - heardMs <= kSilentMs || (!gone && rest != kReports)) return false;
        const uint16_t was = mask;
        const bool held = pressed;
        expire(out);
        if (!gone) { doubt = was; doubtPressed = held; }
        return true;
    }
};
constexpr uint8_t AppleTrackpad::kDescriptor[];
