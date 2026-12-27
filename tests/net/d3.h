// SPDX-License-Identifier: MIT
// Sleep on a PC without S3 (shared/pci_d3.h): the card keeps its power and IOPCIFamily puts it into D3 after the driver's
// setPowerState(0), and back before setPowerState(1). QEMU's cards take their registers away in D3; here every access to them
// between the two is a fault, whatever it would read.
bool idleSleep;
static uint8_t pmAt() { UInt8 at = 0; nub->findPCICapability(kIOPCICapabilityIDPowerManagement, &at); return at; }
static unsigned powerState() { return ccfg(pmAt() + 4, 2) & 3; }
static uint32_t cfgCopy[64];
static void nubSleeps() { for (int i = 0; i < 64; i++) cfgCopy[i] = ccfg(i * 4, 4); if (nub->sleepState) { ccfgw(pmAt() + 4, nub->sleepState, 2); usleep(10000); } }
static void nubWakes() { if (nub->sleepState) { ccfgw(pmAt() + 4, 0x8000, 2); usleep(10000); } setupDevice(cfgCopy[1] & 0xffff); }

static void sleepInD3() {
	static const char *const wants[] = {"re", "rge", "e1000", "i219", "igb", "igc"};
	bool want = false; for (auto *w : wants) want |= !strcmp(w, chip->name);
	if (!pmAt()) return (void)printf("note  d3: this card has no power management\n");
	check(nub->sleepState == 0, "a PC with S3: the card stays as it was in sleep (D0)");
	down(); idleSleep = true; if (!up1()) return;
	if (nub->sleepState != 3) { check(!want, "asks for D3 in sleep"); idleSleep = false; down(); if (up1()) enable(); return; }
	ccfgw(pmAt() + 4, 3, 2); bool takes = powerState() == 3; ccfgw(pmAt() + 4, 0, 2); usleep(10000); setupDevice(ccfg(4, 2));
	if (!takes) printf("note  d3: this model's power register takes no D3: only what the driver asks for and leaves alone is tested\n");
	enable(); traffic("before the first sleep");
	auto nap = [&](const char *what, bool family) {        // family: it calls disable() before and enable() after, as macOS does for an interface that is up
		if (family) drv->disable(nif);
		drv->setPowerState(0, drv); bool m = master(); nubSleeps(); if (!chip->keeps) check(!m, "%s: bus mastering off before D3", what); if (takes) check(powerState() == 3, "%s: the card's power register says D3", what);
		regHits = 0; go(3000); drv->setPromiscuousMode(true); drv->setPromiscuousMode(false); drv->setMulticastMode(true); IOEthernetAddress a; drv->getHardwareAddress(&a); drv->setHardwareAddress(&a); go(1000);
		check(!regHits, "%s: no register is touched in D3 (%u were)", what, regHits); };
	auto wake = [&](bool family) { drv->setPowerState(1, drv); if (family) enable(); };
	for (int i = 0; i < 5; i++) { nap("sleep", true); nubWakes(); check(powerState() == 0, "awake: D0"); wake(true); traffic("after D3"); }
	nap("power lost in sleep", true); qmpDo("\"system_reset\""); usleep(100000); nubWakes(); wake(true); traffic("after D3 and a loss of power");
	for (uint32_t i = 0; i < 40; i++) queueFrame(serial + 700000 + i); nap("in the middle of traffic", true); nubWakes(); wake(true); wire.clear(); traffic("after a sleep in the middle of traffic");
	drv->disable(nif); nap("interface down", false); nubWakes(); drv->setPowerState(1, drv); regHits = 0; go(2000); check(!regHits, "awake, interface down: left alone"); enable(); traffic("up after waking");
	nap("interface left up", false); nubWakes(); wake(false); go(6000); traffic("after a sleep the interface was left up in");
	drv->disable(nif); drv->setPowerState(0, drv); drv->setPowerState(1, drv); enable(); traffic("after a sleep that was called off");
	struct { Fault f; const char *n; } bad[] = {{kOnes, "all ones"}, {kRandom, "nonsense"}, {kFrozen, "nothing changes"}};
	for (auto &b : bad) {
		std::string n = std::string("back from D3 with ") + b.n; nap(n.c_str(), true); nubWakes(); command = ccfg(4, 2); fresh(); alarm(600); breakIt(b.f); worst.clear();
		timed("setPowerState", [] { drv->setPowerState(1, drv); }); upDown(true); uint64_t l = logged; use(20000, b.f == kRandom); costs(n.c_str()); check(logged - l < 200, "%s: %llu lines in the log", n.c_str(), (unsigned long long)(logged - l));
		powerCycle(); again(n.c_str()); alarm(0); }
	guards = false;
	nap("stop in sleep", true); down(); nubWakes(); idleSleep = false; if (!up1()) return; enable(); traffic("started again after a stop in D3"); alarm(0);
}
