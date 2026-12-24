/*
 * The MediaTek driver's own source on kit.h: the pairwise key changes, or the link ends, while the card holds frames, and
 * some of the card's reports that a frame is done get lost. The card here takes frames from the ring in their order, one
 * after the other, and counts every frame it still holds when its key goes, and every buffer taken back too early. It may
 * hold one back and send later ones first, and it says in its registers whether it holds any.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <deque>
#include <functional>
#include "../../src/mt76/Mt76Backend.cpp"
struct FakeClient : WiFiBackendClient {
	unsigned fatal = 0, space = 0;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiFatalError(int) override { fatal++; }
	void wifiTxSpace() override { space++; }
};
extern "C" bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
extern "C" bool anx_fw_need(const char *const *, unsigned) { return true; }
extern "C" { const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0; int anx_fw_pin_index(const char *) { return -1; } }

static int bad;
alignas(4096) static uint8_t regs[0x200000];
struct Held { uint16_t token; bool data, null; uint64_t nth; };
struct Card {
	static Card *it;
	FakeClient cl;
	Mt76Backend *b;
	std::deque<Held> has;
	std::function<bool(const Held &, bool last)> lose = [](const Held &, bool) { return false; };
	uint32_t rd = 0, usPerFrame = 200;
	uint64_t freeAt = 0, seen = 0;
	std::deque<Held> late;          /* held back; later ones go first */
	std::function<bool(const Held &)> hold = [](const Held &) { return false; };
	uint32_t lateMs = 0; bool deadRegs = false; uint64_t lateAt = 0;
	unsigned long overtaken = 0, sent = 0, lost = 0, nulls = 0, wrongKey = 0, early = 0, offered = 0;
	bool stuck = false, load = false, busy = false;

	Card()
	{
		it = this;
		memset(regs, 0, sizeof regs);
		auto *pci = new IOPCIDevice;
		b = new Mt76Backend((IOService *)pci, pci, &cl, 0x7961);
		b->regs = regs;
		b->mcuLock = IOLockAlloc(); b->evLock = IOLockAlloc();
		b->txLock = IOSimpleLockAlloc(); b->pnLock = IOSimpleLockAlloc(); b->remapLock = IOSimpleLockAlloc();
		KIT_CHECK(b->allocRings(), "no rings");
		b->resetRings();
		memcpy(b->mac, "\x02\x11\x22\x33\x44\x55", 6);
		memcpy(b->cur.r.bssid, "\x0a\xaa\xaa\xaa\xaa\xaa", 6);
		b->cur.r.channel = 6;
		b->up = b->dmaOn = b->staAdded = b->bssSet = b->keysSet = true;
		b->txOff = false;
		b->txMeter.limit = b->txMeter.most;   /* a fast link so far */
		b->setLink(kLinkUp, 0);
		kitOnSleep = [] { it->tick(); };
		kitNs += 1000000000ull;
	}
	~Card() { kitOnSleep = nullptr; }
	void take()
	{
		for (; rd != b->txCpu; rd = (rd + 1) % kTxRingSize) {
			const MtDesc *d = (const MtDesc *)b->txDesc.va + rd;
			const uint8_t *p = b->tokenBufs.va + (d->buf0 - (uint32_t)b->tokenBufs.pa);
			const auto *x = (const struct mt76_connac_hw_txp *)(p + MT_TXD_SIZE);
			const uint8_t *f = p + MT_TXD_SIZE + sizeof *x;
			has.push_back({ (uint16_t)(x->msdu_id[0] & 0x7fff), (f[0] & 0x0c) == 8, f[0] == 0x48, ++seen });
			if (f[0] == 0x48) nulls++;
			if (f[0] == 0x48 && (f[1] & 0x40)) wrongKey++;
			if (f[0] == 0x08 && !(f[1] & 0x40)) wrongKey++;
		}
	}
	uint32_t &reg(uint32_t a) { return *(uint32_t *)(regs + b->fixedOffset(a)); }
	void say()      /* what the chip's registers tell */
	{
		reg(MT_TX_RING(MT7921_TXQ_BAND0) + 12) = rd;
		for (unsigned n = 0; n < 4; n++)
			reg(MT_PLE_AC_QEMPTY(n)) = deadRegs ? 0 : has.empty() && late.empty() ? ~0u : ~0u & ~(n == 1 ? 1u << kApWcid : 0);
	}
	void done(const Held &h)
	{
		struct { struct mt76_connac_tx_free f; uint32_t id; } MT_PACKED r = {};
		r.f.ctrl = 1; r.id = (uint32_t)h.token << 16;
		b->handleTxFree((const uint8_t *)&r, sizeof r);
	}
	void send()
	{
		for (auto h = has.begin(); h != has.end();)
			if (hold(*h)) { if (late.empty()) lateAt = kitNs + lateMs * 1000000ull; late.push_back(*h); h = has.erase(h); } else ++h;
		if (!late.empty() && lateAt <= kitNs) {
			for (const Held &h : late) { sent++; if (!b->tokenBusy[h.token]) early++; done(h); }
			late.clear();
		}
		while (!stuck && !has.empty() && freeAt <= kitNs) {
			Held h = has.front(); has.pop_front();
			freeAt = (freeAt ? freeAt : kitNs) + usPerFrame * 1000ull;
			sent++; overtaken += late.size();
			if (!b->tokenBusy[h.token]) early++;
			if (lose(h, has.empty())) { lost++; continue; }
			done(h);
		}
		if (has.empty()) freeAt = 0;
		for (const Held &h : has) if (!b->tokenBusy[h.token]) early++;
		for (const Held &h : late) if (!b->tokenBusy[h.token]) early++;
		say();
	}
	void tick()
	{
		if (busy) return;
		busy = true;
		if (load) offer(20);
		take();
		uint32_t dma = b->mcuCpu;
		if (b->rd(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12) != dma) {   /* a command: any of them ends what the frames rely on */
			for (const Held &h : has) wrongKey += h.data && !h.null;
			for (const Held &h : late) wrongKey += h.data && !h.null;
			b->wr(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12, dma);
			uint8_t a[sizeof(struct mt76_connac2_mcu_rxd) + 32] = {};
			((struct mt76_connac2_mcu_rxd *)a)->seq = b->mcuSeq;
			((struct mt76_connac2_mcu_rxd *)a)->eid = 1;
			b->handleEvent(a, sizeof a);
		}
		send();
		busy = false;
	}
	void offer(unsigned n)
	{
		uint8_t e[100] = { 2, 9, 9, 9, 9, 9, 2, 0x11, 0x22, 0x33, 0x44, 0x55, 8, 0 };
		for (; n && b->send(e, sizeof e) == kWiFiOK; n--) offered++;
	}
	uint64_t ms(std::function<void()> f) { uint64_t t = nowMs(); f(); return nowMs() - t; }
};
Card *Card::it;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", name); printf(__VA_ARGS__); putchar('\n'); } } while (0)

typedef std::function<bool(const Held &, bool)> Lose;
enum { NO, YES, MAYBE };        /* can the driver know that the frames are gone? */
static void run(const char *name, Lose lose, unsigned frames, uint32_t us, int key, int leave, uint64_t most, bool load = true)
{
	const uint8_t k[16] = { 1 };
	uint64_t worst = 0;
	{       /* 30 new keys, more frames offered all the time */
		Card c; c.usPerFrame = us; c.lose = lose; c.load = load;
		int failed = 0;
		for (int i = 0; i < 30 && !failed; i++) {
			c.b->txMeter.limit = c.b->txMeter.most;           /* (the queue as long as it can get) */
			c.offer(frames);
			uint64_t t = c.ms([&] { failed = c.b->changePairwise(k, 16); });
			if (t > worst) worst = t;
			for (int j = 0; j < 40 && !failed; j++) IOSleep(1);
		}
		T(key == MAYBE || (key == YES) == !failed, "a new key %s", failed ? "refused" : "taken without proof that the frames are gone");
		T(!c.wrongKey && !c.early, "%lu frames in the card when their key went, %lu buffers taken back early", c.wrongKey, c.early);
		T(key != YES || c.sent >= 30 * frames, "only %lu frames sent", c.sent);
		printf("%-34s key: %5lu sent, %4lu reports lost, %3lu empty frames, longest %4llu ms", name, c.sent, c.lost, c.nulls, (unsigned long long)worst);
	}
	T(worst <= most, "a key took %llu ms", (unsigned long long)worst);
	worst = 0; unsigned anew = 0;
	for (int i = 0; i < 60; i++) {  /* leaving */
		Card c; c.usPerFrame = us; c.lose = lose; c.load = load;
		c.offer(frames); if (i & 1) IOSleep(1);
		uint64_t t = c.ms([&] { c.b->doDisconnect(3, i & 2); });
		if (t > worst) worst = t;
		anew += (c.b->events & EV_FW_ERROR) != 0;
		T(!c.wrongKey && !c.early, "leaving: %lu frames in the card, %lu buffers early", c.wrongKey, c.early);
		T(c.b->linkState == kLinkDown, "still up");
	}
	T(leave == MAYBE || anew == (leave == YES ? 0 : 60), "started anew %u times of 60", anew);
	printf(" | leaving: longest %4llu ms, card started anew %u of 60\n", (unsigned long long)worst, anew);
	T(worst <= (leave == YES ? 600 : 2100), "leaving took %llu ms", (unsigned long long)worst);
}

int main()
{
	kitQuiet = !getenv("LOUD");
	run("nothing lost", [](const Held &, bool) { return false; }, 200, 200, YES, YES, 100);
	run("one report", [](const Held &h, bool) { return h.nth == 50; }, 200, 200, YES, YES, 400);
	run("the last report of a full queue", [](const Held &h, bool last) { return last && !h.null; }, 200, 200, YES, YES, 400);
	run("three reports in ten", [](const Held &h, bool) { return !h.null && rand() % 10 < 3; }, 200, 200, YES, YES, 400);
	run("half of all, empty ones as well", [](const Held &, bool) { return rand() & 1; }, 200, 200, MAYBE, MAYBE, 2510);
	run("all but the empty frames", [](const Held &h, bool) { return !h.null; }, 200, 200, YES, YES, 400, false);
	run("all", [](const Held &, bool) { return true; }, 60, 200, NO, NO, 1010);
	run("a full queue, 5 ms a frame", [](const Held &, bool) { return false; }, 256, 5000, YES, NO, 1500);
	run("256 frames at once, 30 ms each", [](const Held &, bool) { return false; }, 256, 30000, NO, NO, 2510);
	{       /* the same link, but the frames come as they do in life: the queue never gets longer than the wait for a new key */
		const char *name = "a slow link, sending all the time"; Card c; uint8_t key[16] = {}; uint64_t worst = 0;
		c.usPerFrame = 30000; c.load = true; c.b->txMeter.limit = 64;
		for (int i = 0; i < 20; i++) {
			for (int j = 0; j < 3000; j++) IOSleep(1);
			key[0] = (uint8_t)(i + 1); int r = 0;
			uint64_t t = c.ms([&] { r = c.b->changePairwise(key, 16); });
			T(!r && !c.wrongKey && !c.early, "a new key refused, %lu, %lu", c.wrongKey, c.early);
			if (t > worst) worst = t;
		}
		T(c.sent > 1900, "only %lu sent", c.sent);
		T(worst < 1100, "a new key took %llu ms", (unsigned long long)worst);
		printf("%s: %lu sent, a new key takes %llu ms at most\n", name, c.sent, (unsigned long long)worst);
	}
	run("5 frames, 90 ms each", [](const Held &, bool) { return false; }, 5, 90000, YES, YES, 700, false);
	{       /* a card that sends nothing: no proof, whatever is sent after it */
		const char *name = "stuck"; Card c; const uint8_t key[16] = {};
		c.offer(20); c.stuck = true;
		T(c.b->changePairwise(key, 16) != 0, "a new key under waiting frames");
		T(!c.wrongKey && !c.early, "%lu, %lu", c.wrongKey, c.early);
	}
	for (uint32_t ms : { 80, 400, 900 }) {  /* a frame that later ones have overtaken, and still in the card */
		const char *name = "overtaken"; Card c; const uint8_t key[16] = { 2 };
		c.hold = [n = 0](const Held &h) mutable { return h.nth == 10 && !n++; }; c.lateMs = ms;
		c.offer(60);
		uint64_t t = c.ms([&] { T(c.b->changePairwise(key, 16) == 0, "%u ms: a new key refused", ms); });
		T(c.overtaken && !c.wrongKey && !c.early, "%u ms: overtaken by %lu; %lu in the card when their key went, %lu buffers early", ms, c.overtaken, c.wrongKey, c.early);
		T(t >= ms && t < ms + 300, "%u ms: took %llu", ms, (unsigned long long)t);
	}
	{       /* the watchdog took a frame back that the card still has: the next key waits for the card's word */
		const char *name = "taken back before"; Card c; const uint8_t key[16] = { 3 };
		c.hold = [n = 0](const Held &h) mutable { return h.nth == 10 && !n++; }; c.lateMs = 3000;
		c.offer(60);
		for (int i = 0; i < 2400; i++) IOSleep(1);
		c.b->checkTx();
		T(c.b->tokenFreeN == kTokens, "the watchdog left it");
		T(c.b->changePairwise(key, 16) == 0 && !c.wrongKey, "%lu frames in the card when their key went", c.wrongKey);
	}
	for (int lost = 0; lost < 2; lost++) {  /* registers that say nothing: no harm while no report is missing, no key when one is */
		const char *name = "no word from the chip"; Card c; const uint8_t key[16] = { 4 };
		c.deadRegs = true; if (lost) c.lose = [](const Held &h, bool) { return h.nth == 10; };
		c.offer(60);
		T((c.b->changePairwise(key, 16) != 0) == (lost == 1), "%d reports lost", lost);
		T(!c.wrongKey && !c.early, "%lu, %lu", c.wrongKey, c.early);
	}
	printf(bad ? "%d FAILED\n" : "test_lost: ok\n", bad);
	return bad != 0;
}
