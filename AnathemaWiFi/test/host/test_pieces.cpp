/*
 * The MediaTek driver's own source on kit.h, with its firmware coming long after the start of macOS: by then no piece of
 * memory longer than two pages is left below 4 GiB. The card must start all the same; every address in a descriptor must
 * lead to a whole buffer of its own; what the driver writes must be where the card reads it, and the other way round, in
 * every place of every ring. And each request for memory fails once: no card then, no crash, nothing left behind, and the
 * next start works. The test knows the memory only as the card does: through the addresses in the descriptors.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/mt76/Mt76Backend.cpp"
struct FakeClient : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiFatalError(int) override {}
	void wifiTxSpace() override {}
};
static bool files;                      /* the firmware is on the disk */
static uint8_t junk[64];
extern "C" {
bool anx_fw_get(const char *, const uint8_t **d, size_t *n) { *d = junk; *n = sizeof junk; return files; }
bool anx_fw_need(const char *const *, unsigned) { return files; }
const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0;
const struct anx_fw_pin anx_fw_pins[2] = { { "patch" }, { "ram" } };
int anx_fw_pin_index(const char *n) { return strstr(n, "patch") ? 0 : 1; }
}
#define NEED(c, ...) KIT_CHECK(c, __VA_ARGS__)

alignas(4096) static uint8_t regs[0x200000];
static FakeClient cl;
static IOPCIDevice *pci;

static Mt76Backend *start()
{
	memset(regs, 0, sizeof regs);
	return (Mt76Backend *)anxwifi_mt76_create((IOService *)pci, (OSObject *)pci, &cl);
}
static void end(Mt76Backend *b) { b->ctlThread = nullptr; delete b; }
static uint32_t &reg(Mt76Backend *b, uint32_t a) { return *(uint32_t *)(regs + b->fixedOffset(a)); }

/* the card's view of a ring: its base from the register, then the buffer of a descriptor */
static MtDesc *descs(Mt76Backend *b, uint32_t ring, uint32_t n)
{
	auto *d = (MtDesc *)kitDma(reg(b, ring), n * sizeof(MtDesc));
	NEED(d && reg(b, ring + 4) == n, "ring 0x%x is not in one piece", ring);
	return d;
}
static uint8_t *buffer(uint32_t pa, uint32_t size, const char *what, uint32_t i)
{
	uint8_t *p = kitDma(pa, size);
	NEED(p, "%s %u: no whole buffer at 0x%x", what, i, pa);
	return p;
}
static std::map<uint32_t, uint32_t> taken;      /* from, to */
static void own(uint32_t pa, uint32_t size, const char *what, uint32_t i)
{
	auto n = taken.lower_bound(pa);
	NEED(n == taken.end() || n->first >= pa + size, "%s %u shares its memory", what, i);
	NEED(n == taken.begin() || std::prev(n)->second <= pa, "%s %u shares its memory", what, i);
	taken[pa] = pa + size;
}

static void use(Mt76Backend *b)
{
	b->resetRings();
	b->dmaOn = b->up = true;
	const uint32_t txr = MT_TX_RING(MT7921_TXQ_BAND0), fwr = MT_TX_RING(MT7921_TXQ_FWDL), mcr = MT_TX_RING(MT7921_TXQ_MCU_WM);
	MtDesc *tx = descs(b, txr, kTxRingSize), *fw = descs(b, fwr, kFwdlRingSize), *mc = descs(b, mcr, kMcuRingSize);
	own(reg(b, txr), kTxRingSize * sizeof(MtDesc), "send ring", 0);
	own(reg(b, fwr), kFwdlRingSize * sizeof(MtDesc), "firmware ring", 0);
	own(reg(b, mcr), kMcuRingSize * sizeof(MtDesc), "command ring", 0);
	for (auto &r : b->rx) {
		MtDesc *d = descs(b, r.reg, r.n);
		own(reg(b, r.reg), r.n * sizeof(MtDesc), "receive ring", 0);
		for (uint32_t i = 0; i < r.n; i++) { buffer(d[i].buf0, kRxBuf, "receive buffer", i); own(d[i].buf0, kRxBuf, "receive buffer", i); }
	}
	/* firmware: more pieces than the ring has places */
	uint8_t chunk[kFwdlChunk];
	for (uint32_t i = 0; i < kFwdlRingSize + 5; i++) {
		uint32_t at = i % kFwdlRingSize;
		for (uint32_t j = 0; j < sizeof chunk; j++) chunk[j] = (uint8_t)(i * 7 + j * 3 + j / 256);
		reg(b, fwr + 12) = at;
		NEED(b->sendChunk(chunk, sizeof chunk), "piece %u of the firmware is not sent", i);
		NEED(!memcmp(buffer(fw[at].buf0, kFwdlChunk, "firmware buffer", at), chunk, sizeof chunk), "the card reads other firmware than piece %u", i);
		if (i == at) own(fw[at].buf0, kFwdlChunk, "firmware buffer", at);
	}
	/* commands */
	for (uint32_t i = 0; i < kMcuRingSize + 5; i++) {
		uint32_t at = i % kMcuRingSize;
		uint8_t c[200]; memset(c, (int)(i + 1), sizeof c);
		reg(b, mcr + 12) = at;
		NEED(b->mcu(MCU_CE_CMD(1), c, sizeof c, false) == kWiFiOK, "command %u is not sent", i);
		uint32_t len = MT_GET(MT_DMA_CTL_SD_LEN0, mc[at].ctrl);
		NEED(len > sizeof c && !memcmp(buffer(mc[at].buf0, kMcuBuf, "command buffer", at) + len - sizeof c, c, sizeof c), "the card reads another command than %u", i);
		if (i == at) own(mc[at].buf0, kMcuBuf, "command buffer", at);
	}
	/* frames: every buffer out at once, then given back by reports that go once round the receive ring */
	RxRing *rr = nullptr;
	for (auto &r : b->rx) if (r.n == kRxDataRing) rr = &r;
	MtDesc *rd = descs(b, rr->reg, rr->n);
	uint32_t slot = 0, sent = 0;
	for (int round = 0; round < 3; round++) {
		uint32_t first = b->txCpu, n = 0;
		uint8_t f[1500];
		for (; n < kTokens; n++) {
			memset(f, (int)(n + round + 1), sizeof f); f[0] = 0x08; f[1] = 1; f[4] = 2;
			if (b->sendFrame(f, sizeof f, 24, Mt76Backend::TX_EAPOL, false, kApWcid) != kWiFiOK) break;
			MtDesc &d = tx[(first + n) % kTxRingSize];
			uint8_t *p = buffer(d.buf0, kTokenBuf, "send buffer", n);
			if (!round) own(d.buf0, kTokenBuf, "send buffer", n);
			auto *x = (struct mt76_connac_hw_txp *)(p + MT_TXD_SIZE);
			NEED(!memcmp(buffer(x->ptr[0].buf0, sizeof f, "frame", n) + 24, f + 24, sizeof f - 24), "the card reads another frame than %u", n);
		}
		NEED(n > kTokens / 2, "only %u frames go out", n);
		sent += n;
		for (uint32_t i = 0; i < n; i++) {
			auto *p = buffer(tx[(first + i) % kTxRingSize].buf0, kTokenBuf, "send buffer", i);
			uint16_t token = ((struct mt76_connac_hw_txp *)(p + MT_TXD_SIZE))->msdu_id[0] & 0x7fff;
			struct { struct mt76_connac_tx_free f; uint32_t id; } MT_PACKED t = {};
			t.f.ctrl = 1; t.id = (uint32_t)token << 16;
			uint8_t *q = buffer(rd[slot].buf0, kRxBuf, "receive buffer", slot);
			memcpy(q, &t, sizeof t);
			uint32_t d0 = le32(q) | MT_PREP(MT_RXD0_PKT_TYPE, PKT_TYPE_TXRX_NOTIFY) | (uint32_t)sizeof t; memcpy(q, &d0, 4);
			rd[slot].ctrl = MT_PREP(MT_DMA_CTL_SD_LEN0, sizeof t) | MT_DMA_CTL_LAST_SEC0 | MT_DMA_CTL_DMA_DONE;
			NEED(b->tokenBusy[token] && b->rxRing(*rr) == 1 && !b->tokenBusy[token], "report %u at place %u is not read", i, slot);
			slot = (slot + 1) % kRxDataRing;
		}
		NEED(b->tokenFreeN == kTokens, "buffers lost");
	}
	NEED(sent > kRxDataRing, "not once round the receive ring");
	b->dmaOn = b->up = false;
	taken.clear();
}

int main()
{
	kitRegs = regs; kitRegsLen = sizeof regs;
	pci = new IOPCIDevice;
	pci->configWrite16(kIOPCIConfigVendorID, 0x14c3); pci->configWrite16(kIOPCIConfigDeviceID, 0x7961);
	kitDmaPageHigh = true;
	NEED(!start() && !kitDmaLive, "a start without firmware");
	files = true;
	kitDmaMax = 8192;                       /* the firmware comes late */
	kitDmaCalls = 0;
	Mt76Backend *b = start();
	NEED(b, "no card with small pieces only: %s", kitLastLog);
	long calls = kitDmaCalls;
	use(b);
	end(b);
	NEED(!kitDmaLive, "%ld pieces never given back", kitDmaLive);
	for (long i = 1; i <= calls; i++) {
		kitDmaCalls = 0; kitDmaFail = i;
		b = start();
		NEED(!b && !kitDmaLive, "request %ld refused: %s, %ld pieces kept", i, b ? "a card" : "no card", kitDmaLive);
	}
	kitDmaFail = 0;
	b = start();
	NEED(b, "no card after the refusals");
	use(b); end(b);
	NEED(!kitDmaLive, "%ld pieces never given back", kitDmaLive);
	printf("test_pieces: ok (%ld requests, each refused once)\n", calls);
	return 0;
}
