// a codec that does not answer when macOS starts, only later, or never: the driver starts anyway and looks by itself
static bool turnOf()	// the timer, once
{
	if (!dev->codecDelay || !dev->codecDelay->armed) return false;
	waited += dev->codecDelay->ms * 1000; dev->codecDelay->armed = false; AnathemaHDADevice::codecTimer(dev, nullptr); return true;
}
static std::string state()	// everything the codec was told, and the engines with their numbers in the order they came
{
	std::string s; char b[160];
	for (auto &[nid, w] : chip.n) { snprintf(b, sizeof b, "%x:%x,%x,%x,%x,%x,%x,%x,%x,%x;", nid, w.ctl, w.eapd, w.power, w.sel, w.stream, w.fmt, w.unsol, w.out[0], w.in[0][0]); s += b; }
	for (int i = 0; i < ANA_HDA_ENGINES; i++) if (auto *e = dev->engines[i]) { snprintf(b, sizeof b, " %d=%s/%d/%d", i, e->name(), e->index_, e->tag); s += b; }
	return s;
}
static std::vector<IOAudioEngine *> outs() { std::vector<IOAudioEngine *> r; for (auto *s : IOAudioEngine::shown()) if (s == dev->engines[kAnaHDAOutput] || s == dev->engines[kAnaHDADigital]) r.push_back(s); return r; }
static int enginesThere() { int n = 0; for (auto *e : dev->engines) n += !!e; return n; }
static void nobody() { answers = 0; }
static void allLate()
{
	uint64_t t; int compared = 0, both = 0;
	// all machines: silent in three ways, then found after some looks: everything is as after a start where it answered at once
	for (auto &c : everyChip) for (int how = 0; how < 3; how++) {
		static const char *const names[] = { "answers no verb", "does not show up", "stops in the middle" };
		char n[80]; snprintf(n, sizeof n, "late, %08x %s", c.vid, names[how]); who = n;
		chip = c; newMachine(); if (!ok(dev->initHardware(badPCI), "no start")) continue;
		dev->engines[kAnaHDAOutput]->performAudioEngineStart(); std::string want = state(); dev->stop(badPCI); dev->release(); gone("the control");
		for (int server = 0; server < 2; server++) {
			chip = c; newMachine(); soundServer = server ? 731 : 0; IOAudioEngine::shown().clear();
			UInt16 *sts = (UInt16 *)(bad_regs + HDA_STATESTS); if (how == 1) *sts = 0; else answers = how ? 20 : 0;
			t = waited; if (!ok(dev->initHardware(badPCI), "the start fails, nobody would look again")) { dev->release(); gone("failed"); continue; }
			ok(waited - t < 300000, "the start takes %d ms", int((waited - t) / 1000)); ok(!enginesThere(), "%d engines without a codec", enginesThere());
			for (int i = 0; i < 1 + server * 3; i++) { t = waited + dev->codecDelay->ms * 1000; if (how == 2) answers = 20; ok(turnOf() && !enginesThere(), "look %d", i); ok(waited - t < 300000, "a look takes %d ms", int((waited - t) / 1000)); }
			chip = c; coefsAtPowerOn(); answers = -1; *sts = 1; ok(turnOf(), "it does not look"); ok(!dev->codecDelay->armed, "found, and still looking");
			if (!ok(dev->engines[kAnaHDAOutput], "it answers again, but there is no sound")) { dev->stop(badPCI); continue; }
			dev->engines[kAnaHDAOutput]->performAudioEngineStart(); compared += state() == want; ok(state() == want, "not as after a good start:\n%s\n%s", state().c_str(), want.c_str());
			ok(dev->r32(HDA_INTCTL) == dev->intctl && (dev->r32(HDA_GCTL) & HDA_GCTL_UNSOL), "without its interrupt");
			auto o = outs(); if (o.size() == 2) { both++; ok(o[server] == dev->engines[kAnaHDAOutput], "S/PDIF comes %s, macOS's sound is %s", server ? "last" : "first", server ? "up" : "not up"); }
			dev->stop(badPCI); dev->release(); gone("found late");
		}
	}
	soundServer = 0; if (!compared) { ok(false, "none of %d machines gets its sound", (int)everyChip.size()); return; }
	ok(compared == 6 * (int)everyChip.size(), "%d of %d as after a good start", compared, 6 * (int)everyChip.size()); ok(both > 0, "no machine with S/PDIF");

	auto start = [&] { chip = desktop; newMachine(); nobody(); ok(dev->initHardware(badPCI), "no start"); said.clear(); };
	who = "late, never"; start(); int n = 0; t = waited; while (n < 100 && turnOf()) n++;
	ok(n == 15 && !enginesThere(), "%d looks", n); ok(waited - t > 600000000, "all over after %d s", int((waited - t) / 1000000)); ok(lines("AnathemaHDA:") == 1, "%d lines in the log:\n%s", lines("AnathemaHDA:"), said.c_str());
	dev->performPowerStateChange(kIOAudioDeviceIdle, kIOAudioDeviceSleep, nullptr); answers = -1; dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceIdle, nullptr);
	ok(turnOf() && enginesThere(), "not looked for after a sleep"); dev->stop(badPCI); gone("never");

	who = "late, sleep"; start(); turnOf(); dev->performPowerStateChange(kIOAudioDeviceIdle, kIOAudioDeviceSleep, nullptr); ok(!dev->codecDelay->armed, "it looks while the machine sleeps");
	t = waited; dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceIdle, nullptr); ok(waited - t < 100000, "it holds the wake up for %d ms", int((waited - t) / 1000)); ok(!enginesThere(), "engines"); answers = -1; ok(turnOf() && enginesThere(), "not found after the wake");
	{ auto *out = dev->engines[kAnaHDAOutput]; out->performAudioEngineStart(); nap((UInt16 *)(bad_regs + HDA_STATESTS)); int h = 0; for (auto &[nid, w] : chip.n) if ((w.w >> 20 & 15) == 4) h += heardAt(nid) != kSilent; ok(h, "silent after the next sleep"); }
	// found late, then lost in use: the older cure takes over
	{ IOAudioControl *v = control(dev->engines[kAnaHDAOutput], 1); answers = 0; for (int i = 0; i < 20; i++) turn(v, v->hi - i % 5); ok(dev->asleep && dev->again->armed && !dev->codecDelay->armed, "lost later: nobody looks"); answers = -1; again(); ok(!dev->asleep, "not back"); }
	dev->stop(badPCI); gone("late, sleep");

	who = "late, stop"; start(); turnOf(); ok(dev->codecDelay->armed, "not looking"); IOTimerEventSource *was = dev->codecDelay; was->retain(); dev->stop(badPCI);
	ok(!was->armed && !dev->codecDelay, "the timer outlives the driver"); answers = -1; AnathemaHDADevice::codecTimer(dev, nullptr); ok(!enginesThere(), "engines after the end"); dev->release(); gone("stopped while looking");
	who = "late, ending"; start(); answers = -1; dev->ending = true; turnOf(); ok(!enginesThere() && !dev->codecDelay->armed, "engines on a driver that is being unloaded"); dev->ending = false; dev->stop(badPCI); gone("ending");

	who = "late, pulled out"; start(); turnOf(); { UInt8 cfg[256]; memcpy(cfg, badPCI->cfg, 256); memset(badPCI->cfg, 0xff, 256); memset(bad_regs, 0xff, sizeof bad_regs); uint64_t cost = 0;
	  for (n = 0; n < 100; n++) { t = waited + dev->codecDelay->ms * 1000; if (!turnOf()) break; cost += waited - t; }
	  ok(!cost, "looking at a card that is gone takes %d ms", int(cost / 1000)); ok(n == 14 && !enginesThere() && badPCI->cfg[4] == 0xff, "%d looks at a card that is gone", n); dev->stop(badPCI); dev->release(); dev = nullptr; }

	who = "late, no memory"; int refused = 0;
	for (int k = 1; k < 200; k++) { start(); answers = -1; failAlloc = k; turnOf(); bool hit = !failAlloc; failAlloc = 0; refused += hit;
		if (hit && !dev->engines[kAnaHDAOutput]) { ok(dev->codecDelay->armed, "refusal %d: nobody looks again", k); turnOf(); ok(dev->engines[kAnaHDAOutput], "refusal %d: not found at the next look", k); }
		dev->stop(badPCI); dev->release(); gone("no memory"); ok(badPCI->refs == 1, "refusal %d: %d holders", k, badPCI->refs); if (!hit) break; }
	ok(refused > 6, "only %d things were refused", refused);

	who = "late, nonsense"; srand(5); int found = 0;
	for (int i = 0; i < 1500; i++) {
		chip = everyChip[i % everyChip.size()]; newMachine(); nobody(); ok(dev->initHardware(badPCI), "no start");
		for (int k = 0; k < 4; k++) { nonsense = i % 3 ? 1 + i % 60 : 0; answers = i % 2 ? rand() % 900 : -1; t = waited + dev->codecDelay->ms * 1000; alarm(20); if (!turnOf()) break; alarm(0); if (!ok(waited - t < 3000000, "round %d: a look takes %d ms", i, int((waited - t) / 1000))) break; }
		alarm(0); found += enginesThere() > 0; dev->stop(badPCI); dev->release(); gone("nonsense");
	}
	nonsense = 0; answers = -1; ok(found > 300, "found in %d rounds only", found);

	// beside a display codec that answers: its sound goes on, and is not cut while it plays
	who = "late, beside a screen"; chip = desktop; setDisplay(kIntel); dev = nullptr; mute = true; screen(6, eld("DELL S2340L", false, { kStereo }));
	if (ok(boot(5), "no start")) {
		settle(500); auto *e = shown("DELL S2340L"); plays("alone", e, 6); ok(dev->codecDelay->armed, "nobody looks for the analog one"); int r = resets; turnOf(); turnOf(); ok(resets == r && shown("DELL S2340L") == e, "the screen's sound is disturbed for nothing"); plays("while looking", e, 6);
		mute = false; turnOf(); ok(resets == r && dev->codecDelay->armed && !dev->engines[kAnaHDAOutput], "the screen's sound is cut"); plays("while it plays", e, 6);
		if (e) e->stopAudioEngine(); turnOf(); auto *out = dev->engines[kAnaHDAOutput]; ok(out && !dev->codecDelay->armed, "the analog output does not come");
		if (out) { out->startAudioEngine(); settle(500); speaker("found beside a screen"); plays("after it", shown("DELL S2340L"), 6); sleepAndWake({ out }); settle(4000); speaker("after sleep"); ok(shown("DELL S2340L"), "no screen after sleep"); } clean(); dev->stop(booted);
	}
	mute = false; dev = nullptr; displayAt = 0; chip = desktop;
}
