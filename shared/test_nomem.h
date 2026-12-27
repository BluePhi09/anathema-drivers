/* No memory (fault case 8), one way for all drivers: everything a driver asks for is refused once, one after the other,
 * and then again with nothing after it granted either. A driver's test (shared/tests/nomem_NAME.cpp) says how one round
 * goes and what has to hold at its end; that nothing is left behind is looked at here. Run: shared/tests/nomem.sh */
#pragma once
#define TEST_NOMEM
#include "test_iokit.h"

static int bad, place;                                  // place 0: a round with all the memory
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("  place %d%s: ", place, failOn ? " and all later" : ""); printf(__VA_ARGS__); printf("  [%s:%d, last words: %s]\n", __FILE__, __LINE__, lastLog); } } while (0)

/* round(false) with everything there, then round(true) for each place. The refusals count from `asked = 0` on, which the
 * round sets itself if a part of it is not the driver's. */
static int everyPlace(const char *what, const std::function<void(bool)> &round) {
    int places = 0; const int badBefore = bad;
    for (int all = 0; all < 2; all++) for (place = 0;; place++) {
        const int o = objects, l = locks, b = blocks;
        asked = 0; failAt = place; failOn = all; logLines = 0; lastLog[0] = 0;
        if (loud) printf("-- %s, place %d%s\n", what, place, all ? " and all later" : "");
        round(place > 0);
        const bool past = place && asked < place;
        failAt = 0;
        CHECK(objects == o && locks == l && blocks == b, "%s: %d objects, %d locks, %d blocks of memory left", what, objects - o, locks - l, blocks - b);
        if (past) break;
        places += place && !all;
    }
    failOn = false;
    CHECK(places > 0, "%s asks for nothing: no test", what);
    printf("%s: %d places, each alone and with all later ones: %s\n", what, places, bad == badBefore ? "ok" : "FAILED");
    return places;
}
