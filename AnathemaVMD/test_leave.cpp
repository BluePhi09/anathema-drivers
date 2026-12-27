// The driver itself on a made-up IOKit: does the interrupt controller leave with the VMD, exactly once, on every way out of start() too,
// and does nobody meet a freed one? And what IOPCIFamily keeps of the host bridge for ever, does that stay? Built and run by test_leave.py (AnathemaVMD.cpp is driver.inc).
#define IOService Plain                                     /* the real ones need more than that file has: below */
#define IOPCIDevice PlainDevice
#include "../shared/test_iokit.h"
#undef IOService
#undef IOPCIDevice
struct IOService;
typedef uint16_t UInt16; typedef int32_t SInt32, IOInterruptVectorNumber; typedef uint32_t IORangeScalar;
static int bad;
static void ok(bool yes, const char *what) { if (!yes || loud) printf("%-90s %s\n", what, yes ? "ok" : "FAILED"); bad += !yes; }
typedef void (*IOInterruptHandler)(void *, void *, IOService *, int); typedef void (*IOInterruptAction)(OSObject *, void *, IOService *, int);
struct Source { OSData *vectorData; };
struct IOInterruptVector { char interruptActive, interruptDisabledSoft, interruptDisabledHard, interruptRegistered; IOService *nub; int source; IOInterruptHandler handler; void *target, *refCon, *sharedController; };
enum { kIOInterruptTypePCIMessagedX = 0x20000, kIOPCIMSIXCapability = 0x11, kIOPCIConfigDeviceID = 2, kIOPCIConfigBaseAddress2 = 0x18, kIOPCIConfigBaseAddress4 = 0x20, kIOPMAckImplied = 0, kIOPMSoftSleep = 0, kIOPMInitialDeviceState = 0, kIOReturnNoResources = 77 };
static const IORegistryPlane *gIODTPlane;

// ---- a service that is somebody's client, and goes the way IOKit takes it: stop() and detach() later, on another occasion (pump)
struct Platform;
static Platform *platform();
struct IOService : Plain {
	Source *_interruptSources;
	IOService *on; std::vector<IOService *> clients; int terminated;
	virtual bool attach(IOService *p) { if (refused()) return false; on = p; on->clients.push_back(this); retain(); return true; }
	virtual void detach(IOService *) { if (!on) return; auto &c = on->clients; for (size_t i = 0; i < c.size(); i++) if (c[i] == this) { c.erase(c.begin() + i); on = nullptr; release(); return; } }
	IOService *getProvider() const { return on; }
	virtual bool start(IOService *) { return true; } virtual void stop(IOService *) {} virtual IOReturn setPowerState(unsigned long, IOService *) { return 0; }
	bool terminate(IOOptionBits = 0) { terminated++; return true; }
	virtual bool didTerminate(IOService *, IOOptionBits, bool *) { return true; }
	virtual IOReturn callPlatformFunction(const OSSymbol *f, bool w, void *a, void *b, void *c, void *d) { return on ? on->callPlatformFunction(f, w, a, b, c, d) : kIOReturnUnsupported; }
	virtual void joinPMtree(IOService *) {}
	void setName(const char *) {} bool attachToParent(IOService *, const IORegistryPlane *) { return true; } void detachFromParent(IOService *, const IORegistryPlane *) {}
	void changePowerStateToPriv(int) {} template <class T> void registerPowerDriver(T, IOPMPowerState *, unsigned) {}
	static Platform *getPlatform() { return platform(); }
	void pump() { for (size_t i = 0; i < clients.size();) { IOService *c = clients[i]; c->pump(); if (c->terminated) { c->stop(this); c->detach(this); } else i++; } }
};
static OSObject *kOSBooleanTrue = new OSObject;
struct Platform : IOService {
	std::map<std::string, IOService *> named; int left, busy;            // busy: own vectors still registered
	bool atInterruptLevel() { return false; } bool idle = false; OSObject *getProperty(const char *) { return idle ? kOSBooleanTrue : nullptr; }
	void registerInterruptController(const OSSymbol *n, IOService *c) { ok(!named.count(n->s), "no two controllers of one name"); c->retain(); named[n->s] = c; }
	IOReturn deregisterInterruptController(OSSymbol *n) { left++; ok(!busy, "it leaves only after our own vectors were given back"); auto i = named.find(n->s); if (i == named.end()) { ok(false, "deregistered under its own name"); return 1; } i->second->release(); named.erase(i); return 0; }
};
static Platform *platform() { static Platform *p = new Platform; return p; }
struct Mapped : IOMemoryMap { size_t getLength() override { return 2 << 20; } };
#define IODeviceMemory WindowOfVMD	// test_iokit.h has a smaller one
struct IODeviceMemory : OSObject { size_t getLength() { return 32 << 20; } uint64_t getPhysicalAddress() { return 0xe0000000; } };
typedef Platform IOPlatformExpert; enum { kPCIPMCSPowerStateMask = 3, kPCIPMCSPowerStateD3 = 3, kIOPCIConfigShadowPermanent = 1 };
struct IOPCIDevice : IOService {
	IODeviceMemory windows; bool opened, dead, dies; struct { OSObject *t; IOInterruptAction f; } own[8];
	const char *kind() const override { return "IOPCIDevice"; }
	IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) override { return kIOReturnSuccess; }       // the PC's own tables
	bool open(IOService *) { return !refused() && (opened = true); } void close(IOService *) { ok(opened, "closed once"); opened = false; }
	uint16_t configRead16(int r) { return dead ? 0xffff : r == kIOPCIConfigDeviceID ? 0x201d : r == 0x82 ? 3 : r == 0x44 ? pmcs : pmcs ? 0xffff : 0; } void configWrite16(int r, uint16_t v) { if (r == 0x44 && !v) on(); }
	void setMemoryEnable(bool) {} void setBusLeadEnable(bool) {}
	IOMemoryMap *mapDeviceMemoryWithRegister(int, int) { return refused() ? nullptr : new Mapped; } IODeviceMemory *getDeviceMemoryWithRegister(int) { return &windows; }
	/* D3 as a card and IOPCIFamily do it: what is written there is lost for `slow` tries, the configuration space comes back empty until it is restored */
	uint32_t space[6] = { 0xc0000004, 1, 0xd0000000, 0, 0xe0000004, 2 }, copy[6]; int pmcs = 0, slow = 0, odd = 0, saves = 0, restores = 0, wants = 0;
	bool findPCICapability(int id, UInt8 *c) { *c = id == kIOPCICapabilityIDPowerManagement ? 0x40 : 0x80; return true; }
	IOReturn enablePCIPowerManagement(int s) { wants = s; return kIOReturnSuccess; }
	uint32_t configRead32(int r) { if (odd) { odd--; return 0x5a5a5a5a; } return dead || pmcs ? ~0u : space[(r - 0x10) / 4]; }
	void saveDeviceState(unsigned) { saves++; memcpy(copy, space, sizeof copy); }
	void restoreDeviceState() { restores++; if (!pmcs) memcpy(space, copy, sizeof copy); }
	bool placed() { static const uint32_t at[6] = { 0xc0000004, 1, 0xd0000000, 0, 0xe0000004, 2 }; return !memcmp(space, at, sizeof at); }
	void on() { if (slow) { slow--; return; } if (pmcs) memset(space, 0, sizeof space); pmcs = 0; }
	void sleeps() { if (!saves) memcpy(copy, space, sizeof copy); if (wants == 3) pmcs = 3; } void wakes() { on(); restoreDeviceState(); restores--; }
	IOReturn configureInterrupts(int, int, int) { return refused(); }
	IOReturn getInterruptType(int i, int *t) { *t = kIOInterruptTypePCIMessagedX; return i < 4 ? 0 : 1; }
	IOReturn registerInterrupt(int i, OSObject *t, IOInterruptAction f) { if (refused()) return 1; own[i] = { t, f }; platform()->busy++; return 0; }
	void enableInterrupt(int) { if (dies) dead = true; } void disableInterrupt(int) {}
	void unregisterInterrupt(int i) { if (own[i].f) platform()->busy--; own[i] = {}; }              // doesn't wait for a handler that just began: the family's doesn't either
	uint64_t getRegistryEntryID() { return 0x123; }
};
struct IOMapper : OSObject { static IOMapper *copyMapperForDevice(IOService *) { return nullptr; } };
typedef int IOInterruptState; struct IOSimpleLock { std::mutex m; };
static IOSimpleLock *IOSimpleLockAlloc() { return refused() ? nullptr : new IOSimpleLock; } static void IOSimpleLockFree(IOSimpleLock *l) { delete l; }
static int IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { l->m.lock(); return 0; } static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, int) { l->m.unlock(); }
union IOPCIAddressSpace { uint32_t bits; struct { uint32_t registerNum:8, functionNum:3, deviceNum:5, busNum:8, registerNumExtended:4, reserved:3, reloc:1; } es, s; };

// ---- the family's host bridge: its configurator keeps a bare pointer to what each one sat on, for ever, and writes into all of them at every configuration
static std::vector<IOService *> known; static int bridges, kept;        // kept: for a bridge that then didn't start
static void configureAll() { for (auto *n : known) { ok(typeid(*n) == typeid(IOService), "what the family keeps is no class of ours"); n->setProperty("IOPCIConfigured", true); } }
typedef int tIOPCILinkSpeed; enum { kIOPCIConfigInterruptLine = 0x3c };
struct IOPCIHostBridge : IOService {
	struct Meta { unsigned getClassSize() { return sizeof(IOPCIHostBridge); } }; static Meta gMetaClass;
	bool probed; IOPCIHostBridge() { bridges++; } ~IOPCIHostBridge() { bridges--; }
	virtual bool init(void *) { return true; }
	virtual IOService *probe(IOService *, SInt32 *) { probed = true; return this; }
	virtual bool configure(IOService *) { return !refused(); }
	bool start(IOService *p) override { ok(probed, "probe() before start()"); if (!configure(p)) { kept++; return false; } known.push_back(p); configureAll(); return true; }
	bool addBridgeMemoryRange(uint64_t, uint64_t, bool) { return true; }
	virtual IODeviceMemory *ioDeviceMemory() = 0; virtual UInt8 firstBusNum() = 0; virtual UInt8 lastBusNum() = 0; virtual IOPCIAddressSpace getBridgeSpace() = 0;
	virtual UInt32 configRead32(IOPCIAddressSpace, UInt8) = 0; virtual UInt16 configRead16(IOPCIAddressSpace, UInt8) = 0; virtual UInt8 configRead8(IOPCIAddressSpace, UInt8) = 0;
	virtual void configWrite32(IOPCIAddressSpace, UInt8, UInt32) = 0; virtual void configWrite16(IOPCIAddressSpace, UInt8, UInt16) = 0; virtual void configWrite8(IOPCIAddressSpace, UInt8, UInt8) = 0;
	virtual IOReturn setLinkSpeed(tIOPCILinkSpeed, bool) = 0; virtual IOReturn getLinkSpeed(tIOPCILinkSpeed *) = 0;
};
IOPCIHostBridge::Meta IOPCIHostBridge::gMetaClass;

// ---- the family's controller: the behaviour ours builds on
static std::function<void()> meanwhile;                  // another processor's turn, once, when an interrupt is switched off
static std::atomic<int> controllers;                        // that live
struct IOPCIMessagedInterruptController : IOService {
	struct Meta { unsigned getClassSize() { return sizeof(IOPCIMessagedInterruptController); } }; static Meta gMetaClass;
	IOInterruptVector vectors[128];
	IOPCIMessagedInterruptController() { controllers++; } ~IOPCIMessagedInterruptController() { controllers--; }
	bool init(int, int, int) { if (!attach(platform())) return false; auto *n = copyName(); platform()->registerInterruptController(n, this); n->release(); return true; }
	virtual const OSSymbol *copyName(const IORegistryPlane * = nullptr) const = 0;
	IOInterruptVector *at(IOService *nub, int s) { return &vectors[*(const int *)nub->_interruptSources[s].vectorData->getBytesNoCopy()]; }
	virtual IOReturn registerInterrupt(IOService *nub, int s, void *t, IOInterruptHandler h, void *r) { auto *v = at(nub, s); if (v->interruptRegistered) return kIOReturnNoResources; v->handler = h; v->target = t; v->refCon = r; v->nub = nub; v->source = s; v->interruptDisabledHard = v->interruptDisabledSoft = v->interruptRegistered = 1; return 0; }
	virtual IOReturn unregisterInterrupt(IOService *nub, int s) { auto *v = at(nub, s); if (!v->interruptRegistered) return 0; disableInterrupt(nub, s); *v = {}; return 0; }
	virtual IOReturn enableInterrupt(IOService *nub, int s) { auto *v = at(nub, s); v->interruptDisabledSoft = v->interruptDisabledHard = 0; return 0; }
	virtual IOReturn disableInterrupt(IOService *nub, int s) { if (meanwhile) { auto f = meanwhile; meanwhile = nullptr; f(); } at(nub, s)->interruptDisabledSoft = 1; return 0; }
	virtual void enableVector(int, IOInterruptVector *) {}
	virtual void deallocateInterrupt(UInt32) {} virtual uint32_t getDeviceMSILimit(IOPCIDevice *, uint32_t) { return 0; }
	virtual bool allocateInterruptVectors(IOService *, uint32_t, IORangeScalar *s) { *s = 3; return true; }
};
IOPCIMessagedInterruptController::Meta IOPCIMessagedInterruptController::gMetaClass;
#define private public
#define protected public
#include "driver.inc"

static IOPCIDevice *pci;
static AnathemaVMD *begin() {
	auto *d = new AnathemaVMD; const int was = failAt; failAt = 0; d->attach(pci); failAt = was; asked = 0;
	if (d->start(pci)) return d;
	d->detach(pci); d->release(); return nullptr;
}
static void goes(IOService *s) { s->terminate(); for (auto *c : s->clients) goes(c); }
static void end(AnathemaVMD *d) { bool defer = false; d->didTerminate(pci, 0, &defer); goes(d); pci->pump(); d->release(); platform()->pump(); }
/* a device behind the VMD, with the bare pointer to the controller IOKit gives it */
struct Behind { IOService *nub = new IOService; IOPCIMessagedInterruptController *c; Source s[1];
	Behind(AnathemaVMD *d, int vector) : c(d->interrupts) { s[0].vectorData = OSData::withBytes(&vector, sizeof vector); nub->_interruptSources = s; IORangeScalar at; ((AnathemaVMDInterrupts *)c)->allocateInterruptVectors(nub, 1, &at); }
	~Behind() { s[0].vectorData->release(); nub->release(); } };
static void nothingToDo(void *, void *, IOService *, int) {}
static std::atomic<bool> in, out;
static void slow(void *, void *, IOService *, int) { in = true; usleep(100000); out = true; }

int main() {
	loud = getenv("LOUD"); pci = new IOPCIDevice; platform(); const int before = objects;
	auto clean = [&](const char *what) { configureAll(); ok(!controllers && !bridges && objects - before - (int)known.size() - kept == 0 && platform()->named.empty() && platform()->clients.empty() && !platform()->busy && !pci->opened, what); };
	int gaveUp = 0, made = 0, alone = 0;
	for (int n = 1;; n++) {                                         // whatever start() asks for is refused once
		failAt = n; platform()->left = 0; AnathemaVMD *d = begin(); const bool all = asked < n; failAt = 0; platform()->pump();
		if (d && !all && !bridges) { alone++; end(d); clean("a VMD whose host bridge didn't start goes too"); continue; }
		if (d) { ok(all, "start() went on without something it had asked for"); end(d); clean("and stops"); break; }
		gaveUp++; made += platform()->left; ok(platform()->left <= 1, "left once at most"); clean("start() that gives up leaves nothing behind");
	}
	ok(gaveUp >= 12 && made >= 6, "start() gave up at every place, also after the controller was made");
	ok(known.size() == 1 && alone == 3, "the host bridge was started; its three ways not to start");
	pci->dies = true; ok(!begin(), "the VMD stops answering during start()"); platform()->pump(); clean("nothing left behind then either"); pci->dies = pci->dead = false;

	for (int i = 0; i < 3; i++) {                                   // the same PCI device again and again, the same name
		platform()->left = 0; AnathemaVMD *d = begin(); ok(d && controllers == 1 && platform()->named.size() == 1, "starts");
		auto asks = [&](const char *what) { auto *s = OSSymbol::withCString(what); int r = d->nub->callPlatformFunction(s, false, nullptr, nullptr, nullptr, nullptr); s->release(); return r; };
		ok(asks("ResolvePCIInterrupt") == kIOReturnUnsupported && asks("SetDeviceInterrupts") == kIOReturnUnsupported && asks("else") == kIOReturnSuccess, "questions about line interrupts end at the VMD");
		{ Behind b(d, 3); b.c->registerInterrupt(b.nub, 0, nullptr, nothingToDo, nullptr); b.c->enableInterrupt(b.nub, 0); b.c->disableInterrupt(b.nub, 0); b.c->unregisterInterrupt(b.nub, 0); b.c->deallocateInterrupt(3);
		  bool defer; d->retain(); d->didTerminate(pci, 0, &defer); ok(platform()->named.size() == 1, "still known while the drives end their work"); d->stop(pci); ok(platform()->named.empty() && controllers == 1, "stop(): nobody finds it any more, but it lives as long as the driver");
		  d->stop(pci); ok(platform()->left == 1, "left once, however often"); d->detach(pci); goes(d->nub); d->pump(); d->release(); d->release(); platform()->pump(); }
		clean("gone with the VMD");
	}
	{   // interrupts given back only after the VMD is gone
		AnathemaVMD *d = begin(); Behind a(d, 3), b(d, 4); a.c->registerInterrupt(a.nub, 0, nullptr, nothingToDo, nullptr); b.c->registerInterrupt(b.nub, 0, nullptr, nothingToDo, nullptr);
		ok(a.c->registerInterrupt(a.nub, 0, nullptr, nothingToDo, nullptr) == kIOReturnNoResources, "a second registration is refused");
		end(d); ok(controllers == 1 && platform()->named.empty(), "two devices still have an interrupt: the controller stays for them");
		a.c->enableInterrupt(a.nub, 0); a.c->disableInterrupt(a.nub, 0);
		meanwhile = [&] { a.c->unregisterInterrupt(a.nub, 0); }; a.c->unregisterInterrupt(a.nub, 0); a.c->unregisterInterrupt(a.nub, 0); ok(controllers == 1, "the first gives it back, on two processors at once and once more: the second still holds it");
		b.c->unregisterInterrupt(b.nub, 0);
	}
	clean("the last one gives it back: gone");
	{   // one of our own vectors fires while the VMD goes
		AnathemaVMD *d = begin(); auto own = pci->own[0]; Behind b(d, 3);
		b.c->registerInterrupt(b.nub, 0, nullptr, slow, nullptr); b.c->enableInterrupt(b.nub, 0);
		std::thread t([&] { own.f(own.t, nullptr, pci, 0); }); while (!in) usleep(100);
		d->retain(); d->stop(pci); ok(out, "stop() waits for a handler that is running"); t.join(); d->release(); goes(d); pci->pump();
		b.c->unregisterInterrupt(b.nub, 0); d->release(); platform()->pump();
	}
	clean("nothing left after that");
	{   // sleep without S3
		auto night = [&](AnathemaVMD *d) { d->setPowerState(1, pci); pci->sleeps(); const int was = pci->pmcs; IOPCIAddressSpace a {}; a.es.busNum = d->first;
			ok(!d->at(a, 0) == (was == 3), "nobody touches the config window in D3, everybody may otherwise"); pci->wakes(); d->setPowerState(2, pci);
			ok(!d->at(a, 0) == (pci->dead || pci->pmcs), "the drives' config space is back, or closed if the VMD isn't"); return was; };
		AnathemaVMD *d = begin(); ok(d && !night(d) && !pci->saves && !d->d3, "with S3 all stays as it was"); end(d);
		platform()->idle = true;
		d = begin(); ok(d->d3 && night(d) == 3 && night(d) == 3 && !pci->restores && pci->saves == 2, "in D3, twice, back at once"); 
		pci->odd = 2; ok(night(d) == 3 && d->d3, "two odd answers before sleep are asked again"); end(d);
		d = begin(); pci->odd = 3; pci->saves = 0; ok(night(d) == 0 && !d->d3 && pci->saves == 1, "odd answers before sleep: it stays on"); pci->odd = 0; ok(night(d) == 0 && pci->saves == 2, "from then on, and the copy is still renewed"); end(d);
		d = begin(); pci->slow = 4; ok(night(d) == 3 && !pci->pmcs && pci->placed() && !d->d3, "late: written back again"); ok(night(d) == 0, "and stays on from then"); end(d);
		d = begin(); pci->slow = 60; pci->restores = 0; ok(night(d) == 3 && !pci->pmcs && pci->placed() && !d->d3, "more than a second late: back"); ok(pci->restores == 1, "written back once, not while it still sleeps"); end(d);
		d = begin(); d->setPowerState(1, pci); d->setPowerState(2, pci); ok(d->d3 && !d->asleep, "a sleep given up halfway"); 
		d->setPowerState(1, pci); pci->sleeps(); pci->dead = true; pci->wakes(); d->setPowerState(2, pci); ok(!d->d3 && d->asleep, "never back: it ends, and the window stays closed");
		pci->dead = false; pci->on(); const int copies = pci->saves; d->setPowerState(1, pci); ok(pci->saves == copies, "the good copy isn't overwritten with an empty one");
		pci->wakes(); d->setPowerState(2, pci); ok(!d->asleep && pci->placed(), "back after a later sleep"); end(d);
		platform()->idle = false; pci->pmcs = 0; platform()->pump();
	}
	clean("nothing left after sleeping");
	printf("%s: %d ways out of start(), %d of them after the controller was made\n", bad ? "FAILED" : "ok", gaveUp, made);
	return bad != 0;
}
