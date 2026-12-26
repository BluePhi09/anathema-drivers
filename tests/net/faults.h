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
static void powerCycle() {            // it lost its power: everything in it is as at the start, IOPCIFamily gives it its addresses again
	faultAt = 0; fault = kFine; mangle(0, 0, 4); stuckIrq = false; qmpDo("\"system_reset\""); usleep(100000); setupDevice(command); if (irqMsi) *(volatile uint32_t *)(ram + msiPage) = 0;
}
static void nonsense() {              // in the memory the card writes to; the frames' buffers are data anyway
	std::vector<std::pair<uint64_t, uint64_t>> small; for (auto &l : live) if (l.second <= 65536) small.push_back(l);
	if (small.empty()) return;
	for (int i = 0; i < 8; i++) { auto &l = small[rnd() % small.size()]; uint32_t *w = (uint32_t *)(ram + l.first + (rnd() % (l.second / 4)) * 4); *w = oddValue(*w); }
}
static void use(unsigned ms, bool odd = false) {
	for (unsigned i = 0; i < ms; i += 10) { if (i % 200 == 0 && waiting.size() < 600) timed("outputPacket", [] { queueFrame(serial++); });
		if (odd) nonsense(); alarm(20); clockStep(10000000); pump(); sources(true, true); if (serviceAsked) drain(); }
}
static void fresh() { alarm(120); if (live.empty()) heap = heapBase; }
static void stopIt(const char *what, bool gone = false) {
	if (!drv) return;
	timed("stop", [&] { if (gone) { bool defer = false; drv->didTerminate(nub, 0, &defer); } drv->stop(nub); });
	for (auto *&s : drv->getWorkLoop()->src) if (s) { check(false, "%s: an event source is still on the work loop", what); s = NULL; }
	if (fault == kFine || fault == kFrozen) check(!master(), "%s: bus mastering off", what);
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
	for (unsigned t = 0; t < 15000 && !(drv->link & kIONetworkLinkActive); t += 50) go(50);
	go(1200); wire.clear(); up.clear(); uint32_t a = serial; serial += 20;
	for (uint32_t i = a; i < serial; i++) { queueFrame(i); inject(i); go(3); usleep(300); } for (int i = 0; i < 20; i++) { go(20); usleep(1000); }
	return countGood(wire, true, a, serial) == 20 && countGood(up, false, a, serial) == 20;
}
static void again(const char *what) { // the card is back: by itself is best, down and up must do
	drv->fq->flush(); drv->fq->stalled = false; bool self = works(), ok = self;
	if (!self) { upDown(false); upDown(true); ok = works(); }
	check(ok, "%s: works again%s", what, self ? " by itself" : ok ? ", but only after down and up" : ""); if (verbose || !self) printf("note  %s: back %s\n", what, self ? "by itself" : "only after down and up");
}
static void quietLog(const char *what, uint64_t from, unsigned most) { check(logged - from <= most, "%s: %llu lines in the log, at most %u", what, (unsigned long long)(logged - from), most); }

static void failing(Fault f, const char *name) {
	guards = true; signal(SIGALRM, noEnd); nextFault = f; command = ccfg(4, 2) & ~4u; std::string n = name; bool odd = f == kRandom; unsigned tries = odd ? 24 : 10;
	if (getenv("SEED")) for (int i = atoi(getenv("SEED")) * 1000; i > 0; i--) rnd();
	fresh(); if (!drv) { if (!startIt()) { check(false, "start()"); return; } upDown(true); }
	worst.clear(); check(works(), "before it");
	// in use
	uint64_t l = logged; stuckIrq = odd; breakIt(f); use(odd ? 300000 : 60000, odd); costs((n + " in use").c_str()); quietLog((n + " in use").c_str(), l, odd ? 400 : 12);
	powerCycle(); again((n + " in use").c_str()); costs((n + " in use, back").c_str());
	// asleep: gone, slow or odd when it wakes
	upDown(false); drv->setPowerState(0, drv); breakIt(f); l = logged; timed("setPowerState", [] { drv->setPowerState(1, drv); }); upDown(true); use(5000, odd); costs((n + " after waking").c_str());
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
	dear = 30; if (!drv && !startIt()) return check(false, "start() with slow registers"); upDown(false); worst.clear(); upDown(true);
	usualHeld = worst["enable"].asked; usualSpin = worst["enable"].spun; printf("note  dear: a healthy enable() spends %.1f ms on registers, %.1f ms at a time\n", usualHeld / 1e3, usualSpin / 1e3); worst.clear();
	failing(kFrozen, "nothing changes, slow registers"); dear = 1; usualHeld = usualSpin = 0;
}
static void noMemory() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (drv) { upDown(false); stopIt("stop()"); } unsigned k = 1, refused = 0;
	for (; k < 400; k++) { fresh(); powerCycle(); failed = 0; failAt = k; bool ok = startIt(); failAt = 0; if (!failed) { if (ok) stopIt("stop()"); break; } if (!ok) refused++; else { upDown(true); go(1500); upDown(false); stopIt("started without all it asked for"); } }
	check(k > 5 && k < 400 && refused, "%u things refused in turn, start() said no to %u", k - 1, refused);
	fresh(); powerCycle(); check(startIt(), "start() with memory again"); if (!drv) return; upDown(true); check(works(), "works with memory again");
	for (int i = 0; i < 40; i++) { inject(serial + 500000 + i); failAt = 1 + i % 2; go(4); usleep(500); } failAt = 0; check(works(), "works after frames without memory"); alarm(0);
}
static void twice() {
	guards = true; signal(SIGALRM, noEnd); command = ccfg(4, 2) & ~4u; if (!drv) { powerCycle(); if (!startIt()) return check(false, "start()"); upDown(true); }
	drv->stop(nub); stopIt("stop() twice, in use"); powerCycle(); fresh();
	for (int i = 0; i < 5; i++) { fresh(); check(startIt(), "start %d", i); if (!drv) return; upDown(true); check(works(), "start %d works", i); if (i & 1) upDown(false); stopIt("stop()", i == 2); }
	fresh(); startIt(); check(drv && !drv->getWorkLoop()->src[8], "started"); stopIt("never enabled"); fresh(); startIt(); upDown(true); alarm(0);
}
// ---- the card writes nonsense, writes twice or late, or its registers read 0 for a while: by QEMU itself (property x-fault of
// ~/anthem-work/driver-faults/HARNESS.md; without it this can't run), so index and descriptor go wrong as they do in macOS.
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
static void storm() {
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
	{"gone", [] { failing(kOnes, "all ones"); }}, {"frozen", [] { failing(kFrozen, "nothing changes"); }}, {"odd", [] { failing(kRandom, "nonsense"); }}, {"dear", dearAccess}, {"storm", storm}, {"nomem", noMemory}, {"twice", twice}, {"baddma", badDma}, {"stuckbit", stuckBit}, {"quietlink", quietLink}, {"slowfw", slowFirmware},{"storage", permanent},
};
