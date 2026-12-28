// The whole user client as a hostile program sees it: NVClean's gpuclient.cpp, gpusync.cpp and gpulimit.cpp as build.sh builds them, on accel_hsw.cpp, hgt and the
// simulated chip, with threads and in real time. Each case says what a second, honest program notices.   open_test [CASE]...   build: open.sh
// SPDX-License-Identifier: MIT
#include "kern.h"
#include <pthread.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#define private public
#include "../../NVClean/src/kext/kext.h"
#undef private
#include "../../NVClean/src/uapi/AnathemaGPU.h"
#define HGT_TESTS
#include "sim.h"
#include "../accel_hsw.h"
#include "../../NVClean/src/accel.h"
#include "../../NVClean/src/kext/gpulimit.h"

static std::atomic<int> fails{0};
#define CHECK(c) do { if (!(c)) { printf("FAIL open:%d %s\n", __LINE__, #c); fflush(stdout); fails++; } } while (0)
static uint64_t now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static double ms(uint64_t ns) { return (double)ns / 1e6; }

// ---- the kernel
void *kern_alloc(size_t n) { return calloc(1, n); }
void kern_free(void *p, size_t) { free(p); }
int copyin(user_addr_t from, void *to, size_t n) { if (from < 4096) return EFAULT; memcpy(to, (void *)from, n); return 0; }
enum { EVENTS = 256 }; struct IOLock { pthread_mutex_t m; pthread_cond_t c[EVENTS]; }; static pthread_cond_t *cond(IOLock *l, void *e) { return &l->c[((uintptr_t)e >> 4) * 0x9e3779b97f4a7c15ull >> 56]; }
IOLock *IOLockAlloc() { IOLock *l = (IOLock *)calloc(1, sizeof *l); pthread_condattr_t c; pthread_mutex_init(&l->m, nullptr); pthread_condattr_init(&c); pthread_condattr_setclock(&c, CLOCK_MONOTONIC); for (auto &x : l->c) pthread_cond_init(&x, &c); return l; }
void IOLockFree(IOLock *l) { pthread_mutex_destroy(&l->m); free(l); }
void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); }
void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->m); }
void IOLockWakeup(IOLock *l, void *e, bool) { pthread_cond_broadcast(cond(l, e)); }
int IOLockSleep(IOLock *l, void *e, int) { pthread_cond_wait(cond(l, e), &l->m); return THREAD_AWAKENED; }
int IOLockSleepDeadline(IOLock *l, void *e, uint64_t d, int) { timespec t = {(time_t)(d / 1000000000ull), (long)(d % 1000000000ull)}; return pthread_cond_timedwait(cond(l, e), &l->m, &t) ? THREAD_TIMED_OUT : THREAD_AWAKENED; }
void IOSleep(unsigned n) { usleep(n * 1000); }
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = now() + (uint64_t)n * scale; }
extern "C" uint64_t mach_absolute_time(void) { return now(); }
uid_t test_uid; bool test_console = true; int test_tasks;
static thread_local task_t program = (task_t)2;
task_t current_task(void) { return program; }
IOReturn IOUserClient::clientHasPrivilege(task_t, const char *) { return kIOReturnSuccess; }
extern "C" { vm_map_t kernel_map; kern_return_t mach_vm_region(vm_map_t, mach_vm_address_t *, mach_vm_size_t *, vm_region_flavor_t, vm_region_info_t, mach_msg_type_number_t *, mach_port_t *) { return 1; } }
bool agpu_is_ram(uint64_t) { return true; }
IOMemoryDescriptor *IOMemoryDescriptor::withAddressRanges(IOAddressRange *, uint32_t, IOOptionBits, task_t) { return nullptr; }
IOMemoryMap *IOMemoryDescriptor::createMappingInTask(task_t, uint64_t, IOOptionBits, uint64_t, uint64_t) { return nullptr; }
void IOMemoryMap::free() {}
bool IOMemoryDescriptor::wireUser(int) { return false; }
void IOMemoryDescriptor::unwireUser() {}
void IOMemoryDescriptor::free() { ::free(this); }

// ---- the chip in real time. Its memory is a stretch of addresses that a page table entry can name
static pthread_mutex_t hsw = PTHREAD_MUTEX_INITIALIZER, eventLock = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t hswEvent = PTHREAD_COND_INITIALIZER; static bool hswCalled;
void hswLock() { pthread_mutex_lock(&hsw); }
void hswUnlock() { pthread_mutex_unlock(&hsw); }
void hswWork() { pthread_mutex_lock(&eventLock); hswCalled = true; pthread_cond_broadcast(&hswEvent); pthread_mutex_unlock(&eventLock); }
// The worker, as AnathemaHSW.cpp's: a look every 0.1 ms while there is something to do, else only when it's called
static void workerSleeps(uint32_t us) { timespec x; clock_gettime(CLOCK_REALTIME, &x); x.tv_nsec += us * 1000; if (x.tv_nsec >= 1000000000) { x.tv_nsec -= 1000000000; x.tv_sec++; } pthread_mutex_lock(&eventLock); while (!hswCalled && !pthread_cond_timedwait(&hswEvent, &eventLock, &x)) {} hswCalled = false; pthread_mutex_unlock(&eventLock); }
static thread_local bool isWorker;
void hswSleepMs(uint32_t n) { usleep(n * 1000); }
static thread_local std::atomic<int> *signalled; int hswLeaving() { return signalled ? signalled->load() : (int)HSW_STAYS; }
void *hswAlloc(size_t n) { return calloc(1, n); }
void hswFree(void *p, size_t) { free(p); }
HgtOwner hswSelf() { HgtOwner o = {(uint32_t)(uintptr_t)program, test_uid, {}}; return o; }
uint32_t hswUserOf(kauth_cred_t) { return test_uid; }
static Sim *sim; static Hgt *h;
#if __has_feature(address_sanitizer)
static const uint64_t ARENA = 0x20000000ull, ARENA_SIZE = 1ull << 30;           // below its shadow
#else
static const uint64_t ARENA = 0x1000000000ull, ARENA_SIZE = 64ull << 30;
#endif
 static std::atomic<uint64_t> arenaAt{0};
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(task_t, IOOptionBits, uint64_t n, uint64_t)
{
	IOBufferMemoryDescriptor *d = OSTypeAlloc(IOBufferMemoryDescriptor);
	d->length = n; d->bytes = (uint8_t *)ARENA + arenaAt.fetch_add(n) % (ARENA_SIZE - (600ull << 20)); d->bytes = (uint8_t *)((uint64_t)d->bytes & ~4095ull);
	if (n > 4096) { hswLock(); for (uint64_t i = 0; i < n; i += 4096) sim->mem[(uint64_t)d->bytes + i] = d->bytes + i; hswUnlock(); }        // small ones are never mapped here
	return d;
}
void IOBufferMemoryDescriptor::free() { ::free(this); }

// ---- NVClean's OS layer
extern "C" {
uint64_t mk_now_ns(void) { return now(); }
void mk_random(void *p, size_t n) { static std::atomic<uint64_t> x{1}; uint64_t v[2] = {x++, 7}; for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = ((uint8_t *)v)[i % 16]; }
uint64_t mk_boot_arg(const char *, uint64_t def) { return def; }
uint64_t mk_memory_size(void) { return 32ull << 30; }          // the Dell's would do as well: a quarter of it for one program
void mk_stack_mark(void) {}
uint32_t mk_stack_low(void) { return 0; }
void mk_log(const char *, ...) {}
void mk_trace_error(const char *f, ...) { printf("  error: %s\n", f); }
int mk_thread_start(mk_thread_fn *fn, void *arg) { std::thread([=] { fn(arg); }).detach(); return 0; }
}
IOReturn scan_twin(const void *, uint32_t, uint32_t, nvc_accel_conn *, uint64_t, uint64_t, uint32_t, uint64_t *) { return kIOReturnUnsupported; }        // as gpu.cpp
void scan_twin_gone(const void *) {}
static std::atomic<uint64_t> marks;
IOReturn scan_busy(const void *task, uint32_t sid, uint64_t seq, bool) { if (!task || !sid || !seq) { printf("FAIL: a mark without a task, a surface or a number\n"); abort(); } marks++; return kIOReturnNotPrivileged; }
void program_id(uint8_t id[20], uint64_t *process) { memset(id, 0, 20); *process = 0; }
bool nvc_desktop_card(void) { return false; }
extern "C" int mk_desktop_offered(void) { return 1; }
IOReturn nvc_metal_off(bool, bool *did) { *did = true; return kIOReturnSuccess; }
void HSWGpuBase::free() {}
static HSWGpuBase gpu;

// ---- a program
struct Conn {
	IOUserClient *c = nullptr; IOReturn rc; uint64_t took;
	Conn() { const uint64_t t = now(); rc = gpu.newUserClient(program, nullptr, AGPU_CLIENT_TYPE, nullptr, &c); took = now() - t; }
	~Conn() { close(); }
	void close() { if (c) { c->clientClose(); c->release(); c = nullptr; } }
	IOReturn call(uint32_t sel, std::vector<uint64_t> in, const void *s, uint32_t n, uint64_t *out = nullptr, uint32_t nout = 0, void *so = nullptr, uint32_t son = 0)
	{
		IOExternalMethodArguments a = {};
		a.scalarInput = in.data(); a.scalarInputCount = (uint32_t)in.size(); a.structureInput = s; a.structureInputSize = n;
		a.scalarOutput = out; a.scalarOutputCount = nout; a.structureOutput = so; a.structureOutputSize = son;
		return c->externalMethod(sel, &a, nullptr, nullptr, nullptr);
	}
	IOReturn vm() { agpu_vm_init v = {}; return call(AGPU_VM_INIT, {}, &v, sizeof v); }
	uint32_t *cpu = nullptr; uint32_t bo = 0, ch = 0; uint64_t mapHandle = 0;
	bool buffer(uint64_t size) { agpu_bo_new n = {}, o; n.info.size = size; n.info.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE; if (call(AGPU_BO_NEW, {}, &n, sizeof n, nullptr, 0, &o, sizeof o)) return false; bo = o.info.handle; mapHandle = o.info.map_handle;
		IOMemoryDescriptor *m; IOOptionBits b; if (c->clientMemoryForType((UInt32)mapHandle, &b, &m)) return false; cpu = (uint32_t *)m->bytes; m->release(); return true; }
	IOReturn bind(uint32_t op, uint32_t handle, uint64_t va, uint64_t size, uint32_t times = 1)
	{
		std::vector<agpu_vm_bind_op> v(times); for (uint32_t i = 0; i < times; i++) { v[i] = agpu_vm_bind_op{}; v[i].op = op; v[i].handle = handle; v[i].addr = va + i * size; v[i].range = size; }
		agpu_vm_bind b = {}; b.op_count = times; b.op_ptr = (uint64_t)v.data(); return call(AGPU_VM_BIND, {}, &b, sizeof b);
	}
	bool channel() { agpu_channel_alloc a = {}, o; a.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_GR; if (call(AGPU_CHANNEL_ALLOC, {}, &a, sizeof a, nullptr, 0, &o, sizeof o)) return false; ch = (uint32_t)o.channel; return true; }
	uint64_t sync() { uint64_t s = 0; return call(AGPU_SYNC_CREATE, {0}, nullptr, 0, &s, 1) ? 0 : s; }
	uint32_t len = 0;
	bool ready() { return !rc && !vm() && buffer(16384) && !bind(AGPU_VM_BIND_OP_MAP, bo, 0x10000, 8192) && channel(); }
	void spin(uint32_t us) { spinPage(cpu + 1024, us); uint32_t *p = copyGroups(cpu, 0x11000, 0, 140); *p++ = MI(OP_BATCH_END, 0); *p++ = 0; len = (uint32_t)((char *)p - (char *)cpu); }
	void store() { const uint32_t d[] = {MI(OP_STORE_DW, 2), 0, 0x11000, 1, MI(OP_BATCH_END, 0), 0}; memcpy(cpu, d, sizeof d); len = sizeof d; }
	IOReturn exec(uint64_t sig = 0, uint64_t point = 1) { agpu_exec_push p = {0x10000, len, 0}; agpu_sync s = {AGPU_SYNC_TIMELINE, (uint32_t)sig, point}; agpu_exec e = {}; e.channel = ch; e.push_count = 1; e.push_ptr = (uint64_t)&p; e.sig_count = sig ? 1 : 0; e.sig_ptr = (uint64_t)&s; return call(AGPU_EXEC, {}, &e, sizeof e); }
	IOReturn wait(uint64_t s, uint64_t point) { struct { agpu_sync_wait w; agpu_sync_point p; } x = {{5000000000ull, 0, 1}, {(uint32_t)s, 0, point}}; uint64_t f; return call(AGPU_SYNC_WAIT, {}, &x, sizeof x, &f, 1); }
};
// one small job after another, as a desktop's: the slowest from the call to the signal
struct Frames { double worst = 0, sum = 0; int n = 0; };
static Frames frames(Conn &d, double seconds) { Frames f; const uint64_t s = d.sync(), end = now() + (uint64_t)(seconds * 1e9); uint64_t k = 0; while (now() < end) { const uint64_t t = now(); if (d.exec(s, ++k) || d.wait(s, k)) { CHECK(!"the honest program's job"); break; } const double x = ms(now() - t); f.worst = std::max(f.worst, x); f.sum += x; f.n++; usleep(2000); } return f; }
static bool asked(int argc, char **argv, const char *n) { if (argc < 2) return true; for (int i = 1; i < argc; i++) if (!strcmp(argv[i], n)) return true; return false; }

// A program waits in VM_BIND for its own shaders, holding its connection's lock: each page taken out of a large buffer maps the rest of it again, which takes long enough for its next job to
// start, and the next page waits for that one. Its other thread asks for a twin, holding the lock of the list of ALL connections meanwhile. Who can still open or close one?
static bool slow(Conn &a, uint32_t us, int jobs)
{
	agpu_bo_new n = {}, o; n.info.size = 512ull << 20; n.info.domain = AGPU_BO_DOMAIN_GART; if (a.call(AGPU_BO_NEW, {}, &n, sizeof n, nullptr, 0, &o, sizeof o) || a.bind(AGPU_VM_BIND_OP_MAP, o.info.handle, 0x20000000, 512ull << 20)) return false;
	a.spin(us); for (int i = 0; i < jobs; i++) if (a.exec()) return false;
	usleep(100000); return true;
}
static void twin(bool attack)
{
	program = (task_t)2; test_uid = 501;
	Conn a, b; CHECK(a.ready() && !b.rc && !b.vm()); CHECK(slow(a, 700000, 12));      // 0.7 s each: nothing of this ever reaches a limit
	std::thread u([&] { program = (task_t)2; CHECK(!a.bind(AGPU_VM_BIND_OP_UNMAP, 0, 0x20000000, 4096, 16)); });
	usleep(50000);
	std::thread t([&] { program = (task_t)2; if (!attack) return; agpu_surface_twin w = {}; w.surface_id = 1; w.op = AGPU_TWIN_SET; w.va = 0x10000; w.size = 4096; uint64_t s; b.call(AGPU_SURFACE_TWIN, {}, &w, sizeof w, &s, 1); });
	usleep(50000);
	program = (task_t)3; test_uid = 88;
	uint64_t opens, closes; { Conn d; CHECK(!d.rc); opens = d.took; const uint64_t t0 = now(); d.close(); closes = now() - t0; }
	printf("twin, %-28s another user's program: open %7.1f ms, close %7.1f ms\n", attack ? "with the second thread:" : "without it:", ms(opens), ms(closes));
	if (attack && ms(opens) > 100) { printf("FAIL open: one program keeps every other from opening the client\n"); fails++; }
	t.join(); u.join();
}
// A chain of sync objects, 64 transfers from each to the next, set off by one signal: how long does nobody else get the sync objects' lock?
static void chain(uint32_t n)
{
	program = (task_t)2; test_uid = 501; Conn a; CHECK(!a.rc);
	std::vector<uint64_t> s(n); bool ok = true; const uint64_t t0 = now();
	for (auto &x : s) ok = (x = a.sync()) && ok;
	for (uint32_t i = 0; i + 1 < n && ok; i++) for (uint32_t k = 0; k < 64 && ok; k++) { agpu_sync_transfer t = {}; t.src_handle = (uint32_t)s[i]; t.dst_handle = (uint32_t)s[i + 1]; t.src_point = 1; t.dst_point = k + 1; if (a.call(AGPU_SYNC_TRANSFER, {}, &t, sizeof t)) { printf("  refused after %u transfers\n", i * 64 + k); ok = false; } }
	const double build = ms(now() - t0);
	program = (task_t)3; test_uid = 88; Conn d; CHECK(!d.rc); const uint64_t mine = d.sync();
	std::atomic<bool> stop{false}; double worst = 0;
	std::thread v([&] { program = (task_t)3; while (!stop) { const uint64_t t = now(); uint32_t hs = (uint32_t)mine; uint64_t val; d.call(AGPU_SYNC_QUERY, {}, &hs, 4, nullptr, 0, &val, 8); worst = std::max(worst, ms(now() - t)); usleep(200); } });
	usleep(20000); agpu_sync_point p = {(uint32_t)s[0], 0, 1}; const uint64_t t1 = now(); CHECK(!a.call(AGPU_SYNC_SIGNAL, {}, &p, sizeof p)); const double sig = ms(now() - t1);
	stop = true; v.join();
	printf("chain of %7u objects (%4u MiB of the account), built in %6.0f ms: one signal takes %6.0f ms; another user's program asks for a value of its own: waits %6.0f ms\n", n, n >> 8, build, sig, worst);
	if (worst > 100) { printf("FAIL open: one signal keeps every program from its sync objects\n"); fails++; }
	a.close();
}
// What everybody needs for a moment, asked for again and again by another user's program: a value of its own, and room for a sync object
struct Asks { std::atomic<bool> stop{false}; double worst = 0, sum = 0; int n = 0; std::thread t;
	struct As88 { As88() { program = (task_t)3; test_uid = 88; } } as88; Conn d; uint64_t mine;
	Asks() { mine = d.sync(); t = std::thread([this] { program = (task_t)3; while (!stop) { const uint64_t t0 = now(); uint32_t hs = (uint32_t)mine; uint64_t val; d.call(AGPU_SYNC_QUERY, {}, &hs, 4, nullptr, 0, &val, 8); const double x = ms(now() - t0); worst = std::max(worst, x); sum += x; n++; usleep(200); } }); program = (task_t)2; test_uid = 501; }
	void end(const char *what) { stop = true; t.join(); printf("%-86s another user's program asks for a value: mean %6.2f ms, worst %6.1f\n", what, sum / n, worst); } };
// Twelve programs with empty jobs, real threads, and a change of client that takes as long as on the HD 4600: who changes the client holds the driver's lock meanwhile
// (in macOS, 2026-12-23: a desktop's EXEC took 1.5 ms beside them, its job 0.03). So no program's EXEC may change it, only the worker
static std::atomic<uint32_t> changeNs{0}, changesInCalls{0}, changes{0};
static void crowd()
{
	std::vector<std::thread> v; std::atomic<bool> stop{false}; std::atomic<uint64_t> jobs{0}; std::vector<std::unique_ptr<Conn>> c;
	for (int i = 0; i < 12; i++) { program = (task_t)(intptr_t)(100 + i); test_uid = 501; c.emplace_back(new Conn); CHECK(c.back()->ready()); c.back()->cpu[0] = MI(OP_BATCH_END, 0); c.back()->cpu[1] = 0; c.back()->len = 8; }
	program = (task_t)3; test_uid = 88; Conn d; CHECK(d.ready()); d.store(); changeNs = 95000; changes = changesInCalls = 0;
	for (int i = 0; i < 12; i++) v.emplace_back([&, i] { program = (task_t)(intptr_t)(100 + i); while (!stop) { CHECK(!c[(size_t)i]->exec()); jobs++; } });
	const uint64_t s = d.sync(), t0 = now(); uint64_t k = 0; int n = 0; double sends = 0, waits = 0; usleep(100000);
	for (; now() - t0 < 4000000000ull; n++) { const uint64_t due = t0 + (uint64_t)n * 16666667; if (now() < due) usleep((unsigned)((due - now()) / 1000)); for (int j = 0; j < 20; j++) { const uint64_t a = now(); CHECK(!d.exec(s, ++k)); const uint64_t b = now(); CHECK(!d.wait(s, k)); sends += ms(b - a); waits += ms(now() - b); } }
	const double rate = n / ms(now() - t0) * 1e3; const uint32_t all = changes, inCalls = changesInCalls; stop = true; for (auto &t : v) t.join(); changeNs = 0; program = (task_t)2;
	printf("a desktop with 20 jobs a picture beside 12 programs with empty jobs (%llu): %.1f pictures/s; a job: %.0f us to send, %.0f to wait for; %u of %u loads of a directory in a program's call\n", (unsigned long long)jobs, rate, sends / (double)k * 1e3, waits / (double)k * 1e3, inCalls, all);
	if (inCalls) { printf("FAIL open: a program's EXEC changes the client, and all others wait for the lock meanwhile\n"); fails++; }
}
// Several programs of one user make one chain together, each with as many transfers as it gets: a single signal, or the end of the first object, goes through all of them
static void chains()
{
	enum { PROGS = 12 };
	for (int drop = 0; drop < 2; drop++) {
		test_uid = 501; std::vector<std::unique_ptr<Conn>> c; uint32_t made = 0; uint64_t first = 0, tail = 0;
		for (int i = 0; i < PROGS; i++) {
			program = (task_t)(intptr_t)(100 + i); c.emplace_back(new Conn); Conn &a = *c.back(); CHECK(!a.rc); uint64_t s = 0;
			if (!i) first = s = a.sync(); else { program = (task_t)(intptr_t)(99 + i); agpu_token t; CHECK(!c[i - 1]->call(AGPU_SYNC_EXPORT, {tail}, nullptr, 0, nullptr, 0, &t, sizeof t)); program = (task_t)(intptr_t)(100 + i); CHECK(!a.call(AGPU_SYNC_IMPORT, {}, &t, sizeof t, &s, 1)); }
			for (bool ok = true; ok;) { const uint64_t n = a.sync(); for (uint32_t k = 0; k < 64 && ok; k++) { agpu_sync_transfer t = {}; t.src_handle = (uint32_t)s; t.dst_handle = (uint32_t)n; t.src_point = 1; t.dst_point = k + 1; ok = !a.call(AGPU_SYNC_TRANSFER, {}, &t, sizeof t); made += ok; } if (ok) s = n; if (made > 400000) break; }
			tail = s;
		}
		Asks v; usleep(20000); program = (task_t)100; const uint64_t t = now();
		if (!drop) { agpu_sync_point p = {(uint32_t)first, 0, 1}; CHECK(!c[0]->call(AGPU_SYNC_SIGNAL, {}, &p, sizeof p)); } else for (auto &x : c) x->close();
		const double took = ms(now() - t); char b[96]; snprintf(b, sizeof b, "chain of %d programs, %u transfers, %s takes %.1f ms:", (int)PROGS, made, drop ? "their end" : "one signal", took); v.end(b);
		if (v.worst > 100) { printf("FAIL open: one signal keeps every program from its sync objects\n"); fails++; }
	}
}
// Buffers closed while the program still has them mapped stay in one list, walked every 50 ms under the lock that every EXEC takes
static void left(uint32_t n)
{
	static double few;                                      // with the first, small number
	program = (task_t)2; test_uid = 501; Conn a; CHECK(!a.rc && !a.vm());
	std::vector<IOMemoryDescriptor *> held; bool ok = true; const uint64_t t0 = now();
	for (uint32_t i = 0; i < n; i++) { agpu_bo_new b = {}, o; b.info.size = 4096; b.info.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE; if (a.call(AGPU_BO_NEW, {}, &b, sizeof b, nullptr, 0, &o, sizeof o)) { ok = false; break; }
		IOMemoryDescriptor *m; IOOptionBits how; if (a.c->clientMemoryForType((UInt32)o.info.map_handle, &how, &m)) { ok = false; break; } held.push_back(m); a.call(AGPU_BO_CLOSE, {o.info.handle}, nullptr, 0); }
	const double build = ms(now() - t0); CHECK(ok);
	program = (task_t)3; test_uid = 88; { Conn d; CHECK(d.ready()); d.store(); Frames f = frames(d, 4);
	printf("%7u buffers closed but still mapped (%4u MiB of the account; made in %5.0f ms): another user's program: %5d small jobs in 4 s, mean %5.1f ms, slowest %6.1f ms\n", n, n >> 7, build, f.n, f.sum / f.n, f.worst); if (!few) few = f.sum / f.n; if (n > 300000 && f.sum / f.n > 2.5 * few) { printf("FAIL open: one program's buffers slow everybody's finished work\n"); fails++; } }
	for (auto *m : held) m->release();
	a.close(); const uint64_t t1 = now(); while (glimit_used(GL_SYSTEM) && now() - t1 < 60000000000ull) usleep(10000); printf("  unmapped: all of them given back after %.0f ms\n", ms(now() - t1)); CHECK(!glimit_used(GL_SYSTEM));
}
// A program that is killed while it waits in VM_BIND for its own jobs: when is it gone? The same without that call.
// The job that runs may end (HGT_LEAVE_MS), none of the 15 behind it may begin: under 0.7 s, two of them would take 1.35
static void killed(bool binds)
{
	program = (task_t)2; test_uid = 501; Conn a; CHECK(a.ready() && slow(a, 700000, 16));
	std::thread u([&] { program = (task_t)2; if (binds) a.bind(AGPU_VM_BIND_OP_UNMAP, 0, 0x20000000, 4096, 16); });
	usleep(50000); const uint64_t t = now(); a.close(); const double x = ms(now() - t); u.join();
	printf("killed with 16 jobs of 0.7 s, %s: gone after %.0f ms\n", binds ? "while its other thread takes 16 pages out of a buffer" : "no other call", x);
	if (x > 1000) { printf("FAIL open: a killed program stays, and its jobs go on\n"); fails++; }
}
// The same for a program of one thread: it is in that call when it is killed, and nobody closes its connection before the call returns
static void killedInside()
{
	program = (task_t)2; test_uid = 501; Conn a; CHECK(a.ready() && slow(a, 700000, 16)); std::atomic<int> sig{HSW_STAYS}; uint64_t t = 0;
	std::thread u([&] { usleep(50000); t = now(); sig = HSW_GOES; }); signalled = &sig; a.bind(AGPU_VM_BIND_OP_UNMAP, 0, 0x20000000, 4096, 16); u.join(); a.close(); signalled = nullptr;
	const double x = ms(now() - t); printf("killed with 16 jobs of 0.7 s, its only thread takes 16 pages out of a buffer: gone after %.0f ms\n", x);
	if (x > 1000) { printf("FAIL open: a killed program stays, and its jobs go on\n"); fails++; }
}
// How many threads found an empty page where their program was, once everything that a program sent has ended?
static int ranEmpty(int before) { for (bool idle = false; !idle; usleep(1000)) { hswLock(); idle = hgtIdle(h); hswUnlock(); } hswLock(); const int more = sim->violations - before; sim->violations = before; hswUnlock(); return more; }
static int violations() { hswLock(); const int n = sim->violations; hswUnlock(); return n; }
static void codeSays(const char *what, int more) { printf("%-86s %3d ran without their program\n", what, more); if (more) { printf("FAIL open: threads that run an empty page: opcode 0\n"); fails++; } }
static bool shortJobs(Conn &a, uint32_t us) { a.spin(us); const uint64_t s = a.sync(); return !a.exec(s) && !a.wait(s, 1); }        // they are known to be short: from now on several at a time on the ring
// A program takes its shader away while a job of its own runs, others are on the ring and in the queue; or is killed then; or takes away only the page beside its shader
static void codeGone()
{
	int queued = 0, dead = 0, beside = 0;
	for (int i = 0; i < 3; i++) { program = (task_t)2; test_uid = 501; Conn a; CHECK(a.ready() && shortJobs(a, 20000)); const int before = violations();
		for (int k = 0; k < 8; k++) CHECK(!a.exec()); usleep(5000); CHECK(!a.bind(AGPU_VM_BIND_OP_UNMAP, 0, 0x10000, 8192)); queued += ranEmpty(before); }
	codeSays("a buffer unmapped while 8 jobs with their shader in it run or wait:", queued);
	for (int i = 0; i < 20; i++) { program = (task_t)2; test_uid = 501; Conn a; CHECK(a.ready() && shortJobs(a, 3000)); const int before = violations(); for (int k = 0; k < 8; k++) CHECK(!a.exec()); usleep(1000 + i * 300); a.close(); dead += ranEmpty(before); }
	codeSays("killed with 8 jobs:", dead);
	{ program = (task_t)2; test_uid = 501; Conn a; CHECK(a.ready() && a.buffer(64ull << 20) && !a.bind(AGPU_VM_BIND_OP_UNMAP, 0, 0x10000, 8192) && !a.bind(AGPU_VM_BIND_OP_MAP, a.bo, 0x10000, 64ull << 20)); a.spin(100); const int before = violations();
		std::atomic<bool> stop{false}; std::thread u([&] { program = (task_t)2; while (!stop) CHECK(!a.exec()); });
		for (int k = 1; k <= 300; k++) CHECK(!a.bind(AGPU_VM_BIND_OP_UNMAP, 0, 0x10000 + (64ull << 20) - k * 4096, 4096));
		stop = true; u.join(); beside = ranEmpty(before); }
	codeSays("300 pages of the same buffer unmapped, none of them the shader's, beside its jobs:", beside);
}
// 60 jobs with 256 points each to signal
static void points()
{
	program = (task_t)2; test_uid = 501; Conn a; CHECK(a.ready()); a.spin(700000); const uint64_t s = a.sync(); uint64_t k = 0; Asks v; const uint64_t t = now();
	for (int j = 0; j < 60; j++) { std::vector<agpu_sync> g(256); for (auto &x : g) x = {AGPU_SYNC_TIMELINE, (uint32_t)s, ++k}; agpu_exec_push p = {0x10000, a.len, 0}; agpu_exec e = {}; e.channel = a.ch; e.push_count = 1; e.push_ptr = (uint64_t)&p; e.sig_count = 256; e.sig_ptr = (uint64_t)g.data(); CHECK(!a.call(AGPU_EXEC, {}, &e, sizeof e)); }
	const double x = ms(now() - t); a.close(); v.end("60 jobs with 256 points each, then killed:"); printf("  the 60 calls took %.1f ms\n", x);
}
// Many threads that wait for 256 points each, which never come, and one that signals something else all the time
static void herd(int threads)
{
	program = (task_t)2; test_uid = 501; Conn a; CHECK(!a.rc); std::vector<uint64_t> s(256); for (auto &x : s) x = a.sync(); const uint64_t other = a.sync(); std::vector<std::thread> w; std::atomic<bool> stop{false}; std::atomic<int> in{0};
	for (int i = 0; i < threads; i++) w.emplace_back([&] { program = (task_t)2; struct { agpu_sync_wait w; agpu_sync_point p[256]; } x = {{60000000000ull, AGPU_SYNC_WAIT_ALL, 256}, {}}; for (int k = 0; k < 256; k++) x.p[k] = {(uint32_t)s[k], 0, 5}; uint64_t f; in++; a.call(AGPU_SYNC_WAIT, {}, &x, sizeof x, &f, 1); });
	while (in < threads) usleep(1000);
	usleep(100000); uint64_t signals = 0;
	{ Asks v; std::thread u([&] { program = (task_t)2; for (uint64_t k = 1; !stop; k++) { agpu_sync_point p = {(uint32_t)other, 0, k}; a.call(AGPU_SYNC_SIGNAL, {}, &p, sizeof p); signals++; } }); usleep(3000000); stop = true; u.join(); char b[96]; snprintf(b, sizeof b, "%d threads wait, one signals (%llu times in 3 s):", threads, (unsigned long long)signals); v.end(b); if (v.sum / v.n > 1) { printf("FAIL open: every signal wakes everybody who waits\n"); fails++; } }
	a.close(); for (auto &t : w) t.join();
}
// Every call with half-way sensible arguments from four threads of one program, the connection closed in the middle of it. What the sanitizers and the simulated chip say
static void fuzz(double seconds)
{
	const uint64_t end = now() + (uint64_t)(seconds * 1e9); std::atomic<uint64_t> calls{0}, good{0}; int rounds = 0;
	for (uint32_t seed = 1; now() < end; seed++, rounds++) {
		program = (task_t)2; test_uid = 501; Conn a, b; CHECK(!a.rc && !b.rc); if (a.rc || b.rc) return; a.vm(); b.vm(); a.buffer(16384); a.bind(AGPU_VM_BIND_OP_MAP, a.bo, 0x10000, 8192); a.channel(); a.store();
		agpu_token shared[4] = {}; std::vector<std::thread> v; std::atomic<bool> stop{false};
		for (uint32_t th = 0; th < 4; th++) v.emplace_back([&, th] {
			program = (task_t)2; uint64_t x = seed * 977 + th * 131 + 1; auto rnd = [&](uint32_t n) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return (uint32_t)(x >> 11) % n; };
			while (!stop) {
				Conn &c = rnd(4) ? a : b; const uint32_t hs = 1 + rnd(6); uint64_t out[2]; IOReturn e = 1; calls++;
				auto syncs = [&](agpu_sync *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) s[i] = {rnd(8) ? 1u : 0u, 1 + rnd(6), 1 + (uint64_t)rnd(20)}; };
				switch (rnd(19)) {
				case 0: e = c.call(AGPU_SYNC_CREATE, {rnd(3)}, nullptr, 0, out, 1); break;
				case 1: if (!rnd(3)) e = c.call(AGPU_SYNC_DESTROY, {hs}, nullptr, 0); break;
				case 2: { agpu_sync_point p[3]; for (auto &q : p) q = {1 + rnd(6), 0, rnd(40)}; e = c.call(AGPU_SYNC_SIGNAL, {}, p, sizeof p); break; }
				case 3: { uint32_t q[2] = {hs, 1 + rnd(6)}; e = c.call(rnd(4) ? AGPU_SYNC_QUERY : AGPU_SYNC_RESET, {}, q, sizeof q, nullptr, 0, out, sizeof out); break; }
				case 4: { struct { agpu_sync_wait w; agpu_sync_point p[2]; } w = {{rnd(3) * 300000ull, rnd(4), 2}, {{hs, 0, rnd(30)}, {1 + rnd(6), 0, rnd(30)}}}; e = c.call(AGPU_SYNC_WAIT, {}, &w, sizeof w, out, 1); break; }
				case 5: case 6: { agpu_sync_transfer t = {hs, 1 + rnd(6), rnd(30), rnd(30), 0, 0}; e = c.call(AGPU_SYNC_TRANSFER, {}, &t, sizeof t); break; }
				case 7: { agpu_token t; if (!(e = c.call(AGPU_SYNC_EXPORT, {hs}, nullptr, 0, nullptr, 0, &t, sizeof t)) && !th) { shared[rnd(4)] = t; } break; }
				case 8: if (!th) e = c.call(AGPU_SYNC_IMPORT, {}, &shared[rnd(4)], sizeof(agpu_token), out, 1); break;
				case 9: { agpu_bo_new n = {}, o; n.info.size = 1 + rnd(5) * 4096; n.info.domain = AGPU_BO_DOMAIN_GART; e = c.call(AGPU_BO_NEW, {}, &n, sizeof n, nullptr, 0, &o, sizeof o); break; }
				case 10: if (!rnd(3)) e = c.call(AGPU_BO_CLOSE, {2 + rnd(5)}, nullptr, 0); break;
				case 11: { IOMemoryDescriptor *m; IOOptionBits how; if (!(e = c.c->clientMemoryForType((UInt32)c.mapHandle, &how, &m))) m->release(); break; }
				case 12: case 13: { agpu_vm_bind_op op[3] = {}; for (auto &q : op) { q.op = rnd(2); q.handle = 2 + rnd(5); q.addr = 0x40000 + rnd(12) * 4096; q.range = (1 + rnd(4)) * 4096; q.bo_offset = rnd(3) * 4096; if (!rnd(9)) q.flags = AGPU_VM_BIND_SPARSE; }
					agpu_sync w[2], s[2]; syncs(w, 2); syncs(s, 2); const uint32_t k = rnd(3) ? 0 : 1; agpu_vm_bind v = {}; v.op_count = 3; v.op_ptr = (uint64_t)op; v.flags = k; v.sig_count = 2 * k; v.sig_ptr = (uint64_t)s; e = c.call(AGPU_VM_BIND, {}, &v, sizeof v); break; }
				case 14: { agpu_channel_alloc q = {}, o; q.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_GR; q.nr_subchan = rnd(10); e = c.call(AGPU_CHANNEL_ALLOC, {}, &q, sizeof q, nullptr, 0, &o, sizeof o); break; }
				case 15: if (!rnd(3)) e = c.call(AGPU_CHANNEL_FREE, {1 + rnd(5)}, nullptr, 0); break;
				case 16: { agpu_surface_twin t = {}; t.surface_id = rnd(4); t.op = rnd(6); t.va = rnd(3) ? 0x10000 : 0; t.size = t.op > 2 && rnd(4) ? 0 : 4096; e = c.call(AGPU_SURFACE_TWIN, {}, &t, sizeof t, out, 1); break; }
				default: { agpu_exec_push p[3]; for (auto &q : p) q = {0x10000, a.len, 0}; agpu_sync w[1], s[2]; syncs(w, 1); w[0].timeline_value = 1; syncs(s, 2); agpu_exec q = {}; q.channel = 1 + rnd(5); q.push_count = rnd(4); q.push_ptr = (uint64_t)p; q.wait_count = !rnd(6); q.wait_ptr = (uint64_t)w; q.sig_count = rnd(3); q.sig_ptr = (uint64_t)s; e = a.call(AGPU_EXEC, {}, &q, sizeof q); }
				}
				good += !e;
			} });
		usleep(60000); IOUserClient *k = a.c, *l = b.c; k->clientClose(); if (seed & 1) l->clientClose(); usleep(2000); stop = true; for (auto &t : v) t.join();
	}
	const uint64_t t = now(); uint32_t left = 1; while (left && now() - t < 2000000000ull) { hswLock(); left = 0; for (uint32_t i = 1; i < HGT_SPACES; i++) left += h->space[i].open; hswUnlock(); usleep(1000); }
	hswLock(); while (!hgtIdle(h)) { sim->t = now(); hgtPump(h); } const uint32_t over = hgtLeftovers(h); hswUnlock();
	printf("fuzz: %d connections closed in the middle, %llu calls, %llu of them accepted; left over: %u connections, %u entries\n", 2 * rounds, (unsigned long long)calls, (unsigned long long)good, left, over); CHECK(!left && !over);
}
int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	if (mmap((void *)ARENA, ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) { perror("arena"); return 2; }
	sim = new Sim(); h = new Hgt(); sim->verbose = getenv("V");
	HgtOps o = sim->ops();
	o.now = [](void *) { return now(); };
	o.rd = [](void *c, uint32_t r) { ((Sim *)c)->t = now(); return ((Sim *)c)->rd(r); };
	o.wr = [](void *c, uint32_t r, uint32_t v) { if (r == PP_DIR_BASE) { changes++; changesInCalls += !isWorker; for (const uint64_t t = now() + changeNs / 2; now() < t;) {} } ((Sim *)c)->t = now(); ((Sim *)c)->wr(r, v); };
	o.delay = [](void *c, uint32_t us) { Sim *s = (Sim *)c; if (us > 50) usleep(us); s->t = now(); for (int i = 0; i < 64; i++) s->step(); };
	o.read = [](void *c, uint64_t bus, void *to) { Sim *s = (Sim *)c; hswLock(); auto i = s->mem.find(bus); const bool ok = i != s->mem.end(); if (ok) memcpy(to, i->second, 4096); hswUnlock(); return ok; };      // called without the lock
	CHECK(!hgtStart(h, &o, (uint64_t)BORDER << 12));
	hswLock(); hswAccelUse(h, 0x412); hswUnlock();
	CHECK(gpuclient_init()); gpu.up = true;
	std::thread([] { isWorker = true; for (;;) { hswLock(); const uint64_t n = h->st.jobs + h->st.hangs; for (int i = 0; i < 64; i++) sim->step(); sim->t = now(); hgtPump(h); if (n != h->st.jobs + h->st.hangs) hswAccelDone(); const uint32_t us = hgtNextLook(h, now(), false); hswUnlock(); workerSleeps(us); } }).detach();
	{ program = (task_t)3; test_uid = 88; Conn d; CHECK(d.ready()); d.store(); Frames f = frames(d, 2); printf("nobody else: %d small jobs in 2 s, mean %.1f ms, slowest %.1f ms\n", f.n, f.sum / f.n, f.worst); }
	if (asked(argc, argv, "twin")) { twin(false); twin(true); }
	if (asked(argc, argv, "chain")) for (uint32_t n : {1000u, 25000u, 50000u, 100000u}) chain(n);
	if (asked(argc, argv, "chains")) chains();
	if (asked(argc, argv, "left")) for (uint32_t n : {1000u, 100000u, 400000u}) left(n);
	if (asked(argc, argv, "killed")) { killed(false); killed(true); killedInside(); }
	if (asked(argc, argv, "code")) codeGone();
	if (asked(argc, argv, "crowd")) crowd();
	if (asked(argc, argv, "points")) points();
	if (asked(argc, argv, "herd")) for (int n : {0, 100, 1000, 2000}) herd(n);
	if (argc > 1 && !strcmp(argv[1], "fuzz")) fuzz(argc > 2 ? atof(argv[2]) : 10);
	CHECK(!glimit_used(GL_HOOKS) && !glimit_used(GL_CLIENTS) && !glimit_used(GL_CHANNELS));
	CHECK(!sim->violations);
	printf(fails ? "open: FAILED\n" : "open: all passed\n");
	fflush(stdout); _exit(fails != 0);
}
