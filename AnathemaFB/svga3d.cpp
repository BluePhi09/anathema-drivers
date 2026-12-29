// AnathemaSVGA3D: VMware's 3D for programs (the contract is AnathemaSVGA3D.h). The work is in svga3d_card.h, svga3d_objects.h and
// svga3d_check.h, which know nothing of the kernel and have host tests; this file gives them memory, locks, time and the card's registers, and is
// the service and its connections. Everything a program hands over is checked here (sizes of the call) or there (all else).
// SPDX-License-Identifier: MIT
#include "svga3d.h"
#include "AnathemaSVGA3D.h"
#include "svga3d_card.h"
#include "user_copy.h"
#include "v3d_checks.h"
#include "../shared/user_memory.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/task_ref.h>
#include <pexpert/pexpert.h>
#include <sys/kauth.h>
#include <sys/systm.h>

static uint64_t nowNs()
{
	uint64_t t = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &t);
	return t;
}
static uint64_t logAt;
static bool mayLog() { return progMayLog(&logAt, nowNs()); }           // programs cause most of these lines
#define S3_LOG(...) do { if (mayLog()) FB_LOG(__VA_ARGS__); } while (0)

struct S3Kernel {
	FBHW *h;
	IOLock *one, *big;

	uint32_t rd(uint32_t r) { return svgaReg(h, r); }
	void wr(uint32_t r, uint32_t v) { svgaSetReg(h, r, v); }
	uint32_t cap(uint32_t i) { return svgaDevCap(h, i); }
	void command(uint64_t v) { svgaCommand(h, v); }
	uint32_t fence() { return svgaFence(h); }
	bool reset() { return svgaReset(h); }
	bool mem(uint64_t bytes, bool contiguous, S3Mem *m)
	{
		*m = {};
		IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | (contiguous ? kIOMemoryPhysicallyContiguous : 0), (mach_vm_size_t)bytes, 0x000FFFFFFFFFF000ULL);
		if (!b) return false;
		if (b->prepare() != kIOReturnSuccess) { b->release(); return false; }
		*m = { (IOMemoryDescriptor *)b, b->getBytesNoCopy(), bytes };
		bzero(m->va, bytes);
		return true;
	}
	void unmem(S3Mem *m)
	{
		if (IOMemoryDescriptor *d = (IOMemoryDescriptor *)m->h) { d->complete(); d->release(); }
		*m = {};
	}
	uint64_t pa(const S3Mem &m, uint64_t off)
	{
		IOByteCount len = 0;
		return ((IOMemoryDescriptor *)m.h)->getPhysicalSegment((IOByteCount)off, &len, kIOMemoryMapperNone);
	}
	void *alloc(uint64_t n) { void *p = IOMalloc((vm_size_t)n); if (p) bzero(p, n); return p; }
	void release(void *p, uint64_t n) { IOFree(p, (vm_size_t)n); }
	void unmap(void *map) { ((IOMemoryMap *)map)->release(); }
	void lock() { IOLockLock(one); }
	void unlock() { IOLockUnlock(one); }
	bool tryLock() { return IOLockTryLock(one); }
	void bigLock() { IOLockLock(big); }
	void bigUnlock() { IOLockUnlock(big); }
	void nap(uint32_t round) { if (round < 16) IODelay(20); else IOSleep(1); }
	uint64_t ms() { return nowNs() / 1000000ull; }
	uint64_t seconds() { return nowNs() / 1000000000ull; }
	void barrier() { __sync_synchronize(); }
	void say(const char *f, ...) __attribute__((format(printf, 2, 3)))
	{
		if (!mayLog()) return;
		va_list a;
		va_start(a, f);
		put(f, a);
		va_end(a);
	}
	// what must not be lost among the lines programs cause: at most one for each start of the card's 3D
	void news(const char *f, ...) __attribute__((format(printf, 2, 3)))
	{
		va_list a;
		va_start(a, f);
		put(f, a);
		va_end(a);
	}
	static void put(const char *f, va_list a) __attribute__((format(printf, 1, 0)))
	{
		char s[220];
		vsnprintf(s, sizeof s, f, a);
		FB_LOG("%s", s);
	}
};
typedef S3Conn<S3Kernel> Conn;

class AnathemaSVGA3D;
struct Svga3D {
	S3Kernel os;
	S3Card<S3Kernel> card;
	IOLock *import;                // one program at a time wires memory of its own
	AnathemaSVGA3D *service;
	uint32_t caps[512];
	bool wasMaster;
	explicit Svga3D(FBHW *h) : os{h, nullptr, nullptr}, card(os), import(nullptr), service(nullptr), caps(), wasMaster(false) {}
};
static Svga3D *G(FBHW *h) { return (Svga3D *)h->svga3d; }

class AnathemaSVGA3D : public IOService {
	OSDeclareDefaultStructors(AnathemaSVGA3D)
public:
	Svga3D *g;
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
};
OSDefineMetaClassAndStructors(AnathemaSVGA3D, IOService)

class AnathemaSVGA3DUserClient : public IOUserClient {
	OSDeclareDefaultStructors(AnathemaSVGA3DUserClient)
	Svga3D *g;
	Conn *c;
	task_t task;
	IOLock *lock, *order;          // order: the calls that make, end or send something, one after the other
	VCloseGate gate;
	uint32_t active;
	IOReturn dispatch(uint32_t selector, IOExternalMethodArguments *a);
	IOReturn mapBo(uint32_t handle, uint64_t *address, uint64_t *bytes);
	IOReturn fromMemory(uint64_t at, uint64_t bytes, uint32_t *handle);
	IOReturn submit(const ansvga_submit &s, uint64_t *fence);
	void teardown();
public:
	IOReturn opened;
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
	bool start(IOService *provider) override;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override;
	bool willTerminate(IOService *provider, IOOptionBits options) override;
	IOReturn clientClose() override;
	void free() override;
};
OSDefineMetaClassAndStructors(AnathemaSVGA3DUserClient, IOUserClient)

static IOReturn answer(S3Result r)
{
	switch (r) {
	case S3_OK: return kIOReturnSuccess;
	case S3_BAD: return kIOReturnBadArgument;
	case S3_TOO_BIG: case S3_NO_ROOM: return kIOReturnNoResources;      // too big for this card, or for the account
	case S3_NO_MEMORY: return kIOReturnNoMemory;
	case S3_LOST: return kIOReturnNotResponding;
	default: return kIOReturnError;
	}
}

IOReturn AnathemaSVGA3D::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
	if (type != 0) return kIOReturnBadArgument;
	// command streams go to VMware's renderer on the host: root, WindowServer's user (88) and the console user's programs only
	const uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (uid != 0 && uid != 88 && IOUserClient::clientHasPrivilege(owningTask, kIOClientPrivilegeLocalUser) != kIOReturnSuccess) {
		S3_LOG("svga3d: refused to uid %u (not root, WindowServer or the console user)", uid);
		return kIOReturnNotPrivileged;
	}
	AnathemaSVGA3DUserClient *u = OSTypeAlloc(AnathemaSVGA3DUserClient);
	if (!u) return kIOReturnNoMemory;
	if (!u->initWithTask(owningTask, securityID, type, properties) || !u->attach(this)) { u->release(); return kIOReturnNoMemory; }
	if (!u->start(this)) {
		const IOReturn rc = u->opened;
		u->detach(this);
		u->release();
		return rc;
	}
	*handler = u;
	return kIOReturnSuccess;
}

bool AnathemaSVGA3DUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
	if (!owningTask || !IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
	setProperty("IOUserClientDefaultLocking", false);    // else a close waits behind a thread that waits for a fence (virtgpu3d.cpp)
	task = owningTask;
	task_reference(task);
	opened = kIOReturnError;
	lock = IOLockAlloc();
	order = IOLockAlloc();
	return lock && order;
}

bool AnathemaSVGA3DUserClient::start(IOService *provider)
{
	AnathemaSVGA3D *svc = OSDynamicCast(AnathemaSVGA3D, provider);
	if (!svc || !svc->g || !IOUserClient::start(provider)) return false;
	g = svc->g;
	g->os.h->pci->setBusMasterEnable(true);              // each time: a sleep may have taken it away
	void *m = IOMalloc(sizeof(Conn));
	if (!m) { g = nullptr; opened = kIOReturnNoMemory; return false; }
	bzero(m, sizeof(Conn));
	c = new (m) Conn(g->card);
	const S3Result r = c->start(task);
	if (r == S3_OK) return true;
	opened = r == S3_LOST || r == S3_REFUSED ? kIOReturnOffline : answer(r);
	IOFree(c, sizeof(Conn));
	c = nullptr;
	g = nullptr;
	return false;
}

IOReturn AnathemaSVGA3DUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *)
{
	if (selector >= ANSVGA_SELECTOR_COUNT) return kIOReturnBadArgument;
	IOLockLock(lock);
	if (gate.closing || !c) { IOLockUnlock(lock); return kIOReturnNotAttached; }
	active++;
	IOLockUnlock(lock);
	const IOReturn rc = dispatch(selector, args);
	IOLockLock(lock);
	if (!--active && gate.closing) IOLockWakeup(lock, &active, false);
	IOLockUnlock(lock);
	return rc;
}

struct S3Until {                                             // the end of a wait, for S3Conn's more()
	uint64_t end;
	explicit S3Until(uint64_t ns) { const uint64_t now = nowNs(); end = ns > ~0ull - now ? ~0ull : now + ns; }
	bool operator()() const { return nowNs() < end; }
};

IOReturn AnathemaSVGA3DUserClient::dispatch(uint32_t sel, IOExternalMethodArguments *a)
{
	static const struct { uint8_t in, out; uint16_t sin, sout; } shape[ANSVGA_SELECTOR_COUNT] = {
		{1, 1, 0, 0}, {0, 0, 0, 0xffff}, {0, 1, 0, 0}, {1, 0, 0, 0}, {2, 2, 0, 0}, {3, 1, 0, 0}, {1, 2, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}, {2, 0, 0, 0},
		{0, 0, sizeof(ansvga_surface_create), sizeof(ansvga_surface_created)}, {1, 0, 0, 0}, {0, 1, sizeof(ansvga_submit), 0}, {2, 0, 0, 0}, {0, 1, 0, 0} };
	const auto &s = shape[sel];
	const bool caps = s.sout == 0xffff;
	if (a->scalarInputCount != s.in || a->scalarOutputCount != s.out || a->structureInputSize != s.sin || (!caps && a->structureOutputSize != s.sout) ||
	    a->structureInputDescriptor || a->structureOutputDescriptor || (s.sin && !a->structureInput) || ((s.sout) && !a->structureOutput)) return kIOReturnBadArgument;
	const uint64_t *in = a->scalarInput;
	uint64_t *out = a->scalarOutput;
	if (sel == ANSVGA_GETPARAM) return c->param(in[0], &out[0]) ? kIOReturnSuccess : kIOReturnUnsupported;
	if (caps) {
		const uint32_t n = a->structureOutputSize;
		if (!n || (n & 3) || n > sizeof g->caps) return kIOReturnBadArgument;
		memcpy(a->structureOutput, g->caps, n);
		return kIOReturnSuccess;
	}
	// all handles are 32 bits wide: a longer number is never cut to one that exists
	const bool handle = s.in && sel != ANSVGA_BO_CREATE && sel != ANSVGA_BO_FROM_MEMORY && sel != ANSVGA_FENCE_WAIT;
	if (handle && in[0] >> 32) return kIOReturnBadArgument;
	if (!c->enter()) return kIOReturnNotResponding;
	const bool waits = sel == ANSVGA_BO_WAIT || sel == ANSVGA_FENCE_WAIT || sel == ANSVGA_FENCE_DONE;
	if (!waits) IOLockLock(order);
	IOReturn rc = kIOReturnSuccess;
	uint32_t h = 0;
	switch (sel) {
	case ANSVGA_CONTEXT_CREATE:
		rc = answer(c->contextCreate(&h));
		out[0] = h;
		break;
	case ANSVGA_CONTEXT_DESTROY: rc = c->contextDestroy((uint32_t)in[0]) ? kIOReturnSuccess : kIOReturnBadArgument; break;
	case ANSVGA_BO_CREATE:
		rc = in[1] ? kIOReturnBadArgument : answer(c->boCreate(in[0], nullptr, &h, &out[1]));
		out[0] = h;
		break;
	case ANSVGA_BO_FROM_MEMORY:
		rc = in[2] ? kIOReturnBadArgument : fromMemory(in[0], in[1], &h);
		out[0] = h;
		break;
	case ANSVGA_BO_MAP: rc = mapBo((uint32_t)in[0], &out[0], &out[1]); break;
	case ANSVGA_BO_UNMAP: {
		g->os.lock();
		S3Thing *t = (S3Thing *)c->find(S3_BO, (uint32_t)in[0]);
		void *map = t ? t->map : nullptr;
		if (t) t->map = nullptr;
		g->os.unlock();
		if (map) g->os.unmap(map);
		rc = map ? kIOReturnSuccess : kIOReturnBadArgument;
		break;
	}
	case ANSVGA_BO_DESTROY: rc = c->forget(c->bo, (uint32_t)in[0]) ? kIOReturnSuccess : kIOReturnBadArgument; break;
	case ANSVGA_SURFACE_DESTROY: rc = c->forget(c->surface, (uint32_t)in[0]) ? kIOReturnSuccess : kIOReturnBadArgument; break;
	case ANSVGA_SURFACE_CREATE: {
		ansvga_surface_create w;
		ansvga_surface_created made = {};
		memcpy(&w, a->structureInput, sizeof w);
		rc = answer(c->surfaceCreate(w, &made));
		if (rc == kIOReturnSuccess) memcpy(a->structureOutput, &made, sizeof made);
		break;
	}
	case ANSVGA_SUBMIT: {
		ansvga_submit w;
		memcpy(&w, a->structureInput, sizeof w);
		rc = submit(w, &out[0]);
		break;
	}
	case ANSVGA_BO_WAIT: case ANSVGA_FENCE_WAIT: {
		const S3Until more(in[1]);
		const S3Result r = sel == ANSVGA_BO_WAIT ? c->boWait((uint32_t)in[0], more) : c->fenceWait(in[0], more);
		rc = r == S3_NO_ROOM ? kIOReturnTimeout : answer(r);
		break;
	}
	case ANSVGA_FENCE_DONE: out[0] = c->fenceDone(); break;
	}
	if (!waits) IOLockUnlock(order);
	c->leave();
	return rc;
}

// the same address again when it is mapped already. Not for memory that was the program's own to begin with.
IOReturn AnathemaSVGA3DUserClient::mapBo(uint32_t handle, uint64_t *address, uint64_t *bytes)
{
	g->os.lock();
	S3Thing *t = (S3Thing *)c->find(S3_BO, handle);              // stays: only calls with `order` take it away
	g->os.unlock();
	if (!t || !t->mem.va) return kIOReturnBadArgument;
	if (!t->map) {
		IOMemoryMap *m = ((IOMemoryDescriptor *)t->mem.h)->createMappingInTask(task, 0, kIOMapAnywhere);
		if (!m) return kIOReturnNoMemory;
		g->os.lock();
		t->map = m;
		g->os.unlock();
	}
	*address = ((IOMemoryMap *)t->map)->getAddress();
	*bytes = t->mem.bytes;
	return kIOReturnSuccess;
}

// One at a time until the account has taken it: what is refused is let go before the next is wired.
IOReturn AnathemaSVGA3DUserClient::fromMemory(uint64_t at, uint64_t bytes, uint32_t *handle)
{
	if (!at || !bytes || (at | bytes) & PAGE_MASK_64 || at + bytes < at) return kIOReturnBadArgument;
	if (bytes > g->card.mostEach) return kIOReturnNoResources;
	IOLockLock(g->import);
	IOMemoryDescriptor *md = nullptr;
	IOReturn rc = anaUserMemory(task, at, bytes, &md);
	for (uint64_t off = 0; rc == kIOReturnSuccess && off < bytes;) {     // a program may have mapped another card's memory: not for this one
		IOByteCount len = 0;
		const uint64_t pa = md->getPhysicalSegment((IOByteCount)off, &len, kIOMemoryMapperNone);
		if (!pa || !len || (pa | len) & PAGE_MASK_64) { rc = kIOReturnBadArgument; break; }
		if (len > bytes - off) len = (IOByteCount)(bytes - off);
		for (uint64_t p = 0; p < len; p += PAGE_SIZE_64) if (!anaIsRam(pa + p)) rc = kIOReturnNotPermitted;
		off += len;
	}
	if (rc == kIOReturnSuccess) {
		const S3Mem m = { md, nullptr, bytes };
		uint64_t real;
		rc = answer(c->boCreate(bytes, &m, handle, &real));    // m is its own from here, also when it refuses
	} else if (md) {
		md->complete();
		md->release();
	}
	IOLockUnlock(g->import);
	return rc;
}

IOReturn AnathemaSVGA3DUserClient::submit(const ansvga_submit &s, uint64_t *fence)
{
	if (s.flags || s.pad || s.stream & 3) return kIOReturnBadArgument;
	S3Result why;
	const task_t from = task;
	const uint64_t at = s.stream;
	switch (c->submit(s.cid, s.bytes, [from, at](void *dst, uint32_t n) { return vgFromUser(from, at, dst, n) == kIOReturnSuccess; }, fence, &why)) {
	case Conn::SENT: return kIOReturnSuccess;
	case Conn::BUSY: return kIOReturnBusy;
	case Conn::FAULT: return kIOReturnVMError;
	case Conn::REFUSED_STREAM:
		S3_LOG("svga3d: command %u at %u of a program's %u bytes refused, reason %u", c->error.cmd, c->error.at, s.bytes, c->error.why);
		return kIOReturnBadArgument;
	default: return answer(why);
	}
}

// Calls that wait for the card see `closing` or end by themselves; the card itself is never waited for here.
void AnathemaSVGA3DUserClient::teardown()
{
	IOLockLock(lock);
	closeOnce(&gate, [&] { IOLockSleep(lock, &gate.closed, THREAD_UNINT); },
	          [&] {
		          g->os.lock(); c->closing = true; g->os.unlock();
		          while (active) IOLockSleep(lock, &active, THREAD_UNINT);
		          c->end();
	          },
	          [&] { IOLockWakeup(lock, &gate.closed, false); });
	IOLockUnlock(lock);
}

bool AnathemaSVGA3DUserClient::willTerminate(IOService *provider, IOOptionBits options)
{
	if (g) teardown();
	g = nullptr;
	return IOUserClient::willTerminate(provider, options);
}

IOReturn AnathemaSVGA3DUserClient::clientClose()
{
	if (g) teardown();
	if (!isInactive()) terminate();
	return kIOReturnSuccess;
}

void AnathemaSVGA3DUserClient::free()
{
	if (g && !gate.closing) teardown();
	if (c) IOFree(c, sizeof(Conn));
	if (lock) IOLockFree(lock);
	if (order) IOLockFree(order);
	if (task) task_deallocate(task);
	IOUserClient::free();
}

// ---- the card's side -------------------------------------------------------------------------------------------------
static void letGo(Svga3D *g)
{
	if (g->os.one) IOLockFree(g->os.one);
	if (g->os.big) IOLockFree(g->os.big);
	if (g->import) IOLockFree(g->import);
	IOFree(g, sizeof *g);
}

void s3dPublish(IOService *fb, FBHW *h)
{
	uint32_t on = 0;
	if (h->svga3d || !PE_parse_boot_argn("ansvga3d", &on, sizeof on) || on != 1) return;
	void *m = IOMalloc(sizeof(Svga3D));
	if (!m) return;
	bzero(m, sizeof(Svga3D));
	Svga3D *g = new (m) Svga3D(h);
	g->os.one = IOLockAlloc();
	g->os.big = IOLockAlloc();
	g->import = IOLockAlloc();
	if (!g->os.one || !g->os.big || !g->import) { letGo(g); return; }
	if (!g->card.look(max_mem)) {
		FB_LOG("svga3d: this card has no 3D for us (off in the VM's settings, or an older virtual hardware)");
		letGo(g);
		return;
	}
	for (uint32_t i = 0; i < SVGA3D_DEVCAP_MAX && i < 512; i++) g->caps[i] = g->os.cap(i);
	AnathemaSVGA3D *s = OSTypeAlloc(AnathemaSVGA3D);
	if (!s) { letGo(g); return; }
	s->g = g;
	if (!s->init() || !s->attach(fb)) { s->release(); letGo(g); return; }
	if (!s->start(fb)) { s->detach(fb); s->release(); letGo(g); return; }
	g->wasMaster = h->pci->configRead16(kIOPCIConfigCommand) & 4;
	g->service = s;
	h->svga3d = g;
	s->setProperty("shader-model", g->card.sm, 32);
	s->registerService();
	FB_LOG("svga3d: ready for programs (ansvga3d=1): shader model %u.%u, %llu MiB for all, %llu MiB each", g->card.sm / 10, g->card.sm % 10,
	       g->card.mostAll >> 20, g->card.mostEach >> 20);
}

void s3dUnpublish(FBHW *h)
{
	Svga3D *g = G(h);
	if (!g) return;
	g->service->terminate(kIOServiceSynchronous);        // ends the connections
	g->service->g = nullptr;
	g->service->release();
	g->card.end();
	h->svga3d = nullptr;
	// a card that can't be stopped keeps its memory (leaked), and is not let on the bus either
	if (g->card.leaked || !g->wasMaster) h->pci->setBusMasterEnable(false);
	letGo(g);
}

void s3dTend(FBHW *h) { if (Svga3D *g = G(h)) g->card.tend(); }
void s3dGone(FBHW *h) { if (Svga3D *g = G(h)) g->card.gone("the display saw it reset or gone"); }
void s3dSleep(FBHW *h) { if (Svga3D *g = G(h)) g->card.end(); }
