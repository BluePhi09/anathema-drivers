/*
 * mt76card.h: the MediaTek driver's own source with a card that takes its frames and answers its commands, for test_lost
 * and test_stall. The card takes frames from the ring in their order, one after the other, and counts every frame it still
 * holds when its key goes, and every buffer taken back too early. It may hold one back and send later ones first, and it
 * says in its registers whether it holds any.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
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
			const uint8_t *p = kitDma(d->buf0, kTokenBuf);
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
