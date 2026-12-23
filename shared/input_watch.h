/* Whether a keyboard's or touchpad's interrupt works. Firmware tables are wrong about the trigger of these lines often
 * enough (IRQ 1 of laptops, GpioInt pins) that a driver must not trust them: with the wrong one the line either never
 * fires, and the device is dead, or fires for ever. Then the driver reads the device by the clock instead.
 *
 * Two signs: a few reads by the clock that find data, with no interrupt between them that brought some, and many
 * interrupts in a row that find nothing. The clock goes on slowly once the interrupt has shown that it works: a lost one
 * would leave the device waiting to be read, silent for good (I2C touchpads of AMD laptops do that under Linux too).
 * No kernel dependencies: AnathemaPS2/test.cpp. */
#pragma once
#include <stdint.h>

enum { kWatchNewMs = 250, kWatchMs = 1000, kWatchLate = 3, kWatchEmpty = 200 };

struct InputWatch {
    uint32_t interrupts;    /* that came */
    uint32_t late;          /* clocked reads with data in a row. Only an interrupt that finds data ends it: an edge of the
                             * wrong direction comes when the clocked read has emptied the device */
    uint32_t empty;         /* interrupts without data, since the last with data */
    bool proven;            /* an interrupt has brought data */
};

/* an interrupt came and the read after it found data, or none. True: it fires for ever, read by the clock from now on */
static inline bool watch_interrupt(InputWatch *w, bool data) {
    w->interrupts++;
    if (data) { w->proven = true; w->empty = w->late = 0; return false; }
    return ++w->empty >= kWatchEmpty;
}

/* a read by the clock. True: the interrupt does not come, read by the clock from now on */
static inline bool watch_clock(InputWatch *w, bool data) { return data && ++w->late >= kWatchLate; }

/* when to read by the clock next */
static inline uint32_t watch_ms(const InputWatch *w) { return w->proven ? kWatchMs : kWatchNewMs; }
