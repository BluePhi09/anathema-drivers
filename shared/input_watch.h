/* Whether a keyboard's or touchpad's interrupt works. Firmware tables are wrong about the trigger of these lines often
 * enough (IRQ 1 of laptops, GpioInt pins) that a driver must not trust them: with the wrong one the line either never
 * fires, and the device is dead, or fires for ever. Then the driver reads the device by the clock instead.
 *
 * Two signs: reads by the clock that find data before any interrupt has brought some, and many interrupts in a row that
 * find nothing. No kernel dependencies: AnathemaPS2/test.cpp. */
#pragma once
#include <stdint.h>

enum { kWatchMs = 250, kWatchLate = 3, kWatchEmpty = 200 };

struct InputWatch {
    uint32_t interrupts;    /* that came */
    uint32_t late;          /* clocked reads with data; an interrupt that finds nothing doesn't end the row: an edge of
                             * the wrong direction comes when the clocked read has emptied the device */
    uint32_t empty;         /* interrupts without data, since the last with data */
    bool proven;            /* an interrupt has brought data: no more reads by the clock */
};

/* an interrupt came and the read after it found data, or none. True: it fires for ever, read by the clock from now on */
static inline bool watch_interrupt(InputWatch *w, bool data) {
    w->interrupts++;
    if (data) { w->proven = true; w->empty = 0; return false; }
    return ++w->empty >= kWatchEmpty;
}

/* a read by the clock, kWatchMs after the last. True: the interrupt does not come, read by the clock from now on */
static inline bool watch_clock(InputWatch *w, bool data) {
    if (w->proven) return false;
    if (!data) return false;
    return ++w->late >= kWatchLate;
}
