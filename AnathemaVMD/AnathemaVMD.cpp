/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2021 Alexander Motin <mav@FreeBSD.org>
 * Copyright 2019 Cisco Systems, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */
/*
 * Intel VMD for Anathema. Laptops from the 11th generation on hide their NVMe drives behind this device: a PCIe bus of
 * its own that only its driver can see. BAR0 is that bus's config space, BAR2 and BAR4 its memory. The driver gives
 * macOS a second PCI host bridge for it; macOS finds the ports and drives there and uses its own NVMe driver.
 * Register use after FreeBSD's vmd(4); the macOS side is ours.
 */
#include "pcifamily.h"
#include <IOKit/IODeviceTreeSupport.h>
#include "vmd_chip.h"
#include "vmd_ring.h"
#include "../shared/anx_off.h"
#include "../shared/pci_d3.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pci/IOPCIDevice.h>
#define LOG(f, ...) IOLog("AnathemaVMD: " f "\n", ##__VA_ARGS__)

enum { kChildVectors = 128, kMostPerDevice = 8, kMostOwn = 8 };
/* Our vectors are numbered after the last one the processors have. With 0 for "no number" AnathemaACPIPlatform handed us its
 * vectors from 0x70 on, those of the PC's own drives among them, and every drive timed out. */
enum { kVectorBase = 0x200 };

/* Interrupt messages of the devices behind the VMD end in the VMD, which fires one of its own MSI-X vectors. Several devices
 * can share one, and nothing says who it was: all of them are asked. */
class AnathemaVMDInterrupts : public IOPCIMessagedInterruptController {
	OSDeclareDefaultStructors(AnathemaVMDInterrupts)
public:
	static AnathemaVMDInterrupts *make(unsigned first, unsigned count, uint64_t id);
	const OSSymbol *copyName(const IORegistryPlane *plane = nullptr) const override;
	void fired(unsigned own);
	uint32_t message(unsigned vector) const { return vmdMessage(vector < kChildVectors && route[vector] != 0xff ? route[vector] : first); }
	void leave();
	void deallocateInterrupt(UInt32 vector) override;
	IOReturn registerInterrupt(IOService *, int, void *, IOInterruptHandler, void *) override;
	IOReturn unregisterInterrupt(IOService *, int) override;
	IOReturn enableInterrupt(IOService *, int) override;
	IOReturn disableInterrupt(IOService *, int) override;
	uint32_t getDeviceMSILimit(IOPCIDevice *, uint32_t n) override { return n < kMostPerDevice ? n : (uint32_t)kMostPerDevice; }
	void free(void) override;
protected:
	bool allocateInterruptVectors(IOService *, uint32_t, IORangeScalar *) override;
private:
	IOInterruptVector *of(IOService *nub, int source, IOInterruptVectorNumber *place);
	static void nothing(void *, void *, IOService *, int) {}
	VMDInside inside;
	/* taken at interrupt level too */
	struct Lock { IOSimpleLock *l; IOInterruptState s; void take() { IOInterruptState was = IOSimpleLockLockDisableInterrupt(l); s = was; } void drop() { IOInterruptState was = s; IOSimpleLockUnlockEnableInterrupt(l, was); } } lock;
	unsigned first, count;
	const OSSymbol *name;
	bool left;
	uint8_t route[kChildVectors];           /* own vector of each child vector, 0xff = none */
};
OSDefineMetaClassAndStructors(AnathemaVMDInterrupts, IOPCIMessagedInterruptController)

AnathemaVMDInterrupts *AnathemaVMDInterrupts::make(unsigned first, unsigned count, uint64_t id) {
	unsigned theirs = IOPCIMessagedInterruptController::gMetaClass.getClassSize();
	if (theirs != sizeof(IOPCIMessagedInterruptController)) {
		LOG("IOPCIMessagedInterruptController is %u bytes, not %u: not attaching", theirs, (unsigned)sizeof(IOPCIMessagedInterruptController));
		return nullptr;
	}
	AnathemaVMDInterrupts *c = OSTypeAlloc(AnathemaVMDInterrupts);
	if (!c) return nullptr;
	char n[48]; snprintf(n, sizeof n, "AnathemaVMDInterrupts-%llx", id);
	c->name = OSSymbol::withCString(n); c->first = first; c->count = count;
	memset(c->route, 0xff, sizeof c->route);
	if (!c->name || !(c->lock.l = IOSimpleLockAlloc()) || !c->init(kChildVectors, kVectorBase, 0)) { c->release(); return nullptr; }
	return c;
}
const OSSymbol *AnathemaVMDInterrupts::copyName(const IORegistryPlane *) const { name->retain(); return name; }
void AnathemaVMDInterrupts::free(void) { OSSafeReleaseNULL(name); if (lock.l) { IOSimpleLockFree(lock.l); lock.l = nullptr; } IOPCIMessagedInterruptController::free(); }
bool AnathemaVMDInterrupts::allocateInterruptVectors(IOService *device, uint32_t n, IORangeScalar *start) {
	if (!IOPCIMessagedInterruptController::allocateInterruptVectors(device, n, start)) return false;
	unsigned own = vmdPick(route, kChildVectors, first, count);
	for (uint32_t i = 0; i < n && *start + i < kChildVectors; i++) route[*start + i] = own;
	return true;
}
void AnathemaVMDInterrupts::deallocateInterrupt(UInt32 vector) {
	if (vector < kChildVectors && route[vector] != 0xff) {
		const unsigned own = route[vector];
		route[vector] = 0xff;
		inside.gone(own);           /* the family frees the device's list now; fired() may be reading it for another device's sake */
	}
	IOPCIMessagedInterruptController::deallocateInterrupt(vector);
}
/* The vector of a device's interrupt source: one of ours, or one in the device's own list (see fired()). */
IOInterruptVector *AnathemaVMDInterrupts::of(IOService *nub, int source, IOInterruptVectorNumber *place) {
	OSData *d = nub->_interruptSources ? nub->_interruptSources[source].vectorData : nullptr;
	if (!d) return nullptr;
	*place = *(const IOInterruptVectorNumber *)d->getBytesNoCopy();
	if (*place < 0 || *place >= kChildVectors) return nullptr;
	IOInterruptVector *v = &vectors[*place], *list = (IOInterruptVector *)v->sharedController;
	if (!list) return v;
	*place = source - v->source;
	return &list[*place];
}
/* The family's own way takes for granted that a switched-off device no longer fires. Here its vector still does, for its neighbours: vmd_ring.h. */
IOReturn AnathemaVMDInterrupts::disableInterrupt(IOService *nub, int source) {
	IOReturn e = IOPCIMessagedInterruptController::disableInterrupt(nub, source);
	IOInterruptVectorNumber n;
	IOInterruptVector *v = of(nub, source, &n);
	if (v && !getPlatform()->atInterruptLevel()) vmdOff(v);
	return e;
}
IOReturn AnathemaVMDInterrupts::enableInterrupt(IOService *nub, int source) {
	IOReturn e = IOPCIMessagedInterruptController::enableInterrupt(nub, source);
	IOInterruptVectorNumber n;
	IOInterruptVector *v = of(nub, source, &n);
	if (v && v->interruptRegistered && vmdOn(v, lock)) enableVector(n, v);
	return e;
}
/* Devices keep a bare pointer to us, and some drivers give their interrupt back only when they are freed, after leave(). So each registered
 * source holds us until it is given back. One that never is keeps us, and the kext, in memory: better than a pointer to nothing. */
IOReturn AnathemaVMDInterrupts::registerInterrupt(IOService *nub, int source, void *target, IOInterruptHandler handler, void *refCon) {
	retain();
	IOReturn e = IOPCIMessagedInterruptController::registerInterrupt(nub, source, target, handler, refCon);
	if (e != kIOReturnSuccess) release();
	return e;
}
IOReturn AnathemaVMDInterrupts::unregisterInterrupt(IOService *nub, int source) {
	IOInterruptVectorNumber n;
	IOInterruptVector *v = of(nub, source, &n);
	bool held = false;
	if (v && v->interruptRegistered) { disableInterrupt(nub, source); held = vmdSilence(v, (IOInterruptHandler)&AnathemaVMDInterrupts::nothing); }
	IOReturn e = IOPCIMessagedInterruptController::unregisterInterrupt(nub, source);
	if (held) release();            /* may have been the last hold: nothing of ours after it */
	return e;
}
/* init() put us into two places that hold us for good: the platform expert's list of controllers, where a device's interrupt is looked up by
 * name, and the registry. Without leaving both, the kext can't be unloaded any more. Only once everything behind the VMD is stopped and our
 * own vectors are given back. The family gives a vector back without waiting for a handler that starts at that moment: wait for it here. */
void AnathemaVMDInterrupts::leave() {
	if (left) return;
	left = true;
	IOSleep(1);
	for (unsigned own = 0; own < kMostOwn; own++) inside.gone(own);
	getPlatform()->deregisterInterruptController(const_cast<OSSymbol *>(name));
	terminate();
}
void AnathemaVMDInterrupts::fired(unsigned own) {
	inside.enter(own);
	for (unsigned i = 0; i < kChildVectors; i++) {
		if (route[i] != own) continue;
		/* A device with more vectors than it was given has a list of its own here, its length in refCon. */
		if (IOInterruptVector *sub = (IOInterruptVector *)vectors[i].sharedController) {
			unsigned n = (unsigned)(uintptr_t)vectors[i].refCon;
			for (unsigned k = 0; k < n; k++) vmdRing(&sub[k], lock);
		} else vmdRing(&vectors[i], lock);
	}
	inside.leave(own);
}

class AnathemaVMD : public IOService {
	OSDeclareDefaultStructors(AnathemaVMD)
public:
	bool start(IOService *) override;
	bool didTerminate(IOService *, IOOptionBits, bool *) override;
	void stop(IOService *) override;
	void free(void) override;
	IOReturn setPowerState(unsigned long, IOService *) override;
	/* No line interrupts behind a VMD: don't let the question reach the PC's own tables. */
	IOReturn callPlatformFunction(const OSSymbol *f, bool wait, void *a, void *b, void *c, void *d) override {
		if (f->isEqualTo("ResolvePCIInterrupt") || f->isEqualTo("SetDeviceInterrupts")) return kIOReturnUnsupported;
		return IOService::callPlatformFunction(f, wait, a, b, c, d);
	}
	using IOService::callPlatformFunction;
	volatile uint8_t *at(IOPCIAddressSpace s, UInt8 reg) const {
		if (asleep) return nullptr;             /* in D3 nobody answers in the config window: read as "nothing there", without asking */
		uint64_t o = vmdConfigAt(first, last, s.es.busNum, s.es.deviceNum, s.es.functionNum, (s.es.registerNumExtended << 8) | reg);
		return o < size ? config + o : nullptr;
	}
	IOPCIDevice *pci;
	AnathemaVMDInterrupts *interrupts;
	int first, last;
	IODeviceMemory *window[2];
private:
	static void fired(OSObject *, void *, IOService *, int);
	void undo();
	bool wake();
	bool returned();
	bool placed();
	void stayOn() { d3 = false; pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0); setProperty("SleepsInD3", false); }
	bool startBridge();
	int steady(UInt8 reg) { return vmdSteady([this, reg] { return pci->configRead16(reg); }); }
	IOMemoryMap *map;
	volatile uint8_t *config;
	uint64_t size;
	unsigned own; int firstSource;          /* our own vectors, and where they start among the interrupt sources */
	IOService *nub;                         /* what the host bridge sits on: startBridge() */
	bool d3; volatile bool asleep;          /* d3: it goes to D3 while macOS sleeps without S3. asleep: from there until it is back */
	bool keep; uint32_t bar[6];             /* keep: IOPCIFamily's copy of our config space is ours to renew. bar: where we were at the start */
	bool opened, managed, running;          /* running: it may write to memory and hands on interrupts */
};
OSDefineMetaClassAndStructors(AnathemaVMD, IOService)

void AnathemaVMD::fired(OSObject *me, void *, IOService *, int source) {
	AnathemaVMD *v = (AnathemaVMD *)me;
	if (v->interrupts) v->interrupts->fired(source - v->firstSource);
}
bool AnathemaVMD::start(IOService *provider) {
	if (anxOff("vmd") || !IOService::start(provider)) return false;
	pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci) return false;
	pci->retain();
	uint16_t id = pci->configRead16(kIOPCIConfigDeviceID);
	int flags = vmdFlags(id);
	if (flags < 0) return false;
	/* With the IOMMU on, the devices behind would need mappings under the VMD's address; IOPCIFamily knows nothing of that. */
	if (IOMapper *m = IOMapper::copyMapperForDevice(this)) {
		m->release(); LOG("the PC's IOMMU is on (dart boot argument): not attaching"); setProperty("Refused", "IOMMU"); undo(); return false;
	}
	if (!(opened = pci->open(this))) { undo(); return false; }
	running = true;
	pci->setMemoryEnable(true); pci->setBusLeadEnable(true);
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
	window[0] = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	window[1] = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress4);
	if (!map || !window[0] || !window[1] || window[1]->getLength() <= kVMDOwnTable) {
		LOG("%04x: memory missing (config %d, windows %d %d)", id, map != nullptr, window[0] != nullptr, window[1] != nullptr); undo(); return false;
	}
	config = (volatile uint8_t *)map->getVirtualAddress(); size = map->getLength();
	const int can = steady(kVMDCap), is = steady(kVMDConfig);
	first = can < 0 || is < 0 ? -1 : vmdFirstBus(flags, can, is);
	last = vmdLastBus(first, size);
	if (last < 0) { LOG("%04x: unknown first bus (%x %x) or no config space (%llx)", id, can, is, size); undo(); return false; }

	/* Its own MSI-X vectors; on the client chips the first one is of no use to devices. */
	unsigned skip = flags & kVMDVectorOffset ? 1 : 0, count = 0;
	UInt8 cap = 0;
	if (pci->findPCICapability(kIOPCIMSIXCapability, &cap)) count = (pci->configRead16(cap + 2) & 0x7ff) + 1;
	if (count > kMostOwn) count = kMostOwn;
	if (count <= skip || pci->configureInterrupts(kIOInterruptTypePCIMessagedX, skip + 1, count) != kIOReturnSuccess) {
		LOG("%04x: no interrupt vectors (%u offered)", id, count); undo(); return false;
	}
	firstSource = -1;
	unsigned got = 0;
	for (int i = 0, type; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessagedX) { if (firstSource < 0) firstSource = i; got++; }
	if (got > count) got = count;
	if (got <= skip || !(interrupts = AnathemaVMDInterrupts::make(skip, got, pci->getRegistryEntryID()))) { LOG("%04x: %u interrupt vectors are too few", id, got); undo(); return false; }
	for (; own < got; own++) {
		if (pci->registerInterrupt(firstSource + own, this, &AnathemaVMD::fired) != kIOReturnSuccess) { LOG("vector %u refused", own); undo(); return false; }
		pci->enableInterrupt(firstSource + own);
	}
	if (!wake()) { undo(); return false; }
	LOG("%04x: buses %d-%d, windows %llx+%llx %llx+%llx, %u vectors", id, first, last, window[0]->getPhysicalAddress(), (uint64_t)window[0]->getLength(),
	    window[1]->getPhysicalAddress(), (uint64_t)window[1]->getLength(), own);

	static IOPMPowerState states[] = {
		{ 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, 0, kIOPMSoftSleep, kIOPMSoftSleep, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, kIOPMPowerOn | kIOPMInitialDeviceState, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
	};
	/* Everything behind us hangs under us in the power plane: drives and ports are down before we are asked, and come up after us. */
	d3 = anaPCISleepD3(pci); setProperty("SleepsInD3", d3);
	keep = d3; for (int b = 0; b < 6; b++) bar[b] = pci->configRead32(kIOPCIConfigBaseAddress0 + 4 * b);
	PMinit(); pci->joinPMtree(this); registerPowerDriver(this, states, 3); changePowerStateToPriv(2); managed = true;

	if (!startBridge()) { undo(); return false; }
	registerService();
	return true;
}
bool AnathemaVMD::wake() {
	pci->setMemoryEnable(true); pci->setBusLeadEnable(true);
	/* Messages through us, not past us: that needs nothing from the PC's interrupt remapping. The rest of the word stays as it is, so it
	   is written back only when it was read right. */
	const int c = steady(kVMDConfig);
	if (c < 0) { LOG("the VMD doesn't answer: its drives won't either"); return false; }
	pci->configWrite16(kVMDConfig, c & ~kVMDConfigBypassMSI);
	return true;
}
/* Are we where we were at the start? One odd answer is no answer. */
bool AnathemaVMD::placed() {
	for (int b = 0; b < 6; b++) {
		int tries = 3;
		while (pci->configRead32(kIOPCIConfigBaseAddress0 + 4 * b) != bar[b]) if (!--tries) return false;
	}
	return true;
}
/* Back from D3: IOPCIFamily has written D0 and our config space once, without looking whether it took. A VMD that needed longer has an empty
 * one then, and every drive behind it would be lost: ask until it says D0, and only then have it all written again. A chip that did this once
 * stays on from now on: a warm laptop is better than a start disk that comes back late. After 5 s it counts as gone: everything behind us
 * waits for this answer. */
bool AnathemaVMD::returned() {
	for (int i = 0; i < 250; i++) {
		UInt8 pm = 0;
		const int state = pci->findPCICapability(kIOPCICapabilityIDPowerManagement, &pm) && pm ? steady(pm + 4) : -1;
		if (state >= 0 && !(state & kPCIPMCSPowerStateMask)) {
			if (placed()) {
				if (i) { LOG("came back late from D3, %d ms: it stays on in the sleeps to come", i * 20); stayOn(); }
				return true;
			}
			pci->restoreDeviceState();
		} else if (pm) pci->configWrite16(pm + 4, kPCIPMCSPowerStateD0);
		IOSleep(20);
	}
	LOG("not back from D3: the drives behind it are gone until a restart"); stayOn();
	return false;
}
/* IOPCIFamily has put back our BARs and vectors by now; the VMD's own register isn't among what it saves. */
IOReturn AnathemaVMD::setPowerState(unsigned long state, IOService *) {
	const bool gone = asleep;                               /* it never came back from the last sleep: the copy from before is the good one */
	if (state < 2 && running && d3 && !asleep) {
		if (placed()) asleep = true;
		else { LOG("odd answers before sleep: it stays on"); stayOn(); }
	}
	/* A copy that can be written back more than once. IOPCIFamily no longer renews such a one by itself, so also when we stay on. */
	if (state < 2 && running && keep && !gone) pci->saveDeviceState(kIOPCIConfigShadowPermanent);
	/* Not back: the config window stays closed and nothing is switched on. Its BARs may be empty, it would answer at address 0. */
	if (state == 2 && asleep) { if (!returned()) return kIOPMAckImplied; asleep = false; }
	if (state == 2 && running && wake()) LOG("on");
	return kIOPMAckImplied;
}
void AnathemaVMD::undo() {
	if (managed) { managed = false; PMstop(); }
	while (own) { own--; pci->disableInterrupt(firstSource + own); pci->unregisterInterrupt(firstSource + own); }
	if (running) { running = false; pci->setBusLeadEnable(false); }                     /* nothing behind it writes to memory any more */
	if (interrupts) interrupts->leave();                                                /* our own hold stays until free(): fired() and the bridge use it */
	if (opened) { opened = false; pci->close(this); }
}
/* The VMD itself is going. IOKit calls stop() only once nobody holds the PCI device, so let go here. Interrupts and bus mastering stay until
   stop(): it comes after the stop() of everything behind us, and those drivers may still be ending their commands. */
bool AnathemaVMD::didTerminate(IOService *provider, IOOptionBits options, bool *defer) {
	if (opened && provider == pci) { opened = false; pci->close(this); }
	return IOService::didTerminate(provider, options, defer);
}
void AnathemaVMD::stop(IOService *p) { undo(); IOService::stop(p); }
void AnathemaVMD::free(void) {
	if (nub && pci) nub->detachFromParent(pci, gIODTPlane);
	OSSafeReleaseNULL(nub); OSSafeReleaseNULL(interrupts); OSSafeReleaseNULL(map); OSSafeReleaseNULL(pci);
	IOService::free();
}

class AnathemaVMDBridge : public IOPCIHostBridge {
	OSDeclareDefaultStructors(AnathemaVMDBridge)
public:
	IOService *probe(IOService *p, SInt32 *score) override {
		unsigned theirs = IOPCIHostBridge::gMetaClass.getClassSize();
		if (theirs != sizeof(IOPCIHostBridge)) { LOG("IOPCIHostBridge is %u bytes, not %u: not attaching", theirs, (unsigned)sizeof(IOPCIHostBridge)); return nullptr; }
		return IOPCIHostBridge::probe(p, score);
	}
	bool start(IOService *p) override {
		vmd = OSDynamicCast(AnathemaVMD, p->getProvider());
		if (vmd) vmd->retain();                 /* macOS may still read config space here while the VMD's own object goes */
		bool ok = vmd && IOPCIHostBridge::start(p);
		LOG("host bridge %s", ok ? "started" : "did not start");
		return ok;
	}
	void free(void) override { OSSafeReleaseNULL(vmd); IOPCIHostBridge::free(); }
	/* Addresses behind the VMD are the PC's own. The start of the second window is the VMD's interrupt table. */
	bool configure(IOService *p) override {
		IODeviceMemory *a = vmd->window[0], *b = vmd->window[1];
		if (!addBridgeMemoryRange(a->getPhysicalAddress(), a->getLength(), true) ||
		    !addBridgeMemoryRange(b->getPhysicalAddress() + kVMDOwnTable, b->getLength() - kVMDOwnTable, true)) LOG("window refused");
		return IOPCIHostBridge::configure(p);
	}
	IODeviceMemory *ioDeviceMemory(void) override { return nullptr; }
	UInt8 firstBusNum(void) override { return vmd->first; }
	UInt8 lastBusNum(void) override { return vmd->last; }
	IOPCIAddressSpace getBridgeSpace(void) override { IOPCIAddressSpace s; s.bits = 0; s.s.busNum = firstBusNum(); return s; }

	/* Interrupt line and pin read as none: line interrupts lead nowhere here, and a port that thinks it has one gets no message. */
	UInt32 configRead32(IOPCIAddressSpace s, UInt8 r) override {
		volatile uint8_t *c = vmd->at(s, r & ~3); UInt32 v = c ? *(volatile uint32_t *)c : ~0u;
		return c && lineAt(s, r & ~3) && v != ~0u ? v & 0xffff0000 : v;
	}
	UInt16 configRead16(IOPCIAddressSpace s, UInt8 r) override {
		volatile uint8_t *c = vmd->at(s, r & ~1); return !c ? 0xffff : lineAt(s, r & ~1) ? 0 : *(volatile uint16_t *)c;
	}
	UInt8 configRead8(IOPCIAddressSpace s, UInt8 r) override {
		volatile uint8_t *c = vmd->at(s, r); return !c ? 0xff : lineAt(s, r & ~1) ? 0 : *c;
	}
	/* Memory writes are posted, config writes must have arrived before the next step: read back. */
	void configWrite32(IOPCIAddressSpace s, UInt8 r, UInt32 v) override { if (volatile uint8_t *c = vmd->at(s, r & ~3)) { *(volatile uint32_t *)c = v; (void)*(volatile uint32_t *)c; } }
	void configWrite16(IOPCIAddressSpace s, UInt8 r, UInt16 v) override { if (volatile uint8_t *c = vmd->at(s, r & ~1)) { *(volatile uint16_t *)c = v; (void)*(volatile uint16_t *)c; } }
	void configWrite8(IOPCIAddressSpace s, UInt8 r, UInt8 v) override { if (volatile uint8_t *c = vmd->at(s, r)) { *c = v; (void)*c; } }

	IOReturn callPlatformFunction(const OSSymbol *f, bool wait, void *a, void *b, void *c, void *d) override {
		if (f->isEqualTo("GetMessagedInterruptController")) { *(IOPCIMessagedInterruptController **)b = vmd->interrupts; return kIOReturnSuccess; }
		if (f->isEqualTo("GetMessagedInterruptAddress")) {
			uint32_t *m = (uint32_t *)d;
			m[0] = vmd->interrupts->message((unsigned)(uintptr_t)c - kVectorBase); m[1] = m[2] = 0;
			return kIOReturnSuccess;
		}
		if (f->isEqualTo("ResolvePCIInterrupt") || f->isEqualTo("SetDeviceInterrupts")) return kIOReturnUnsupported;
		return IOPCIHostBridge::callPlatformFunction(f, wait, a, b, c, d);
	}
	using IOPCIHostBridge::callPlatformFunction;
protected:
	IOReturn setLinkSpeed(tIOPCILinkSpeed, bool) override { return kIOReturnUnsupported; }
	IOReturn getLinkSpeed(tIOPCILinkSpeed *) override { return kIOReturnUnsupported; }
private:
	static bool lineAt(IOPCIAddressSpace s, UInt8 r) { return !s.es.registerNumExtended && r == kIOPCIConfigInterruptLine; }
	AnathemaVMD *vmd;
};
OSDefineMetaClassAndStructors(AnathemaVMDBridge, IOPCIHostBridge)

/* IOPCIFamily doesn't take a host bridge directly on a PCI device, so there is a service between. It never forgets a host bridge: every later
 * configuration of the PC's PCI buses (a second VMD start, something plugged in) writes properties into what the bridge sat on, through a pointer
 * it holds no reference to. So that object has to outlive the VMD and this kext: a plain IOService, no class of ours, kept for good. Being no
 * class of ours it can't be named in a personality: the bridge is started here. Its power parent is the VMD, the nearest one up that has power
 * management: after sleep the chip comes back before anything behind it is asked. */
bool AnathemaVMD::startBridge() {
	nub = OSTypeAlloc(IOService);
	if (!nub || !nub->init() || !nub->attach(this)) return false;
	nub->setName("vmd");
	/* IOPCIFamily hangs the devices behind under this one in the device tree too. Without a way up from here a drive there has no path,
	   and diskarbitrationd drops it: not in Finder, not in Disk Utility, never mounted. */
	if (!nub->attachToParent(pci, gIODTPlane)) LOG("no place in the device tree: macOS won't show the drives");
	nub->registerService();
	AnathemaVMDBridge *b = OSTypeAlloc(AnathemaVMDBridge);
	SInt32 score = 0;
	if (b && b->init(nullptr) && b->attach(nub)) {
		nub->retain();                          /* for good, see above */
		if (!b->probe(nub, &score) || !b->start(nub)) b->detach(nub);
	}
	OSSafeReleaseNULL(b);
	return true;
}
