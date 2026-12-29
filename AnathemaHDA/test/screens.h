// The display codec for laptops.cpp: Intel's Skylake one (8086:2809) with the nodes a Dell OptiPlex 3040 lists, at
// address 2 beside its Realtek codec, or a graphics card's with connection lists. It is strict: playing() says what is
// missing before a screen would be heard. What the display engine does (cable, ELD) is played by screen().
struct Pin { uint32_t cfg = 0; bool dp = false; std::vector<int> c; uint32_t ctl = 0x40, unsol = 0, power = 3, mute = 3, sel = 0; bool there = false, valid = false, writing = false;
	std::vector<uint8_t> eld; uint8_t dip[32] = {}, dipAt = 0, dipOn = 0, slot[8] = { 0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77 }; };
struct Conv { uint32_t stream = 0, fmt = 0, power = 3, digi = 1, chans = 0; };
struct Display { uint32_t vid; int at, first, last, vendor; bool all; uint32_t power; std::map<int, Pin> p; std::map<int, Conv> v; } display;
static Codec desktop;
static int displayFault, strays, unheard; static std::vector<uint32_t> held; static std::string misuse; static UInt8 *hdaRegs;
enum { kFine, kDeaf, kLate };

static uint32_t stray(uint32_t v) { char s[20]; snprintf(s, sizeof s, " %08x", v); misuse += s; strays++; return 0; }
static uint32_t displayVerb(uint32_t v)
{
	int nid = v >> 20 & 0x7f; uint32_t id = v >> 8 & 0xfff, p = v & 0xff;
	if ((id >> 8) != 7 && (id >> 8) != 0xf) { p = v & 0xffff; id = (v >> 16 & 0xf) << 8; }
	Display &d = display;
	if (nid == 0) return id != 0xf00 ? 0 : p == 0 ? d.vid : p == 4 ? 0x10001 : 0;
	if (nid == 1) { if (id == 0x705) d.power = p; if (id == 0xf05) return d.power * 0x11; return id != 0xf00 ? 0 : p == 4 ? uint32_t(d.first << 16 | (d.last - d.first + 1)) : p == 5 ? 1 : p == 0xa ? 0x1a07f0 : p == 0xb ? 5 : 0; }
	if (nid == d.vendor && nid) { if (id == 0xf81) return d.all; if (id == 0x781) d.all = p & 1; return id == 0xf00 && p == 9 ? 0xf00000 : 0; }
	bool hidden = d.vendor && !d.all && ((d.p.count(nid) && nid != d.p.begin()->first) || (d.v.count(nid) && nid != d.v.begin()->first));
	if (hidden || (!d.p.count(nid) && !d.v.count(nid))) return id == 0xf00 ? 0 : stray(v);
	if (id == 0x700 + 5 && p != 0 && p != 3) misuse += " D1 or D2 asked for;";
	if (d.v.count(nid)) {
		Conv &c = d.v[nid];
		if (id != 0xf00 && id != 0x705 && id != 0xf05 && (c.power || d.power)) { misuse += " a verb to a sleeping converter;"; return 0; }
		switch (id) {
		case 0xf00: return p == 9 ? 0x6611 : p == 0xa ? 0x1a07f0 : p == 0xb ? 5 : 0;
		case 0xf05: return c.power * 0x11; case 0x705: c.power = p; return 0;
		case 0xf06: return c.stream; case 0x706: c.stream = p; return 0;
		case 0xa00: return c.fmt; case 0x200: if (c.stream >> 4) misuse += " the format changes under a stream;"; c.fmt = p; return 0;
		case 0xf0d: return c.digi; case 0x70d: c.digi = (c.digi & ~0xffu) | p; return 0;
		case 0xf2d: return c.chans; case 0x72d: c.chans = p; return 0;
		}
		return stray(v);
	}
	Pin &w = d.p[nid];
	if (id != 0xf00 && id != 0x705 && id != 0xf05 && id != 0xf1c && id != 0xf02 && (w.power || d.power)) { misuse += " a verb to a sleeping pin;"; return 0; }
	switch (id) {
	case 0xf00: return p == 9 ? 0x40778d : p == 0xc ? (w.dp ? 0x0b000094 : 0x0b000094 & ~0x01000000) : p == 0x12 ? 0x80000000 : p == 0xe ? w.c.size() : 0;
	case 0xf02: { uint32_t x = 0; for (int i = 0; i < 4 && p + i < w.c.size(); i++) x |= w.c[p + i] << 8 * i; return x; }
	case 0xf01: return w.sel; case 0x701: w.sel = p; return 0;
	case 0xf1c: return w.cfg; case 0xf07: return w.ctl; case 0x707: w.ctl = p; return 0;
	case 0xf05: return w.power * 0x11; case 0x705: w.power = p; return 0;
	case 0xf09: return (w.there ? 0x80000000 : 0) | (w.there && w.valid ? 0x40000000 : 0);
	case 0xf08: return w.unsol; case 0x708: w.unsol = p; return 0;
	case 0x300: if (p & 0x8000) for (int s = 0; s < 2; s++) if (p & (s ? 0x1000 : 0x2000)) w.mute = (w.mute & ~(1 << s)) | (p >> 7 & 1) << s; return 0;
	case 0xb00: return w.mute >> !!(p & 0x2000) & 1 ? 0x80 : 0;
	case 0xf2e: return p == 8 ? 0x53 : p < 4 ? 0x1e : 0;
	case 0xf2f: return w.there && w.valid && p < 0x54 ? (w.writing && p > 21 ? 0 : 0x80000000) | (p < w.eld.size() ? w.eld[p] : 0) : 0;	// not valid: what the last screen left
	case 0x730: w.dipAt = p; return 0; case 0xf30: return w.dipAt;
	case 0x731: if ((w.dipAt >> 5) == 0) { if (w.dipOn) misuse += " the packet changes while it is sent;"; w.dip[w.dipAt & 31] = p; } w.dipAt = (w.dipAt & 0xe0) | ((w.dipAt + 1) & 31); return 0;
	case 0x732: if ((w.dipAt >> 5) == 0) w.dipOn = p; return 0;
	case 0x734: w.slot[p & 7] = p; return 0; case 0x735: return 0;
	}
	return stray(v);
}
static void displayTurn(uint32_t v)
{
	if (displayFault == kDeaf) { unheard++; return; }
	if (displayFault == kLate) { held.push_back(v); return; }
	answer(displayVerb(v), v >> 28);
}
static void displayLate() { for (uint32_t v : held) answer(0xdeadbeef, v >> 28); held.clear(); }

// what the screen on this pin is missing, "": it plays what the stream with this tag carries
static std::string playing(int nid)
{
	Display &d = display; Pin &w = d.p[nid]; char b[80];
	if (displayFault) return "no codec";
	int conv = w.c.size() ? w.c[w.sel < w.c.size() ? w.sel : 0] : d.v.begin()->first + nid - d.p.begin()->first; Conv &c = d.v[conv];
	if (d.power || w.power || c.power) return "no power";
	if (!w.there || !w.valid) return "no screen";
	if (!(w.ctl & 0x40) || (w.ctl & 3)) return "the pin is off or in another mode";
	if (w.mute) return "muted";
	if (!(c.digi & 1)) return "the converter sends nothing";
	if (c.chans != 1) return "not two channels";
	for (int i = 0; i < 8; i++) if (w.slot[i] != ((i < 2 ? i : 15) << 4 | i)) { snprintf(b, sizeof b, "slot %d is %02x", i, w.slot[i]); return b; }
	if (w.dipOn != 0xc0) return "the infoframe is not sent";
	static const uint8_t hdmi[] = { 0x84, 0x01, 0x0a, 0x70, 0x01 }, dp[] = { 0x84, 0x1b, 0x44, 0x01 }; uint8_t want[32] = {};
	if (w.eld[5] >> 2 & 3) memcpy(want, dp, sizeof dp); else memcpy(want, hdmi, sizeof hdmi);
	if (memcmp(want, w.dip, 32)) { snprintf(b, sizeof b, "infoframe %02x %02x %02x %02x %02x", w.dip[0], w.dip[1], w.dip[2], w.dip[3], w.dip[4]); return b; }
	if (!(c.stream >> 4) || (c.stream & 15)) return "no stream";
	int runs = 0; uint16_t gcap = *(uint16_t *)(hdaRegs + HDA_GCAP);
	for (int i = gcap >> 8 & 15; i < (gcap >> 8 & 15) + (gcap >> 12); i++) {
		UInt8 *s = hdaRegs + 0x80 + 0x20 * i;
		if (!(s[0] & 2) || s[2] >> 4 != c.stream >> 4) continue;
		runs++;
		if (*(uint16_t *)(s + 0x12) != c.fmt) return "the converter and the stream have different formats";
		if (c.fmt != 0x11 && c.fmt != 0x31) { snprintf(b, sizeof b, "format %04x", c.fmt); return b; }
	}
	return runs == 1 ? "" : runs ? "two streams with one tag" : "the stream does not run";
}

static void settle(int ms)	// the work loop for this long
{
	for (uint64_t end = waited + ms * 1000;;) {
		AnathemaHDADevice::interrupt(dev, nullptr, 0);
		if (!dev->screenDelay->armed || waited + dev->screenDelay->ms * 1000 > end) { if (waited < end) waited = end; return; }
		waited += dev->screenDelay->ms * 1000; dev->screenDelay->armed = false; AnathemaHDADevice::screenTimer(dev, nullptr);
	}
}
static std::vector<uint8_t> eld(const char *name, bool dp, std::vector<uint32_t> sads)
{
	std::vector<uint8_t> e(20); int n = strlen(name); e[0] = 0x10; e[2] = (16 + n + 3 * sads.size() + 3) / 4; e[4] = 0x60 | n; e[5] = sads.size() << 4 | dp << 2; e[7] = 1;
	for (int i = 0; i < n; i++) e.push_back(name[i]);
	for (uint32_t s : sads) for (int i = 16; i >= 0; i -= 8) e.push_back(s >> i);
	e.resize(4 + 4 * e[2]); return e;
}
static const uint32_t kStereo = 0x090707, kStereo16 = 0x090701, kAC3 = 0x150750, kOnly44 = 0x090201;
static void event(int nid)
{
	Pin &w = display.p[nid];
	if (w.unsol & 0x80) { dev->unsolFrom[dev->unsolWrite % 16] = displayAt; dev->unsol[dev->unsolWrite++ % 16] = (w.unsol & 0x3f) << 26 | 1; }
}
static void screen(int nid, std::vector<uint8_t> e) { Pin &w = display.p[nid]; w.there = w.valid = !e.empty(); w.eld = e; if (dev) event(nid); }
static AnathemaHDAEngine *shown(const char *name) { AnathemaHDAEngine *r = nullptr; for (int i = 0; i < ANA_HDA_SCREENS; i++) if (auto *e = dev->engines[kAnaHDAScreen + i]) if (!strcmp(e->name(), name)) { ok(!r, "%s is there twice", name); r = e; } return r; }
static int screensShown() { int n = 0; for (int i = 0; i < ANA_HDA_SCREENS; i++) n += !!dev->engines[kAnaHDAScreen + i]; return n; }

enum { kIntel, kCard };
static void setDisplay(int kind)
{
	display = {}; displayFault = kFine; held.clear(); misuse.clear(); strays = 0; display.power = 3;
	if (kind == kIntel) {
		displayAt = 2; display.vid = 0x80862809; display.first = 2; display.last = display.vendor = 8;
		uint32_t cfg[] = { 0x18560010, 0x18560020, 0x58560030 };
		for (int i = 0; i < 3; i++) { display.v[2 + i]; display.p[5 + i].cfg = cfg[i]; display.p[5 + i].dp = true; }
	} else {
		displayAt = 0; display.vid = 0x10de0082; display.first = 4; display.last = 9;
		for (int i = 0; i < 3; i++) { display.v[7 + i]; display.p[4 + i].cfg = 0x185600f0; display.p[4 + i].dp = i; display.p[4 + i].c = { 7, 8, 9 }; }
	}
}
static UInt16 presentCodecs;
static IOPCIDevice *booted;
static bool boot(UInt16 codecs, UInt16 vendor = 0x8086, UInt16 device = 0xa170)
{
	static UInt8 regs[0x4000]; memset(regs, 0, sizeof regs); hdaRegs = regs; corbDone = 0; unanswered = 0; said.clear(); presentCodecs = codecs; answers = -1; thereAfter = 0;
	IOPCIDevice *pci = new IOPCIDevice; pci->bar = regs; pci->configWrite16(0, vendor); pci->configWrite16(2, device); booted = pci; pci->configWrite16(0x2c, 0x1028); pci->configWrite16(0x2e, 0x06bb);
	*(UInt16 *)(regs + HDA_GCAP) = 0x9701; *(UInt16 *)(regs + HDA_STATESTS) = codecs; regs[HDA_CORBSIZE] = regs[HDA_RIRBSIZE] = 0x42;
	coefsAtPowerOn(); dev = new AnathemaHDADevice;
	return dev->initHardware(pci);
}
static void sleepAndWake(std::vector<AnathemaHDAEngine *> play, void (*meanwhile)() = nullptr)
{
	for (auto *e : play) e->performAudioEngineStop();
	if (displayAt && !display.p.empty() && !displayFault && (display.p.begin()->second.unsol & 0x80)) { event(display.p.begin()->first); AnathemaHDADevice::interrupt(dev, nullptr, 0); ok(dev->screenDelay->armed, "an event of the display codec is lost"); }
	dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr);
	ok(!dev->screenDelay->armed, "the timer for screens runs on in sleep");
	memset(hdaRegs, 0, 0x400); *(UInt16 *)(hdaRegs + HDA_GCAP) = 0x9701; *(UInt16 *)(hdaRegs + HDA_STATESTS) = presentCodecs; hdaRegs[HDA_CORBSIZE] = hdaRegs[HDA_RIRBSIZE] = 0x42; corbDone = 0;
	if (meanwhile) meanwhile();
	for (auto &[n, w] : chip.n) { Node f; f.w = w.w; f.pin = w.pin; f.ai = w.ai; f.ao = w.ao; f.pcm = w.pcm; f.c = w.c; f.plugged = w.plugged; w = f; }
	display.power = 3; display.all = false;
	for (auto &[n, w] : display.p) { Pin f; f.cfg = w.cfg; f.dp = w.dp; f.c = w.c; f.there = w.there; f.valid = w.valid; f.eld = w.eld; w = f; }
	for (auto &[n, c] : display.v) c = Conv();
	dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceActive, nullptr);
	for (auto *e : play) e->performAudioEngineStart();
}
static void speaker(const char *when) { ok(heardAt(0x14) != kSilent, "%s: the speaker is silent", when); ok(!dev->immediate, "%s: left with immediate commands", when); }
static void plays(const char *when, AnathemaHDAEngine *e, int nid)
{
	if (!ok(e, "%s: no output for the screen", when)) return;
	if (!e->started) ok(e->startAudioEngine() == 0, "%s: the output does not start", when);
	std::string s = playing(nid); ok(s.empty(), "%s: silent, %s", when, s.c_str());
}
static void clean() { ok(misuse.empty(), "the display codec complains:%s", misuse.c_str()); ok(!strays, "%d verbs the display codec does not know", strays); }

// everything the driver says to the analog codec in a start, a volume key, a plug and a wake
static std::vector<uint32_t> analogTalk(bool withDisplay, int fault)
{
	std::vector<uint32_t> t; chip = desktop; setDisplay(kIntel); if (!withDisplay) displayAt = 0; displayFault = fault; spoken = &t;
	dev = nullptr; if (withDisplay && !fault) screen(6, eld("DELL S2340L", false, { kStereo }));
	ok(boot(withDisplay ? 5 : 1), "the driver does not start"); auto *out = dev->engines[kAnaHDAOutput];
	settle(3000); out->startAudioEngine();
	if (withDisplay && !fault) plays("beside the speaker", shown("DELL S2340L"), 6);
	speaker("beside a display codec"); turn(control(out, 1), control(out, 1)->hi - 7); plug(0x21, true); ok(heardAt(0x21) != kSilent, "headphones are silent beside a display codec"); plug(0x21, false);
	sleepAndWake({ out }); settle(5000); speaker("after sleep, beside a display codec"); spoken = nullptr;
	ok(said.find("immediate") == std::string::npos, "the display codec cost the analog one its command rings");
	return t;
}

static void allScreens()
{
	who = "screens"; if (!ok(!desktop.n.empty(), "the desktop is not in laptops.txt")) return;
	std::vector<uint32_t> a = analogTalk(false, kFine);
	ok(a.size() > 100, "only %d verbs to the analog codec", int(a.size()));
	ok(a == analogTalk(true, kFine), "with a screen the analog codec is spoken to differently");
	ok(a == analogTalk(true, kDeaf), "with a dead display codec the analog codec is spoken to differently");
	ok(a == analogTalk(true, kLate), "with a late display codec the analog codec is spoken to differently");

	who = "screens, cable"; chip = desktop; setDisplay(kIntel); dev = nullptr; screen(6, eld("DELL S2340L", false, { kAC3, kStereo }));
	ok(boot(5), "the driver does not start"); auto *out = dev->engines[kAnaHDAOutput]; ok(out && !screensShown(), "the analog output is not the first");
	out->startAudioEngine(); settle(500);
	auto *e = shown("DELL S2340L"); plays("at the start", e, 6); if (!e) return;
	ok(e->description && *e->description == "DELL S2340L", "macOS is given another name"); ok(e->index_ == 17, "its number is %u", e->index_); ok(!e->controls, "it has controls"); ok(!shown("HDMI") && screensShown() == 1, "more outputs than screens");
	ok(out->index != e->index && out->tag != e->tag, "it shares the analog output's stream");
	e->stopAudioEngine(); ok(!playing(6).empty() && !display.p[6].dipOn && !(display.v[3].digi & 1) && !display.v[3].stream, "stopped, but the way to the screen is still on");
	e->bits = 24; plays("24 bits", e, 6); ok(display.v[3].fmt == 0x31, "24 bits: format %04x", display.v[3].fmt); e->stopAudioEngine(); e->bits = 16; plays("again", e, 6);
	e->retain();	// so that the test may look at it later
	screen(6, {}); settle(1000); ok(shown("DELL S2340L") == e, "a short blink takes the output away");
	{ Pin &w = display.p[6]; w.dipOn = 0; w.mute = 3; }	// the display engine was set up anew
	screen(6, eld("DELL S2340L", false, { kAC3, kStereo })); settle(1000); ok(shown("DELL S2340L") == e, "after a blink it is another output"); plays("after a blink", e, 6);
	screen(6, {}); settle(4000); ok(!screensShown() && e->inactive, "the screen is gone, its output is not"); ok(!display.v[3].stream && !(hdaRegs[e->sd(HDA_SD_CTL)] & 2), "the stream runs on without a screen");
	ok(dev->audioEngines->getCount() == 1 + dev->nInputs, "%d engines are left in the list", dev->audioEngines->getCount()); speaker("cable out");
	ok(e->startAudioEngine() != 0, "the output of a screen that is gone starts"); ok(e->refs == 1, "%d references are left to an output that is gone", e->refs); auto *was = e;
	screen(6, eld("DELL S2340L", false, { kAC3, kStereo })); settle(500); e = shown("DELL S2340L"); plays("cable in again", e, 6); if (e) ok(e->index_ == 17, "after the cable its number is %u", e->index_);
	ok(was->startAudioEngine() != 0, "an output that is gone starts in the place of the next"); was->performAudioEngineStop(); plays("the old output was started and stopped", e, 6); was->release();
	screen(6, eld("TV", false, { kStereo16 })); settle(500); ok(!shown("DELL S2340L"), "the old screen is still there"); plays("another screen", shown("TV"), 6); if (shown("TV")) ok(!dev->screens[0].is.b24, "24 bits offered to a screen that takes 16");
	screen(5, eld("Studio", true, { kStereo })); settle(500); plays("a second screen, DisplayPort", shown("Studio"), 5); plays("the first beside it", shown("TV"), 6); if (shown("Studio")) ok(shown("Studio")->index_ == 16, "the second screen's number is %u", shown("Studio")->index_); speaker("two screens");
	screen(6, {}); settle(4000); plays("the first is gone", shown("Studio"), 5); ok(screensShown() == 1, "%d screens", screensShown());
	for (auto n : { 6, 5 }) screen(n, {}); settle(4000);
	screen(6, eld("Mute", false, { kAC3 })); settle(4000); ok(!screensShown(), "a screen that takes no plain sound is offered");
	screen(6, eld("Slow", false, { kOnly44 })); settle(4000); ok(!screensShown(), "a screen without 48 kHz is offered");
	screen(6, eld("Basic", false, {})); settle(500); plays("a screen with basic audio only", shown("Basic"), 6);
	screen(6, eld("  ", false, { kStereo })); settle(500); plays("a screen without a name", shown("HDMI"), 6);
	screen(6, {}); settle(4000); display.p[6].there = true; display.p[6].valid = false; event(6); settle(4000); ok(!screensShown(), "a screen without a valid description is offered");
	screen(6, eld("Written", false, { kStereo })); display.p[6].writing = true; settle(900); ok(!screensShown(), "a description is taken while it is written"); display.p[6].writing = false; settle(500); plays("its description came late", shown("Written"), 6);
	screen(6, {}); settle(4000); screen(6, eld("Never", false, { kStereo })); display.p[6].writing = true; settle(20000); ok(!dev->screenDelay->armed, "it asks for ever"); display.p[6].writing = false; event(6); settle(500); plays("asked again after an event", shown("Never"), 6);
	screen(6, {}); settle(4000);
	auto broken = [&](const char *what, std::vector<uint8_t> b) { screen(6, b); settle(20000); ok(!screensShown(), "a broken description is offered: %s", what); };
	{ std::vector<uint8_t> b = eld("Broken", false, { kStereo }); auto c = b; c[5] = 0xf0; broken("more formats than it is long", c); c = b; c[0] = 0; broken("version 0", c); broken("all ones", std::vector<uint8_t>(84, 0xff));
	  c = eld("ABCDEFGHIJKLMNOPQRSTUVWXYZ01234", false, { kStereo }); broken("a name of 31", c); }
	displayFault = kLate; event(6); settle(2000); ok(held.size() == 1, "%d verbs to a codec that is late", int(held.size())); { UInt32 id = 0; ok(dev->command(0x000f0000, &id) && id == 0x10ec0255, "the display codec's late answer is taken for the analog one's: %08x", id); } speaker("a late answer of the display codec"); displayFault = kFine; sleepAndWake({ out }); settle(4000);
	screen(7, eld("Nowhere", false, { kStereo })); settle(500); ok(!shown("Nowhere"), "a pin that leads nowhere is offered"); clean();

	who = "screens, sleep"; chip = desktop; setDisplay(kIntel); dev = nullptr; screen(6, eld("DELL S2340L", false, { kStereo })); boot(5); out = dev->engines[kAnaHDAOutput]; out->startAudioEngine(); settle(500); e = shown("DELL S2340L"); plays("before", e, 6);
	for (int i = 0; i < 3; i++) { sleepAndWake({ out, e }); settle(4000); ok(shown("DELL S2340L") == e, "after sleep it is another output"); plays("after sleep", e, 6); speaker("after sleep"); }
	sleepAndWake({ out, e }, [] { display.p[6].there = display.p[6].valid = false; }); settle(1500); ok(shown("DELL S2340L") == e, "the output goes before the display engine is up"); screen(6, eld("DELL S2340L", false, { kStereo })); settle(4000); ok(shown("DELL S2340L") == e, "a screen that is late after sleep is another output"); plays("a screen that is late after sleep", e, 6);
	sleepAndWake({ out, e }, [] { display.p[6].there = display.p[6].valid = false; }); settle(6000); ok(!screensShown(), "unplugged in sleep, but still offered"); speaker("unplugged in sleep");
	sleepAndWake({ out }, [] { display.p[6].there = display.p[6].valid = true; }); settle(4000); plays("plugged in in sleep", shown("DELL S2340L"), 6); clean();
	presentCodecs = 1; sleepAndWake({ out }); settle(6000); speaker("the display codec does not wake"); ok(!screensShown(), "the output of a display codec that is gone"); presentCodecs = 5; sleepAndWake({ out }); settle(4000); plays("the display codec is back", shown("DELL S2340L"), 6);
	displayFault = kDeaf; unheard = 0; event(6); settle(6000); ok(unheard == 1, "%d verbs to a codec that is dead", unheard); speaker("the display codec stops answering"); ok(!screensShown(), "the output of a codec that is dead"); displayFault = kFine; sleepAndWake({ out }); settle(4000); plays("the dead codec is back", shown("DELL S2340L"), 6);

	who = "screens, no analog codec"; chip = {}; setDisplay(kIntel); dev = nullptr; screen(6, eld("DELL S2340L", false, { kStereo })); spoken = &a; a.clear();
	if (ok(boot(4), "the driver does not start")) { ok(!dev->engines[kAnaHDAOutput], "an analog output without a codec"); settle(500); e = shown("DELL S2340L"); plays("alone", e, 6); if (e) { sleepAndWake({ e }); settle(4000); plays("alone, after sleep", e, 6); } screen(6, {}); settle(4000); ok(!screensShown(), "alone: the output stays"); }
	ok(a.empty(), "verbs to a codec that is not there"); spoken = nullptr; clean();

	who = "mainboard, AMD SB7xx to SB9xx"; chip = desktop; displayAt = 0; dev = nullptr; gpuArg = 0;
	if (ok(boot(1, 0x1002, 0x4383), "1002:4383 is left alone")) { ok(dev->engines[kAnaHDAOutput], "no analog output"); dev->engines[kAnaHDAOutput]->startAudioEngine(); settle(500); speaker("start"); ok(booted->cfg[0x42] == 2, "its DMA is not snooped: %02x", booted->cfg[0x42]); clean(); }
	for (int id : { 0x437b, 0x4384, 0x793b, 0x960f, 0xaa38, 0xaaf0, 0xab38, 0x1308 }) { dev = nullptr; ok(!boot(1, 0x1002, id), "1002:%04x is taken", id); }

	who = "screens, graphics card"; setDisplay(kCard);	// a real one is at 0, which is the analog codec here
	displayAt = 1; dev = nullptr; screen(5, eld("LG ULTRAGEAR", true, { kStereo })); gpuArg = 0; ok(!boot(2, 0x10de), "a graphics card is taken without being asked to"); ok(!boot(2, 0x1002), "an AMD card is taken");
	gpuArg = 1; ok(!boot(2, 0x1002), "an AMD card is taken"); setDisplay(kCard); displayAt = 1; dev = nullptr; screen(5, eld("LG ULTRAGEAR", true, { kStereo }));
	if (ok(boot(2, 0x10de), "the card's sound does not start")) { settle(500); plays("DisplayPort", shown("LG ULTRAGEAR"), 5); screen(4, eld("TV", false, { kStereo })); settle(500); plays("HDMI beside it", shown("TV"), 4); plays("still", shown("LG ULTRAGEAR"), 5); screen(5, {}); settle(4000); plays("alone", shown("TV"), 4); }
	setDisplay(kCard); displayAt = 1; for (auto &[n, w] : display.p) w.c = { 7 }; dev = nullptr; screen(5, eld("First", true, { kStereo }));	// one converter for all
	if (ok(boot(2, 0x10de), "the card's sound does not start")) { settle(500); plays("the first", shown("First"), 5); screen(4, eld("Second", false, { kStereo })); settle(500); ok(!shown("Second"), "two screens on one converter"); plays("still the first", shown("First"), 5);
		screen(5, {}); settle(5000); plays("its converter is free again", shown("Second"), 4); }
	clean(); gpuArg = 0; displayAt = 0; dev = nullptr; who = "end";
}
