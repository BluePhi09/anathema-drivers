// c++ -std=c++17 -Wall -o /tmp/t tests/ranges_test.cpp && /tmp/t
#include "../ranges.h"
#include <cassert>
#include <cstdio>
#include <vector>

using Ranges = std::vector<AnRange>;
static const uint64_t MB = 1 << 20;

static Ranges cut(AnRange w, Ranges taken, uint64_t gap) {
    AnRange out[16];
    unsigned n = anFreeRanges(w, taken.data(), taken.size(), gap, out, 16);
    assert(n <= 16);
    return Ranges(out, out + n);
}
static Ranges usable(AnRange w, Ranges taken, uint64_t gap, Ranges assigned, unsigned max = 16, bool useList = true) {
    Ranges out(max + 1, AnRange{0xdead, 0xdead});
    unsigned n = anUsableRanges(w, useList, taken.data(), taken.size(), gap, assigned.data(), assigned.size(), out.data(), max);
    assert(n <= max && out[max].start == 0xdead);       // nothing written past the end
    return Ranges(out.begin(), out.begin() + n);
}
static void is(const Ranges &got, const Ranges &want) {
    bool same = got.size() == want.size();
    for (size_t i = 0; same && i < got.size(); i++) same = got[i].start == want[i].start && got[i].end == want[i].end;
    if (!same) for (auto r : got) printf("got %llx-%llx\n", (unsigned long long)r.start, (unsigned long long)r.end);
    assert(same);
}

// a 400 series desktop chipset: the window 0xFC800000-0xFE7FFFFF, its registers as PNP0C02 devices list them, out of
// order; the gaps are the GPIO blocks, the power management controller and the flash controller, listed by nobody
static const AnRange chipsetWindow = {0xfc800000, 0xfe7fffff};
static const Ranges chipset = {{0xfe200000, 0xfe7fffff}, {0xfd000000, 0xfd69ffff}, {0xfd6c0000, 0xfd6cffff},
                               {0xfd6f0000, 0xfdffffff}, {0xfe038000, 0xfe038fff}, {0xfed10000, 0xfed17fff},
                               {0xe0000000, 0xefffffff}};

static void freeRanges() {
    is(cut(chipsetWindow, chipset, 16 * MB), {{0xfc800000, 0xfcffffff}});
    // the main window next to it is whole
    is(cut({0x90000000, 0xdfffffff}, chipset, 16 * MB), {{0x90000000, 0xdfffffff}});
    // QEMU's q35: the configuration space in the middle of one window, with much room on both sides
    is(cut({0x80000000, 0xfebfffff}, {{0xb0000000, 0xbfffffff}}, 16 * MB), {{0x80000000, 0xafffffff}, {0xc0000000, 0xfebfffff}});
    // a large gap between two taken ranges stays
    is(cut({0x1000, 0xffff}, {{0x1800, 0x18fe}, {0x4000, 0x40ff}}, 0x1000), {{0x1000, 0x17ff}, {0x18ff, 0x3fff}, {0x4100, 0xffff}});
    is(cut({0x1000, 0xffff}, {{0x1800, 0x18fe}, {0x2000, 0x20fe}}, 0x1000), {{0x1000, 0x17ff}, {0x20ff, 0xffff}});
    // nothing taken, all taken, taken twice, nonsense
    is(cut({1, 5}, {}, 1), {{1, 5}});
    is(cut({1, 5}, {{0, 9}}, 1), {});
    is(cut({0, 99}, {{10, 50}, {20, 30}, {40, 60}}, 1), {{0, 9}, {61, 99}});
    is(cut({0, 99}, {{50, 40}}, 1), {{0, 99}});
    is(cut({0, UINT64_MAX}, {{UINT64_MAX - 1, UINT64_MAX}}, 1), {{0, UINT64_MAX - 2}});
}

static void assignedStays() {
    // the board's case: no device on the chipset's registers, nothing changes
    is(usable(chipsetWindow, chipset, 16 * MB, {{0x90000000, 0x9fffffff}}), {{0xfc800000, 0xfcffffff}});
    // the flash controller in a gap nobody lists, 4 KB: that and no more
    is(usable(chipsetWindow, chipset, 16 * MB, {{0xfe010000, 0xfe010fff}}), {{0xfc800000, 0xfcffffff}, {0xfe010000, 0xfe010fff}});
    // the chipset's private register block as a visible PCI function: 16 MB at 0xFD000000, joined with the room below it
    is(usable(chipsetWindow, chipset, 16 * MB, {{0xfd000000, 0xfdffffff}}), {{0xfc800000, 0xfdffffff}});
    const AnRange w = {0x1000, 0x9fff};
    const Ranges taken = {{0x4000, 0x5fff}};
    is(usable(w, taken, 1, {{0x4800, 0x4fff}}), {{0x1000, 0x3fff}, {0x4800, 0x4fff}, {0x6000, 0x9fff}});     // inside a taken range
    is(usable(w, taken, 1, {{0x3800, 0x47ff}}), {{0x1000, 0x47ff}, {0x6000, 0x9fff}});                      // across its start
    is(usable(w, taken, 1, {{0x5800, 0x67ff}}), {{0x1000, 0x3fff}, {0x5800, 0x9fff}});                      // across its end
    is(usable(w, taken, 1, {{0x3000, 0x6fff}}), {{0x1000, 0x9fff}});                                        // around it
    is(usable(w, taken, 1, {{0x4000, 0x5fff}}), {{0x1000, 0x9fff}});                                        // the same
    is(usable(w, taken, 1, {{0x5000, 0x57ff}, {0x4800, 0x4fff}}), {{0x1000, 0x3fff}, {0x4800, 0x57ff}, {0x6000, 0x9fff}});  // two that touch
    is(usable(w, taken, 1, {{0x4800, 0x57ff}, {0x4900, 0x49ff}}), {{0x1000, 0x3fff}, {0x4800, 0x57ff}, {0x6000, 0x9fff}});  // one in another
    // in a gap that is too small to be given out
    is(usable(w, {{0x4000, 0x4fff}, {0x5800, 0x5fff}}, 0x1000, {{0x5000, 0x50ff}}), {{0x1000, 0x3fff}, {0x5000, 0x50ff}, {0x6000, 0x9fff}});
    // reaches out of the window, lies outside, nonsense
    is(usable(w, {{0x1000, 0x1fff}, {0x9000, 0x9fff}}, 1, {{0x800, 0x17ff}, {0x9800, 0xa7ff}, {0xb000, 0xbfff}, {0x1c00, 0x1bff}}),
       {{0x1000, 0x17ff}, {0x2000, 0x8fff}, {0x9800, 0x9fff}});
    is(usable({0, UINT64_MAX}, {{0x1000, UINT64_MAX}}, 1, {{UINT64_MAX - 0xfff, UINT64_MAX}}), {{0, 0xfff}, {UINT64_MAX - 0xfff, UINT64_MAX}});
    // all of it taken: what is in use is left
    is(usable(w, {{0, 0xffff}}, 1, {{0x2000, 0x2fff}}), {{0x2000, 0x2fff}});
    is(usable(w, {{0, 0xffff}}, 1, {}), {});
    is(usable(w, {}, 1, {{0x2000, 0x2fff}}), {w});
}

static void moreThanFits() {
    const AnRange w = {0x1000, 0xfffff};
    Ranges taken, assigned;
    for (uint64_t a = 0x2000; a < 0x42000; a += 0x2000) taken.push_back({a, a + 0xfff});     // 32 taken, 33 free pieces
    assert(usable(w, taken, 1, {}, 33).size() == 33);
    is(usable(w, taken, 1, {}, 32), {w});
    // the free pieces fit, the assigned ones do not: not one of them is left out
    for (uint64_t a = 0x2000; a < 0x42000; a += 0x2000) assigned.push_back({a + 0x100, a + 0x1ff});
    is(usable(w, taken, 1, assigned, 40), {w});
    is(usable(w, taken, 1, assigned, 64), {w});
    assert(usable(w, taken, 1, assigned, 65).size() == 65);
}

static void listThatSaysNothing() {
    // all windows listed: no room between 1 MB and 4 GB. The VGA window below and one above 4 GB do not count
    const AnRange vga = {0xa0000, 0xbffff}, high = {0x4000000000, 0x7fffffffff}, low = {0x90000000, 0xfe7fffff};
    const uint64_t lowest = MB, highest = 0xffffffff;
    AnRange f[3] = {vga, high, low};
    assert(!anListLeavesRoom(f, 0, lowest, highest));
    assert(!anListLeavesRoom(f, 2, lowest, highest));
    assert(anListLeavesRoom(f, 3, lowest, highest));
    is(usable(low, {{0, 0xffffffff}}, 16 * MB, {{0x90000000, 0x90ffffff}}, 16, false), {low});
}

static void sizes() {
    assert(anFurthestEnd(0xfe010000) == 0xfe01ffff && anFurthestEnd(0xc0000000) == 0xffffffff && anFurthestEnd(0x6040) == 0x607f);
    assert(anInside({4, 7}, (const AnRange[]){{0, 3}, {4, 8}}, 2) && !anInside({3, 4}, (const AnRange[]){{0, 3}, {4, 8}}, 2));
    assert(anBarSize(0xfe010000, 0xfffff000, false, false) == 0x1000);
    assert(anBarSize(0xfd000000, 0xffffffffff000004, false, true) == 16 * MB);
    assert(anBarSize(0x4000000000, 0xffffffc00000000c, false, true) == 256ULL << 30);
    assert(anBarSize(0x90000000, 0xfc000008, false, false) == 64 * MB);
    assert(anBarSize(0x6040, 0xffffffe1, true, false) == 0x20 && anBarSize(0x6040, 0xffe1, true, false) == 0x20);
    // does not take the write; reads nothing; not a size
    assert(!anBarSize(0xfe010000, 0xfe010000, false, false) && !anBarSize(0xe000, 0xe001, true, false));
    assert(!anBarSize(0xfd000000, 0xfd000004, false, true));
    assert(!anBarSize(0xfe010000, 0, false, false) && !anBarSize(0xfe010000, 0xfffef000, false, false));
    assert(!anBarSize(0xfe011000, 0xffffe000, false, false));     // not at a multiple of its size
}

int main() {
    freeRanges();
    assignedStays();
    moreThanFits();
    listThatSaysNothing();
    sizes();
    puts("ranges: ok");
}
