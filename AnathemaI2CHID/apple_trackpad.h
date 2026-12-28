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
 *   - a report descriptor (kDescriptor, with what 26C62 does and doesn't need of it)
 * The values of feature reports D0, A1, D3 and 7F are those a Magic Trackpad 2 gives, as VoodooInput's emulation of it does (from
 * ZenTrackpad.h); what they mean is not known to us. */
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
    enum : uint32_t { kLongestGap = 2000 };                                  // 200 ms in 100 us ticks

    struct Reports {
        uint8_t bytes[kMaxReports][kReportSize];
        uint8_t length[kMaxReports];
        unsigned count;
    };

    Touchpad pad = {};
    uint16_t mask = 0;                  // the pad's contact IDs Apple was told are down
    bool pressed = false, started = false;
    uint16_t lastScan = 0;
    uint32_t ticks = 0;                 // 100 us since the first frame
    int16_t lastX[16] = {}, lastY[16] = {};

    /* What the device says it sends, written from the HID specification (1.11, sections 6.2.2 and 5.6) and from frame() below:
     *   report 2      a mouse with the one button frame() sets, x and y, then the 3 bytes and the state, which only Apple's driver
     *                 reads. It also carries the multitouch frame behind them, which no item here speaks of
     *   kLongReport   never sent; it names the size of a frame of every finger, which report 2 doesn't
     * Tried in 26C62 one change at a time, up to three fingers: kLongReport of 60, 102, 103 or 1387 bytes or none at all, and the mouse under
     * another ID than the one sent: the trackpad driver attached and the same gestures arrived each time. So it is there for more fingers
     * (not tried) and to be honest about sizes, not because macOS was seen to ask for it */
    enum : uint8_t { kMouseReport = 2, kLongReport = 3 };
    enum : unsigned { kLongBytes = kReportSize };                  // without its ID
    static constexpr uint8_t kDescriptor[] = {
        0x05, 0x01,                     // Usage Page: Generic Desktop
        0x09, 0x02,                     // Usage: Mouse
        0xa1, 0x01,                     // Collection: Application
        0x85, kMouseReport,             //   Report ID
        0x09, 0x01,                     //   Usage: Pointer
        0xa1, 0x00,                     //   Collection: Physical
        0x15, 0x00, 0x25, 0x01,         //     Logical 0 to 1
        0x75, 0x01, 0x95, 0x01,         //     1 bit, once
        0x05, 0x09, 0x09, 0x01,         //     Usage Page: Button, Usage: 1
        0x81, 0x02,                     //     Input: Data, Variable, Absolute
        0x95, 0x07, 0x81, 0x01,         //     7 bits: Input: Constant
        0x05, 0x01,                     //     Usage Page: Generic Desktop
        0x15, 0x81, 0x25, 0x7f,         //     Logical -127 to 127
        0x75, 0x08, 0x95, 0x02,         //     8 bits, twice
        0x09, 0x30, 0x09, 0x31,         //     Usage: X, Usage: Y
        0x81, 0x06,                     //     Input: Data, Variable, Relative
        0x95, 0x04, 0x81, 0x01,         //     4 bytes: Input: Constant
        0xc0,                           //   End Collection
        0xc0,                           // End Collection
        0x06, 0x00, 0xff,               // Usage Page: vendor's own
        0x09, 0x01,                     // Usage: 1
        0xa1, 0x01,                     // Collection: Application
        0x85, kLongReport,              //   Report ID
        0x09, 0x02,                     //   Usage: 2
        0x15, 0x00, 0x26, 0xff, 0x00,   //   Logical 0 to 255
        0x75, 0x08,                     //   8 bits
        0x96, kLongBytes & 0xff, kLongBytes >> 8,       // Report Count, two bytes long
        0x81, 0x02,                     //   Input: Data, Variable, Absolute
        0xc0,                           // End Collection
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

    static void frame(Reports &r, const Finger *f, unsigned nf, uint32_t ms, bool button, bool zero) {
        if (r.count >= kMaxReports) return;
        uint8_t *b = r.bytes[r.count];
        for (unsigned i = 0; i < kReportSize; ++i) b[i] = 0;
        b[0] = 2;                                           // the mouse report: no movement, the button, the state
        b[1] = button;
        b[7] = (nf || button) && !zero ? 3 : 2;
        b[8] = 0x31;
        const uint32_t t = (ms << 3) | 4;                   // 21 bits of milliseconds above a constant 100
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

    // One frame of the pad as a trackpad's, none if there is nothing to say. A finger that goes is told once as leaving (7); when
    // the last goes, as not touching (0), and then an empty frame ends the touch. A palm and a gap in time count as a lift.
    void convert(const TouchFrame &in, Reports &out) {
        out.count = 0;
        uint16_t cur = 0;
        int x[16] = {}, y[16] = {};
        for (unsigned i = 0; i < in.count; ++i) {
            const auto &f = in.finger[i];
            if (!f.tip || f.palm || f.id > 15) continue;
            cur |= (uint16_t)(1u << f.id);
            x[f.id] = unitsX(f.x);
            y[f.id] = unitsY(f.y);
        }
        const uint32_t gap = started ? (uint16_t)(in.scan - lastScan) : 0;
        lastScan = in.scan;
        started = true;
        ticks += gap;
        if (mask && gap > kLongestGap) lift(out);                // the lift was lost: end that touch, begin this one
        if (!cur && !mask && in.button == pressed) return;
        Finger f[kFrameFingers];
        unsigned nf = 0;
        const uint16_t leaving = (uint16_t)(mask & ~cur);
        for (unsigned id = 0; id < 16 && nf < kFrameFingers; ++id) {
            const uint16_t bit = (uint16_t)(1u << id);
            if (cur & bit) {
                f[nf++] = {(uint8_t)id, (uint8_t)(mask & bit ? kActive : kStart), (int16_t)x[id], (int16_t)y[id]};
                lastX[id] = (int16_t)x[id];
                lastY[id] = (int16_t)y[id];
            } else if (leaving & bit) {
                f[nf++] = {(uint8_t)id, kStop, lastX[id], lastY[id]};
            }
        }
        frame(out, f, nf, ticks / 10, in.button, false);
        if (!cur && leaving) ended(out, f, nf, in.button);
        pressed = in.button;
        mask = cur;
    }
    void ended(Reports &out, Finger *f, unsigned nf, bool button) {
        for (unsigned i = 0; i < nf; ++i) f[i].state = kInactive;
        frame(out, f, nf, ticks / 10 + 10, button, true);
        frame(out, f, 0, ticks / 10 + 20, button, false);
    }
    // everything that is down goes up
    void lift(Reports &out) {
        Finger f[kFrameFingers];
        unsigned nf = 0;
        for (unsigned id = 0; id < 16 && nf < kFrameFingers; ++id)
            if (mask & (1u << id)) f[nf++] = {(uint8_t)id, kStop, lastX[id], lastY[id]};
        frame(out, f, nf, ticks / 10, false, false);
        ended(out, f, nf, false);
        pressed = false;
        mask = 0;
    }
    // the reports stopped with a finger or the button down: their release was lost. False if nothing was down
    bool expire(Reports &out) {
        out.count = 0;
        if (!mask && !pressed) return false;
        lift(out);
        return true;
    }
};
constexpr uint8_t AppleTrackpad::kDescriptor[];
