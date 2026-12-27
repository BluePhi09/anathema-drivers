/*
 * The driver goes (unload, card pulled) while its own thread is in a step on a card that has stopped answering
 * (shared/thread_end.h): from every wait of that step on, the driver's own source on kit.h with a second thread that deletes
 * it. The delete may end only after the thread has: what comes after that is freed memory (ASan sees it too). And it may not
 * take long. One maker per build (-DMEDIATEK, -DQUALCOMM), the made-up cards are test_master.cpp's.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define MASTER_MAIN master_main
#include "test_master.cpp"

#if defined(MEDIATEK)
typedef Mt76Backend Driver;
struct FakeClient : WiFiBackendClient {
	void wifiScanResult(const WiFiScanResult &) override {} void wifiScanDone(int) override {} void wifiLinkChanged(uint32_t, int) override {}
	void wifiRxPacket(const uint8_t *, size_t) override {} void wifiFatalError(int) override {} void wifiTxSpace() override {}
};
#else
typedef QwxBackend Driver;
template <class D> static auto running(D *d) -> decltype((void *)&d->ctlRunning) { return (void *)&d->ctlRunning; }
static void *running(...) { return nullptr; }                   /* (a driver from before thread_end.h) */
#endif
static FakeClient client;
static Driver *b;
static volatile bool ended, deleted, waits;
static uint64_t asked, took, most;
static int inStep;                                              /* deletes while a command was waiting for its answer */

static Driver *make()
{
	pci = new IOPCIDevice; pci->cfg[kIOPCIConfigCommand] = 4;
	kitSleepWake = nullptr;
#if defined(MEDIATEK)
	static uint8_t junk[64]; static const struct anx_mt76_fw_image img = { "x", junk, sizeof junk };
	auto *n = new Driver((IOService *)pci, pci, &client, 0x7961);
	n->regs = kitRegs; n->remapLock = IOSimpleLockAlloc(); n->patchFile = n->ramFile = &img;
	n->wr(MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B | WFSYS_SW_INIT_DONE);
	b = n;
	NEED(n->attach(), "no backend");
	n->dmaOn = true;
#else
	auto *n = new Driver((IOService *)pci, pci, &client);
	card.b = b = n;
	n->attach();
	n->card = &card;
	/* a scan of ten commands, none of them answered in five seconds (kit.h wakes a sleeper after each ms) */
	cardScan = [] {
		waits = true;
		for (int i = 0; i < 10; i++)
			for (uint64_t end = kitNs + 5000000000ull; kitNs < end && !qwx_os_tsleep(b, &card, "command", end - kitNs);) {}
		return EIO;
	};
	kernel_thread_start(nullptr, nullptr, &n->ctlThread);           /* attach() has no card and stops before it */
	if (void *flag = running(n)) *(volatile bool *)flag = true;
#endif
	n->up = true;
	return n;
}

/* the delete at wait N of the driver's thread. False: that wait is more than two minutes away */
static bool at(int n)
{
	ended = deleted = false; took = 0;
	make();
#if defined(MEDIATEK)
	b->linkState = kLinkUp; b->bssSet = b->staAdded = true; b->post(EV_DEAUTH); /* the link ends: commands of three seconds each */
#else
	WiFiScanRequest q = {};
	q.nChannels = 1; q.channels[0] = 1;
	NEED(b->startScan(q) == kWiFiOK, "no scan");
#endif
	void (*world)() = kitOnSleep;
	static void (*passes)(); passes = world;
	static uint64_t began; began = kitNs;
	kitOnSleep = [] {
		if (passes && !deleted) passes();
		twoSlept();
		if (!twoSecond) {
			NEED(!deleted, "the driver is gone and its thread still runs");
		}
	};
	twoBegin(n, [] {
		asked = kitNs;
#if defined(MEDIATEK)
		inStep += b->mcuLock->held || b->mcuSeq;
#else
		inStep += waits;
#endif
		delete b;
		took = kitNs - asked; deleted = true;
		NEED(ended, "the driver did not wait for its thread's end");
	});
	kitThread = (thread_t)32;
	Driver::ctlMain(b, 0);
	kitThread = (thread_t)16;
	ended = true;
	bool more = kitNs - began < 120000000000ull;
	twoEnd();
	kitOnSleep = world;
	if (took > most) most = took;
	waits = false;
	return more;
}

int main()
{
	kitQuiet = true;
	static uint8_t regs[0x200000] __attribute__((aligned(4096)));
	kitRegs = regs; kitRegsLen = sizeof regs;
#if defined(MEDIATEK)
	/* takes the commands and says nothing; its owner and its reset work */
	kitOnSleep = [] {
		uint32_t own = b->rd(MT_CONN_ON_LPCTL) & 3, rst = b->rd(MT_WFSYS_SW_RST_B);
		if (own == PCIE_LPCR_HOST_SET_OWN) b->wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_OWN_SYNC | PCIE_LPCR_HOST_SET_OWN);
		if (own == PCIE_LPCR_HOST_CLR_OWN) b->wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
		b->wr(MT_WFSYS_SW_RST_B, rst | WFSYS_SW_INIT_DONE);
		b->wr(MT_TX_RING(MT7921_TXQ_MCU_WM) + 12, b->rd(MT_TX_RING(MT7921_TXQ_MCU_WM) + 8));
	};
#else
	kitOnSleep = [] {};
#endif
	int count = 0, last = 0;
	for (int n = 1; at(n) && n < 60000; n += 1 + n / 6) { last = n; count++; }
	NEED(count > 20 && inStep > 20, "only %d moments, %d in the step", count, inStep);
	NEED(most < 5000000000ull, "a delete took %llu ms", most / 1000000ull);
	printf("%s: deleted at %d moments, up to wait %d, of a step on a silent card: at most %llu ms\n",
#if defined(MEDIATEK)
	    "MediaTek",
#else
	    "Qualcomm",
#endif
	    count, last, most / 1000000ull);
	return 0;
}
