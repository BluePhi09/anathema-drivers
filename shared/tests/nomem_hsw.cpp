// AnathemaHSW without memory (../test_nomem.h): the kext's own two files on a made-up IOKit, with the engine's code (hgt*.cpp) and the
// user client's backend (accel_hsw.cpp) on the simulated chip of AnathemaHSW/tests/sim.h. One round: loaded, the worker starts the engine, tests
// it, publishes it, finds AnathemaFB; a program draws, the machine sleeps and wakes, a program draws again; unloaded. The user client itself is
// NVClean's and has its own test. SPDX-License-Identifier: MIT
#include "../test_nomem.h"
#define HGT_TESTS
#include "tests/sim.h"
#define AGPU_LEAVES
#include "../NVClean/src/accel.h"
#include <signal.h>

static Sim *chip; static HgtOps chipOps;
static uint32_t simRd(uint32_t r) { return chipOps.rd(chip, r); }
static void simWr(uint32_t r, uint32_t v) { chipOps.wr(chip, r, v); }
static uint64_t simNow() { return chipOps.now(chip); }
static void simDelay(uint64_t us) { chipOps.delay(chip, (uint32_t)us); }
#define mach_absolute_time simNow
#define IODelay simDelay
#define IOSleep(ms) (simDelay((ms) * 1000ull), chip->t += 1000000000)          // the long way: a busy PC

// ---- the rest of the kernel
typedef void *thread_t; typedef int wait_result_t, kern_return_t, boolean_t, proc_t, kauth_cred_t, task_t; typedef uint64_t AbsoluteTime; typedef uint32_t ppnum_t, u_int;
typedef uint64_t IOByteCount; typedef int32_t SInt32; typedef int64_t SInt64; typedef void *thread_call_param_t; typedef void (*thread_call_func_t)(void *, void *);
typedef long clock_sec_t; typedef int clock_usec_t;
enum { KERN_SUCCESS = 0, THREAD_UNINT = 0, kMillisecondScale = 1000000, kMicrosecondScale = 1000, kIOPMAckImplied = 0, IOPMPowerOn = 2, kIOPCIConfigDeviceID = 2, kIOPCIConfigBaseAddress2 = 0x18,
       kIOMemoryMapperNone = 0x800, kernel_task = 0, kIOReturnNoResources = 90, kIOReturnNotPrivileged };
static std::vector<std::function<void()>> threads;
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *t) { if (refused()) return 5; *t = nullptr; threads.push_back([=] { f(a, 0); }); return KERN_SUCCESS; }
static void thread_deallocate(thread_t) {}
struct thread_call { int on; }; typedef thread_call *thread_call_t;
static thread_call_t thread_call_allocate(thread_call_func_t, void *) { if (refused()) return nullptr; objects++; return new thread_call{}; }
static void thread_call_enter(thread_call_t) {} static void thread_call_cancel_wait(thread_call_t) {} static void thread_call_free(thread_call_t c) { objects--; delete c; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *t) { *t = simNow() + n * (uint64_t)scale; }
static unsigned sleeps; static std::function<void()> onSleep;           // what the others do while the worker sleeps
static void stuck() { printf("  place %d: waits for what never comes [last words: %s]\n", place, lastLog); fflush(stdout); _exit(1); }
static void IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int) { if (++sleeps > 5000) stuck(); IOLockUnlock(l); if (chip->t < until) simDelay((until - chip->t) / 1000 + 1); if (onSleep) onSleep(); IOLockLock(l); }
static void IOLockSleep(IOLock *, void *, int) { stuck(); }
static void IOLockWakeup(IOLock *, void *, bool) {}
static void *IOMalloc(size_t n) { return IOMallocData(n); } static void IOFree(void *p, size_t n) { IOFreeData(p, n); }
static void *IOMallocZero(size_t n) { void *p = IOMallocData(n); if (p) memset(p, 0, n); return p; }
static void OSAddAtomic64(SInt64 n, SInt64 *v) { *v += n; }
static bool OSCompareAndSwap(uint32_t a, uint32_t b, volatile UInt32 *v) { if (*v != a) return false; *v = b; return true; }
static void read_random(void *p, unsigned n) { memset(p, 0x5a, n); }
static unsigned bootTest = 1, bootClient = 3;
static bool bootArg(const char *n, void *v, int size) { uint64_t x; if (!strcmp(n, "anhsw")) x = 1; else if (!strcmp(n, "anhswtest")) x = bootTest; else if (!strcmp(n, "anhswclient")) x = bootClient; else return false; memcpy(v, &x, size); return true; }
#define PE_parse_boot_argn bootArg
struct proc; typedef struct vnode *vnode_t; struct vnode_attr { uint64_t va_fileid; uint32_t va_fsid; };
#define VATTR_INIT(a) (void)0
#define VATTR_WANTED(a, f) (void)0
static int proc_self() { return 1; } static bool proc_exiting(int) { return false; } static void proc_rele(int) {} static int proc_selfpid() { return 1; } static int proc_issignal(int, int) { return 0; }
static int kauth_cred_get() { return 0; } static int kauth_cred_getuid(int) { return 501; } static int kauth_cred_getruid(int) { return 501; } static int kauth_cred_getsvuid(int) { return 501; }
static int vnode_getattr(vnode_t, vnode_attr *, void *) { return 1; } static void *vfs_context_current() { return nullptr; } static void vnode_put(vnode_t) {}
#define cs_get_cdhash(p) ((uint8_t *)nullptr)
#define proc_getexecutablevnode(p) ((vnode_t)nullptr)
static int sysctlbyname(const char *, void *, size_t *, void *, size_t) { return 1; }
static void clock_get_calendar_microtime(clock_sec_t *s, clock_usec_t *u) { *s = 0; *u = 0; }
#define gIOServicePlane IORegistryEntry::getPlane("IOService")
struct IOUserClient : IOService {};
extern "C" boolean_t pmap_valid_page(ppnum_t) { return 1; }

// ---- NVClean's side (kext.h), the desktop's record on the disk (desk.cpp)
typedef void mk_thread_fn(void *);
#define AGPU_SERVICE_PROPERTY "AnathemaGPU"
#define AGPU_ABI_MAJOR 1
bool gpuclient_init(void) { return !refused(); }
struct HSWGpuBase : IOService {
	typedef void (*UpFn)(void *, bool); typedef bool (*RecordFn)(void *, bool); bool up;
	bool begin(UpFn, void *, RecordFn = nullptr); void end(); void free() override;
	virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) { return 0; }
};
bool nvc_accel_mark_off(IOPCIDevice *pci, const char *failed);
static int offered, given, ended;
bool hswDeskMay(IOPCIDevice *, const volatile bool *) { return true; }
void hswDeskFailed(const char *why) { given++; }
void hswDeskOffered() { offered++; }
void hswDeskEnd() { ended++; }
uint32_t hswDeskScreens(IOService **) { return 0; }

static bool anxOff(const char *) { return false; }
#define private public
#include "driver.inc"
#undef private

static const char *const kWait = kIntelDeskWait;
struct Bar : IOMemoryMap { size_t getLength() override { return 0x400000; } };
struct Card : IOPCIDevice {
	IODeviceMemory screen; bool memory, master;
	uint16_t configRead16(int) override { return 0x412; }
	IODeviceMemory *getDeviceMemoryWithRegister(int) override { return &screen; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int, int = 0) override { return refused() ? nullptr : new Bar; }
};
static unsigned hooks, unhooks;
struct Screen : IOService {
	const char *kind() const override { return "AnathemaFB"; }
	IOReturn callPlatformFunction(const char *, bool, void *on, void *, void *, void *) override { on ? hooks++ : unhooks++; return 0; }
};

// a program: a page of commands and one of data; its number written by the chip
static uint32_t *page; static uint64_t pageBus[2]; static int drew, notDrew;
static bool draw(Hgt *h, uint32_t v)
{
	nvc_accel_conn *c = nullptr; nvc_accel_chan *ch = nullptr; nvc_accel_bo *b = nullptr; uint64_t seq = 0; bool mapped = false, good = false;
	page[1024] = 0;
	int e = nvc_accel_open(&c);
	if (!e) e = nvc_accel_vm_init(c, 0, 0);
	if (!e) e = nvc_accel_bo_pages(c, pageBus, 2, 1, &b);
	if (!e) { e = nvc_accel_map(c, b, 0, 0x10000, 8192, 0); mapped = !e; }
	if (!e) e = nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, nullptr, nullptr, 0, 0, &ch);
	if (!e) {
		const uint32_t d[] = {MI(OP_STORE_DW, 2), 0, 0x11000, v, MI(OP_BATCH_END, 0), 0}; memcpy(page, d, sizeof d);
		agpu_exec_push x = {0x10000, sizeof d, 0};
		e = nvc_accel_chan_push(ch, &x, 1, &seq);
		for (int i = 0; !e && i < 1000 && nvc_accel_chan_completed(ch) < seq && !nvc_accel_chan_error(ch); i++) { hswLock(); hgtPump(h); hswUnlock(); simDelay(100); }
		good = !e && page[1024] == v;
		CHECK(good || e || failOn, "a job was taken and not done");
	}
	if (ch) nvc_accel_chan_free(c, ch);
	if (mapped) nvc_accel_unmap(c, 0x10000, 8192);
	if (b) nvc_accel_bo_free(c, b);
	if (c) nvc_accel_close(c);
	good ? drew++ : notDrew++;
	return good;
}

static void loadAndUnload(bool shortOf)
{
	const int f = failAt; const bool on = failOn; failAt = 0;
	Sim sim; chip = &sim; chipOps = sim.ops(); dmaPages = &sim.mem; dmaNext = 0x200000000ull;
	sim.mem[pageBus[0]] = (uint8_t *)page; sim.mem[pageBus[1]] = (uint8_t *)page + 4096;
	Card card; card.screen.size = 256u << 20; Screen fb; fb.under = &card; IOService::screens = {&fb};
	hooks = unhooks = offered = given = ended = drew = notDrew = 0; desktopPci = nullptr; hswByDefault = false; gSlept = false;
	heldBytes = heldPages = 0;
	asked = sleeps = 0; failAt = f; failOn = on;

	auto *d = OSTypeAlloc(AnathemaHSW); bool started = false; int looks = 0;
	if (d && d->attach(&card)) {
		int32_t score = 0;
		if (d->probe(&card, &score)) {
			started = d->start(&card);
			onSleep = [&] {
				looks++;
				if (looks == 3 || looks == 9) draw(d->h, 100 + looks);
				if (looks == 5) d->setPowerState(0, nullptr);
				if (looks == 7) d->setPowerState(1, nullptr);
				if (looks == 60) d->ending = true;                    // one look is a second or less: AnathemaFB is asked for again and again
			};
			for (auto &t : std::vector<std::function<void()>>(std::move(threads))) t();
			threads.clear(); onSleep = nullptr;
			OSObject *w = card.getProperty(kWait);
			if (!started) CHECK(!w || !((OSNumber *)w)->v, "it did not start, and WindowServer waits for it");
			else CHECK(offered + given == 1, "the desktop was offered %d times and given up %d times", offered, given);
			if (!shortOf) CHECK(started && d->gpu && offered == 1 && drew == 2 && hooks, "with all the memory: started %d, offered %d, drew %d, hooks %u", started, offered, drew, hooks);
			if (started) d->stop(&card);
		}
		d->detach(&card);
	}
	if (d) d->release();
	CHECK(!sim.violations && !sim.privileged, "the chip was told %d things it must not be told", sim.violations);
	CHECK(!(sim.reg[RING_CTL] & 1), "the engine still runs");
	CHECK(hooks ? unhooks == 1 : true, "AnathemaFB still calls the driver");
	CHECK(!heldBytes && !heldPages, "%lld bytes, %lld pages held", (long long)heldBytes, (long long)heldPages);
	CHECK(sim.mem.size() == 2, "%zu pages the chip may still name are gone or left", sim.mem.size());
	const bool r = failOn; const int a = failAt; failAt = 0;
	if (gLock) { IOLockFree(gLock); gLock = nullptr; }                       // kept for good on purpose, once
	for (auto &p : card.properties) p.second->release(); card.properties.clear();
	for (auto &p : fb.properties) p.second->release(); fb.properties.clear();
	failAt = a; failOn = r; chip = nullptr;
}

int main()
{
	loud = getenv("LOUD") != nullptr; setvbuf(stdout, nullptr, _IOLBF, 0);
	page = (uint32_t *)aligned_alloc(4096, 8192); memset(page, 0, 8192); pageBus[0] = 0x111000; pageBus[1] = 0x555000;
	everyPlace("hsw, load to unload", loadAndUnload);
	bootTest = 0; everyPlace("hsw, without its longer test", loadAndUnload);
	printf(bad ? "hsw: %d FAILED\n" : "hsw: ok\n", bad);
	return bad != 0;
}
