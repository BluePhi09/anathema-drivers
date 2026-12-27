/*
 * The MediaTek driver's own source on kit.h: the pairwise key changes, or the link ends, while the card (mt76card.h) holds
 * frames, and some of the card's reports that a frame is done get lost.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "mt76card.h"

typedef std::function<bool(const Held &, bool)> Lose;
enum { NO, YES, MAYBE };        /* can the driver know that the frames are gone? */
static void run(const char *name, Lose lose, unsigned frames, uint32_t us, int key, int leave, uint64_t most, bool load = true)
{
	const uint8_t k[16] = { 1 };
	uint64_t worst = 0;
	{       /* 30 new keys, more frames offered all the time */
		Card c; c.usPerFrame = us; c.lose = lose; c.load = load;
		int failed = 0;
		for (int i = 0; i < 30 && !failed; i++) {
			c.b->txMeter.limit = c.b->txMeter.most;           /* (the queue as long as it can get) */
			c.offer(frames);
			uint64_t t = c.ms([&] { failed = c.b->changePairwise(k, 16); });
			if (t > worst) worst = t;
			for (int j = 0; j < 40 && !failed; j++) IOSleep(1);
		}
		T(key == MAYBE || (key == YES) == !failed, "a new key %s", failed ? "refused" : "taken without proof that the frames are gone");
		T(!c.wrongKey && !c.early, "%lu frames in the card when their key went, %lu buffers taken back early", c.wrongKey, c.early);
		T(key != YES || c.sent >= 30 * frames, "only %lu frames sent", c.sent);
		printf("%-34s key: %5lu sent, %4lu reports lost, %3lu empty frames, longest %4llu ms", name, c.sent, c.lost, c.nulls, (unsigned long long)worst);
	}
	T(worst <= most, "a key took %llu ms", (unsigned long long)worst);
	worst = 0; unsigned anew = 0;
	for (int i = 0; i < 60; i++) {  /* leaving */
		Card c; c.usPerFrame = us; c.lose = lose; c.load = load;
		c.offer(frames); if (i & 1) IOSleep(1);
		uint64_t t = c.ms([&] { c.b->doDisconnect(3, i & 2); });
		if (t > worst) worst = t;
		anew += (c.b->events & EV_FW_ERROR) != 0;
		T(!c.wrongKey && !c.early, "leaving: %lu frames in the card, %lu buffers early", c.wrongKey, c.early);
		T(c.b->linkState == kLinkDown, "still up");
	}
	T(leave == MAYBE || anew == (leave == YES ? 0 : 60), "started anew %u times of 60", anew);
	printf(" | leaving: longest %4llu ms, card started anew %u of 60\n", (unsigned long long)worst, anew);
	T(worst <= (leave == YES ? 600 : 2100), "leaving took %llu ms", (unsigned long long)worst);
}

int main()
{
	kitQuiet = !getenv("LOUD");
	run("nothing lost", [](const Held &, bool) { return false; }, 200, 200, YES, YES, 100);
	run("one report", [](const Held &h, bool) { return h.nth == 50; }, 200, 200, YES, YES, 400);
	run("the last report of a full queue", [](const Held &h, bool last) { return last && !h.null; }, 200, 200, YES, YES, 400);
	run("three reports in ten", [](const Held &h, bool) { return !h.null && rand() % 10 < 3; }, 200, 200, YES, YES, 400);
	run("half of all, empty ones as well", [](const Held &, bool) { return rand() & 1; }, 200, 200, MAYBE, MAYBE, 2510);
	run("all but the empty frames", [](const Held &h, bool) { return !h.null; }, 200, 200, YES, YES, 400, false);
	run("all", [](const Held &, bool) { return true; }, 60, 200, NO, NO, 1010);
	run("a full queue, 5 ms a frame", [](const Held &, bool) { return false; }, 256, 5000, YES, NO, 1500);
	run("256 frames at once, 30 ms each", [](const Held &, bool) { return false; }, 256, 30000, NO, NO, 2510);
	{       /* the same link, but the frames come as they do in life: the queue never gets longer than the wait for a new key */
		const char *name = "a slow link, sending all the time"; Card c; uint8_t key[16] = {}; uint64_t worst = 0;
		c.usPerFrame = 30000; c.load = true; c.b->txMeter.limit = 64;
		for (int i = 0; i < 20; i++) {
			for (int j = 0; j < 3000; j++) IOSleep(1);
			key[0] = (uint8_t)(i + 1); int r = 0;
			uint64_t t = c.ms([&] { r = c.b->changePairwise(key, 16); });
			T(!r && !c.wrongKey && !c.early, "a new key refused, %lu, %lu", c.wrongKey, c.early);
			if (t > worst) worst = t;
		}
		T(c.sent > 1900, "only %lu sent", c.sent);
		T(worst < 1100, "a new key took %llu ms", (unsigned long long)worst);
		printf("%s: %lu sent, a new key takes %llu ms at most\n", name, c.sent, (unsigned long long)worst);
	}
	run("5 frames, 90 ms each", [](const Held &, bool) { return false; }, 5, 90000, YES, YES, 700, false);
	{       /* a card that sends nothing: no proof, whatever is sent after it */
		const char *name = "stuck"; Card c; const uint8_t key[16] = {};
		c.offer(20); c.stuck = true;
		T(c.b->changePairwise(key, 16) != 0, "a new key under waiting frames");
		T(!c.wrongKey && !c.early, "%lu, %lu", c.wrongKey, c.early);
	}
	for (uint32_t ms : { 80, 400, 900 }) {  /* a frame that later ones have overtaken, and still in the card */
		const char *name = "overtaken"; Card c; const uint8_t key[16] = { 2 };
		c.hold = [n = 0](const Held &h) mutable { return h.nth == 10 && !n++; }; c.lateMs = ms;
		c.offer(60);
		uint64_t t = c.ms([&] { T(c.b->changePairwise(key, 16) == 0, "%u ms: a new key refused", ms); });
		T(c.overtaken && !c.wrongKey && !c.early, "%u ms: overtaken by %lu; %lu in the card when their key went, %lu buffers early", ms, c.overtaken, c.wrongKey, c.early);
		T(t >= ms && t < ms + 300, "%u ms: took %llu", ms, (unsigned long long)t);
	}
	{       /* the watchdog took a frame back that the card still has: the next key waits for the card's word */
		const char *name = "taken back before"; Card c; const uint8_t key[16] = { 3 };
		c.hold = [n = 0](const Held &h) mutable { return h.nth == 10 && !n++; }; c.lateMs = 3000;
		c.offer(60);
		for (int i = 0; i < 2400; i++) IOSleep(1);
		c.b->checkTx();
		T(c.b->tokenFreeN == kTokens, "the watchdog left it");
		T(c.b->changePairwise(key, 16) == 0 && !c.wrongKey, "%lu frames in the card when their key went", c.wrongKey);
	}
	for (int lost = 0; lost < 2; lost++) {  /* registers that say nothing: no harm while no report is missing, no key when one is */
		const char *name = "no word from the chip"; Card c; const uint8_t key[16] = { 4 };
		c.deadRegs = true; if (lost) c.lose = [](const Held &h, bool) { return h.nth == 10; };
		c.offer(60);
		T((c.b->changePairwise(key, 16) != 0) == (lost == 1), "%d reports lost", lost);
		T(!c.wrongKey && !c.early, "%lu, %lu", c.wrongKey, c.early);
	}
	printf(bad ? "%d FAILED\n" : "test_lost: ok\n", bad);
	return bad != 0;
}
