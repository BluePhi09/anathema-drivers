// A PC with a speaker inside and a line out, as Dell's OptiPlex 3040 has them: which one plays, what it is called, and the
// line out as a device of its own where it has a converter of its own. Asks only what macOS and an ear would.
static const int kSpk = 0x14, kLine = 0x1b, kHP = 0x21;
static UInt32 kISpk = kIOAudioSelectorControlSelectionValueInternalSpeaker, kILine = kIOAudioSelectorControlSelectionValueLine, kIHP = kIOAudioSelectorControlSelectionValueHeadphones, kESpk = kIOAudioSelectorControlSelectionValueExternalSpeaker;

static int streamAt(int nid, int depth = 0)	// the stream that is heard at a pin, 0: silence
{
	Node &w = chip.n[nid]; int type = w.w >> 20 & 15;
	if (heardAt(nid, depth) == kSilent) return 0;
	if (type == 0) return w.stream >> 4;
	if (type != 2) return streamAt(w.c[w.sel], depth + 1);
	for (size_t i = 0; i < w.c.size(); i++) if (amp(w.in[i][0], w.ai) != kSilent) if (int s = streamAt(w.c[i], depth + 1)) return s;
	return 0;
}
static void go(int ms = 10000)	// the timers, for that long
{
	for (uint64_t end = waited + ms * 1000; dev->jackDelay->armed;) {
		if (waited + dev->jackDelay->ms * 1000 > end) { if (waited < end) { dev->jackDelay->ms -= (end - waited) / 1000; waited = end; } return; }
		waited += dev->jackDelay->ms * 1000; dev->jackDelay->armed = false; AnathemaHDADevice::jackTimer(dev, nullptr);
	}
	waited += 1000;
}
static void event(int pin, bool in)
{
	Node &w = chip.n[pin]; w.plugged = in;
	if ((w.pin & 4) && (w.unsol & 0x80) && !dev->immediate) {	// a report comes by the rings only
		 dev->unsolFrom[dev->unsolWrite % 16] = 0; dev->unsol[dev->unsolWrite++ % 16] = (UInt32)(w.unsol & 0x3f) << 26; }
	AnathemaHDADevice::interrupt(dev, nullptr, 0);
}
static void rings() { if (dev->ringsDelay->armed) { dev->ringsDelay->armed = false; AnathemaHDADevice::ringsTimer(dev, nullptr); go(); } }
static void jackTo(int pin, bool in) { event(pin, in); go(); }
static AnathemaHDAEngine *mainOut() { return dev->engines[kAnaHDAOutput]; }
static AnathemaHDAEngine *lineOut()
{
	AnathemaHDAEngine *r = nullptr;
	for (int i = 0; i < ANA_HDA_ENGINES; i++) if (dev->engines[i] && !strcmp(dev->engines[i]->name(), "Line Out")) { ok(!r, "two line outs"); r = dev->engines[i]; }
	if (r) { bool listed = false; for (auto *o : dev->audioEngines->v) listed |= o == r; ok(listed, "the line out is not in macOS's list"); ok(r->index_ == 15, "its number is %d", r->index_); }
	return r;
}
static bool begin(const char *name, bool plugged)
{
	who = std::string("line out, ") + name; deaf = 0; newMachine(); for (auto &[n, w] : chip.n) w.plugged = false; chip.n[kLine].plugged = plugged;
	if (!ok(dev->initHardware(badPCI), "the driver does not start")) return false;
	go(); mainOut()->startAudioEngine(); return true;
}
static void sleepNow(bool plugged)
{
	std::vector<AnathemaHDAEngine *> on; for (auto *e : dev->engines) if (e && e->started) on.push_back(e);
	for (auto *e : on) e->performAudioEngineStop();
	dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr);
	memset(bad_regs, 0, 0x100); *(UInt16 *)(bad_regs + HDA_GCAP) = 0x4401; *(UInt16 *)(bad_regs + HDA_STATESTS) = 1; bad_regs[HDA_CORBSIZE] = bad_regs[HDA_RIRBSIZE] = 0x42; corbDone = 0;
	for (auto &[nid, w] : chip.n) { Node f; f.w = w.w; f.pin = w.pin; f.ai = w.ai; f.ao = w.ao; f.pcm = w.pcm; f.c = w.c; f.plugged = nid == kLine ? plugged : w.plugged; w = f; }
	dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceActive, nullptr);
	for (auto *e : on) e->performAudioEngineStart();
	go();
}
static int level(int pin) { return heardAt(pin); }
#define SOUND(pin) ok(level(pin) != kSilent, "%s: pin %02x is silent (line %d)", when, pin, __LINE__)
#define SILENCE(pin) ok(level(pin) == kSilent, "%s: pin %02x is heard (line %d)", when, pin, __LINE__)

// two converters: a device that comes and goes with the plug
static void twoDevices(const char *name)
{
	const char *when = "empty"; if (!begin(name, false)) return;
	auto *out = mainOut(); called(out, kISpk, "Internal Speakers"); ok(!lineOut(), "a line out with nothing in it"); SOUND(kSpk); SOUND(kLine);
	ok(level(kSpk) == level(kLine), "%s: the line out does not follow the volume", when);
	when = "just plugged in"; event(kLine, true); dev->interrupt(dev, nullptr, 0); SOUND(kSpk);	// it plays on without a gap
	when = "plugged in"; jackTo(kLine, true); auto *line = lineOut(); if (!ok(line, "no line out with a plug in it")) return;
	called(out, kISpk, "Internal Speakers"); called(line, kESpk, "Line Out"); SOUND(kSpk); SILENCE(kLine);
	ok(line->tag != out->tag && line->index != out->index, "both use one stream");
	when = "both play"; line->startAudioEngine(); SOUND(kSpk); ok(streamAt(kSpk) == out->tag && streamAt(kLine) == line->tag, "the speaker plays stream %d, the line out %d", streamAt(kSpk), streamAt(kLine));
	turn(control(line, 1), 70); turn(control(out, 1), 50); int s = level(kSpk), l = level(kLine); ok(s != l, "one volume for both");
	turn(control(line, 1), 66); ok(level(kSpk) == s && level(kLine) == l - 12, "the line out's volume: %d %d, was %d %d", level(kSpk), level(kLine), s, l); l = level(kLine);
	turn(control(out, 1), 54); ok(level(kSpk) == s + 12 && level(kLine) == l, "the speaker's volume: %d %d, was %d %d", level(kSpk), level(kLine), s, l); s = level(kSpk);
	when = "speaker muted"; turn(control(out, 2), 1); SILENCE(kSpk); ok(level(kLine) == l, "%s: the line out too", when); turn(control(out, 2), 0); ok(level(kSpk) == s, "unmuted at another volume");
	when = "line muted"; turn(control(line, 2), 1); SILENCE(kLine); ok(level(kSpk) == s, "%s: the speaker too", when); turn(control(line, 2), 0); ok(level(kLine) == l, "unmuted at another volume");
	when = "headphones too"; jackTo(kHP, true); called(out, kIHP, "Headphones"); SILENCE(kSpk); ok(streamAt(kHP) == out->tag && streamAt(kLine) == line->tag && level(kLine) == l, "headphones play %d, the line out %d", streamAt(kHP), streamAt(kLine));
	turn(control(out, 1), 40); ok(level(kLine) == l, "the headphones' volume moves the line out"); jackTo(kHP, false); called(out, kISpk, "Internal Speakers"); ok(level(kSpk) == s, "the speaker lost its volume"); SILENCE(kHP);
	when = "main stopped"; out->stopAudioEngine(); SILENCE(kSpk); ok(streamAt(kLine) == line->tag, "stopping one stops the other"); out->startAudioEngine(); ok(streamAt(kSpk) == out->tag && streamAt(kLine) == line->tag, "starting one stops the other");
	when = "slept plugged in"; sleepNow(true); ok(lineOut() == line, "another device after a sleep"); ok(streamAt(kSpk) == out->tag && streamAt(kLine) == line->tag && level(kSpk) == s && level(kLine) == l, "%s: %d %d, was %d %d", when, level(kSpk), level(kLine), s, l);
	turn(control(line, 2), 1); line->retain();
	when = "pulled out"; jackTo(kLine, false); ok(!lineOut() && line->inactive, "the line out stays"); ok(streamAt(kSpk) == out->tag && level(kSpk) == s, "the speaker is disturbed"); called(out, kISpk, "Internal Speakers"); ok(streamAt(kLine) == out->tag && level(kLine) == level(kSpk), "a jack that is wrong would be silent");
	ok(line->performAudioEngineStart() != 0, "a line out that is gone starts"); line->performAudioEngineStop(); ok(streamAt(kLine) == out->tag, "a line out that is gone stops the other");
	when = "in again"; jackTo(kLine, true); line = lineOut(); if (!ok(line, "no line out the second time")) return; line->startAudioEngine(); SILENCE(kLine);
	ok(control(line, 1)->v == 66 && control(line, 2)->v == 1, "volume %d, mute %d", control(line, 1)->v, control(line, 2)->v); turn(control(line, 2), 0); ok(level(kLine) == l, "came back at another volume");
	when = "lost its power while both play"; { out->started || (out->startAudioEngine(), 1); jackTo(kLine, true); line = lineOut(); if (ok(line, "%s: no line out", when)) {
		if (!line->started) line->startAudioEngine(); answers = 0; for (int i = 0; i < 12 && !dev->asleep; i++) turn(control(out, 1), 50 + i % 2); ok(dev->asleep, "%s: not noticed", when); turn(control(out, 1), 54);
		answers = -1; for (auto &[nid, w] : chip.n) { Node f; f.w = w.w; f.pin = w.pin; f.ai = w.ai; f.ao = w.ao; f.pcm = w.pcm; f.c = w.c; f.plugged = w.plugged; w = f; }
		*(UInt16 *)(bad_regs + HDA_STATESTS) = 1; for (int i = 0; i < 9; i++) again(); go(); ok(!dev->asleep, "%s: not back", when); s = level(kSpk);
		ok(streamAt(kSpk) == out->tag && streamAt(kLine) == line->tag && level(kLine) == l, "%s: streams %d %d, line at %d, was %d", when, streamAt(kSpk), streamAt(kLine), level(kLine), l); } }
	// without power while nothing plays: nobody notices until the next sound, which has to be heard
	for (UInt32 gone : { 0u, 0xffffffffu }) for (int both = 0; both < 2; both++) { when = gone ? "no answer while quiet" : "reset while quiet"; line = lineOut(); if (!ok(line, "%s: no line out", when)) return;
		out->stopAudioEngine(); line->stopAudioEngine(); if (both) line->startAudioEngine(); for (auto &[nid, w] : chip.n) { Node f; f.w = w.w; f.pin = w.pin; f.ai = w.ai; f.ao = w.ao; f.pcm = w.pcm; f.c = w.c; f.plugged = w.plugged; w = f; }
		*(UInt32 *)(bad_regs + HDA_GCTL) = gone; hostDelay(); *(UInt16 *)(bad_regs + HDA_STATESTS) = 1; ok(out->startAudioEngine() == kIOReturnSuccess, "%s: no start", when); if (!both) line->startAudioEngine(); go();
		ok(!dev->asleep && streamAt(kSpk) == out->tag && streamAt(kLine) == line->tag && level(kSpk) == s && level(kLine) == l, "%s: streams %d %d, levels %d %d", when, streamAt(kSpk), streamAt(kLine), level(kSpk), level(kLine)); }
	when = "pulled out asleep"; sleepNow(false); ok(!lineOut(), "%s: the line out stays", when); ok(streamAt(kSpk) == out->tag && level(kSpk) == s, "%s: speaker", when);
	when = "put in asleep"; sleepNow(true); line = lineOut(); if (!ok(line, "%s: no line out", when)) return; line->startAudioEngine(); ok(level(kLine) == l && level(kSpk) == s, "%s: volumes", when);
	when = "a loose plug"; said.clear(); uint64_t t = waited; for (int i = 0; i < 100; i++) { event(kLine, i & 1); go(200); } int n = ::lines("is a device now"); t = (waited - t) / 1000000; go(); SOUND(kSpk);
	ok(n <= int(t / 2) + 2, "%s: %d devices in %d s", when, n, int(t)); ok(lineOut(), "%s: no line out at the end", when);
	when = "a bouncing plug"; said.clear(); for (int i = 0; i < 40; i++) { event(kLine, i & 1); go(20); } go(); ok(!::lines("device now"), "%s: %d changes", when, ::lines("device now"));
	when = "no answer"; deaf = kLine; event(kLine, false); go(); ok(lineOut(), "%s: the line out goes", when); SOUND(kSpk); deaf = 0; rings();
	when = "no memory"; for (int f = 1; f < 12; f++) { jackTo(kLine, false); waited += 3000000; failAlloc = f; jackTo(kLine, true); failAlloc = 0; SOUND(kSpk); if (!lineOut()) SOUND(kLine); }
	jackTo(kLine, false); jackTo(kLine, true); ok(lineOut(), "%s: none comes afterwards", when);
	when = "stopped"; dev->stop(badPCI); gone(when);
}
// one converter: one device, and the plug says which one plays
static void oneDevice(const char *name)
{
	const char *when = "empty"; if (!begin(name, false)) return;
	auto *out = mainOut(); called(out, kISpk, "Internal Speakers"); SOUND(kSpk); SOUND(kLine); turn(control(out, 1), 50); int s = level(kSpk);
	when = "plugged in"; jackTo(kLine, true); called(out, kILine, "Line Out"); SILENCE(kSpk); SOUND(kLine); turn(control(out, 1), 70); int l = level(kLine);
	turn(control(out, 2), 1); SILENCE(kLine); SILENCE(kSpk); turn(control(out, 2), 0); ok(level(kLine) == l, "unmuted at another volume");
	when = "headphones too"; jackTo(kHP, true); called(out, kIHP, "Headphones"); SILENCE(kSpk); SILENCE(kLine); SOUND(kHP); jackTo(kHP, false); called(out, kILine, "Line Out"); SILENCE(kSpk); SILENCE(kHP); ok(level(kLine) == l, "lost its volume");
	when = "headphones touched"; event(kHP, true); event(kHP, false); go(); SILENCE(kSpk); SOUND(kLine);
	UInt32 none; when = "one answer lost"; answers = 0; dev->command(0x000f0000, &none); answers = -1; ok(dev->immediate, "%s: the rings go on", when); event(kHP, true); rings();
	SOUND(kHP); SILENCE(kLine); ok(!dev->immediate, "%s: left with immediate commands", when); jackTo(kHP, false); SILENCE(kHP); SOUND(kLine);
	when = "the rings are dead"; noRings = true; dev->command(0x000f0000, &none); for (int i = 0; i < 9; i++) rings(); ok(dev->immediate, "%s: not noticed", when); event(kHP, true); rings(); SOUND(kHP); SILENCE(kLine);
	event(kHP, false); rings(); SILENCE(kHP); SOUND(kLine); ok(lines("CORB/RIRB timed out") < 8, "%s: %d lines", when, lines("CORB/RIRB timed out"));
	noRings = false; sleepNow(true); ok(!dev->immediate && !dev->ringsDelay->armed, "%s: not after a sleep", when);
	when = "slept"; sleepNow(true); called(out, kILine, "Line Out"); SILENCE(kSpk); ok(level(kLine) == l, "lost its volume in a sleep");
	when = "pulled out"; jackTo(kLine, false); called(out, kISpk, "Internal Speakers"); ok(level(kSpk) == s && control(out, 1)->v == 50, "the speaker lost its volume");
	when = "put in asleep"; sleepNow(true); called(out, kILine, "Line Out"); SILENCE(kSpk); ok(level(kLine) == l, "volume after %s", when); jackTo(kLine, false);
	when = "no answer"; deaf = kLine; event(kLine, true); go(); called(out, kISpk, "Internal Speakers"); SOUND(kSpk); deaf = 0;
	ok(!lineOut(), "a second device"); dev->stop(badPCI); gone("stopped");
}

static void allLineOuts()
{
	const char *when;
	quiet = !only; chip = desktop; const Codec dell = desktop; if (!ok(!dell.n.empty(), "the OptiPlex is not in laptops.txt")) return;
	twoDevices("OptiPlex 3040");
	Codec one = dell; one.n[kLine].c = { 0x0c }; one.n[kHP].c = { 0x0c }; chip = one; oneDevice("one converter");

	// every way the three may reach the two converters: one of both must come out, and be right
	int two = 0;
	const std::vector<int> ways[] = { { 0x0c }, { 0x0d }, { 0x0c, 0x0d }, { 0x0d, 0x0c } };
	for (int s = 0; s < 2; s++) for (int l = 0; l < 4; l++) for (int h = 0; h < 4; h++) {
		Codec c = dell; c.n[kSpk].c = ways[s]; c.n[kLine].c = ways[l]; c.n[kHP].c = ways[h]; char name[60]; snprintf(name, sizeof name, "ways %d %d %d", s, l, h);
		bool can = (l >= 2 || l != s) && (h >= 2 || h == s);	// line out off the speaker's, headphones on it
		chip = c; if (!begin(name, true)) continue; bool is = lineOut(); ok(is <= can, "a line out that shares its converter"); two += is; dev->stop(badPCI); dev = nullptr;
		chip = c; if (is) twoDevices(name); else oneDevice(name);
	}
	ok(two >= 6, "only %d of the ways gave a line out of its own", two);

	// jacks that are wrong or cannot say: never silence, never the default output by itself
	chip = dell; when = "always plugged in"; if (begin(when, true)) { SOUND(kSpk); called(mainOut(), kISpk, "Internal Speakers"); auto *l = lineOut(); if (ok(l, "no line out")) { ok(!control(l, 3), "macOS would take it for the best output"); auto *o = mainOut(); int at = 0;
		// speakers that were plugged in all the time play too, until somebody uses the line out
		for (int i = 0; i < 2; i++) { ok(streamAt(kSpk) == o->tag && streamAt(kLine) == o->tag && level(kLine) == level(kSpk), "%s: %d at %d and %d at %d", when, streamAt(kSpk), level(kSpk), streamAt(kLine), level(kLine)); turn(control(o, 1), 50); i || (sleepNow(true), 1); }
		turn(control(l, 1), 70); ok(level(kLine) == level(kSpk), "the slider of a line out that nobody uses"); turn(control(o, 2), 1); SILENCE(kSpk); SILENCE(kLine); turn(control(o, 2), 0); jackTo(kHP, true); SILENCE(kSpk); SILENCE(kLine); SOUND(kHP); jackTo(kHP, false); SOUND(kLine); at = level(kSpk);
		o->stopAudioEngine(); SILENCE(kLine); o->startAudioEngine(); SOUND(kLine);
		l->startAudioEngine(); ok(streamAt(kLine) == l->tag && streamAt(kSpk) == o->tag && level(kSpk) == at && level(kLine) > at, "used: %d at %d, the speaker %d at %d", streamAt(kLine), level(kLine), streamAt(kSpk), level(kSpk));
		l->stopAudioEngine(); SILENCE(kLine); SOUND(kSpk); sleepNow(true); SILENCE(kLine); SOUND(kSpk); }
		sleepNow(true); SOUND(kSpk); ok(lineOut(), "gone after a sleep"); }
	// a line out that does not start was not used: the speakers in it go on with the others
	chip = dell; when = "always plugged in, no start"; if (begin(when, true)) { auto *o = mainOut(), *l = lineOut(); int dac = 0; for (int i = 0; i < dev->codec.dacs.groups[0].nconv; i++) if (dev->lineDacs & (1u << i)) dac = dev->codec.dacs.groups[0].conv[i];
		if (ok(l && dac, "no line out")) { dead = dac; ok(l->startAudioEngine() != kIOReturnSuccess, "started with dac %02x dead", dac); dead = 0; o->stopAudioEngine(); o->startAudioEngine(); ok(streamAt(kLine) == o->tag && level(kLine) == level(kSpk), "%s: %d at %d", when, streamAt(kLine), level(kLine)); SOUND(kSpk); } }
	chip = dell; chip.n[kLine].pin &= ~4u; when = "cannot tell"; if (begin(when, false)) { SOUND(kSpk); called(mainOut(), kISpk, "Internal Speakers"); ok(lineOut(), "no line out"); }
	chip = one; when = "one converter, always plugged in"; if (begin(when, true)) { SOUND(kSpk); SOUND(kLine); called(mainOut(), kILine, "Line Out"); jackTo(kHP, true); SILENCE(kSpk); SILENCE(kLine); jackTo(kHP, false); SOUND(kSpk); SOUND(kLine); }
	chip = one; chip.n[kLine].pin &= ~4u; when = "one converter, cannot tell"; if (begin(when, false)) { SOUND(kSpk); SOUND(kLine); called(mainOut(), kISpk, "Internal Speakers"); }
	for (const Codec *c : { &dell, (const Codec *)&one }) { chip = *c; when = "never an answer"; who = when; newMachine(); for (auto &[n, w] : chip.n) w.plugged = false; deaf = kLine; ok(dev->initHardware(badPCI), "no start"); go(); mainOut()->startAudioEngine(); SOUND(kSpk); SOUND(kLine); called(mainOut(), kISpk, "Internal Speakers"); ok(!lineOut(), "a line out"); deaf = 0; }
	// muted, and headphones that only touch: azalia switches the speaker back on
	chip = dell; when = "muted, headphones touched"; if (begin(when, false)) { turn(control(mainOut(), 2), 1); event(kHP, true); event(kHP, false); go(); SILENCE(kSpk); SILENCE(kLine); }
	// wrong answers in between, with everything moving; afterwards all is as it should be
	srand(1); for (int run = 0; run < 60; run++) {
		chip = run & 1 ? one : dell; when = "nonsense"; if (!begin(when, rand() & 1)) continue; auto *out = mainOut(); bool shown = lineOut(); jackTo(kLine, false); jackTo(kLine, true); shown |= !!lineOut();
		nonsense = 2 + rand() % 20;
		for (int i = 0; i < 200; i++) switch (rand() % 7) {
			case 0: case 1: event(kLine, rand() & 1); break; case 2: event(kHP, rand() & 1); break; case 3: go(rand() % 3000); break;
			case 4: if (auto *e = rand() & 1 ? lineOut() : out) { if (e->started) e->stopAudioEngine(); else e->startAudioEngine(); } break;
			case 5: if (auto *e = rand() & 1 ? lineOut() : out) turn(control(e, 1 + rand() % 2), rand() % 2); break; case 6: if (!(rand() % 20)) sleepNow(rand() & 1); break; }
		nonsense = 0; for (int i = 0; i < 9; i++) again(); if (dev->asleep) { ok(false, "%s: lost for good", when); continue; } rings(); jackTo(kHP, false); jackTo(kLine, false); sleepNow(false); if (!out->started) out->startAudioEngine(); turn(control(out, 2), 0); called(out, kISpk, "Internal Speakers"); SOUND(kSpk); ok(!lineOut(), "a line out"); ok(streamAt(kSpk) == out->tag, "stream");
		jackTo(kLine, true); ok(!!lineOut() == shown, "%s: the line out", when);
	}
	dev = nullptr;
}
