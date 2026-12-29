// Runs the driver itself (AnathemaHDA.cpp and azalia/) against the codecs of real laptops and asks, for each, what a
// person in front of it would: do the speakers play, do headphones take over, does the volume move, is there a
// microphone. laptops.txt has the codecs; laptops.sh builds and runs this. It shows what the driver tells the codec, not
// what a codec's undocumented parts make of it: only a real laptop can.
#define private public
#define protected public
#include <unistd.h>
static int oddReads; static unsigned long long oddState = 1, oddCount;	// so many percent of the driver's register reads give anything at all
template <class T> static T oddRead(T v) { if (!oddReads) return v; oddState = oddState * 6364136223846793005ull + 1442695040888963407ull; if ((oddState >> 33) % 100 >= oddReads) return v; oddCount++; return T(oddState >> 24); }
#define ANA_HDA_READ(v) oddRead(v)
#include "../AnathemaHDA.cpp"
#undef private
#undef protected

bool quiet = true; std::string said;
struct Node { uint32_t w = 0, pin = 0, ai = 0, ao = 0, pcm = 0, cfg = 0x411111f0; std::vector<int> c;
	uint32_t ctl = 0, eapd = 0, sel = 0, stream = 0, fmt = 0, unsol = 0, power = 3, coef = 0; uint8_t in[16][2], out[2]; bool plugged = false;
	Node() { memset(in, 0x80, sizeof in); memset(out, 0x80, sizeof out); } };
struct Codec { uint32_t vid; std::map<int, Node> n; };
static Codec chip; static AnathemaHDADevice *dev; static UInt16 corbDone; static int unanswered;
int gpuArg; const char *offArg;
static int displayAt; static uint32_t displayVerb(uint32_t v); static std::vector<uint32_t> *spoken;	// the display codec (screens.h); verbs that went to the analog one
static bool noRings;	// the immediate commands work, the rings do not
uint64_t waited, spun; int failAlloc; static int answers = -1, resets, thereAfter;	// verbs it still answers (-1: all), resets so far, those it takes to show up

static uint16_t coefs[256]; static int coefAt;	// the ALC269VC's number 4 has bit 15 set at power-on: EAPD without effect
static void coefsAtPowerOn() { memset(coefs, 0, sizeof coefs); if (chip.vid == 0x10ec0269) coefs[4] = 0x8123; }
static bool mute;	// the analog codec answers nothing, the display codec does
static int deaf;	// a pin that doesn't answer what is in it
static int dead;	// a part of the codec that answers nothing
static int nonsense; static std::vector<Codec> everyChip;	// one answer in this many is anything at all
static uint32_t verb(uint32_t v)
{
	if (nonsense && !(rand() % nonsense)) return rand() & 1 ? 0xffffffffu : (uint32_t)rand() * 3u >> rand() % 32;
	int nid = v >> 20 & 0x7f; uint32_t id = v >> 8 & 0xfff, p = v & 0xff, x = 0;
	if ((id >> 8) != 7 && (id >> 8) != 0xf) { p = v & 0xffff; id = (v >> 16 & 0xf) << 8; }
	if (id == 0xf00 && nid == 0) return p == 0 ? chip.vid : p == 2 ? 0x100203 : p == 4 ? 0x10001 : 0;
	if (nid == 1) return id != 0xf00 ? 0 : p == 4 ? 0x20000 | (chip.n.rbegin()->first - 1) : p == 5 ? 1 : p == 0xa ? 0xe05f0 : p == 0xb;
	if (nid == 0x20 && ((id >= 0x400 && id <= 0x500) || id >= 0xc00 && id <= 0xd00)) {	// the vendor widget's coefficients
		uint16_t &at = coefs[coefAt & 0xff];
		if (id == 0x500) coefAt = p; else if (id == 0xd00) return coefAt; else { coefAt++; if (id == 0x400) at = p; else return at; }
		return 0;
	}
	if (!chip.n.count(nid)) { if (id == 0xf00 && p == 9) return 0xf00000; if (id != 0xf00) unanswered++; return 0; }
	Node &w = chip.n[nid];
	switch (id) {
	case 0xf00: switch (p) { case 9: return w.w; case 0xa: return w.pcm; case 0xb: return 1; case 0xc: return w.pin; case 0xd: return w.ai; case 0x12: return w.ao; case 0xe: return w.c.size(); } return 0;
	case 0xf02: for (int i = 0; i < 4 && p + i < w.c.size(); i++) x |= w.c[p + i] << 8 * i; return x;
	case 0xf01: return w.sel; case 0x701: if (p < w.c.size()) w.sel = p; return 0;
	case 0x71c: case 0x71d: case 0x71e: case 0x71f: x = 8 * (id - 0x71c); w.cfg = (w.cfg & ~(0xffu << x)) | p << x; return 0;
	case 0xf1c: return w.cfg; case 0xf07: return w.ctl; case 0x707: w.ctl = p; return 0;
	case 0xf0c: return w.eapd; case 0x70c: w.eapd = p; return 0;
	case 0xf05: return w.power * 0x11; case 0x705: w.power = p; return 0;
	case 0xf06: return w.stream; case 0x706: w.stream = p; return 0;
	case 0xf09: return (w.pin & 4) && w.plugged ? 0x80000000 : 0;	// a pin that can't sense never says "plugged"
	case 0xf08: return w.unsol; case 0x708: if (w.w & 0x80) w.unsol = p; return 0;
	case 0xa00: return w.fmt; case 0x200: w.fmt = p; return 0;
	case 0xb00: return p & 0x8000 ? w.out[!(p & 0x2000)] : w.in[p & 15][!(p & 0x2000)];
	case 0x300: for (int s = 0; s < 2; s++) if (p & (s ? 0x1000 : 0x2000)) { if (p & 0x8000) w.out[s] = p; if (p & 0x4000) w.in[p >> 8 & 15][s] = p; } return 0;
	}
	return 0;
}
static void answer(uint32_t r, uint32_t from) { UInt16 wp = (dev->r16(HDA_RIRBWP) + 1) % 256; dev->rirb[wp] = (uint64_t)from << 32 | r; dev->w16(HDA_RIRBWP, wp); }
static void displayTurn(uint32_t v); static void displayLate();
static bool pchTurn();
void hostDelay()
{
	static bool up;
	struct Real { int was = oddReads; Real() { oddReads = 0; } ~Real() { oddReads = was; } } real;	// the machine itself reads right
	if (pchTurn()) return;
	if (dev && dev->regs) {
		bool now = dev->r32(HDA_GCTL) & HDA_GCTL_CRST;
		if (now && !up) {	// a reset clears the rings' registers; what sizes they can have stays
			resets++; corbDone = 0; dev->w32(HDA_GCTL, dev->r32(HDA_GCTL) & ~HDA_GCTL_UNSOL); dev->w8(HDA_CORBCTL, 0); dev->w8(HDA_RIRBCTL, 0); dev->w16(HDA_CORBWP, 0); dev->w16(HDA_RIRBWP, 0);
			dev->w8(HDA_CORBSIZE, 0x42); dev->w8(HDA_RIRBSIZE, 0x42);
		}
		up = now;
		if (now && thereAfter) dev->w16(HDA_STATESTS, resets >= thereAfter);
	}
	if (!answers) return;
	if (dev && dev->regs && (dev->r16(HDA_IRS) & HDA_IRS_ICB)) {	// one at a time, without the rings
		uint32_t v = dev->r32(HDA_IC);
		if (mute || displayAt || (deaf && int(v >> 20 & 0x7f) == deaf && (v >> 8 & 0xfff) == 0xf09) || (dead && int(v >> 20 & 0x7f) == dead)) return;
		if (answers > 0) answers--;
		dev->w32(HDA_IR, verb(v)); dev->w16(HDA_IRS, HDA_IRS_IRV); return;
	}
	if (!dev || !dev->corb || noRings || !(dev->r8(HDA_CORBCTL) & HDA_CORBCTL_CORBRUN)) return;
	if (corbDone && !dev->r16(HDA_CORBRP)) { corbDone = 0; dev->w16(HDA_RIRBWP, 0); }	// the driver started the rings anew
	while (corbDone != dev->r16(HDA_CORBWP)) {
		corbDone = (corbDone + 1) % 256; dev->w16(HDA_CORBRP, corbDone);
		if (answers > 0) answers--;
		uint32_t v = dev->corb[corbDone];
		if (displayAt && int(v >> 28) == displayAt) { displayTurn(v); continue; }
		if (spoken) spoken->push_back(v);
		if (displayAt) displayLate();
		if (mute) continue;
		if ((deaf && int(v >> 20 & 0x7f) == deaf && (v >> 8 & 0xfff) == 0xf09) || (dead && int(v >> 20 & 0x7f) == dead)) continue;
		answer(verb(v), v >> 28);
	}
}

// what leaves an amplifier in quarter dB, INT_MIN: nothing
static const int kSilent = -100000;
static int amp(uint8_t v, uint32_t caps) { return (caps >> 31) && (v & 0x80) ? kSilent : ((v & 0x7f) - int(caps & 0x7f)) * int((caps >> 16 & 0x7f) + 1); }
static int heardAt(int nid, int depth = 0)
{
	if (depth > 6 || !chip.n.count(nid)) return kSilent;
	Node &w = chip.n[nid]; int type = w.w >> 20 & 15, best = kSilent;
	if ((w.w & 0x400) && w.power) return kSilent;
	if (type == 0) {	// a DAC plays when it has a stream and its channels are ones the stream has
		if (!(w.stream >> 4) || (w.stream & 15) > (w.fmt & 15)) return kSilent;
		if ((w.stream & 15) != 0) return kSilent;	// surround channels: nothing in stereo's place
		best = 0;
	} else if (type == 4 && depth) return kSilent;
	else if (type == 2) { for (size_t i = 0; i < w.c.size(); i++) { int g = heardAt(w.c[i], depth + 1), a = amp(w.in[i][0], w.ai); if (g != kSilent && a != kSilent) best = IOMax(best, g + a); } }
	else if (w.sel < w.c.size()) best = heardAt(w.c[w.sel], depth + 1);
	if (best == kSilent) return best;
	if (type == 4 && (!(w.ctl & 0x40) || ((w.pin & 0x10000) && (!(w.eapd & 2) || (coefs[4] & 0x8000))))) return kSilent;
	if (w.w & 4) { int l = amp(w.out[0], w.ao), r = w.w & 1 ? amp(w.out[1], w.ao) : l; if (l == kSilent || r == kSilent) return kSilent; best += IOMin(l, r); }
	return best;
}
// does pin reach this widget, on the way that is open
static bool hears(int nid, int pin, int depth = 0)
{
	Node &w = chip.n[nid]; int type = w.w >> 20 & 15;
	if (depth > 6 || ((w.w & 0x400) && w.power)) return false;
	if (nid == pin) return w.ctl & 0x20;
	if (type == 4 || type == 0) return false;
	if (type == 1 && !(w.stream >> 4)) return false;
	for (size_t i = 0; i < w.c.size(); i++) {
		if (type != 2 && i != w.sel) continue;
		int k = type == 2 ? i : (w.w >> 1 & 1) && type == 1 ? 0 : i;	// an ADC has one input amplifier
		if ((w.w & 2) && (w.in[k][0] & 0x80) && (w.ai >> 31)) continue;
		if (chip.n.count(w.c[i]) && hears(w.c[i], pin, depth + 1)) return true;
	}
	return false;
}

static int bad; static std::string who; static const char *only;
static bool ok(bool c, const char *f, ...) { if (c) return true; char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("FAILED %s: %s\n", who.c_str(), b); bad++; return false; }
static void plug(int pin, bool in)
{
	Node &w = chip.n[pin]; w.plugged = in;
	if ((w.pin & 4) && (w.unsol & 0x80)) { dev->unsolFrom[dev->unsolWrite % 16] = 0; dev->unsol[dev->unsolWrite++ % 16] = (UInt32)(w.unsol & 0x3f) << 26; }
	AnathemaHDADevice::interrupt(dev, nullptr, 0);
	for (int i = 0; i < 4 && dev->jackDelay->armed; i++) { dev->jackDelay->armed = false; AnathemaHDADevice::jackTimer(dev, nullptr); }
}
static IOAudioControl *control(AnathemaHDAEngine *e, int kind) { if (e && e->controls) for (auto *c : *e->controls) if (c->kind == kind) return c; return nullptr; }
// as IOAudioControl does it: a value that is refused is not kept
static bool turn(IOAudioControl *c, SInt32 v) { SInt32 o = c->v; bool took = c->h(c->t, c, o, v) == kIOReturnSuccess; if (took) c->v = v; return took; }

// System Settings shows one line for each source on offer: there must be the one in use and no other
static bool called(AnathemaHDAEngine *e, UInt32 code, const char *name)
{
	auto *c = (IOAudioSelectorControl *)control(e, 3);
	return ok(c && c->v == (SInt32)code && c->offered.size() == 1 && c->offered.begin()->first == c->v && c->offered.begin()->second == name,
		  "the output is not called %s but %s", name, !c ? "nothing" : c->offered.size() != 1 ? "several things" : c->offered.begin()->second.c_str());
}

static void (*inBetween)();
static void nap(uint16_t *statests)	// macOS stops the engines first and starts them again afterwards
{
	AnathemaHDAEngine *out = dev->engines[kAnaHDAOutput];
	out->performAudioEngineStop();
	dev->performPowerStateChange(kIOAudioDeviceActive, kIOAudioDeviceSleep, nullptr);
	memset((void *)dev->regs, 0, 0x100); *(UInt16 *)(dev->regs + HDA_GCAP) = 0x4401; *statests = 1; dev->regs[HDA_CORBSIZE] = dev->regs[HDA_RIRBSIZE] = 0x42; corbDone = 0;
	dev->pci->cfg[0x42] = 0x51;
	if (inBetween) inBetween();
	for (auto &[nid, w] : chip.n) { Node f; f.w = w.w; f.pin = w.pin; f.ai = w.ai; f.ao = w.ao; f.pcm = w.pcm; f.c = w.c; f.plugged = w.plugged; w = f; }
	dev->performPowerStateChange(kIOAudioDeviceSleep, kIOAudioDeviceActive, nullptr);
	out->performAudioEngineStart();
}

static void machine(uint32_t sub)
{
	std::vector<int> speakers, phones, inmics, exmics;
	for (auto &[nid, w] : chip.n) {
		if ((w.w >> 20 & 15) != 4 || w.cfg >> 30 == 1) continue;
		int device = w.cfg >> 20 & 15; bool fixed = w.cfg >> 30 == 2;
		if (device == 1 && fixed && (w.pin & 0x10)) speakers.push_back(nid);
		if (device == 2 && !fixed) phones.push_back(nid);
		if (device == 10) (fixed ? inmics : exmics).push_back(nid);
	}
	static UInt8 regs[0x4000]; memset(regs, 0, sizeof regs); corbDone = 0; unanswered = 0; said.clear();
	IOPCIDevice *pci = new IOPCIDevice; pci->bar = regs; pci->configWrite16(0, 0x1022); pci->configWrite16(2, 0x15e3);
	pci->cfg[0x42] = 0x51; pci->cfg[0x44] = 0x07; pci->configWrite16(0x2c, sub >> 16); pci->configWrite16(0x2e, sub);
	*(UInt16 *)(regs + HDA_GCAP) = 0x4401; *(UInt16 *)(regs + HDA_STATESTS) = 1; regs[HDA_CORBSIZE] = regs[HDA_RIRBSIZE] = 0x42;
	coefsAtPowerOn(); dev = new AnathemaHDADevice;
	if (!ok(dev->initHardware(pci), "the driver does not start")) { if (quiet) fputs(said.c_str(), stdout); return; }

	ok(pci->cfg[0x42] == 0x52 && !(pci->cfg[0x44] & 7), "the AMD controller does not snoop");
	// Same ALC1220 analog pins on two ASUS desktops. Only 8724 has S/PDIF on pin 1e.
	const bool asus1220 = chip.vid == 0x10ec1168 && (sub == 0x10438724 || sub == 0x1043886d);
	if (asus1220)
		ok(!!dev->engines[kAnaHDADigital] == (sub == 0x10438724), "wrong S/PDIF output for pin 1e");
	AnathemaHDAEngine *out = dev->engines[kAnaHDAOutput];
	ok(out->performAudioEngineStart() == 0, "the output does not start");
	auto check = [&](const char *when, bool phonesPlay, bool silent) {
		if (asus1220) {
			// The stereo stream reaches green. All three line jacks should mute together.
			const bool muted = phonesPlay || silent;
			ok((heardAt(0x14) == kSilent) == muted, "%s: wrong signal on green line out", when);
			for (int pin : {0x14, 0x15, 0x16}) {
				auto jack = chip.n.find(pin);
				if (!ok(jack != chip.n.end(), "%s: missing line out %02x", when, pin)) continue;
				for (int ch : {0, 1})
					ok(!!(jack->second.out[ch] & 0x80) == muted, "%s: wrong mute on line out %02x channel %d", when, pin, ch);
			}
		}
		for (int p : speakers) { bool h = heardAt(p) != kSilent; ok(h == (!phonesPlay && !silent), "%s: speaker %02x is %s", when, p, h ? "heard" : "silent"); }
		if (phonesPlay) for (int p : phones) { bool h = heardAt(p) != kSilent; if (chip.n[p].plugged || !(chip.n[p].pin & 4) || speakers.empty()) ok(h == !silent, "%s: headphones %02x are %s", when, p, h ? "heard" : "silent"); }
	};
	IOAudioControl *vol = control(out, 1), *mute = control(out, 2);
	auto volume = [&](const char *when, std::vector<int> &pins) {
		if (!ok(vol && vol->hi > 0, "%s: no volume control", when)) return;
		SInt32 was = vol->v; turn(vol, vol->hi); std::vector<int> a, b; for (int p : pins) a.push_back(heardAt(p));
		turn(vol, vol->hi / 2); for (int p : pins) b.push_back(heardAt(p));
		for (size_t i = 0; i < pins.size(); i++) ok(a[i] != kSilent && b[i] != kSilent && a[i] - b[i] >= 40, "%s: the volume keys do not move pin %02x (%d, %d)", when, pins[i], a[i], b[i]);
		turn(vol, was);
	};
	bool lines = false; for (auto &[nid, w] : chip.n) lines |= (w.w >> 20 & 15) == 4 && w.cfg >> 30 != 1 && (w.cfg >> 20 & 15) == 0;	// a desktop
	bool alone = speakers.empty() && !lines;
	check("nothing plugged in", alone, false);
	if (speakers.empty() && lines) called(out, kIOAudioSelectorControlSelectionValueLine, "Line Out");
	if (speakers.size()) { called(out, kIOAudioSelectorControlSelectionValueInternalSpeaker, "Internal Speakers"); volume("speakers", speakers); }
	for (int p : phones) {
		plug(p, true); check("headphones in", true, false); called(out, kIOAudioSelectorControlSelectionValueHeadphones, "Headphones");
		std::vector<int> one{ p }; volume("headphones", one);
		turn(mute, 1); check("headphones in, muted", true, true); ok(heardAt(p) == kSilent, "muted: headphones %02x are heard", p); turn(mute, 0); check("headphones in, unmuted", true, false);
		plug(p, false); check("headphones out again", alone, false);
	}
	turn(mute, 1); check("muted", false, true); turn(mute, 0); check("unmuted", alone, false);
	out->performAudioEngineStop(); out->performAudioEngineStart(); check("stopped and started", alone, false);

	auto records = [&](int pin, const char *what, bool internal) {
		for (int i = 0; i < dev->nInputs; i++) {
			if (dev->inputs[i].pin != pin) continue;
			ok((dev->inputs[i].code == kIOAudioSelectorControlSelectionValueInternalMicrophone) == internal, "%s %02x is called %s", what, pin, dev->inputs[i].name);
			AnathemaHDAEngine *e = dev->engines[kAnaHDAInput + i];
			if (!ok(e && e->performAudioEngineStart() == 0, "%s %02x does not start", what, pin)) return;
			ok(hears(dev->inputs[i].adc, pin), "%s %02x records silence", what, pin);
			IOAudioControl *m = control(e, 2); if (ok(m, "%s %02x has no mute", what, pin)) { turn(m, 1); ok(!hears(dev->inputs[i].adc, pin), "%s %02x muted: still records", what, pin); turn(m, 0); ok(hears(dev->inputs[i].adc, pin), "%s %02x unmuted: records silence", what, pin); }
			if (!internal && (chip.n[pin].pin & 0x1700)) ok(chip.n[pin].ctl & 7, "%s %02x has no bias voltage", what, pin);
			e->performAudioEngineStop();
			return;
		}
		ok(false, "%s %02x is not offered", what, pin);
	};
	if (vol) turn(vol, vol->hi - 9);
	int gains[2] = { speakers.empty() ? 0 : heardAt(speakers[0]), 0 };
	nap((uint16_t *)(regs + HDA_STATESTS)); check("after sleep", alone, false);
	ok(pci->cfg[0x42] == 0x52, "after sleep: the AMD controller does not snoop");
	if (speakers.size()) ok(heardAt(speakers[0]) == gains[0], "after sleep: the speakers' volume was %d, is %d", gains[0], heardAt(speakers[0]));
	for (int p : phones) { plug(p, true); check("after sleep, headphones in", true, false); nap((uint16_t *)(regs + HDA_STATESTS)); check("slept with headphones in", true, false); plug(p, false); check("after sleep, headphones out", alone, false); }
	if (phones.size()) { chip.n[phones[0]].plugged = false; turn(mute, 1); nap((uint16_t *)(regs + HDA_STATESTS)); check("slept muted", false, true); turn(mute, 0); check("slept muted, then unmuted", alone, false); }
	// a codec that fails after the wake: macOS must not wait for it, and the next sleep brings it back
	UInt16 *there = (uint16_t *)(regs + HDA_STATESTS); uint64_t t;
	auto fails = [&](const char *how, int answer, int shows) {
		for (int again = 0; again < 2; again++) {
			said.clear(); resets = 0; answers = answer; thereAfter = shows; t = waited; nap(there); t = waited - t;
			ok(t < 1500000, "%s: the wake took %d ms", how, int(t / 1000));
			ok(said.find("did not come back") != std::string::npos, "%s: the log does not say so", how);
			ok(out->performAudioEngineStart() != 0 && !(dev->r8(out->sd(HDA_SD_CTL)) & HDA_SD_CTL_RUN), "%s: the output runs without a codec", how);
			if (dev->nInputs) { ok(dev->engines[kAnaHDAInput]->performAudioEngineStart() != 0, "%s: an input runs without a codec", how); dev->engines[kAnaHDAInput]->performAudioEngineStop(); }
			t = waited; if (vol) { turn(vol, vol->hi - 9 - again); } turn(mute, 1); turn(mute, 0); ok(waited - t < 20000, "%s: a volume key takes %d ms", how, int((waited - t) / 1000));
		}
		said.clear(); resets = 0; answers = -1; thereAfter = 0; nap(there); check(how, alone, false);
		ok(!dev->immediate, "%s: left with immediate commands", how);
	};
	fails("no codec there after the wake", -1, 100); fails("a codec that never answers", 0, 0); fails("a codec that stops answering", 20, 0); fails("a codec that stops answering late", 90, 0);
	resets = 0; thereAfter = 2; nap(there); check("a codec that shows up at the second reset", alone, false); thereAfter = 0;
	// what comes while everything sleeps: a volume key, a plug's timer, an interrupt; the registers give all ones or nothing
	inBetween = [] { answers = 0; if (IOAudioControl *v = control(dev->engines[kAnaHDAOutput], 1)) turn(v, v->hi - 12); dev->jackDelay->armed = false; AnathemaHDADevice::jackTimer(dev, nullptr);
		UInt8 keep[0x100]; memcpy(keep, (void *)dev->regs, 0x100); memset((void *)dev->regs, 0xff, 0x100); AnathemaHDADevice::interrupt(dev, nullptr, 0); memcpy((void *)dev->regs, keep, 0x100); answers = -1; };
	said.clear(); nap(there); inBetween = nullptr; check("a volume key while asleep", alone, false);
	if (vol && speakers.size()) { int g = heardAt(speakers[0]); turn(vol, vol->hi - 12); ok(heardAt(speakers[0]) == g, "the volume set while asleep is lost"); }
	ok(!dev->immediate && said.find("timed out") == std::string::npos, "a verb went out while asleep");
	ok(!phones.size() || said.find("headphones in:") == std::string::npos, "a plug was seen while asleep");
	{ UInt16 n = dev->rirbEntries, r = dev->rirbRead; UInt8 keep[0x100]; memcpy(keep, regs, 0x100); memset(regs, 0xff, 0x100); dev->rirbEntries = 16; dev->rirbRead = 0; alarm(5); dev->pollRing(nullptr); alarm(0); dev->rirbEntries = n; dev->rirbRead = r; memcpy(regs, keep, 0x100); }
	said.clear();
	for (int p : inmics) records(p, "internal microphone", true);
	for (int p : exmics) records(p, "microphone jack", false);
	for (int i = 0; i < dev->nInputs; i++) for (int k = 0; k < i; k++) ok(dev->inputs[i].pin != dev->inputs[k].pin, "pin %02x is offered twice", dev->inputs[i].pin);
	if (inmics.size() && dev->nInputs) ok(dev->inputs[0].code == kIOAudioSelectorControlSelectionValueInternalMicrophone, "the internal microphone is not the first input");
	ok(!unanswered, "%d verbs to widgets that are not there", unanswered);
	ok(said.find("timed out") == std::string::npos, "a verb timed out");
}
#include "screens.h"
#include "faults.h"
#include "pch.h"
#include "lineout.h"
#include "late.h"
int main(int argc, char **argv)
{
	FILE *f = fopen(argv[1], "r"); if (argc > 2) { only = argv[2]; quiet = false; }
	char l[2000]; Codec now = {}; int run = 0, failed = 0;
	while (f && fgets(l, sizeof l, f)) {
		uint32_t a, b, c, d, e, g; int u = 0; char o[64];
		if (sscanf(l, "codec %x", &a) == 1) { now = {}; now.vid = a; }
		else if (sscanf(l, "node %x %x %x %x %x %x %n", &a, &b, &c, &d, &e, &g, &u) == 6) { Node &w = now.n[a]; w.w = b; w.pin = c; w.ai = d; w.ao = e; w.pcm = g; for (char *q = strtok(l + u, ",\n"); q && *q != '-'; q = strtok(nullptr, ",\n")) w.c.push_back(strtoul(q, nullptr, 16)); }
		else if (sscanf(l, "machine %x %63s %n", &a, o, &u) == 2) {
			char s[16]; snprintf(s, sizeof s, "%08x", a); if (only && strcmp(only, s) && strcmp(only, "faults") && strcmp(only, "pch") && strcmp(only, "lineout") && strcmp(only, "late") && a != 0x102806bb) continue;
			chip = now; for (char *q = strtok(l + u, " \n"); q; q = strtok(nullptr, " \n")) if (sscanf(q, "%x=%x", &b, &c) == 2) chip.n[b].cfg = c;
			if (a == 0x102806bb) desktop = chip;
			everyChip.push_back(chip);
			if (only && strcmp(only, s)) continue;
			who = std::string(s) + " (" + std::to_string(now.vid & 0xf) + ")"; snprintf(o, sizeof o, "%08x ALC%x", a, now.vid & 0xffff); who = o;
			int before = bad; machine(a); run++; failed += bad != before; dev = nullptr;
		}
	}
	if (!only || !strcmp(only, "screens")) { int before = bad; run++; allScreens(); failed += bad != before; }
	if (!only || !strcmp(only, "faults")) { int before = bad; run++; allFaults(); failed += bad != before; }
	if (!only || !strcmp(only, "lineout")) { int before = bad; run++; allLineOuts(); failed += bad != before; }
	if (!only || !strcmp(only, "late")) { int before = bad; run++; allLate(); failed += bad != before; }
	if (!only || !strcmp(only, "pch")) { int before = bad; run++; allPch((std::string(argv[1]).substr(0, std::string(argv[1]).rfind('/')) + "/../Info.plist").c_str()); failed += bad != before; }
	printf("%d machines, %d with faults, %d faults\n", run, failed, bad);
	return bad || !run;
}
