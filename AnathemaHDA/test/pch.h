// Intel's 700 series on-package controller, 8086:51ca: class 0401, a sound processor that may hold the streams, resets
// that may get lost. What it does wrong on purpose comes from the unknowns in the data sheet, not from a real one
struct Pch { bool on, losesResets, lostTakesImmediate, silent, up; int tooEarly, gatingWritten; UInt32 gating, gatingAtReset; };
static Pch pch;
static const UInt32 kGating = 0x803f01f9;	// 335193 p. 254, the default of config 48h
enum { kPPCTLAt = 0x804 };
static bool pchTurn()	// true: it answers nothing now
{
	if (!pch.on || !dev || !dev->regs) return false;
	bool now = dev->r32(HDA_GCTL) & HDA_GCTL_CRST; UInt32 g = dev->pci->configRead32(0x48);
	if (g != pch.gating) { pch.gatingWritten++; pch.gating = g; }
	if (!now && pch.up) {
		bool runs = (dev->r8(HDA_CORBCTL) & HDA_CORBCTL_CORBRUN) || (dev->r8(HDA_RIRBCTL) & HDA_RIRBCTL_RIRBDMAEN);
		for (int i = 0; i < 16; i++) runs |= dev->r8(0x80 + 0x20 * i) & HDA_SD_CTL_RUN;
		pch.tooEarly += runs; pch.gatingAtReset = g; pch.silent = pch.losesResets && (g & 0x40);
	}
	if (!now) for (int i = 0x40; i < 0x60; i++) bad_regs[i] = i == HDA_CORBSIZE || i == HDA_RIRBSIZE ? 0x42 : 0;	// the rings' registers go back to their defaults
	pch.up = now;
	for (int i = 0; now && i < 16; i++)
		if ((dev->r8(0x80 + 0x20 * i) & HDA_SD_CTL_RUN) && !(dev->r32(kPPCTLAt) & 1u << i)) dev->w32(0x84 + 0x20 * i, dev->r32(0x84 + 0x20 * i) + 64);
	return pch.silent && ((dev->r8(HDA_CORBCTL) & HDA_CORBCTL_CORBRUN) || pch.lostTakesImmediate);
}
static void newPch(UInt32 id = 0x51ca8086)
{
	chip = desktop; newMachine(); pch = {}; pch.on = true; pch.gating = kGating;
	badPCI->configWrite32(0, id); badPCI->configWrite32(0x48, kGating);
	bad_regs[HDA_VMAJ] = 1; *(UInt16 *)(bad_regs + HDA_GCAP) = 0x9701; *(UInt16 *)(bad_regs + 0x14) = 0xc00;
	*(UInt32 *)(bad_regs + 0xc00) = 0x20800; *(UInt32 *)(bad_regs + 0x800) = 0x30500; *(UInt32 *)(bad_regs + 0x500) = 0x10000;
}
static UInt32 &ppctl() { return *(UInt32 *)(bad_regs + kPPCTLAt); }
static void look() { if (dev->silentDelay->armed) { dev->silentDelay->armed = false; AnathemaHDADevice::silentTimer(dev, dev->silentDelay); } }
static void nap() { dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr); hostDelay(); }
static void wakeUp() { dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceActive, nullptr); }
static void unload(const char *when) { dev->stop(badPCI); hostDelay(); gone(when); }
static bool taken(const std::string &plist, UInt32 id, UInt32 cls)	// one personality takes it if all its keys fit
{
	bool any = false; size_t at = 0;
	for (;;) {
		size_t p = plist.find("<key>IOPCIPrimaryMatch</key>", at), c = plist.find("<key>IOPCIClassMatch</key>", at), n = p < c ? p : c; UInt32 v, m;
		if (n == std::string::npos) return any;
		if (sscanf(plist.c_str() + plist.find("<string>", n), "<string>%x&amp;%x", &v, &m) == 2) any |= ((n == p ? id : cls) & m) == v;
		at = n + 10;
	}
}
static void allPch(const char *plistName)
{
	quiet = !only; static char text[8192]; FILE *f = fopen(plistName, "r"); if (f) { fread(text, 1, sizeof text - 1, f); fclose(f); }
	who = "matching"; const std::string plist = text;
	ok(taken(plist, 0x51ca8086, 0x04010001) && taken(plist, 0x51c88086, 0x04038000) && taken(plist, 0x51cf8086, 0x04010001), "the chip's ids are not taken");
	ok(!taken(plist, 0x51d08086, 0x04010001) && !taken(plist, 0x51c78086, 0x07800000) && !taken(plist, 0x51ca1022, 0x04010001) && !taken(plist, 0x24158086, 0x04010000), "takes a device that is another thing");
	ok(taken(plist, 0xa1708086, 0x04030001) && !taken(plist, 0xa1708086, 0x04010001), "class 0403 is not taken as before");

	for (int how = 0; how < 8; how++) {	// 1 resets get lost, 2 with it no immediate commands, 4 the firmware's rings and streams run
		static char name[80]; snprintf(name, sizeof name, "51ca, unknowns %d", how); who = name;
		if ((how & 3) == 2) continue;
		newPch(); pch.losesResets = how & 1; pch.lostTakesImmediate = how & 2; ppctl() = 0x40000000 | (how & 4 ? 0xffff : 0);
		*(UInt32 *)(bad_regs + HDA_GCTL) = 1; pch.up = true;	// the firmware had it running
		if (how & 4) { bad_regs[HDA_CORBCTL] = bad_regs[HDA_RIRBCTL] = 2; bad_regs[0x80] = bad_regs[0x160] = bad_regs[0x260] = 2; }
		if (!ok(dev->initHardware(badPCI), "no start")) continue;
		AnathemaHDAEngine *out = dev->engines[kAnaHDAOutput];
		for (int round = 0; round < 3; round++) {	// after the start, a sleep and a loss
			ok(!pch.tooEarly, "round %d: %d resets with something running", round, pch.tooEarly);
			ok(!ppctl(), "round %d: PPCTL %08x", round, ppctl());
			ok(!dev->immediate && !dev->asleep, "round %d: the rings are given up", round);
			ok(badPCI->configRead32(0x48) == kGating, "round %d: clock saving stays off", round);
			ok(how & 1 ? !(pch.gatingAtReset & 0x40) : !pch.gatingWritten, "round %d: config 48h written %d times", round, pch.gatingWritten);
			ok(out->performAudioEngineStart() == kIOReturnSuccess, "round %d: no sound", round);
			hostDelay(); hostDelay(); look(); ok(!lines("is silent"), "round %d: calls a stream silent that moves", round);
			if (round == 2) break;
			if (!round) { out->performAudioEngineStop(); nap(); } else { *(UInt32 *)(bad_regs + HDA_GCTL) = 0; dev->lost = dev->asleep = true; }
			pch.up = false; pch.silent = false; ppctl() = 0x4000ffff; *(UInt32 *)(bad_regs + HDA_GCTL) = 0; hostDelay();
			if (!round) wakeUp(); else ok(dev->bringBack(1), "does not come back");
		}
		ok(lines("clock saving off") == (how & 1), "%d lines about clock saving", lines("clock saving off"));
		unload("51ca unloaded"); ok(!pch.tooEarly, "unloaded with something running");
	}

	// a stream that goes elsewhere while all else is well: one line for each start, and none after a stop or a sleep
	who = "51ca, silent"; newPch(); ok(dev->initHardware(badPCI), "no start"); AnathemaHDAEngine *out = dev->engines[kAnaHDAOutput];
	ppctl() = 0xffff; bad_regs[out->sd(HDA_SD_LPIB)] = 0; out->performAudioEngineStart(); *(UInt32 *)(bad_regs + out->sd(HDA_SD_LPIB)) = 0; hostDelay(); look(); look();
	ok(lines("is silent") == 1 && lines("the sound processor has it"), "%d lines", lines("is silent")); out->performAudioEngineStop();
	out->performAudioEngineStart(); out->performAudioEngineStop(); look(); ok(lines("is silent") == 1, "silent after a stop");
	out->performAudioEngineStart(); nap(); ok(!dev->silentDelay->armed, "looks at a stream in the sleep"); unload("silent");

	// a list of extras that makes no sense: no hang, no write to a place it names
	who = "51ca, odd list";
	static const UInt32 odd[][2] = {{0xc00, 0x20c00}, {0xffff, 0}, {0xc02, 0x20800}, {0xc00, 0xffffffff}, {0xc00, 0x2fffc}, {0, 0}, {0x3ffc, 0x30000}, {8, 0x30000}};
	for (auto &o : odd) {
		newPch(); *(UInt16 *)(bad_regs + 0x14) = o[0]; *(UInt32 *)(bad_regs + 0xc00) = o[1]; ppctl() = 0x1234;
		ok(dev->initHardware(badPCI) && ppctl() == 0x1234, "%x %x: PPCTL %x", o[0], o[1], ppctl()); unload("odd list");
	}

	// not a controller at all, or without power: left as it is
	who = "51ca, something else";
	for (int how = 0; how < 3; how++) {
		newPch(); if (how == 0) bad_regs[HDA_VMAJ] = 2; if (how == 1) *(UInt16 *)bad_regs = 0x0701; if (how == 2) memset(bad_regs, 0xff, sizeof bad_regs);
		static UInt8 was[0x4000]; memcpy(was, bad_regs, sizeof was);
		ok(!dev->initHardware(badPCI) && lines("not an HD Audio controller"), "%d: starts", how); dev->release(); dev = nullptr;
		ok(!memcmp(was, bad_regs, sizeof was), "%d: its registers were written", how);
	}
	// silence from every codec, or all ones in the middle: it gives up in time and never leaves clock saving off
	for (int how = 0; how < 2; how++) {
		who = how ? "51ca, lost in use" : "51ca, no answer"; newPch(); uint64_t t = waited; if (!how) answers = 0;
		bool up = dev->initHardware(badPCI); ok(up, "no start"); ok(waited - t < 2000000, "takes %d ms", int((waited - t) / 1000));
		ok(badPCI->configRead32(0x48) == kGating, "clock saving stays off");
		if (!how) {	// clock saving is as it was after every look too
			for (int i = 0; i < 3; i++) { t = waited; waited += dev->codecDelay->ms * 1000; t = waited; dev->codecDelay->armed = false; AnathemaHDADevice::codecTimer(dev, nullptr); ok(waited - t < 2000000, "a look takes %d ms", int((waited - t) / 1000)); ok(badPCI->configRead32(0x48) == kGating && dev->codecDelay->armed, "after look %d", i); }
			answers = -1; dev->codecDelay->armed = false; AnathemaHDADevice::codecTimer(dev, nullptr); ok(dev->engines[kAnaHDAOutput] && !dev->codecDelay->armed, "not found when it answers");
			dev->stop(badPCI); dev->release(); gone("no answer"); continue;
		}
		pch.on = false; answers = 0; memset(bad_regs, 0xff, sizeof bad_regs); memset(badPCI->cfg, 0xff, 256); t = waited; dev->bringBack(1);
		ok(waited - t < 2000000 && badPCI->configRead32(0x48) == 0xffffffff, "a lost one takes %d ms", int((waited - t) / 1000)); dev = nullptr;
	}
	// nonsense in the registers and from the codec, answers that stop: no hang, clock saving as it was, nothing runs on
	who = "51ca, nonsense"; srand(5);
	for (int i = 0; i < 600; i++) {
		newPch(); pch.losesResets = i & 1; pch.lostTakesImmediate = i & 2; *(UInt32 *)(bad_regs + HDA_GCTL) = 1; pch.up = true;
		for (int k = 0; k < 40; k++) bad_regs[0x40 + rand() % 0x440] = rand();
		for (int k = 0; k < 20; k++) bad_regs[0x500 + rand() % 0x800] = rand();
		bad_regs[HDA_CORBSIZE] = bad_regs[HDA_RIRBSIZE] = 0x42; *(UInt16 *)(bad_regs + HDA_CORBWP) = 0; if (i % 3 == 0) nonsense = 1 + i % 60; if (i % 4 == 0) answers = rand() % 300;
		uint64_t t = waited; alarm(20); if (dev->initHardware(badPCI)) { dev->engines[kAnaHDAOutput] && dev->engines[kAnaHDAOutput]->performAudioEngineStart(); look(); nap(); wakeUp(); }
		ok(waited - t < 9000000, "round %d takes %d ms", i, int((waited - t) / 1000)); ok(badPCI->configRead32(0x48) == kGating, "round %d: clock saving %08x", i, badPCI->configRead32(0x48));
		dev->stop(badPCI); dev->release(); gone("nonsense"); nonsense = 0; answers = -1; alarm(0);
	}
	// any other controller: the same registers mean nothing there
	who = "0403"; newPch(0xa1708086); pch.losesResets = pch.lostTakesImmediate = false; ppctl() = 0xffff;
	ok(dev->initHardware(badPCI) && ppctl() == 0xffff && !pch.gatingWritten, "PPCTL %x, 48h written %d times", ppctl(), pch.gatingWritten); unload("0403");
	pch = {};
}
