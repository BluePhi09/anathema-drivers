// cutaddrcheck.cpp: host check of src/kext/cutaddr.h (build.sh runs it): whose boot screen is it with two graphics cards?
// SPDX-License-Identifier: MIT
#include <cstdio>
#include "../src/kext/cutaddr.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "cutaddrcheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

int main()
{
    const uint64_t M = 1 << 20, bar1 = 0x60c0000000ULL;
    const AddrRange intel[] = { { 0xb0000000, 16 * M }, { 0xc0000000, 256 * M } };
    // one card: the platform's address was cut, the card gets its picture
    CHECK(cutAddress(0xc0000000, bar1, 256 * M, nullptr, 0) == bar1);
    CHECK(cutAddress(0xc0123000, bar1, 256 * M, nullptr, 0) == bar1 + 0x123000);
    // a laptop: the same number, but it is the processor graphics' own BAR
    CHECK(cutAddress(0xc0000000, bar1, 256 * M, intel, 2) == 0);
    CHECK(cutAddress(0xc0123000, bar1, 256 * M, intel, 2) == 0);
    // another card elsewhere does not matter
    CHECK(cutAddress(0xc0000000, bar1, 256 * M, intel, 1) == bar1);
    CHECK(cutAddress(0xc0000000, bar1, 256 * M, (const AddrRange[]){ { 0xd0000000, 256 * M } }, 1) == bar1);
    // a whole address, a BAR below 4 GiB, an address past the BAR
    CHECK(cutAddress(0x40c0000000ULL, bar1, 256 * M, nullptr, 0) == 0);
    CHECK(cutAddress(0xc0000000, 0xc0000000, 256 * M, nullptr, 0) == 0);
    CHECK(cutAddress(0xd0000000, bar1, 256 * M, nullptr, 0) == 0);
    CHECK(cutAddress(0xbffff000, bar1, 256 * M, nullptr, 0) == 0);
    if (!fails) printf("cutaddrcheck: ok\n");
    return fails != 0;
}
