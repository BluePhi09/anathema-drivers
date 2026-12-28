// scancheck.cpp: host test of the display pipe's frame logic (src/kext/scanq.h), built and run by build.sh.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <initializer_list>
#include "../src/kext/scanq.h"
#include "../src/kext/scanflip.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "scancheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

int main()
{
    ScanQ<int> q = {};
    int f = 0, d = 0;
    uint64_t ds = 9;
    bool late;

    CHECK(!q.take(&f) && q.done(0, 0, &late) && !late);
    CHECK(q.put(10, 100, &d, &ds) == 1 && !ds && !q.done(1, 100, &late));
    CHECK(q.take(&f) && f == 10 && !q.done(1, 100, &late) && !q.take(&f));
    // a second one waits, a third replaces it: the second is done, the first still being copied
    CHECK(q.put(11, 200, &d, &ds) == 2 && !ds);
    CHECK(q.put(12, 300, &d, &ds) == 3 && ds == 2 && d == 11);
    CHECK(q.done(2, 300, &late) && !late && !q.done(1, 300, &late) && !q.done(3, 300, &late));
    CHECK(!q.take(&f));
    CHECK(q.finish() == 1 && q.done(1, 300, &late) && !late && !q.done(3, 300, &late));
    CHECK(q.take(&f) && f == 12 && q.finish() == 3 && q.done(3, 300, &late));
    // release: the waiting frame goes, the one being copied stays until it ends
    q.put(13, 400, &d, &ds); q.take(&f); q.put(14, 400, &d, &ds);
    CHECK(q.clear(&d) == 5 && d == 14 && q.done(5, 400, &late) && !q.done(4, 400, &late) && !q.clear(&d));
    // a copy or a wait that hangs is given up after the limit and not before
    CHECK(!q.done(4, 400 + kScanGiveUpNs - 1, &late) && !late);
    CHECK(q.done(4, 400 + kScanGiveUpNs, &late) && late);
    q.put(15, 1000, &d, &ds);
    CHECK(!q.done(6, 1000 + kScanGiveUpNs - 1, &late) && q.done(6, 1000 + kScanGiveUpNs, &late) && late);

    // late frames: asked about ten times is one, and the log gets the first ones each, later one a minute
    ScanLate l = {};
    int news = 0, said = 0;
    for (int i = 0; i < 10; i++) news += l.giveUp(7);
    CHECK(news == 1 && l.givenUp == 1 && l.giveUp(9) && !l.giveUp(8) && l.givenUp == 2);
    CHECK(!l.show(kScanGiveUpNs - 1) && l.show(kScanGiveUpNs) && l.show(3 * kScanGiveUpNs) && l.show(kScanGiveUpNs) && l.shown == 3 && l.worstNs == 3 * kScanGiveUpNs);
    l = {};
    for (uint64_t s = 1; s <= 1200; s++) if (l.giveUp(s)) said += l.say(s * 500000000ULL);
    CHECK(l.givenUp == 1200 && said >= 5 && said <= 5 + 10);     // ten minutes of a card that never keeps up: a line a minute, no line per frame

    // never past the end of the surface's memory
    CHECK(scan_rows(4, 3, 16, 48) == 3 && scan_rows(4, 3, 16, 47) == 2 && scan_rows(4, 3, 16, 15) == 0);
    CHECK(scan_rows(4, 3, 20, 56) == 3 && scan_rows(4, 3, 20, 55) == 2);
    CHECK(scan_rows(4, 3, 15, 999) == 0 && scan_rows(0, 3, 16, 999) == 0 && scan_rows(4, 0, 16, 999) == 0);
    CHECK(scan_rows(0xffffffffu, 2, 0xffffffffu, ~0ULL) == 0);

    // windows: every row once, in order, inside its window, and none larger than allowed unless one row is
    for (uint32_t stride : { 7680u, 10240u, 7684u, 4096u, 2000000u })
        for (uint64_t base : { 0ULL, 64ULL, 4095ULL, 70000ULL }) {
            const uint32_t px = stride / 4 - 1, rows = 1440;
            uint32_t y = 0, n;
            for (uint64_t start, len; y < rows; y += n) {
                const uint64_t off = base + (uint64_t)y * stride;
                n = scan_window(off, px, stride, rows - y, 1 << 20, &start, &len);
                CHECK(n && n <= rows - y && !(start & 4095) && start <= off && off - start < 4096);
                CHECK(off + (uint64_t)(n - 1) * stride + px * 4ULL == start + len && (len <= 1 << 20 || n == 1));
                CHECK(n == rows - y || len + stride > 1 << 20);
                if (!n) break;
            }
            CHECK(y == rows);
        }

    uint32_t in[2] = { 0x3ff00000u, 0x000ffc00u | 0x3ffu }, out[3] = { 0, 0, 7 };
    scan_line(out, in, 2, true);
    CHECK(out[0] == 0xffff0000u && out[1] == 0xff00ffffu && out[2] == 7);
    scan_line(out, in, 1, false);
    CHECK(out[0] == in[0] && out[1] == 0xff00ffffu);
    CHECK(scan_format('BGRA') && scan_format('BGRX') && scan_format(0) && scan_format('l10r') && scan_format('w30r'));
    CHECK(!scan_format('RGhA') && scan_ten('l10r') && !scan_ten('BGRA'));

    // flips: one late one holds them up for a rest, then they go on; not before the late one has happened, unless its
    // report is lost; soon again: longer rests, up to a limit; a quiet time: the short rest again
    const uint64_t ms = 1000000;
    ScanFlip v = {};
    bool forget;
    CHECK(!v.use(0, 0, &forget));
    v.on = true;
    CHECK(v.use(1, 0, &forget) && v.use(2, 1, &forget) && !forget);
    v.hold(1000 * ms, false);
    CHECK(v.late == 1 && !v.refused && !v.use(1000 * ms, 1, &forget) && !v.use(1249 * ms, 0, &forget));
    CHECK(!v.use(1250 * ms, 1, &forget) && !forget && !v.use(2999 * ms, 1, &forget));
    CHECK(v.use(1250 * ms, 0, &forget) && !forget && v.resumed == 1 && v.use(1251 * ms, 0, &forget));
    v.hold(2000 * ms, true);
    CHECK(v.refused == 1 && !v.use(2499 * ms, 0, &forget) && !v.use(3999 * ms, 1, &forget));
    CHECK(v.use(4000 * ms, 1, &forget) && forget && v.lost == 1 && v.resumed == 2 && v.use(4001 * ms, 0, &forget) && !forget);
    uint64_t at = 4001 * ms;
    for (int k = 0; k < 20; k++) { v.hold(at, false); at += v.rest; CHECK(v.rest <= kFlipRestMaxNs && v.use(at, 0, &forget)); at += ms; }
    CHECK(v.rest == kFlipRestMaxNs);
    v.hold(at + kFlipSoonNs, false);
    CHECK(v.rest == kFlipRestNs);
    CHECK(!v.use(at + 2 * kFlipSoonNs, -1, &forget) && !v.on);

    if (!fails) puts("scancheck: ok");
    return fails != 0;
}
