// host test for v3d_checks.h (test.sh)
#include "v3d_checks.h"
#include <stdio.h>
#include <string.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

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
	// where a frame is in a blob: 32 bits
	uint32_t at = 7;
	CHECK(blobOffset(0x3000, 0x1000, 0x2000, 0x2000, &at) && at == 0x1000);
	CHECK(!blobOffset(0x3000, 0x1001, 0x2000, 0x2000, &at) && !blobOffset(0x1000, 0x1000, 0x2000, 0x2000, &at));
	CHECK(!blobOffset(0x3000, ~0ull, 0x2000, 0x2000, &at));
	CHECK(blobOffset(0xffffffffull, 1, 0, 1ull << 33, &at) && at == 0xffffffffu);
	CHECK(!blobOffset(1ull << 32, 0x1000, 0, 1ull << 33, &at));
	// two outputs made an entry for the same empty place at the same time
	struct { const void *surface; } t[3] = {};
	CHECK(placeFor(t, 3, 1) == 1);
	t[1].surface = &t;
	CHECK(placeFor(t, 3, 1) == 0);
	t[0].surface = t[2].surface = &t;
	CHECK(placeFor(t, 3, 1) == 3);
	// an hour with a resource the device never answers for: under a minute of it waiting
	uint32_t waited = 0, pause = 0;
	for (uint32_t now = 0; now < 3600; now += 2 + pause) { waited += 2; pause = askAgainIn(pause, false); }
	CHECK(waited < 60 && askAgainIn(pause, true) == 2 && askAgainIn(1024, false) == 1024);
	// closed by its program and by the device's end at the same time: both return after the work is done, which is done once
	std::mutex m;
	std::condition_variable cv;
	VCloseGate gate = {};
	int closes = 0, early = 0;
	bool through = false;
	auto closer = [&] {
		std::unique_lock<std::mutex> l(m);
		closeOnce(&gate, [&] { cv.wait(l); }, [&] {
			closes++;
			l.unlock();
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			l.lock();
			through = true;
		}, [&] { cv.notify_all(); });
		if (!through) early++;
	};
	std::thread one(closer), two(closer);
	one.join();
	two.join();
	CHECK(closes == 1 && early == 0);
	// a program that has a line logged 10000 times in 5 s
	uint64_t used = 0, t0 = 7000000000ull;
	int lines = 0;
	for (int i = 0; i < 10000; i++) lines += progMayLog(&used, t0 + i * 500000ull);
	CHECK(lines >= 200 && lines <= 205);
	CHECK(!progMayLog(&used, t0 + 5000000000ull) || !progMayLog(&used, t0 + 5000000000ull));
	CHECK(progMayLog(&used, t0 + 7000000000ull));
	// and what it can cause goes through that
	FILE *f = fopen("virtgpu3d.cpp", "r");
	char line[512];
	int braked = 0, open = 0;
	while (f && fgets(line, sizeof line, f)) {
		braked += strstr(line, "PROG_LOG(\"virtgpu: ") != nullptr;
		open += strstr(line, " FB_LOG(\"virtgpu: context %u") || strstr(line, "\tFB_LOG(\"virtgpu: context %u");
	}
	if (f) fclose(f);
	CHECK(f && braked >= 6 && !open);
	puts(bad ? "3d checks: FAILED" : "3d checks: ok");
	return bad != 0;
}
