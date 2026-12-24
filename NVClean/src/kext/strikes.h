// strikes.h: programs whose jobs had to be ended because they kept the card from everybody else.
//
// One such job is a mistake, and the program goes on with a new connection. After kMost of them the program gets no new connection
// until the next start; the ones it has stay. A program is its code (the hash its signature is known by, or the file it was started
// from when it has none), whoever runs it: starting it again changes nothing, and other programs of the same user are not
// touched. Plain C++ without the kernel, under the caller's lock.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_STRIKES_H
#define NVCLEAN_STRIKES_H
#include <stdint.h>
#include <string.h>

struct Program {
    uint8_t id[20];
    bool operator==(const Program &o) const { return !memcmp(id, o.id, sizeof(id)); }
};

struct Strikes {
    static constexpr uint32_t kMost = 3;
    static constexpr int kPrograms = 64;
    struct One { Program p; uint32_t n; uint64_t at; } one[kPrograms] = {};     // n 0: a free place

    uint32_t of(const Program &p) const { for (const One &x : one) if (x.n && x.p == p) return x.n; return 0; }
    bool out(const Program &p) const { return of(p) >= kMost; }
    // The number it has now. A full table gives up the one with the fewest, the oldest of those: never one that is out while another isn't.
    uint32_t add(const Program &p, uint64_t now)
    {
        One *to = nullptr;
        for (One &x : one) if (x.n && x.p == p) to = &x;
        if (!to) {
            to = &one[0];
            for (One &x : one) if (x.n < to->n || (x.n == to->n && x.at < to->at)) to = &x;
            *to = { p, 0, now };
        }
        to->at = now;
        if (to->n < kMost) to->n++;
        return to->n;
    }
};
#endif
