// cardsleep.h: the card over a system sleep (nvc_sleep=1): stopped before, started as at boot afterwards. The order only, no
// IOKit, so that tools/sleepcheck.cpp can run it on the host. Never run on a real card. SPDX-License-Identifier: MIT
//
// Everything in video memory and every channel is gone afterwards. That is enough for a picture the processor draws and for
// nothing else, so whoever draws on the card must not be there (sleepAllowed). NVIDIA's own way, which keeps them, needs
// rm_power_management, the modesetting core's suspend and a copy of the used video memory.
#pragma once
#include <stdint.h>

struct SleepFacts {
    bool asked;             // nvc_sleep=1
    bool drawsOnCard;       // the desktop is offered to the card, or was asked for by hand
    bool tests;             // nvc_gputest, nvc_gsponly: their own work on the card
};
static inline bool sleepAllowed(const SleepFacts &f) { return f.asked && !f.drawsOnCard && !f.tests; }

enum CardState { kCardAwake, kCardResting, kCardAway, kCardLost };
enum { kWakeTries = 2, kWakeAnswerMs = 2000 };

// Io:
//   bool lit()             the card is started and its display lit (waits for a start that is under way)
//   void hold(), release() nobody of the kernel's draws on the screen in between
//   void displayOff()      the head and the surface; needs the running card
//   void cardStop()        resource manager and GSP, then the interrupt; also after a failed displayOn
//   bool answers()         the card is on the bus and is the one it was
//   bool cardStart()       as at boot; false: undone by itself
//   bool displayOn()       a new surface, lit; false: undone by itself
//   bool mayRetry()        false once the start's time limit has passed: the thread's work may still be on the card
//   void redraw()          the family reads mode and surface again and WindowServer draws anew
//   void away()            said once: the card does not answer; up() may be called again when it does
//   void lost()            said once, when the screen stays dark
//   void ms(unsigned)      waits
template <class Io> struct CardSleep {
    CardState state = kCardAwake;

    // true: the card was stopped
    bool down(Io &io)
    {
        if (state != kCardAwake || !io.lit()) return false;
        io.hold();
        io.displayOff();
        io.cardStop();
        state = kCardResting;
        return true;
    }

    // Somebody else's question to the card (plugWatch: is there a monitor?). One that is stopped, away or lost is not asked: false.
    template <class Ask> bool asks(Ask ask) const { return state == kCardAwake && ask(); }

    // plugWatch's round. Lighting a monitor and telling macOS of it are one, with the gate held that a sleep holds from one end to the
    // other: a sleep takes the surface away, and a wake shows a new one, which tell() must not undo. true: one was lit.
    // Watch: bool look(), bool gated(what), bool leaving(), bool light(), void tell()
    template <class Watch> bool monitors(Watch &w) const
    {
        if (!asks([&w] { return w.look(); })) return false;
        return w.gated([this, &w] {
            if (w.leaving() || !asks([&w] { return w.light(); })) return false;
            w.tell();
            return true;
        });
    }

    // true: the display is lit again
    bool up(Io &io)
    {
        if (state != kCardResting && state != kCardAway) return false;
        for (unsigned i = 0; i < kWakeTries; i++) {
            unsigned waited = 0;
            while (!io.answers() && waited < kWakeAnswerMs) { io.ms(50); waited += 50; }
            if (waited >= kWakeAnswerMs) {          // nothing is written to a card that is not there
                if (i) break;                       // it went away under a start: not again and again
                if (state == kCardResting) io.away();
                state = kCardAway;                  // nothing runs on it, so it can be started whenever it comes back
                return false;
            }
            if (io.cardStart()) {
                if (io.displayOn()) {
                    state = kCardAwake;
                    io.redraw();                    // before the release: the console goes to the new surface with it
                    io.release();
                    return true;
                }
                if (!io.mayRetry()) break;
                io.cardStop();
            } else if (!io.mayRetry()) break;
        }
        state = kCardLost;      // for good: later sleeps do nothing with the card, and the machine still sleeps and wakes
        io.lost();              // no release: nothing may draw where no surface is
        return false;
    }
};
