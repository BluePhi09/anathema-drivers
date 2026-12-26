/*
 * The group key changes (host test, the MediaTek driver's own source on kit.h). The chip here keeps every group key it was
 * given until it is told to let go, decrypts whatever is under one of them, and says of the key number the truth, always 0, or
 * something wrong. Whatever it says: no frame is taken twice, and unless it names a wrong key the new key's frames come in
 * at once, though their numbers begin below those of the old one.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <functional>
#include <vector>
#include "../../src/mt76/Mt76Backend.cpp"
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; } bool anx_fw_need(const char *const *, unsigned) { return true; }
const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0; int anx_fw_pin_index(const char *) { return -1; }
}
static int bad;
static const char *name = "";
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", name); printf(__VA_ARGS__); putchar('\n'); } } while (0)
alignas(4096) static uint8_t regs[0x200000];
static const uint8_t ap[6] = { 0x0a, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa }, me[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t other[6] = { 2, 9, 9, 9, 9, 9 }, all[6] = { 255, 255, 255, 255, 255, 255 };

struct Key { uint8_t k[16]; uint8_t idx; uint64_t rsc; };
static Key K(uint8_t n, uint8_t idx, uint64_t rsc) { Key k = {}; memset(k.k, n, 16); k.idx = idx; k.rsc = rsc; return k; }

enum Says { TRUTH, ZERO, ONE, OTHER };
static const char *const saysName[] = { "truth", "always 0", "always 1", "a wrong number" };

struct Chip : WiFiBackendClient {
	static Chip *it;
	Mt76Backend *b;
	Says says;
	std::vector<Key> has;                   /* the group keys in it */
	bool refuse = false, busy = false, dropInstall = false;
	unsigned handed = 0, installs = 0, removes = 0, ring = 0;
	uint16_t seq = 1;
	uint64_t restUntil = 0;
	std::function<void()> atRemove, afterRemove;

	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override { handed++; }
	void wifiFatalError(int) override {}

	explicit Chip(Says s) : says(s)
	{
		it = this;
		memset(regs, 0, sizeof regs);
		auto *pci = new IOPCIDevice;
		b = new Mt76Backend((IOService *)pci, pci, this, 0x7961);
		b->regs = regs;
		b->wl = IOWorkLoop::workLoop();
		b->mcuLock = IOLockAlloc(); b->evLock = IOLockAlloc();
		b->txLock = IOSimpleLockAlloc(); b->pnLock = IOSimpleLockAlloc(); b->remapLock = IOSimpleLockAlloc();
		KIT_CHECK(b->allocRings(), "no rings");
		b->resetRings();
		memcpy(b->mac, me, 6);
		memcpy(b->cur.r.bssid, ap, 6);
		b->cur.r.channel = 6;
		b->up = b->dmaOn = b->staAdded = b->bssSet = b->keysSet = b->assocDone = true;
		b->linkState = kLinkUp;
		kitOnSleep = [] { it->tick(); };
	}
	~Chip() { kitOnSleep = nullptr; }

	void tick()
	{
		if (busy) return;
		busy = true;
		uint32_t cpu = b->mcuCpu;
		if (b->rd(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12) != cpu) {
			const uint8_t *c = b->mcuBufs.va + (size_t)((cpu + kMcuRingSize - 1) % kMcuRingSize) * kMcuBuf;
			bool ok = command(c + sizeof(struct mt76_connac2_mcu_uni_txd));
			b->wr(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12, cpu);
			uint8_t a[sizeof(struct mt76_connac2_mcu_rxd) + 32] = {};
			((struct mt76_connac2_mcu_rxd *)a)->seq = b->mcuSeq;
			((struct mt76_connac2_mcu_rxd *)a)->eid = 1;
			a[sizeof(struct mt76_connac2_mcu_rxd) + 4] = !ok;
			b->handleEvent(a, sizeof a);
		} else if (afterRemove && kitNs > restUntil) {
			auto f = afterRemove; afterRemove = nullptr;
			f();
		}
		busy = false;
	}
	bool command(const uint8_t *c)
	{
		auto *s = (const struct mt76_sta_rec_sec *)(c + sizeof(struct mt76_sta_req_hdr));
		if (s->tag != STA_REC_KEY_V2) return true;
		if (s->add) {
			removes++;
			if (refuse) return false;
			if (atRemove) atRemove();       /* these are on the ring before the answer */
			restUntil = kitNs + 3000000ull; /* and those a little after it: still under the old key */
			if (!afterRemove) has.clear();
			else { auto f = afterRemove; afterRemove = [this, f] { f(); has.clear(); }; }
			return true;
		}
		if (dropInstall) return false;
		installs++;
		Key k = {}; memcpy(k.k, s->key[0].key, 16); k.idx = s->key[0].key_id;
		has.push_back(k);
		return true;
	}
	/* a frame from the air under KEY (none: the pairwise one, to us alone); it goes to the ring, READ: and the driver looks */
	unsigned air(const Key *key, uint64_t pn, bool read = true)
	{
		unsigned before = handed, num = 0;
		bool open = !key;
		for (const Key &h : has) if (key && !memcmp(h.k, key->k, 16)) { open = true; num = h.idx; }
		if (key) num = says == TRUTH ? num : says == ZERO ? 0 : says == ONE ? 1 : (num % 3) + 1;
		if (!open) return 0;                    /* no key for it: not our business here */
		uint32_t i = ring++ % b->rx[1].n;
		uint8_t *p = b->rx[1].bufs.va + (size_t)i * kRxBuf;
		uint32_t *w = (uint32_t *)p;
		memset(p, 0, 256);
		uint32_t n = 24 + 16 + 26 + 8 + 20;
		w[0] = MT_PREP(MT_RXD0_LENGTH, n) | MT_PREP(MT_RXD0_PKT_TYPE, PKT_TYPE_NORMAL);
		w[1] = MT_RXD1_NORMAL_GROUP_1 | MT_PREP(MT_RXD1_NORMAL_SEC_MODE, 4) | MT_PREP(MT_RXD1_NORMAL_KEY_ID, num) |
		    MT_PREP(MT_RXD1_NORMAL_WLAN_IDX, key ? kBmcWcid : kApWcid);
		w[3] = MT_PREP(MT_RXD3_NORMAL_CH_FREQ, 6);
		for (int j = 0; j < 6; j++) p[24 + j] = (uint8_t)(pn >> 8 * j);
		uint8_t *f = p + 40;
		f[0] = 0x88; f[1] = 0x42;
		memcpy(f + 4, key ? all : me, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, other, 6);
		f[22] = (uint8_t)(seq << 4); f[23] = (uint8_t)(seq >> 4); seq++;
		memcpy(f + 26, "\xaa\xaa\x03\0\0\0\x08\0", 8);
		MtDesc *d = (MtDesc *)b->rx[1].desc.va + i;
		d->ctrl = MT_PREP(MT_DMA_CTL_SD_LEN0, n) | MT_DMA_CTL_LAST_SEC0 | MT_DMA_CTL_DMA_DONE;
		if (read) b->rxPass();
		return handed - before;
	}
	int give(const Key &k)
	{
		uint8_t rsc[8];
		for (int j = 0; j < 8; j++) rsc[j] = (uint8_t)(k.rsc >> 8 * j);
		return b->installKey(false, k.idx, k.k, 16, rsc);
	}
	unsigned many(const Key &k, uint64_t from, unsigned n) { unsigned g = 0; for (unsigned i = 0; i < n; i++) g += air(&k, from + i); return g; }
};
Chip *Chip::it;

int main()
{
	kitQuiet = !getenv("LOUD");
	for (Says says : { TRUTH, ZERO, ONE, OTHER }) {
		name = saysName[says];
		bool honest = says == TRUTH || says == ZERO;    /* 0 is no group key's number: the chip doesn't say */
		const Key k1 = K(1, 1, 5000), k2 = K(2, 2, 10), k3 = K(3, 1, 0), k4 = K(4, 2, 7);
		{
			Chip c(says);
			T(c.air(nullptr, 100) == 1, "a frame to us alone");
			T(!c.give(k1) && c.air(&k1, 5000) + c.air(&k1, 4000) == 0, "a number not above the key's start");
			T(c.many(k1, 5001, 20) == (says == OTHER ? 0 : 20), "the first key's frames");
			T(c.air(nullptr, 101) == 1, "a frame to us alone, its number far below the group key's");
			T(c.many(k1, 5001, 20) == 0, "a replay under the first key");
			T(!c.give(k2), "the second key refused");
			T(c.many(k1, 5001, 20) + c.many(k1, 6000, 5) == 0, "the old key's frames after the change");
			unsigned g = c.many(k2, 11, 20);
			T(honest ? g == 20 : g == 0, "%u of 20 frames under the second key", g);
			T(c.many(k2, 11, 20) + c.air(&k2, 10) == 0, "a replay under the second key");
			T(c.many(k1, 5001, 20) == 0, "a replay of the old key once the new one is in use");
			T(c.air(nullptr, 101) == 0 && c.air(nullptr, 102) == 1 && c.air(nullptr, 102) == 0, "frames to us alone after a change");
			/* two at once */
			T(!c.give(k3) && !c.give(k4), "two changes at once");
			T(c.many(k1, 5001, 20) + c.many(k2, 11, 20) + c.many(k3, 1, 20) == 0, "frames of three keys that are gone");
			g = c.many(k4, 8, 20);
			T(honest ? g == 20 : g == 0, "%u of 20 frames after two changes", g);
			T(c.many(k4, 8, 20) == 0, "a replay after two changes");
			T(c.air(nullptr, 102) == 0 && c.air(nullptr, 103) == 1, "frames to us alone after two changes");
		}
		{       /* the same key again (its message is sent twice): the numbers stay */
			Chip c(says);
			c.give(k2); c.many(k2, 11, 20);
			unsigned in = c.installs;
			T(!c.give(k2) && c.installs == in && !c.removes, "the same key put in again");
			T(c.many(k2, 11, 20) == 0, "a replay after the same key again");
			T(!honest || c.many(k2, 31, 5) == 5, "the same key's next frames");
			Key moved = k2; moved.idx = 3;
			T(!c.give(moved) && c.many(moved, 11, 25) == 0, "a replay after the same key under another number");
			T(!honest || c.many(moved, 36, 5) == 5, "the next frames after the same key under another number");
		}
		{       /* frames of the old key on the ring, and one still on its way in the chip */
			Chip c(says);
			c.give(k1); c.many(k1, 5001, 5);
			c.atRemove = [&] { c.air(&k1, 5006, false); c.air(&k1, 5007, false); };
			c.afterRemove = [&] { c.air(&k1, 5008, false); };
			unsigned before = c.handed;
			T(!c.give(k2) && c.has.size() == 1, "%zu keys in the chip", c.has.size());
			T(c.handed - before == (says == OTHER ? 0u : 3u), "%u of 3 last frames of the old key", c.handed - before);
			unsigned g = c.many(k2, 11, 20);
			T(honest ? g == 20 : g == 0, "%u of 20 frames after late ones of the old key", g);
		}
		{       /* the chip does not let go of the old key: nothing is taken twice */
			Chip c(says);
			c.give(k1); c.many(k1, 5001, 20);
			c.refuse = true; c.give(k2);
			unsigned once = c.many(k1, 5001, 20);   /* (dropped until now if the chip named another key: new, not a replay) */
			T(!once || says == OTHER, "a replay under a key the chip kept");
			c.many(k2, 11, 20);
			T(c.many(k1, 5001, 20) + c.many(k2, 11, 20) == 0, "a replay under a key the chip kept, later");
			T(says != ZERO || c.many(k2, 5021, 5) == 5, "numbers above the old ones");
		}
		{       /* the chip refuses the new key once: the same message again puts it in */
			Chip c(says);
			c.give(k1); c.many(k1, 5001, 20);
			c.dropInstall = true; T(c.give(k2) != 0, "a refused key was called good");
			T(c.many(k1, 5001, 20) == 0, "a replay after a refused key");
			c.dropInstall = false; T(!c.give(k2) && c.has.size() == 1, "the key's second try");
			T(!honest || c.many(k2, 11, 20) == 20, "frames after the second try");
			T(c.many(k1, 5001, 20) == 0, "a replay after the second try");
		}
	}
	{       /* 200 changes, numbers from anywhere: the case that lost broadcasts */
		name = "200 changes"; Chip c(ZERO); unsigned g = 0, again = 0;
		for (int i = 0; i < 200; i++) {
			Key k = K((uint8_t)(i + 1), (uint8_t)(1 + (i & 1)), (uint64_t)(rand() % 60000));
			c.give(k); g += c.many(k, k.rsc + 1, 5); again += c.many(k, k.rsc + 1, 5);
		}
		T(g == 1000 && !again, "%u of 1000 frames, %u twice", g, again);
	}
	printf(bad ? "%d FAILED\n" : "test_groupkey: ok\n", bad);
	return bad != 0;
}
