// strikescheck.cpp: host check of src/kext/strikes.h (build.sh runs it). SPDX-License-Identifier: MIT
#include "../src/kext/strikes.h"
#include <stdio.h>
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "strikescheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
static Program prog(unsigned n) { Program p = {}; memcpy(p.id, &n, sizeof(n)); return p; }
int main()
{
    Strikes s;
    const Program a = prog(1), b = prog(2);
    CHECK(!s.out(a) && s.add(a, 1) == 1 && s.add(a, 2) == 2 && !s.out(a));      // twice is not three times
    CHECK(s.add(a, 3) == 3 && s.out(a) && s.add(a, 4) == 3);
    CHECK(!s.out(b) && s.of(b) == 0);                                           // nobody else is
    // a flood of programs with one each does not bring it back, nor does it make room for ever more
    for (unsigned i = 0; i < 1000; i++) CHECK(s.add(prog(100 + i), 10 + i) == 1);
    CHECK(s.out(a) && !s.out(b));
    // all places taken by programs that are out: the oldest goes, the newest stays
    Strikes f;
    for (unsigned i = 0; i < 65; i++) for (int k = 0; k < 3; k++) f.add(prog(i), i);
    CHECK(f.out(prog(64)) && !f.out(prog(0)) && f.out(prog(1)));
    if (!fails) printf("strikescheck: ok\n");
    return fails != 0;
}
