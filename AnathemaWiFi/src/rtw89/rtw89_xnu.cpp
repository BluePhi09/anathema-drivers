/*
 * rtw89_xnu.cpp: the rtw_os_* functions of rtw89_os.h on macOS, and the threads that run Realtek's code: the interrupt
 * thread (a work loop of our own) and the two that work off its queues.
 *
 * One lock, the card lock, is held whenever that code runs. It is a mutex, so holding it while waiting for memory is fine;
 * whatever sleeps on purpose gives it up (rtw_os_sleep_us, rtw_os_wait).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/random.h>
#include <libkern/OSAtomic.h>
#include <string.h>

#include "rtw89_xnu.h"
#include "../crypto/obsd_compat.h"		/* our own copy's names: the kernel has no SHA256Init */
extern "C" {
#include "../crypto/sha2.h"
}
#include "rtw89_sta.h"
#include "../../../shared/dma_low.h"
#include "../../../shared/fw_file.h"
#include "../../../shared/irq_storm_wifi.h"
#include "../../../shared/pci_quiet.h"

#define LOG(fmt, ...) IOLog("AnathemaWiFi: " fmt "\n", ##__VA_ARGS__)
extern "C" uint64_t rtw_os_now_ns(void);

/* IOKit's event sources want an OSObject */
class AnxRtw89Target : public OSObject {
	OSDeclareDefaultStructors(AnxRtw89Target)
public:
	bool initTarget() { return OSObject::init(); }
};
OSDefineMetaClassAndStructors(AnxRtw89Target, OSObject)

namespace {

struct Os {
	IOPCIDevice *pci;
	IOMemoryMap *map;
	IOWorkLoop *wl;
	IOInterruptEventSource *irq, *soft;
	IOTimerEventSource *poller;
	AnxRtw89Target *target;
	IOLock *lock;
	void (*service)(void *);
	void *ctx;
	volatile SInt32 threads;
	volatile bool polling;
	bool irqDead;
	bool ran;               /* it was told where our memory is */
	bool loose;             /* it may go on writing to memory after we left */
	uint32_t kept;          /* KB left to it */
	uint32_t irqs, polled;
	AnaStorm storm;
} card;

volatile UInt32 taken;

enum { kPollMs = 100, kPollOnlyMs = 5 };

struct DmaMem { IOBufferMemoryDescriptor *md; IODMACommand *cmd; };

/* the interrupt thread. HARD: there is or may be an interrupt to look at. How much there was to do */
uint32_t work(bool hard)
{
	uint32_t r, all = 0;
	do {
		IOLockLock(card.lock);
		r = rtw_lnx_interrupt(hard);
		IOLockUnlock(card.lock);
		hard = false;
		all += r >> 8;
		card.service(card.ctx);
	} while (r & RTW_LNX_MORE);
	return all;
}

/* COUNT: macOS makes one call of the interrupts that came since the last one */
void onIrq(OSObject *, IOInterruptEventSource *, int count)
{
	card.irqs++;
	uint32_t found = work(true);
	if (card.polling && anaStormCount(&card.storm, rtw_os_now_ns(), count, found, card.pci, card.irq)) {
		card.poller->setTimeoutMS(1);
		if (card.storm.times == 1)
			LOG("the card interrupts without end: polling for %d s each time", kAnaStormSeconds);
	}
}

/* rtw_os_kick(): the driver scheduled its poll function from another thread; rtw_xnu_kick(): there are events */
void onSoft(OSObject *, IOInterruptEventSource *, int) { work(false); }

/* a backstop for a lost interrupt, and the only way without one */
void onTimer(OSObject *, IOTimerEventSource *)
{
	/* a card that was kept from interrupting may do so again before the look, or what comes in between is lost */
	bool storming = anaStormTick(&card.storm, rtw_os_now_ns(), card.pci, card.irq);
	if (work(true) && ++card.polled >= 20 && card.irq && !card.irqDead && !card.irqs) {
		/* (an interrupt that never comes must not go unnoticed behind this) */
		card.irqDead = true;
		LOG("the card has had work %u times and never interrupted: polling only", card.polled);
	}
	if (card.polling)
		card.poller->setTimeoutMS(storming ? 1 : card.irq && !card.irqDead ? kPollMs : kPollOnlyMs);
}

void worker(void *which, wait_result_t)
{
	IOLockLock(card.lock);
	rtw_lnx_worker(which != nullptr);
	IOLockUnlock(card.lock);
	OSDecrementAtomic(&card.threads);
	thread_terminate(current_thread());
}

uint64_t deadlineIn(uint64_t ns)
{
	uint64_t t, at;
	nanoseconds_to_absolutetime(ns, &t);
	clock_absolutetime_interval_to_deadline(t, &at);
	return at;
}

#ifdef RTW_XNU_CHIP_H                           /* other chips on the same glue (rtw88) */
#include RTW_XNU_CHIP_H
#else
constexpr size_t kBarNeeded = 0x20000;
constexpr uint8_t kBar = kIOPCIConfigBaseAddress2;
constexpr const char *kMaker = "Realtek";

/* the card's transfers off (R_AX_HAXI_INIT_CFG1: B_AX_STOP_AXI_MST, B_AX_RXHCI_EN_V1, B_AX_TXHCI_EN_V1) */
void haltTransfers(volatile uint8_t *bar)
{
	volatile uint32_t *haxi = (volatile uint32_t *)(bar + 0x1000);
	uint32_t was = *haxi;
	if (was != 0xffffffff) {
		*haxi = (was | 1u << 17) & ~(1u << 15 | 1u << 7);
		(void)*haxi;
		IOSleep(1);
	}
}
#endif

bool start()
{
	card.lock = IOLockAlloc();
	card.wl = IOWorkLoop::workLoop();
	card.target = OSTypeAlloc(AnxRtw89Target);
	if (!card.lock || !card.wl || !card.target || !card.target->initTarget())
		return false;
	anaPCIQuiet(card.pci);                  /* (on: rtw89_pci_ops_mac_pre_init_ax()) */
	card.pci->setMemoryEnable(true);
	card.map = card.pci->mapDeviceMemoryWithRegister(kBar);
	if (!card.map || card.map->getLength() < kBarNeeded) {
		LOG("no usable BAR%u (%llu bytes)", (kBar - kIOPCIConfigBaseAddress0) / 4u, card.map ? (unsigned long long)card.map->getLength() : 0ULL);
		return false;
	}
	/* registering a message interrupt switches bus mastering on, and the card may hold the rings of an earlier system */
	haltTransfers((volatile uint8_t *)card.map->getVirtualAddress());
	/* before the card's own interrupt: whatever that starts may kick */
	card.soft = IOInterruptEventSource::interruptEventSource(card.target, onSoft);
	card.poller = IOTimerEventSource::timerEventSource(card.target, onTimer);
	if (!card.soft || card.wl->addEventSource(card.soft) != kIOReturnSuccess || !card.poller ||
	    card.wl->addEventSource(card.poller) != kIOReturnSuccess)
		return false;
	card.soft->enable();
	int index = -1;
	for (int i = 0, type = 0; card.pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if ((type & kIOInterruptTypePCIMessaged) && index < 0)
			index = i;
	if (index >= 0) {
		card.irq = IOInterruptEventSource::interruptEventSource(card.target, onIrq, card.pci, index);
		if (!card.irq || card.wl->addEventSource(card.irq) != kIOReturnSuccess) {
			LOG("cannot use interrupt source %d: polling only", index);
			OSSafeReleaseNULL(card.irq);
		} else {
			card.irq->enable();
		}
	} else {
		LOG("no message-signalled interrupt: polling only");
	}
	anaPCIQuiet(card.pci);
	rtw_lnx_start();
	for (uintptr_t i = 0; i < 2; i++) {
		thread_t t;
		OSIncrementAtomic(&card.threads);
		if (kernel_thread_start(worker, (void *)i, &t) != KERN_SUCCESS) {
			OSDecrementAtomic(&card.threads);
			return false;
		}
		thread_deallocate(t);
	}
	return true;
}

} /* namespace */

void rtw_xnu_reserve(void)
{
	if (!OSCompareAndSwap(0, 1, &taken))
		return;                         /* a card is in use, and has its memory */
	unsigned missing = rtw_lnx_reserve();
	if (missing)
		LOG("%u pieces of memory not to be had yet: the start asks again", missing);
	__sync_synchronize();
	taken = 0;
}

bool rtw_xnu_attach(IOPCIDevice *pci, void (*service)(void *), void *ctx)
{
	if (!OSCompareAndSwap(0, 1, &taken)) {
		LOG("a second %s card: only one is driven", kMaker);
		return false;
	}
	bzero(&card, sizeof card);
	card.pci = pci;
	card.service = service;
	card.ctx = ctx;
	if (start())
		return true;
	rtw_xnu_detach();
	return false;
}

void rtw_xnu_run(bool on)
{
	if (on)
		card.ran = true;
	card.polling = on;
	if (!on)
		anaPCIQuiet(card.pci);
	if (!card.poller)
		return;
	if (on)
		card.poller->setTimeoutMS(kPollOnlyMs);
	else
		card.poller->cancelTimeout();
}

void rtw_xnu_detach(void)
{
	rtw_xnu_run(false);
	anaStormOver(&card.storm, card.pci, nullptr);   /* (as macOS left it, for the next driver) */
	if (card.irq) { card.irq->disable(); card.wl->removeEventSource(card.irq); OSSafeReleaseNULL(card.irq); }
	if (card.poller) { card.wl->removeEventSource(card.poller); OSSafeReleaseNULL(card.poller); }
	if (card.soft) { card.soft->disable(); card.wl->removeEventSource(card.soft); }
	if (card.threads) {
		IOLockLock(card.lock);
		rtw_lnx_stop();
		IOLockUnlock(card.lock);
		/* (they leave the driver's code before this gets to zero, but for their last instructions) */
		while (card.threads)
			IOSleep(1);
		IOSleep(10);
	}
	OSSafeReleaseNULL(card.soft);
	/* A card that doesn't confirm it may still write received frames into our buffers: those stay with it, 17 MB less until the restart */
	card.loose = !anaPCIOff(card.pci) && card.ran;
	if (card.lock) {
		IOLockLock(card.lock);
		rtw_skb_free_all();
		IOLockUnlock(card.lock);
		if (card.kept)
			LOG("the card doesn't confirm that it is off the bus: %u KB it could write to are not given back", card.kept);
	}
	OSSafeReleaseNULL(card.wl);
	OSSafeReleaseNULL(card.target);
	OSSafeReleaseNULL(card.map);
	if (card.lock)
		IOLockFree(card.lock);
	card.lock = nullptr;
	__sync_synchronize();
	taken = 0;
}

void rtw_xnu_kick(void)
{
	if (card.soft)
		card.soft->interruptOccurred(nullptr, nullptr, 0);
}

void rtw_xnu_counts(struct rtw_xnu_counts *c)
{
	c->irqs = card.irqs;
	c->polled = card.polled;
	c->msi = card.irq != nullptr && !card.irqDead;
}

extern "C" {

void rtw_os_lock(void);
void rtw_os_unlock(void);
void rtw_os_log(const char *f, ...) __attribute__((format(printf, 1, 2)));
void *rtw_os_alloc(size_t n);
void rtw_os_free(void *p, size_t n);
uint64_t rtw_os_now_ns(void);
uint32_t rtw_os_random(void);
bool rtw_os_machine(uint8_t *out, size_t n);
void rtw_os_delay_us(uint32_t us);
void rtw_os_sleep_us(uint64_t us);
int rtw_os_wait(void *chan, uint64_t ns);
void rtw_os_wake(void *chan);
void *rtw_os_self(void);
void *rtw_os_dma_alloc(size_t n, uint64_t *bus, void **handle);
void rtw_os_dma_free(void *handle);
void *rtw_os_bar(void *);
size_t rtw_os_bar_len(void *);
uint32_t rtw_os_cfg_read(void *, int off, int size);
void rtw_os_cfg_write(void *, int off, int size, uint32_t v);
int rtw_os_firmware(const char *name, const uint8_t **p, size_t *n);
void rtw_os_kick(void);
void rtw_os_bus_master(void *, bool on);

void rtw_os_lock(void) { IOLockLock(card.lock); }
void rtw_os_unlock(void) { IOLockUnlock(card.lock); }

/* (the firmware can send lines of its own, any number of them: at most 100 in ten seconds go into the system's log. The
 * card lock is held) */
void rtw_os_log(const char *f, ...)
{
	static uint64_t since;
	static uint32_t lines;
	uint64_t now = rtw_os_now_ns();
	if (now - since > 10000000000ULL) {
		if (lines > 100)
			LOG("%u lines of the Realtek driver left out", lines - 100);
		since = now;
		lines = 0;
	}
	if (++lines > 100)
		return;
	va_list ap;
	va_start(ap, f);
	IOLogv(f, ap);
	va_end(ap);
}

void *rtw_os_alloc(size_t n) { return IOMalloc(n); }
void rtw_os_free(void *p, size_t n) { IOFree(p, n); }

uint64_t rtw_os_now_ns(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

uint32_t rtw_os_random(void)
{
	uint32_t v;
	read_random(&v, sizeof v);
	return v;
}

/* from the machine's UUID, which can't be found again from it */
bool rtw_os_machine(uint8_t *out, size_t n)
{
	IOService *platform = IOService::getPlatform();
	IOService *expert = platform ? platform->getProvider() : nullptr;
	OSObject *o = expert ? expert->copyProperty("IOPlatformUUID") : nullptr;
	OSString *uuid = OSDynamicCast(OSString, o);
	bool good = uuid && uuid->getLength() >= 32 && n <= SHA256_DIGEST_LENGTH;
	if (good) {
		static const char what[] = "a Wi-Fi card's address";
		uint8_t sum[SHA256_DIGEST_LENGTH];
		SHA2_CTX c;
		SHA256Init(&c);
		SHA256Update(&c, what, sizeof what);
		SHA256Update(&c, uuid->getCStringNoCopy(), uuid->getLength());
		SHA256Final(sum, &c);
		memcpy(out, sum, n);
	}
	OSSafeReleaseNULL(o);
	return good;
}

/* the card lock stays with us: nothing else has business with the card meanwhile */
void rtw_os_delay_us(uint32_t us)
{
	if (us >= 1000)
		IOSleep((us + 999) / 1000);
	else
		IODelay(us);
}

void rtw_os_sleep_us(uint64_t us)
{
	char nobody;                            /* an address that is never woken */
	uint64_t end = deadlineIn(us * 1000);
	while (IOLockSleepDeadline(card.lock, &nobody, end, THREAD_UNINT) != THREAD_TIMED_OUT)
		;
}

int rtw_os_wait(void *chan, uint64_t ns)
{
	return IOLockSleepDeadline(card.lock, chan, deadlineIn(ns), THREAD_UNINT) == THREAD_TIMED_OUT;
}

void rtw_os_wake(void *chan) { IOLockWakeup(card.lock, chan, false); }
void *rtw_os_self(void) { return (void *)current_thread(); }

/* contiguous and below 4 GB, or nothing (shared/dma_low.h: 27.3 does not keep to the mask for a single page) */
void *rtw_os_dma_alloc(size_t n, uint64_t *bus, void **handle)
{
	DmaMem *d = (DmaMem *)IOMalloc(sizeof *d);
	if (!d)
		return nullptr;
	bzero(d, sizeof *d);
	n = (n + PAGE_MASK) & ~(size_t)PAGE_MASK;
	d->md = anaDmaBelow(ANA_DMA_4G, n);
	if (!d->md || d->md->prepare() != kIOReturnSuccess) {
		LOG("no DMA memory (%zu bytes)", n);
		OSSafeReleaseNULL(d->md);
		IOFree(d, sizeof *d);
		return nullptr;
	}
	UInt64 off = 0;
	IODMACommand::Segment64 seg = {};
	UInt32 segs = 1;
	d->cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, 0, IODMACommand::kMapped, 0, PAGE_SIZE);
	IOReturn e = d->cmd ? d->cmd->setMemoryDescriptor(d->md) : kIOReturnNoMemory;
	if (!e)
		e = d->cmd->gen64IOVMSegments(&off, &seg, &segs);
	/* memory from above would be copied to a place below by IODMACommand: the card and we would look at different pages */
	IOByteCount whole = 0;
	uint64_t pa = e ? 0 : d->md->getPhysicalSegment(0, &whole, kIOMemoryMapperNone);
	if (e || segs != 1 || seg.fLength < n || !anaDmaIsBelow(ANA_DMA_4G, seg.fIOVMAddr, n) || !anaDmaIsBelow(ANA_DMA_4G, pa, n)) {
		LOG("DMA memory of %zu bytes: 0x%x, %u segments, 0x%llx + 0x%llx, memory at 0x%llx", n, e, (unsigned)segs,
		    seg.fIOVMAddr, seg.fLength, pa);
		rtw_os_dma_free(d);
		return nullptr;
	}
	bzero(d->md->getBytesNoCopy(), n);
	*bus = seg.fIOVMAddr;
	*handle = d;
	return d->md->getBytesNoCopy();
}

void rtw_os_dma_free(void *handle)
{
	DmaMem *d = (DmaMem *)handle;
	if (card.loose) {
		card.kept += (uint32_t)(d->md->getLength() >> 10);
		IOFree(d, sizeof *d);
		return;
	}
	if (d->cmd) {
		d->cmd->clearMemoryDescriptor();
		d->cmd->release();
	}
	d->md->complete();
	d->md->release();
	IOFree(d, sizeof *d);
}

void *rtw_os_bar(void *) { return (void *)card.map->getVirtualAddress(); }
size_t rtw_os_bar_len(void *) { return card.map->getLength(); }

/* (config space above 256 bytes too: the ASPM L1 substates are there) */
uint32_t rtw_os_cfg_read(void *, int off, int size)
{
	IOByteCount o = (IOByteCount)off;
	return size == 1 ? card.pci->extendedConfigRead8(o) : size == 2 ? card.pci->extendedConfigRead16(o) :
	    card.pci->extendedConfigRead32(o);
}

void rtw_os_cfg_write(void *, int off, int size, uint32_t v)
{
	IOByteCount o = (IOByteCount)off;
	if (size == 1)
		card.pci->extendedConfigWrite8(o, (UInt8)v);
	else if (size == 2)
		card.pci->extendedConfigWrite16(o, (UInt16)v);
	else
		card.pci->extendedConfigWrite32(o, v);
}

int rtw_os_firmware(const char *name, const uint8_t **p, size_t *n)
{
	/* with linux-firmware's folder (Realtek's code) or without (the list of cards) */
	const char *file = strncmp(name, "rtw89/", 6) ? name : name + 6;
	for (const struct rtw89_fw_image *i = rtw89_fw_images; i->name; i++)
		if (!strcmp(strncmp(i->name, "rtw89/", 6) ? i->name : i->name + 6, file)) {
			static const char place[] = "ANATHEMA-FIRMWARE-GOES-HERE:";     /* fw_blob.py */
			if (i->len > sizeof place && !memcmp(i->data, place, sizeof place - 1)) {
				LOG("no firmware in this driver yet: run get-firmware first");
				return -1;
			}
			*p = i->data;
			*n = i->len;
			return 0;
		}
	/* or read from the disk (shared/fw_file.h), where it lies without the folder; it stays in memory */
	return anx_fw_get(file, p, n) ? 0 : -1;
}

void rtw_os_kick(void) { rtw_xnu_kick(); }
/* (polling: not for a start that goes on after rtw_xnu_run(false), as the machine goes down) */
void rtw_os_bus_master(void *, bool on) { anaPCIMaster(card.pci, on && card.polling); }

} /* extern "C" */
