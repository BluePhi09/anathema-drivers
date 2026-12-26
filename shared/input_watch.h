/* Whether a keyboard's or touchpad's interrupt works. Firmware tables are wrong about the trigger of these lines often
 * enough (IRQ 1 of laptops, GpioInt pins) that a driver must not trust them: with the wrong one the line either never
 * fires, and the device is dead, or fires for ever. Then the driver reads the device by the clock instead.
 *
 * Two signs: a few reads by the clock that find data, with no interrupt between them that brought some, and many
 * interrupts in a row that find nothing. The clock goes on slowly once the interrupt has shown that it works: a lost one
 * would leave the device waiting to be read, silent for good (I2C touchpads of AMD laptops do that under Linux too).
 * No kernel dependencies: AnathemaPS2/test.cpp, AnathemaI2CHID/test.cpp. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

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

/* A device read by the clock alone: when to look again, ms. One read a tick is too few for a pad that reports every 7 ms, and
 * on a busy machine, where each tick comes late, for one that does every 10: what waits in the device grows until it drops
 * some. So soon after a read that brought something new, until it has nothing. */
enum { kPollMs = 8, kPollMoreMs = 2 };
static inline uint32_t poll_ms(bool data) { return data ? kPollMoreMs : kPollMs; }

/* What a HID-over-I2C device answers when it is read with nothing to report is left open by the specification. Most say
 * "length 0". Some give their last report again, for ever (FreeBSD's iichid(4), commit 8c86b9812403, met them). Absolute
 * coordinates don't mind; a pad in its mouse mode would move the pointer by its last step at every read, and prove an
 * interrupt broken that works.
 *
 * The bytes alone don't tell a repeat from a slow steady movement, which gives equal reports too. So a device has to show
 * once that it says "length 0" after a report: from then on every report counts. Before that, and for good on a device
 * that repeats, an equal report counts only if the interrupt asked for it and not on the heels of the last read (the slow
 * clock beside the interrupt can cost it one step a second). Read by the clock alone such a device loses every equal step
 * of a movement; it can't be told better without its pin. The idea of comparing with the last report is iichid's, no
 * code of it is here. */
enum { kRepeatQuickUs = 500, kRepeatDoubt = 250 };
enum InputHow { kInputClock, kInputInterrupt };
enum { kInputPass = 1, kInputGiveUp = 2 };
enum { kInputBad = -1 };                /* the size for a failed read or a senseless length; 0: "nothing to report" */

struct InputRepeat {
    uint8_t last[1024];
    int size;                           /* of last; 0: none yet */
    bool fresh;                         /* a report since the reset, whose sentinel is a length of 0 too */
    bool honest;                        /* says so when it has nothing to report */
    uint32_t run;                       /* suspicious equal reports in a row */
    uint32_t dropped;
};

/* the device was reset: what it answers until its next report proves nothing */
static inline void repeat_reset(InputRepeat *r) { r->fresh = false; r->run = 0; }

/* One read of the device: size bytes of report, quiet_us after the read before it had ended. kInputPass: hand the report
 * on. kInputGiveUp: the interrupt does not work, read by the clock alone from now on. w: none if that is so already */
static inline int input_read(InputRepeat *r, InputWatch *w, const uint8_t *report, int size, InputHow how, uint64_t quiet_us) {
    bool quick = how == kInputInterrupt && quiet_us < kRepeatQuickUs;
    bool same = size > 0 && size == r->size && !memcmp(report, r->last, (size_t)size);
    bool pass = size > 0;
    if (size == 0) {
        r->honest |= r->fresh;
        r->run = 0;
    } else if (same) {
        r->run = how == kInputClock || quick ? r->run + 1 : 0;
        if (r->run >= kRepeatDoubt) r->honest = false;          /* no hand is that steady */
        /* an honest device whose interrupt has worked would have asked for it: a pad that gets stuck on its last report
         * must not walk the pointer nor prove the interrupt broken. A lost interrupt costs one step of a steady movement */
        bool asked = how == kInputInterrupt || !w || !w->proven;
        pass = r->honest ? asked : how == kInputInterrupt && !quick;
        r->dropped += !pass;
    } else if (size > 0) {
        r->size = size <= (int)sizeof(r->last) ? size : 0;
        memcpy(r->last, report, (size_t)r->size);
        r->fresh = true;
        r->run = 0;
    }
    int result = pass ? kInputPass : 0;
    if (!w) return result;
    if (how == kInputClock) return watch_clock(w, pass) ? result | kInputGiveUp : result;
    if (same && pass && !r->honest) { w->interrupts++; return result; }      /* may be either: proves nothing */
    return watch_interrupt(w, pass) ? result | kInputGiveUp : result;
}
