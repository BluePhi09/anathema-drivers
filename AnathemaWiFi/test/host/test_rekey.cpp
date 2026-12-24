/*
 * The pairwise key changes, and the link ends, while macOS sends without a pause (host test, the Intel driver's own source on
 * kit.h). The card here is strict: it looks at every data frame when it takes it from the queue, and counts those of
 * the wrong kind and those that come at the wrong moment.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <vector>
#define anx_wpa_input testWpaInput                      /* the handshake says what the test wants */
#define anx_wpa_wants_snonce testWpaWants
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#ifdef OLD_DRIVER                                       /* a driver from before send(): shows what this test finds in it */
#define SEND tx
#else
#define SEND send
#endif

static int bad, wpaSays;
int testWpaInput(struct anx_wpa *w, const uint8_t *, size_t, uint8_t *out, size_t *n)
{
	if (wpaSays & ANX_WPA_EV_INSTALL_PTK)
		for (unsigned i = 0; i < 16; i++) w->ptk[32 + i] = (uint8_t)rand();
	memset(out, 0x11, 99); *n = 99;
	return wpaSays;
}
int testWpaWants(const struct anx_wpa *, const uint8_t *, size_t) { return 0; }

struct Q { int id; uint32_t from, to; uint8_t *buf; };
struct Sending {
	static Sending *it;
	FakeClient cl;
	IwlBackend *b;
	const FakeCard &fc;
	bool key = true, busy = false, stuck = false, refuseKey = false, load = true, orphans = false;   /* orphans: the key went while the card kept frames */
	unsigned long offered = 0, taken = 0, clear = 0, keyless = 0, eapol = 0;

	explicit Sending(const FakeCard &c) : fc(c)
	{
		IOPCIDevice *pci = fakePci(c);
		it = this;
		b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		KIT_CHECK(b, "no backend: %s", kitLastLog);
		kitOnSleep = [] { it->tick(); };
		memcpy(b->mac, "\x02\x11\x22\x33\x44\x55", 6);
		b->transInit();
		joined();
	}
	~Sending() { kitOnSleep = nullptr; delete b; }
	bool gen1() const { return fc.device == 0x2526; }
	void joined()
	{
		memcpy(b->cur.r.bssid, "\x0a\xaa\xaa\xaa\xaa\xaa", 6);
		b->cur.r.channel = 6;
		b->up = b->staAdded = b->macAdded = b->macAssoc = b->keysSet = true;
		b->fwDead = false;
#ifdef HT
		b->qosOn = !gen1();
		b->txq[0].id = 1; b->txq[1].id = 2;
		if (gen1()) b->dataQueue = 0;
#else
		if (!b->dataBuf.va)
			KIT_CHECK(b->allocDma(b->dataTfd, kDataQueueSize * sizeof(iwl_tfh_tfd)) && b->allocDma(b->dataBc, 4096) &&
			    b->allocDma(b->dataBuf, (size_t)kDataQueueSize * kTxBufSize), "no rings");
		b->dataQueue = 1;
#endif
		b->txClosed = false;
		key = true;
		b->setLink(kLinkUp, 0);
	}
	/* what waits for the card */
	std::vector<Q> queues()
	{
#ifdef HT
		if (!gen1()) {
			std::vector<Q> v;
			for (TxQueue &q : b->txq) if (q.id >= 0) v.push_back({ q.id, q.read, q.write & (kDataQueueSize - 1), q.buf.va });
			return v;
		}
#endif
		return { { b->dataQueue, b->dataRead, b->dataWrite & (kDataQueueSize - 1), b->dataBuf.va } };
	}
	void look(const uint8_t *c)
	{
		const uint8_t *f; bool encrypt;
		if (gen1()) {
			const iwl_tx_cmd_v6 *t = (const iwl_tx_cmd_v6 *)(c + 4);
			f = c + 4 + sizeof *t; encrypt = (t->sec_ctl & 7) == TX_CMD_SEC_CCM && (f[1] & 0x40);
		} else if (b->gen3) {
			const iwl_tx_cmd_gen3 *t = (const iwl_tx_cmd_gen3 *)(c + 4);
			f = c + 4 + sizeof *t; encrypt = !(t->flags & IWL_TX_FLAGS_ENCRYPT_DIS);
		} else {
			const iwl_tx_cmd_gen2 *t = (const iwl_tx_cmd_gen2 *)(c + 4);
			f = c + 4 + sizeof *t; encrypt = !(t->flags & IWL_TX_FLAGS_ENCRYPT_DIS);
		}
		if ((f[0] & 0x0c) != 0x08) return;
		uint32_t h = (f[0] & 0x80) ? 26 : 24;
		h += (h & 3) ? 2 : 0;
		if (gen1() && encrypt) h += 8;
		if (f[h + 6] == 0x88 && f[h + 7] == 0x8e) { eapol++; return; }
		taken++;
		if (!encrypt) clear++;
		else if (!key && !gen1()) keyless++;     /* the 9260's key comes with every frame */
	}
	void sent(const Q &q, unsigned n)
	{
		uint32_t at = q.from;
		for (; n && at != q.to; n--, at = (at + 1) & (kDataQueueSize - 1)) look(q.buf + (size_t)at * kTxBufSize);
		if (at == q.from) return;
		uint8_t r[64] = {};
		uint32_t so = gen1() ? TX_RESP_V3_SSN_OFF : TX_RESP_SSN_OFF;
		memcpy(r + so, &at, 4);
		b->wl->closeGate();
#ifdef HT
		b->handleTxResp((uint32_t)q.id, r, so + 4);
#else
		b->handleTxResp(r, so + 4);
#endif
		b->wl->openGate();
	}
	void offer(unsigned n)
	{
		uint8_t e[100] = { 2, 9, 9, 9, 9, 9, 2, 0x11, 0x22, 0x33, 0x44, 0x55, 8, 0 };
		for (; load && n; n--) if (b->SEND(e, sizeof e) != kWiFiOK) break; else offered++;
	}
	void tick()
	{
		if (busy) return;
		busy = true;
		offer(30);
		if (b->cmdWaiting && !b->fwDead) {
			const uint8_t *c = b->cmdBuf.va + (size_t)((b->cmdWrite - 1) & (b->cmdQueueSize - 1)) * kCmdBufSize;
			uint8_t a[16] = { c[0], c[1], c[2], c[3] };
			uint16_t id = WIDE_ID(c[1], c[0]);
			if (c[0] == ADD_STA || c[0] == ADD_STA_KEY) a[4] = 1;   /* these say 1 for success */
			if (id == WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD)) {
				const uint8_t *p = c + sizeof(iwl_cmd_header_wide);
				uint32_t act; memcpy(&act, p, 4);
				if (act == FW_CTXT_ACTION_REMOVE) key = false;
				else if (!refuseKey) key = true;
			}
			if (id == REMOVE_STA || id == WIDE_ID(LONG_GROUP, REMOVE_STA) || id == WIDE_ID(MAC_CONF_GROUP, 0xc)) key = false;
			orphans |= !key && stuck;
			if ((id & 0xff) == TXPATH_FLUSH && !stuck)
				for (const Q &q : queues()) flushed(q);
			b->wl->closeGate(); b->handlePacket(a, 8); b->wl->openGate();
		}
		/* frames the card finds the moment after a command, and those offered meanwhile */
		offer(30);
		if (!stuck) for (const Q &q : queues()) if (q.id >= 0) sent(q, 7);
		busy = false;
	}
	void flushed(const Q &q)                        /* thrown away: not on the air */
	{
		unsigned long t = taken, c = clear, k = keyless, e = eapol;
		sent(q, kDataQueueSize);
		taken = t; clear = c; keyless = k; eapol = e;
	}
	void newKey() { wpaSays = ANX_WPA_EV_SEND | ANX_WPA_EV_INSTALL_PTK | ANX_WPA_EV_DONE; b->eapolLen = 99; b->groupRekey(); }
	bool waiting() { for (const Q &q : queues()) if (q.id >= 0 && q.from != q.to) return true; return false; }
};
Sending *Sending::it;
static bool s_gen1(const FakeCard &c) { return c.device == 0x2526; }
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", card.name); printf(__VA_ARGS__); putchar('\n'); } } while (0)

int main()
{
	kitQuiet = !getenv("LOUD");
	for (const FakeCard &card : kCards) {
		unsigned long all = 0;
		{
			Sending s(card);
			for (int i = 0; i < 1000 && s.b->linkState == kLinkUp; i++) {
				s.offer(400);                   /* the queue is full when message 3 comes */
				s.newKey();
				IOSleep(1);
			}
			T(!s.clear && !s.keyless, "1000 new keys: %lu frames of the wrong kind, %lu at the wrong moment, of %lu", s.clear, s.keyless, s.taken);
			T(s.b->linkState == kLinkUp, "the link did not live through the new keys");
			T(s.eapol == 1000, "%lu of 1000 answers sent", s.eapol);
			T(s.taken > 20000, "only %lu frames sent", s.taken);
			unsigned long was = s.taken; IOSleep(1); IOSleep(1);
			T(s.taken > was, "nothing goes on after a new key");
			all = s.taken;
		}
		{       /* by the front end's own supplicant */
			Sending s(card);
			for (int i = 0; i < 200; i++) {
				WiFiKey k = {}; k.pairwise = 1; k.cipher = kCipherCCMP; k.keyLen = 16; k.key[0] = (uint8_t)i; k.key[1] = 1;
				s.offer(400);
				T(s.b->setKey(k) == kWiFiOK, "setKey"); IOSleep(1);
			}
			T(!s.clear && !s.keyless, "200 keys by setKey(): %lu of the wrong kind, %lu at the wrong moment", s.clear, s.keyless);
		}
		{       /* leaving and joining again, frames in the queue and more coming */
			Sending s(card);
			for (int i = 0; i < 200; i++) {
				s.offer(400);
				s.b->doDisconnect(3, i & 1);
				for (int j = 0; j < 5; j++) IOSleep(1);
				T(s.b->SEND("\2\0\0\0\0\1\2\0\0\0\0\2\x08\0 ", 15) != kWiFiOK, "a frame taken after leaving");
				s.joined();
			}
			T(!s.clear && !s.keyless, "leaving 200 times: %lu of the wrong kind, %lu at the wrong moment", s.clear, s.keyless);
		}
#ifndef OLD_DRIVER
		if (!s_gen1(card)) {    /* the card answers commands but keeps its frames */
			Sending s(card);
			s.offer(20); s.stuck = true;
			s.b->doDisconnect(3, false);
			T(!s.orphans, "the key is gone, frames are left");
			T(s.b->fwDead, "a card that keeps frames is not started anew");
		}
		if (!s_gen1(card)) {
			Sending s(card);
			s.offer(20); s.stuck = true;
			s.newKey();
			T(!s.orphans, "the key was taken from under waiting frames");
			T(s.b->linkState == kLinkDown, "still up after a key that could not be changed");
		}
#endif
		{       /* the firmware is gone, macOS goes on sending */
			Sending s(card);
			s.offer(100);
			s.b->fwDead = true; s.b->dropDevice(kWiFiErrIO);
			T(s.b->SEND("\2\0\0\0\0\1\2\0\0\0\0\2\x08\0 ", 15) != kWiFiOK, "a frame taken after the crash");
		}
		{       /* up, but no key was ever set: nothing may leave, whatever the card would do */
			Sending s(card);
			s.load = false; s.b->setLink(kLinkDown, 0); s.b->keysSet = false; s.b->setLink(kLinkUp, 0); s.load = true;
			s.offer(5);
			T(!s.offered, "%lu frames taken before the key", s.offered);
		}
		printf("%s: %lu frames looked at during 1000 new keys\n", card.name, all);
	}
	printf(bad ? "%d FAILED\n" : "test_rekey: ok\n", bad);
	return bad != 0;
}
