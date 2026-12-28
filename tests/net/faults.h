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
		if (odd) nonsense(); alarm(240);   // the PC's time, for a call without any end: on a busy PC one read of the settings memory took over 20 s; kMaxHeld checks the driver's time
		 clockStep(10000000); pump(); for (int k = 0; storm && k < 199; k++) sources(true, false); sources(true, true); if (serviceAsked) drain(); }
}
static const uint64_t kSetMost = 40 << 20;     // more memory than any of our drivers asks for
static void fresh() { alarm(120); if (live.empty() || live.begin()->first - heapBase > kSetMost) heap = heapBase; else heap = (live.rbegin()->first + live.rbegin()->second + 8191) & ~4095ull; }
static void settled(const char *what) {   // the driver is gone: nothing is left, or, where the card gave no sensible answer, what it kept
	if (fault == kOnes || fault == kRandom) { left = live; return; }
	for (auto &l : live) if (!left.count(l.first)) { check(false, "%s: all memory given back (%zu left)", what, live.size() - left.size()); live = left; return; }
}
static void stopIt(const char *what, bool gone = false) {
	if (!drv) return;
	timed("stop", [&] { if (gone) { bool defer = false; drv->didTerminate(nub, 0, &defer); } drv->stop(nub); });
	for (auto *&s : drv->getWorkLoop()->src) if (s) { check(false, "%s: an event source is still on the work loop", what); s = NULL; }
	if (fault == kFine || fault == kFrozen || fault == kStale) check(!master(), "%s: bus mastering off", what);
	Fault f = fault; if (f != kFine) ccfgw(4, ccfg(4, 2) & ~4u, 2); drv->release(); drv = NULL; waiting.clear();
	settled(what);
}
static bool startIt() {               // true: started
	nub->isopen = false; drv = fakeDriver(); drv->init(); SInt32 s = 0; bool ok = false;
	bool well = fault == kFine && !faultAt; timed("start", [&] { ok = drv->probe(nub, &s) && drv->start(nub); });
	if (ok && well && !chip->keeps) { check(left.empty(), "the card is back: what was kept is given back (%zu left)", left.size()); }
	if (ok) { drv->registerWithPolicyMaker(drv); return true; }
	check(!nub->isopen, "a start that failed closes the card");
	if (fault != kFine) ccfgw(4, ccfg(4, 2) & ~4u, 2); drv->release(); drv = NULL; settled("a start that failed"); return false;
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
// taken out in order: macOS has ended the card's device, so its config space says ones to the driver and takes nothing, but the
// card still has power and its rings. No memory may be given back with bus mastering on (the check in IOBufferMemoryDescriptor)
static void takenOut() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u;
	for (int up = 1; up >= 0; up--) {
		if (!drv) { powerCycle(); if (!startIt()) return check(false, "start()"); upDown(true); }
		if (!up) upDown(false);
		nub->inactive = true; stopIt(up ? "taken out in use" : "taken out, interface down", true); nub->inactive = false; fresh();
	}
	powerCycle(); check(startIt(), "the card is back"); if (!drv) return; upDown(true); check(works(), "the card is back and works"); alarm(0);
}
// The same, but the card doesn't confirm that it is quiet and it isn't: nothing may be given back then, until a card answers in
// that place again; and it has to end if none ever does
static void leaveUnheard(const char *what) {
	std::map<uint64_t, uint64_t> had = live; for (auto &m : left) had.erase(m.first); uint64_t l = logged; nub->inactive = mute = true;
	timed("stop", [&] { bool defer = false; drv->didTerminate(nub, 0, &defer); drv->stop(nub); }); check(master(), "%s: the test's card still transfers", what);
	drv->release(); drv = NULL; waiting.clear(); size_t n = 0; for (auto &m : had) n += live.count(m.first);
	check(n == had.size() && n, "%s: the card may still write to it: %zu of %zu pieces kept", what, n, had.size()); check(logged - l >= 1 && logged - l <= 3, "%s: said once (%llu lines)", what, (unsigned long long)(logged - l));
	left = live; nub->inactive = mute = false; powerCycle(); fresh();
}
static void unconfirmed() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; const uint32_t place = nub->space.bits; size_t one = 0;
	if (!drv) { powerCycle(); if (!startIt()) return check(false, "start()"); upDown(true); }
	one = live.size(); leaveUnheard("in use, no answer");
	if (!startIt()) return check(false, "start() after it"); upDown(true); check(works(), "the card is back and works");      // startIt() looks whether the first ones are back
	if (!chip->keeps) check(live.size() == one, "one set of memory, not two (%zu, %zu)", live.size(), one);
	for (int i = 1; i <= 7; i++) { leaveUnheard("another place each time"); check(left.size() <= 4 * one, "%d cards left like this: %zu pieces kept, at most %zu", i, left.size(), 4 * one); nub->space.bits = place + (i << 11);
		std::map<uint64_t, uint64_t> l = left; left.clear(); bool ok = startIt(); for (auto &m : l) if (live.count(m.first)) left.insert(m); if (!ok) return check(false, "start %d", i); check(left.size() == l.size(), "another place: what was kept stays kept (%zu of %zu)", left.size(), l.size()); upDown(true); go(100); }
	upDown(false); stopIt("stop()"); alarm(0);
	for (int i = 1; i < 7; i++) { nub->space.bits = place + (i << 11); std::map<uint64_t, uint64_t> l = left; left.clear(); fresh(); bool ok = startIt(); for (auto &m : l) if (live.count(m.first)) left.insert(m); if (!ok) return check(false, "start in place %d", i); stopIt("stop()"); }
	if (!chip->keeps) check(left.empty(), "all the places have a card again: nothing is kept (%zu left)", left.size()); nub->space.bits = place;
	fresh(); check(startIt(), "start() at the end"); if (!drv) return; upDown(true); check(works(), "works at the end"); alarm(0);
}
static void twice() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (!drv) { powerCycle(); if (!startIt()) return check(false, "start()"); upDown(true); }
	drv->stop(nub); stopIt("stop() twice, in use"); powerCycle(); fresh();
	for (int i = 0; i < 5; i++) { fresh(); check(startIt(), "start %d", i); if (!drv) return; upDown(true); check(works(), "start %d works", i); if (i & 1) upDown(false); stopIt("stop()", i == 2); }
	fresh(); startIt(); check(drv && !drv->getWorkLoop()->src[8], "started"); stopIt("never enabled"); fresh(); startIt(); upDown(true); alarm(0);
}
// ---- the card writes nonsense, writes twice or late, or its registers read 0 for a while: by a QEMU whose device has the property
// x-fault (a change of our own, not in QEMU's releases; without it this can't run), so index and descriptor go wrong as they do in macOS.
static void xfault(const std::string &spec) { qmpDo(("\"qom-set\",\"arguments\":{\"path\":\"/machine/peripheral/dut\",\"property\":\"x-fault\",\"value\":\"" + spec + "\"}").c_str()); }
static unsigned heardIn(unsigned ms) { up.clear(); uint32_t a = serial; serial += ms / 100; for (uint32_t i = a; i < serial; i++) { inject(i); go(100); usleep(500); } return countGood(up, false, a, serial); }
static void badDma() {
	guards = true; signal(SIGALRM, noEnd); if (!drv) { if (!startIt()) return check(false, "start()"); upDown(true); } check(works(), "before it");
	std::vector<std::string> all; const char *one = getenv("XFAULT");
	if (one) all.push_back(one); else {
		for (int s = 1; s <= 6; s++) for (const char *k : {"dma=random,p=5", "dma=flip,p=20", "dma=random,p=30,len=1-16", "dma=ones,p=5"}) all.push_back(std::string(k) + ",seed=" + std::to_string(s));
		for (const char *k : {"dma=twice:20", "dma=late:200", "dma=drop,p=20,seed=1", "dma=zero,p=10,seed=2", "reads=zero", "reads=last", "irq=drop,p=50,seed=1"}) all.push_back(k); }
	for (auto &f : all) {
		uint64_t l = logged; unsigned r = resets; alarm(120); xfault(f);
		for (int i = 0; i < 1000; i++) { inject(9000000 + i); if (i % 4 == 0 && waiting.size() < 500) queueFrame(9000000 + i); go(10); if (i % 8 == 0) usleep(200); }
		xfault(""); unsigned during = resets - r; r = resets; drv->fq->flush(); drv->fq->stalled = false;
		// a trickle, as a quiet network has it: ten frames a second. How long is it deaf?
		unsigned s = 0; while (s < 30 && heardIn(1000) < 10) s++;
		check(s <= 8, "%s: hears again after %u s (%u resets during, %u after)", f.c_str(), s, during, resets - r);
		if (s == 30) { upDown(false); upDown(true); check(works(), "%s: down and up helps", f.c_str()); } else check(works(), "%s: works again", f.c_str());
		quietLog(f.c_str(), l, 14); if (verbose) printf("note  %-32s deaf %2u s, resets %u + %u, %llu log lines\n", f.c_str(), s, during, resets - r, (unsigned long long)(logged - l));
	}
	worst.clear(); alarm(0);
}
// A status bit that never goes away: the chip asks again as soon as it is served. That may not keep a processor busy.
static void stuckBit() {
	guards = true; signal(SIGALRM, noEnd); if (!drv) { if (!startIt()) return check(false, "start()"); upDown(true); } check(works(), "before it"); alarm(120);
	for (const char *f : {"reads=last", "irq=stuck"}) {
		for (int i = 0; i < 20; i++) { inject(9100000 + i); queueFrame(9100000 + i); go(1); } go(200);
		// the last status served says "sent" only; a frame that comes now is never acknowledged
		queueFrame(9100020); for (int i = 0; i < 4; i++) { clockStep(100000); pump(); sources(true, false); } xfault(f);
		unsigned a = isrs; for (int i = 0; i < 20000; i++) { if (i % 400 == 0) inject(9200000 + i); clockStep(20000); sources(true, false); }
		check(isrs - a < 4000, "%s: %u interrupts served in 0.4 s", f, isrs - a);
		xfault(""); go(3000); drv->fq->flush(); drv->fq->stalled = false; check(works(), "%s: works again", f);
	}
	worst.clear(); alarm(0);
}
// 20000 messages a second that announce nothing: the filter turns them away, the work loop is not woken for each. Real frames still come through.
// RGE takes every message and asks the chip on the work loop, as rge(4) does; irq=storm passes in macOS.
static void empties() {
	guards = true; signal(SIGALRM, noEnd); if (!drv) { if (!startIt()) return check(false, "start()"); upDown(true); } check(works(), "before it"); alarm(120); go(3000);
	if (!irqMsi) return check(true, "no message interrupts here");
	unsigned w = woken, a = isrs; for (int i = 0; i < 20000; i++) { *(volatile uint32_t *)(ram + msiPage) = 1; clockStep(50000); sources(true, i % 20 == 0); }
	check(isrs - a >= 20000 && (woken - w < 1000 || !strcmp(chip->name, "rge")), "%u empty interrupts in a second wake the work loop %u times", isrs - a, woken - w);
	check(works(), "works again"); worst.clear(); alarm(0);
}
// Five minutes without a single frame, then five with a few that aren't for us or are damaged: a healthy link, nothing may be restarted.
static void quietLink() {
	guards = true; signal(SIGALRM, noEnd); if (!drv) { if (!startIt()) return check(false, "start()"); upDown(true); } check(works(), "before it"); fresh();
	go(70000);	// what an earlier scenario still has to say
	unsigned r = resets; uint64_t l = logged; go(300000); check(resets == r && logged == l, "five quiet minutes: %u resets, %llu log lines", resets - r, (unsigned long long)(logged - l));
	for (int i = 0; i < 300; i++) { std::vector<uint8_t> f = frame(false, i); f[0] = 0x02; f[5] ^= 0x5a; toCard(f); go(1000); if (i % 16 == 0) usleep(300); }
	check(resets == r, "five minutes of other people's frames: %u resets", resets - r); check(works(), "works after it"); alarm(0);
}
// ---- one read in fifty is nonsense, and the driver writes the word back: no bit of it may start something in the card's permanent
// storage (EEPROM, flash, eFuse) or give its firmware an order nobody meant. Judged by what the chip really holds at that moment.
static const struct { const char *chip; uint32_t off, bits; char kind; const char *what; } stored[] = {   // a: any write; c: bits changed; w: a start that isn't a read
	{"bge", 0x6838, 0, 'w', "EEPROM write command"}, {"bge", 0x6840, 0, 'a', "EEPROM pins by hand"}, {"bge", 0x7000, 0, 'a', "NVRAM command"}, {"bge", 0x6808, 0x1f800, 'c', "general purpose pins (write protection)"},
	{"alc", 0x12c0, 0, 'a', "EEPROM access"}, {"alc", 0x1400, 1u << 31, 'c', "OTP selected"}, {"alc", 0x204, ~1u, 'c', "EEPROM load control"}, {"alc", 0x218, ~0x800u, 'c', "address load control"},
	{"aq", 0x200, ~0x8100u, 'c', "firmware mailbox command"}, {"aq", 0x36c, 0xffbe0000u, 'c', "firmware order (eFuse agent, MAC stop, loopback, ...)"},
	{"msk", 0x160, 0, 'a', "I2C command"}, {"msk", 0x164, 0, 'a', "I2C data"}, {"msk", 0x16c, 0, 'a', "I2C pins"}, {"msk", 0x120, 0, 'a', "flash address"},
};
static std::map<std::string, unsigned> hurt; static unsigned long long looked;
static void storage(uint32_t off, int size, uint64_t v) {
	for (auto &s : stored) if (!strcmp(s.chip, chip->name) && off <= s.off && off + size > s.off) {
		uint32_t w = (uint32_t)(v >> (8 * (s.off - off))), now = (uint32_t)mrd(barAt[regs] + s.off, 4); looked++;
		if (s.kind == 'a' || (s.kind == 'c' && ((w ^ now) & s.bits)) || (s.kind == 'w' && (w & 0x02000000) && !(w >> 31))) hurt[s.what]++;
	}
}
static void permanent() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; hurt.clear(); looked = 0; unsigned ok = 0, n = getenv("STARTS") ? atoi(getenv("STARTS")) : 150;
	if (drv) { upDown(false); stopIt("stop()"); }
	for (unsigned i = 0; i < n; i++) {
		powerCycle(); fresh(); seldom = true; bool up = startIt(); ok += up;
		if (up) { upDown(true); go(3000); upDown(false); timed("setPowerState", [] { drv->setPowerState(0, drv); }); timed("setPowerState", [] { drv->setPowerState(1, drv); }); upDown(true); go(2000); upDown(false); }
		seldom = false; if (up) stopIt("stop()");
	}
	for (auto &h : hurt) check(false, "permanent storage: %s, %u times in %u starts", h.first.c_str(), h.second, n);
	check(looked || !strcmp(chip->name, "msk") || !strcmp(chip->name, "aq"), "the scenario looked at something");   // our MSK never writes such a word, nor does the AQC113 have one
	 printf("note  permanent storage: %u of %u starts came up, %llu writes looked at\n", ok, n, looked);
	powerCycle(); fresh(); check(startIt(), "start() at the end"); if (!drv) return; upDown(true); check(works(), "works at the end"); worst.clear(); alarm(0);
}
// AQtion: its firmware may take 10 to 20 s to start. start() waits for it; the work loop may not, and the card has to come up all the same.
static void slowFirmware() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (strcmp(chip->name, "aq")) return check(true, "no such firmware"); if (drv) { upDown(false); stopIt("stop()"); }
	fresh(); powerCycle(); worst.clear(); slowTill = mach_absolute_time() + 8000000000ull; bool ok = startIt(); check(ok, "start() waits 8 s for the firmware"); costs("slow firmware, start()", 9000000); if (!ok) return;
	upDown(true); check(works(), "works after it");
	uint64_t l = logged; powerCycle(); slowTill = mach_absolute_time() + 8000000000ull; use(14000); costs("slow firmware after a loss of power"); check(works(), "works again by itself"); quietLog("slow firmware", l, 12);
	upDown(false); drv->setPowerState(0, drv); powerCycle(); drv->setPowerState(1, drv); slowTill = mach_absolute_time() + 8000000000ull; upDown(true); use(12000); costs("slow firmware after waking"); check(works(), "works after waking");
	slowTill = 0; worst.clear(); alarm(0);
}
static const struct { const char *name; std::function<void()> run; } faults[] = {
	{"gone", [] { failing(kOnes, "all ones"); }}, {"frozen", [] { failing(kFrozen, "nothing changes"); }}, {"blank", blankConfig}, {"taken-out", takenOut}, {"unconfirmed", unconfirmed}, {"storm", stormy}, {"idleloss", idleLoss}, {"flaky", flaky}, {"settings", settings}, {"held", heldLine}, {"flood", flood}, {"stale", [] { failing(kStale, "old values"); }}, {"odd", [] { failing(kRandom, "nonsense"); }}, {"dear", dearAccess}, {"nomem", noMemory}, {"twice", twice}, {"empties", empties}, {"baddma", badDma}, {"stuckbit", stuckBit}, {"quietlink", quietLink}, {"slowfw", slowFirmware}, {"storage", permanent},
};
