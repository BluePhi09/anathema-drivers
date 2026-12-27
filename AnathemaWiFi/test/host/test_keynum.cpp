/*
 * Which key a received frame was under (one maker per build: -DINTEL, -DMEDIATEK, -DQUALCOMM; each driver's own source on
 * kit.h, Realtek's is in test/rtw89): a frame to us alone counts only under the pairwise key, number 0. One under a group key
 * is dropped before its packet number is remembered, group frames and pairwise ones go on as before.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#if defined(INTEL)
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
typedef IwlBackend B;
#elif defined(MEDIATEK)
#include "../../src/mt76/Mt76Backend.cpp"
typedef Mt76Backend B;
alignas(4096) static uint8_t regs[0x200000];
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; } bool anx_fw_need(const char *const *, unsigned) { return true; }
const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0;
const struct anx_fw_pin anx_fw_pins[1] = {}; int anx_fw_pin_index(const char *) { return -1; }
}
#else
#define main lost_main
#include "test_lost_qwx.cpp"
#undef main
typedef QwxBackend B;
extern "C" {
int qwx_card_scan(qwx_softc *, const uint8_t *, uint8_t, const uint8_t *, int, int) { return 1; } void qwx_card_reg_update(qwx_softc *) {}
int qwx_card_switch(qwx_softc *, uint8_t) { return 1; } int qwx_card_bss(qwx_softc *, const qwx_bss_params *) { return 1; } void qwx_card_dead(qwx_softc *) {}
int qwx_card_auth(qwx_softc *, const qwx_join *) { return 1; } int qwx_card_assoc(qwx_softc *) { return 1; } int qwx_card_run(qwx_softc *, uint16_t) { return 1; }
int qwx_card_channel_ok(qwx_softc *, uint8_t) { return 0; }
}
#endif

static unsigned handed;
struct Host : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override { handed++; }
	void wifiFatalError(int) override {}
};

static const uint8_t ap[6] = { 0x0a, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa }, me[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t other[6] = { 2, 9, 9, 9, 9, 9 }, all[6] = { 255, 255, 255, 255, 255, 255 };
static int bad2;
static uint16_t seq = 1;
#define T(c, ...) do { if (!(c)) { bad2++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)

/* a frame the chip says it decrypted, TID 0, under key number KEY. HOW: another way through the driver, 0 is the usual one */
static unsigned rx(B *b, const uint8_t *to, unsigned key, uint64_t pn, int how = 0)
{
	uint8_t f[26 + 8 + 8 + 20] = { 0x88, 0x42 }, iv[8] = { (uint8_t)pn, (uint8_t)(pn >> 8), 0, (uint8_t)(0x20 | key << 6),
	    (uint8_t)(pn >> 16), (uint8_t)(pn >> 24), (uint8_t)(pn >> 32), (uint8_t)(pn >> 40) };
	static const uint8_t llc[8] = { 0xaa, 0xaa, 3, 0, 0, 0, 8, 0 };
	unsigned before = handed, n = 26;
	memcpy(f + 4, to, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, other, 6);
	f[22] = (uint8_t)(seq << 4); f[23] = (uint8_t)(seq >> 4); seq++;
#if defined(INTEL)
	memcpy(f + n, iv, 8); n += 8;
#endif
	memcpy(f + n, llc, 8); n += 8 + 20;
#if defined(INTEL)
	b->handleData(f, n, IWL_RX_MPDU_STATUS_DECRYPTED | IWL_RX_MPDU_STATUS_MIC_OK);
#elif defined(MEDIATEK)
	if (how) {                              /* the chip made an Ethernet frame of it */
		uint8_t e[14 + 20] = {};
		memcpy(e, to, 6); memcpy(e + 6, other, 6); e[12] = 8;
		b->deliver(e, sizeof e, to[0] & 1, 0, true, true, (int)key, pn, true);
	} else {
		b->handleData(f, n, true, (int)key, pn, true);
	}
#else
	f[1] &= (uint8_t)~0x40;                 /* qwx.c takes the bit away with the CCMP header */
	b->handleData(f, n, kRxiHwDecrypted, iv);
#endif
	return handed - before;
}

/* the access point gives group key KEY; MediaTek's driver takes group frames only under a key it was given */
static void give(B *b, uint8_t key)
{
#if defined(MEDIATEK)
	static uint8_t n;
	uint8_t k[16]; bool beside = false;
	memset(k, ++n, sizeof k);
	T(b->startGroupKey(key, k, nullptr, &beside), "group key %u was not new", key);
	if (beside)
		b->openGroupKey(key, k, nullptr, true);	/* as installKey does once the chip has taken it */
	else
		b->gtkIn = true;
#endif
}

#ifndef KEYNUM_ONLY_PARTS                       /* test_secrets.cpp has its own */
int main()
{
	static Host host;
	kitQuiet = true;
#if defined(INTEL)
	IOPCIDevice *pci = fakePci(kCards[1]);
	B *b = (B *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &host);
	KIT_CHECK(b, "no backend: %s", kitLastLog);
	const int ways = 1;
#elif defined(MEDIATEK)
	IOPCIDevice *pci = new IOPCIDevice;
	B *b = new B((IOService *)pci, pci, &host, 0x7961);
	b->regs = regs;
	b->wl = IOWorkLoop::workLoop();
	b->pnLock = IOSimpleLockAlloc(); b->txLock = IOSimpleLockAlloc(); b->remapLock = IOSimpleLockAlloc();
	b->mcuLock = IOLockAlloc(); b->evLock = IOLockAlloc();
	KIT_CHECK(b->allocRings(), "no rings");
	b->resetRings();
	const int ways = 2;
#else
	IOPCIDevice *pci = new IOPCIDevice;
	B *b = new B((IOService *)pci, pci, &host);
	const int ways = 1;
	b->evLock = IOLockAlloc();
#endif
	memcpy(b->mac, me, 6);
	memcpy(b->cur.r.bssid, ap, 6);
	b->linkState = kLinkUp;
	b->keysSet = b->assocDone = true;
	for (int way = 0; way < ways; way++) {
		uint64_t base = 1000 * (way + 1);
		anx_ccmp_replay_reset(&b->rxPtk, 0);           /* each way for itself */
		T(rx(b, me, 0, base, way) == 1, "way %d: a pairwise frame", way);
#if defined(MEDIATEK)
		if (!way)
			T(rx(b, all, 1, base, way) == 0, "a group frame before there was a group key");
#endif
		give(b, 1);
		T(rx(b, all, 1, base, way) == 1, "way %d: a group frame", way);
		for (unsigned key = 1; key < 4; key++)
			T(rx(b, me, key, 0x7fffffffff00ull + key, way) == 0, "way %d: a frame to us alone under group key %u was handed on", way, key);
		unsigned good = 0;
		for (int i = 1; i <= 20; i++)
			good += rx(b, me, 0, base + i, way);
		T(good == 20, "way %d: %u of 20 pairwise frames came in afterwards", way, good);
		good = 0;
		give(b, 2);
		for (int i = 1; i <= 20; i++)
			good += rx(b, all, 1, base + i, way) + rx(b, all, 2, base + i, way);
		T(good == 40, "way %d: %u of 40 group frames, under the old and the new key", way, good);
		T(rx(b, me, 0, base + 20, way) == 0 && rx(b, all, 1, base + 20, way) == 0, "way %d: a replay was handed on", way);
	}
	/* one frame whose number was damaged, far too high: all after it are refused, for ever. Said once after 5 s, never before, and one good
	 * frame in between starts the count anew. Pairwise and group alike */
	for (int group = 0; group < 2; group++) {
		const uint8_t *to = group ? all : me;
		unsigned key = group ? 2 : 0, taken = 0, said = 0, early = 0;
		uint64_t pn = 100000 * (group + 1);
		auto second = [&](unsigned frames) {
			b->row.at -= 1000; b->events = 0;
			for (unsigned i = 0; i < frames; i++) taken += rx(b, to, key, pn++);
			return !!(b->events & EV_NUMBERS);
		};
		anx_replay_row_anew(&b->row); b->row.wait = 0;
		for (int i = 0; i < 10; i++) said += second(20);
		T(taken == 200 && !said, "group %d: %u of 200 frames, said %u times", group, taken, said);
		T(rx(b, to, key, pn | 1ull << 40) == 1, "group %d: the damaged one", group);
		taken = 0;
		for (int i = 0; i < 4; i++) early += second(20);
		for (int i = 0; i < 5; i++) said += second(20);
		T(!taken && !early && said == 1, "group %d: after a damaged number %u taken, said %u times too early, %u times then", group, taken, early, said);
		/* recorded frames, sent again on a quiet link, are refused and bring no new link about */
		anx_ccmp_replay_reset(group ? &b->rxGtk[key] : &b->rxPtk, 0);
		anx_replay_row_anew(&b->row); b->row.wait = 0;
		for (pn = 5000; pn < 5400;) second(20);
		taken = said = 0;
		for (int i = 0; i < 40; i++) { pn = 5000 + 20 * (i % 20); said += second(20); }
		T(!taken && !said, "group %d: %u recorded frames taken, a new link said %u times", group, taken, said);
	}
#if defined(MEDIATEK)
	/* last: after such a number the driver doesn't believe this chip's numbers until the next join */
	T(rx(b, all, 3, 5000) == 0, "a group frame under a key nobody gave was handed on");
#endif
	printf("test_keynum: %d failed\n", bad2);
	return bad2 != 0;
}
#endif
