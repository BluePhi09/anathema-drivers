/*
 * When a card may use the bus (shared/pci_quiet.h), each driver's own source on kit.h, one maker per build (-DINTEL,
 * -DMEDIATEK, -DQUALCOMM, -DREALTEK): off after attach, whatever the firmware left; the card stopped before its interrupt is
 * registered, which switches it on; on at a start only behind the card's reset; off after a failed start, after powerOff()
 * and at sleep, shutdown and restart, and then no start; the same when that comes while a start or stop waits. How far a start
 * gets here: until its firmware should answer.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#if defined(INTEL)
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"
#elif defined(MEDIATEK)
#include "../../src/mt76/Mt76Backend.cpp"
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; } bool anx_fw_need(const char *const *, unsigned) { return true; }
const struct anx_mt76_fw_image anx_mt76_fw_images[1] = {}; const unsigned int anx_mt76_fw_image_count = 0;
const struct anx_fw_pin anx_fw_pins[1] = {}; int anx_fw_pin_index(const char *) { return -1; }
}
#elif defined(QUALCOMM)
#define main lost_main
#include "test_lost_qwx.cpp"
#undef main
extern "C" {
int (*cardScan)(); int qwx_card_scan(qwx_softc *, const uint8_t *, uint8_t, const uint8_t *, int, int) { return cardScan ? cardScan() : 1; } void qwx_card_reg_update(qwx_softc *) {}
int qwx_card_switch(qwx_softc *, uint8_t) { return 1; } int qwx_card_bss(qwx_softc *, const qwx_bss_params *) { return 1; } void qwx_card_dead(qwx_softc *) {}
int qwx_card_auth(qwx_softc *, const qwx_join *) { return 1; } int qwx_card_assoc(qwx_softc *) { return 1; } int qwx_card_run(qwx_softc *, uint16_t) { return 1; }
int qwx_card_channel_ok(qwx_softc *, uint8_t) { return cardScan != nullptr; }
}
#else
#define PAGE_SIZE 4096
#define PAGE_MASK 4095
#include <IOKit/IOLib.h>
static void OSIncrementAtomic(volatile SInt32 *p) { ++*p; } static void OSDecrementAtomic(volatile SInt32 *p) { --*p; }
static bool OSCompareAndSwap(UInt32 a, UInt32 b, volatile UInt32 *p) { return __sync_bool_compare_and_swap(p, a, b); }
static void IOLogv(const char *, va_list) {}
#include "../../src/rtw89/rtw89_xnu.cpp"
/* no machine with a name here: rtw_os_machine() says so before it needs these */
extern "C" { void SHA256Init(SHA2_CTX *) {} void SHA256Update(SHA2_CTX *, const void *, size_t) {} void SHA256Final(u_int8_t *, SHA2_CTX *) {} }
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
int rtw_lnx_interrupt(int) { return 0; } void rtw_lnx_worker(int) {} void rtw_lnx_start(void) {} void rtw_lnx_stop(void) {}
unsigned rtw_lnx_reserve(void) { return 0; } extern "C" void rtw_os_dma_free(void *); static void *mem; void rtw_skb_free_all(void) { if (mem) rtw_os_dma_free(mem); mem = nullptr; } const struct rtw89_fw_image rtw89_fw_images[1] = {};
}
#endif

#include "two.h"
#include "power_gone.h"

static IOPCIDevice *pci;
#if defined(REALTEK)
/* The driver goes while the card interrupts without end: afterwards the card can send nothing, by message or wire, whatever it
 * answers meanwhile; polling is over, also when the timer runs at that moment; and the next start has its interrupt */
static void quietAfter(const char *name, bool storm, UInt16 (*answers)(int, UInt16), bool fromStart = false, bool runs = true, bool deaf = false, bool ended = false)
{
	enum { kMsi = 0x50 };
	memset(pci->cfg, 0, sizeof pci->cfg);
	pci->configWrite16(kIOPCIConfigVendorID, 0x10ec);
	pci->cfg[0x34] = 0x40; pci->cfg[0x40] = 1; pci->cfg[0x41] = kMsi; pci->cfg[kMsi] = 5;
	pci->configWrite16(kMsi + 2, 0x80);
	pci->configWrite16(kIOPCIConfigCommand, 2);
	auto was = kitOnMsi;
	kitOnMsi = [] { pci->cfg[kMsi + 2] |= 1; pci->cfg[kIOPCIConfigCommand + 1] |= 4; };
	/* (what macOS 27.3 leaves behind: read from the card's configuration space after an unload) */
	kitOnRemove = [](IOEventSource *s) { if (s == card.irq) { pci->cfg[kMsi + 2] &= ~1; pci->cfg[kIOPCIConfigCommand + 1] &= ~4; } };
	if (fromStart) kitCfg = answers;
	KIT_CHECK(rtw_xnu_attach(pci, [](void *) {}, nullptr), "%s: no card", name);
	kitOnMsi = was;
	KIT_CHECK(pci->cfg[kMsi + 2] & 1, "%s: no messages while the driver runs", name);
	uint64_t bus; int live = kitDmaLive;
	KIT_CHECK(rtw_os_dma_alloc(4096, &bus, &mem) && kitDmaLive == live + 1, "%s: no memory", name);
	if (runs) rtw_xnu_run(true);
	rtw_os_bus_master(nullptr, true);
	if (storm) {
		onIrq(nullptr, nullptr, 10000);
		KIT_CHECK(card.storm.end && !(pci->cfg[kMsi + 2] & 1), "%s: the storm goes on", name);
	}
	kitCfg = answers;
	rtw_xnu_run(false);
	onTimer(nullptr, nullptr);              /* (it was past its look at POLLING when that came, and set itself once more) */
	KIT_CHECK(!card.poller->due, "%s: polling goes on when the driver goes", name);
	kitCfgDeaf = deaf; pci->inactive = ended;       /* (ended: taken out in order, and the card still has power) */
	card.threads = 0; rtw_xnu_detach();
	kitCfgDeaf = pci->inactive = false;
	/* only a card that says it is off the bus gives its memory back: another one may still write to it */
	bool keeps = (answers || deaf) && runs;
	KIT_CHECK(kitDmaLive == live + keeps, "%s: its memory was %s", name, keeps ? "given away" : "lost");
	kitCfg = nullptr; kitOnRemove = nullptr;
	uint16_t c = pci->configRead16(kIOPCIConfigCommand);
	if (deaf) return;                        /* (nothing can be done about its bus mastering) */
	KIT_CHECK((c & 0x404) == 0x400, "%s: command %#x when the driver is gone: %s", name, c, c & 4 ? "transfers and messages" : "its wire");
}
#else
/* The same for the other three, each also with a card that is taken out in order (macOS has ended its device: the driver's own
 * way to the configuration space is closed, the card has power). MAKE gives a driver whose card RUNS (it was told where our memory is) or never did */
template <class M> static void goes(const char *maker, M make)
{
	static auto ones = [](int, UInt16) -> UInt16 { return 0xffff; };
	static auto zero = [](int, UInt16) -> UInt16 { return 0; };
	static auto odd = [](int, UInt16) -> UInt16 { static uint32_t x = 1; x = x * 1103515245 + 12345; return (UInt16)(x >> 16); };
	/* (no wire: the bit that switches it off may stay 0) */
	static auto wireless = [](int o, UInt16 v) -> UInt16 { return o == kIOPCIConfigCommand ? v & ~0x400 : v; };
	struct { const char *name; UInt16 (*answers)(int, UInt16); bool deaf, off; } const cases[] = {
		{ "a card that answers", nullptr, false, true }, { "a card without a wire", wireless, false, true },
		{ "a card that is gone", ones, false, false }, { "a card that answers zeros", zero, false, false },
		{ "a card that answers nonsense", odd, false, false }, { "a card that takes no orders", nullptr, true, false },
	};
	auto master = kitOnMaster;
	for (auto &c : cases)
		for (int runs = 0; runs < 2; runs++) for (int ended = 0; ended < 2; ended++) {
			long before = kitDmaLive;
			auto *b = make(runs);
			long has = kitDmaLive;
			KIT_CHECK(!runs || has > 0, "%s: a card that ran without memory", maker);
			pci->cfg[kIOPCIConfigCommand] |= 4;
			/* (what macOS 27.3 leaves behind: messages off, the wire on) */
			kitOnRemove = [](IOEventSource *) { pci->cfg[kIOPCIConfigCommand + 1] &= ~4; };
			kitOnMaster = nullptr;
			kitCfg = c.answers; kitCfgDeaf = c.deaf; pci->inactive = ended;
			delete b;
			pci->inactive = false;
			kitCfg = nullptr; kitCfgDeaf = false; kitOnRemove = nullptr; kitOnMaster = master;
			long want = runs && !c.off ? has : before;
			KIT_CHECK(kitDmaLive == want, "%s, %s, %s%s: %ld pieces of memory left, not %ld", maker, c.name, runs ? "ran" : "never ran", ended ? ", taken out" : "", kitDmaLive, want);
			uint16_t v = pci->configRead16(kIOPCIConfigCommand);
			KIT_CHECK(c.deaf || (v & 0x404) == 0x400, "%s, %s: command %#x when the driver is gone: %s", maker, c.name, v, v & 4 ? "transfers and messages" : "its wire");
		}
}
#endif
static int ons, offs, msis;
static bool stopped;                    /* the card was reset (Realtek: its transfers stopped) and got nothing since */
static uint32_t reg(uint32_t a) { uint32_t v; memcpy(&v, kitRegs + a, 4); return v; }
static void put(uint32_t a, uint32_t v) { memcpy(kitRegs + a, &v, 4); }
#define NEED(c, ...) KIT_CHECK(c, __VA_ARGS__)
#define OFF(when) NEED(!pci->master(), "bus mastering is on %s", when)

#if !defined(REALTEK)
template <class B> static void downFor(B *b, volatile bool *up, UInt32 what, const char *name)
{
	NEED(kitSleepWake, "nobody listens for %s", name);
	*up = true;
#if defined(MEDIATEK)
	b->dmaOn = true;
#endif
	pci->cfg[kIOPCIConfigCommand] |= 4;
	sleepWakeNote n = { 30000000 };
	kitSleepWake(kitSleepWakeOf, nullptr, what, nullptr, &n, sizeof n);
	OFF(name);
	NEED(!*up && n.returnValue == 0, "%s: the card is not stopped", name);
	int before = ons;
	NEED(b->powerOn() != kWiFiOK && ons == before, "%s: a start all the same", name);
	OFF(name);
	kitSleepWake(kitSleepWakeOf, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
}
template <class B> static void allDowns(B *b)
{
	downFor(b, &b->up, kIOMessageSystemWillSleep, "at sleep");
	downFor(b, &b->up, kIOMessageSystemWillPowerOff, "at shutdown");
	downFor(b, &b->up, kIOMessageSystemWillRestart, "at a restart");
}

/* the news comes on macOS's thread at wait N of a start or, STOPS, of powerOff(); HANGS: that wait takes longer than macOS may be held up */
template <class B> static bool downDuring(B *of, int n, bool hangs, bool stops = false)
{
	static B *b; b = of; static bool inside;
	static UInt32 what; what = n % 3 == 1 ? kIOMessageSystemWillSleep : n % 3 ? kIOMessageSystemWillPowerOff : kIOMessageSystemWillRestart;
	static bool told; told = false;
	static uint64_t took; took = 0;
	static void (*slept)(); static void (*master)(bool);
	slept = kitOnSleep; master = kitOnMaster;
	kitOnSleep = [] { slept(); twoSlept(); if (!twoSecond && twoWaits >= 5) b->ctlBusy = false; };
	kitOnMaster = [](bool on) { NEED(!on || !told, "wait %d: bus mastering on after macOS went on", twoWaits); master(on); };
	b->slept = false;
	twoBegin(n, [] {
		uint64_t t = kitNs;
		sleepWakeNote note = { 30000000 };
		kitSleepWake(kitSleepWakeOf, nullptr, what, nullptr, &note, sizeof note);
		OFF("when macOS goes on during a start or stop");
		NEED(!inside || twoHangs || kitNs - t >= 5000000000ull, "wait %d: macOS goes on at once, and the start or stop still runs", twoAt);
		told = true; took = kitNs - t;
	}, hangs);
	int r = 0; inside = true;
	if (stops) { b->up = b->ctlBusy = true; b->powerOff(); b->ctlBusy = false; }    /* the control thread needs a while */
	else r = b->powerOn();
	inside = false;
	bool came = twoEnd();
	kitOnSleep = slept; kitOnMaster = master;
	if (came) {
		OFF("after a start during which the machine went down");
		NEED(told && !b->up, "wait %d: the card runs while the machine sleeps (%d)", n, r);
		NEED(took < 16000000000ull, "wait %d: macOS was held up for %llu ms", n, took / 1000000ull);
		b->events = 0;
		kitSleepWake(kitSleepWakeOf, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
		NEED(!b->asleep && (b->events & EV_WOKE || (stops && !hangs)), "wait %d: the front end does not hear of the waking", n);
		b->events = 0;
	} else {
		b->powerOff();
	}
	return came;
}
template <class B> static void downsDuring(B *b)
{
	int last = 0, count = 0;
	for (int hangs = 0; hangs < 2; hangs++)
		for (int n = 1; downDuring(b, n, hangs); n += 1 + n / 8) { last = n; count++; }
	NEED(count > 4, "a start has no waits");
	int stops = 0;
	for (int hangs = 0; hangs < 2; hangs++)
		for (int n = 1; downDuring(b, n, hangs, true); n += 1 + n / 8) stops++;
	NEED(stops > 1, "a stop has no waits");
	/* the front end asks for a start in the middle of the sleep, for a card that was off before: refused, and made up for */
	b->up = b->slept = false; b->events = 0;
	kitSleepWake(kitSleepWakeOf, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
	NEED(b->powerOn() != kWiFiOK, "a start while the machine sleeps");
	kitSleepWake(kitSleepWakeOf, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
	NEED(b->events & EV_WOKE, "a start that sleep refused is forgotten");
	b->events = 0;
	printf("sleep during a start: %d times, up to wait %d; during a stop: %d times\n", count, last, stops);
}
#endif

#ifndef MASTER_MAIN
#define MASTER_MAIN main                /* (test_thread_end.cpp has its own) */
#endif
int MASTER_MAIN()
{
	kitQuiet = true;
	kitOnMsi = [] { msis++; NEED(stopped, "the interrupt is registered with the card not stopped"); };
	kitOnMaster = [](bool on) { on ? ons++ : offs++; NEED(!on || stopped, "bus mastering on before the card's reset"); };
#if defined(INTEL)
	for (const FakeCard &c : kCards) {
		FakeClient cl;
		pci = fakePci(c);
		pci->cfg[kIOPCIConfigCommand] |= 4;
		msis = ons = 0; stopped = false;
		kitOnSleep = [] { if (reg(CSR_RESET) & CSR_RESET_REG_FLAG_SW_RESET) stopped = true; };
		auto *b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		NEED(b && msis == 1, "%s: no backend", c.name);
		OFF("after attach");
		stopped = false; put(CSR_RESET, 0);
		NEED(b->powerOn() != kWiFiOK && ons == 1, "%s: on %d times in a start", c.name, ons);
		OFF("after a failed start");
		NEED(powerGone(b, pci), "%s: a slot without power for a moment: no configuration afterwards", c.name);
		allDowns(b);
		downsDuring(b);
		ons = 0; b->blockRadio(kRadioSwitchedOff);      /* a stopped card still reports its radio switch */
		NEED(ons == 1 && pci->master(), "%s: the radio switch cannot report", c.name);
		b->powerOff();
		OFF("after powerOff() with the radio off");
		pci->cfg[kIOPCIConfigCommand] |= 4;
		b->quitting = true; b->ctlRunning = false; delete b;
		OFF("when the driver goes");
		goes(c.name, [&](bool runs) {
			pci = fakePci(c);
			stopped = false;
			auto *n = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
			NEED(n, "%s: no backend", c.name);
			if (runs) NEED(n->powerOn() != kWiFiOK && n->ran, "%s: it did not run", c.name);
			if (c.device == 0x2526) {
				auto &last = ((IwlGen1Backend *)n)->paging[NUM_OF_FW_PAGING_BLOCKS - 1];        /* (taken from the first answer of the firmware on) */
				NEED(n->allocDma(last, 4096), "no memory");
			}
			n->quitting = true; n->ctlRunning = false;       /* (no thread runs here: the driver would wait for its end for ever) */
			return n;
		});
	}
#elif defined(MEDIATEK)
	static uint8_t regs[0x200000] __attribute__((aligned(4096)));
	kitRegs = regs; kitRegsLen = sizeof regs;
	static Mt76Backend *b; static WiFiBackendClient *cl;
	pci = new IOPCIDevice; pci->cfg[kIOPCIConfigCommand] = 4;
	b = new Mt76Backend((IOService *)pci, pci, cl, 0x7961);
	/* the chip: who owns it, its reset, and a full DMA engine register file that never says busy */
	kitOnSleep = [] {
		uint32_t own = b->rd(MT_CONN_ON_LPCTL) & 3, rst = b->rd(MT_WFSYS_SW_RST_B);
		if (own == PCIE_LPCR_HOST_SET_OWN) b->wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_OWN_SYNC | PCIE_LPCR_HOST_SET_OWN);
		if (own == PCIE_LPCR_HOST_CLR_OWN) b->wr(MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
		if (!(rst & WFSYS_SW_RST_B)) stopped = true;
		b->wr(MT_WFSYS_SW_RST_B, rst | WFSYS_SW_INIT_DONE);
	};
	b->regs = regs; b->remapLock = IOSimpleLockAlloc(); b->wr(MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B | WFSYS_SW_INIT_DONE);       /* it runs, left so by the firmware */
	static uint8_t junk[64]; static const struct anx_mt76_fw_image img = { "x", junk, sizeof junk };
	b->patchFile = b->ramFile = &img;
	NEED(b->attach() && msis == 1, "no backend");
	OFF("after attach");
	kitOnMaster = [](bool on) {
		on ? ons++ : offs++;
		if (!on) return;
		NEED(stopped, "bus mastering on before the card's reset");
		for (auto &r : b->rx) NEED(b->rd(r.reg) == (uint32_t)r.desc.pa, "bus mastering on, ring 0x%x is not ours", r.reg);
	};
	stopped = false;
	NEED(b->powerOn() != kWiFiOK && ons == 1, "on %d times in a start", ons);
	OFF("after a failed start");
	NEED(powerGone(b, pci), "a slot without power for a moment: no configuration afterwards");
	allDowns(b);
	downsDuring(b);
	b->parked = b->dmaOn = true; pci->cfg[kIOPCIConfigCommand] |= 4;
	b->stopDevice(); b->parked = false;
	OFF("after stopDevice()");
	pci->cfg[kIOPCIConfigCommand] |= 4;
	b->ctlThread = nullptr; delete b;
	OFF("when the driver goes");
	kitOnMaster = nullptr;
	goes("MediaTek", [&](bool runs) {
		pci = new IOPCIDevice; pci->configWrite16(kIOPCIConfigVendorID, 0x14c3);
		memset(regs, 0, sizeof regs);
		b = new Mt76Backend((IOService *)pci, pci, cl, 0x7961);
		b->regs = regs; b->remapLock = IOSimpleLockAlloc(); b->wr(MT_WFSYS_SW_RST_B, WFSYS_SW_RST_B | WFSYS_SW_INIT_DONE);
		b->patchFile = b->ramFile = &img;
		NEED(b->attach(), "no backend");
		if (runs) NEED(b->powerOn() != kWiFiOK && b->ran, "it did not run");
		b->ctlThread = nullptr;
		return b;
	});
#elif defined(QUALCOMM)
	static uint8_t regs[0x200000] __attribute__((aligned(4096)));
	kitRegs = regs; kitRegsLen = sizeof regs;
	FakeClient cl;
	pci = new IOPCIDevice; pci->cfg[kIOPCIConfigCommand] = 4;
	auto *b = new QwxBackend((IOService *)pci, pci, &cl);
	card.b = b;
	kitOnSleep = [] { if (reg(0x3008) & 1) stopped = true; };
	b->attach();                            /* (the stand-in chip code has no card to give) */
	NEED(msis == 1, "no interrupt");
	NEED(!(reg(0x3008) & 1), "the card stays in reset");
	OFF("after attach");
	kitSleepWake = nullptr;
	if (!b->card) { b->card = &card; b->sleepWake = registerPrioritySleepWakeInterest(QwxBackend::onSleepWake, b); }
	static int fails; fails = EIO; static QwxBackend *on; on = b;
	cardUp = [] { OFF("before the card's reset"); qwx_glue_bus_master(on); NEED(pci->master(), "the chip code cannot switch it on"); return fails; };
	NEED(b->powerOn() != kWiFiOK && ons == 1, "on %d times in a start", ons);
	OFF("after a failed start");
	fails = 0;
	NEED(b->powerOn() == kWiFiOK && pci->master(), "no start");
	b->powerOff();
	OFF("after powerOff()");
	NEED(powerGone(b, pci) && b->isPoweredOn(), "a slot without power for a moment: no configuration afterwards");
	b->powerOff();
	allDowns(b);
	cardUp = [] { for (int i = 0; i < 40; i++) { if (i == 5) qwx_glue_bus_master(on); IOSleep(10); } return fails; };
	downsDuring(b);
	fails = EIO;
	downsDuring(b);
	/* the firmware gives up: the control thread stops the card, and tells the front end last (which ends the thread here) */
	b->up = true; pci->cfg[kIOPCIConfigCommand] |= 4;
	cl.fatal = [](int) { OFF("after a firmware error"); on->quitting = true; };
	b->post(EV_FW_ERROR); b->ctlLoop();
	NEED(on->quitting, "nobody hears of the firmware error");
	cl.fatal = nullptr;
	pci->cfg[kIOPCIConfigCommand] |= 4;
	b->ctlThread = nullptr; delete b;
	OFF("when the driver goes");
	kitOnMaster = nullptr;
	while (DmaMem *d = takeKept(0, 0, true)) dropDma(d);
	auto qualcomm = [&](bool runs) {
		pci = new IOPCIDevice; pci->configWrite16(kIOPCIConfigVendorID, 0x17cb);
		auto *n = new QwxBackend((IOService *)pci, pci, &cl);
		card.b = n;
		n->attach();
		uint64_t pa; void *h = nullptr;
		NEED(qwx_os_dma_alloc(8192, 4096, &pa, &h) && h, "no memory");
		if (runs)
			qwx_glue_bus_master(n);
		qwx_os_dma_free(h);                     /* (qwx_card_detach() does it) */
		n->ctlThread = nullptr;
		return n;
	};
	goes("Qualcomm", qualcomm);
	NEED(keptKB() == 8 && kitDmaLive == 1, "%u KB kept, not 8", keptKB());
	delete qualcomm(false);                 /* the card answers again */
	NEED(!keptKB(), "%u KB kept from a card that is off the bus", keptKB());
#else
	static uint8_t regs[0x20000] __attribute__((aligned(4096)));
	kitRegs = regs; kitRegsLen = sizeof regs;
	pci = new IOPCIDevice; pci->cfg[kIOPCIConfigCommand] = 4;
	put(0x1000, 1u << 15 | 1u << 7);
	kitOnSleep = [] { uint32_t v = reg(0x1000); if ((v & 1u << 17) && !(v & (1u << 15 | 1u << 7))) stopped = true; };
	NEED(rtw_xnu_attach(pci, [](void *) {}, nullptr) && msis == 1, "no card");
	OFF("after attach");
	rtw_xnu_run(true);
	OFF("before the card has our rings");
	rtw_os_bus_master(nullptr, true);
	NEED(pci->master(), "the chip code cannot switch it on");
	rtw_xnu_run(false);
	OFF("after powerOff()");
	rtw_os_bus_master(nullptr, true);
	OFF("for a start that goes on after the machine went down");
	rtw_xnu_run(true); rtw_os_bus_master(nullptr, true);
	card.threads = 0; rtw_xnu_detach();
	OFF("when the driver goes");
	auto ones = [](int, UInt16) -> UInt16 { return 0xffff; };
	auto zero = [](int, UInt16) -> UInt16 { return 0; };
	auto odd = [](int, UInt16) -> UInt16 { static uint32_t x = 1; x = x * 1103515245 + 12345; return (UInt16)(x >> 16); };
	for (int storm = 0; storm < 2; storm++) {
		quietAfter("a card that answers", storm, nullptr);
		quietAfter("a card that is gone", storm, ones);
		quietAfter("a card that answers zeros", storm, zero);
		for (int i = 0; i < 20; i++) quietAfter("a card that answers nonsense", storm, odd);
	}
	quietAfter("nonsense from the start", false, odd, true);
	quietAfter("gone from the start", false, ones, true);
	quietAfter("gone and never started", false, ones, true, false);
	quietAfter("a card that takes no orders", false, ones, false, true, true);
	for (int storm = 0; storm < 2; storm++) {
		quietAfter("taken out, a card that answers", storm, nullptr, false, true, false, true);
		quietAfter("taken out, a card that is gone", storm, ones, false, true, false, true);
		for (int i = 0; i < 20; i++) quietAfter("taken out, a card that answers nonsense", storm, odd, false, true, false, true);
	}
	quietAfter("taken out, a card that takes no orders", false, nullptr, false, true, true, true);
#endif
	printf("test_master: ok (%d times on, %d times off)\n", ons, offs);
	return 0;
}
