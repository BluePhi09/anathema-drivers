// Every order of the steps of two processors, within a few switches: one of ours fires for a device while macOS switches that device's
// interrupt on (and off). Afterwards nothing may be left that keeps the device's interrupts out for good, and no call may be missing.
//   c++ -std=gnu++17 -O2 test_order.cpp -o o && ./o       (-DOLD: vmd_ring.h without a lock, up to 1.0.4)
// Stores are seen at once here; what a store buffer does is in part 2 of test_ring.cpp.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <vector>

// --- two processors as coroutines; a schedule is the list of answers to "switch here?" ---
static ucontext_t back, cpu[2]; static char stack[2][1 << 16];
static int now; static bool ended[2], inside_;
static std::vector<char> plan; static size_t at; static int switches, most;
static long steps;
static void go(int to) { const int from = now; if (to == from) return; now = to; swapcontext(&cpu[from], &cpu[to]); }
static void step() {                            // before every access to the vector
	if (!inside_ || ended[!now]) return;
	if (++steps > 100000) { puts("FAILED: stands still"); exit(1); }
	if (at == plan.size()) plan.push_back(0);
	if (plan[at++]) { switches++; go(!now); }
}
static void spin() { if (!inside_) { puts("FAILED: waits for itself"); exit(1); } if (ended[!now]) { puts("FAILED: waits for nobody"); exit(1); } if (++steps > 100000) { puts("FAILED: stands still"); exit(1); } go(!now); }
#define __builtin_ia32_pause() spin()
#include "vmd_ring.h"

struct Flag {
	char c;
	operator char() const { step(); return c; }
	char operator=(char x) { step(); return c = x; }
	char *operator&() { step(); return &c; }
};
typedef void (*Handler)(void *, void *, void *, int);
struct V { Flag interruptActive, interruptDisabledSoft, interruptDisabledHard, interruptRegistered; void *nub; int source; void *target; Handler handler; void *refCon; };
static int calls;
static void count(void *, void *, void *, int) { calls++; }

#ifdef OLD
static void ring(V &v) { vmdRing(&v); }
static bool on(V &v, bool wait) { return vmdOn(&v, wait); }
#else
struct Lock {
	bool held;
	void take() { step(); while (held) spin(); held = true; }
	void drop() { held = false; step(); }
};
static Lock lock;
static void ring(V &v) { vmdRing(&v, lock); }
static bool on(V &v, bool) { return vmdOn(&v, lock); }
#endif
// what the family does, in its order; at interrupt level it doesn't wait
static void enableVector(V &v) { if (v.interruptRegistered == 3) { v.interruptRegistered = 1; v.handler(v.target, v.refCon, v.nub, v.source); } }
static void enable(V &v, bool wait) {
	if (v.interruptDisabledSoft) {
		v.interruptDisabledSoft = 0;
		if (wait) while (v.interruptActive) spin();
		if (v.interruptDisabledHard) { v.interruptDisabledHard = 0; enableVector(v); }
	}
	if (on(v, wait)) enableVector(v);
}
static void disable(V &v, bool wait) { v.interruptDisabledSoft = 1; if (wait) { while (v.interruptActive) spin(); vmdOff(&v); } }

static V v; static int rings; static bool wait_, offFirst;
static void body(int who) {
	if (who) for (int i = 0; i < rings; i++) ring(v);
	else { if (offFirst) disable(v, wait_); enable(v, wait_); }
	ended[who] = true;
	if (ended[!who]) { inside_ = false; setcontext(&back); }
	now = !who; setcontext(&cpu[!who]);
}
int main() {
	bool bad = false;
	for (int level = 0; level < 2; level++) for (int off = 0; off < 2; off++) for (int before = 0; before < 3; before++) for (rings = 1; rings <= 3; rings++) {
		if (off && before) continue;
		wait_ = !level; offFirst = off; most = rings == 3 ? 4 : 6; plan.clear();
		long orders = 0, shut = 0, lost = 0; std::vector<char> first;
		for (;;) {
			// before: 0 = nothing came while it was off, 1 = marked only, 2 = one came and waits
			v = V{}; v.handler = count; v.interruptRegistered.c = before == 2 ? 3 : 1; v.interruptDisabledSoft.c = !off; v.interruptDisabledHard.c = before > 0;
			calls = 0; at = 0; switches = 0; steps = 0; now = 0; ended[0] = ended[1] = false;
#ifndef OLD
			lock.held = false;
#endif
			for (int i = 0; i < 2; i++) { getcontext(&cpu[i]); cpu[i].uc_stack.ss_sp = stack[i]; cpu[i].uc_stack.ss_size = sizeof stack[i]; cpu[i].uc_link = nullptr; makecontext(&cpu[i], (void (*)())body, 1, i); }
			inside_ = true; swapcontext(&back, &cpu[0]);
			orders++;
			const bool missing = !calls;
			calls = 0; ring(v);                     // the device goes on: is it heard?
			if (!calls || v.interruptDisabledHard.c) { if (!shut++) first = plan; }
			else if (missing) lost++;
			// the next schedule: the last "no" that may still become a "yes"
			plan.resize(at);
			for (;;) {
				while (!plan.empty() && plan.back()) plan.pop_back();
				if (plan.empty()) break;
				int n = 0; for (char c : plan) n += c;
				if (n < most) { plan.back() = 1; break; }
				plan.pop_back();
			}
			if (plan.empty()) break;
		}
		if (shut || lost) {
			bad = true; printf("FAILED: %s, %s, noted before %d, %d rings: of %ld orders %ld leave the interrupt shut for good, %ld lose a call; first switches at", level ? "at interrupt level" : "from a thread", off ? "off and on" : "on", before, rings, orders, shut, lost);
			for (size_t i = 0; i < first.size(); i++) if (first[i]) printf(" %zu", i);
			puts("");
		} else if (getenv("SHOW")) printf("ok: level %d off %d before %d rings %d: %ld orders\n", level, off, before, rings, orders);
	}
	if (bad) return 1;
	puts("every order ok");
}
