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

enum InputHow { kInputClock, kInputInterrupt };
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

/* An interrupt that was given up gets another try: one lost edge must not cost a laptop's battery until the next start.
 * After a pause that doubles each time, once the device is at rest, it is switched on BESIDE the clock, which goes on at
 * its full pace. So nothing is lost if it is still dead, and nothing comes twice if it works: whoever reads first has the
 * report, the other finds none. It works if it brings half of what comes; then the slow clock is enough again. After
 * kRetryMost tries in vain only a wake gives it another. */
enum { kRetryFirstMs = 30000, kRetryMost = 6, kRetryRestMs = 2000, kRetryCount = 64, kRetryDead = 16, kRetryLong = 5000 };
enum RetrySays { kRetryGoesOn, kRetryWorks, kRetryFails };
struct InputRetry {
    bool on;                /* it is being tried */
    uint32_t tries;         /* in a row that ended badly */
    uint32_t good, late, empty;
};
/* given up, after it had brought so many reports: the ms until the next try, 0: none */
static inline uint32_t retry_lost(InputRetry *r, uint32_t brought) {
    if (brought >= kRetryLong) r->tries = 0;        /* it had worked: this is a new fault */
    r->on = false;
    return ++r->tries > kRetryMost ? 0 : (uint32_t)kRetryFirstMs << (r->tries - 1);
}
static inline void retry_start(InputRetry *r) { r->on = true; r->good = r->late = r->empty = 0; }
/* a look during a try, the clock's first of a tick or the interrupt's: did it find something new? */
static inline RetrySays retry_look(InputRetry *r, InputHow how, bool data) {
    if (how == kInputInterrupt) {
        if (!data) return ++r->empty >= kWatchEmpty ? kRetryFails : kRetryGoesOn;
        r->good++;
        r->empty = 0;
    } else if (!data) return kRetryGoesOn;
    else r->late++;
    if (!r->good && r->late >= kRetryDead) return kRetryFails;
    if (r->good + r->late < kRetryCount) return kRetryGoesOn;
    return r->good >= r->late ? kRetryWorks : kRetryFails;
}

/* A device read by the clock alone. One read a tick is too few for a pad that reports every 7 ms, and on a busy machine, where
 * the ticks come late, for one that does every 10: what waits in the device grows until it drops some. So a tick reads on
 * until there is nothing new, but not for ever. */
enum { kPollMs = 8, kPollReads = 8 };
static inline bool poll_on(bool data, int reads) { return data && reads < kPollReads; }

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
enum { kInputPass = 1, kInputGiveUp = 2 };
enum { kInputBad = -1 };                /* the size for a failed read or a senseless length; 0: "nothing to report" */

struct InputRepeat {
    uint8_t last[1024];
    int size;                           /* of last; 0: none yet */
    bool fresh;                         /* a report since the reset, whose sentinel is a length of 0 too */
    bool honest;                        /* says so when it has nothing to report */
    bool same;                          /* the last read gave what the one before it gave */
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
    r->same = same;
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
