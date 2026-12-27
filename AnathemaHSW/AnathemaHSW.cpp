// AnathemaHSW: the 3D engine of Intel's Haswell graphics in macOS. This file is the IOKit side of hgt (hgt.h): registers,
// memory, time and one worker thread. The display part of the same PCI device is AnathemaFB's; who owns which registers
// and GGTT entries is agreed in README.md. Off without the boot argument.
//   anhsw=1        start the engine, check that it writes memory, keep it running
//   anhswtest=N    then N seconds of two clients in turn, each checking its own memory (result in the log)
//   anhswclient=1  then the AnathemaGPU user client, for our own tests as root only (gpu.cpp)
// The device's one interrupt is AnathemaFB's when that sets modes (anfb=33): it calls us from its filter. Without it the worker looks
// every millisecond while there is work. A system sleep stops the engine; jobs that wait run afterwards.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <sys/kauth.h>
#include <sys/vnode.h>
#include <sys/random.h>
#include <sys/signal.h>
#include "hgt.h"
#include "hgt_regs.h"
#include "accel_hsw.h"
#include "gpu.h"
#include "desk.h"
#include "hsw_user.h"
#include "../shared/intel_desk.h"
#include "../shared/anx_off.h"
#include "../NVClean/src/kext/kext.h"
#define HGT_TESTS                       // the self test copies with the execution units
#include "tests/copyjob.h"

#define HLOG(f, ...) IOLog("AnathemaHSW: " f "\n", ##__VA_ARGS__)

class AnathemaHSW : public IOService {
	OSDeclareDefaultStructors(AnathemaHSW)
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	bool startOn(IOService *provider);
	void stop(IOService *provider) override;
	void systemWillShutdown(IOOptionBits what) override;
	IOReturn setPowerState(unsigned long state, IOService *) override;
private:
	IOPCIDevice *pci;
	IOMemoryMap *bar;
	volatile uint8_t *mmio;
	Hgt *h;                         // 1 MB: never on a stack
	IOLock *lock;                   // around every call into hgt
	bool ending, running, managed;
	uint32_t rearm;                 // so many times more, once a second, AnathemaFB is asked to open the interrupt's mask: a sleep closes it, and it may wake after us
	IOService *gpu;
	IOService *display;             // AnathemaFB, once it calls us on interrupts
	thread_call_t wake;
	volatile SInt32 irqs;
	void hook(bool on);
	static void onInterrupt(void *self);
	HgtOps ops();
	bool startEngine();
	bool desktop;                   // it is to draw the desktop, not only our tests
	bool selfTest(uint32_t seconds);     // the engine does what it is told
	void halt();
	static void worker(void *self, wait_result_t);
};
OSDefineMetaClassAndStructors(AnathemaHSW, IOService)

// the one engine there is, for accel_hsw.cpp
static IOLock *gLock;
static bool *gWake;
static bool gSlept;                                 // the machine sleeps or is about to: programs' calls wait here until the engine is back
void hswLock() { IOLockLock(gLock); while (gSlept) IOLockSleep(gLock, &gSlept, THREAD_UNINT); }
void hswUnlock() { IOLockUnlock(gLock); }
void hswWork() { IOLockWakeup(gLock, gWake, false); }
void hswSleepMs(uint32_t ms) { IOSleep(ms); }
// A signal is taken when the call returns, not before. Once the exit has begun (exit(), a crash, a signal another thread took) xnu tells of none
int hswLeaving()
{
	proc_t p = proc_self();
	if (!p) return HSW_GOES;                                // xnu gives none any more once another thread has begun the exit, and releasing none is a panic (leave, 2026-12-23)
	const bool exits = proc_exiting(p);
	proc_rele(p);
	if (exits || proc_issignal(proc_selfpid(), sigmask(SIGKILL))) return HSW_GOES;
	return proc_issignal(proc_selfpid(), sigmask(SIGTERM) | sigmask(SIGINT) | sigmask(SIGHUP) | sigmask(SIGQUIT) | sigmask(SIGABRT)) ? HSW_CALLED : HSW_STAYS;
}
static SInt64 heldBytes, heldPages;                 // to see that nothing stays when the last client is gone
void *hswAlloc(size_t n) { void *p = IOMallocZero(n); if (p) OSAddAtomic64((SInt64)n, &heldBytes); return p; }
void hswFree(void *p, size_t n) { OSAddAtomic64(-(SInt64)n, &heldBytes); IOFree(p, n); }

// Public xnu, bsd/sys/codesign.h, sys/proc_private.h (com.apple.kpi.private): not in the SDK's headers
extern "C" { uint8_t *cs_get_cdhash(struct proc *); vnode_t proc_getexecutablevnode(proc_t); }
uint32_t hswUserOf(kauth_cred_t c) { return hswUserId(kauth_cred_getuid(c), kauth_cred_getruid(c), kauth_cred_getsvuid(c)); }        // also for gpulimit.cpp: AGPU_USER_ID in build.sh
HgtOwner hswSelf()
{
	HgtOwner o = {(uint32_t)proc_selfpid(), hswUserOf(kauth_cred_get()), {}};
	proc_t p = proc_self();
	if (!p) return o;                                       // it exits already, see hswLeaving()
	if (const uint8_t *hash = cs_get_cdhash(p)) memcpy(o.code, hash, sizeof o.code);
	else if (vnode_t v = proc_getexecutablevnode(p)) {      // not signed: its file, by number
		struct vnode_attr a;
		VATTR_INIT(&a); VATTR_WANTED(&a, va_fsid); VATTR_WANTED(&a, va_fileid);
		if (!vnode_getattr(v, &a, vfs_context_current())) { memcpy(o.code, &a.va_fileid, 8); memcpy(o.code + 8, &a.va_fsid, 4); }
		vnode_put(v);
	}
	proc_rele(p);
	return o;
}

static uint64_t nowNs(void *) { uint64_t t; absolutetime_to_nanoseconds(mach_absolute_time(), &t); return t; }
static void logLine(void *, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void logLine(void *, const char *f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); HLOG("%s", b); }

static bool dmaAlloc(void *, uint32_t pages, HgtMem *m)
{
	// 39 bits: what a page table entry of this chip can name
	IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, pages * 4096ull, 0x7ffffff000ull);
	if (!d) return false;
	uint64_t *bus = (uint64_t *)IOMalloc(pages * sizeof(uint64_t));
	bool ok = bus && d->prepare() == kIOReturnSuccess;
	if (!ok) { if (bus) IOFree(bus, pages * sizeof(uint64_t)); d->release(); return false; }
	for (uint32_t i = 0; i < pages; i++) { IOByteCount n; bus[i] = d->getPhysicalSegment(i * 4096ull, &n, kIOMemoryMapperNone); }
	bzero(d->getBytesNoCopy(), pages * 4096ull);
	OSAddAtomic64(pages, &heldPages);
	m->cpu = d->getBytesNoCopy(); m->bus = bus; m->pages = pages; m->handle = d;
	return true;
}
static void dmaFree(void *, HgtMem *m)
{
	IOBufferMemoryDescriptor *d = (IOBufferMemoryDescriptor *)m->handle;
	d->complete();
	d->release();
	OSAddAtomic64(-(SInt64)m->pages, &heldPages);
	IOFree(m->bus, m->pages * sizeof(uint64_t));
}

HgtOps AnathemaHSW::ops()
{
	HgtOps o;
	o.ctx = (void *)mmio;
	o.rd = [](void *c, uint32_t r) { return *(volatile uint32_t *)((volatile uint8_t *)c + r); };
	o.wr = [](void *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)((volatile uint8_t *)c + r) = v; };
	o.now = nowNs;
	o.delay = [](void *, uint32_t us) { if (us < 1000) IODelay(us); else IOSleep(us / 1000); };        // the long ones: between two tries to get the engine back
	o.alloc = dmaAlloc;
	o.free = dmaFree;
	o.read = [](void *, uint64_t bus, void *to) {       // no mapping of the page is needed for this
		IOMemoryDescriptor *d = IOMemoryDescriptor::withAddressRange(bus, 4096, kIODirectionOut | kIOMemoryMapperNone, nullptr);
		if (!d) return false;
		bool ok = d->prepare() == kIOReturnSuccess;
		if (ok) { ok = d->readBytes(0, to, 4096) == 4096; d->complete(); }
		d->release();
		return ok;
	};
	o.random = [](void *) { uint64_t v; read_random(&v, sizeof v); return v; };
	o.log = logLine;
	return o;
}

IOService *AnathemaHSW::probe(IOService *provider, SInt32 *score)
{
	IOPCIDevice *d = OSDynamicCast(IOPCIDevice, provider);
	const uint16_t device = d ? d->configRead16(kIOPCIConfigDeviceID) : 0;
	uint32_t on = intelDeskDefault(device);
	PE_parse_boot_argn("anhsw", &on, sizeof on);
	if (!d || !on || !hgtProbe(device) || anxOff("hsw") || !IOService::probe(provider, score)) return nullptr;
	hswByDefault = intelDeskDefault(device);
	if (hswClientLevel() >= HSW_CLIENT_DESKTOP) d->setProperty(kIntelDeskWait, true);       // until the worker knows more; this early: intel_desk.h
	return this;
}

bool AnathemaHSW::start(IOService *provider)
{
	if (startOn(provider)) return true;
	provider->setProperty(kIntelDeskWait, false);           // nobody will decide it any more
	return false;
}

bool AnathemaHSW::startOn(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	pci = OSDynamicCast(IOPCIDevice, provider);
	IODeviceMemory *aperture = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	pci->setMemoryEnable(true);
	bar = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
	lock = gLock ? gLock : IOLockAlloc();             // never freed: a program may still hold a connection
	gLock = lock;
	gWake = &ending;
	h = (Hgt *)IOMallocZero(sizeof(Hgt));             // halt() reads it, also when something else is missing
	if (!aperture || !bar || bar->getLength() < 0x400000 || !lock || !h) { HLOG("BARs or memory missing"); halt(); IOService::stop(provider); return false; }
	mmio = (volatile uint8_t *)bar->getVirtualAddress();
	pci->setBusMasterEnable(true);
	desktop = hswClientLevel() >= HSW_CLIENT_DESKTOP;
	thread_t t;
	running = true;
	if (kernel_thread_start(worker, this, &t) != KERN_SUCCESS) { running = false; halt(); IOService::stop(provider); return false; }
	thread_deallocate(t);
	// Above the PCI device in the power tree: we stop before it loses its power and start when it is back
	static IOPMPowerState states[2] = {{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, {kIOPMPowerStateVersion1, kIOPMDeviceUsable, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}};
	PMinit();
	provider->joinPMtree(this);
	registerPowerDriver(this, states, 2);
	managed = true;
	makeUsable();
	return true;
}

IOReturn AnathemaHSW::setPowerState(unsigned long state, IOService *)
{
	if (!lock) return kIOPMAckImplied;
	IOLockLock(lock);
	if (h && h->up && !ending && !state && !gSlept) {
		gSlept = true;
		const uint64_t t = nowNs(nullptr);
		hgtSleep(h);
		HLOG("the machine sleeps: engine off after %llu ms, %u jobs wait", (nowNs(nullptr) - t) / 1000000, h->put - h->done);
	} else if (h && state && gSlept) {
		const uint64_t t = nowNs(nullptr);
		const int e = hgtWake(h);
		HLOG("awake again: %s after %llu ms", e ? "the engine does NOT come back" : "engine on", (nowNs(nullptr) - t) / 1000000);
		rearm = 10;
		gSlept = false;
		IOLockWakeup(lock, &gSlept, false);
		IOLockWakeup(lock, &ending, false);
	}
	IOLockUnlock(lock);
	return kIOPMAckImplied;
}

// Called by AnathemaFB in its interrupt filter, with the master bit off and its register lock held: no lock here, nothing slow
void AnathemaHSW::onInterrupt(void *self)
{
	AnathemaHSW *me = (AnathemaHSW *)self;
	auto r = [me](uint32_t a) { return (volatile uint32_t *)(me->mmio + a); };
	uint32_t gt = *r(GTIIR), pm = *r(PMIIR);
	if (gt) *r(GTIIR) = gt;
	if (pm) *r(PMIIR) = pm;
	if (gt & GT_RENDER_USER) { me->irqs++; thread_call_enter(me->wake); }
}

// Without our lock: AnathemaFB takes its own
void AnathemaHSW::hook(bool on)
{
	if (on && !display) {
		OSDictionary *d = IOService::serviceMatching("AnathemaFB");
		OSIterator *all = d ? IOService::getMatchingServices(d) : nullptr;     // one for each display: ours is on the same PCI device
		OSSafeReleaseNULL(d);
		IOService *fb = nullptr;
		while (all && (fb = OSDynamicCast(IOService, all->getNextObject())) && fb->getProvider() != pci) {}
		if (fb) fb->retain();
		OSSafeReleaseNULL(all);
		if (!fb) return;
		if (!wake && !(wake = thread_call_allocate([](thread_call_param_t, thread_call_param_t) { hswWork(); }, nullptr))) { fb->release(); return; }
		if (fb->callPlatformFunction("AnathemaIntelGTInterrupt", false, (void *)&onInterrupt, this, nullptr, nullptr) != kIOReturnSuccess) { fb->release(); return; }
		display = fb;
		IOLockLock(lock);
		if (h && h->up) hgtIrq(h, true);
		IOLockUnlock(lock);
		HLOG("interrupts come through AnathemaFB");
	} else if (!on) {
		if (display) display->callPlatformFunction("AnathemaIntelGTInterrupt", false, nullptr, nullptr, nullptr, nullptr);
		OSSafeReleaseNULL(display);                     // from here on nobody calls us
		if (wake) { thread_call_cancel_wait(wake); thread_call_free(wake); wake = nullptr; }
	}
}

// Engine stopped and reset, our GGTT entries empty, forcewake released. Bus mastering stays: the display part needs it
void AnathemaHSW::halt()
{
	if (gpu) { hswGpuGone(gpu); gpu = nullptr; }
	if (lock) {
		IOLockLock(lock);
		ending = true;
		gSlept = false;                                 // calls that waited for the end of a sleep go on, and see that it is over
		IOLockWakeup(lock, &gSlept, false);
		if (h) h->closing = true;
		while (h && h->checks) {
			uint64_t until;
			clock_interval_to_deadline(1, kMillisecondScale, &until);
			IOLockSleepDeadline(lock, &ending, *(AbsoluteTime *)&until, THREAD_UNINT);
		}
		while (running) { IOLockWakeup(lock, &ending, false); IOLockSleep(lock, &running, THREAD_UNINT); }
		if (gpu) { IOLockUnlock(lock); hswGpuGone(gpu); gpu = nullptr; IOLockLock(lock); }       // the worker published it after the look above
		if (h && h->up) hgtStop(h);
		hswAccelUse(nullptr, 0);                        // only now, in the same breath: from here on programs' pages are given back without asking the chip
		IOLockUnlock(lock);
		hook(false);
		hswDeskEnd();
	}
	lock = nullptr;
	if (h) IOFree(h, sizeof(Hgt));
	h = nullptr;
	OSSafeReleaseNULL(bar);
}
void AnathemaHSW::stop(IOService *provider) { if (managed) PMstop(); managed = false; halt(); IOService::stop(provider); }
void AnathemaHSW::systemWillShutdown(IOOptionBits what) { halt(); IOService::systemWillShutdown(what); }

// On the worker's thread, so that a desktop's start has its record on the disk before the engine is touched
bool AnathemaHSW::startEngine()
{
	if (desktop && !hswDeskMay(pci, &ending)) { pci->setProperty(kIntelDeskWait, false); return false; }
	IODeviceMemory *aperture = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	HgtOps o = ops();
	int e = HGT_ELOST;
	uint32_t cut = 0;
	IOLockLock(lock);
	if (!ending) {
		e = hgtStart(h, &o, aperture->getLength());
		if (!e && PE_parse_boot_argn("anhswcut", &cut, sizeof cut) && cut) { h->everyCut = true; HLOG("TEST: jobs stop at every dispatch and draw, with a whole change of program there"); }
		if (!e) hswAccelUse(h, pci->configRead16(kIOPCIConfigDeviceID));
	}
	IOLockUnlock(lock);
	if (e && !ending) HLOG("the engine doesn't start (%d); left alone", e);
	if (e && desktop) hswDeskFailed("the chip's engine did not start");
	return !e;
}

void AnathemaHSW::worker(void *arg, wait_result_t)
{
	AnathemaHSW *me = (AnathemaHSW *)arg;
	if (!me->startEngine()) {
		IOLockLock(me->lock);
		me->running = false;
		IOLockWakeup(me->lock, &me->running, false);
		IOLockUnlock(me->lock);
		return;
	}
	uint32_t seconds = 0;
	PE_parse_boot_argn("anhswtest", &seconds, sizeof seconds);
	uint32_t loseAt = 0;                    // a test's: the engine is lost after so many jobs of WindowServer
	PE_parse_boot_argn("anhswlose", &loseAt, sizeof loseAt);
	const bool works = me->selfTest(seconds);
	me->gpu = hswGpuPublish(me, works);
	if (me->desktop && !(works && me->gpu)) hswDeskFailed("the chip did not pass its own test");
	else if (me->desktop) hswDeskOffered();
	bool toldLost = false;
	IOLockLock(me->lock);
	uint64_t said = 0, asked = 0;
	uint32_t before = 0, tries = 0;
	SInt32 seen = 0;
	while (!me->ending) {
		if (gSlept) {
			uint64_t until;
			clock_interval_to_deadline(100, kMillisecondScale, &until);
			IOLockSleepDeadline(me->lock, &me->ending, *(AbsoluteTime *)&until, THREAD_UNINT);
			continue;
		}
		uint64_t jobs = me->h->st.jobs + me->h->st.hangs;
		const uint64_t *desk = me->h->st.desk;
		if (loseAt && desk[0] + desk[1] + desk[2] + desk[3] + desk[4] + desk[5] >= loseAt) loseAt = 0, hgtLose(me->h);
		hgtPump(me->h);
		if (jobs != me->h->st.jobs + me->h->st.hangs || (me->h->lost && !toldLost)) hswAccelDone();
		if (me->h->lost && !toldLost) {
			// AnathemaAccel offers no Metal from here on, so the next WindowServer draws in software on the firmware's screen
			toldLost = true;
			if (me->desktop) {
				IOLockUnlock(me->lock);
				nvc_accel_mark_off(me->pci, "the chip's engine stopped working");        // desk.cpp writes it down
				HLOG("the engine no longer works: the desktop is drawn in software from WindowServer's next start");
				IOLockLock(me->lock);
				if (me->ending) break;
			}
		}
		if (nowNs(nullptr) - said > 60000000000ull && me->h->st.jobs) {
			said = nowNs(nullptr);
			HLOG("%llu jobs in %llu parts, %llu interrupted by others, %llu switches, clearing %llu us each, wrong directory %llu, hangs %llu, resets %llu, interrupts %d", me->h->st.jobs, me->h->st.parts, me->h->st.cuts, me->h->st.switches, me->h->st.clears ? me->h->st.clearNs / me->h->st.clears / 1000 : 0,
			     me->h->st.badDir, me->h->st.hangs, me->h->st.resets, (int)me->irqs);
			const uint64_t *d = me->h->st.desk;
			if (d[4] + d[5]) HLOG("WindowServer's jobs since the start by the time after its last one's end: %llu below 0.1 ms, %llu below 0.3, %llu below 1, %llu below 4, %llu later; %llu while it had others", d[0], d[1], d[2], d[3], d[4], d[5]);
		}
		if (!me->display && tries < 300 && nowNs(nullptr) - asked > 1000000000) {       // it may come up long after us
			asked = nowNs(nullptr), tries++;
			IOLockUnlock(me->lock);
			me->hook(true);
			IOLockLock(me->lock);
			if (me->ending) break;
		}
		if (me->display && me->rearm && nowNs(nullptr) - asked > 1000000000) {
			asked = nowNs(nullptr), me->rearm--;
			IOLockUnlock(me->lock);
			me->display->callPlatformFunction("AnathemaIntelGTInterrupt", false, (void *)&onInterrupt, me, nullptr, nullptr);
			IOLockLock(me->lock);
			if (me->ending) break;
		}
		if (gSlept) continue;
		uint32_t clients = 0;
		for (uint32_t i = 1; i < HGT_SPACES; i++) clients += me->h->space[i].open;
		if (before && !clients && me->gpu) HLOG("no client left: %lld pages and %lld bytes held, %u entries or pages left over; %llu jobs, hangs %llu, resets %llu, stopped sooner %llu, in a wrong directory %llu (bit 0 read as set %llu), threads still to start %llu (asked again %llu), refused %llu", heldPages, heldBytes, hgtLeftovers(me->h),
		                                        me->h->st.jobs, me->h->st.hangs, me->h->st.resets, me->h->st.reined, me->h->st.wrongRuns, me->h->st.oddDir, me->h->st.spawns, me->h->st.spawnWaits, me->h->st.refused);
		before = clients;
		uint64_t until;
		const uint32_t us = hgtNextLook(me->h, nowNs(nullptr), me->irqs != seen);
		clock_interval_to_deadline(us, kMicrosecondScale, &until);
		seen = me->irqs;
		IOLockSleepDeadline(me->lock, &me->ending, *(AbsoluteTime *)&until, THREAD_UNINT);
	}
	me->running = false;
	IOLockWakeup(me->lock, &me->running, false);
	IOLockUnlock(me->lock);
}

bool AnathemaHSW::selfTest(uint32_t seconds)
{
	IOLockLock(lock);
	const uint32_t dw[] = {MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, hgtHwsGGTT(h) + HGT_HWS_TEST * 4, 0x600df00d};
	int e = hgtRunRing(h, dw, 4);
	HLOG("store from the ring: %d, memory says %x (%s)", e, hgtHwsRead(h, HGT_HWS_TEST), hgtHwsRead(h, HGT_HWS_TEST) == 0x600df00d ? "right" : "WRONG");
	const bool stored = !e && hgtHwsRead(h, HGT_HWS_TEST) == 0x600df00d;
	HgtSpace *s[2] = {};
	HgtMem code[2] = {}, data[2] = {}, tool[2] = {};
	bool ok = !e && seconds;
	for (int k = 0; ok && k < 2; k++)
		ok = (s[k] = hgtOpen(h, &e)) && dmaAlloc(nullptr, 1, &code[k]) && dmaAlloc(nullptr, 2, &data[k]) && dmaAlloc(nullptr, 1, &tool[k]) && !hgtMap(h, s[k], 0x20000, tool[k].bus, 1) && !hgtMap(h, s[k], 0x10000, code[k].bus, 1) && !hgtMap(h, s[k], 0x400000, data[k].bus, 2);
	for (int k = 0; ok && k < 2; k++) copyPair((uint32_t *)tool[k].cpu, 0, 0x400000, 0x401000);
	uint64_t end = nowNs(nullptr) + seconds * 1000000000ull, rounds = 0, wrong = 0, seq;
	uint32_t before[2] = {};
	while (ok && !ending && !wrong && !h->lost && nowNs(nullptr) < end) {
		rounds++;
		for (uint32_t k = 0; k < 2; k++) {              // the word from last time to the second page, then a new one
			uint32_t *b = (uint32_t *)code[k].cpu, *p = copyPages(b, 0x20000, 0, 1);
			const uint32_t t[] = {MI(OP_STORE_DW, 2), 0, 0x400000, (uint32_t)rounds * 2 + k, MI(OP_BATCH_END, 0), 0};
			memcpy(p, t, sizeof t);
			HgtBatch batch{0x10000, (uint32_t)((char *)(p + 6) - (char *)b)};
			if (hgtSubmit(h, s[k], &batch, 1, &seq)) wrong++;
		}
		while (!hgtIdle(h)) hgtPump(h);
		for (uint32_t k = 0; k < 2; k++) {
			volatile uint32_t *d = (volatile uint32_t *)data[k].cpu;
			if (d[0] != (uint32_t)rounds * 2 + k || d[1024] != before[k]) { wrong++; HLOG("round %llu client %u: %x and %x", rounds, k, d[0], d[1024]); }
			before[k] = (uint32_t)rounds * 2 + k;
		}
		if (!(rounds & 63)) { IOLockUnlock(lock); IOSleep(1); IOLockLock(lock); }
	}
	if (seconds) HLOG("two clients in turn: %llu rounds, %llu switches, worst %llu us, wrong %llu, wrong directory %llu, hangs %llu, resets %llu%s", rounds, h->st.switches, h->st.switchNsMax / 1000, wrong, h->st.badDir,
	                  h->st.hangs, h->st.resets, ok ? "" : " (not set up)");
	for (int k = 0; k < 2; k++) { if (s[k]) hgtClose(h, s[k]); if (code[k].cpu) dmaFree(nullptr, &code[k]); if (data[k].cpu) dmaFree(nullptr, &data[k]); if (tool[k].cpu) dmaFree(nullptr, &tool[k]); }
	const bool good = stored && !wrong && !h->lost;
	IOLockUnlock(lock);
	return good;
}
