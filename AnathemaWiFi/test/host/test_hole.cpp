/*
 * The MediaTek driver's own source on kit.h: the word in memory that says "this place is filled" is lost or damaged while
 * the card goes on. The driver must find its place again instead of waiting there until the ring is full and nothing comes
 * in any more; it must not take the rest of a long packet for a new one, and not skip anything that is only late.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/mt76/Mt76Backend.cpp"
#include "storm.h"
struct FakeClient : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiFatalError(int) override {}
	void wifiTxSpace() override {}
};
extern "C" bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
extern "C" bool anx_fw_need(const char *const *, unsigned) { return true; }
extern "C" { const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0; int anx_fw_pin_index(const char *) { return -1; } }

static int bad, checks;
alignas(4096) static uint8_t regs[0x200000];
#define T(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL %s, ring %d: ", name, q); printf(__VA_ARGS__); putchar('\n'); } } while (0)

struct Card {
	FakeClient cl;
	Mt76Backend *b;
	IOTimerEventSource t;
	enum { kDone = 1, kLast = 2 };
	Card()
	{
		memset(regs, 0, sizeof regs);
		auto *pci = new IOPCIDevice;
		b = new Mt76Backend((IOService *)pci, pci, &cl, 0x7961);
		b->regs = regs;
		b->mcuLock = IOLockAlloc(); b->evLock = IOLockAlloc();
		b->txLock = IOSimpleLockAlloc(); b->pnLock = IOSimpleLockAlloc(); b->remapLock = IOSimpleLockAlloc();
		KIT_CHECK(b->allocRings(), "no rings");
		b->resetRings();
		b->up = b->dmaOn = true;
	}
	uint32_t &reg(uint32_t a) { return *(uint32_t *)(regs + b->fixedOffset(a)); }
	/* one filled place: a "scan done" for this scan; the card's index is written after the word, as on the bus */
	bool put(int q, int how)
	{
		RxRing &r = b->rx[q];
		uint32_t &dma = reg(r.reg + 12);
		if (dma == reg(r.reg + 8))
			return false;                   /* no room: the card drops it */
		KIT_CHECK(((MtDesc *)r.desc.va)[dma].ctrl == MT_PREP(MT_DMA_CTL_SD_LEN0, kRxBuf), "a place handed over that is not an empty one");
		uint8_t *p = kitDma(((MtDesc *)r.desc.va)[dma].buf0, kRxBuf);
		uint32_t len = sizeof(struct mt76_connac2_mcu_rxd) + 4;
		memset(p, 0, len);
		auto *h = (struct mt76_connac2_mcu_rxd *)p;
		*(uint32_t *)p = MT_PREP(MT_RXD0_PKT_TYPE, PKT_TYPE_RX_EVENT) | MT_PREP(MT_RXD0_LENGTH, len);
		h->eid = MCU_EVENT_SCAN_DONE;
		p[sizeof *h] = b->scanSeq;
		((MtDesc *)r.desc.va)[dma].ctrl = MT_PREP(MT_DMA_CTL_SD_LEN0, len) | (how & kLast ? MT_DMA_CTL_LAST_SEC0 : 0) |
		    (how & kDone ? MT_DMA_CTL_DMA_DONE : 0);
		dma = (dma + 1) % r.n;
		return true;
	}
	bool heard() { bool y = b->events & EV_SCAN_DONE; b->events &= ~EV_SCAN_DONE; return y; }
	void ms(unsigned n) { for (; n; n -= 100) { kitNs += 100000000ull; b->pollTick(&t); } }
};

int main()
{
	const int ok = Card::kDone | Card::kLast;
	for (int q = 0; q < 3; q++) {
		const char *name = "lost word";
		Card c;
		RxRing &r = c.b->rx[q];
		for (uint32_t at : { 0u, 1u, r.n / 2, r.n - 2, r.n - 1 }) {
			for (uint32_t i = 0; i < 2 * r.n && c.reg(r.reg + 12) != at; i++) { c.put(q, ok); c.b->interrupt(); }
			if (c.reg(r.reg + 12) != at) { T(false, "deaf before place %u was reached", at); break; }
			c.heard();
			c.put(q, Card::kLast);                          /* its word never says "filled" */
			unsigned in = 0, out = 0;
			for (unsigned i = 0; i < 3 * r.n; i++) {        /* a beacon every 100 ms */
				c.put(q, ok); c.b->interrupt(); c.ms(100);
				(c.heard() ? in : out)++;
			}
			T(in >= 3 * r.n - 4, "place %u: %u of %u came in", at, in, in + out);
		}
		name = "damaged in a burst";
		for (int i = 0; i < 40; i++)
			c.put(q, i % 10 == 3 ? Card::kLast : ok);
		c.ms(3000); c.heard();
		c.put(q, ok); c.b->interrupt();
		T(c.heard(), "deaf 3 s after four lost words");

		name = "first part of a long packet";
		c.put(q, 0); c.put(q, ok);                              /* the second place holds the rest, not a head */
		c.ms(1000);
		T(!c.heard(), "the rest of a packet was taken for a new one");
		c.put(q, ok); c.b->interrupt();
		T(c.heard(), "the next packet did not come in");

		name = "late word";
		uint32_t at = c.reg(r.reg + 12), holes = c.b->rxHoles;
		c.put(q, Card::kLast);
		c.ms(200);
		((MtDesc *)r.desc.va)[at].ctrl |= MT_DMA_CTL_DMA_DONE;
		c.ms(100);
		T(c.heard() && c.b->rxHoles == holes, "a word that was 200 ms late was not waited for");

		name = "every word of a whole turn";
		for (uint32_t i = 0; i < r.n - 1; i++)
			c.put(q, Card::kLast);
		c.ms(400 * r.n);
		c.put(q, ok); c.put(q, ok); c.b->interrupt();           /* what follows lost ones may be a rest: the first goes too */
		T(c.heard(), "deaf for good");
		holes = c.b->rxHoles;

		name = "nothing to find";
		c.ms(10000);
		T(c.b->rxHoles == holes, "places skipped on an idle ring");
		for (uint32_t odd : { ~0u, r.n, 0x80000000u }) {
			uint32_t was = c.reg(r.reg + 12);
			c.reg(r.reg + 12) = odd; c.ms(2000); c.reg(r.reg + 12) = was;
			T(c.b->rxHoles == holes, "an index of 0x%x was believed", odd);
		}
		c.put(q, ok); c.b->interrupt();
		T(c.heard(), "deaf at the end");
	}
	{       /* and a card that interrupts without end */
		Card c;
		auto *o = OSTypeAlloc(AnxMt76Target); o->initTarget(c.b);
		c.b->irq = IOInterruptEventSource::interruptEventSource(o, [](OSObject *o, IOInterruptEventSource *, int n) { ((AnxMt76Target *)o)->be->interrupt(n); });
		c.b->poller = IOTimerEventSource::timerEventSource(o, [](OSObject *o, IOTimerEventSource *t) { ((AnxMt76Target *)o)->be->pollTick(t); });
		static Card *on;
		on = &c;
		c.b->irqMask = MT_INT_RX_DONE(0);
		checks++; bad += stormTest("mt76",
		    [](int n) { for (; n; n--) on->put(0, ok); on->reg(MT_WFDMA0_HOST_INT_STA) = 1u << 31 | MT_INT_RX_DONE(0); },
		    [] { RxRing &r = on->b->rx[0]; return (int)(on->reg(r.reg + 12) != r.tail || on->reg(MT_WFDMA0_HOST_INT_STA) >> 31); },
		    c.b->pci, c.b->irq, c.b->poller, &c.b->storm);
	}
	/* A message that got lost. The card sends one when the first cause appears among those it may report, and none for a
	 * further one while any is still set: the driver has to clear the cause without having been called. (The top bit is
	 * ours: a register written by the driver no longer has it) */
	enum { kRx, kOther, kDeaf };
	for (int what : { kRx, kOther, kDeaf })
		for (int q = 0; q < 3; q++) {
			const char *name = what == kRx ? "lost interrupt" : what == kOther ? "lost interrupt, nothing in the rings" : "enable that never arrived";
			static const uint32_t bits[] = { MT_INT_RX_DONE(MT7921_RXQ_MCU_WM), MT_INT_RX_DONE(MT7921_RXQ_DATA), MT_INT_RX_DONE(MT7921_RXQ_MCU_WM2) };
			Card c;
			auto *o = OSTypeAlloc(AnxMt76Target); o->initTarget(c.b);
			c.b->irq = IOInterruptEventSource::interruptEventSource(o, [](OSObject *, IOInterruptEventSource *, int) {});
			uint32_t &sta = c.reg(MT_WFDMA0_HOST_INT_STA), &ena = c.reg(MT_WFDMA0_HOST_INT_ENA);
			c.b->irqMask = ena = bits[0] | bits[1] | bits[2] | MT_INT_TX_DONE_BAND0;
			unsigned came = 0;
			auto cause = [&](uint32_t bit, bool lost) {
				if (sta >> 31) { sta |= bit; return; }
				sta = 1u << 31 | bit;
				if (!(ena & bit) || lost) return;
				came++;
				c.b->interrupt();
			};
			auto run = [&](unsigned ms) { for (; ms; ms--) { kitNs += 1000000; if (c.t.due <= kitNs) c.b->pollTick(&c.t); } };
			c.t.setTimeoutMS(100);
			for (int i = 0; i < 5; i++) { c.put(q, ok); cause(bits[q], false); }
			T(came == 5, "%u of 5 interrupts before the fault", came);
			if (what == kDeaf) ena = 0;
			if (what != kOther) c.put(q, ok);
			cause(what == kOther ? MT_INT_TX_DONE_BAND0 : bits[q], true);
			run(200);
			came = 0;
			for (int i = 0; i < 200; i++) { c.put(q, ok); cause(bits[q], false); run(10); }
			T(came == 200, "%u of the next 200 frames had an interrupt", came);
			T(!c.b->irqDead, "given up for good");
			/* every third one lost: no frame may wait for the slow look each time, but the fast one must end */
			if (what != kRx) continue;
			unsigned waited = 0;
			for (int i = 0; i < 300; i++) {
				c.put(q, ok); cause(bits[q], i % 3 == 0);
				for (; !c.heard() && waited < 100000; waited++) run(1);
				run(2);
			}
			T(waited < 1000, "300 frames, 100 interrupts lost: %u ms of waiting", waited);
			for (int i = 0; i < 25; i++) { c.put(q, ok); cause(bits[q], true); run(5); }
			T(!c.b->irqDead, "given up after 0.1 s of late interrupts");
			for (int i = 0; i < 300; i++) { c.put(q, ok); cause(bits[q], true); run(5); }
			T(c.b->irqDead, "a dead interrupt went unnoticed");
			cause(bits[q], false); run(5);
			T(!c.b->irqDead, "an interrupt came and was not noticed");
			run(3000);
			T(c.t.due - kitNs > 5000000ull, "still looking every 5 ms 3 s later");
		}
	printf("test_hole: %d checks, %d bad\n", checks, bad);
	return bad != 0;
}
