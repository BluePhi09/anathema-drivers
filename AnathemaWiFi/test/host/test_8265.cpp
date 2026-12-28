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
	Fake8265 hw; Client cl; IOPCIDevice *pci; bool deaf = false; IwlBackend *b = nullptr;
	Card()
	{
		it() = this;
		hw.init = initList; hw.rt = rtList; hw.nScanChannels = 52;
		static uint8_t none[0x2000];
		kitRegs = none; kitRegsLen = sizeof none;       /* the card's BAR is 8 KiB; nothing reads this memory */
		pci = new IOPCIDevice;
		pci->configWrite16(kIOPCIConfigVendorID, 0x8086); pci->configWrite16(kIOPCIConfigDeviceID, 0x24fd);
		hw.bus = pci; hw.onIrq = [] { it()->irq(); };
		b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		if (b) b->ctlThread = current_thread();         /* the test asks as the driver's own thread does */
	}
	~Card() { if (b) b->ctlThread = nullptr; delete b; it() = nullptr; }
	void irq()
	{
		if (!b || !b->irq || !b->irq->on || b->wl->gate) return;
		if (deaf) {                                     /* the message is lost: the timer has to find the cause */
			if (!b->poller->due || kitNs < b->poller->due) return;
			b->wl->closeGate(); b->pollTick(b->poller); b->wl->openGate();
			return;
		}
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

#define CARD
#include "iwl_card_tests.h"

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

/* a name: that test only, with the driver's log; "list": the names */
int main(int argc, char **argv)
{
	static const struct { const char *name; void (*fn)(); } all[] = {
		{ "wholeWay", wholeWay }, { "noMessages", noMessages }, { "goneAtStart", goneAtStart }, { "pairRefused", pairRefused }, { "chunk", chunk }, { "silent", silent }, { "nvm", nvm }, { "gone", gone },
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
