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
/* the second and third are Intel's own files, nameless until realFiles() has read them */
enum { kLen60 = 2425084, kLen65 = 2432528 };
static uint8_t real60[kLen60], real65[kLen65]; static char name60[32], name65[32];
extern const struct anx_iwl_fw_image anx_iwl_fw_images[3] = { { fwFileName, fwFile, kFwLen }, { name60, real60, kLen60 }, { name65, real65, kLen65 } };
extern const unsigned int anx_iwl_fw_count = 3;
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
	Fake8265 hw; Client cl; IOPCIDevice *pci; bool deaf = false, noTimer = false; IwlGen1Backend *b = nullptr;
	explicit Card(uint16_t id = 0x24fd, uint32_t hwRev = 0, uint32_t aux = 0)
	{
		it() = this;
		if (hwRev) hw.hwRev = hwRev;
		hw.auxMisc = aux;
		hw.init = initList; hw.rt = rtList; hw.nScanChannels = 52;
		static uint8_t none[0x2000];
		kitRegs = none; kitRegsLen = sizeof none;       /* the card's BAR is 8 KiB; nothing reads this memory */
		pci = new IOPCIDevice;
		pci->configWrite16(kIOPCIConfigVendorID, 0x8086); pci->configWrite16(kIOPCIConfigDeviceID, id);
		hw.bus = pci; hw.onIrq = [] { it()->irq(); };
		b = (IwlGen1Backend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		if (b) b->ctlThread = current_thread();         /* the test asks as the driver's own thread does */
	}
	~Card() { if (b) b->ctlThread = nullptr; delete b; it() = nullptr; }
	void irq()
	{
		if (!b || !b->irq || !b->irq->on || b->wl->gate) return;
		if (deaf) {                                     /* the message is lost: the timer has to find the cause */
			if (noTimer || !b->poller->due || kitNs < b->poller->due) return;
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

/*
 * Every message lost while the receive ring fills to the last place: the card has nowhere to put anything and no news to
 * send, so only a timer that looks at the ring gets it going again. First without the timer (nothing may arrive, else
 * this shows nothing), then with it and the messages still lost, then with the messages back.
 */
static void ringFull()
{
	what = "every interrupt lost while the ring fills";
	Card c; if (!c.b || c.b->powerOn() || c.scan() || c.join()) { T(false, "no link"); return; }
	uint8_t d[24 + 8 + 60] = { 0x08, 0x02 };
	memcpy(d + 4, c.b->mac, 6); memcpy(d + 10, c.b->cur.r.bssid, 6); memcpy(d + 16, "\x02\0\0\0\0\7", 6);
	memcpy(d + 24, "\xaa\xaa\3\0\0\0\x08\0", 8); memset(d + 32, 0x37, 60);
	int n = 0;
	auto some = [&](int k) { while (k--) { n++; d[22] = (uint8_t)(n << 4); d[23] = (uint8_t)(n >> 4); c.hw.deliver(d, sizeof d, -50, c.b->cur.r.channel); } };
	c.hw.packPackets = false; c.cl.rx.clear();
	c.deaf = c.noTimer = true;
	some(700); c.idle(500);
	T(c.hw.rbHead == c.hw.rbWptr && c.hw.rxq.size() > 300, "the ring is not full (%u of %u, %zu wait)", c.hw.rbHead, c.hw.rbWptr, c.hw.rxq.size());
	T(c.cl.rx.empty(), "%zu frames without message or timer", c.cl.rx.size());
	c.noTimer = false; c.idle(2000);
	T(c.cl.rx.size() == 700, "%zu of 700 frames with the timer alone", c.cl.rx.size());
	some(700); c.idle(2000);
	T(c.cl.rx.size() == 1400, "%zu of 1400 frames, messages still lost", c.cl.rx.size());
	c.deaf = false; some(700); c.idle(300);
	T(c.cl.rx.size() == 2100, "%zu of 2100 frames, messages back", c.cl.rx.size());
	T(c.scan() == kWiFiOK, "no scan afterwards");
	c.rules();
}

/* Intel's own files (FW8000=folder; never in git): each card takes its own one of the two, whole, and both images start */
static bool slurp(const char *dir, const char *name, uint8_t *to, size_t len)
{
	FILE *f = fopen((std::string(dir) + "/" + name).c_str(), "rb"); if (!f) return false;
	size_t n = fread(to, 1, len, f); bool end = fgetc(f) == EOF; fclose(f); return n == len && end;
}
static void sections(const uint8_t *v, size_t len, std::vector<Fake8265::Sect> &ini, std::vector<Fake8265::Sect> &rt)
{
	ini.clear(); rt.clear();
	for (size_t o = 88; o + 8 <= len;) {
		uint32_t t, l, a; memcpy(&t, &v[o], 4); memcpy(&l, &v[o + 4], 4); o += 8;
		if (l > len - o) break;
		if ((t == 19 || t == 20) && l >= 4) { memcpy(&a, &v[o], 4); (t == 20 ? ini : rt).push_back({ a, &v[o + 4], l - 4 }); }
		o += (l + 3) & ~3u;
	}
}
static void realFiles()
{
	const char *dir = getenv("FW8000");
	if (!dir) { printf("test_8265: Intel's own files not tried (FW8000=folder)\n"); return; }
	what = "Intel's own files";
	if (!slurp(dir, "iwlwifi-8265-36.ucode", real65, kLen65) || !slurp(dir, "iwlwifi-8000C-36.ucode", real60, kLen60)) { T(false, "not in %s, or of another length", dir); return; }
	auto wasI = initList, wasR = rtList;
	fwFileName[0] = 'x'; strcpy(name65, "iwlwifi-8265-36.ucode"); strcpy(name60, "iwlwifi-8000C-36.ucode");
	static const struct { const char *name; uint16_t id; uint32_t rev, aux; bool is65, starts; } k[] = {
		{ "8265, its own file", 0x24fd, 0x230, 0, true, true }, { "8260 24f3 step C, its own file", 0x24f3, 0x202, 0, false, true },
		{ "8260 24f4 step C by the AUX bus", 0x24f4, 0x200, 3u << 24, false, true }, { "8260 of step A", 0x24f3, 0x200, 0, false, false } };
	for (auto &x : k) {
		what = x.name;
		sections(x.is65 ? real65 : real60, x.is65 ? kLen65 : kLen60, initList, rtList);
		Card c(x.id, x.rev, x.aux);
		if (!c.b) { T(!x.starts, "no backend"); continue; }
		int r = c.b->powerOn();
		if (!x.starts) { T(r != kWiFiOK && !c.hw.chunks, "started (%d, %d pieces)", r, c.hw.chunks); continue; }
		T(r == kWiFiOK && c.hw.alives == 2, "powerOn %d, %d images alive", r, c.hw.alives);
		size_t all = 0; for (auto *l : { &initList, &rtList }) for (auto &s : *l) if (s.addr != 0xffffcccc && s.addr != 0xaaaabbbb) all++;
		T(c.hw.chunks >= (int)all, "%d pieces for %zu sections", c.hw.chunks, all);
		if (r == kWiFiOK) T(c.scan() == kWiFiOK && c.join() == kWiFiOK, "scan and join");
		c.b->powerOff(); c.rules();
	}
	fwFileName[0] = 'i'; name65[0] = name60[0] = 0; initList = wasI; rtList = wasR;
}

/* a name: that test only, with the driver's log; "list": the names */
int main(int argc, char **argv)
{
	static const struct { const char *name; void (*fn)(); } all[] = {
		{ "wholeWay", wholeWay }, { "noMessages", noMessages }, { "goneAtStart", goneAtStart }, { "beaconFirst", beaconFirst }, { "groupRefused", groupRefused }, { "storm", storm }, { "pairRefused", pairRefused }, { "chunk", chunk }, { "silent", silent }, { "nvm", nvm }, { "gone", gone },
		{ "fwError", fwError }, { "radioSwitch", radioSwitch }, { "longFrame", longFrame }, { "noMemory", noMemory },
		{ "softCcmp", softCcmp }, { "theLoop", theLoop }, { "groupCard", groupCard }, { "groupLeft", groupLeft }, { "groupSoft", groupSoft },
		{ "wpa2", wpa2 }, { "wpa2Stripped", wpa2Stripped }, { "wrongPassword", wrongPassword }, { "msg1Twice", msg1Twice },
		{ "msg4Lost", msg4Lost }, { "msg3Again", msg3Again }, { "msg3Clear", msg3Clear }, { "ringFull", ringFull }, { "realFiles", realFiles },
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
