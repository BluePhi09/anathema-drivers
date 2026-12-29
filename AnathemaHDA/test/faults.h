// a chip that is lost, stuck, talks nonsense, or whose driver is stopped or gets no memory
static UInt8 bad_regs[0x4000]; static IOPCIDevice *badPCI;
static void newMachine()
{
	nextPhysical = 0x10000000;
	memset(bad_regs, 0, sizeof bad_regs); corbDone = 0; said.clear(); answers = -1; thereAfter = 0; nonsense = 0;
	badPCI = new IOPCIDevice; badPCI->bar = bad_regs; badPCI->configWrite16(0, 0x8086);
	*(UInt16 *)(bad_regs + HDA_GCAP) = 0x4401; *(UInt16 *)(bad_regs + HDA_STATESTS) = 1; bad_regs[HDA_CORBSIZE] = bad_regs[HDA_RIRBSIZE] = 0x42;
	coefsAtPowerOn(); dev = new AnathemaHDADevice;
}
static void gone(const char *when)	// nothing of it may write into memory now
{
	ok(!(*(UInt32 *)(bad_regs + HDA_GCTL) & HDA_GCTL_CRST) && !(bad_regs[HDA_CORBCTL] & HDA_CORBCTL_CORBRUN) && !(bad_regs[HDA_RIRBCTL] & HDA_RIRBCTL_RIRBDMAEN) && !*(UInt32 *)(bad_regs + HDA_INTCTL),
	   "%s: the controller still works (GCTL %x, CORBCTL %x, RIRBCTL %x)", when, *(UInt32 *)(bad_regs + HDA_GCTL), bad_regs[HDA_CORBCTL], bad_regs[HDA_RIRBCTL]);
	dev = nullptr;
}
static int lines(const char *what) { int n = 0; for (size_t at = 0; (at = said.find(what, at)) != std::string::npos; at++) n++; return n; }
static void again() { if (dev->again->armed) { dev->again->armed = false; AnathemaHDADevice::againTimer(dev, dev->again); } }
static auto amps() { std::map<int, std::vector<int>> a; for (auto &[nid, w] : chip.n) { a[nid] = { w.out[0], w.out[1], (int)w.ctl }; for (auto &i : w.in) { a[nid].push_back(i[0]); a[nid].push_back(i[1]); } } return a; }
// a volume or a mute that the codec does not take is not reported as done, on every machine: macOS and the codec keep the old one
static void refused()
{
	int checked[3] = {}, kept = 0;
	for (auto &c : everyChip) for (int e = 0; e < ANA_HDA_ENGINES; e++) for (int kind = 1; kind <= 2; kind++) {
		who = "refused"; chip = c; newMachine(); if (!ok(dev->initHardware(badPCI), "no start")) return;
		AnathemaHDAEngine *en = dev->engines[e]; IOAudioControl *k = control(en, kind);
		if (!k) { dev->stop(badPCI); continue; }
		en->performAudioEngineStart();
		SInt32 before = kind == 1 ? k->hi - 3 : 0, now = kind == 1 ? k->hi - 9 : 1;
		if (!ok(turn(k, before) && k->v == before, "engine %d control %d: a codec that answers is not believed", e, kind)) continue;
		auto was = amps(); ok(turn(k, now) && k->v == now, "engine %d control %d: the second is not taken", e, kind);
		std::vector<int> parts; for (auto &[nid, a] : amps()) if (a != was[nid]) parts.push_back(nid);
		if (!ok(!parts.empty(), "engine %d control %d changes nothing in the codec", e, kind)) continue;
		ok(turn(k, before), "not back"); was = amps(); said.clear();
		for (int nid : parts) {
			dead = nid; ok(!turn(k, now) && k->v == before, "engine %d control %d: done, says the driver, and part %02x did not answer", e, kind, nid); dead = 0;
			ok(amps() == was, "engine %d control %d: other parts of the codec keep what was refused", e, kind); ok(!dev->asleep, "taken for lost");
			ok(turn(k, now) && turn(k, before) && amps() == was, "engine %d control %d: not taken when it answers again", e, kind); checked[kind]++;
		}
		ok(lines("refused") == (int)parts.size(), "%d lines", lines("refused"));
		// while macOS sleeps a setting is kept, and the codec has it after the wake
		dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr); ok(turn(k, now), "asleep: refused"); dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceActive, nullptr);
		SInt32 is = kind == 1 ? (en->input() ? dev->inputs[en->jack].gain : dev->volumes[en->way()]) : en->input() ? dev->inputs[en->jack].muted : e == kAnaHDALine ? dev->lineMuted : dev->muted; ok(is == now, "asleep: forgotten"); kept++;
		// lost and given up: nobody will give it to the codec any more
		answers = 0; UInt32 none; for (int i = 0; i < 30 && !dev->asleep; i++) dev->command(0x000f0000, &none); ok(dev->asleep && turn(k, before), "looked for: refused");
		for (int i = 0; i < 50; i++) again(); ok(!dev->again->armed && !turn(k, now) && k->v == before, "engine %d control %d: done, on a codec that is given up", e, kind); answers = -1;
		dev->stop(badPCI);
	}
	ok(checked[1] > 20 && checked[2] > 20 && kept > 40, "only %d volumes, %d mutes, %d sleeps", checked[1], checked[2], kept);
	if (only) printf("refused: %d volumes, %d mutes on %d machines, %d sleeps\n", checked[1], checked[2], (int)everyChip.size(), kept);
}
static void switchedOff()	// anx_off=hda: the device stays as the firmware left it, one line says why
{
	who = "switched off"; offArg = "nvidia,hda"; chip = desktop; newMachine(); badPCI->cfgReads = 0;
	static UInt8 regs[0x4000], cfg[256]; memcpy(regs, bad_regs, sizeof regs); memcpy(cfg, badPCI->cfg, sizeof cfg);
	ok(!dev->initHardware(badPCI), "it starts"); ok(!badPCI->cfgReads && !badPCI->asked && !memcmp(cfg, badPCI->cfg, sizeof cfg) && !memcmp(regs, bad_regs, sizeof regs), "the device was touched");
	ok(said == "Anathema: driver hda left out (anx_off)\n", "it says: %s", said.c_str());
	offArg = "hda700,xhda,nvidia"; chip = desktop; newMachine(); ok(dev->initHardware(badPCI), "another driver's name leaves it out"); offArg = nullptr;
}
static void allFaults()
{
	const Codec good = desktop; uint64_t t;
	quiet = !only; switchedOff();
	refused(); chip = good;
	// the interrupt line stays up: off after a few looks, on again after pauses that grow, one line in the log
	who = "stuck interrupt"; chip = good; newMachine(); ok(dev->initHardware(badPCI), "no start");
	AnathemaHDAEngine *out = dev->engines[kAnaHDAOutput]; out->performAudioEngineStart();
	UInt32 on = dev->intctl; int pause = 0;
	for (int i = 0; i < 20; i++) {
		*(UInt32 *)(bad_regs + HDA_INTSTS) = on | HDA_INTSTS_CIS;
		if (AnathemaHDADevice::interruptFilter(dev, dev->irq)) AnathemaHDADevice::interrupt(dev, dev->irq, 1);
		if (!ok(!dev->r32(HDA_INTCTL), "still on after look %d", i)) break;
		ok(dev->again->armed && dev->again->ms >= pause && dev->again->ms <= 1000, "pause of %d ms after %d", dev->again->ms, pause); pause = dev->again->ms;
		again(); ok(dev->r32(HDA_INTCTL) == on, "not on again");
	}
	ok(lines("does not go away") == 1, "%d lines", lines("does not go away"));
	// all ones: no interrupt of ours, no time stamps
	*(UInt32 *)(bad_regs + HDA_INTSTS) = 0xffffffff; UInt32 turns = out->wraps; memset((void *)(dev->regs + out->sd(0)), 0xff, 0x20);
	ok(!AnathemaHDADevice::interruptFilter(dev, dev->irq) && out->wraps == turns, "takes all ones for its interrupt");
	ok(out->getCurrentSampleFrame() < 65536, "a position outside the ring");
	*(UInt32 *)(bad_regs + HDA_INTSTS) = 0; memset((void *)(dev->regs + out->sd(0)), 0, 0x20);

	// messages without end that announce nothing: they go off, sound and jacks go on by the timer, and they come on again
	for (int how = 0; how < 4; how++) {
		static const char *names[] = { "storm", "storm, then sleep", "storm, then stop", "storm, then lost" };
		who = names[how]; chip = good; newMachine(); badPCI->msi = true; badPCI->configWrite16(0x62, 0x81);
		ok(dev->initHardware(badPCI), "no start"); out = dev->engines[kAnaHDAOutput]; out->performAudioEngineStart(); on = dev->intctl; said.clear();
		auto message = [&] { if (AnathemaHDADevice::interruptFilter(dev, dev->irq)) AnathemaHDADevice::interrupt(dev, dev->irq, 1); };
		auto sent = [&] { return badPCI->configRead16(0x62) & 1; };
		for (int i = 0; i < 3000; i++) { message(); waited += 1000; }	// 1000 a second for three seconds: no storm
		ok(sent() && !lines("without end"), "1000 a second are taken for a storm");
		int came = 0; while (came < 20000 && sent()) { message(); waited += 50; came++; }
		ok(!sent() && !dev->r32(HDA_INTCTL) && came < 9000, "still on after %d messages", came);
		if (how == 1) { dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr); ok(sent() && !dev->resting, "asleep with its messages off"); dev = nullptr; continue; }
		if (how == 2) { dev->stop(badPCI); ok(sent(), "the next driver finds its messages off"); gone("after stop"); continue; }
		if (how == 3) {
			IOAudioControl *vol = control(out, 1); answers = 0; for (int i = 0; i < 50; i++) turn(vol, vol->hi - i % 5);
			answers = -1; for (int i = 0; i < 5 && dev->asleep; i++) again();
			ok(!dev->asleep && sent() && dev->r32(HDA_INTCTL) == dev->intctl, "back, but without its interrupt"); dev = nullptr; continue;
		}
		UInt32 turnsBefore = out->wraps; *(UInt32 *)(bad_regs + HDA_INTSTS) = 1u << out->index; bad_regs[out->sd(HDA_SD_STS)] = HDA_SD_STS_BCIS;
		again(); ok(out->wraps > turnsBefore, "no time stamps while its messages are off");
		*(UInt32 *)(bad_regs + HDA_INTSTS) = 0; bad_regs[out->sd(HDA_SD_STS)] = 0; dev->stuck = false;
		out->performAudioEngineStop(); out->performAudioEngineStart(); ok(!dev->r32(HDA_INTCTL), "a new sound switches them on again");
		int first = 0, second = 0;
		while (!sent() && first < 5000) { waited += 10000; again(); first++; }
		ok(sent() && dev->r32(HDA_INTCTL) == on && first > 50 && first < 150, "on again after %d looks", first);
		for (came = 0; came < 20000 && sent(); came++) { message(); waited += 50; }
		while (!sent() && second < 5000) { waited += 10000; again(); second++; }
		ok(second > first * 3 / 2, "the second rest is not longer: %d, %d", first, second);
		ok(!dev->again->armed && lines("without end") == 1, "timer %d, %d lines", dev->again->armed, lines("without end"));
	}

	// it is lost while it plays, and comes back after a while
	for (int how = 0; how < 2; how++) {
		who = how ? "lost for good" : "lost in use"; chip = good; newMachine(); ok(dev->initHardware(badPCI), "no start");
		out = dev->engines[kAnaHDAOutput]; out->performAudioEngineStart(); IOAudioControl *vol = control(out, 1); said.clear();
		answers = 0; t = waited; spun = 0;
		for (int i = 0; i < 50; i++) turn(vol, vol->hi - i % 5);
		ok(waited - t < 400000 && spun < 40000, "50 volume keys take %d ms, %d of them busy", int((waited - t) / 1000), int(spun / 1000));
		ok(lines("does not answer any more") == 1, "%d lines", lines("does not answer any more"));
		t = waited; for (int i = 0; i < 3; i++) again(); ok(waited - t < 1500000, "looking three times takes %d ms", int((waited - t) / 1000));
		if (!how) {
			answers = -1; again();
			ok(!dev->asleep && (dev->r8(out->sd(HDA_SD_CTL)) & HDA_SD_CTL_RUN), "what played does not go on");
			std::vector<int> pins; int heard = 0; for (auto &[nid, w] : chip.n) if ((w.w >> 20 & 15) == 4 && heardAt(nid) != kSilent) heard++;
			ok(heard, "silent after it came back"); ok(!dev->again->armed, "still looking");
		} else { for (int i = 0; i < 50; i++) again(); ok(!dev->again->armed, "it is looked for without end"); }
		answers = -1;
	}

	// its power was gone in use and took its addresses along: they are written back, those of another card in its place are not.
	// It stays away for longer than it is looked for: the next sound finds it
	for (int how = 0; how < 3; how++) {
		who = how == 0 ? "addresses lost" : how == 1 ? "another card in its place" : "back after it was given up"; chip = good; newMachine();
		badPCI->configWrite32(0x10, 0x81100004); badPCI->configWrite16(4, 0x406); badPCI->configWrite32(0x2c, 0x12345678);
		badPCI->addressed = [] { answers = -1; };
		ok(dev->initHardware(badPCI), "no start"); out = dev->engines[kAnaHDAOutput]; out->performAudioEngineStart(); IOAudioControl *vol = control(out, 1); said.clear();
		answers = 0; memset(badPCI->cfg + 4, 0, 0x28); if (how == 1) badPCI->configWrite16(2, 0x4321); if (how == 2) badPCI->configWrite32(0, 0xffffffff);
		for (int i = 0; i < 20; i++) turn(vol, vol->hi - i % 5);
		again();
		if (how == 0) ok(!dev->asleep && badPCI->configRead32(0x10) == 0x81100004 && badPCI->configRead16(4) & 2, "not back (address %x)", badPCI->configRead32(0x10));
		if (how == 1) ok(dev->asleep && !badPCI->configRead32(0x10), "the other card got the address %x", badPCI->configRead32(0x10));
		if (how == 2) {
			for (int i = 0; i < 50; i++) again();
			ok(dev->asleep && !dev->again->armed, "not given up"); ok(out->performAudioEngineStart() && dev->again->armed, "a sound does not make it look"); again(); ok(!dev->again->armed, "looks more than once for a sound");
			badPCI->configWrite32(0, 0x8086); out->performAudioEngineStart(); again(); ok(!dev->asleep && !out->performAudioEngineStart(), "the next sound does not find it");
		}
		answers = -1;
	}

	// one register read in five is anything at all while it wakes and a sound begins. Afterwards, without another sleep, the
	// next sound is heard: the line out is not left without power, its converter or its stream
	who = "odd reads at the wake"; int deafRounds = 0; oddCount = 0;
	for (int i = 0; i < 400; i++) {
		chip = good; newMachine(); ok(dev->initHardware(badPCI), "no start"); out = dev->engines[kAnaHDAOutput]; out->performAudioEngineStart();
		std::map<int, int> before; for (auto &[nid, w] : chip.n) if ((w.w >> 20 & 15) == 4 && (w.ctl & 0x40)) before[nid] = heardAt(nid);
		inBetween = [] { oddReads = getenv("ODD") ? atoi(getenv("ODD")) : 20; }; oddState = (getenv("SEED") ? atoi(getenv("SEED")) : 1) * 1000 + i; t = waited; nap((UInt16 *)(bad_regs + HDA_STATESTS)); inBetween = nullptr;
		for (int k = 0; k < 3; k++) again();
		ok(waited - t < 8000000, "round %d: the wake takes %d ms", i, int((waited - t) / 1000));
		oddReads = 0; for (int k = 0; k < 6; k++) again();
		if (i % 2 || out->refused) { out->performAudioEngineStop(); out->performAudioEngineStart(); }	// a new sound, or the one that went on by itself
		bool same = !dev->asleep && (dev->r32(HDA_GCTL) & HDA_GCTL_CRST) && (dev->r8(out->sd(HDA_SD_CTL)) & HDA_SD_CTL_RUN);
		for (auto &[nid, gain] : before) same &= heardAt(nid) == gain;
		if (!same && getenv("WHY")) { printf("WHY %d asleep %d imm %d gctl %x ctl %x:", i, dev->asleep, dev->immediate, dev->r32(HDA_GCTL), dev->r8(out->sd(HDA_SD_CTL)));
			for (auto &[nid, gain] : before) { Node &w = chip.n[nid]; printf(" %02x %d->%d ctl %x eapd %x pw %d sel %d out %02x", nid, gain, heardAt(nid), w.ctl, w.eapd, w.power, w.sel, w.out[0]); } puts(""); }
		deafRounds += !same; dev->stop(badPCI); dev->release(); dev = nullptr;
	}
	ok(oddCount > 400, "only %llu odd reads", oddCount); ok(!deafRounds, "%d of 400 wakes leave it silent or at another volume", deafRounds);

	// stopped, twice, and started without success
	who = "stop"; chip = good; newMachine(); ok(dev->initHardware(badPCI), "no start"); dev->engines[kAnaHDAOutput]->performAudioEngineStart();
	dev->stop(badPCI); dev->stop(badPCI); t = waited; UInt32 r; ok(!dev->command(0x000f0000, &r) && waited == t, "a verb after the end");
	dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr); dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceActive, nullptr);
	dev->release(); gone("stopped");
	who = "failed start"; chip = good; newMachine(); for (auto &[nid, w] : chip.n) if (!(w.w >> 20 & 15)) w.w |= 15u << 20; t = waited; ok(!dev->initHardware(badPCI), "starts with a codec that has no output"); ok(waited - t < 2000000, "takes %d ms", int((waited - t) / 1000));
	dev->release(); gone("a start that failed");

	// unloaded by hand: the next load finds the device, wherever it sits, and what macOS can reset is left to macOS
	who = "loaded again";
	for (int where = 0; where < 6; where++) {
		static const char *const place[] = {"on bus 0", "with a reset of its own", "behind a bridge", "not at full power", "pulled out", "a driver only tried"};
		chip = good; newMachine(); IOPCIBridge bus = {}; IOPCIDevice port = {}; bus.above = where == 2 ? &port : nullptr;
		badPCI->above = &bus; badPCI->below = dev; badPCI->power = 2; badPCI->flr = where == 1;
		ok(dev->initHardware(badPCI), "no start"); dev->ending = where != 5; dev->stop(badPCI);
		if (where == 3) badPCI->power = 0;
		badPCI->ending = where == 4; dev->detach(badPCI);
		ok(badPCI->asked == (where == 0), "%s: %d resets asked for", place[where], badPCI->asked);
		badPCI->power = 2; if (where != 3) ok(!badPCI->getResources(), "%s: the next load finds no device", place[where]);
		dev->release(); gone("unloaded");
	}

	// nonsense from the codec, silence after some verbs, memory that runs out
	who = "nonsense"; srand(getenv("SEED") ? atoi(getenv("SEED")) : 3);
	for (int i = 0; i < 1500; i++) {
		chip = everyChip[i % everyChip.size()]; newMachine(); nonsense = i % 3 ? 1 + i % 60 : 0; if (i % 5 == 0) answers = rand() % 900; if (i % 7 == 0) failAlloc = 1 + rand() % 120;
		t = waited; alarm(20); bool up = dev->initHardware(badPCI);
		if (up) for (int k = 0; k < ANA_HDA_ENGINES; k++) if (dev->engines[k]) { dev->engines[k]->performAudioEngineStart(); if (IOAudioControl *v = control(dev->engines[k], 1)) turn(v, v->hi); dev->engines[k]->performAudioEngineStop(); }
		alarm(0); failAlloc = 0;
		if (!ok(waited - t < 6000000, "round %d takes %d ms", i, int((waited - t) / 1000))) break;
		dev->stop(badPCI); dev->release(); gone("nonsense");
	}
	nonsense = 0; answers = -1; chip = good;

	// macOS plays through the first output at a start and through the last to come after a reload: both must be the built-in one, under the numbers it knows
	who = "loaded anew"; int both = 0;
	for (auto &c : everyChip) {
		chip = c; newMachine();
		for (UInt32 round = 0, was[ANA_HDA_ENGINES] = {}; round < 3; round++) {
			auto &shown = IOAudioEngine::shown(); shown.clear(); std::vector<IOAudioEngine *> outs;
			if (!ok(dev->initHardware(badPCI), "no start")) break;
			AnathemaHDAEngine **e = dev->engines;
			for (auto *s : shown) if (s == e[kAnaHDAOutput] || s == e[kAnaHDADigital]) outs.push_back(s);
			if (outs.size() == 2) { both += !round; ok(outs[round ? 1 : 0] == e[kAnaHDAOutput], "%x, start %d: S/PDIF comes %s the built-in output", c.vid, round, round ? "after" : "before"); }
			for (int i = 0; i < ANA_HDA_ENGINES; i++) if (e[i]) { ok(!round || was[i] == e[i]->index_, "%x, start %d: engine %d has number %d, not %d", c.vid, round, i, e[i]->index_, was[i]); was[i] = e[i]->index_; }
			dev->stop(badPCI); dev->release(); gone("loaded anew"); if (round < 2) coefsAtPowerOn(); dev = new AnathemaHDADevice;
		}
	}
	ok(both > 0, "no machine has S/PDIF"); if (only) printf("loaded anew: %d of %d machines have S/PDIF too\n", both, (int)everyChip.size());
	chip = good;

	// each single thing the start asks for is refused once
	who = "no memory";
	for (int after = 0; after < 2; after++) for (int n = 1;; n++) {
		newMachine(); if (after) badPCI->setProperty("AnathemaHDA was here", true); failAlloc = n; bool up = dev->initHardware(badPCI); const bool refused = !failAlloc; failAlloc = 0;
		ok(up || lines("AnathemaHDA:") > 0, "refusal %d: the start fails without a word", n);
		if (up) dev->stop(badPCI);
		dev->release(); gone("no memory");
		ok(badPCI->refs == 1, "refusal %d: the PCI device has %d holders afterwards, not 1", n, badPCI->refs);
		if (!refused) { ok(n > 6, "only %d things were refused", n - 1); break; }
	}
}
