/*
 * A whole start of the MediaTek driver's own source on kit.h, against a card that takes the firmware and answers every
 * command. The firmware may fail at any command of it and still give that answer: the card must not count as started then,
 * and the next start works. And every request for memory, a lock, a thread or an event source refused once: no crash,
 * nothing kept, and the next try works (test_pieces.cpp has the same for the memory the card uses).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/mt76/Mt76Backend.cpp"
struct FakeClient : WiFiBackendClient {
	int fatal = 0;
	void wifiScanResult(const WiFiScanResult &) override {}
	void wifiScanDone(int) override {}
	void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {}
	void wifiFatalError(int) override { fatal++; }
	void wifiTxSpace() override {}
};
#define NEED(c, ...) KIT_CHECK(c, __VA_ARGS__)
/* the RAM file: one piece of code, one country record without a country */
static uint8_t patch[4096], ram[6000 + 16 + 2 * sizeof(mt76_connac2_fw_region) + sizeof(mt76_connac2_fw_trailer)];
extern "C" {
bool anx_fw_get(const char *n, const uint8_t **d, size_t *len) { bool p = strstr(n, "patch"); *d = p ? patch : ram; *len = p ? sizeof patch : sizeof ram; return true; }
bool anx_fw_need(const char *const *, unsigned) { return true; }
const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0;
const struct anx_fw_pin anx_fw_pins[2] = { { "patch" }, { "ram" } };
int anx_fw_pin_index(const char *n) { return strstr(n, "patch") ? 0 : 1; }
}
static void files()
{
	auto be = [](uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; };
	auto le = [](uint8_t *p, uint32_t v) { memcpy(p, &v, 4); };
	auto *h = (mt76_connac2_patch_hdr *)patch; be((uint8_t *)&h->desc.n_region, 1);
	uint8_t *s = patch + sizeof *h; be(s, PATCH_SEC_TYPE_INFO); be(s + 4, 1024); be(s + 12, 0x900000); be(s + 16, 512); be(s + 20, PATCH_SEC_NOT_SUPPORT);
	le(ram + 6000, 16);
	uint8_t *r = ram + 6016;
	le(r + 16, 0x2000); le(r + 20, 6000);
	r += sizeof(mt76_connac2_fw_region); le(r + 20, 16); r[24] = FW_FEATURE_NON_DL; r[25] = FW_TYPE_CLC;
	((mt76_connac2_fw_trailer *)(ram + sizeof ram - sizeof(mt76_connac2_fw_trailer)))->n_region = 2;
}

alignas(4096) static uint8_t regs[0x200000];
static FakeClient cl; static IOPCIDevice *pci; static Mt76Backend *be;
static unsigned answers, failAt, pieces; static bool failFirst;
static uint32_t &reg(uint32_t a)      /* through the remap window as the driver does, or not */
{
	uint32_t o = be->fixedOffset(a);
	return *(uint32_t *)(regs + (o != ~0u ? o : MT_HIF_REMAP_BASE_L1 + (a & 0xffff)));
}
static void say(uint8_t eid, uint8_t seq, const void *d, size_t n, uint8_t ext = 0)
{
	uint8_t a[sizeof(mt76_connac2_mcu_rxd) + 256] = {};
	auto *h = (mt76_connac2_mcu_rxd *)a; h->eid = eid; h->seq = seq; h->ext_eid = ext;
	memcpy(h + 1, d, n);
	be->handleEvent(a, (uint32_t)(sizeof *h + n));
}
static void card()
{
	if (!be || !be->regs) return;
	uint32_t &own = reg(MT_CONN_ON_LPCTL);
	own = own & PCIE_LPCR_HOST_SET_OWN ? PCIE_LPCR_HOST_OWN_SYNC : own & PCIE_LPCR_HOST_CLR_OWN ? 0 : own;
	if (reg(MT_WFSYS_SW_RST_B) & WFSYS_SW_RST_B) reg(MT_WFSYS_SW_RST_B) |= WFSYS_SW_INIT_DONE; else reg(MT_WFSYS_SW_RST_B) = 0;
	reg(MT_CONN_ON_MISC) = MT_TOP_MISC2_FW_N9_RDY;
	reg(MT_TX_RING(MT7921_TXQ_FWDL) + 12) = be->fwdlCpu;
	uint32_t &taken = reg(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12);
	if (taken == be->mcuCpu) return;
	taken = be->mcuCpu;
	if (!be->mcuWaiting) return;
	auto *m = (mt76_connac2_mcu_txd *)be->mcuBufs.va((be->mcuCpu + kMcuRingSize - 1) % kMcuRingSize);
	static const char text[] = "assert";
	auto dies = [&] { for (unsigned i = 0; i < pieces; i++) say(MCU_EVENT_COREDUMP, 0, text, sizeof text); };
	bool now = ++answers == failAt;
	if (now && failFirst) dies();
	uint8_t d[64] = {}; size_t n = 32; uint8_t ext = 0;
	if (m->cid == (MCU_CMD(MCU_CMD_PATCH_SEM_CONTROL) & 0xff)) ext = PATCH_IS_DL;
	if (m->cid == (MCU_CE_CMD(MCU_CE_CMD_GET_NIC_CAPAB) & 0xff) && m->set_query != MCU_Q_NA) {
		d[0] = 1; uint32_t t = MT_NIC_CAP_MAC_ADDR, l = 6; memcpy(d + 4, &t, 4); memcpy(d + 8, &l, 4); memcpy(d + 12, "\x02\x11\x22\x33\x44\x55", 6);
	}
	say(1, m->seq, d, n, ext);
	if (now && !failFirst) dies();
}
static Mt76Backend *make()
{
	memset(regs, 0, sizeof regs); be = nullptr;
	auto *b = (Mt76Backend *)anxwifi_mt76_create((IOService *)pci, (OSObject *)pci, &cl);
	return b;
}
static void end(Mt76Backend *b) { b->up = b->parked = false; b->ctlThread = nullptr; be = nullptr; delete b; }

int main()
{
	kitRegs = regs; kitRegsLen = sizeof regs; kitQuiet = !getenv("LOUD");
	files();
	pci = new IOPCIDevice;
	pci->configWrite16(kIOPCIConfigVendorID, 0x14c3); pci->configWrite16(kIOPCIConfigDeviceID, 0x7961);
	kitOnSleep = card;
	auto start = [&](Mt76Backend *b, unsigned at, bool first, unsigned n) {
		be = b; answers = 0; failAt = at; failFirst = first; pieces = n;
		int r = b->powerOn();
		failAt = 0;
		return r;
	};
	Mt76Backend *b = make();
	NEED(b, "no card: %s", kitLastLog);
	NEED(start(b, 0, false, 0) == kWiFiOK && b->up, "no start: %s", kitLastLog);
	const unsigned all = answers;
	NEED(all > 8, "only %u commands", all);
	b->events = 0; say(MCU_EVENT_COREDUMP, 0, "x", 2);
	NEED(b->events & EV_FW_ERROR, "an assert of a started card is not heard");
	b->powerOff();
	unsigned bad = 0;
	for (unsigned i = 1; i <= all; i++) for (bool first : { true, false }) for (unsigned n : { 1, 20 }) {
		int r = start(b, i, first, n);
		if (r == kWiFiOK || b->up) { if (!bad++) printf("FAIL: the firmware failed at command %u of %u (%s its answer): the card counts as started (%d)\n", i, all, first ? "before" : "after", r); }
		if (r == kWiFiOK) b->powerOff();
		else if (pci->master()) { bad++; printf("FAIL: failed at %u, and the card may still use the bus\n", i); }
		r = start(b, 0, false, 0);
		if (r != kWiFiOK || !b->up) { bad++; printf("FAIL: no start after a failure at command %u (%d): %s\n", i, r, kitLastLog); }
		b->powerOff();
	}
	/* and at the moment any other thread may run: either the start sees it, or the control thread hears it */
	static unsigned turn, turns;
	for (unsigned i = 2, last = 2; i <= last; i++) {        /* (1: the news of before are thrown away) */
		turn = i; turns = 0;
		kitOnUnlock = [](IOLock *l) { if (be && l == be->evLock && ++turns == turn) { say(MCU_EVENT_COREDUMP, 0, "x", 2); if (!be->up) be->events &= ~EV_FW_ERROR; /* as ctlLoop() */ } };
		int r = start(b, 0, false, 0);
		kitOnUnlock = nullptr; last = turns < 2000 ? turns : 2000;
		if (turns >= i && r == kWiFiOK && !(b->events & EV_FW_ERROR)) { if (!bad++) printf("FAIL: the firmware failed at turn %u of %u, and nobody heard it\n", i, turns); }
		if (r == kWiFiOK) b->powerOff();
		if ((r = start(b, 0, false, 0)) != kWiFiOK) { bad++; printf("FAIL: no start after that (%d)\n", r); }
		b->powerOff();
	}
	end(b);
	/* everything refused once */
	kitCalls = 0; kitFail = 0;
	b = make(); NEED(b, "no card");
	NEED(start(b, 0, false, 0) == kWiFiOK, "no start");
	const long calls = kitCalls;
	b->powerOff(); end(b);
	const long dma = kitDmaLive, mem = kitMallocLive;
	unsigned without = 0;
	for (long i = 1; i <= calls; i++) {
		kitCalls = 0; kitFail = i;
		b = make();
		if (b) { without++; if (!b->wl || !b->poller || !b->target || !b->ctlThread) { bad++; printf("FAIL: request %ld refused, and a card with a part missing\n", i); } int r = start(b, 0, false, 0); b->powerOff(); end(b); if (r) { bad++; printf("FAIL: request %ld refused, a card, and it does not start: %s\n", i, kitLastLog); } }
		kitFail = 0;
		if (kitDmaLive != dma || kitMallocLive != mem) { bad++; printf("FAIL: request %ld refused: %ld and %ld pieces kept\n", i, kitDmaLive - dma, kitMallocLive - mem); }
		if (pci->master()) { bad++; printf("FAIL: request %ld refused, and the card may use the bus\n", i); }
		b = make();
		if (!b || start(b, 0, false, 0) != kWiFiOK) { bad++; printf("FAIL: no card after request %ld was refused\n", i); }
		if (b) { b->powerOff(); end(b); }
	}
	{       /* WPA3 and protected management frames: macOS is told so, and not where a switch takes them away */
		WiFiCapabilities c{}; auto *x = make(); x->getCapabilities(&c);
		if (!(c.securities & kWiFiSecWPA3SAE) || !(c.flags & kCapProtectedMgmt)) { bad++; printf("FAIL: WPA3 not offered\n"); }
		kitBootArg = "anxwifi_pmf"; kitBootVal = 0; x = make(); c = {}; x->getCapabilities(&c); kitBootArg = nullptr;
		if ((c.securities & kWiFiSecWPA3SAE) || (c.flags & kCapProtectedMgmt)) { bad++; printf("FAIL: WPA3 offered though switched off\n"); }
	}
	if (bad) { printf("test_start_mt76: %u FAILED\n", bad); return 1; }
	printf("test_start_mt76: ok (%u commands, the firmware fails at each; %ld requests, each refused once, %u of them not needed)\n", all, calls, without);
	return 0;
}
