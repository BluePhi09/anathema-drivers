/*
 * Everything the MediaTek driver hands its card, looked at for bytes that nobody wrote (unset.h): the firmware's pieces,
 * every command of a start, a join, the keys and a scan, the descriptors, and frames of many lengths.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define main start_main
#include "test_start_mt76.cpp"
#undef main
#include "unset.h"

static uint32_t mcuSeen, fwSeen, txSeen, cmds, frames;
static const char *step = "start";

static uint8_t *last;       /* the last command: card() still reads its number for the answer */
static void look()
{
	char what[72];
	if (!be || !be->regs || !be->mcuDesc.va) return;
	if (last && mcuSeen != be->mcuCpu) NEED(kitDma(((MtDesc *)be->mcuDesc.va + mcuSeen)->buf0, 4) != last, "one command over the other");
	for (; mcuSeen != be->mcuCpu; mcuSeen = (mcuSeen + 1) % kMcuRingSize) {
		auto *d = (MtDesc *)be->mcuDesc.va + mcuSeen;
		sentLook("command descriptor", (void *)d, sizeof *d);
		const uint32_t n = MT_GET(MT_DMA_CTL_SD_LEN0, d->ctrl);
		uint8_t *p = kitDma(d->buf0, n);
		NEED(p, "%s: a command of %u bytes is nowhere", step, n);
		auto *m = (mt76_connac2_mcu_txd *)p; auto *u = (mt76_connac2_mcu_uni_txd *)p;
		bool uni = u->option == MCU_CMD_UNI_EXT_ACK && u->len == n - MT_TXD_SIZE && !m->pq_id;
		snprintf(what, sizeof what, "%s %02x.%02x (%s)", uni ? "unified command" : "command", m->cid, uni ? 0 : m->ext_cid, step);
		sentLook(what, p, n); last = p; sentLookOver((void *)d, sizeof *d);
		cmds++;
	}
	for (; fwSeen != be->fwdlCpu; fwSeen = (fwSeen + 1) % kFwdlRingSize) {
		auto *d = (MtDesc *)be->fwdlDesc.va + fwSeen;
		sentLook("firmware descriptor", (void *)d, sizeof *d);
		const uint32_t n = MT_GET(MT_DMA_CTL_SD_LEN0, d->ctrl);
		sentLook("firmware", kitDma(d->buf0, n), n); sentLookOver((void *)d, sizeof *d);
	}
	for (; txSeen != be->txCpu; txSeen = (txSeen + 1) % kTxRingSize) {
		auto *d = (MtDesc *)be->txDesc.va + txSeen;
		sentLook("frame descriptor", (void *)d, sizeof *d);
		const uint32_t n = MT_GET(MT_DMA_CTL_SD_LEN0, d->ctrl);
		uint8_t *p = kitDma(d->buf0, kTokenBuf);
		NEED(p, "%s: a frame is nowhere", step);
		snprintf(what, sizeof what, "frame's head (%s)", step); sentLook(what, p, n);
		auto *x = (mt76_connac_hw_txp *)(p + MT_TXD_SIZE);
		const uint32_t l = x->ptr[0].len0 & 0xfff;
		uint8_t *f = kitDma(x->ptr[0].buf0, l);
		NEED(f, "%s: %u bytes of a frame are nowhere", step, l);
		snprintf(what, sizeof what, "frame (%s)", step); sentLook(what, f, l);
		struct { mt76_connac_tx_free f; uint32_t id; } MT_PACKED r = {};
		r.f.ctrl = 1; r.id = (uint32_t)(x->msdu_id[0] & 0x7fff) << 16;
		sentLookOver(p, kTokenBuf); sentLookOver((void *)d, sizeof *d);
		be->handleTxFree((const uint8_t *)&r, sizeof r);
		frames++;
	}
}
static void tick()
{
	look(); card();
	if (last) { sentLookOver(last, kMcuBuf); last = nullptr; }
	 if (be && be->up) be->post(EV_ROC);
}
#define STEP(x) do { static char s[40]; snprintf(s, sizeof s, "%.*s", (int)strcspn(#x, "("), #x); step = s; (void)(x); look(); } while (0)

int main()
{
	kitRegs = regs; kitRegsLen = sizeof regs; kitQuiet = !getenv("LOUD");
	files();
	pci = new IOPCIDevice;
	pci->configWrite16(kIOPCIConfigVendorID, 0x14c3); pci->configWrite16(kIOPCIConfigDeviceID, 0x7961);
	kitOnSleep = tick;
	Mt76Backend *b = make();
	NEED(b, "no card: %s", kitLastLog);
	be = b; b->txSeq = 0;
	NEED(b->powerOn() == kWiFiOK && b->up, "no start: %s", kitLastLog);
	look();
	for (int round = 0; round < 6; round++) {
		uint8_t key[32], rsc[8] = { 1, 2 }, eap[107];
		for (int i = 0; i < 32; i++) key[i] = (uint8_t)(i * 7 + round);
		memset(eap, 0x33, sizeof eap);
		memcpy(b->mac, "\2\1\2\3\4\5", 6);
		bzero(&b->cur, sizeof b->cur);
		b->cur.valid = true; memcpy(b->cur.r.bssid, "\2\xaa\xbb\xcc\xdd\xee", 6);
		b->cur.r.channel = round & 1 ? 153 : 6; b->cur.r.beaconInterval = 100; b->cur.r.rssi = -40;
		memcpy(b->cur.r.ssid, "test", 4); b->cur.r.ssidLen = 4;
		b->aid = 9; b->txOff = false; b->linkState = kLinkAssociating;
		STEP(b->checkTxPower());
		STEP(b->bssInfo(true)); STEP(b->bmcRec(true)); STEP(b->staRec(true, MT76_STA_INFO_STATE_NONE));
		STEP(b->roc(true)); STEP(b->sendMgmt(0xb0, (const uint8_t *)"\0\0\1\0\0\0", 6)); STEP(b->sendMgmt(0x00, eap, 90));
		STEP(b->staRec(true, MT76_STA_INFO_STATE_ASSOC)); STEP(b->edca()); STEP(b->roc(false));
		b->linkState = kLinkKeying;
		STEP(b->sendEapol(eap, 99));
		STEP(b->installKey(true, 0, key, 16, nullptr)); b->keysSet = true;
		STEP(b->installKey(false, 1, key, 16, rsc)); key[0]++; STEP(b->installKey(false, 2, key, 16, nullptr));
		b->linkState = kLinkUp;
		uint8_t eth[1514]; for (int i = 0; i < 1514; i++) eth[i] = (uint8_t)i;
		for (int n : { 14, 15, 42, 60, 61, 62, 63, 342, 1514 }) { memset(eth, n & 1 ? 0xff : 2, 6); memcpy(eth + 6, b->mac, 6); STEP(b->tx(eth, n)); }
		STEP(b->sendEapol(eap, 95)); STEP(b->sendNull());
		static const uint8_t ch[] = { 1, 6, 11, 36, 153 };
		WiFiScanRequest q; bzero(&q, sizeof q);
		STEP(b->hwScan(ch, 5, false, q)); q.ssidLen = 4; memcpy(q.ssid, "test", 4); STEP(b->hwScan(ch, 3, true, q));
		STEP(b->abortScan());
		STEP(b->removeGroupKey()); STEP(b->doDisconnect(3, true)); STEP(b->leave());
		b->keysSet = false;
	}
	step = "powerOff"; b->powerOff();
	printf("%u commands, %u frames\n", cmds, frames);
	NEED(cmds > 100 && frames > 80, "too few");
	int r = sentEnd("test_unset_mt76", 400);
	end(b);
	return r;
}
