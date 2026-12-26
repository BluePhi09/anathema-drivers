/* macOS moves the pointer only for a place that is new to it. A finger that comes down exactly where the last one was, with
 * a mouse moved in between, clicks at the finger, but the pointer stays where the mouse is (macOS 27.3, QEMU panel: 3 of 3
 * taps). Such a press is handed on one step of the panel's own axes beside it, everything else as the panel said it.
 * No kernel dependencies, no lock: one caller at a time. Tests: test_driver.cpp. */
#pragma once
#define TOUCH_AGAIN 1
#include <stdint.h>
#include <stddef.h>
#include <string.h>
namespace touch_panel {                 /* touchpad.h has a TouchField and a touch_put of its own */
#include "touch_screen.h"               /* only what finds the fields of a report */

struct TouchTold { bool tip; int32_t x, y; };           /* what macOS heard last of each finger; all zero at first, as there */
struct TouchAgain {
    TouchPanel panel;                                   /* places 0: no touch screen */
    TouchTold told[kTouchPlaces];
};

static inline void touch_write(const TouchField *f, uint8_t *d, int32_t v) {
    for (unsigned i = 0; i < f->size; i++) {
        const unsigned at = f->bit + i;
        d[at / 8] = (uint8_t)((d[at / 8] & ~(1u << at % 8)) | ((uint32_t)v >> i & 1) << at % 8);
    }
}
static inline int32_t touch_beside(const TouchField *f, int32_t v) { return v < f->min || v > f->max ? v : v < f->max ? v + 1 : v - 1; }

/* scratch: a copy of the report descriptor, spoilt here */
static inline void touch_again_learn(TouchAgain *a, uint8_t *scratch, size_t n) {
    /* no length: it gave up half way, and the places it had may lie outside any report */
    if (touch_screen(scratch, &n, n, &a->panel) == kTouchNone || !a->panel.bits) a->panel.places = 0;
}

/* a report on its way to macOS, with its id if it has one */
static inline void touch_again(TouchAgain *a, uint8_t *report, size_t n) {
    const TouchPanel *p = &a->panel;
    if (!p->places || !n || (p->report && report[0] != p->report)) return;
    uint8_t *d = report + (p->report ? 1 : 0);
    if ((n - (p->report ? 1 : 0)) * 8 < p->bits) return;
    for (unsigned i = 0; i < p->places; i++) {
        const TouchPlace *q = &p->place[i];
        TouchTold *t = &a->told[i];
        if (!q->tip.size || !q->x.size || !q->y.size) continue;
        const bool tip = touch_value(&q->tip, d) != 0;
        int32_t x = touch_value(&q->x, d), y = touch_value(&q->y, d);
        if (tip && !t->tip && x == t->x && y == t->y) {
            touch_write(&q->x, d, x = touch_beside(&q->x, x));
            touch_write(&q->y, d, y = touch_beside(&q->y, y));
        }
        *t = {tip, x, y};
    }
}
}
