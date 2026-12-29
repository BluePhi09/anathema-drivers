/*
 * A card that interrupts without end, for the glue of rtw89, rtw88, ath9k and ath10k (rtw89_xnu.cpp) on kit.h: storm.h.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define PAGE_SIZE 4096
#define PAGE_MASK 4095
#include <IOKit/IOLib.h>
static void OSIncrementAtomic(volatile SInt32 *p) { ++*p; } static void OSDecrementAtomic(volatile SInt32 *p) { --*p; }
static bool OSCompareAndSwap(UInt32 a, UInt32 b, volatile UInt32 *p) { return __sync_bool_compare_and_swap(p, a, b); }
static void IOLogv(const char *, va_list) {}
#include "../../src/rtw89/rtw89_xnu.cpp"
/* no machine with a name here: rtw_os_machine() says so before it needs these */
extern "C" { void SHA256Init(SHA2_CTX *) {} void SHA256Update(SHA2_CTX *, const void *, size_t) {} void SHA256Final(u_int8_t *, SHA2_CTX *) {} }
#include "storm.h"
static int frames;
extern "C" {
bool anx_fw_get(const char *, const uint8_t **, size_t *) { return false; }
int rtw_lnx_interrupt(int hard) { int n = hard ? frames : 0; if (hard) frames = 0; return n ? RTW_LNX_WORK | n << 8 : 0; }
void rtw_lnx_worker(int) {} void rtw_lnx_start(void) {} void rtw_lnx_stop(void) {}
unsigned rtw_lnx_reserve(void) { return 0; } void rtw_skb_free_all(void) {} const struct rtw89_fw_image rtw89_fw_images[1] = {};
}

int main()
{
	kitQuiet = !getenv("LOUD");
	auto *pci = new IOPCIDevice;
	auto *o = OSTypeAlloc(AnxRtw89Target); o->initTarget();
	card.pci = pci; card.wl = IOWorkLoop::workLoop(); card.lock = IOLockAlloc(); card.service = [](void *) {}; card.polling = true;
	card.irq = IOInterruptEventSource::interruptEventSource(o, onIrq);
	card.poller = IOTimerEventSource::timerEventSource(o, onTimer);
	int bad = stormTest("rtw89", [](int n) { frames = n; }, [] { return frames; }, pci, card.irq, card.poller, &card.storm);
	/* the driver is taken out in the middle of one */
	pci->configWrite16(0x52, 0x81);
	for (int i = 0; i < 1000; i++) { kitNs += 1000000; if (pci->cfg[0x52] & 1) onIrq(o, card.irq, 20); }
	bool was = pci->cfg[0x52] & 1;
	card.irq->on = true;
	rtw_xnu_detach();
	if (was || !(pci->cfg[0x52] & 1)) { bad++; printf("FAIL rtw89, storm: quiet %d, messages on after detach %d\n", !was, pci->cfg[0x52] & 1); }
	printf(bad ? "%d FAILED\n" : "test_storm_rtw: ok\n", bad);
	return bad != 0;
}
