// SPDX-License-Identifier: MIT
// The fault list for network drivers, on the host (part of harness.cpp): the card answers all ones, never changes again, or
// answers nonsense, also in the memory it writes to; the system refuses an allocation; stop() comes twice. In every case our
// driver has to end each call soon, touch no memory but its own, keep the log short, give everything back, and work again
// once the card does. Run by name: run.py -s gone,frozen,odd,nomem,twice [MODEL...]; SEED=n for other nonsense.
#include <execinfo.h>

static uint64_t usualHeld, usualSpin;  // what enable() costs on a healthy card, when registers are slow
static void costs(const char *when, uint64_t heldMax = kMaxHeld) {
	heldMax += usualHeld; const uint64_t kMaxSpin = ::kMaxSpin + usualSpin;
	for (auto &w : worst) check(w.second.spun <= kMaxSpin && w.second.held <= heldMax, "%s, %s: at most %.1f ms spinning without a pause, %.1f ms in all, %llu accesses", when, w.first.c_str(), w.second.spun / 1e3, w.second.held / 1e3, (unsigned long long)w.second.asked);
	worst.clear();
}
static void noEnd(int) { void *at[24]; int n = backtrace(at, 24); printf("FAIL  %s: a call has no end\n", phase.c_str()); fflush(stdout); backtrace_symbols_fd(at, n, 1); _exit(6); }

// ---- the card fails and comes back
static uint32_t command = 2; static Fault nextFault;
static void breakIt(Fault f) {        // while it is gone or answers nonsense it transfers nothing either
	fault = f; uint32_t c = ccfg(4, 2); if (f == kOnes || f == kRandom) ccfgw(4, c & ~4u, 2);
}
static void faultNow() { breakIt(nextFault); }
static void heal() { faultAt = 0; fault = kFine; mangle(0, 0, 4); stuckIrq = false; }   // it answers again and kept its power: what was written meanwhile, and what was not, stays
static void powerCycle(bool blank = false) {   // it lost its power: everything in it is as at the start, IOPCIFamily gives it its addresses again; blank: nobody does
	faultAt = 0; fault = kFine; mangle(0, 0, 4); stuckIrq = false; qmpDo("\"system_reset\""); usleep(100000); if (blank) { busOn = false; return; } setupDevice(command); if (irqMsi) *(volatile uint32_t *)(ram + msiPage) = 0;
}
static void nonsense() {              // in the memory the card writes to; the frames' buffers are data anyway
	std::vector<std::pair<uint64_t, uint64_t>> small; for (auto &l : live) if (l.second <= 65536) small.push_back(l);
	if (small.empty()) return;
	for (int i = 0; i < 8; i++) { auto &l = small[rnd() % small.size()]; uint32_t *w = (uint32_t *)(ram + l.first + (rnd() % (l.second / 4)) * 4); *w = oddValue(*w); }
}
static bool storm;                    // the stuck line fires 20 times a millisecond
static void use(unsigned ms, bool odd = false) {
	for (unsigned i = 0; i < ms; i += 10) { if (i % 200 == 0 && waiting.size() < 600) timed("outputPacket", [] { queueFrame(serial++); });
		if (odd) nonsense(); alarm(20); clockStep(10000000); pump(); for (int k = 0; storm && k < 199; k++) sources(true, false); sources(true, true); if (serviceAsked) drain(); }
}
static void fresh() { alarm(120); if (live.empty()) heap = heapBase; }
static void stopIt(const char *what, bool gone = false) {
	if (!drv) return;
	timed("stop", [&] { if (gone) { bool defer = false; drv->didTerminate(nub, 0, &defer); } drv->stop(nub); });
	for (auto *&s : drv->getWorkLoop()->src) if (s) { check(false, "%s: an event source is still on the work loop", what); s = NULL; }
	if (fault == kFine || fault == kFrozen || fault == kStale) check(!master(), "%s: bus mastering off", what);
	Fault f = fault; if (f != kFine) ccfgw(4, ccfg(4, 2) & ~4u, 2); drv->release(); drv = NULL; waiting.clear();
	check(live.empty(), "%s: all memory given back (%zu left)", what, live.size()); live.clear();
}
static bool startIt() {               // true: started
	nub->isopen = false; drv = fakeDriver(); drv->init(); SInt32 s = 0; bool ok = false;
	timed("start", [&] { ok = drv->probe(nub, &s) && drv->start(nub); });
	if (ok) { drv->registerWithPolicyMaker(drv); return true; }
	check(!nub->isopen, "a start that failed closes the card");
	if (fault != kFine) ccfgw(4, ccfg(4, 2) & ~4u, 2); drv->release(); drv = NULL; check(live.empty(), "a start that failed gives all memory back (%zu left)", live.size()); live.clear(); return false;
}
static void upDown(bool up) {
	if (up) timed("enable", [] { drv->enable(nif); if (drv->fq) drv->fq->running = true; }); else { timed("disable", [] { drv->disable(nif); }); if (drv->fq) drv->fq->running = false; }
}
static bool works() {                 // quietly: do frames go both ways?
	for (unsigned t = 0; t < 20000 && !(drv->link & kIONetworkLinkActive); t += 50) go(50);
	go(1200); wire.clear(); up.clear(); uint32_t a = serial; serial += 20;
	for (uint32_t i = a; i < serial; i++) { queueFrame(i); inject(i); go(3); usleep(300); } for (int i = 0; i < 20; i++) { go(20); usleep(1000); }
	return countGood(wire, true, a, serial) == 20 && countGood(up, false, a, serial) == 20;
}
static void again(const char *what) { // the card is back: by itself is best, down and up must do
	drv->fq->flush(); drv->fq->stalled = false; bool self = works() || (go(8000), works()), ok = self;   // a loss nobody hears of shows in the first traffic
	if (!self) { upDown(false); upDown(true); ok = works(); }
	check(self, "%s: works again%s", what, self ? " by itself" : ok ? ", but only after down and up" : ", but not even after down and up");
}
static void quietLog(const char *what, uint64_t from, unsigned most) { check(logged - from <= most, "%s: %llu lines in the log, at most %u", what, (unsigned long long)(logged - from), most); }

static void blankConfig() {           // back from a loss of power, and nobody writes its addresses back
	guards = true; signal(SIGALRM, noEnd); nextFault = kOnes; command = ccfg(4, 2) & ~4u; fresh(); if (!drv) { if (!startIt()) { check(false, "start()"); return; } upDown(true); }
	check(works(), "before it"); breakIt(kOnes); use(5000); powerCycle(true); use(3000); again("back with an empty configuration space");
}
static void flood() {                 // messages without end: no mask in the chip helps, only the one at the card's PCI side
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (!irqMsi) { printf("note  a wired line: see held\n"); return; }
	check(works(), "before it"); uint64_t l = logged, a = filtered; storm = stuckIrq = true; use(30000); a = filtered - a; quietLog("flood", l, 3);
	check(a < 40000, "messages without end for 30 s: %llu taken, at most 40000", (unsigned long long)a);
	storm = false; check(works(), "works meanwhile"); storm = true; upDown(false); a = filtered; use(10000); a = filtered - a; check(a < 8000, "interface down, 10 s: %llu taken, at most 8000", (unsigned long long)a); upDown(true);
	check(works(), "down and up meanwhile"); storm = stuckIrq = false; go(20000); a = isrs; check(works(), "works afterwards"); check(isrs > a, "and takes interrupts again"); costs("flood"); alarm(0);
}

static void idleLoss() {              // it loses its power while nobody sends: nothing but a look at the chip tells
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; check(works(), "before it"); go(3000); powerCycle(); go(12000);
	wire.clear(); up.clear(); uint32_t a = serial; serial += 20; for (uint32_t i = a; i < serial; i++) { inject(i); go(3); usleep(300); } for (int i = 0; i < 20; i++) { go(20); usleep(1000); }
	unsigned n = countGood(up, false, a, serial); check(n == 20, "power lost while idle: %u of 20 frames received afterwards, nothing sent", n);
}
static void flaky() {                 // one read in 50 is nonsense, for 30 s: what the driver reads, changes and writes back must not stay wrong
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; IOEthernetAddress group[2] = {{{1, 0, 0x5e, 0, 0, 1}}, {{0x33, 0x33, 0, 0, 0, 1}}};
	if (getenv("SEED")) for (int i = atoi(getenv("SEED")) * 1000; i > 0; i--) rnd();
	for (int round = 1; round <= 8; round++) {
		if (!works()) { check(false, "round %d: before it", round); return; } uint64_t l = logged; uint32_t held[5]; for (int i = 0; i < 5; i++) held[i] = chip->holds[i] ? (uint32_t)mrd(barAt[regs] + chip->holds[i], 4) : 0; breakIt(kSome);
		for (int i = 0; i < 30; i++) { use(1000); timed("setMulticastList", [&] { drv->setMulticastMode(true); drv->setMulticastList(group, 1 + i % 2); }); if (i % 10 == 5) timed("setPromiscuousMode", [&] { drv->setPromiscuousMode(i == 15); }); }
		heal(); std::string n = "nonsense now and then, round " + std::to_string(round); quietLog(n.c_str(), l, 60); again(n.c_str()); costs(n.c_str());
		for (int i = 0; i < 5; i++) if (chip->holds[i]) { uint32_t v = (uint32_t)mrd(barAt[regs] + chip->holds[i], 4); check(v == held[i], "%s: register %x holds %08x, before it %08x", n.c_str(), chip->holds[i], v, held[i]); }
	}
	alarm(0);
}
static void stormy() {                // the card holds its line and reads nonsense: nobody can take the cause away
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (irqMsi) { printf("note  its interrupts are messages, no line to hold\n"); return; }
	for (Fault f : {kOnes, kFrozen, kStale}) {
		const char *n = f == kOnes ? "all ones" : f == kFrozen ? "nothing changes" : "old values"; check(works(), "%s: before it", n);
		uint64_t l = logged, a = filtered; storm = stuckIrq = true; breakIt(f); use(10000); a = filtered - a; storm = false; heal(); quietLog(n, l, 3);
		check(a < 40000, "%s, line held for 10 s: %llu interrupts, at most 40000", n, (unsigned long long)a); again(n); costs(n);
	}
}
static void heldLine() {              // the card is fine, only the line is held: by a broken neighbour, or by itself
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (irqMsi) { printf("note  its interrupts are messages, no line to hold\n"); return; }
	check(works(), "before it"); uint64_t l = logged, a = filtered; storm = stuckIrq = true; use(30000); a = filtered - a; quietLog("line held", l, 3);
	check(a < 40000, "line held for 30 s: %llu interrupts, at most 40000", (unsigned long long)a);
	storm = false; check(works(), "works while the line is held"); stuckIrq = false; go(20000); a = isrs; check(works(), "works afterwards"); check(isrs > a, "and takes interrupts again"); costs("line held");
	storm = stuckIrq = true; use(3000); upDown(false); upDown(true); storm = stuckIrq = false; check(works(), "down and up while the line is held"); alarm(0);
}
static void settings() {             // one wrong answer at each place of reading the card's settings, one place at a time: never a command to write or erase them
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; nvmAt = 1u << 30; upDown(false); upDown(true); unsigned n = (1u << 30) - nvmAt, tries = 0; nvmAt = 0; check(n > 0, "it asks the memory's registers when it comes up: %u times", n);
	static const uint32_t odd[] = {~0u, 0x00050000u | 0xe008, 0x00070000u | 0xe008, 0x00080000, 0x00800000, 0x0000001f};   // all ones; write, erase; copy the shadow; clock and select the wrong way
	unsigned most = getenv("TRIES") ? atoi(getenv("TRIES")) : 120, step = n > most ? n / most | 1 : 1, at = getenv("SEED") ? atoi(getenv("SEED")) * 7 : 0; for (uint32_t o : odd) for (unsigned k = 1 + (at + tries) % step; k <= n; k += step) { nvmOdd = o; nvmAt = k; tries++; upDown(false); upDown(true); nvmAt = 0; }
	printf("note  %u wrong answers, each at another moment of %u\n", tries, n); fflush(stdout); check(works() || (upDown(false), upDown(true), works()), "works afterwards");
	unsigned rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 60, was = nvmWrites; static const unsigned percent[] = {2, 10, 50};      // and nonsense again and again
	for (unsigned p : percent) { nvmBadOf100 = p; for (unsigned k = 0; k < rounds; k++) { upDown(false); upDown(true); } nvmBadOf100 = 0; printf("note  %u of 100 answers wrong, %u starts: %u write or erase commands\n", p, rounds, nvmWrites - was); fflush(stdout); was = nvmWrites; }
	alarm(0);
}
static void failing(Fault f, const char *name) {
	guards = true; signal(SIGALRM, noEnd); nextFault = f; command = ccfg(4, 2) & ~4u; std::string n = name; bool odd = f == kRandom; unsigned tries = odd ? 24 : 10;
	if (getenv("SEED")) for (int i = atoi(getenv("SEED")) * 1000; i > 0; i--) rnd();
	fresh(); if (!drv) { if (!startIt()) { check(false, "start()"); return; } upDown(true); }
	worst.clear(); check(works(), "before it");
	// in use, for a moment
	breakIt(f); use(12000, odd); heal(); again((n + " for 12 s, power kept").c_str()); costs((n + " for 12 s").c_str());
	// in use
	uint64_t l = logged; stuckIrq = odd; breakIt(f); use(odd ? 300000 : 60000, odd); costs((n + " in use").c_str()); quietLog((n + " in use").c_str(), l, odd ? 400 : 12);
	powerCycle(); again((n + " in use").c_str()); costs((n + " in use, back").c_str());
	// asleep: gone, slow or odd when it wakes
	upDown(false); drv->setPowerState(0, drv); breakIt(f); l = logged; regHits = 0; timed("setPowerState", [] { drv->setPowerState(1, drv); }); check(!regHits, "waking leaves the registers alone: stop() may run beside it (%u)", regHits); upDown(true); use(5000, odd); costs((n + " after waking").c_str());
	powerCycle(); again((n + " after waking").c_str());
	// down and up while it is gone
	breakIt(f); use(1000, odd); for (int i = 0; i < 3; i++) { upDown(false); upDown(true); use(500, odd); } upDown(false); costs((n + ", down and up").c_str()); powerCycle(); upDown(true); check(works(), "%s, down and up: works afterwards", name);
	// pulled out while in use
	breakIt(f); use(3000, odd); upDown(false); stopIt((n + ", then stop()").c_str(), true); costs((n + ", then stop()").c_str()); powerCycle(); fresh();
	// somewhere in the middle of start(), enable() and stop()
	touched = 0; check(startIt(), "start()"); unsigned inStart = touched; touched = 0; upDown(true); unsigned inEnable = touched; go(3000); upDown(false); touched = 0; stopIt("stop()"); unsigned inStop = touched; worst.clear();
	for (unsigned k = 0; k < tries; k++) { fresh(); faultAt = 1 + (uint64_t)inStart * k / tries + (k > 4 ? rnd() % 7 : k); bool up = startIt(); if (up) { upDown(true); use(1500, odd); upDown(false); stopIt((n + " during start()").c_str()); } powerCycle(); }
	costs((n + " during start()").c_str(), 6000000);
	for (unsigned k = 0; k < tries; k++) { fresh(); if (!startIt()) { check(false, "start() after a failed one"); continue; } faultAt = 1 + (uint64_t)inEnable * k / tries + (k > 4 ? rnd() % 7 : k); upDown(true); use(1500, odd); upDown(false); stopIt((n + " during enable()").c_str()); powerCycle(); }
	costs((n + " during enable()").c_str(), 6000000);
	for (unsigned k = 0; k < 5; k++) { fresh(); if (!startIt()) { check(false, "start() after a failed stop()"); continue; } upDown(true); go(50); upDown(false); faultAt = 1 + (uint64_t)inStop * k / 5; stopIt((n + " during stop()").c_str()); powerCycle(); }
	costs((n + " during stop()").c_str());
	fresh(); check(startIt(), "start() at the end"); if (!drv) return; upDown(true); check(works(), "%s: works at the end", name); worst.clear(); alarm(0);
}
// Every register access takes 30 us (a VM, a busy bus, a card that answers late): a wait that counts only what it asked for lasts many times longer.
static void dearAccess() {
	dear = getenv("DEAR") ? atoi(getenv("DEAR")) : 30; if (!drv && !startIt()) return check(false, "start() with slow registers"); upDown(false); worst.clear(); upDown(true);
	usualHeld = worst["enable"].asked; usualSpin = worst["enable"].spun; printf("note  dear: a healthy enable() spends %.1f ms on registers, %.1f ms at a time\n", usualHeld / 1e3, usualSpin / 1e3); worst.clear();
	failing(kFrozen, "nothing changes, slow registers"); dear = 1; usualHeld = usualSpin = 0;
}
static void noMemory() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (drv) { upDown(false); stopIt("stop()"); } unsigned k = 1, refused = 0;
	for (; k < 3000; k++) { fresh(); powerCycle(); failed = 0; failAt = k; bool ok = startIt(); failAt = 0; if (!failed) { if (ok) stopIt("stop()"); break; } if (!ok) refused++; else { upDown(true); go(1500); upDown(false); stopIt("started without all it asked for"); } }
	check(k > 5 && k < 3000 && refused, "%u things refused in turn, start() said no to %u", k - 1, refused);
	fresh(); powerCycle(); check(startIt(), "start() with memory again"); if (!drv) return; upDown(true); check(works(), "works with memory again");
	for (int i = 0; i < 40; i++) { inject(serial + 500000 + i); failAt = 1 + i % 2; go(4); usleep(500); } failAt = 0; check(works(), "works after frames without memory"); alarm(0);
}
static void twice() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (!drv) { powerCycle(); if (!startIt()) return check(false, "start()"); upDown(true); }
	drv->stop(nub); stopIt("stop() twice, in use"); powerCycle(); fresh();
	for (int i = 0; i < 5; i++) { fresh(); check(startIt(), "start %d", i); if (!drv) return; upDown(true); check(works(), "start %d works", i); if (i & 1) upDown(false); stopIt("stop()", i == 2); }
	fresh(); startIt(); check(drv && !drv->getWorkLoop()->src[8], "started"); stopIt("never enabled"); fresh(); startIt(); upDown(true); alarm(0);
}
static const struct { const char *name; std::function<void()> run; } faults[] = {
	{"gone", [] { failing(kOnes, "all ones"); }}, {"frozen", [] { failing(kFrozen, "nothing changes"); }}, {"blank", blankConfig}, {"storm", stormy}, {"idleloss", idleLoss}, {"flaky", flaky}, {"settings", settings}, {"held", heldLine}, {"flood", flood}, {"stale", [] { failing(kStale, "old values"); }}, {"odd", [] { failing(kRandom, "nonsense"); }}, {"dear", dearAccess}, {"nomem", noMemory}, {"twice", twice},
};
