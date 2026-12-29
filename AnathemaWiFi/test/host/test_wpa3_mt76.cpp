/*
 * WPA3 and protected management frames in the MediaTek driver (host test): Mt76Backend.cpp on kit.h, a made-up card that takes its frames
 * from the ring and answers its commands as the firmware does, and a whole access point (wpa3_ap.h). The cases: wpa3_cases.h.
 * The card is strict: before the join is through it sends only while it was given the channel, it encrypts with the key it got (none: the
 * frame is lost), wants farewells on the management queue and protected actions on a data queue, and cuts header and MIC off what it opened.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "kit.h"
#define kTokens kManyTokens            /* the driver has a kTokens of its own */
#include "wpa3_ap.h"
#undef kTokens
#include "../../src/mt76/Mt76Backend.cpp"
extern "C" bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
extern "C" bool anx_fw_need(const char *const *, unsigned) { return true; }
extern "C" { const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0; int anx_fw_pin_index(const char *) { return -1; } }
struct Mt76Rig : Mt76Backend { using Mt76Backend::Mt76Backend; bool startAnew = false; };
#define BACKEND Mt76Rig
#define CARD_ANSWERS_BLOCK_ACK        /* the firmware's own business: the driver never sees one */
#define CARD_OPENS_ALL                /* what it could not open is marked, and no use to anybody */
#define kTokens kManyTokens
#include "wpa3_cases.h"
#undef kTokens

alignas(4096) static uint8_t regs[0x200000];
static uint32_t &reg(uint32_t a) { return *(uint32_t *)(regs + B0->fixedOffset(a)); }
static uint32_t rd, mcuRd;
static uint8_t key[16], cardGtk[16], cardIgtk[16]; static bool keyed; static int gtkId, igtkId;
static uint64_t pn, onChannel; static int refuseAt; static unsigned away, unkeyed;

static void event(const void *body, uint32_t n, uint8_t eid, uint8_t seq, uint8_t option)
{
	uint8_t a[2048] = {};
	auto *h = (struct mt76_connac2_mcu_rxd *)a;
	h->seq = seq; h->eid = eid; h->option = option;
	memcpy(a + sizeof *h, body, n);
	B0->handleEvent(a, (uint32_t)sizeof *h + n);
}
static void command(const uint8_t *b, uint32_t len)
{
	const uint32_t cid = *(const uint16_t *)(b + offsetof(struct mt76_connac2_mcu_uni_txd, cid));
	const auto *u = (const struct mt76_connac2_mcu_uni_txd *)b;
	const uint8_t *d = b + sizeof *u; uint32_t n = len - (uint32_t)sizeof *u;
	const bool uni = u->option == MCU_CMD_UNI_EXT_ACK && (cid == MCU_UNI_CMD_ROC || cid == MCU_UNI_CMD_STA_REC_UPDATE || cid == MCU_UNI_CMD_BSS_INFO_UPDATE || cid == MCU_UNI_CMD_DEV_INFO_UPDATE);
	if (!uni && ((const struct mt76_connac2_mcu_txd *)b)->cid == MCU_CE_CMD_GET_TXPWR) {
		struct mt7921_txpwr_event e = {};
		e.ch = 36;
		event(&e, sizeof e, 1, u->seq, 0);
		return;
	}
	uint32_t st[2] = { cid, 0 };
	if (uni && refuseAt && !--refuseAt) st[1] = 1;
	if (uni && !st[1] && cid == MCU_UNI_CMD_ROC) {
		const auto *q = (const struct mt7921_roc_acquire *)d;
		onChannel = 0;
		if (q->tag == UNI_ROC_ACQUIRE) {
			struct { uint8_t pad[4]; struct mt7921_roc_grant_tlv g; } MT_PACKED g = {};
			g.g.tag = UNI_EVENT_ROC_GRANT; g.g.len = sizeof g.g; g.g.tokenid = q->tokenid; g.g.primarychannel = q->control_channel; g.g.max_interval = q->maxinterval;
			onChannel = kitNs + q->maxinterval * 1000000ull;
			event(&g, sizeof g, MCU_UNI_EVENT_ROC, 0, MCU_UNI_CMD_UNSOLICITED_EVENT);
		}
	}
	if (uni && !st[1] && cid == MCU_UNI_CMD_STA_REC_UPDATE) {
		const auto *h = (const struct mt76_sta_req_hdr *)d;
		uint32_t o = sizeof *h;
		for (unsigned i = 0; i < h->tlv_num && o + 4 <= n; i++) {
			const auto *t = (const struct mt76_tlv *)(d + o);
			const auto *s = (const struct mt76_sta_rec_sec *)t;
			if (t->tag == STA_REC_KEY_V2 && !s->add) {
				T(t->len == 8 + s->n_cipher * sizeof(struct mt76_sec_key), "a key command of %u bytes for %u keys", t->len, s->n_cipher);
				if (h->wlan_idx_lo == kApWcid) { memcpy(key, s->key[0].key, 16); keyed = true; pn = 0; }
				else { memcpy(cardGtk, s->key[0].key, 16); gtkId = s->key[0].key_id; if (s->n_cipher == 2) {
					T(s->key[1].cipher_id == 10 && s->key[1].key_len == 16, "cipher %u for management frames", s->key[1].cipher_id); memcpy(cardIgtk, s->key[1].key, 16); igtkId = 1; } else igtkId = 0; }
			}
			if (!t->len) break;
			o += t->len;
		}
	}
	event(st, sizeof st, 1, u->seq, 0);
}
static void take()
{
	struct Out { Bytes f; };
	std::vector<Bytes> out;
	for (; rd != B0->txCpu; rd = (rd + 1) % kTxRingSize) {
		const MtDesc *d = (const MtDesc *)B0->txDesc.va + rd;
		const uint8_t *p = kitDma(d->buf0, kTokenBuf);
		uint32_t t0_, t1_, t3_; memcpy(&t0_, p, 4); memcpy(&t1_, p + 4, 4); memcpy(&t3_, p + 12, 4);
		const auto *x = (const struct mt76_connac_hw_txp *)(p + MT_TXD_SIZE);
		const uint8_t *f = p + MT_TXD_SIZE + sizeof *x;
		Bytes w((const char *)f, MT_GET(MT_TXD0_TX_BYTES, t0_) - MT_TXD_SIZE);
		const unsigned q = MT_GET(MT_TXD0_Q_IDX, t0_);
		const bool mgmt = !(f[0] & 0x0c), action = mgmt && f[0] == 0xd0, prot = t3_ & MT_TXD3_PROTECT_FRAME;
		T(!mgmt || (action ? q < 4 : q == MT_LMAC_ALTX0), "a management frame %02x on queue %u", f[0], q);
		T(prot == !!(f[1] & 0x40), "protected in one place only");
		struct { struct mt76_connac_tx_free r; uint32_t id; } MT_PACKED r = {};
		r.r.ctrl = 1; r.id = (uint32_t)(x->msdu_id[0] & 0x7fff) << 16;
		B0->handleTxFree((const uint8_t *)&r, sizeof r);
		if (B0->linkState != kLinkUp && kitNs >= onChannel) { away++; continue; }
		if (f[0] == 0x48) continue;                             /* a null frame */
		if (prot && !keyed) { unkeyed++; continue; }
		if (prot && mgmt) {
			const size_t n = w.size();
			w.resize(n + ANX_CCMP_MORE);
			w[1] &= ~0x40;                                  /* the helper wants to set it itself */
			T(anx_ccmp_mgmt_seal(key, ++pn, (uint8_t *)&w[0], n) == n + ANX_CCMP_MORE, "the card cannot seal %02x", f[0]);
		}
		out.push_back(w);
	}
	reg(MT_TX_RING(MT7921_TXQ_BAND0) + 12) = rd;
	for (unsigned n = 0; n < 4; n++) reg(MT_PLE_AC_QEMPTY(n)) = ~0u;
	for (auto &w : out) AP.heard(w, false);
}
static void rigBeacon();
static void tick()
{
	static bool busy;
	if (busy) return;
	busy = true;
	take();
	while (mcuRd != B0->mcuCpu) {
		const MtDesc *d = (const MtDesc *)B0->mcuDesc.va + mcuRd;
		const uint32_t n = MT_GET(MT_DMA_CTL_SD_LEN0, d->ctrl);
		Bytes c((const char *)kitDma(d->buf0, n), n);
		mcuRd = (mcuRd + 1) % kMcuRingSize;
		reg(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12) = mcuRd;
		command((const uint8_t *)c.data(), n);
	}
	AP.tick();
	if (B0->scanning) { rigBeacon(); B0->post(EV_SCAN_DONE); }
	busy = false;
}
/* a frame of the access point as the chip hands it over */
static void hears(const Bytes &air, bool dec)
{
	Bytes f = air; uint8_t p[24 + 16 + 1024] = {};
	uint32_t d1 = MT_RXD1_NORMAL_GROUP_1 | MT_PREP(MT_RXD1_NORMAL_WLAN_IDX, kApWcid);
	const bool sealed = f.size() > 1 && (f[1] & 0x40);
	if (sealed) {
		d1 |= MT_PREP(MT_RXD1_NORMAL_SEC_MODE, 4);
		if (f.size() >= 32) {
			d1 |= MT_PREP(MT_RXD1_NORMAL_KEY_ID, (uint8_t)f[27] >> 6);
			for (int i = 0; i < 6; i++) p[24 + i] = (uint8_t)f[24 + (i < 2 ? i : i + 2)];
		}
		if (!dec) d1 |= MT_RXD1_NORMAL_CM;
		else { if (f.size() >= 32) f.erase(24, 8); f.resize(f.size() >= 32 ? f.size() - 8 : 24); }
	}
	memcpy(p + 4, &d1, 4);
	d1 = MT_PREP(MT_RXD3_NORMAL_CH_FREQ, 36); memcpy(p + 12, &d1, 4);
	T(f.size() <= 1024, "too long for the rig");
	memcpy(p + 40, f.data(), f.size());
	/* its own piece of memory: a look past its end shows */
	uint8_t *e = (uint8_t *)malloc(40 + f.size()); memcpy(e, p, 40 + f.size());
	B0->handleFrame(e, (uint32_t)(40 + f.size()));
	free(e);
}
static Bytes beacon() { return Bytes(8, 0) + B({ 100, 0, 0x11, 0 }) + B({ 0, 3, 'n', 'e', 't' }) + AP.ies + AP.rsn() + AP.xe; }
static void rigBeacon() { AP.clear(0x80, beacon(), kAll); }
static void rigNetwork() { B0->scanning = true; rigBeacon(); B0->scanning = false; }
static int rigRefuse(int k) { int was = refuseAt; refuseAt = k; return was; }
static uint64_t rigDropped() { return B0->stats.rxDropped + B0->stats.rxErrors; }
static void rigNew()
{
	if (!B0) {
		auto *pci = new IOPCIDevice;
		B0 = new Mt76Rig((IOService *)pci, pci, &CL, 0x7961);
		B0->wl = IOWorkLoop::workLoop();
		B0->regs = regs;
		B0->mcuLock = IOLockAlloc(); B0->evLock = IOLockAlloc();
		B0->txLock = IOSimpleLockAlloc(); B0->pnLock = IOSimpleLockAlloc(); B0->remapLock = IOSimpleLockAlloc();
		KIT_CHECK(B0->allocRings(), "no rings");
		B0->resetRings();
		memcpy(B0->mac, "\x02\x11\x22\x33\x44\x55", 6);
		memcpy(AP.us, B0->mac, 6); memcpy(AP.mac, "\2\0\0\0\0\1", 6);
		AP.ies = B({ 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c });
		AP.now = nowMs; AP.to = hears;
		kitOnSleep = tick;
	}
	leave();
	for (int i = 0; i < 5; i++) IOSleep(1);
	B0->up = B0->dmaOn = true; B0->txOff = false; B0->events = 0;
	for (auto &b : B0->bss) b.valid = false;
	refuseAt = 0; onChannel = 0; keyed = false;
}

/* what only this driver can get wrong */
static void own()
{
	/* an open farewell counts without protection, but only our access point's */
	begin("WPA2, farewells of others", false, kPlain, 0, 2); T(go() == kWiFiOK, "%s", kitLastLog);
	for (int at : { 10, 16 }) { Bytes f = AP.frame(0xc0, kBye7); f[at] ^= 1; AP.to(f, false); run(100); lives(at == 10 ? "another sender" : "another network"); }
	AP.clear(0xc0, kBye7); run(100); T(!joined() && CL.reason == 7, "its own: reason %d", CL.reason); clean();
	/* data under the same key runs ahead: the farewells have a counter of their own */
	begin("its counters", false); T(go() == kWiFiOK, "%s", kitLastLog);
	for (int tid = 0; tid < 16; tid++) T(anx_ccmp_replay_check(&B0->rxPtk, tid, 100000), "data number 100000");
	AP.ours(0xc0, kBye7); run(100); T(!joined(), "a real farewell after much data");
	T(!B0->pmf.on && !B0->pmf.keyed, "protection is still on without a link"); clean();
	/* sealed is what the standard calls robust, and nothing else */
	begin("what is sealed", false); T(go() == kWiFiOK, "%s", kitLastLog);
	const Bytes auth = B({ 0, 0, 1, 0, 0, 0 }); unsigned n = AP.count(0xb0);
	B0->sendMgmt(0xb0, (const uint8_t *)auth.data(), 6); run(20);
	T(AP.count(0xb0) == n + 1 && !AP.last(0xb0)->marked, "an authentication is sealed"); leave(); clean();
}

int main()
{
	kitQuiet = !getenv("LOUD");
	own();
	allWpa3();
	T(!away && !unkeyed, "%u frames after the channel was gone, %u to be protected without a key", away, unkeyed);
	printf(bad ? "test_wpa3_mt76: %d FAILED\n" : "test_wpa3_mt76: ok\n", bad);
	fflush(stdout); _exit(bad != 0);
}
