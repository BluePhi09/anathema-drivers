// host test of virtio_awake.h: when a virtio GPU keeps the machine from sleeping. c++ -std=gnu++17 awake_test.cpp
#include "virtio_awake.h"
#include <stdio.h>
#include <stdlib.h>

struct Kernel {
	bool on = false, refuses = false; int calls = 0, lines = 0;
	bool prevent(bool want) { calls++; if (refuses) return false; on = want; return true; }
	void say() { lines++; }
};
static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

int main()
{
	{       // no 3D: the machine may sleep, and nobody was asked anything
		Kernel k; AwakeHold h = {};
		awakeSettle(k, h, false);
		CHECK(!k.on && !k.calls && !k.lines);
	}
	{       // the state would be lost: awake from the first context to the last, one line in all
		Kernel k; AwakeHold h = {};
		awakeTake(k, h, false); CHECK(k.on && k.lines == 1);
		awakeTake(k, h, false); CHECK(k.on && k.calls == 1);
		awakeDrop(k, h, false); CHECK(k.on);
		awakeDrop(k, h, false); CHECK(!k.on && k.calls == 2);
		awakeTake(k, h, false); CHECK(k.on && k.lines == 1);
		awakeDrop(k, h, false); CHECK(!k.on);
		awakeDrop(k, h, false); CHECK(!k.on && h.users == 0);   // one too many: not four billion users
	}
	{       // the device keeps its state: sleep is never refused
		Kernel k; AwakeHold h = {};
		awakeTake(k, h, true); CHECK(!k.on && !k.calls && !k.lines && h.users == 1);
		// it broke its promise in a sleep: from now on it is refused, for the contexts there are too
		awakeSettle(k, h, false); CHECK(k.on && k.lines == 1);
		awakeDrop(k, h, false); CHECK(!k.on);
	}
	{       // the kernel did not take it: no line that says it did, and the next context asks again
		Kernel k; AwakeHold h = {};
		k.refuses = true;
		awakeTake(k, h, false); CHECK(!k.on && !k.lines && !h.held);
		k.refuses = false;
		awakeTake(k, h, false); CHECK(k.on && k.lines == 1);
		k.refuses = true;
		awakeDrop(k, h, false); awakeDrop(k, h, false); CHECK(k.on && h.held);
		k.refuses = false;
		awakeSettle(k, h, false); CHECK(!k.on);
	}
	for (int seed = 1; seed <= 200; seed++) {        // any order: refused exactly while there are users and no promise
		srand((unsigned)seed);
		Kernel k; AwakeHold h = {}; uint32_t n = 0; bool keeps = rand() & 1;
		for (int i = 0; i < 500; i++) {
			int r = rand() % 20;
			if (r == 0 && keeps) { keeps = false; awakeSettle(k, h, keeps); }
			else if (r < 11) { n++; awakeTake(k, h, keeps); }
			else if (n) { n--; awakeDrop(k, h, keeps); }
			if (k.on != (n && !keeps) || k.lines > 1) { printf("seed %d step %d\n", seed, i); bad++; break; }
		}
	}
	printf("awake: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
