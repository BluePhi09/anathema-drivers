// host test for v3d_checks.h (test.sh)
#include "v3d_checks.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } } while (0)

int main()
{
	// a device with four capsets, the second refused
	uint32_t got[16] = {}, asked = 0;
	CHECK(askCapsets(4, 16, [&](uint32_t i, uint32_t k) { asked++; if (i == 1) return 0; got[k] = i + 1; return 1; }) == 3);
	CHECK(asked == 4 && got[0] == 1 && got[1] == 3 && got[2] == 4);
	// the device is gone: all ones, and no answer; one that says it has 4 thousand million and refuses each
	asked = 0;
	CHECK(askCapsets(~0u, 16, [&](uint32_t, uint32_t) { return ++asked > 1000 ? 1 : -1; }) == 0 && asked == 1);
	asked = 0;
	CHECK(askCapsets(~0u, 16, [&](uint32_t, uint32_t) { return ++asked > 1000 ? 1 : 0; }) == 0 && asked == CAPSETS_ASKED);
	CHECK(askCapsets(~0u, 16, [&](uint32_t, uint32_t k) { CHECK(k < 16); return 1; }) == 16);
	CHECK(askCapsets(0, 16, [&](uint32_t, uint32_t) { return 1; }) == 0);
	// a range goes back only when neither the host nor a program can still have it
	CHECK(rangeNext(false, false) == RANGE_FREE && rangeNext(false, true) == RANGE_WAITS);
	CHECK(rangeNext(true, false) == RANGE_LOST && rangeNext(true, true) == RANGE_LOST);
	puts(bad ? "3d checks: FAILED" : "3d checks: ok");
	return bad != 0;
}
