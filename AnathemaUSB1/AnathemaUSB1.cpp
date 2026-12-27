// SPDX-License-Identifier: MIT
// AnathemaUSB1: keyboards and mice in the USB ports of PCs from 2002 to 2011. Their USB 2.0 controller (EHCI) hands slow
// devices to a companion controller beside it, UHCI (Intel, VIA) or OHCI (AMD, NVIDIA, SiS), and macOS 27 has no x86
// driver for either.
//   AnathemaUSB1     one UHCI or OHCI controller: a thread that does everything (usb1.h), and for one of the companions of
//                    each EHCI controller the watch over its ports (handover.h)
//   AnathemaUSB1HID  one keyboard or mouse, handed to macOS as an IOHIDDevice
// Not here: sticks, sound, printers on USB 1.1 (they are left alone), waking the PC by a key.
// Switch: anx_off=usb1. "AnathemaUSB1 state" in the registry says what it did.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include "usb1.h"
#include "handover.h"
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"
#include "../shared/pci_quiet.h"
#include "../shared/pci_again.h"

class AnathemaUSB1HID;
enum { kOuts = 8 };

struct Host {
	IOService *owner;
	IOPCIDevice *pci;
	IOMemoryMap *map;
	bool ohci;
	volatile bool live;             // the controller may raise interrupts, and its registers may be read
	volatile uint32_t stuck;        // interrupts in a row that could not be switched off or cleared
	bool off;                       // the interrupt is switched off at the interrupt controller, for good: the clock does the work
	uint32_t bar, line;             // configuration space, for a controller that lost its power
	volatile uint32_t storm;        // interrupts since the thread last looked
	IOLock *lock;
	bool kick, stop, sleep, running;        // under the lock
	OutReport outs[kOuts]; unsigned outCount;
	Usb1 *u;
	char name[24];
	// the EHCI controller whose ports we watch
	IOPCIDevice *ehci; IOMemoryMap *ehciMap; volatile uint32_t *ports; unsigned portCount;
	HandPort hand[15];
	uint64_t handAt; unsigned handSearches;
	volatile uint32_t declined;     // interrupts on our pin's line we had no reason for, since declinedAt
	uint64_t declinedAt;
	bool pinOff;                    // our pin is switched off in the configuration space, for good
	unsigned untaken;               // input devices macOS did not take

	void watchPin();
	void watchPorts();
	void dropPorts();
	void poke() { IOLockLock(lock); kick = true; IOLockWakeup(lock, this, false); IOLockUnlock(lock); }
};

// ---------------------------------------------------------------- one keyboard or mouse

class AnathemaUSB1HID : public IOHIDDevice {
	OSDeclareDefaultStructors(AnathemaUSB1HID)
public:
	Host *host;             // inside `keeper`, which we hold until we are freed: a late setReport() still finds its lock
	IOService *keeper;
	HidInfo info;
	char product[64];
	OSData *descriptor;

	void free() override { OSSafeReleaseNULL(descriptor); OSSafeReleaseNULL(keeper); IOHIDDevice::free(); }
	IOReturn newReportDescriptor(IOMemoryDescriptor **d) const override
	{
		*d = IOBufferMemoryDescriptor::withBytes(descriptor->getBytesNoCopy(), descriptor->getLength(), kIODirectionOut);
		return *d ? kIOReturnSuccess : kIOReturnNoMemory;
	}
	OSString *newTransportString() const override { return OSString::withCString("USB"); }
	OSString *newProductString() const override { return OSString::withCString(product[0] ? product : "USB Input Device"); }
	OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(info.vendor, 32); }
	OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(info.product, 32); }
	OSNumber *newVersionNumber() const override { return OSNumber::withNumber(info.release, 32); }
	OSNumber *newCountryCodeNumber() const override { return OSNumber::withNumber(info.country, 32); }
	OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(info.location, 32); }

	// from any thread: the lights of a keyboard. Never waits for the device.
	IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override
	{
		OutReport o = {};
		IOByteCount n = report ? report->getLength() : 0;
		if (type != kIOHIDReportTypeOutput && type != kIOHIDReportTypeFeature) return kIOReturnUnsupported;
		if (!n || n > sizeof(o.data)) return kIOReturnBadArgument;
		if (report->readBytes(0, o.data, n) != n) return kIOReturnVMError;
		o.hid = this; o.type = type == kIOHIDReportTypeOutput ? 2 : 3; o.id = (uint8_t)options; o.bytes = (uint8_t)n;
		IOLockLock(host->lock);
		// asked under the lock: hostHidGone() makes us inactive first and clears the list under the lock after that
		if (isInactive()) { IOLockUnlock(host->lock); return kIOReturnNotAttached; }
		unsigned i = 0;                                         // only the last state of the lights counts
		while (i < host->outCount && !(host->outs[i].hid == o.hid && host->outs[i].type == o.type && host->outs[i].id == o.id)) i++;
		bool room = i < kOuts && !host->stop;
		if (room) { host->outs[i] = o; if (i == host->outCount) host->outCount++; }
		IOLockUnlock(host->lock);
		if (!room) return kIOReturnBusy;
		host->poke();
		return kIOReturnSuccess;
	}
};
OSDefineMetaClassAndStructors(AnathemaUSB1HID, IOHIDDevice)

// ---------------------------------------------------------------- what the core asks for

uint32_t hostRead(Host *h, unsigned reg, unsigned width)
{
	if (h->ohci) return *(volatile uint32_t *)(h->map->getVirtualAddress() + reg);
	return width == 4 ? h->pci->ioRead32((uint16_t)reg, h->map) : width == 2 ? h->pci->ioRead16((uint16_t)reg, h->map) : h->pci->ioRead8((uint16_t)reg, h->map);
}
void hostWrite(Host *h, unsigned reg, unsigned width, uint32_t v)
{
	// the filter reads registers only between these two
	if (h->ohci) {
		if (reg == OHCI_INTERRUPT_DISABLE && (v & OHCI_ALL_INTRS)) h->live = false;
		*(volatile uint32_t *)(h->map->getVirtualAddress() + reg) = v;
		if (reg == OHCI_INTERRUPT_ENABLE && (v & OHCI_WDH)) h->live = true;
		return;
	}
	if (reg == UHCI_INTR && !v) h->live = false;
	if (width == 4) h->pci->ioWrite32((uint16_t)reg, v, h->map);
	else if (width == 2) h->pci->ioWrite16((uint16_t)reg, (uint16_t)v, h->map);
	else h->pci->ioWrite8((uint16_t)reg, (uint8_t)v, h->map);
	if (reg == UHCI_INTR && v) h->live = true;
}
uint64_t hostNow(Host *)
{
	uint64_t t, ns;
	clock_get_uptime(&t);
	absolutetime_to_nanoseconds(t, &ns);
	return ns / 1000000;
}
bool hostStopping(Host *h) { return h->stop || h->sleep != h->u->asleep; }
void hostSleep(Host *h, unsigned ms)
{
	uint64_t end = hostNow(h) + ms, now;
	for (;;) {
		if (!h->u->asleep && !h->stop) h->watchPorts();
		now = hostNow(h);
		if (now >= end && ms) return;
		uint64_t until = end;
		if (h->ports && h->handAt < until && !h->u->asleep) until = h->handAt > now ? h->handAt : now + 1;
		AbsoluteTime deadline;
		clock_interval_to_deadline((uint32_t)(until > now ? until - now : 1), kMillisecondScale, &deadline);
		IOLockLock(h->lock);
		if (!h->kick) IOLockSleepDeadline(h->lock, h, deadline, THREAD_UNINT);
		bool kicked = h->kick;
		h->kick = false;
		IOLockUnlock(h->lock);
		h->storm = 0;
		if (now >= h->declinedAt + 250) {       // by time, not by look: the thread looks every few milliseconds
			if (h->declined > 100) h->watchPin();
			h->declined = 0;
			h->declinedAt = now;
		}
		if (kicked && (h->u->up || hostStopping(h))) return;
	}
}
static bool noReason(Host *h)
{
	if (h->ohci) {
		uint32_t st = hostRead(h, OHCI_INTERRUPT_STATUS, 4), on = hostRead(h, OHCI_INTERRUPT_ENABLE, 4);
		return st == 0xffffffff || !(on & OHCI_MIE) || !(st & on);      // without MIE a report that waits doesn't raise the pin
	}
	uint32_t st = hostRead(h, UHCI_STS, 2);
	return st == 0xffff || !(st & UHCI_STS_ALLINTRS & ~UHCI_STS_HCH);
}
// The line is shared: the storm may be a busy neighbour's, whose driver needs it. Ours only if the configuration space says our
// pin is raised and our registers name no reason, time after time. Then the pin is switched off and the clock does the work.
void Host::watchPin()
{
	if (pinOff || u->asleep) return;
	for (int i = 0; i < 5; i++) {
		if (!noReason(this) || !(pci->configRead16(kIOPCIConfigStatus) & 8) || !noReason(this)) return;
		IODelay(20);
	}
	if (pci->configRead16(kIOPCIConfigVendorID) == 0xffff) return;
	pinOff = u->clocked = true;
	pci->configWrite16(kIOPCIConfigCommand, pci->configRead16(kIOPCIConfigCommand) | 1u << 10);
	hostLog(this, "the interrupt pin is stuck: switched off, looking by the clock");
}
void hostLog(Host *h, const char *fmt, ...)
{
	char line[200];
	va_list a;
	va_start(a, fmt);
	vsnprintf(line, sizeof(line), fmt, a);
	va_end(a);
	IOLog("AnathemaUSB1 %s: %s\n", h->name, line);
}
bool hostBack(Host *h)
{
	if (h->pci->isInactive() || h->pci->configRead32(kIOPCIConfigVendorID) == 0xffffffff) return false;
	anaPCIQuiet(h->pci);
	uint8_t bar = h->ohci ? kIOPCIConfigBaseAddress0 : kIOPCIConfigBaseAddress4;
	if (h->pci->configRead32(bar) != h->bar) {      // it was without power, and nobody else puts its address back
		h->pci->configWrite32(bar, h->bar);
		h->pci->configWrite8(kIOPCIConfigInterruptLine, (uint8_t)h->line);
	}
	h->pci->setMemoryEnable(h->ohci);
	h->pci->setIOEnable(!h->ohci);
	if (!h->ohci) {
		h->pci->configWrite16(0xc0, 0x8f00);            // the firmware's keyboard emulation: off, its marks cleared
		h->pci->configWrite16(0xc0, 0x2000);            // the interrupt goes to the system, not to the firmware
	}
	h->pci->configWrite16(kIOPCIConfigCommand, (h->pci->configRead16(kIOPCIConfigCommand) & ~(1u << 10)) | (h->pinOff ? 1u << 10 : 0));
	// the lists' address must be ours before the controller may read memory: the core resets the chip first
	hostWrite(h, h->ohci ? OHCI_INTERRUPT_DISABLE : UHCI_INTR, h->ohci ? 4 : 2, h->ohci ? OHCI_MIE | OHCI_ALL_INTRS : 0);
	if (h->ohci) {
		// not while the firmware still runs it: its hand-over is the first thing in beginOhci()
		if (!(hostRead(h, OHCI_CONTROL, 4) & OHCI_IR)) hostWrite(h, OHCI_CONTROL, 4, hostRead(h, OHCI_CONTROL, 4) & OHCI_RWC);
	} else hostWrite(h, UHCI_CMD, 2, 0);
	IOSleep(2);
	anaPCIMaster(h->pci, true);
	return true;
}

// tried again every 10 seconds, perhaps for ever
static void hostNotTaken(Host *h, const HidInfo *i) { if (h->untaken++ < 5) hostLog(h, "macOS did not take %04x:%04x", i->vendor, i->product); }
void *hostHidNew(Host *h, const HidInfo *i)
{
	AnathemaUSB1HID *d = new AnathemaUSB1HID;
	if (!d) { hostNotTaken(h, i); return NULL; }
	d->host = h;
	d->keeper = h->owner;
	d->keeper->retain();
	d->info = *i;
	strlcpy(d->product, i->name, sizeof(d->product));
	d->info.name = NULL;
	d->info.descriptor = NULL;
	d->descriptor = OSData::withBytes(i->descriptor, i->descriptorBytes);
	OSDictionary *p = OSDictionary::withCapacity(4);
	bool ok = false;
	if (d->descriptor && p) {
		OSNumber *n = OSNumber::withNumber(i->protocol, 32);
		if (n) { p->setObject("bInterfaceProtocol", n); n->release(); }
		if (d->init(p) && d->attach(h->owner)) {
			// 27's IOHIDEventDriver matches this property, which IOHIDInterface takes from the device at its start: without it
			// reports arrive and no key is ever typed
			d->setProperty("HIDDefaultBehavior", "");
			ok = d->start(h->owner);
			if (!ok) d->detach(h->owner);
		}
	}
	OSSafeReleaseNULL(p);
	if (!ok) { hostNotTaken(h, i); d->release(); return NULL; }
	hostLog(h, "%04x:%04x %s", i->vendor, i->product, d->product[0] ? d->product : i->protocol == 1 ? "keyboard" : i->protocol == 2 ? "mouse" : "input device");
	return d;
}
void hostHidReport(Host *h, void *hid, const uint8_t *data, unsigned n)
{
	AnathemaUSB1HID *d = (AnathemaUSB1HID *)hid;
	if (d->isInactive()) return;
	if (IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::withBytes(data, n, kIODirectionOut)) {
		d->handleReport(b, kIOHIDReportTypeInput, 0);
		b->release();
	}
}
void hostHidGone(Host *h, void *hid)
{
	AnathemaUSB1HID *d = (AnathemaUSB1HID *)hid;
	if (!d->isInactive()) d->terminate();
	IOLockLock(h->lock);
	unsigned k = 0;
	for (unsigned i = 0; i < h->outCount; i++) if (h->outs[i].hid != hid) h->outs[k++] = h->outs[i];
	h->outCount = k;
	IOLockUnlock(h->lock);
	d->release();
}
bool hostNextOut(Host *h, OutReport *o)
{
	IOLockLock(h->lock);
	bool any = h->outCount;
	if (any) {
		*o = h->outs[0];
		h->outCount--;
		memmove(h->outs, h->outs + 1, h->outCount * sizeof(h->outs[0]));
	}
	IOLockUnlock(h->lock);
	return any;
}

// ---------------------------------------------------------------- the ports of the USB 2.0 controller beside us

static IOPCIDevice *watched[8];         // each has one watcher
static volatile UInt32 watchedBusy;
static bool claim(IOPCIDevice *e, bool take)
{
	bool ok = false;
	int slot = -1;
	while (!OSCompareAndSwap(0, 1, &watchedBusy)) IOSleep(1);
	for (int i = 0; i < 8; i++) if (watched[i] == e) { slot = i; break; }
	if (!take) { if (slot >= 0) watched[slot] = NULL; ok = true; }
	else if (slot < 0) for (int i = 0; i < 8 && !ok; i++) if (!watched[i]) { watched[i] = e; ok = true; }
	OSCompareAndSwap(1, 0, &watchedBusy);
	return ok;
}

void Host::dropPorts()
{
	ports = NULL;
	OSSafeReleaseNULL(ehciMap);
	if (ehci) claim(ehci, false);
	OSSafeReleaseNULL(ehci);
}

void Host::watchPorts()
{
	uint64_t now = hostNow(this);
	if (now < handAt) return;
	if (ehci && ehci->isInactive()) dropPorts();
	if (!ports) {
		// it may show up later than we do; and its watcher may go away
		handAt = now + (handSearches++ < 20 ? 500 : 5000);
		IORegistryEntry *bridge = pci->getParentEntry(gIOServicePlane);
		OSIterator *it = bridge ? bridge->getChildIterator(gIOServicePlane) : NULL;
		if (!it) return;
		while (OSObject *o = it->getNextObject()) {
			IOPCIDevice *e = OSDynamicCast(IOPCIDevice, o);
			if (!e || e == pci || e->isInactive() || e->getBusNumber() != pci->getBusNumber() || e->getDeviceNumber() != pci->getDeviceNumber()) continue;
			if (e->configRead32(kIOPCIConfigRevisionID) >> 8 != 0x0c0320 || !claim(e, true)) continue;
			e->retain();
			ehci = e;
			ehciMap = e->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
			volatile uint32_t *r = ehciMap && ehciMap->getLength() >= 0x100 ? (volatile uint32_t *)ehciMap->getVirtualAddress() : NULL;
			uint32_t cap = r ? r[0] & 0xff : 0, hcs = r ? r[1] : 0;
			unsigned n = hcs & 15;
			// all ones: asleep, look again later. No companions: its slow devices belong to a hub inside it.
			if (r && hcs != 0xffffffff && (hcs >> 12 & 15) && n && cap >= 0xc && !(cap & 3) && cap + 0x44 + 4 * n <= ehciMap->getLength()) {
				portCount = n;
				bzero(hand, sizeof(hand));
				ports = r + (cap + 0x44) / 4;
				hostLog(this, "watching the %u ports of the USB 2.0 controller %s", n, e->getName());
			} else dropPorts();
			break;
		}
		it->release();
		return;
	}
	bool soon = false;
	for (unsigned i = 0; i < portCount; i++)
		if (uint32_t w = hand[i].look(ports[i], now, &soon)) {
			ports[i] = w;
			// a loose plug may do this for hours
			if (hand[i].given <= 20) hostLog(this, "port %u has a slow device: handed over%s", i + 1, hand[i].given == 20 ? " (the last time this is said)" : "");
		}
	handAt = now + (soon ? 8 : 100);
}

// ---------------------------------------------------------------- the controller

class AnathemaUSB1 : public IOService {
	OSDeclareDefaultStructors(AnathemaUSB1)
	Host h;
	Usb1 *core;
	IOBufferMemoryDescriptor *pool;
	IOWorkLoop *loop;
	IOFilterInterruptEventSource *irq;
	bool opened, poweredDown;

	static bool filter(OSObject *o, IOFilterInterruptEventSource *)
	{
		Host &h = ((AnathemaUSB1 *)o)->h;
		if (!h.live) { h.declined++; return false; }
		if (h.ohci) {
			uint32_t on = hostRead(&h, OHCI_INTERRUPT_ENABLE, 4), st = hostRead(&h, OHCI_INTERRUPT_STATUS, 4);
			if (st == 0xffffffff || !(on & OHCI_MIE) || !(st & on & (OHCI_WDH | OHCI_UE))) { h.declined++; return false; }
			*(volatile uint32_t *)(h.map->getVirtualAddress() + OHCI_INTERRUPT_DISABLE) = OHCI_MIE;         // on again in doneQueue()
			h.stuck = hostRead(&h, OHCI_INTERRUPT_ENABLE, 4) & OHCI_MIE ? h.stuck + 1 : 0;
		} else {
			uint32_t st = hostRead(&h, UHCI_STS, 2);
			if (st == 0xffff || !(st & UHCI_STS_ALLINTRS & ~UHCI_STS_HCH)) { h.declined++; return false; }
			hostWrite(&h, UHCI_STS, 2, st & UHCI_STS_ALLINTRS & ~UHCI_STS_HCH);
			h.stuck = hostRead(&h, UHCI_STS, 2) & st & UHCI_STS_ALLINTRS & ~UHCI_STS_HCH ? h.stuck + 1 : 0;
		}
		h.u->irqs++;
		if (++h.storm > 10000) {                // never comes to rest: from now on by the clock
			h.u->clocked = true;
			hostWrite(&h, h.ohci ? OHCI_INTERRUPT_DISABLE : UHCI_INTR, h.ohci ? 4 : 2, h.ohci ? OHCI_MIE | OHCI_ALL_INTRS : 0);
		}
		return true;
	}
	static void action(OSObject *o, IOInterruptEventSource *src, int)
	{
		Host &h = ((AnathemaUSB1 *)o)->h;
		if (h.stuck > 100 && !h.off) {  // the controller takes no orders: only the interrupt controller can stop it now
			h.off = h.u->clocked = true;
			src->disable();
			hostLog(&h, "the interrupt can't be cleared: switched off, looking by the clock");
		}
		h.poke();
	}

	void publish()
	{
		unsigned given = 0, hids = 0;
		for (auto &p : h.hand) given += p.given;
		for (auto &k : core->hids) hids += k.hid != NULL;
		char s[200];
		snprintf(s, sizeof(s), "%s; ports %u; input devices %u; reports %u; interrupts %u%s; ports handed over %u; set up %u times; odd answers %u",
		    core->asleep ? "asleep" : core->up ? "running" : "down", core->nports, hids, core->reports, core->irqs, core->clocked ? " (by the clock)" : "", given, core->resets, core->odd);
		setProperty("AnathemaUSB1 state", s);
	}

	static void run(void *me, wait_result_t) { ((AnathemaUSB1 *)me)->work(); thread_terminate(current_thread()); }
	void work()
	{
		uint64_t told = 0;
		for (;;) {
			IOLockLock(h.lock);
			bool stop = h.stop, sleep = h.sleep;
			IOLockUnlock(h.lock);
			if (stop) break;
			if (sleep != core->asleep) {
				if (sleep) { core->sleepNow(); anaPCIQuiet(h.pci); } else core->wakeNow();
				h.handAt = 0;
				bzero(h.hand, sizeof(h.hand));
				IOLockLock(h.lock);
				IOLockWakeup(h.lock, &h.sleep, false);
				IOLockUnlock(h.lock);
			}
			unsigned ms = core->turn();
			uint64_t now = hostNow(&h);
			if (now - told > 1000) { told = now; publish(); }
			hostSleep(&h, ms);
		}
		core->finish();
		if (!h.pci->isInactive()) anaPCIQuiet(h.pci);
		h.dropPorts();
		IOLockLock(h.lock);
		h.running = false;
		IOLockWakeup(h.lock, &h.running, false);
		IOLockUnlock(h.lock);
	}

	void stopThread()
	{
		if (!h.lock) return;
		IOLockLock(h.lock);
		h.stop = h.kick = true;
		IOLockWakeup(h.lock, &h, false);
		while (h.running) IOLockSleep(h.lock, &h.running, THREAD_UNINT);        // every wait in there has an end
		IOLockUnlock(h.lock);
	}

	bool sleepOrWake(bool sleep)
	{
		AbsoluteTime deadline;
		clock_interval_to_deadline(3000, kMillisecondScale, &deadline);
		IOLockLock(h.lock);
		h.sleep = sleep;
		h.kick = true;
		IOLockWakeup(h.lock, &h, false);
		while (sleep && h.running && !core->asleep)
			if (IOLockSleepDeadline(h.lock, &h.sleep, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
		bool ok = !sleep || core->asleep || !h.running;
		IOLockUnlock(h.lock);
		return ok;
	}

	void teardown()
	{
		stopThread();
		if (irq) { irq->disable(); if (loop) loop->removeEventSource(irq); OSSafeReleaseNULL(irq); }
		if (opened) { h.pci->close(this); opened = false; }
	}

public:
	bool start(IOService *provider) override
	{
		if (anxOff("usb1") || !IOService::start(provider)) return false;
		h.pci = OSDynamicCast(IOPCIDevice, provider);
		h.owner = this;
		uint32_t cls = h.pci ? h.pci->configRead32(kIOPCIConfigRevisionID) >> 8 : 0;
		if (!h.pci || (cls != 0x0c0300 && cls != 0x0c0310)) { IOService::stop(provider); return false; }
		h.ohci = cls == 0x0c0310;
		snprintf(h.name, sizeof(h.name), "%s %x:%x.%x", h.ohci ? "ohci" : "uhci", h.pci->getBusNumber(), h.pci->getDeviceNumber(), h.pci->getFunctionNumber());
		const char *why = setUp();
		if (why) {
			hostLog(&h, "not started: %s", why);
			teardown();
			IOService::stop(provider);
			return false;
		}
		static const IOPMPowerState states[2] = { { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 } };
		PMinit();
		provider->joinPMtree(this);
		registerPowerDriver(this, const_cast<IOPMPowerState *>(states), 2);
		hostLog(&h, "version 1.0.4, %04x:%04x", h.pci->configRead16(kIOPCIConfigVendorID), h.pci->configRead16(kIOPCIConfigDeviceID));
		registerService();
		return true;
	}

	const char *setUp()
	{
		if (!h.pci->open(this)) return "somebody else has the controller";
		opened = true;
		h.pci->setMemoryEnable(h.ohci);
		h.pci->setIOEnable(!h.ohci);
		h.bar = h.pci->configRead32(h.ohci ? kIOPCIConfigBaseAddress0 : kIOPCIConfigBaseAddress4);
		h.line = h.pci->configRead8(kIOPCIConfigInterruptLine);
		h.map = h.pci->mapDeviceMemoryWithRegister(h.ohci ? kIOPCIConfigBaseAddress0 : kIOPCIConfigBaseAddress4);
		if (!h.map || h.map->getLength() < (h.ohci ? 0x90u : 0x14u)) return "no registers";
		pool = anaDmaBelow(ANA_DMA_4G, USB1_POOL);
		if (!pool) return "no memory below 4 GB";
		IOByteCount seg = 0;
		uint64_t pa = pool->getPhysicalSegment(0, &seg);
		if (!pa || (pa & PAGE_MASK) || seg < USB1_POOL || !anaDmaIsBelow(ANA_DMA_4G, pa, USB1_POOL)) return "memory in the wrong place";
		core = (Usb1 *)IOMalloc(sizeof(Usb1));
		h.lock = IOLockAlloc();
		if (!core || !h.lock) return "no memory";
		core->init(&h, pool->getBytesNoCopy(), (uint32_t)pa, h.ohci);
		h.u = core;
		loop = IOWorkLoop::workLoop();
		// a pin, not a message: old chips have nothing else, and it is shared, so the filter says whose it is
		int index = 0, type = 0;
		while (h.pci->getInterruptType(index, &type) == kIOReturnSuccess && (type & kIOInterruptTypePCIMessaged)) index++;
		irq = loop ? IOFilterInterruptEventSource::filterInterruptEventSource(this, action, filter, h.pci, index) : NULL;
		if (irq && loop->addEventSource(irq) == kIOReturnSuccess) irq->enable();
		else { OSSafeReleaseNULL(irq); core->clocked = true; hostLog(&h, "no interrupt: looking by the clock"); }
		thread_t t;
		h.running = true;
		if (kernel_thread_start(run, this, &t) != KERN_SUCCESS) { h.running = false; return "no thread"; }
		thread_deallocate(t);
		return NULL;
	}

	bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override
	{
		teardown();
		return IOService::didTerminate(provider, options, defer);
	}
	void stop(IOService *provider) override
	{
		teardown();
		PMstop();
		IOService::stop(provider);
	}
	void detach(IOService *provider) override
	{
		IOService::detach(provider);
		anaPCIAgain(this, provider);            // on bus 0, where every companion is: found again when loaded by hand
	}
	void free() override
	{
		// the controller was stopped and bus mastering switched off in teardown() before this memory goes back
		if (core) IOFree(core, sizeof(Usb1));
		core = NULL;
		if (h.lock) IOLockFree(h.lock);
		h.lock = NULL;
		OSSafeReleaseNULL(pool);
		OSSafeReleaseNULL(h.map);
		OSSafeReleaseNULL(loop);
		IOService::free();
	}
	IOReturn setPowerState(unsigned long state, IOService *) override
	{
		if (!sleepOrWake(state == 0 || poweredDown)) hostLog(&h, "the thread did not come to rest in 3 s");
		return kIOPMAckImplied;
	}
	void systemWillShutdown(IOOptionBits specifier) override
	{
		if (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart) { poweredDown = true; sleepOrWake(true); }
		IOService::systemWillShutdown(specifier);
	}
};
OSDefineMetaClassAndStructors(AnathemaUSB1, IOService)
