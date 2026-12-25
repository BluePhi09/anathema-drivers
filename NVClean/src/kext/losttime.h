// losttime.h: an account, for each user, of the card's time that was lost to jobs the card had to break off.
//
// A job that does not let others onto the card is ended by the card's own limit (nvc_accel_time_limit). Each one costs everybody
// that limit, so a user whose programs do it again and again gets everybody a shorter one, for as long as the account is over
// kOver. Nobody is refused and no program is banned: a program that hangs once pays nothing. WindowServer has no account, and
// neither do faults of the card. Plain C++ without the kernel, under the caller's lock.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_LOSTTIME_H
#define NVCLEAN_LOSTTIME_H
#include <stdint.h>

struct LostTime {
    static constexpr uint64_t kMs = 1000000ull, kOver = 3000 * kMs, kMost = 5000 * kMs, kWearsOff = 30;   // a second in 30 s
    static constexpr int kUsers = 16;
    struct User { uint32_t uid; uint64_t lost, at; } u[kUsers] = {};    // lost 0: a free place

    static uint64_t left(const User &x, uint64_t now)
    {
        const uint64_t off = now > x.at ? (now - x.at) / kWearsOff : 0;
        return x.lost > off ? x.lost - off : 0;
    }
    void add(uint32_t uid, uint64_t ns, uint64_t now)
    {
        User *to = nullptr;
        for (User &x : u) if (x.lost && x.uid == uid) to = &x;
        if (!to) { to = &u[0]; for (User &x : u) if (left(x, now) < left(*to, now)) to = &x; to->lost = 0; }
        const uint64_t have = left(*to, now), sum = ns > kMost - have ? kMost : have + ns;
        *to = { uid, sum, now };
    }
    bool over(uint64_t now) const { for (const User &x : u) if (left(x, now) > kOver) return true; return false; }
};
#endif
