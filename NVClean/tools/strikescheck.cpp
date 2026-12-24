// strikescheck.cpp: host check of src/kext/strikes.h (build.sh runs it). SPDX-License-Identifier: MIT
#include "../src/kext/strikes.h"
#include <stdio.h>
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "strikescheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
static const uint64_t kS = 1000000000ull;
static Program prog(unsigned n, uint64_t process) { Program p = {}; memcpy(p.id, &n, sizeof(n)); p.process = process; return p; }
int main()
{
    typedef Strikes S;
    static S s;
    const Program a = prog(1, 10), a2 = prog(1, 11), a3 = prog(1, 12), a4 = prog(1, 13), b = prog(2, 20);
    // a process: twice is not three times; then it alone is out, a new one of the same program isn't
    CHECK(!s.out(a) && s.add(a, 1 * kS) == S::kGoesOn && s.add(a, 2 * kS) == S::kGoesOn && !s.out(a));
    CHECK(s.add(a, 3 * kS) == S::kProcessOut && s.out(a) && !s.out(a2) && !s.out(b));
    // the third process that goes that way takes the program with it, until the next start
    for (int i = 0; i < 2; i++) CHECK(s.add(a2, 60 * kS) == S::kGoesOn);
    CHECK(s.add(a2, 61 * kS) == S::kProcessOut && !s.out(a3));
    for (int i = 0; i < 2; i++) CHECK(s.add(a3, 100 * kS) == S::kGoesOn);
    CHECK(s.add(a3, 101 * kS) == S::kProgramOut && s.out(a3) && s.out(a4) && !s.out(b));

    // processes that end after one or two each: nine in all, not more
    for (int each = 1; each <= 2; each++) {
        static S t; t = S();
        int jobs = 0;
        for (uint64_t pid = 1; pid < 100; pid++) for (int k = 0; k < each; k++) { const Program p = prog(7, pid); if (!t.out(p)) { t.add(p, (uint64_t)++jobs * kS); } }
        CHECK(jobs == 9);
    }
    // a browser that meets a bad page now and then: three jobs an hour, for a week
    static S w;
    for (uint64_t h = 1; h < 168; h++) { const Program p = prog(3, h); CHECK(!w.out(p)); for (int k = 0; k < 3; k++) CHECK(w.add(p, h * 3600 * kS + k * kS) != S::kProgramOut); }
    // eight within the half hour and one after it
    static S e;
    for (uint64_t i = 0; i < 8; i++) CHECK(e.add(prog(4, 100 + i), kS) == S::kGoesOn);
    CHECK(e.add(prog(4, 200), kS + S::kWithin) == S::kGoesOn && e.add(prog(4, 201), kS + S::kWithin) == S::kGoesOn);

    // a flood of programs with one each does not bring back who is out
    for (unsigned i = 0; i < 1000; i++) CHECK(s.add(prog(100 + i, 1000 + i), (200 + i) * kS) == S::kGoesOn);
    CHECK(s.out(a4) && s.out(a) && !s.out(b));
    if (!fails) printf("strikescheck: ok\n");
    return fails != 0;
}
