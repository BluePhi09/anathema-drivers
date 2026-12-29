// longturns.h: for how long the programs whose jobs can't be interrupted wait after one that stopped the desktop for 100 ms or more.
//
// Three times as long as it took leaves the desktop three quarters of the time, but with draws of 0.9 s it still stands still every
// 3.6 s, for as long as that program runs. So after three of 250 ms or more in ten seconds it is ten times as long, until
// there was none for half a minute. Counted for all together: it is the desktop that stands still, whoever's turn it was. Plain C++ without the kernel,
// under the caller's lock.
//
// With several such programs that adds up: each waits for the others' pauses, too, and three with draws of 0.7 s got a turn every 23 s, one of
// them gave up after 20 (measured 2026-12-24). So the longer pause ends where each would have to wait more than kTurn for its turn,
// but it is never shorter than three times the job.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_LONGTURNS_H
#define NVCLEAN_LONGTURNS_H
#include <stdint.h>
#include <string.h>

struct LongTurns {
    static constexpr uint64_t kSec = 1000000000ull, kWithin = 10 * kSec, kForget = 30 * kSec, kFreeze = kSec / 4, kTurn = 12 * kSec;
    static constexpr uint32_t kFew = 3, kOften = 10;
    uint64_t at[3] = {}, last = 0;      // the last three, newest first
    bool often = false;

    // the desktop has nothing to do once it had no work for so long. Whoever types gives it a picture now and then: with 200 ms each
    // key would find such a job on the card again
    uint64_t idle() const { return often ? 2 * kSec : kSec / 5; }

    uint32_t times(uint64_t ns, uint64_t now)       // one has just ended, after ns
    {
        if (last && now > last + kForget) { often = false; at[0] = at[1] = last = 0; }
        if (ns >= kFreeze) {
            at[2] = at[1]; at[1] = at[0]; at[0] = last = now;
            if (at[2] && now - at[2] < kWithin) often = true;
        }
        return often ? kOften : kFew;
    }

    // how long they all stay off the card after a job of ns, with so many programs taking turns
    uint64_t pause(uint64_t ns, uint64_t now, uint32_t programs)
    {
        const uint64_t few = kFew * ns, full = times(ns, now) * ns, each = kTurn / (programs ? programs : 1), most = each > ns ? each - ns : 0;
        return full <= most ? full : most > few ? most : few;
    }
};

// Programs that had such a job which came to its end within the time limit. That is no offence, so it is neither a strike nor lost time as
// an ended job is. But each new channel would have its first long job free, so those of a remembered program take turns from their
// first job on. Known by its code, as in strikes.h; a full table forgets the one that had its last such job longest ago.
struct SlowPrograms {
    static constexpr uint64_t kKeep = 1800 * LongTurns::kSec;
    static constexpr int kMany = 64;
    struct One { uint8_t id[20]; uint64_t at; } one[kMany] = {};        // at 0: a free place

    bool has(const uint8_t (&id)[20], uint64_t now) const
    {
        for (const One &x : one) if (x.at && now - x.at < kKeep && !memcmp(x.id, id, sizeof(x.id))) return true;
        return false;
    }
    // true: it is new here
    bool add(const uint8_t (&id)[20], uint64_t now)
    {
        const bool there = has(id, now);
        One *to = &one[0];
        for (One &x : one) if (x.at < to->at) to = &x;
        for (One &x : one) if (x.at && !memcmp(x.id, id, sizeof(x.id))) to = &x;
        memcpy(to->id, id, sizeof(to->id));
        to->at = now;
        return !there;
    }
};
#endif
