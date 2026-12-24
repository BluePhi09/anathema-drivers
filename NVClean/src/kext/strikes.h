// strikes.h: programs whose jobs had to be ended because they kept the card from everybody else.
//
// One such job is a mistake, and the process goes on with a new connection. After kOfProcess of them the process is out: no new
// connection, and nothing more from the channels it has left. A new process of the same program gets the card again, so a browser whose
// graphics process met a bad page recovers by starting another. But a program with kOfProgram such jobs within kWithin, spread over
// its processes in any way (one each is enough: a helper that ends at the first and is started again), is out until the next start.
// A program is its code (the hash its signature is known by, or the file it was started from when it has none), whoever runs it.
// Plain C++ without the kernel, under the caller's lock.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_STRIKES_H
#define NVCLEAN_STRIKES_H
#include <stdint.h>
#include <string.h>

struct Program {
    uint8_t id[20];
    uint64_t process;           // never the same for two processes
};

struct Strikes {
    static constexpr uint32_t kOfProcess = 3, kOfProgram = 9;
    static constexpr uint64_t kWithin = 1800ull * 1000000000ull;
    static constexpr int kMany = 64;
    struct One {                // n 0: a free place
        uint8_t id[20];
        uint32_t n;             // jobs in all; the times of the last kOfProgram of them
        bool out;
        uint64_t at[kOfProgram];
    } programs[kMany] = {};
    struct Process { uint64_t process; uint32_t n; uint64_t at; } processes[kMany] = {};

    bool out(const Program &p) const
    {
        for (const Process &x : processes) if (x.n >= kOfProcess && x.process == p.process) return true;
        for (const One &x : programs) if (x.out && !memcmp(x.id, p.id, sizeof(x.id))) return true;
        return false;
    }
    enum Verdict { kGoesOn, kProcessOut, kProgramOut };
    Verdict add(const Program &p, uint64_t now)
    {
        // a full table gives up the place with the least in it, the oldest of those
        Process *q = nullptr;
        for (Process &x : processes) if (x.n && x.process == p.process) q = &x;
        if (!q) {
            q = &processes[0];
            for (Process &x : processes) if (x.n < q->n || (x.n == q->n && x.at < q->at)) q = &x;
            *q = { p.process, 0, now };
        }
        q->at = now;
        if (q->n < kOfProcess) q->n++;

        One *o = nullptr;
        for (One &x : programs) if (x.n && !memcmp(x.id, p.id, sizeof(x.id))) o = &x;
        if (!o) {
            o = &programs[0];
            for (One &x : programs) if (less(x, *o)) o = &x;
            *o = {};
            memcpy(o->id, p.id, sizeof(o->id));
        }
        o->at[o->n % kOfProgram] = now;
        o->n++;
        if (o->n >= kOfProgram) {
            const uint64_t first = o->at[o->n % kOfProgram];    // of the last kOfProgram, this one included
            if (now - first < kWithin) o->out = true;
        }
        return o->out ? kProgramOut : q->n >= kOfProcess ? kProcessOut : kGoesOn;
    }
private:
    static uint64_t last(const One &x) { return x.n ? x.at[(x.n - 1) % kOfProgram] : 0; }
    static bool less(const One &a, const One &b) { return a.out != b.out ? !a.out : !a.n != !b.n ? !a.n : last(a) < last(b); }
};
#endif
