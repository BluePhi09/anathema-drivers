/*
 * The 7260, 3160 and 7265 on a fake card (host test, the driver's own source on kit.h): what differs from the 8265 of
 * test_8265.cpp. The rules of the card are fake_8265.h's with fam7000 set, written from OpenBSD's iwm(4) and from what a
 * simulated 7260 was seen to want. No real card has run any of this.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define ANX_KIT_REGS
#include "fake_8265.h"          /* first: the driver's register names are macros */
#include <algorithm>
#include "../../src/iwl/IwlBackend.cpp"

static int bad;
static std::string what;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", what.c_str()); printf(__VA_ARGS__); printf(" (last line: %s)\n", kitLastLog); } } while (0)

/* the three cards: PCI id, CSR_HW_REV, firmware file, and what the TLVs of that file say */
struct Kind { const char *name; uint16_t id; uint32_t hwRev; char file[24]; uint32_t api, capa, phySku; };
static Kind kinds[] = {
	{ "7260", 0x08b1, 0x144, "iwlwifi-7260-17.ucode", 0x0d9afcfb, 0x01051010, 0x00330018 },
	{ "3160", 0x08b3, 0x164, "iwlwifi-3160-17.ucode", 0x0d9afcfb, 0x00009090, 0x00110018 },
	{ "7265", 0x095a, 0x210 - 0x10 /* GUESS: any but the 7265D's */, "iwlwifi-7265-17.ucode", 0x0d9bfcfb, 0x03051018, 0x00330018 },
};
enum { kKinds = 3, kFwLen = 1 << 19 };
static uint8_t fwFile[kKinds][kFwLen];
extern "C" {
const struct anx_iwl_fw_image anx_iwl_fw_images[3] = {
	{ kinds[0].file, fwFile[0], kFwLen }, { kinds[1].file, fwFile[1], kFwLen }, { kinds[2].file, fwFile[2], kFwLen } };
const unsigned int anx_iwl_fw_count = 3;
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; } bool anx_fw_need(const char *const *, unsigned) { return true; }
}
static std::vector<Fake8265::Sect> initList[kKinds], rtList[kKinds];

/* the TLVs of the version 17 files in their order; the sections are short and made up, each image ends in a separator */
static void makeFile(int k)
{
	uint8_t *file = fwFile[k];
	uint32_t o = 88;
	auto w = [&](uint32_t v) { memcpy(file + o, &v, 4); o += 4; };
	auto sec = [&](uint32_t type, uint32_t addr, uint32_t len, std::vector<Fake8265::Sect> &l) {
		w(type); w(len + 4); w(addr);
		l.push_back({ addr, file + o, len });
		for (uint32_t i = 0; i < len; i++) file[o + i] = (uint8_t)(i * 7 + addr + type + k);
		o += (len + 3) & ~3u;
	};
	auto one = [&](uint32_t type, std::initializer_list<uint32_t> v) { w(type); w((uint32_t)v.size() * 4); for (uint32_t x : v) w(x); };
	uint32_t magic = 0x0a4c5749, ver = 17; memcpy(file + 4, &magic, 4); memcpy(file + 72, &ver, 4);
	one(6, { 0x200 }); one(7, {});
	one(29, { 0, kinds[k].api }); one(30, { 0, kinds[k].capa }); one(30, { 2, 0 }); one(27, { 1 });
	for (uint32_t type : { 19, 20 }) {
		auto &l = type == 19 ? rtList[k] : initList[k];
		sec(type, 0x800000, 40000, l); sec(type, 0, 150000, l); sec(type, 0xffffcccc, 32, l);
	}
	one(22, { 0, 0x008c15fb, 0x00001133 }); one(22, { 1, 0x008c15fb, 0 });
	one(23, { kinds[k].phySku }); one(31, { 40 }); one(36, { 17, 0xbfb58538, 0 });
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
	Fake8265 hw; Client cl; IOPCIDevice *pci; bool deaf = false; IwlGen1Backend *b = nullptr; std::string log;
	explicit Card(int k = 0, uint32_t hwRev = 0, uint16_t id = 0)
	{
		it() = this;
		kitOnLog = [](const char *l) { it()->log += l; };
		hw.init = initList[k]; hw.rt = rtList[k]; hw.nScanChannels = 40;
		hw.hwRev = hwRev ? hwRev : kinds[k].hwRev;
		hw.fam7000 = true; hw.osc = k < 2; hw.makeNvm7000();
		static uint8_t none[0x2000];
		kitRegs = none; kitRegsLen = sizeof none;       /* the card's BAR is 8 KiB; nothing reads this memory */
		pci = new IOPCIDevice;
		pci->configWrite16(kIOPCIConfigVendorID, 0x8086); pci->configWrite16(kIOPCIConfigDeviceID, id ? id : kinds[k].id);
		hw.bus = pci; hw.onIrq = [] { it()->irq(); };
		b = (IwlGen1Backend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		if (b) b->ctlThread = current_thread();         /* the test asks as the driver's own thread does */
	}
	~Card() { if (b) b->ctlThread = nullptr; delete b; kitOnLog = nullptr; it() = nullptr; }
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

static int kindNow;                                     /* the joins are done with each of the three */
#define CARD (kindNow)
#include "iwl_card_tests.h"
#include "storm.h"

/* off unless it is asked for, by its own boot argument, and it says so; every id is taken when it is on */
static void optIn()
{
	const char *args = kitBootArgs;
	const struct { uint16_t id; int k; const char *name; } ids[] = {
		{ 0x08b1, 0, "7260" }, { 0x08b2, 0, "7260" }, { 0x08b3, 1, "3160" }, { 0x08b4, 1, "3160" }, { 0x095a, 2, "7265" }, { 0x095b, 2, "7265" } };
	for (auto &i : ids) {
		what = std::string("the switch, ") + i.name;
		for (const char *off : { "", "anxwifi_8000=1", "anxwifi_7000=0" }) {
			kitBootArgs = off;
			Card c(i.k, 0, i.id);
			T(!c.b, "on with \"%s\"", off);
			T(c.log.find(i.name) != std::string::npos && c.log.find("anxwifi_7000=1") != std::string::npos, "doesn't say what was found and how to switch it on: %s", c.log.c_str());
			c.rules();
		}
		kitBootArgs = args;
		Card c(i.k, 0, i.id);
		T(c.b, "not on with \"%s\"", args);
		if (c.b) T(strstr(c.b->chipName, i.name) && !strcmp(c.b->fwName, kinds[i.k].file), "%s with %s", c.b->chipName, c.b->fwName);
		c.rules();
	}
	kitBootArgs = args;
}
/* the 7265's ids, another card: refused in words before anything is done to it */
static void dCard()
{
	what = "a 7265D";
	for (uint32_t rev : { 0x210u, 0x214u }) {
		Card c(2, rev);
		T(!c.b, "taken with revision 0x%x", rev);
		T(c.log.find("7265D") != std::string::npos && c.log.find("not supported") != std::string::npos, "says: %s", c.log.c_str());
		c.rules();
	}
}

/* power, one image, its ALIVE, the scheduler, off again: 0 if all of it went */
static int image(Card &c, bool init)
{
	c.b->bootInit = init;
	if (!c.b->allocRings()) return 1;
	int r = !c.b->transInit() ? 2 : c.b->waitAlive(init ? "INIT" : "runtime") ? 3 : !c.b->postAlive() ? 4 : 0;
	c.b->transStop();
	return r;
}
static void images()
{
	for (int k = 0; k < kKinds; k++) for (int form = 0; form < 3; form++) {
		static const size_t len[] = { 44, 64, 68 };
		what = std::string("both images of the ") + kinds[k].name + ", ALIVE of " + std::to_string(len[form]) + " bytes";
		Card c(k); if (!c.b) { T(false, "no backend"); return; }
		c.hw.aliveLen = len[form]; c.hw.scdRegister = false;
		for (int round = 0; round < 2; round++) for (bool init : { true, false }) {
			int r = image(c, init);
			T(!r, "%s: step %d failed", init ? "INIT" : "runtime", r);
			c.hw.initRan = true;            /* the fake wants the order; nothing was calibrated here */
			T(c.b->lmacErrTable == 0x800100 && c.b->umacErrTable == (form ? 0x800300u : 0u) && c.b->scdBase == 0x800000, "tables 0x%x 0x%x, scheduler 0x%x", c.b->lmacErrTable, c.b->umacErrTable, c.b->scdBase);
		}
		T(c.hw.alives == 4 && c.log.find("ALIVE (17.1") != std::string::npos, "%d images alive", c.hw.alives);
		c.rules();
	}
}
/* one thing goes wrong, the driver says no in good order, and the next start works */
template <class F> static void once(const char *name, F knob, int step)
{
	what = name;
	Card c; if (!c.b) { T(false, "no backend"); return; }
	knob(c.hw);
	int r = image(c, true);
	T(r == step, "failed at step %d, not %d", r, step);
	T(!c.b->alive, "alive");
	c.hw.failChunk = 0; c.hw.noAlive = false; c.hw.cardGone = false; c.hw.aliveLen = 68; c.hw.aliveStatus = f8265reg::ALIVE_OK;
	c.b->events = 0; c.b->fwDead = false;
	r = image(c, true);
	T(r == 0, "afterwards step %d", r);
	c.rules();
}
static void badImages()
{
	once("a chunk that never loads", [](Fake8265 &h) { h.failChunk = 3; }, 2);
	once("no ALIVE", [](Fake8265 &h) { h.noAlive = true; }, 3);
	once("ALIVE that says no", [](Fake8265 &h) { h.aliveStatus = 0xbadd; }, 3);
	once("ALIVE of no known form", [](Fake8265 &h) { h.aliveLen = 60; }, 3);
	once("ALIVE of two bytes", [](Fake8265 &h) { h.aliveLen = 2; }, 3);
	once("ALIVE of no bytes", [](Fake8265 &h) { h.aliveLen = 0; }, 3);
	once("the card is gone", [](Fake8265 &h) { h.cardGone = true; }, 2);
	what = "an image without sections";
	Card c; if (!c.b) { T(false, "no backend"); return; }
	c.b->initSec[0].addr = 0xffffcccc;
	T(image(c, true) == 2, "started");
	c.rules();
}

/* a command holds the MAC awake from its kick to its answer, whoever else reads registers meanwhile, and nobody longer */
static void held()
{
	static void (*was)(); static int reads;
	for (int k = 0; k < kKinds; k++) {
		what = std::string("commands of the ") + kinds[k].name;
		Card c(k); if (!c.b) { T(false, "no backend"); return; }
		IwlGen1Backend *b = c.b;
		b->bootInit = true;
		T(b->allocRings() && b->transInit() && !b->waitAlive("INIT") && b->postAlive(), "no start");
		auto awake = [&] { return !!(c.hw.csr[f8265reg::GP_CNTRL] & f8265reg::MAC_ACCESS); };
		T(!awake() && !b->nicHold, "held without a reason, %u", b->nicHold);
		uint8_t sw[64]; int before = c.hw.cmdsHeld;
		T(b->nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw) == 64 && c.hw.cmdsHeld > before, "the command alone");
		T(!awake() && !b->nicHold, "held after the answer, %u", b->nicHold);
		/* somebody else's register accesses while the command waits */
		was = kitOnSleep; reads = 0; before = c.hw.cmdsHeld;
		kitOnSleep = [] { if (Card::it()->b->cmdWaiting) { uint32_t v; reads++; Card::it()->b->rdPrph(SCD_SRAM_BASE_ADDR); Card::it()->b->readMem(0x800100, &v, 1); } was(); };
		T(b->nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw) == 64 && c.hw.cmdsHeld > before && reads, "with %d accesses inside", reads);
		kitOnSleep = was;
		T(!awake() && !b->nicHold, "held after the answer, %u", b->nicHold);
		/* the other way round: the command ends inside somebody's access */
		T(b->grabNic(), "no access");
		T(b->nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw) == 64, "the command inside an access");
		T(awake(), "the command's end took the access away");
		b->releaseNic();
		T(!awake() && !b->nicHold, "held at the end, %u", b->nicHold);
		b->releaseNic();                /* one too many does no harm */
		T(!b->nicHold, "%u", b->nicHold);
		/* no answer */
		c.hw.muteCmd = f8265reg::NVM_ACCESS;
		T(b->nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw) < 0 || b->fwDead, "an answer from nowhere");
		T(!awake() && !b->nicHold, "held after the time-out, %u", b->nicHold);
		b->transStop();
		c.hw.muteCmd = -1; b->events = 0; b->fwDead = false; c.hw.initRan = false;
		/* a card that doesn't wake up: nothing is sent, and it is told as a fault */
		T(b->transInit() && !b->waitAlive("INIT") && b->postAlive(), "no second start");
		c.hw.asleep = true; before = c.hw.nCmds;
		T(b->nvmSection(NVM_SECTION_TYPE_SW, sw, sizeof sw) < 0, "an answer from a card asleep");
		T(c.hw.nCmds == before && b->fwDead && !b->nicHold && c.log.find("doesn't wake up") != std::string::npos, "%d commands, dead %d", c.hw.nCmds - before, b->fwDead);
		c.hw.asleep = false;
		b->transStop();
		c.rules();
	}
}

/* the whole power-on, then scans: all channels, a name, one band, none allowed */
static int scanFor(Card &c, const char *name, std::initializer_list<int> chans, bool passive = false)
{
	WiFiScanRequest q; memset(&q, 0, sizeof q);
	q.ssidLen = (uint8_t)strlen(name); memcpy(q.ssid, name, q.ssidLen); q.passive = passive;
	for (int ch : chans) q.channels[q.nChannels++] = (uint8_t)ch;
	c.cl.seen.clear();
	return c.b->doScan(q);
}
static void scans()
{
	for (int k = 0; k < kKinds; k++) {
		what = std::string("start and scan with the ") + kinds[k].name;
		Card c(k); if (!c.b) { T(false, "no backend"); return; }
		c.hw.aps.clear();
		c.hw.aps.push_back({ "anathema", { 2, 0, 0, 0, 0, 1 }, 6, -50 });
		c.hw.aps.push_back({ "anathema5", { 2, 0, 0, 0, 0, 2 }, 149, -60 });
		const unsigned ant = k == 1 ? 1 : 3;    /* the 3160 has one antenna, says its firmware file */
		int r = c.b->powerOn();
		T(!r, "powerOn: %d", r); if (r) { fprintf(stderr, "%s\n", c.log.c_str()); return; }
		T(!memcmp(c.b->mac, c.hw.mac, 6), "address %02x:..:%02x", c.b->mac[0], c.b->mac[5]);
		T(c.b->nChan == 38 && c.b->validTx == ant && c.b->validRx == ant && c.b->skuFlags == 0xf, "%u channels, antennas %x %x, SKU %x", c.b->nChan, c.b->validTx, c.b->validRx, c.b->skuFlags);
		T(c.hw.unknown.empty(), "%zu commands the firmware doesn't know, first 0x%x", c.hw.unknown.size(), c.hw.unknown.empty() ? 0 : c.hw.unknown[0]);
		T(!scanFor(c, "", {}) && c.hw.scanPassive && c.hw.scanned.size() == 38 && c.cl.seen.size() == 2, "all channels: %zu asked, %zu found", c.hw.scanned.size(), c.cl.seen.size());
		static const uint8_t all[] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165 };
		T(c.hw.scanned == std::vector<uint8_t>(all, all + sizeof all), "other channels than the NVM's");
		T(!scanFor(c, "anathema", { 6 }) && !c.hw.scanPassive && c.hw.scanSsid == "anathema" && c.cl.seen.size() == 1, "by name: \"%s\", %zu found", c.hw.scanSsid.c_str(), c.cl.seen.size());
		T(!scanFor(c, "", { 149, 153 }) && c.cl.seen.size() == 1, "5 GHz only: %zu found", c.cl.seen.size());
		T(!scanFor(c, "anathema", { 6 }, true) && c.hw.scanPassive, "listen only");
		T(scanFor(c, "", { 14 }) == kWiFiErrInval, "a channel the NVM forbids");
		/* with a link the card goes back to its access point in between */
		auto was = c.b->linkState; c.b->linkState = kLinkKeying; c.hw.associated = true;
		T(!scanFor(c, "", {}) && c.hw.scanOut == 120, "with a link: %u", c.hw.scanOut);
		c.b->linkState = was; c.hw.associated = false;
		/* stopped from outside; stopping what isn't there */
		T(c.b->sendScanAbort(false) == kWiFiErrBusy, "stopped a scan that isn't there");
		c.rules();
	}
}
/* a scan that never ends is stopped, and its late notice doesn't end the next one */
static void stuckScan()
{
	what = "a scan that never ends";
	Card c(2); if (!c.b || c.b->powerOn()) { T(false, "no start"); return; }
	c.hw.aps.clear();
	c.hw.aps.push_back({ "anathema", { 2, 0, 0, 0, 0, 1 }, 6, -50 });
	c.hw.deafScan = c.hw.lateScanEnd = true;
	T(scanFor(c, "", {}) == kWiFiErrTimeout && !c.hw.scanning, "not stopped");
	c.hw.deafScan = c.hw.lateScanEnd = false;
	T(!scanFor(c, "", {}) && c.cl.seen.size() == 1, "the next scan found %zu", c.cl.seen.size());
	c.hw.deafScan = c.hw.noScanEnd = true;
	T(scanFor(c, "", {}) == kWiFiErrTimeout, "no notice at all");
	c.hw.deafScan = c.hw.noScanEnd = false;
	T(!scanFor(c, "", {}) && c.cl.seen.size() == 1 && !c.b->fwDead, "the scan after that found %zu", c.cl.seen.size());
	c.rules();
}
/* an NVM that lacks something: no start, and it says why */
template <class F> static void nvmLacks(const char *name, F knob, const char *says)
{
	what = name;
	Card c(0); if (!c.b) { T(false, "no backend"); return; }
	knob(c.hw);
	T(c.b->powerOn() != kWiFiOK, "started");
	T(c.log.find(says) != std::string::npos, "doesn't say \"%s\"", says);
	c.hw.makeNvm7000();
	T(!c.b->powerOn(), "not even with a good one");
	c.rules();
}
static void badNvm()
{
	nvmLacks("no hardware section", [](Fake8265 &h) { h.nvm.erase(0); }, "too short");
	nvmLacks("no software section", [](Fake8265 &h) { h.nvm.erase(1); }, "too short");
	nvmLacks("a short hardware section", [](Fake8265 &h) { h.nvm[0].resize(46); }, "too short");
	nvmLacks("a short software section", [](Fake8265 &h) { h.nvm[1].resize(140); }, "too short");
	nvmLacks("no channels", [](Fake8265 &h) { memset(&h.nvm[1][0x40], 0, 78); }, "no channels");
	nvmLacks("no address", [](Fake8265 &h) { memset(&h.nvm[0][0x2a], 0, 6); }, "no MAC address");
	nvmLacks("an address of ones", [](Fake8265 &h) { memset(&h.nvm[0][0x2a], 0xff, 6); }, "no MAC address");
	/* every other channel allowed: a table that is off by one gives all the wrong ones */
	what = "each channel by its own flag";
	for (int odd = 0; odd < 2; odd++) {
		static const uint8_t order[39] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165 };
		std::vector<uint8_t> may;
		Card c(0); if (!c.b) { T(false, "no backend"); return; }
		for (int i = 0; i < 39; i++) { c.hw.nvm[1][0x40 + 2 * i] = (i & 1) == odd ? 0x0b : 0; if ((i & 1) == odd) may.push_back(order[i]); }
		T(!c.b->powerOn() && std::vector<uint8_t>(c.b->chan, c.b->chan + c.b->nChan) == may, "%u channels, not the %zu", c.b->nChan, may.size());
		c.rules();
	}
	what = "a SKU without 5 GHz";
	Card c(1); if (!c.b) { T(false, "no backend"); return; }
	c.hw.nvm[1][4] = 1; c.hw.nvm[1][3] = 0x11;      /* and one antenna: the 3160 */
	T(!c.b->powerOn() && c.b->nChan == 13 && c.b->validTx == 1 && c.b->validRx == 1, "%u channels, antennas %x %x", c.b->nChan, c.b->validTx, c.b->validRx);
	T(!scanFor(c, "", {}) && c.hw.scanned.size() == 13, "%zu channels", c.hw.scanned.size());
	c.rules();
}

/* a card that interrupts without end */
static void storm()
{
	what = "a storm of interrupts";
	Locked c CARD; if (!c.on() || c.join2()) { T(false, "no link"); return; }
	c.hw.onIrq = nullptr;                           /* storm.h sends the messages */
	auto feed = [](int n) { auto &h = Card::it()->hw; while (n--) { h.notify(0xfe, std::vector<uint8_t>(16)); h.step(); } };   /* a buffer each */
	auto left = [] { auto &h = Card::it()->hw; return (int)h.rxq.size() + !!(h.intStatus & h.intMask); };
	static decltype(c.b->irq->act) irqAct; static decltype(c.b->poller->act) tickAct;      /* in the work loop, as macOS does it */
	irqAct = c.b->irq->act; tickAct = c.b->poller->act;
	c.b->irq->act = [](OSObject *o, IOInterruptEventSource *s, int n) { auto *w = Card::it()->b->wl; w->closeGate(); irqAct(o, s, n); w->openGate(); };
	c.b->poller->act = [](OSObject *o, IOTimerEventSource *s) { auto *w = Card::it()->b->wl; w->closeGate(); tickAct(o, s); w->openGate(); };
	int f = stormTest("7000", feed, left, c.pci, c.b->irq, c.b->poller, &c.b->storm); T(!f, "%d rules broken", f);
	T(c.log.find("interrupts without end") != std::string::npos, "nothing said");
	/* switched off in the middle of one: the card may send messages again, for whoever comes next */
	c.pci->configWrite16(0x52, 0x81);
	auto quiet = [&] { return !(c.pci->cfg[0x52] & 1); };
	for (int i = 0; i < 1000 && !quiet(); i++) { kitNs += 1000000; c.b->irq->act(c.b->irq->owner, c.b->irq, 20); }
	T(quiet(), "not quiet in a storm");
	c.b->powerOff(); T(!quiet() && !c.b->storm.end, "off, and the card still kept quiet");
	c.rules();
}
template <void (*F)()> static void each()
{
	for (kindNow = 0; kindNow < kKinds; kindNow++) { const int was = bad; F(); if (bad != was) printf("  (with the %s)\n", kinds[kindNow].name); }
	kindNow = 0;
}

/* names: those tests only, with the driver's log unless there are several; "list": the names */
int main(int argc, char **argv)
{
	static const struct { const char *name; void (*fn)(); } all[] = {
		{ "optIn", optIn }, { "dCard", dCard }, { "images", images }, { "badImages", badImages }, { "held", held }, { "scans", scans }, { "stuckScan", stuckScan }, { "badNvm", badNvm },
		{ "join", each<wholeWay> }, { "noMessages", each<noMessages> }, { "beaconFirst", each<beaconFirst> }, { "goneAtStart", each<goneAtStart> }, { "noMemory", each<noMemory> }, { "groupRefused", each<groupRefused> }, { "pairRefused", each<pairRefused> }, { "storm", each<storm> }, { "wpa2", each<wpa2> }, { "wpa2Stripped", each<wpa2Stripped> }, { "loop", each<theLoop> }, { "wrongPassword", each<wrongPassword> },
		{ "groupCard", each<groupCard> }, { "groupLeft", each<groupLeft> }, { "groupSoft", each<groupSoft> },
		{ "msg1Twice", each<msg1Twice> }, { "msg4Lost", each<msg4Lost> }, { "msg3Again", each<msg3Again> }, { "msg3Clear", each<msg3Clear> },
	};
	int ran = 0;
	kitQuiet = argc != 2;
	kitBootArgs = "anxwifi_7000=1";
	for (int k = 0; k < kKinds; k++) makeFile(k);
	for (auto &t : all) {
		if (argc > 1 && !strcmp(argv[1], "list")) { puts(t.name); ran++; }
		else if (argc < 2 || std::find_if(argv + 1, argv + argc, [&](char *a) { return !strcmp(a, t.name); }) != argv + argc) { t.fn(); ran++; }
	}
	if (argc < 2) printf("test_7260: %s\n", bad ? "FAILED" : "ok");
	return bad || !ran;
}
