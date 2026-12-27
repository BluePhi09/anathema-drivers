/*
 * A start during which something goes wrong late (the driver's own source on kit.h):
 *  - the firmware dies while the last commands of its set-up go out, whose refusal is no reason to give up: the start must
 *    fail, or the front end be told, and never end "up" with a dead card, which no command and no scan reaches any more;
 *  - one register read of the card's address gives nonsense: the address stays the one the interface was made with;
 *  - an interrupt message gets lost: the card masks its vector with each message and sends no other one until it is opened;
 *  - the card reads as zeros or as some old value, its causes too, so that they cannot be taken back: no endless interrupt;
 *  - the card sends messages without end, its vector closed or not: they are not listened to until the next look;
 *  - one frame's packet number is damaged, far too high: all after it are refused, and the link has to be made anew;
 *  - the card says that it filled another receive buffer than it did: no buffer may be lost or handed over twice by that;
 *  - the driver goes (unload, card pulled) while its thread waits for a silent card: nothing is freed before the thread has ended,
 *    and that does not take long.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <stdint.h>
static uint32_t fakeRd(uint32_t r);
static void fakeWr(uint32_t r, uint32_t v);
static void fakeWr8(uint32_t r, uint8_t v);
#define ANX_IWL_FAKE_REGS
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#include "two.h"
#include <map>
#include <sys/wait.h>
#include <unistd.h>

static int oddAt = -1, macReads;        /* this read of the address gives something else */
static uint32_t oddly;
static uint32_t fakeRd(uint32_t r)
{
	uint32_t v; memcpy(&v, kitRegs + r, 4);
	if (r == CSR_MAC_ADDR0_STRAP || r == CSR_MAC_ADDR1_STRAP || r == CSR_MAC_ADDR0_OTP || r == CSR_MAC_ADDR1_OTP)
		if (macReads++ == oddAt) return oddly;
	return v;
}

static bool masked; static int opened;  /* the card's one vector */
static void fakeWr(uint32_t r, uint32_t v)
{
	if (r == CSR_MSIX_FH_INT_CAUSES_AD || r == CSR_MSIX_HW_INT_CAUSES_AD) { uint32_t was; memcpy(&was, kitRegs + r, 4); v = was & ~v; }     /* written ones clear */
	if (r == CSR_MSIX_AUTOMASK_ST_AD && v == 1) { masked = false; opened++; }
	memcpy(kitRegs + r, &v, 4);
}
static void fakeWr8(uint32_t r, uint8_t v) { kitRegs[r] = v; }

static int bad;
static const char *card;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", card); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct Told : FakeClient {
	int fatal = 0, downs = 0; IwlBackend *leave = nullptr;
	void wifiFatalError(int) override { fatal++; }
	void wifiLinkChanged(uint32_t s, int) override { if (s == kLinkDown) { downs++; if (leave) leave->quitting = true; } }
};

struct Late : IwlBackend {
	using IwlBackend::IwlBackend;
	int dieAt = -1, sent = 0, stops = 0;
	bool taken = false;    /* the control thread had the news already, and nothing was up yet */
	bool transInit() override { fwDead = false; sent = 0; post(EV_ALIVE | EV_INIT_COMPLETE); return true; }
	void transStop() override { stops++; }
	void die() { fwDead = true; if (!taken) post(EV_FW_ERROR); }
	int sendCmd(uint16_t id, uint8_t, const void *, uint32_t, void *resp, uint32_t *n, uint32_t) override
	{
		if (fwDead) return kWiFiErrIO;
		if (sent++ == dieAt) { die(); return kWiFiErrIO; }
		if (resp && id == WIDE_ID(REGULATORY_AND_NVM_GROUP, NVM_GET_INFO)) memset(resp, 0, *n);
		else if (n) *n = 0;
		return 0;
	}
	int fwInit() override
	{
		if (dev->gen != IWL_GEN1) return IwlBackend::fwInit();
		for (int i = 0; i < 8; i++) sendCmd(0, 0, nullptr, 0, nullptr, nullptr, 0);      /* (that class is final; start() is this one) */
		return 0;
	}
};

static void lateDeath(IOPCIDevice *pci, const iwl_pci_dev *d)
{
	int all = 0;
	for (int taken = 0; taken < 2; taken++)
		for (int at = -1; at < 40; at++) {
			Told cl;
			auto *b = new Late((IOService *)pci, pci, &cl, d);
			CHECK(b->attach(), "no backend: %s", kitLastLog);
			b->dieAt = at; b->taken = taken;
			int r = b->start();
			if (at < 0) { all = b->sent; CHECK(!r && b->up && !b->stops && all > 4, "a healthy start: %d, %d commands", r, all); }
			else if (at < all) {
				CHECK(r, "dead at command %d of %d%s: the start says that all is well", at, all, taken ? ", the news is gone" : "");
				CHECK(!b->up && b->stops == 1, "dead at command %d: up %d, stopped %d times", at, b->up, b->stops);
			}
			b->up = false;
			b->ctlRunning = false; delete b;
			if (at >= all && at >= 0) break;
		}
}

static void read(IwlBackend *b)
{
	if (b->dev->gen == IWL_GEN1) ((IwlGen1Backend *)b)->findMac(nullptr, 0);
	else b->readMac();
}

/* the address, at the first start and at a later one, with every single read of it wrong */
static void address(IwlBackend *b)
{
	static const uint8_t want[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
	static const uint32_t odd[] = { 0x52540012, 0x0000066b, 0xffffffff, 0, 0x01020304 };
	for (int late = 0; late < 2; late++)
		for (uint32_t v : odd)
			for (int at = -1; at < 12; at++) {
				if (!late) b->macRead = false;
				macReads = 0; oddAt = at; oddly = v;
				memset(b->mac, 0, 6);
				read(b);
				CHECK(!memcmp(b->mac, want, 6), "%s start, read %d gave 0x%08x: address %02x:%02x:%02x:%02x:%02x:%02x", late ? "a later" : "the first", at, v,
				    b->mac[0], b->mac[1], b->mac[2], b->mac[3], b->mac[4], b->mac[5]);
			}
	/* a card that says another address every time after a good start */
	oddAt = -1;
	uint32_t other = 0x02998877; memcpy(kitRegs + CSR_MAC_ADDR0_OTP, &other, 4);
	read(b);
	CHECK(!memcmp(b->mac, want, 6), "another address later on: the interface keeps its own");
	static const uint8_t user[6] = { 0x06, 1, 2, 3, 4, 5 };
	memcpy(b->userMac, user, 6); b->userMacSet = true;
	read(b);
	CHECK(!memcmp(b->mac, user, 6) && !memcmp(b->permMac, want, 6), "the address set by the user is lost");
}

/* frames in the receive ring: the card takes the buffers in our order, says which one it was, and what it says is wrong now
 * and then; or it finishes two neighbours the other way round, which is its right */
static std::map<uint32_t, int> seen;    /* frames by their number */
struct Ring : IwlBackend {
	using IwlBackend::IwlBackend;
	void handleTxResp(const uint8_t *p, uint32_t) override { uint32_t n; memcpy(&n, p, 4); seen[n]++; }
};
static uint32_t given(IwlBackend *b, uint32_t at)
{
	if (b->gen3) return ((iwl_rx_transfer_desc *)b->rxFree.va)[at].rbid;
	return ((uint64_t *)b->rxFree.va)[at] & 0xfff;
}
static void ring(IOPCIDevice *pci, const iwl_pci_dev *d)
{
	FakeClient cl;
	auto *b = new Ring((IOService *)pci, pci, &cl, d);
	CHECK(b->attach(), "no backend: %s", kitLastLog);
	b->transInit();
	b->rxWrite = kRxQueueSize - 8;
	if (d->gen == IWL_GEN1) {               /* this one has a start of its own, in a class that is final */
		auto *g = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		g->transInit();
		for (uint32_t i = 0; i < kRxQueueSize; i++) CHECK(g->rxGiven[i] == given(g, i) && !g->rxFilled(i + 1), "place %u: buffer %u, in our books %u", i, given(g, i), g->rxGiven[i]);
	}
	b->wl->gate++;
	srand(1);
	const uint32_t N = kRxQueueSize;
	uint32_t at = 0, sent = 0;
	auto fill = [&](uint32_t vid) {
		uint8_t *p = b->rxBufs.va + (size_t)(vid - 1) * kRbSize; uint32_t len = 32;
		memset(p, 0, 64); memcpy(p, &len, 4); p[4] = TX_CMD; p[7] = 1; ++sent; memcpy(p + 8, &sent, 4);
	};
	auto say = [&](uint32_t pos, uint32_t vid) { if (b->gen3) ((iwl_rx_completion_desc *)b->rxUsed.va)[pos].rbid = (uint16_t)vid; else ((uint32_t *)b->rxUsed.va)[pos] = vid; };
	auto closed = [&](uint32_t n) { ((iwl_rb_status *)b->rxStatus.va)->closed_rb_num = (uint16_t)(n % N); };
	for (int kind = 0; kind < 4; kind++) {
		seen.clear(); uint32_t from = sent;
		for (int k = 0; k < 3000; k++) {
			uint32_t v = given(b, at % N), w = given(b, (at + 1) % N);
			bool odd = kind && rand() % 8 == 0;
			if (kind == 3 && odd) { fill(w); say(at % N, w); if (rand() % 2) { closed(at + 1); b->rxHandle(); } fill(v); say((at + 1) % N, v); closed(at += 2); }
			else { fill(v); say(at % N, !odd ? v : kind == 1 ? 1000 + rand() % 3000 : 1 + rand() % N); closed(++at); }
			b->rxHandle();
		}
		CHECK(seen.size() == sent - from, "%s: %zu of %u frames arrived", kind == 0 ? "a good card" : kind == 1 ? "numbers that do not exist" : kind == 2 ? "other buffers' numbers" : "two in the other order", seen.size(), sent - from);
		std::map<uint32_t, int> has;
		for (uint32_t i = 0; i < N - 8; i++) has[given(b, (at + i) % N)]++;
		CHECK(has.size() == N - 8, "%s: the card has %zu buffers of %u, the rest twice", kind == 1 ? "numbers that do not exist" : "other buffers' numbers", has.size(), N - 8);
	}
	/* a fill level out of thin air, then the right one */
	for (int k = 0; k < 200; k++) {
		if (rand() % 8 == 0) { closed(rand()); b->rxHandle(); }
		uint32_t v = given(b, at % N); fill(v); say(at % N, v); closed(++at); b->rxHandle();
	}
	std::map<uint32_t, int> has;
	for (uint32_t i = 0; i < N - 8; i++) has[given(b, (at + i) % N)]++;
	CHECK(has.size() == N - 8, "wrong fill levels: the card has %zu buffers of %u", has.size(), N - 8);
	b->wl->gate--;
}

/* the card has something to say and sends its message, unless the vector is masked; LOST: it never arrives */
static void cause(IwlBackend *b, uint32_t reg, uint32_t bit, bool lost)
{
	uint32_t v; memcpy(&v, kitRegs + reg, 4); v |= bit; memcpy(kitRegs + reg, &v, 4);
	if (masked) return;
	masked = true;
	if (!lost) b->interrupt(nullptr, 0);
}

static void lostMessage(IwlBackend *b)
{
	b->transInit();
	b->irqOn = true; b->up = true; masked = false; kitQuiet = true;
	auto wait = [&] { return (unsigned)((b->poller->due - kitNs) / 1000000); };
	auto left = [](uint32_t reg) { uint32_t v; memcpy(&v, kitRegs + reg, 4); return v; };
	for (int i = 0; i < 300; i++) b->pollTick(b->poller);
	CHECK(!opened && wait() == 100, "nothing to do: vector opened %d times, next look in %u ms", opened, wait());
	for (int i = 0; i < 300; i++) { cause(b, CSR_MSIX_FH_INT_CAUSES_AD, MSIX_FH_INT_CAUSES_Q0, false); b->irqEmpty = 0 /* a frame came */; b->pollTick(b->poller); }
	CHECK(wait() == 100, "every message came: next look in %u ms", wait());
	static const struct { uint32_t reg, bit; } all[] = { { CSR_MSIX_FH_INT_CAUSES_AD, MSIX_FH_INT_CAUSES_Q0 }, { CSR_MSIX_HW_INT_CAUSES_AD, MSIX_HW_INT_CAUSES_REG_RF_KILL } };
	for (auto &c : all) {
		uint32_t n = b->irqCount;
		cause(b, c.reg, c.bit, true);
		CHECK(masked, "the test: no message was lost");
		b->pollTick(b->poller);
		CHECK(!masked && !left(c.reg), "a message lost: vector %s, cause 0x%x still there: no interrupt ever again", masked ? "masked" : "open", left(c.reg));
		CHECK(wait() == 5, "a message lost: next look only in %u ms", wait());
		cause(b, c.reg, c.bit, false);
		CHECK(b->irqCount == n + 1, "the next message: %u interrupts counted", b->irqCount - n);
		for (int i = 0; i < 300; i++) b->pollTick(b->poller);
		CHECK(wait() == 100, "long after it: next look in %u ms", wait());
	}
	/* the causes stay, whatever is written, and each opening of the vector brings the next message at once */
	for (uint32_t stale : { 0u, 1u }) {
		uint32_t n = b->irqCount;
		masked = false;
		auto storm = [&] {
			while (!masked && b->irqCount - n < 100000) {
				masked = true;
				memcpy(kitRegs + CSR_MSIX_FH_INT_CAUSES_AD, &stale, 4);
				b->interrupt(nullptr, 0);
			}
			memcpy(kitRegs + CSR_MSIX_FH_INT_CAUSES_AD, &stale, 4);
		};
		for (int i = 0; i < 20; i++) { storm(); b->pollTick(b->poller); }
		CHECK(b->irqCount - n < 200, "causes always read %u: %u interrupts in 20 looks, a processor does nothing else", stale, b->irqCount - n);
		CHECK(!masked, "causes always read %u: the vector stays closed for good", stale);
		CHECK(wait() == 5, "causes always read %u: next look only in %u ms", stale, wait());
		b->irqEmpty = 0;
	}
	/* messages without end, whatever the vector: the source is switched off, and the card's messages are masked in the
	 * PCI configuration, or their delivery alone costs a processor */
	{
		uint32_t n = b->irqCount;
		const uint8_t at = 0xb0, oldAt = b->msixAt;
		auto control = [&] { return b->pci->configRead16(at + 2); };
		b->msixAt = at;
		b->pci->configWrite16(at + 2, 0x800f);
		for (int look = 0; look < 200; look++) {
			for (int i = 0; i < 100; i++) if (b->irq->on) b->interrupt(nullptr, 0);
			b->pollTick(b->poller);
			CHECK(b->irq->on, "messages without end: not listened to after look %d", look);
			CHECK(control() == 0x800f, "messages without end: control word 0x%04x after look %d", control(), look);
			CHECK(wait() == 5, "messages without end: next look only in %u ms", wait());
		}
		CHECK(b->irqCount - n < 1000, "messages without end: the thread ran %u times in a second", b->irqCount - n);
		while (b->irq->on && b->irqCount - n < 100000) b->interrupt(nullptr, 0);
		CHECK(!b->irq->on, "messages without end: still listened to");
		CHECK(control() == 0xc00f, "messages without end: the card still sends them, control word 0x%04x", control());
		b->irqSwitch(false);
		for (int i = 0; i < 3; i++) b->pollTick(b->poller);
		CHECK(!b->irq->on, "the poll switched on what the control thread switched off");
		b->irqSwitch(true);
		CHECK(b->irq->on, "switched on, and not listened to");
		CHECK(control() == 0x800f, "switched on, and still masked: control word 0x%04x", control());
		for (uint16_t gone : { (uint16_t)0xffff, (uint16_t)0x000f }) {  /* no card there, or one that lost its configuration */
			b->pci->configWrite16(at + 2, gone);
			b->irqMask(true); b->irqMask(false);
			CHECK(control() == gone, "control word 0x%04x became 0x%04x", gone, control());
		}
		b->pci->configWrite16(at + 2, 0);
		b->msixAt = oldAt;
		b->irqEmpty = 0;
	}
	b->irqSwitch(false);
	masked = false; opened = 0;
	cause(b, CSR_MSIX_FH_INT_CAUSES_AD, MSIX_FH_INT_CAUSES_Q0, true);
	b->pollTick(b->poller);
	CHECK(!opened, "a stopped card's vector is opened");
	b->up = false;
}

/* one frame whose number was damaged, far too high: all after it are refused, for as long as the key lives. Said once after 5 s, never
 * before, and nothing that was refused is ever handed on */
static void numbers(IwlBackend *b, Told &cl)
{
	static const uint8_t me[6] = { 2, 0, 0, 0, 0, 1 }, ap[6] = { 2, 0, 0, 0, 0, 2 }, other[6] = { 2, 0, 0, 0, 0, 3 };
	static const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 }, llc[8] = { 0xaa, 0xaa, 3, 0, 0, 0, 8, 0 };
	memcpy(b->mac, me, 6);
	memcpy(b->cur.r.bssid, ap, 6);
	b->linkState = kLinkUp;
	b->keysSet = b->assocDone = true;
	uint16_t seq = 0;
	auto rx = [&](int group, uint64_t pn) {
		uint8_t f[24 + 8 + 8 + 20] = { 0x08, 0x42 }, *iv = f + 24;
		unsigned before = cl.packets;
		memcpy(f + 4, group ? all : me, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, other, 6);
		seq += 16; f[22] = seq; f[23] = seq >> 8;
		iv[0] = pn; iv[1] = pn >> 8; iv[3] = 0x20 | (group ? 2 << 6 : 0);
		for (int i = 0; i < 4; i++) iv[4 + i] = pn >> (16 + 8 * i);
		memcpy(f + 32, llc, 8);
		b->handleData(f, sizeof f, IWL_RX_MPDU_STATUS_DECRYPTED | IWL_RX_MPDU_STATUS_MIC_OK);
		return cl.packets - before;
	};
	for (int group = 0; group < 2; group++) {
		unsigned taken = 0, said = 0, early = 0;
		uint64_t pn = 100000;
		auto second = [&] {
			kitNs += 1000000000ull; b->events = 0;
			for (int i = 0; i < 20; i++) taken += rx(group, pn++);
			return !!(b->events & EV_NUMBERS);
		};
		anx_replay_row_anew(&b->row); b->row.wait = 0;
		for (int i = 0; i < 10; i++) said += second();
		CHECK(taken == 200 && !said, "group %d: %u of 200 frames, said %u times", group, taken, said);
		CHECK(rx(group, pn | 1ull << 40) == 1, "group %d: the damaged one", group);
		taken = 0;
		for (int i = 0; i < 4; i++) early += second();
		for (int i = 0; i < 5; i++) said += second();
		CHECK(!taken && !early && said == 1, "group %d: after a damaged number %u taken, said %u times too early, %u times then", group, taken, early, said);
	}
	/* the control thread makes the link anew: it leaves, and the front end hears of it */
	b->up = true; b->events = 0; b->post(EV_NUMBERS);
	cl.downs = 0; cl.leave = b;
	b->ctlLoop();
	CHECK(cl.downs == 1 && b->linkState == kLinkDown, "numbers lost: the front end heard %d times that the link is down", cl.downs);
}

/* deleted at wait N of the thread's step: a scan the card took and never ends, a scan it does not even take, a link's end, and
 * something of seven seconds that cannot be cut short */
static IwlBackend *goer;
static const void *goerKind;
static bool answers;
static volatile bool threadEnded, gone;
static uint64_t goneIn;
static int inStep;
static bool leavingAt(IOPCIDevice *pci, int step, int n)
{
	static struct Slow : Told { bool slow; void wifiScanDone(int) override { for (int i = 0; slow && i < 700; i++) IOSleep(10); } } cl;
	cl.slow = step == 3;
	threadEnded = gone = false; answers = step == 0;
	auto *b = goer = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
	if (!b) { CHECK(false, "no backend: %s", kitLastLog); return false; }
	goerKind = *(void **)b;
	b->fwDead = false; b->up = true;
	for (auto &f : b->chFlags) f |= NVM_CHANNEL_VALID;
	if (b->dev->gen == IWL_GEN1) { auto *g = (IwlGen1Backend *)b; g->chan[0] = 1; g->nChan = 1; }
	if (step == 2) { b->linkState = kLinkUp; b->staAdded = b->macAdded = true; b->post(EV_DEAUTH); }
	else {
		WiFiScanRequest q = {};
		q.nChannels = 1; q.channels[0] = 1;
		CHECK(b->startScan(q) == kWiFiOK, "no scan");
	}
	static uint64_t began; began = kitNs;
	kitOnSleep = [] {
		if (answers && !gone && goer->cmdWaiting) goer->events |= EV_CMD_DONE;
		if (!twoSecond) CHECK(!gone, "the driver is gone and its thread still runs");
		twoSlept();
		if (!twoSecond && !gone) CHECK(*(void **)goer == goerKind, "the thread still runs, and what a subclass had is gone");
	};
	twoBegin(n, [] {
		uint64_t t = kitNs;
		inStep += goer->ctlBusy;
		delete goer;
		gone = true;
		if (kitNs - t > goneIn) goneIn = kitNs - t;
		CHECK(threadEnded, "the driver did not wait for its thread's end");
	});
	kitThread = (thread_t)32;
	IwlBackend::ctlMain(b, 0);
	kitThread = (thread_t)16;
	threadEnded = true;
	bool more = kitNs - began < 40000000000ull;
	twoEnd();
	kitOnSleep = nullptr;
	return more && !bad;
}
static void leaving(IOPCIDevice *pci)
{
	kitQuiet = true;
	for (int step = 0; step < 4; step++) {
		int count = 0;
		inStep = 0; goneIn = 0;
		for (int n = 1; leavingAt(pci, step, n) && n < 60000; n += 1 + n / 6) count++;
		CHECK(count > 20 && inStep > 5, "step %d: only %d moments, %d in the step", step, count, inStep);
		CHECK(goneIn < (step == 3 ? 8000000000ull : 1000000000ull), "step %d: going took %llu ms", step, (unsigned long long)goneIn / 1000000);
		printf("%s step %d: %d moments, %d in the step, at most %llu ms\n", card, step, count, inStep, (unsigned long long)goneIn / 1000000);
	}
}

int main()
{
	int all = 0;
	for (auto &c : kCards)
		for (int part = 0; part < 6; part++) {
			fflush(stdout);
			pid_t kid = fork();
			if (!kid) {
				card = c.name;
				alarm(60);
				IOPCIDevice *pci = fakePci(c);
				const iwl_pci_dev *d = iwl_pci_lookup(c.device);
				if (part == 3) ring(pci, d);
				else if (part == 5) leaving(pci);
				else if (part) {
					Told cl;
					auto *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
					if (!b) { printf("no backend: %s", kitLastLog); _exit(1); }
					part == 1 ? address(b) : part == 2 ? lostMessage(b) : numbers(b, cl);
				} else lateDeath(pci, d);
				fflush(stdout);
				_exit(bad != 0);
			}
			int st = 0;
			waitpid(kid, &st, 0);
			if (st) { all++; printf("FAIL %s part %d: %s %d\n", c.name, part, WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st)); }
		}
	printf("test_intel_faults: %s\n", all ? "FAILED" : "ok");
	return all != 0;
}
