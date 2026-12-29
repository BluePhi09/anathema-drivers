/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "../btwatch.h"
static int bad, n;
#define CHECK(x) do { n++; if (!(x)) { printf("test_watch.c:%d: %s\n", __LINE__, #x); bad = 1; } } while (0)

static struct btwatch w;
static uint64_t now, born;
static int pid, restarts, used, unused;
/* `s` seconds, one look each; a service that is ended comes back 2 s later under a new pid; `takes`: it opens the adapter then */
static bool open_, other, asleep, takes, off;
static int asked;
static void run(int s)
{
	for (; s > 0; s--, now += 1000) {
		if (!pid && now >= born) {
			static int next = 500;
			pid = next++;
			open_ = takes;
		}
		switch (btwatch_look(&w, now, open_, other, asleep, pid, pid ? now - born : 0)) {
		case BTWATCH_ASK:
			asked++;
			if (btwatch_may(&w, now, !off))
				restarts++, pid = 0, born = now + 2000;
			break;
		case BTWATCH_USED: used++; break;
		case BTWATCH_UNUSED: unused++; break;
		case BTWATCH_WAIT: break;
		}
	}
}
static void plug(bool opened) { open_ = opened; restarts = used = unused = asked = 0; btwatch_new(&w); }

int main(void)
{
	now = 1000000; pid = 390; born = 0; takes = true;
	/* opened as it should be: nothing */
	plug(true); run(300); CHECK(!restarts && used == 1 && !unused);
	/* opened after 4 s */
	plug(false); run(4); open_ = true; run(300); CHECK(!restarts && used == 1);
	/* came back to an idle service: once, within 6 s, and it is used */
	plug(false); run(5); CHECK(!restarts); run(1); CHECK(restarts == 1); run(300); CHECK(restarts == 1 && used == 1 && !unused && !w.tries);
	/* the same twenty times with a minute between: each time */
	for (int i = 0; i < 20; i++) { plug(false); run(60); CHECK(restarts == 1 && used == 1); }
	/* the service is still starting: not before it is 30 s old */
	pid = 77; born = now; plug(false); run(30); CHECK(!restarts); run(2); CHECK(restarts == 1); run(100);
	/* no service at all, for as long as it takes; then it has its 30 s */
	plug(false); takes = false; pid = 0; born = now + 900000; run(929); CHECK(!restarts); takes = true; run(3); CHECK(restarts == 1); run(60); CHECK(used == 1);
	/* the service ended by itself meanwhile: the new one has its time */
	plug(false); run(3); pid = 78; born = now - 100000; run(5); CHECK(!restarts); run(1); CHECK(restarts == 1); run(100);
	/* it works with another adapter: never, and 5 s after that one went */
	plug(false); other = true; run(3000); CHECK(!restarts); other = false; run(5); CHECK(!restarts); run(1); CHECK(restarts == 1); run(100);
	/* in a sleep never; after it from the beginning */
	plug(false); run(4); asleep = true; run(600); CHECK(!restarts); asleep = false; run(5); CHECK(!restarts); run(1); CHECK(restarts == 1); run(100);
	/* a wake with the adapter given anew after `g` s: a service that takes it 1 to 7 s later is left alone (seen: 5.4 at most) ... */
	for (int g = 0; g < 29; g++) for (int t = 1; t <= 7; t++) {
		uint64_t up = now;
		for (int s = 0; s < g + 60; s++) {
			if (s == g) plug(false);
			if (s == g + t) open_ = true;
			asleep = !btwatch_calm(now, up, up + (uint64_t)g * 1000);
			if (s >= g) run(1); else now += 1000;
		}
		CHECK(!restarts && used == 1);
	}
	/* ... and one that never does is ended within 15 s: "On" and dead no longer than that */
	for (int g = 0; g < 29; g++) {
		uint64_t up = now;
		plug(false); now += (uint64_t)g * 1000;
		uint64_t came = now;
		while (!restarts && now - came < 60000) { asleep = !btwatch_calm(now, up, came); run(1); }
		CHECK(restarts == 1 && now - came >= 12000 && now - came <= 15000);
		run(100); CHECK(restarts == 1 && used == 1);
	}
	CHECK(btwatch_calm(5, 0, 5) && !btwatch_calm(107999, 100000, 1) && btwatch_calm(108000, 100000, 1) && btwatch_calm(140000, 100000, 139000));
	asleep = false;
	/* never used: one try for one adapter, said once */
	plug(false); takes = false; run(5000); CHECK(restarts == 1 && !used && unused == 1 && w.tries == 1);
	/* loose contact, plugged in again every 40 s: two more, then one in ten minutes */
	int all = 0;
	for (int i = 0; i < 90; i++) { plug(false); run(40); all += restarts; }
	CHECK(all >= 2 + 4 && all <= 2 + 6);
	/* and as before once one was used */
	now += BTWATCH_REST_MS; takes = true; plug(false); run(60); CHECK(restarts == 1 && used == 1 && !w.tries);
	plug(false); run(60); CHECK(restarts == 1);
	/* switched off: never, for an hour, and seldom asked */
	plug(false); off = true; run(3600); CHECK(!restarts && !used && !unused && asked >= 100 && asked <= 125);
	/* switched on, the service opens it 11 s later: left alone, whenever it was looked at last */
	for (int i = 0; i < 35; i++) { plug(false); off = true; run(100 + i); off = false; run(11); CHECK(!restarts); open_ = true; run(100); CHECK(!restarts && used == 1); }
	/* ... and doesn't: within a good minute after all, once */
	for (int i = 0; i < 35; i++) { plug(false); off = true; run(100 + i); off = false; run(29); CHECK(!restarts); run(40); CHECK(restarts == 1); run(100); CHECK(restarts == 1 && used == 1); }
	/* off and on and off again between two looks at the switch */
	plug(false); off = true; run(40); off = false; run(25); off = true; run(600); CHECK(!restarts); off = false; run(100); CHECK(restarts == 1);
	/* the next adapter starts anew: 5 s */
	plug(false); run(6); CHECK(restarts == 1); run(60);
	printf("watch: %d checks%s\n", n, bad ? ", FAILED" : "");
	return bad;
}
