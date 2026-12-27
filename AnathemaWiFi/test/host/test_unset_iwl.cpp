/*
 * Everything an Intel card gets from the driver, from the set-up of the firmware over scan, join, keys and data to the end
 * of the link, looked at for bytes that nobody wrote (unset.h). The card is its registers and says yes to every command.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <initializer_list>
#include <stdint.h>
static uint32_t fakeRd(uint32_t r);
static void fakeWr(uint32_t r, uint32_t v);
static void fakeWr8(uint32_t r, uint8_t v);
#define ANX_IWL_FAKE_REGS
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#include "unset.h"

static IwlBackend *b;
static bool gen1, on;
static uint32_t cmdSeen, dataSeen, cmds;
static char what[72];
static uint8_t lastCmd[2];
static const char *step = "";

static uint32_t fakeRd(uint32_t r) { return *(volatile uint32_t *)(kitRegs + r); }
static void fakeWr8(uint32_t r, uint8_t v) { *(volatile uint8_t *)(kitRegs + r) = v; }

/* what one descriptor names: the descriptor itself, then every piece it points to */
static void take(const char *kind, const uint8_t *tfd, uint32_t len)
{
	snprintf(what, sizeof what, "descriptor (%s)", kind); sentLook(what, tfd, len);
	uint32_t n = tfd[gen1 ? 3 : 0] & 0x1f;
	KIT_CHECK(n, "%s: a descriptor without a piece", step);
	uint8_t *first = nullptr;
	for (uint32_t i = 0; i < n; i++) {
		uint64_t pa = 0; uint16_t l = 0;
		if (gen1) { uint16_t hi; const uint8_t *t = tfd + 4 + 6 * i; memcpy(&pa, t, 4); memcpy(&hi, t + 4, 2); pa |= (uint64_t)(hi & 15) << 32; l = hi >> 4; }
		else { const uint8_t *t = tfd + 2 + 10 * i; memcpy(&l, t, 2); memcpy(&pa, t + 2, 8); }
		uint8_t *p = kitDma(pa, l);
		KIT_CHECK(p, "%s: piece %u of %u bytes is nowhere", step, i, l);
		if (!i) {
			first = p;
			if (!strcmp(kind, "command")) { memcpy(lastCmd, p, 2); cmds++; }
		}
		if (!strcmp(kind, "command")) snprintf(what, sizeof what, "command %02x.%02x piece %u (%s)", lastCmd[1], lastCmd[0], i, step);
		else snprintf(what, sizeof what, "frame piece %u (%s)", i, step);
		sentLook(what, p, l);
	}
	sentLookOver(first, !strcmp(kind, "command") ? (size_t)kCmdBufSize : (size_t)kTxBufSize);
}

static void fakeWr(uint32_t r, uint32_t v)
{
	sentLook("register", &v, 4);
	*(volatile uint32_t *)(kitRegs + r) = v;
	if (r != HBUS_TARG_WRPTR || !on) return;
	if (gen1) {
		auto *g = (IwlGen1Backend *)b;
		uint32_t q = v >> 8 & 0xff;
		if (q == IwlGen1Backend::kDataQueueId) while (dataSeen != b->dataWrite) take("data", g->dataRing.va + 128 * (dataSeen++ & 255), 128);
		else while (cmdSeen != b->cmdWrite) take("command", g->cmdRing.va + 128 * (cmdSeen++ & 255), 128);
		sentLook("byte counts", g->scdBc.va, g->scdBc.len);
		return;
	}
	if (v >> 16 == 0) while (cmdSeen != b->cmdWrite) take("command", b->cmdTfd.va + 256 * (cmdSeen++ & (b->cmdQueueSize - 1)), 256);
	else if (v >> 16 < 512) while (dataSeen != b->dataWrite) take("data", b->dataTfd.va + 256 * (dataSeen++ & (kDataQueueSize - 1)), 256);
	sentLook("byte counts", b->dataBc.va, b->dataBc.len);
}

/* the firmware's yes, in the shape each command's caller wants it */
static void tick()
{
	if (!b || !b->cmdWaiting || b->fwDead || b->wl->gate) return;
	uint8_t a[8 + 512] = {};
	const uint16_t seq = b->cmdWaitSeq;
	uint32_t len = 4 + 8;
	a[0] = lastCmd[0]; a[1] = lastCmd[1]; memcpy(a + 2, &seq, 2);
	if (gen1 && (a[0] == ADD_STA || a[0] == ADD_STA_KEY)) a[4] = 1;
	if (!gen1 && a[1] == LONG_GROUP && a[0] == ADD_STA) a[4] = 1;
	if (!gen1 && a[1] == DATA_PATH_GROUP && a[0] == SCD_QUEUE_CONFIG_CMD) a[4] = 1;
	if (!gen1 && a[1] == REGULATORY_AND_NVM_GROUP && a[0] == NVM_GET_INFO) {
		iwl_nvm_get_info_rsp_v4 v; memset(&v, 0, sizeof v);
		v.mac_sku_flags = NVM_MAC_SKU_FLAGS_BAND_2_4_ENABLED | NVM_MAC_SKU_FLAGS_BAND_5_2_ENABLED;
		v.valid_tx_ant = v.valid_rx_ant = 3; v.n_channels = 51;
		for (int i = 0; i < 51; i++) v.channel_profile[i] = NVM_CHANNEL_VALID | NVM_CHANNEL_ACTIVE;
		memcpy(a + 4, &v, sizeof v); len = 4 + sizeof v;
	}
	b->wl->closeGate(); b->handlePacket(a, len); b->wl->openGate();
}

#define STEP(x) do { step = #x; if (const char *c = strchr(#x, '(')) { static char s[40]; snprintf(s, sizeof s, "%.*s", (int)(c - #x), #x); step = s; } (void)(x); } while (0)

static void run(const FakeCard &c, bool mld)
{
	FakeClient cl;
	cmdSeen = dataSeen = 0; on = false;
	IOPCIDevice *pci = fakePci(c);
	b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
	KIT_CHECK(b, "%s: no backend: %s", c.name, kitLastLog);
	gen1 = !strcmp(c.name, "9260");
	b->up = true; b->mld = mld; on = true; b->ctlThread = current_thread();
	b->dataQueue = -1;
	STEP(b->transInit());
	b->validTx = b->validRx = 2;
	memcpy(b->mac, "\2\1\2\3\4\5", 6);
	b->fw.phy_sku = 0x330018;
	memset(b->fw.capa, 0xff, sizeof b->fw.capa);
	if (gen1) {
		auto *g = (IwlGen1Backend *)b;
		for (int i = 0; i < 3; i++) {
			uint8_t p[4 + 24 + 4] = { CALIB_RES_NOTIF_PHY_DB, 0, 0, 0x80, (uint8_t)(1 + i), 0, 24 };
			b->wl->closeGate(); b->handlePacket(p, sizeof p); b->wl->openGate();
		}
		for (uint8_t ch : { 1, 6, 11, 36, 153 }) { g->chan[g->nChan++] = ch; }
		STEP(g->sendPhyCfg(true)); STEP(g->setupRuntime());
	} else {
		b->events |= EV_ALIVE | EV_INIT_COMPLETE;
		STEP(b->fwInit());
	}
	b->validTx = b->validRx = 2;
	b->chKnown = false;
	STEP(b->updateCountry(0x5a5a, 0));
	Bss s; bzero(&s, sizeof s);
	s.valid = true; memcpy(s.r.bssid, "\2\xaa\xbb\xcc\xdd\xee", 6); memcpy(s.r.ssid, "test", 4); s.r.ssidLen = 4;
	s.r.rssi = -44; s.r.capability = 0x431; s.r.beaconInterval = 100;
	static const uint8_t ies[] = { 0, 4, 't', 'e', 's', 't', 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 3, 1, 6, 5, 4, 0, 1, 0, 0, 42, 1, 0, 50, 4, 48, 72, 96, 108 };
	memcpy(s.ies, ies, sizeof ies); s.r.iesLen = sizeof ies;
	for (int round = 0; round < 6; round++) {
		const bool five = round & 1, wpa = round & 2;
		s.r.channel = five ? 153 : 6; s.ies[18] = s.r.channel;
		WiFiJoinParams jp; bzero(&jp, sizeof jp);
		memcpy(jp.ssid, "test", 4); jp.ssidLen = 4; jp.security = wpa ? kWiFiSecWPA2PSK : kWiFiSecOpen; memcpy(jp.bssid, s.r.bssid, 6);
		b->cur = s; b->openNet = !wpa;
		anx_bss_params_parse(&b->bssTold, b->cur.ies, b->cur.r.iesLen, b->cur.r.capability, b->cur.r.channel); b->bssNow = b->bssTold;
		b->linkState = kLinkAssociating; b->fwDead = false;
		STEP(b->addContexts(b->cur)); STEP(b->addStation(false)); STEP(b->addDataQueue());
		KIT_CHECK(b->dataQueue >= 0, "%s: no data queue", c.name);
		dataSeen = b->dataWrite; b->sessionOn = true;
		STEP(b->protectSession()); STEP(b->sendAuth()); STEP(b->sendAssoc(jp));
		b->aid = 9; b->assocDone = true;
		STEP(b->addStation(true)); STEP(b->setAssociated()); STEP(b->configureTlc());
		uint8_t eap[107], key[32], rsc[8] = { 1, 2, 3 };
		memset(eap, 0x33, sizeof eap); for (int i = 0; i < 32; i++) key[i] = i * 7;
		STEP(b->sendEapol(eap, 99, false));
		STEP(b->installKey(true, 0, key, 16, nullptr)); STEP(b->installKey(false, 1, key, 16, rsc)); STEP(b->installKey(false, 2, key, 16, nullptr));
		b->linkState = kLinkUp; b->keysSet = true;
		uint8_t eth[1514]; for (int i = 0; i < 1514; i++) eth[i] = i;
		for (int n : { 14, 42, 60, 61, 62, 63, 342, 1514 }) { memset(eth, n & 1 ? 0xff : 2, 6); memcpy(eth + 6, b->mac, 6); STEP(b->tx(eth, n)); }
		STEP(b->sendEapol(eap, 95, true)); STEP(b->sendNull());
		/* half of the frames reported, then on: the places are used again */
		STEP(b->movePhyContext(s.r.channel)); STEP(b->periodic());
		STEP(b->unprotectSession()); if (round & 1) { STEP(b->removePairwiseKey()); }
		STEP(b->doDisconnect(3, true));
		b->dataRead = b->dataWrite & 255;
	}
	WiFiScanRequest q; bzero(&q, sizeof q);
	STEP(b->doScan(q));
	q.nChannels = 3; q.channels[0] = 1; q.channels[1] = 6; q.channels[2] = 153;
	STEP(b->doScan(q));
	q.ssidLen = 4; memcpy(q.ssid, "test", 4);
	STEP(b->doScan(q)); q.passive = true; b->linkState = kLinkUp; STEP(b->doScan(q)); b->scanning = true; STEP(b->abortScan()); b->scanning = false; b->linkState = kLinkDown;
	STEP(b->transStop());
	printf("%s%s: %u commands, %u frames\n", c.name, mld ? " (MLD)" : "", cmds, dataSeen); cmds = 0;
	b->ctlRunning = false; IwlBackend *d = b; b = nullptr; delete d;
}

int main()
{
	kitQuiet = !getenv("LOUD");
	kitOnSleep = tick;
	for (const FakeCard &c : kCards) run(c, false);
	run(kCards[2], true);
	return sentEnd("test_unset_iwl", 400);
}
