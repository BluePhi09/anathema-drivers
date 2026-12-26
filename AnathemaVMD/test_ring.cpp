// tests of vmd_ring.h: c++ -std=c++17 -O2 -pthread test_ring.cpp -o t && ./t
// Part 1 stops the handler's processor at each reading of a vector and lets the other one act there. Part 2 uses real processors: a store that
// is still on its way while the next load is done shows only there.
#include "vmd_ring.h"
#include <atomic>
#include <functional>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Lock { std::atomic_flag f = ATOMIC_FLAG_INIT; void take() { while (f.test_and_set(std::memory_order_acquire)) __builtin_ia32_pause(); } void drop() { f.clear(std::memory_order_release); } };
static Lock lock;
typedef void (*Handler)(void *, void *, void *, int);
static std::function<void()> atRead;            // runs once, just before the reading of the given number
static int reads, stopAt = -1; static bool after;       // after: the reading sees what the other one did
struct Flag {                                   // a char that others act on in between
	char c;
	operator char() { const char was = c; if (reads++ == stopAt) atRead(); return after ? c : was; }
	char operator=(char x) { return c = x; }
};
// __atomic builtins want plain types: the stepping vector has them for handler and registered
struct Plain { volatile char interruptActive, interruptDisabledSoft, interruptDisabledHard, interruptRegistered; void *lock, *nub; int source; void *target; Handler handler; void *refCon; };
struct Step { volatile char interruptActive; Flag interruptDisabledSoft, interruptDisabledHard; volatile char interruptRegistered; void *lock, *nub; int source; void *target; Handler handler; void *refCon; };
static int calls, late; static bool dead;
static void count(void *t, void *, void *, int) { calls++; if (dead || !t) late++; }
static void nothing(void *, void *, void *, int) {}
template<class V> static void reg(V &v) { v.handler = count; v.target = &v; v.nub = &v; v.interruptDisabledHard = 1; v.interruptDisabledSoft = 1; v.interruptRegistered = 1; }
template<class V> static void enableVector(V &v) { if (v.interruptRegistered == 3) { v.interruptRegistered = 1; v.handler(v.target, v.refCon, v.nub, v.source); } }
// what the family does, in its order
template<class V> static void enable(V &v, bool wait) {
	if (v.interruptDisabledSoft) { v.interruptDisabledSoft = 0; while (wait && v.interruptActive) {} if (v.interruptDisabledHard) { v.interruptDisabledHard = 0; enableVector(v); } }
	if (vmdOn(&v, lock)) enableVector(v);
}
template<class V> static void disable(V &v) { v.interruptDisabledSoft = 1; while (v.interruptActive) {} vmdOff(&v); }
template<class V> static void unregister(V &v, std::function<void()> between = nullptr) {
	disable(v); vmdSilence(&v, (Handler)nothing); dead = true;
	v.interruptActive = 0; v.interruptDisabledSoft = 0; v.interruptDisabledHard = 0;
	if (between) between();
	v.interruptRegistered = 0; v.nub = 0; v.source = 0; v.handler = 0; v.target = 0; v.refCon = 0;
}

int main() {
	{	// normal: a call; switched off: none, but made up for
		Plain v = {}; reg(v); vmdRing(&v, lock); CHECK(!calls && v.interruptRegistered == 3);
		enable(v, true); CHECK(calls == 1 && v.interruptRegistered == 1);
		vmdRing(&v, lock); CHECK(calls == 2);
		disable(v); vmdRing(&v, lock); CHECK(calls == 2); enable(v, true); CHECK(calls == 3); enable(v, true); CHECK(calls == 3);
		CHECK(!v.interruptActive);
	}
	{	// switched off again by somebody else before vmdOn() looks: still off, and the call is kept for the next time
		Plain v = {}; reg(v); enable(v, true); calls = 0; disable(v); vmdRing(&v, lock);
		CHECK(v.interruptDisabledHard);         // the family's enableInterrupt() goes by this mark
		CHECK(!vmdOn(&v, lock) && !calls); enable(v, true); CHECK(calls == 1); calls = 0;
	}
	{	// the other device fires while this one is wiped: nobody is called, nothing stays behind
		Plain v = {}; reg(v); enable(v, true); calls = late = 0;
		unregister(v, [&] { vmdRing(&v, lock); }); CHECK(!calls && !late && !v.interruptRegistered);
		vmdRing(&v, lock); CHECK(!calls);
		dead = false; reg(v); enable(v, true); vmdRing(&v, lock); CHECK(calls == 1);
	}
	for (int at = 0; at < 4; at++) {              // wiped while the handler has just read that it is switched off, or looks for the second reason
		Step v = {}; reg(v); calls = late = 0; reads = 0; stopAt = at; dead = false; after = false;
		if (at) v.interruptDisabledSoft = 0;
		atRead = [&] { stopAt = -1; v.interruptRegistered = 0; v.interruptDisabledSoft = v.interruptDisabledHard = 0; v.handler = 0; v.target = 0; };
		vmdRing(&v, lock); stopAt = -1; CHECK(!calls && !v.interruptRegistered);
	}
	{	// the same with a handler that saw "switched on" only because the flags were wiped already
		Step v = {}; reg(v); calls = 0; reads = 0; stopAt = 1; after = true;
		v.interruptDisabledSoft = 0;
		atRead = [&] { stopAt = -1; v.interruptDisabledHard = 0; v.handler = 0; v.target = 0; v.interruptRegistered = 0; };
		vmdRing(&v, lock); CHECK(!calls);
	}
	{	// enableInterrupt() with the ring in the middle: whatever the order, one call at least
		for (int sees = 0; sees < 2; sees++) {
			Step v = {}; reg(v); reads = 0; calls = 0; stopAt = 0; dead = false; after = sees;
			atRead = [&] { stopAt = -1; enable(v, false); };
			vmdRing(&v, lock); stopAt = -1;
			if (vmdOn(&v, lock)) enableVector(v);       // where the enabling processor goes on once the handler is through
			CHECK(calls == 1);
		}
	}
	// --- real processors ---
	const long N = getenv("TURNS") ? atol(getenv("TURNS")) : 2000000;
	{	// after disable no handler runs; after enable no call is lost
		static Plain v; reg(v); v.interruptDisabledHard = v.interruptDisabledSoft = 0;
		static std::atomic<long> go, done; static std::atomic<bool> off; static std::atomic<long> bad, seen;
		v.handler = [](void *, void *, void *, int) { for (volatile int k = 30; k; k--) {} if (off.load(std::memory_order_relaxed)) bad++; seen.fetch_add(1, std::memory_order_relaxed); };
		std::thread cpu([&] { for (long i = 1; i <= N; i++) { while (go.load(std::memory_order_acquire) < i) {} vmdRing(&v, lock); done.store(i, std::memory_order_release); } });
		long lost = 0;
		for (long i = 1; i <= N; i++) {
			const long before = seen;
			if (i & 1) { go.store(i, std::memory_order_release); for (volatile int k = i % 61; k; k--) {} disable(v); off.store(true, std::memory_order_relaxed); while (done < i) {} off = false; }
			else { v.interruptRegistered = 1; go.store(i, std::memory_order_release); for (volatile int k = i % 61; k; k--) {} enable(v, true); while (done < i) {} if (seen == before) lost++; }
		}
		cpu.join();
		printf("disable, enable against a ring, %ld turns: %ld calls after disable, %ld lost\n", N, bad.load(), lost);
		CHECK(!bad && !lost);
	}
	{	// a list is freed only when the handler is out of it
		static VMDInside in; static uint8_t route; static std::atomic<int *> list; static std::atomic<bool> end; static std::atomic<long> bad; route = 1;
		std::thread cpu([&] { while (!end) { in.enter(1); if (__atomic_load_n(&route, __ATOMIC_RELAXED) == 1) { int *l = list.load(std::memory_order_relaxed); if (l) for (int k = 0; k < 8; k++) if (((volatile int *)l)[k] != 7) bad++; } in.leave(1); } });
		static int mem[8];
		for (long i = 0; i < N / 4; i++) {
			for (int &m : mem) m = 7;
			list = mem; __atomic_store_n(&route, 1, __ATOMIC_RELEASE);
			for (volatile int k = i % 61; k; k--) {}
			__atomic_store_n(&route, 0xff, __ATOMIC_RELAXED); in.gone(1);
			list.store(nullptr, std::memory_order_relaxed); for (int &m : mem) m = 0;       // freed
			in.gone(1);
		}
		end = true; cpu.join(); printf("freeing a list, %ld turns: %ld reads of freed memory\n", N / 4, bad.load()); CHECK(!bad);
	}
	puts("ok");
}
