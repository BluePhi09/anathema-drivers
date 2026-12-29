/*
 * The group key changes (host test, the MediaTek driver's own source on kit.h). The chip here keeps a group key until it is
 * told to let go or gets another of the same number, decrypts whatever is under one of them, and says of the key number the
 * truth, always 0, or something wrong, or changes its mind. Whatever it says: no frame is taken twice (each carries its key
 * and number, wifiRxPacket keeps the list), and unless it names a wrong key the new key's frames come in at once, though
 * their numbers begin below those of the old one. A chip that tells the truth never loses its key while connected. No frame
 * at or below its own key's start is taken, whatever the chip calls it.
 * RUNS=first,number: other runs of the random part than 0,400.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <functional>
#include <set>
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
	bool refuse = false, busy = false, dropInstall = false, late = false;    /* late: decrypted before its key went */
	std::set<std::pair<uint8_t, uint64_t>> taken;   /* (key, number) of every frame handed up */
	unsigned twice = 0;
	unsigned handed = 0, installs = 0, removes = 0, ring = 0;
	uint16_t seq = 1;
	uint64_t restUntil = 0;
	std::function<void()> atRemove, afterRemove, atInstall;

	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *p, size_t n) override
	{
		uint64_t pn; KIT_CHECK(n >= 14 + 20, "a short frame");
		memcpy(&pn, p + 15, 8);
		handed++;
		if (!taken.insert({ p[14], pn }).second) twice++;
	}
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
			const uint8_t *c = b->mcuBufs.va((cpu + kMcuRingSize - 1) % kMcuRingSize);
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
		if (atInstall) atInstall();             /* under the older keys: on the ring before the answer */
		for (size_t i = has.size(); i--;) if (has[i].idx == k.idx || !memcmp(has[i].k, k.k, 16)) has.erase(has.begin() + (long)i);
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
		if (late && !open) { open = true; num = key->idx; }
		if (!open) return 0;                    /* no key for it: not our business here */
		uint32_t i = ring++ % b->rx[1].n;
		uint8_t *p = b->rx[1].bufs.va(i);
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
		f[34] = key ? key->k[0] : 0; memcpy(f + 35, &pn, 8);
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
static bool says_low(const Key &k, uint64_t pn) { return pn <= k.rsc; }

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
			T(c.many(k1, 5001, 20) == 0, "a replay of the old key after the change");
			unsigned late = c.many(k1, 6000, 5);    /* the access point still used it; one that names its key has it still */
			T(late == (says == TRUTH || says == ONE ? 5 : 0), "%u late frames of the old key", late);
			T(c.many(k1, 6000, 5) == 0, "a replay of the old key's late frames");
			unsigned g = c.many(k2, 11, 20);
			T(honest ? g == 20 : g == 0, "%u of 20 frames under the second key", g);
			T(c.many(k2, 11, 20) + c.air(&k2, 10) == 0, "a replay under the second key");
			T(c.many(k1, 5001, 20) == 0, "a replay of the old key once the new one is in use");
			T(c.air(nullptr, 101) == 0 && c.air(nullptr, 102) == 1 && c.air(nullptr, 102) == 0, "frames to us alone after a change");
			/* two at once */
			T(!c.give(k3) && !c.give(k4), "two changes at once");
			T(c.many(k1, 5001, 20) + c.many(k2, 11, 20) == 0, "frames of two keys that are gone");
			T(c.many(k3, 1, 20) == 0 && c.many(k3, 1, 20) == 0, "frames of the key between");
			g = c.many(k4, 8, 20);
			T(honest ? g == 20 : says == ONE || g == 0, "%u of 20 frames after two changes", g);
			T(c.removes == (says == TRUTH ? 1 : says == ONE ? 2 : 3), "the old key was taken out %u times", c.removes);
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
			c.atInstall = c.atRemove = [&] { c.air(&k1, 5006, false); c.air(&k1, 5007, false); };
			c.afterRemove = [&] { c.air(&k1, 5008, false); };
			if (says == TRUTH || says == ONE) c.afterRemove = nullptr, c.air(&k1, 5005, false), c.air(&k1, 5008, false);
			else c.atInstall = nullptr;
			unsigned before = c.handed;
			T(!c.give(k2) && c.has.size() == (says == TRUTH || says == ONE ? 2 : 1), "%zu keys in the chip", c.has.size());
			if (says == TRUTH || says == ONE) c.handed += 2;        /* 5006 and 5007 came behind 5008 */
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
			c.dropInstall = false; T(!c.give(k2) && c.has.size() == 1 && c.removes, "the key's second try");
			T(!honest || c.many(k2, 11, 20) == 20, "frames after the second try");
			T(c.many(k1, 5001, 20) == 0, "a replay after the second try");
		}
	}
	{       /* a key of a number that was used before: until the chip has the new one it decrypts with the old one */
		name = "an older key of the same number"; Chip c(TRUTH);
		const Key k1 = K(1, 1, 5000), k2 = K(2, 2, 10), k3 = K(3, 1, 0);
		c.give(k1); c.many(k1, 5001, 5); c.give(k2); c.many(k2, 11, 5);
		c.atInstall = [&] { c.air(&k1, 5001); c.air(&k1, 5002, false); };
		unsigned before = c.handed;
		T(!c.give(k3) && c.handed == before && !c.removes, "%u old frames taken while the new key went in", c.handed - before);
		T(c.many(k3, 1, 20) == 20 && c.many(k3, 1, 20) == 0, "the new key's frames");
		T(c.many(k2, 11, 5) == 0 && c.many(k2, 16, 5) == 5, "the last key's frames");
		c.atInstall = nullptr;
		Key moved = K(3, 3, 0);                 /* the same key under another number: its numbers stay */
		T(!c.give(moved) && c.removes == 1 && c.many(moved, 1, 20) == 0 && c.many(moved, 21, 5) == 5, "the same key moved");
		const Key k5 = K(5, 3, 2);              /* another key under the same number: nothing would tell them apart */
		T(!c.give(k5) && c.removes == 2 && c.many(moved, 1, 25) == 0 && c.many(k5, 3, 5) == 5, "another key, the same number");
	}
	{       /* right after the chip took the new key: an old one's last frame, and a new one's first before its number is open */
		name = "around the change"; Chip d(TRUTH);
		const Key k1 = K(1, 1, 5000), k2 = K(2, 2, 10), k3 = K(3, 1, 0);
		d.give(k1); d.many(k1, 5001, 5); d.give(k2); d.many(k2, 11, 5);
		d.atInstall = [&] { d.restUntil = kitNs + 3000000ull; d.afterRemove = [&] { d.late = true; d.air(&k1, 5002); d.late = false; d.air(&k3, 9000); }; };
		T(!d.give(k3) && !d.afterRemove && !d.removes, "the third key");
		d.atInstall = nullptr;
		d.air(&k3, 9000); d.air(&k3, 9000);
		T(!d.twice, "%u frames taken twice around the change", d.twice);
	}
	{       /* no frame seen yet: not known what the chip does */
		name = "nothing seen"; Chip c(TRUTH);
		c.give(K(1, 1, 5000)); c.give(K(2, 2, 10));
		T(c.removes == 1 && c.has.size() == 1 && c.many(K(2, 2, 10), 11, 5) == 5, "the second key");
		T(!c.give(K(3, 1, 3)) && c.removes == 1, "it named the key meanwhile");
		T(c.air(&c.has.back(), 1) == 0, "a frame below the start");
		T(!c.give(K(4, 2, 9)) && c.removes == 2, "a refused frame is no word of the chip");
	}
	for (bool soon : { false, true }) {     /* a chip that calls every key 1 is taken at its word until the second key: a frame of that one below its start */
		name = "always 1, a start above the old numbers"; Chip c(ONE);
		const Key k1 = K(1, 1, 20), k2 = K(2, 2, 300);
		c.give(k1); T(c.many(k1, 21, 5) == 5, "the first key's frames");
		if (soon) c.atInstall = [&] { c.restUntil = 0; c.afterRemove = [&] { c.air(&k2, 90); c.air(&k2, 300); }; };       /* before the driver goes on */
		T(!c.give(k2) && !c.afterRemove && !c.removes, "the second key");
		T(!c.taken.count({ 2, 90 }) && !c.taken.count({ 2, 300 }), "a frame below the start while the key went in");
		T(c.many(k2, 91, 210) == 0, "frames below the start");
		T(c.many(k2, 301, 20) == 20 && c.many(k2, 280, 41) == 0, "the second key's frames");
		c.atInstall = nullptr;
		T(!c.give(K(3, 1, 0)) && c.removes == 1 && c.many(K(3, 1, 0), 1, 5) == 5, "the third key");
	}
	{       /* the same start, and the truth: as soon as the chip has named the new key, all that is left of the old one is good */
		name = "the truth, a start above the old numbers"; Chip c(TRUTH);
		const Key k1 = K(1, 1, 20), k2 = K(2, 2, 300);
		c.give(k1); c.many(k1, 21, 5); c.give(k2);
		T(c.many(k2, 290, 11) == 0 && c.many(k2, 301, 5) == 5, "the new key's frames");
		T(c.many(k1, 21, 5) == 0 && c.many(k1, 26, 5) == 5, "the old key's");
	}
	/* A chip that changes its mind. (One that has named two keys rightly and then gives one the other's number can't be found
	 * out by anybody; not claimed.) */
	for (Says then : { ZERO, OTHER }) {
		name = saysName[then]; const Key k2 = K(1, 2, 5000), k1 = K(2, 1, 10), k3 = K(3, 3, 20), k4 = K(4, 1, 5);
		{       /* before the change, by one frame, in either order */
			for (int first = 0; first < 2; first++) {
				Chip c(first ? then : TRUTH);
				c.give(k2); c.air(&k2, 5001); c.says = first ? TRUTH : then; c.air(&k2, 5002); c.says = TRUTH; c.many(k2, 5003, 5);
				T(!c.give(k1) && c.removes == 1 && c.has.size() == 1, "one other word before the change (%d)", first);
				T(c.many(k1, 11, 5) == 5 && !c.twice, "the new key's frames");
				T(!c.give(k3) && c.removes == 2, "forgotten at the next change");
			}
		}
		{       /* after it: both keys are in the chip, only a number would tell their frames apart */
			Chip c(TRUTH);
			c.give(k2); c.many(k2, 5001, 5); c.give(k1); c.many(k1, 11, 5);
			T(!c.removes && c.has.size() == 2, "%zu keys in the chip", c.has.size());
			c.says = then;
			c.many(k2, 5001, 5); c.many(k1, 11, 5); c.many(k1, 16, 5); c.many(k2, 5001, 5);
			T(!c.twice, "%u frames taken twice", c.twice);
			if (then == ZERO) T(c.many(k1, 6000, 5) + c.many(k2, 6000, 5) == 0, "frames of nobody knows which key");
			c.give(k3); T(c.removes == 1 && c.has.size() == 1, "the next change");
			c.says = ZERO; T(c.many(k3, 21, 20) == 20 && c.many(k3, 21, 20) + c.many(k1, 11, 9) + c.many(k2, 5001, 5) == 0, "frames after it");
			c.give(k4); T(c.removes == 2 && c.many(k4, 6, 20) == 20 && !c.twice, "the change after that");
		}
	}
	for (Says first : { ZERO, TRUTH }) {    /* what a chip said holds until the next join (here one whose access point is silent) */
		name = first == ZERO ? "a new join after a chip that said 0" : "a new join after a chip that named its key"; Chip c(first);
		const Key k0 = K(9, 3, 0), k1 = K(1, 1, 5000), k2 = K(2, 2, 10), k3 = K(3, 1, 3), k4 = K(4, 2, 4), k5 = K(5, 3, 8);
		c.give(k0); c.many(k0, 1, 5); c.give(k1); c.many(k1, 5001, 5); c.give(k2); c.many(k2, 11, 5);
		T(c.removes == (first == ZERO ? 2 : 0), "the changes before");
		WiFiJoinParams p = {}; p.security = kWiFiSecOpen; p.ssidLen = 1; p.ssid[0] = 'x';
		c.b->bss[0] = c.b->cur; c.b->bss[0].valid = true; c.b->bss[0].r.ssidLen = 1; c.b->bss[0].r.ssid[0] = 'x'; c.b->bss[0].seenAt = nowMs();
		c.b->linkState = kLinkDown;
		auto kept = c.has;
		T(c.b->doJoin(p) != 0, "a join without an access point");
		c.b->up = c.b->staAdded = c.b->bssSet = c.b->keysSet = c.b->assocDone = true; c.b->linkState = kLinkUp;
		memcpy(c.b->cur.r.bssid, ap, 6);
		c.has = kept;                           /* a chip that has not forgotten them */
		T(c.many(k2, 11, 5) + c.many(k2, 30, 5) + c.many(k1, 6000, 5) == 0, "frames of the last network's keys");
		c.has.clear(); c.removes = 0; c.says = first == ZERO ? TRUTH : ZERO;
		c.give(k3); T(!c.removes && c.many(k3, 4, 5) == 5, "the first key after the join");
		c.give(k4); T(c.removes == (first == TRUTH) && c.many(k4, 5, 5) == 5, "the second key after the join");
		if (first == TRUTH) continue;
		c.says = OTHER; T(c.many(k4, 10, 5) == 0, "a number no key has had since the join");
		c.says = TRUTH; c.many(k4, 15, 5); c.give(k5); T(c.removes == 1, "it was not noticed");
	}
	unsigned beside = 0, out = 0, last = 0, first = 0, number = 400;
	if (getenv("RUNS")) sscanf(getenv("RUNS"), "%u,%u", &first, &number);
	for (unsigned run = first; run < first + number; run++) {      /* anything, in any order */
		name = "at random"; srand(run);
		bool steady = run % 5 == 0;             /* tells the truth all the time; or always 0, always 1, the wrong one; or truth and 0 in turn */
		Chip c(run % 5 < 4 ? (Says)(run % 5) : TRUTH);
		std::vector<Key> ks; std::vector<uint64_t> top;
		for (int i = 0; i < 120; i++) {
			int w = rand() % 10;
			if (ks.empty() || !w) {
				Key k = K((uint8_t)(ks.size() + 1), (uint8_t)(1 + rand() % 3), (uint64_t)(rand() % 300));
				if (!ks.empty() && rand() % 5 == 0) { k = ks.back(); if (rand() % 2 && !steady) k.idx = (uint8_t)(1 + rand() % 3); ks.back() = k; }
				else ks.push_back(k), top.push_back(k.rsc);
				c.refuse = rand() % 8 == 0 && !steady; c.dropInstall = rand() % 8 == 0 && !steady;
				auto old = [&] { size_t j = (size_t)rand() % ks.size(); c.air(&ks[j], steady ? top[j] : ks[j].rsc + 1 + (uint64_t)(rand() % 40), false); };
				c.atInstall = c.atRemove = old;
				unsigned was = c.removes; c.give(k); out += c.removes - was; beside += c.removes == was && c.has.size() > 1;
			} else if (w < 5) {                     /* the newest key's next frame */
				unsigned g = c.air(&ks.back(), ++top.back());
				if (steady) T(g == 1, "run %u: a new frame was refused", run);
				size_t o = ks.size() - 2;       /* and one the key before it still had on its way */
				if (steady && ks.size() > 1 && c.has.size() > 1 && c.has[c.has.size() - 2].k[0] == ks[o].k[0]) {
					T(c.air(&ks[o], ++top[o]) == 1, "run %u: a last frame of the old key was refused", run);
					last++;
				}
			} else if (w < 9) {                     /* any number under any key */
				size_t j = (size_t)rand() % ks.size();
				uint64_t pn = (uint64_t)rand() % (steady ? top[j] + 1 : 400);
				c.air(&ks[j], pn);              /* (reads what else lay on the ring, too) */
			} else if (run % 5 == 4) c.says = rand() % 2 ? TRUTH : ZERO;
		}
		T(!c.twice, "run %u: %u frames taken twice", run, c.twice);
		for (auto &x : c.taken) T(!says_low(ks[x.first - 1u], x.second), "run %u: number %llu of key %u taken, its start is %llu", run,
		    (unsigned long long)x.second, x.first, (unsigned long long)ks[x.first - 1u].rsc);
	}
	name = "at random"; T(number < 400 || (beside > 300 && out > 300 && last > 300), "%u keys put in beside the old one, %u with that one taken out, %u last frames", beside, out, last);
	if (getenv("LOUD")) printf("%u keys beside the old one, %u without it\n", beside, out);
	for (Says says : { ZERO, TRUTH }) {     /* 200 changes, numbers from anywhere: the case that lost broadcasts */
		name = "200 changes"; Chip c(says); unsigned g = 0, again = 0;
		for (int i = 0; i < 200; i++) {
			Key k = K((uint8_t)(i + 1), (uint8_t)(1 + (i & 1)), (uint64_t)(rand() % 60000));
			c.give(k); g += c.many(k, k.rsc + 1, 5); again += c.many(k, k.rsc + 1, 5);
		}
		T(g == 1000 && !again, "%u of 1000 frames, %u twice", g, again);
		T(c.removes == (says == TRUTH ? 0 : 199), "the key was taken out %u times", c.removes);
	}
	printf(bad ? "%d FAILED\n" : "test_groupkey: ok\n", bad);
	return bad != 0;
}
