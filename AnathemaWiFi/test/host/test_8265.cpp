/*
 * The 8265 on a fake card (host test, the driver's own source on kit.h): start, scan, join, frames both ways, and what
 * goes wrong. fake_8265.h was written from iwm(4) by somebody who did not see the driver, and counts every rule broken.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define ANX_KIT_REGS
#include "fake_8265.h"          /* first: the driver's register names are macros */
#include <algorithm>
#include "../../src/iwl/IwlBackend.cpp"

static int bad;
static const char *what = "";
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", what); printf(__VA_ARGS__); printf(" (last line: %s)\n", kitLastLog); } } while (0)

/* a firmware file with the sections and capability bits of iwlwifi-8265-36.ucode; the sections are short and made up */
enum { kFwLen = 1 << 20 };
static uint8_t fwFile[kFwLen];
static char fwFileName[] = "iwlwifi-8265-36.ucode";
extern "C" {
const struct anx_iwl_fw_image anx_iwl_fw_images[1] = { { fwFileName, fwFile, kFwLen } };
const unsigned int anx_iwl_fw_count = 1;
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; } bool anx_fw_need(const char *const *, unsigned) { return true; }
}
static std::vector<Fake8265::Sect> initList, rtList;

static void makeFile()
{
	uint32_t o = 88;
	auto w = [&](uint32_t v) { memcpy(fwFile + o, &v, 4); o += 4; };
	auto sec = [&](uint32_t type, uint32_t addr, uint32_t len, std::vector<Fake8265::Sect> &l) {
		w(type); w(len + 4); w(addr);
		l.push_back({ addr, fwFile + o, len });
		for (uint32_t i = 0; i < len; i++) fwFile[o + i] = (uint8_t)(i * 7 + addr + type);
		o += (len + 3) & ~3u;
	};
	auto image = [&](uint32_t type, std::vector<Fake8265::Sect> &l) {
		sec(type, 0x404000, 696, l); sec(type, 0x800000, 40000, l); sec(type, 0, 70000, l); sec(type, 0x448000, 5000, l);
		if (type == 20) sec(type, 0x410000, 3000, l);
		sec(type, 0xffffcccc, 32, l);
		sec(type, 0x405000, 696, l); sec(type, 0xc0080000, 9000, l); sec(type, 0xc0880000, 3000, l); sec(type, 0x80458000, 6000, l);
		sec(type, 0xaaaabbbb, 4, l); sec(type, 0x440000, 664, l); sec(type, 0x1000000, 159744, l);
	};
	auto bits = [&](uint32_t type, std::initializer_list<int> on) {
		uint32_t m[4] = {};
		for (int b : on) m[b / 32] |= 1u << b % 32;
		for (uint32_t i = 0; i < 4; i++) if (m[i]) { w(type); w(8); w(i); w(m[i]); }
	};
	auto one = [&](uint32_t type, std::initializer_list<uint32_t> v) { w(type); w((uint32_t)v.size() * 4); for (uint32_t x : v) w(x); };
	uint32_t magic = 0x0a4c5749; memcpy(fwFile + 4, &magic, 4);
	one(27, { 2 }); one(32, { 0x27000 });
	image(19, rtList); image(20, initList);
	one(22, { 0, 0x088e10db, 0x0b02909b }); one(22, { 1, 0x1b8e00db, 0 });
	one(23, { 0x00330018 }); one(31, { 52 }); one(36, { 36, 0xc8e8e144, 0 });
	bits(29, { 0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 19, 20, 23, 24, 26, 27, 28, 30, 31, 32, 33, 34, 35, 38, 39, 40 });
	bits(30, { 0, 1, 2, 3, 4, 5, 8, 9, 12, 16, 17, 18, 19, 20, 22, 23, 24, 26, 27, 28, 31, 33, 34, 41, 64, 65, 66, 67, 70, 71, 73, 74, 75, 76, 77, 78, 80, 81, 84, 88 });
	w(0xfff); w(kFwLen - o - 4);            /* a kind nobody knows, up to the end */
}

struct Client : WiFiBackendClient {
	std::vector<WiFiScanResult> seen; std::vector<std::vector<uint8_t>> rx; unsigned fatal = 0; uint32_t state = 0; int scans = 0;
	void wifiScanResult(const WiFiScanResult &r) override { seen.push_back(r); }
	void wifiScanDone(int) override { scans++; }
	void wifiLinkChanged(uint32_t s, int) override { state = s; }
	void wifiRxPacket(const uint8_t *f, size_t n) override { rx.emplace_back(f, f + n); }
	void wifiFatalError(int) override { fatal++; }
};

struct Card {
	static Card *&it() { static Card *p; return p; }
	Fake8265 hw; Client cl; IOPCIDevice *pci; IwlBackend *b = nullptr;
	Card()
	{
		it() = this;
		hw.init = initList; hw.rt = rtList; hw.nScanChannels = 52;
		static uint8_t none[0x2000];
		kitRegs = none; kitRegsLen = sizeof none;       /* the card's BAR is 8 KiB; nothing reads this memory */
		pci = new IOPCIDevice;
		pci->configWrite16(kIOPCIConfigVendorID, 0x8086); pci->configWrite16(kIOPCIConfigDeviceID, 0x24fd);
		hw.onIrq = [] { it()->irq(); };
		b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		if (b) b->ctlThread = current_thread();         /* the test asks as the driver's own thread does */
	}
	~Card() { if (b) b->ctlThread = nullptr; delete b; it() = nullptr; }
	void irq()
	{
		if (!b || !b->irq || !b->irq->on || b->wl->gate) return;
		b->wl->closeGate(); b->interrupt(b->irq, 1); b->wl->openGate();
	}
	void idle(int ms) { for (int i = 0; i < ms; i++) IOSleep(1); }
	int scan() { WiFiScanRequest q; memset(&q, 0, sizeof q); cl.seen.clear(); return b->doScan(q); }
	int join()
	{
		WiFiJoinParams p; memset(&p, 0, sizeof p);
		memcpy(p.ssid, "anathema", 8); p.ssidLen = 8; p.security = kWiFiSecOpen;
		return b->doJoin(p);
	}
	void rules() { T(hw.violations == 0, "%d rules of the card broken, first: %s", hw.violations, hw.complaints.empty() ? "" : hw.complaints[0].c_str()); }
};

static void wholeWay()
{
	what = "start, scan, join";
	Card c;
	T(c.b, "no backend"); if (!c.b) return;
	int r = c.b->powerOn();
	T(r == kWiFiOK, "powerOn %d", r); if (r) { c.rules(); return; }
	T(!memcmp(c.b->mac, c.hw.mac, 6), "the address from the NVM");
	T(c.hw.alives == 2, "%d images alive", c.hw.alives);
	r = c.scan();
	T(r == kWiFiOK, "scan %d", r);
	bool two = false, five = false;
	for (auto &s : c.cl.seen) if (s.ssidLen == 8 && !memcmp(s.ssid, "anathema", 8)) {
		two |= s.channel == 6 && s.rssi == -45; five |= s.channel == 36 && s.rssi == -60; }
	T(two && five, "both access points with channel and signal (%zu results)", c.cl.seen.size());
	r = c.join();
	T(r == kWiFiOK && c.b->linkState == kLinkUp, "join %d, link %u", r, c.b->linkState);
	T(std::count(c.hw.cmdLog.begin(), c.hw.cmdLog.end(), (uint32_t)TIME_QUOTA_CMD) + std::count(c.hw.cmdLog.begin(), c.hw.cmdLog.end(), (uint32_t)(0x100 | TIME_QUOTA_CMD)), "no time quota");

	/* a frame out, more of them than the ring has places, and one in */
	std::vector<std::vector<uint8_t>> sent;
	c.hw.onFrame = [&](const uint8_t *f, uint32_t n) { if ((f[0] & 0x0c) == 8) sent.emplace_back(f, f + n); };
	uint8_t e[114]; memset(e, 0x42, sizeof e); memset(e, 0xff, 6); memcpy(e + 6, c.b->mac, 6); e[12] = 8; e[13] = 0;
	unsigned took = 0;
	for (int i = 0; i < 600; i++) { e[14] = (uint8_t)i; e[15] = (uint8_t)(i >> 8);
		int x = c.b->tx(e, sizeof e); if (x == kWiFiOK) took++; else c.idle(5); if (x) i--; if (kitNs > 400000000000ull) break; }
	c.idle(50);
	T(took == 600 && sent.size() == 600, "%u frames taken, %zu on the air", took, sent.size());
	bool order = true;
	for (size_t i = 0; i < sent.size(); i++) { auto &f = sent[i]; order &= f.size() > 40 && f[f.size() - 100] == (uint8_t)i && f[f.size() - 99] == (uint8_t)(i >> 8); }
	T(order, "in order and whole");
	uint8_t d[24 + 8 + 60] = { 0x08, 0x02 };
	memcpy(d + 4, c.b->mac, 6); memcpy(d + 10, c.b->cur.r.bssid, 6); memcpy(d + 16, "\x02\0\0\0\0\7", 6); d[22] = 0x10;
	memcpy(d + 24, "\xaa\xaa\3\0\0\0\x08\0", 8); memset(d + 32, 0x37, 60);
	c.hw.deliver(d, sizeof d, -50, c.b->cur.r.channel); c.idle(20);
	T(c.cl.rx.size() == 1 && c.cl.rx[0].size() == 74 && c.cl.rx[0][73] == 0x37 && c.cl.rx[0][12] == 8, "a data frame in (%zu)", c.cl.rx.size());
	c.hw.deliver(d, sizeof d, -50, 6, 2); c.idle(20);
	T(c.cl.rx.size() == 1, "a frame with a wrong checksum got through");
	/* the receive ring goes round several times */
	for (int i = 0; i < 1500; i++) { d[22] = (uint8_t)(i << 4); d[23] = (uint8_t)(i >> 4); c.hw.deliver(d, sizeof d, -50, 6); c.idle(1); }
	c.idle(50);
	T(c.cl.rx.size() == 1501, "%zu of 1500 frames in", c.cl.rx.size() - 1);
	c.b->powerOff();
	T(!c.b->isPoweredOn(), "off");
	r = c.b->powerOn();
	T(r == kWiFiOK && c.scan() == kWiFiOK && c.join() == kWiFiOK, "a second time (%d)", r);
	c.b->powerOff();
	for (uint32_t u : c.hw.unknown) printf("  the model doesn't know command 0x%x\n", u);
	c.rules();
}

/* powerOn must fail, in good order, and a healthy card must work afterwards */
template <class F> static void fails(const char *name, F knob, bool attaches = true)
{
	what = name;
	Card c;
	T(c.b || !attaches, "no backend"); if (!c.b) return;
	knob(c.hw);
	int r = c.b->powerOn();
	T(r != kWiFiOK && !c.b->isPoweredOn(), "powerOn said %d", r);
	c.hw.failChunk = 0; c.hw.noAlive = false; c.hw.cardGone = false; c.hw.muteCmd = -1; c.hw.rfKill = false;
	r = c.b->powerOn();
	T(r == kWiFiOK, "afterwards %d", r);
	c.b->powerOff();
	c.rules();
}

static void chunk() { fails("a chunk that never loads", [](Fake8265 &h) { h.failChunk = 3; }); }
static void silent() { fails("no ALIVE", [](Fake8265 &h) { h.noAlive = true; }); }
static void nvm() { fails("no answer to the NVM", [](Fake8265 &h) { h.muteCmd = f8265reg::NVM_ACCESS; }); }
static void gone() { fails("the card is gone", [](Fake8265 &h) { h.cardGone = true; }); }

static void fwError()
{
	what = "a firmware error while joined";
	Card c; if (!c.b || c.b->powerOn() || c.scan() || c.join()) { T(false, "no link"); return; }
	c.hw.raiseFwError(); c.idle(5);
	T(c.b->events & EV_FW_ERROR && c.b->fwDead, "not noticed");
	c.rules();
}
static void radioSwitch()
{
	what = "the radio switch";
	Card c; if (!c.b || c.b->powerOn()) { T(false, "no start"); return; }
	c.hw.setRfKill(true); c.idle(5);
	T(c.b->events & EV_RF_KILL && c.b->radioOff(), "not noticed");
	c.rules();
}
static void longFrame()
{
	what = "a frame longer than its packet";
	Card c; if (!c.b || c.b->powerOn()) { T(false, "no start"); return; }
	c.hw.badRxLen = true;                           /* the next packet, the answer to the scan command, says it has 16 KiB */
	T(c.scan() != kWiFiOK && c.b->fwDead, "believed");
	c.rules();
}
static void noMemory()
{
	what = "no memory";
	long calls, early;                              /* early: asked for at attach, and again at the start if they were missing */
	{ kitDmaCalls = 0; Card c; early = kitDmaCalls; if (c.b) c.b->powerOn(); calls = kitDmaCalls; }
	T(calls > 20, "%ld allocations", calls);
	for (long i = 1; i <= calls; i++) {
		const long dma = kitDmaLive, heap = kitMallocLive;
		{ kitDmaCalls = 0; kitDmaFail = i; Card c; if (c.b) { T((c.b->powerOn() == kWiFiOK) == (i <= early), "allocation %ld of %ld (%ld at attach)", i, calls, early); } kitDmaFail = 0; c.rules(); }
		T(kitDmaLive == dma && kitMallocLive == heap, "allocation %ld: something isn't given back", i);
	}
}

/* ---- WPA2: the access point and the card's CCMP are fake_wpa2.h's and fake_8265.h's ---- */

struct Locked : Card {
	std::string log; uint64_t bcnAt = 0;            /* what the driver said; the access point's next beacon */
	int eapol = 0;                                  /* handshake frames under the pairwise key */
	std::vector<std::vector<uint8_t>> plain, air;   /* data frames as the access point read them, and as they were sent */
	Locked()
	{
		for (auto &a : hw.aps) a.passphrase = "correct horse battery";
		kitOnLog = [](const char *l) { static_cast<Locked *>(it())->log += l; };
		hw.onPlain = [this](const uint8_t *f, uint32_t n) {    /* the handshake's own frames apart */
			size_t h = fw2::dataHdrLen(f);
			if (n >= h + 8 && f[h + 6] == 0x88 && f[h + 7] == 0x8e) eapol++; else plain.emplace_back(f, f + n); };
		hw.onFrame = [this](const uint8_t *f, uint32_t n) { if ((f[0] & 0x0c) == 8) air.emplace_back(f, f + n); };
	}
	~Locked() { kitOnLog = nullptr; }
	bool on() { return b && !b->powerOn() && !scan(); }
	int join2(const char *pass = "correct horse battery")
	{
		WiFiJoinParams p; memset(&p, 0, sizeof p);
		memcpy(p.ssid, "anathema", 8); p.ssidLen = 8; p.security = kWiFiSecWPA2PSK; strcpy(p.passphrase, pass);
		return b->doJoin(p);
	}
	/* the driver's own control loop, for so long, and then it is told to stop; what it gave to the firmware or answered in
	 * that time is its own doing */
	static uint64_t &until() { static uint64_t t; return t; }
	void serve(int ms)
	{
		static void (*was)(); was = kitOnSleep; until() = kitNs + ms * 1000000ull;
		kitOnSleep = [] {
			auto *c = static_cast<Locked *>(it());
			if (c->hw.wpaAp && kitNs >= c->bcnAt) { c->bcnAt = kitNs + 102400000; c->hw.beacon(*c->hw.wpaAp, false); }
			was(); if (kitNs >= until()) { auto *b = it()->b; b->quitting = true; b->events |= EV_QUIT; }
		};
		b->ctlLoop();
		kitOnSleep = was; b->quitting = false; b->events &= ~EV_QUIT;
	}
	/* one frame to the access point: true if it read exactly what was sent */
	bool out(uint8_t mark)
	{
		uint8_t e[114]; memset(e, mark, sizeof e); memset(e, 0xff, 6); memcpy(e + 6, b->mac, 6); e[12] = 8; e[13] = 0;
		size_t was = plain.size();
		if (b->tx(e, sizeof e)) return false;
		serve(20);
		if (plain.size() != was + 1) return false;
		auto &f = plain.back();
		return f.size() > 100 && !memcmp(f.data() + f.size() - 100, e + 14, 100);
	}
	/* one frame from it: how many the front end got, each looked at */
	int in(uint8_t mark, bool group = false, Fake8265::ApTx how = Fake8265::Good)
	{
		uint8_t d[60]; memset(d, mark, sizeof d);
		size_t was = cl.rx.size();
		T(hw.apSend(0x0800, d, sizeof d, group, how), "the access point has no key");
		serve(10);
		for (size_t i = was; i < cl.rx.size(); i++) {
			auto &f = cl.rx[i]; size_t mic = hw.rxKeepMic ? 8 : 0;  /* the MIC stays behind the packet, which names its own length */
			T((f.size() == 74 || f.size() == 74 + mic) && f[12] == 8 && f[13] == 0 && !memcmp(f.data() + 14, d, 60) && !memcmp(f.data(), group ? (const uint8_t *)"\377\377\377\377\377\377" : b->mac, 6),
				"frame 0x%x came as %zu other bytes", mark, f.size());
		}
		return (int)(cl.rx.size() - was);
	}
	void bothWays(uint8_t m) { T(out(m), "0x%x: not out", m); T(in(m) == 1, "0x%x: not in", m); T(in(m, true) == 1, "0x%x: broadcast not in", m); }
};

static void locked(const char *name, bool keepMic)
{
	what = name;
	Locked c; c.hw.rxKeepMic = keepMic;
	if (!c.on()) { T(false, "no start"); return; }
	bool seen = false;
	for (auto &s : c.cl.seen) if (s.ssidLen == 8 && !memcmp(s.ssid, "anathema", 8)) seen |= s.security == kWiFiSecWPA2PSK;
	T(seen, "the scan doesn't say WPA2");
	int r = c.join2();
	T(r == kWiFiOK && c.b->linkState == kLinkUp, "join %d, link %u, %s%s", r, c.b->linkState, c.hw.wpa.why.c_str(), c.hw.assocRefusal.c_str());
	if (r) { c.rules(); return; }
	T(c.hw.wpa.state == fw2::Authenticator::Done && c.hw.wpa.handshakes == 1 && c.hw.wpa.micFailures == 0, "the access point isn't content: %s", c.hw.wpa.why.c_str());
	T(c.hw.keyInstalls == 2, "%d keys in the card", c.hw.keyInstalls);
	c.bothWays(0x11);

	/* more than the ring has places, in order, all encrypted by the card, numbers rising (the model looks at those) */
	c.plain.clear(); c.air.clear();
	int before = c.hw.hwEncrypted;
	uint8_t e[114]; memset(e, 0x42, sizeof e); memset(e, 0xff, 6); memcpy(e + 6, c.b->mac, 6); e[12] = 8; e[13] = 0;
	for (int i = 0; i < 600 && kitNs < 400000000000ull; ) { e[14] = (uint8_t)i; e[15] = (uint8_t)(i >> 8); if (c.b->tx(e, sizeof e)) c.serve(5); else i++; }
	c.serve(50);
	T(c.plain.size() == 600 && c.hw.hwEncrypted == before + 600, "%zu read, %d encrypted", c.plain.size(), c.hw.hwEncrypted - before);
	bool order = true, hidden = true;
	for (size_t i = 0; i < c.plain.size(); i++) { auto &f = c.plain[i]; order &= f.size() > 100 && f[f.size() - 100] == (uint8_t)i && f[f.size() - 99] == (uint8_t)(i >> 8); }
	for (auto &f : c.air) hidden &= (f[1] & 0x40) != 0;
	T(order, "in order and whole"); T(hidden, "a data frame went out in the clear");

	/* what must not get in */
	T(c.in(0x21, false, Fake8265::BadMic) == 0, "a wrong MIC got in");
	T(c.in(0x22, true, Fake8265::BadMic) == 0, "a broadcast with a wrong MIC got in");
	c.hw.badMicPlain = true;                        /* the same from a card that hands the text over */
	T(c.in(0x2a, false, Fake8265::BadMic) == 0 && c.in(0x2b, true, Fake8265::BadMic) == 0, "a decrypted frame with a wrong MIC got in");
	T(c.in(0x23) == 1, "the frame after it is gone");
	T(c.in(0x24, false, Fake8265::Replay) == 0, "a packet number twice got in");
	T(c.in(0x25, true) == 1, "broadcast");
	T(c.in(0x26, true, Fake8265::Replay) == 0, "a broadcast's packet number twice got in");
	T(c.in(0x27, false, Fake8265::Plain) == 0, "a frame in the clear got in");
	T(c.in(0x28, true, Fake8265::Plain) == 0, "a broadcast in the clear got in");
	T(c.in(0x29, true, Fake8265::NoKey) == 0, "a frame under a key nobody has got in");
	c.bothWays(0x31);

	/* new group keys, twice: the index goes 1, 2, 1 */
	for (int i = 0; i < 2; i++) {
		T(c.hw.rekeyGroup(), "no group rekey"); c.serve(100);
		T(!c.hw.wpa.groupPending && c.hw.wpa.group2Seen == i + 1, "group key %d not answered: %s", i, c.hw.wpa.why.c_str());
		c.bothWays((uint8_t)(0x41 + i));
	}
	T(c.hw.wpa.deauths == 0 && c.b->linkState == kLinkUp, "the link");

	/* off and on, and the keys are new ones */
	c.b->powerOff();
	T(c.on() && c.join2() == kWiFiOK, "a second time"); c.bothWays(0x51);
	c.b->powerOff();
	c.rules();
}
/* everything through the front door: the requests, the loop that takes them, and what it tells the front end */
static void theLoop()
{
	what = "the control loop";
	Locked c; if (!c.b || c.b->powerOn()) { T(false, "no start"); return; }
	WiFiScanRequest q; memset(&q, 0, sizeof q);
	T(c.b->startScan(q) == kWiFiOK, "scan refused"); c.serve(8000);
	T(c.cl.seen.size() >= 2 && c.cl.scans == 1, "%zu results, %d scans done", c.cl.seen.size(), c.cl.scans);
	WiFiJoinParams p; memset(&p, 0, sizeof p);
	memcpy(p.ssid, "anathema", 8); p.ssidLen = 8; p.security = kWiFiSecWPA2PSK; strcpy(p.passphrase, "correct horse battery");
	T(c.b->join(p) == kWiFiOK, "join refused"); c.serve(3000);
	T(c.cl.state == kLinkUp && c.b->linkState == kLinkUp, "link %u", c.cl.state);
	T(c.hw.rekeyGroup(), "no rekey"); c.serve(200);
	T(c.hw.wpa.group2Seen == 1 && !c.hw.wpa.groupPending, "the new group key isn't answered");
	c.bothWays(0x15);
	T(c.b->disconnect(8) == kWiFiOK, "disconnect refused"); c.serve(200);
	T(c.cl.state == kLinkDown && c.hw.apDeauthsHeard == 1, "link %u, %d deauthentications heard", c.cl.state, c.hw.apDeauthsHeard);
	T(c.b->join(p) == kWiFiOK, "join refused"); c.serve(3000);
	T(c.cl.state == kLinkUp, "link %u the second time", c.cl.state); if (c.cl.state == kLinkUp) c.bothWays(0x16);
	c.hw.wpa.deauth(7); c.serve(100);
	T(c.cl.state == kLinkDown, "sent away, link %u", c.cl.state);
	c.b->powerOff(); c.rules();
}

/* ccmp_soft.h against fake_wpa2.h's CCMP, which knows nothing of it: with and without QoS, every length up to six blocks */
static void softCcmp()
{
	what = "CCMP in software";
	const uint8_t key[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	AES_CTX ctx; AES_Setkey(&ctx, key, 16);
	int wrong = 0, believed = 0;
	for (int qos = 0; qos < 2; qos++) for (uint32_t n = 0; n < 97; n++) {
		uint32_t hl = qos ? 26 : 24;
		std::vector<uint8_t> f(hl + 8 + n), o(hl + 8 + n + 8);
		for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)(i * 31 + n);
		f[0] = qos ? 0x88 : 0x08; f[1] = 0x42 | (n & 1 ? 0x08 : 0) | (n & 2 ? 0x20 : 0);        /* sent again, more to come: not authenticated */
		if (qos) { f[24] = n & 7; f[25] = 0; }
		fw2::ccmpHeader(&f[hl], 0x010203040506ull + n, 2);
		auto e = fw2::ccmpSeal(key, f.data(), f.size());
		wrong += anx_ccmp_soft_open(&ctx, e.data(), (uint32_t)e.size(), hl, o.data()) != f.size() || memcmp(o.data(), f.data(), f.size());
		if (n % 16 == 5) for (size_t i = 0; i < e.size(); i++) {
			if (i == 1 || i == 2 || i == 3 || i == 22 || i == 23 || i == hl + 2 || i == hl + 3 || (qos && (i == 24 || i == 25))) continue;   /* masked, or not covered */
			auto x = e; x[i] ^= i ? 1 : 0x04;
			believed += anx_ccmp_soft_open(&ctx, x.data(), (uint32_t)x.size(), hl, o.data()) != 0;
		}
		for (uint32_t cut = 0; cut < hl + 16; cut += 5) believed += anx_ccmp_soft_open(&ctx, e.data(), cut, hl, o.data()) != 0;
	}
	T(!wrong, "%d frames read wrong", wrong); T(!believed, "%d changed frames believed", believed);
}

/* who reads the broadcasts: the card, nobody, or the driver. The log has to say it in one start, whichever way it goes */
static void broadcasts(const char *name, bool card, bool soft, const char *line, const char *sum)
{
	what = name;
	const char *args = kitBootArgs;
	if (soft) kitBootArgs = "anxwifi_8000=1 anxwifi_swgroup=1";
	{
		Locked c; c.hw.groupInCard = card;
		const bool in = card || soft;
		if (!c.on() || c.join2()) { T(false, "no link"); kitBootArgs = args; return; }
		T(c.hw.keyInstalls == (soft ? 1 : 2), "%d keys in the card", c.hw.keyInstalls);
		{       /* our own broadcast comes back from the access point: not for the front end, but it says who decrypts */
			auto e = c.hw.mgmt(*c.hw.wpaAp, 0x08, (const uint8_t *)"\377\377\377\377\377\377"); e[1] = 0x42;
			memcpy(&e[16], c.b->mac, 6); size_t h = e.size(); e.resize(h + 8 + 40, 0x55); fw2::ccmpHeader(&e[h], ++c.hw.wpa.gtkTxPn, c.hw.wpa.gtkId);
			memcpy(&e[h + 8], "\xaa\xaa\3\0\0\0\x08\6", 8); e = fw2::ccmpSeal(c.hw.wpa.gtk, e.data(), e.size());
			c.hw.deliver(e.data(), (uint32_t)e.size(), -45, c.b->cur.r.channel); size_t was = c.cl.rx.size(); c.serve(10);
			T(c.cl.rx.size() == was && strstr(c.log.c_str(), line), "our own broadcast");
		}
		T(c.in(0x31, true) == in, "broadcast");
		T((strstr(c.log.c_str(), "left one encrypted") != nullptr) == !in, "says who it wasn't");
		T(strstr(c.log.c_str(), line), "doesn't say \"%s\"", line);
		T(c.in(0x32, true, Fake8265::BadMic) == 0, "a wrong MIC got in");
		T(c.in(0x33, true) == in, "the one after it");
		T(c.in(0x34, true, Fake8265::Replay) == 0, "a packet number twice got in");
		T(c.in(0x35, true, Fake8265::Plain) == 0, "one in the clear got in");
		T(c.in(0x36, true, Fake8265::NoKey) == 0, "one under a key nobody has got in");
		T(c.in(0x37) == 1 && c.out(0x38), "to this computer and from it");
		for (int i = 0; i < 2; i++) { T(c.hw.rekeyGroup(), "no rekey"); c.serve(100); T(c.in((uint8_t)(0x41 + i), true) == in, "after new key %d", i); }
		c.serve(31000);
		const char *said = strstr(c.log.c_str(), "in the first 30 s: ");
		T(said && strstr(said, sum), "the sum is \"%.120s\"", said ? said : "missing");
		if (soft) {                             /* gone with the link: nothing of the old network is read in the next */
			c.b->doDisconnect(3, true);
			T(c.join2() == kWiFiOK && c.in(0x51, true) == 1, "the next link");
			T(!c.b->softGtk[2].valid, "a key of the last link is still there");
		}
		c.b->powerOff(); c.rules();
	}
	kitBootArgs = args;
}
static void groupCard() { broadcasts("broadcasts, read by the card", true, false, "broadcasts under WPA2: decrypted by the card", " 2 left encrypted, 0 decrypted by the driver, 0 unreadable"); }
static void groupLeft() { broadcasts("broadcasts, left encrypted", false, false, "broadcasts under WPA2: the card left one encrypted", " 0 decrypted by the card, "); }
static void groupSoft() { broadcasts("broadcasts, read by the driver", true, true, "broadcasts under WPA2: decrypted by the driver", " 0 decrypted by the card, 0 left encrypted, "); }

static void wpa2() { locked("WPA2", true); }
static void wpa2Stripped() { locked("WPA2, firmware that takes the MIC off", false); }

static void wrongPassword()
{
	what = "a wrong password";
	Locked c; if (!c.on()) { T(false, "no start"); return; }
	int r = c.join2("not the password");
	T(r != kWiFiOK && c.b->linkState == kLinkDown, "join %d, link %u", r, c.b->linkState);
	T(c.hw.wpa.micFailures > 0 && c.hw.wpa.msg3Sent == 0 && c.hw.keyInstalls == 0, "%d wrong MICs, %d keys", c.hw.wpa.micFailures, c.hw.keyInstalls);
	c.serve(20); c.scan();
	T(c.join2() == kWiFiOK, "the right one afterwards"); if (c.b->linkState == kLinkUp) c.bothWays(0x61);
	c.b->powerOff(); c.rules();
}

/* an access point that says things twice: the link comes up, and no packet number is used again (the model looks) */
static void twice(const char *name, void (*set)(fw2::Authenticator &))
{
	what = name;
	Locked c; if (!c.on()) { T(false, "no start"); return; }
	set(c.hw.wpa);
	int r = c.join2();
	T(r == kWiFiOK, "join %d: %s", r, c.hw.wpa.why.c_str()); if (r) { c.rules(); return; }
	for (int i = 0; i < 5; i++) T(c.out((uint8_t)(0x70 + i)) || c.hw.wpa.state != fw2::Authenticator::Done, "frame %d", i);
	c.serve(3000);
	T(c.hw.wpa.state == fw2::Authenticator::Done && c.hw.wpa.deauths == 0 && c.b->linkState == kLinkUp, "state %d, %d deauthentications: %s", c.hw.wpa.state, c.hw.wpa.deauths, c.hw.wpa.why.c_str());
	c.bothWays(0x7a);
	T(c.hw.keyInstalls == 2, "%d keys put in", c.hw.keyInstalls);
	T(c.hw.wpa.msg4Seen == c.hw.wpa.msg3Sent, "message 3 sent %d times, answered %d times", c.hw.wpa.msg3Sent, c.hw.wpa.msg4Seen);
	c.rules();
}
static void msg1Twice() { twice("message 1 twice", [](fw2::Authenticator &w) { w.doubleMsg1 = true; }); }
static void msg4Lost() { twice("message 4 lost", [](fw2::Authenticator &w) { w.dropFirstMsg4 = true; }); }
static void msg3Again() { twice("message 3 again", [](fw2::Authenticator &w) { w.resendMsg3 = true; }); }
static void msg3Clear() { twice("message 3 again, in the clear", [](fw2::Authenticator &w) { w.resendMsg3 = w.resendMsg3Plain = true; }); }

/* a name: that test only, with the driver's log; "list": the names */
int main(int argc, char **argv)
{
	static const struct { const char *name; void (*fn)(); } all[] = {
		{ "wholeWay", wholeWay }, { "chunk", chunk }, { "silent", silent }, { "nvm", nvm }, { "gone", gone },
		{ "fwError", fwError }, { "radioSwitch", radioSwitch }, { "longFrame", longFrame }, { "noMemory", noMemory },
		{ "softCcmp", softCcmp }, { "theLoop", theLoop }, { "groupCard", groupCard }, { "groupLeft", groupLeft }, { "groupSoft", groupSoft },
		{ "wpa2", wpa2 }, { "wpa2Stripped", wpa2Stripped }, { "wrongPassword", wrongPassword }, { "msg1Twice", msg1Twice },
		{ "msg4Lost", msg4Lost }, { "msg3Again", msg3Again }, { "msg3Clear", msg3Clear },
	};
	int ran = 0;
	kitQuiet = argc < 2;
	makeFile();
	for (auto &t : all) {
		if (argc > 1 && !strcmp(argv[1], "list")) { puts(t.name); ran++; }
		else if (argc < 2 || !strcmp(argv[1], t.name)) { t.fn(); ran++; }
	}
	if (argc < 2) printf("test_8265: %s\n", bad ? "FAILED" : "ok");
	return bad || !ran;
}
