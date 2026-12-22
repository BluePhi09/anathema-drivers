/*
 * clientcheck.cpp: the whole GPU user client on the build machine: src/kext/gpuclient.cpp, gpusync.cpp, surffence.cpp and
 * src/nvos/accel.c as they are, over the model of RM and the GPU in rmmodel.h, driven by tools/agpu-smoke.c (the program that
 * runs on a card) and by the limits of the interface.
 *
 * Every call into the client runs on a stack of the kernel's size with nothing mapped below it, less what IOKit has used
 * by then; at each RM call 12 KiB must be left, which is what NVIDIA's driver gives RM on Linux (NV_STACK_SIZE in nv.h).
 * Its first use: VM_BIND kept 16 KiB of arrays on the stack and panicked the first guest that reached it on a card.
 *
 *   clientcheck [-v]       all of it. -v: the driver's log lines
 *   clientcheck -v N       only the short run in which RM refuses its N-th call
 *
 * SPDX-License-Identifier: MIT
 */
#include "kern.h"
#include <atomic>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>
#define private public          /* to say that the GPU is up */
#include "../../src/kext/kext.h"
#undef private
#ifndef GPUCLIENT
#define GPUCLIENT "../../src/kext/gpuclient.cpp"
#endif
#include GPUCLIENT

extern "C" {
void clientcheck_rm_init(void);
int model_gpu(void), model_clean(void), model_memories(void), smoke_main(int argc, char **argv);
extern int model_turing, model_ops, model_fail_op, model_interrupts, model_hang, model_dumps, model_refuse;
}

static const size_t kStack = STACK, kIOKit = 1536, kRm = 12288;      // IOKit's frames: measured in a panic's backtrace
static bool verbose;
static std::atomic<int> fails{0};
static std::atomic<size_t> least{kStack};
static thread_local const char *inCall = "no call";
static thread_local char *stackLow;
static void fail(const char *what, int line) { printf("clientcheck: FAILED %s (line %d, in %s)\n", what, line, inCall); fflush(stdout); fails++; }
#define CHECK(c) do { if (!(c)) fail(#c, __LINE__); } while (0)

// ---- the kernel's stack --------------------------------------------------------------------------------------------------
struct Entry { void (*fn)(void *); void *arg; ucontext_t back, on; };
static thread_local Entry *entry;
static void trampoline() { Entry *e = entry; e->fn(e->arg); }
static void overflow(int, siginfo_t *si, void *)
{
    char m[160];
    char *a = (char *)si->si_addr;
    bool ours = stackLow && a < stackLow + kStack && a >= stackLow - 65536;
    int n = snprintf(m, sizeof m, "clientcheck: FAILED %s in %s\n", ours ? "kernel stack overflow" : "bad access", inCall);
    if (write(1, m, (size_t)n)) {}
    _exit(3);
}
static void onKernelStack(const char *what, void (*fn)(void *), void *arg)
{
    static thread_local char *low;
    if (!low) {
        stack_t alt = {};
        alt.ss_size = 65536; alt.ss_sp = malloc(alt.ss_size);
        sigaltstack(&alt, nullptr);
        low = (char *)mmap(nullptr, 65536 + kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        mprotect(low, 65536, PROT_NONE);
        low += 65536;
    }
    Entry e = { fn, arg, {}, {} };
    const char *was = inCall;
    inCall = what; stackLow = low; entry = &e;
    getcontext(&e.on);
    e.on.uc_stack.ss_sp = low; e.on.uc_stack.ss_size = kStack - kIOKit; e.on.uc_link = &e.back;
    makecontext(&e.on, trampoline, 0);
    swapcontext(&e.back, &e.on);
    stackLow = nullptr; inCall = was;
}

// ---- the kernel ------------------------------------------------------------------------------------------------------------
static std::atomic<long> allocs{0};
void *kern_alloc(size_t n)
{
    size_t *p = (size_t *)calloc(1, n + 16);
    p[0] = n; p[1] = 0x6b65726e;
    allocs++;
    return p + 2;
}
void kern_free(void *v, size_t n)
{
    size_t *p = (size_t *)v - 2;
    CHECK(v && p[1] == 0x6b65726e && p[0] == n);
    p[1] = 0;
    allocs--;
    free(p);
}
int copyin(user_addr_t from, void *to, size_t n) { if (from < 4096) return EFAULT; memcpy(to, (void *)from, n); return 0; }
static uint64_t now(void) { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

struct IOLock { pthread_mutex_t m; pthread_cond_t c; };
static thread_local int held;
IOLock *IOLockAlloc(void)
{
    IOLock *l = (IOLock *)calloc(1, sizeof *l);
    pthread_mutexattr_t a; pthread_condattr_t c;
    pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK); pthread_mutex_init(&l->m, &a);
    pthread_condattr_init(&c); pthread_condattr_setclock(&c, CLOCK_MONOTONIC); pthread_cond_init(&l->c, &c);
    return l;
}
void IOLockFree(IOLock *l) { CHECK(!pthread_mutex_destroy(&l->m)); free(l); }
void IOLockLock(IOLock *l) { if (pthread_mutex_lock(&l->m)) { fail("a lock taken twice", __LINE__); _exit(3); } held++; }
void IOLockUnlock(IOLock *l) { CHECK(!pthread_mutex_unlock(&l->m)); held--; }
void IOLockWakeup(IOLock *l, void *, bool) { pthread_cond_broadcast(&l->c); }
int IOLockSleep(IOLock *l, void *, int) { CHECK(held == 1); pthread_cond_wait(&l->c, &l->m); return THREAD_AWAKENED; }
int IOLockSleepDeadline(IOLock *l, void *, uint64_t d, int)
{
    timespec t = { (time_t)(d / 1000000000ull), (long)(d % 1000000000ull) };
    CHECK(held == 1);
    return pthread_cond_timedwait(&l->c, &l->m, &t) ? THREAD_TIMED_OUT : THREAD_AWAKENED;
}
void IOSleep(unsigned ms) { usleep(ms * 20); }       // only bounded polls use it: 50 times as fast here
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = now() + (uint64_t)n * scale; }

IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t phys, uint64_t n, IOOptionBits, task_t)
{
    IOMemoryDescriptor *d = OSTypeAlloc(IOMemoryDescriptor);
    d->phys = phys; d->length = n;
    allocs++;
    return d;
}
IOMemoryDescriptor *IOMemoryDescriptor::forUser(const void *p, uint64_t n)
{
    IOMemoryDescriptor *d = withAddressRange(0, n, 0, TASK_NULL);
    d->bytes = (uint8_t *)p;
    return d;
}
void IOMemoryDescriptor::free() { CHECK(!prepared); allocs--; OSObject::free(); }
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(task_t, IOOptionBits, uint64_t n, uint64_t)
{
    IOBufferMemoryDescriptor *d = OSTypeAlloc(IOBufferMemoryDescriptor);
    d->length = n; d->bytes = (uint8_t *)aligned_alloc(4096, n);
    memset(d->bytes, 0xa5, n);
    allocs++;
    return d;
}
void IOBufferMemoryDescriptor::free() { ::free(bytes); IOMemoryDescriptor::free(); }

NVCleanGPU *NVCleanGPU::create(IOPCIDevice *, const nvc_gpu_desc *) { return nullptr; }
void NVCleanGPU::free() {}
static NVCleanGPU gpu;

extern "C" {
void *mk_alloc(size_t n) { return kern_alloc(n); }
void mk_free(void *p, size_t n) { kern_free(p, n); }
uint64_t mk_now_ns(void) { return now(); }
// the display pipe is not part of this check
extern "C++" IOReturn scan_twin(const void *, uint32_t, uint32_t, nvc_accel_conn *, uint64_t, uint64_t, uint32_t, uint64_t *state) { *state = 0; return kIOReturnNotPrivileged; }
extern "C++" void scan_twin_gone(const void *) {}
void mk_delay_us(uint64_t us) { usleep((useconds_t)us); }
void mk_random(void *p, size_t n) { static std::atomic<uint8_t> x{1}; for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = x++; }
// the boot args a part sets before its first connection (the limits are read once a boot)
static struct { const char *name; uint64_t value; } bootArgs[8];
uint64_t mk_boot_arg(const char *name, uint64_t def)
{
    for (auto &a : bootArgs) if (a.name && !strcmp(a.name, name)) return a.value;
    return strcmp(name, "nvc_clientlog") && strcmp(name, "nvc_worklog") ? def : 1;
}
void mk_stack_mark(void) {}
uint32_t mk_stack_low(void) { return 1; }
void mk_log(const char *fmt, ...) { va_list ap; if (!verbose) return; va_start(ap, fmt); printf("  nvclean: "); vprintf(fmt, ap); puts(""); va_end(ap); }
void mk_trace_error(const char *, ...) {}
void mk_trace_pin(const char *, ...) {}
struct Start { mk_thread_fn *fn; void *arg; };
static void *threadMain(void *p) { Start s = *(Start *)p; free(p); onKernelStack("a kernel thread", s.fn, s.arg); return nullptr; }
int mk_thread_start(mk_thread_fn *fn, void *arg)
{
    Start *s = (Start *)malloc(sizeof *s);
    pthread_t t;
    s->fn = fn; s->arg = arg;
    if (pthread_create(&t, nullptr, threadMain, s)) return -1;
    pthread_detach(t);
    return 0;
}

// ---- RM's side of the checks
static pthread_mutex_t rmLock = PTHREAD_MUTEX_INITIALIZER;
void model_enter(void)
{
    char here;
    if (stackLow) {
        size_t left = (size_t)(&here - stackLow);
        for (size_t l = least; left < l && !least.compare_exchange_weak(l, left);) {}
        if (left < kRm) { char m[80]; snprintf(m, sizeof m, "only %zu bytes of stack left for RM", left); fail(m, __LINE__); }
    }
    pthread_mutex_lock(&rmLock);
}
static std::atomic<bool> slowRm{false};         // RM takes a while, so that two threads' calls interleave
void model_leave(void) { pthread_mutex_unlock(&rmLock); if (slowRm) usleep(10); }
void model_failed(const char *what, int line) { char m[200]; snprintf(m, sizeof m, "RM model: %s, rmmodel.h:%d", what, line); fail(m, __LINE__); }

// ---- IOKit as a program sees it
uint64_t mach_absolute_time(void) { return now(); }

extern "C++" { uint64_t max_mem = 16ull << 30; }
void *IOServiceMatching(const char *n) { return (void *)n; }
unsigned IOServiceGetMatchingService(unsigned, void *n) { return strcmp((char *)n, "NVCleanGPU") ? 0 : 5; }
int IOObjectRelease(unsigned) { return 0; }
const void *CFStringCreateWithCString(const void *, const char *s, uint32_t) { return s; }
const void *IORegistryEntryCreateCFProperty(unsigned, const void *, const void *, uint32_t) { return "n"; }
unsigned char CFNumberGetValue(const void *, long, void *v) { *(int *)v = AGPU_ABI_MAJOR; return 1; }
void CFRelease(const void *) {}

static IOUserClient *clients[256];      // never moves: two threads of the smoke test each have a connection
static std::atomic<unsigned> clientCount{0};
static uintptr_t openTask = 2;          // the process the next IOServiceOpen is from
struct Map { unsigned c; void *at; IOMemoryDescriptor *md; };
static std::vector<Map> maps;           // as IOKit keeps them: with the connection's port, each with a reference on its descriptor
static pthread_mutex_t mapsLock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
struct MapsLocked { MapsLocked() { pthread_mutex_lock(&mapsLock); } ~MapsLocked() { pthread_mutex_unlock(&mapsLock); } };
static void dropMap(size_t i)
{
    MapsLocked l;
    IOMemoryDescriptor *md = maps[i].md;
    maps.erase(maps.begin() + (long)i);
    md->release();
}
static void dropPort(unsigned c) { MapsLocked l; for (size_t i = maps.size(); i-- > 0;) if (maps[i].c == c) dropMap(i); }
int IOServiceOpen(unsigned, unsigned, uint32_t type, unsigned *c)
{
    struct A { uint32_t type; IOUserClient *uc; IOReturn rc; } a = { type, nullptr, 0 };
    onKernelStack("IOServiceOpen", [](void *p) { A *a = (A *)p; a->rc = gpu.newUserClient((task_t)openTask, nullptr, a->type, nullptr, &a->uc); }, &a);
    if (a.rc) return a.rc;
    unsigned n = clientCount++;
    if (n == 256) { fail("too many connections", __LINE__); _exit(3); }
    clients[n] = a.uc;
    *c = n + 1;
    return 0;
}
static void closeOnly(unsigned c)
{
    onKernelStack("IOServiceClose", [](void *p) { IOUserClient *u = (IOUserClient *)p; u->clientClose(); u->release(); }, clients[c - 1]);
}
// the library's call also drops the port, and the mappings go with it
int IOServiceClose(unsigned c) { closeOnly(c); dropPort(c); return 0; }
int IOConnectCallMethod(unsigned c, uint32_t sel, const uint64_t *in, uint32_t nin, const void *si, size_t sil, uint64_t *out, uint32_t *nout,
                        void *so, size_t *sol)
{
    struct A { IOUserClient *uc; uint32_t sel; IOExternalMethodArguments a; IOReturn rc; } a = { clients[c - 1], sel, {}, 0 };
    char name[32], inl[4096];
    snprintf(name, sizeof name, "selector 0x%x", sel);
    CHECK(!sol || *sol <= 4096);
    a.a.scalarInput = in; a.a.scalarInputCount = nin;
    a.a.scalarOutput = out; a.a.scalarOutputCount = nout ? *nout : 0;
    a.a.structureOutput = so; a.a.structureOutputSize = sol ? (uint32_t)*sol : 0;
    if (sil > 4096) a.a.structureInputDescriptor = IOMemoryDescriptor::forUser(si, sil);     // as IOKit passes it: not in the message
    else if (sil) { memcpy(inl, si, sil); a.a.structureInput = inl; a.a.structureInputSize = (uint32_t)sil; }
    onKernelStack(name, [](void *p) { A *a = (A *)p; a->rc = a->uc->externalMethod(a->sel, &a->a, nullptr, nullptr, nullptr); }, &a);
    if (a.a.structureInputDescriptor) a.a.structureInputDescriptor->release();
    if (sol) *sol = a.a.structureOutputSize;
    CHECK(!held);
    return a.rc;
}
struct MapCall { IOUserClient *uc; uint32_t type; IOOptionBits o; IOMemoryDescriptor *md; IOReturn rc; };
static MapCall memoryFor(unsigned c, uint32_t type)
{
    MapCall a = { clients[c - 1], type, 0, nullptr, 0 };
    onKernelStack("clientMemoryForType", [](void *p) { MapCall *a = (MapCall *)p; a->rc = a->uc->clientMemoryForType(a->type, &a->o, &a->md); }, &a);
    return a;
}
int IOConnectMapMemory64(unsigned c, uint32_t type, unsigned, uint64_t *at, uint64_t *size, uint32_t)
{
    MapCall a = memoryFor(c, type);
    if (a.rc) return a.rc;
    void *p = a.md->bytes;
    CHECK(p && !a.md->phys);            // pages of its own, never a range of the card's
    pthread_mutex_lock(&mapsLock);
    maps.push_back({ c, p, a.md });
    pthread_mutex_unlock(&mapsLock);
    *at = (uint64_t)p; *size = a.md->length;
    return 0;
}
// IOKit asks the client for the memory again and looks for a mapping of it at that address
int IOConnectUnmapMemory64(unsigned c, uint32_t type, unsigned, uint64_t at)
{
    MapCall a = memoryFor(c, type);
    if (a.rc) return a.rc;
    a.md->release();
    MapsLocked l;
    for (size_t i = 0; i < maps.size(); i++)
        if (maps[i].c == c && maps[i].md == a.md && (uint64_t)maps[i].at == at) { dropMap(i); return 0; }
    return kIOReturnBadArgument;
}
// a copy of a mapping: IOKit has no mapping object for it, but it shares the memory object, which it keeps alive
int mach_vm_remap(unsigned, uint64_t *to, uint64_t, uint64_t, int, unsigned, uint64_t from, int, int *, int *, unsigned)
{
    pthread_mutex_lock(&mapsLock);
    for (size_t i = 0; i < maps.size(); i++) if ((uint64_t)maps[i].at == from) {
        maps[i].md->retain();
        maps.push_back({ 0, maps[i].at, maps[i].md });
        *to = from;
        break;
    }
    pthread_mutex_unlock(&mapsLock);
    return 0;
}
int mach_vm_deallocate(unsigned, uint64_t at, uint64_t)
{
    MapsLocked l;
    for (size_t i = 0; i < maps.size(); i++) if (!maps[i].c && (uint64_t)maps[i].at == at) { dropMap(i); return 0; }
    return 1;
}
// what agpu-smoke prints, one step a line
static int smokeSteps;
int smoke_printf(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (verbose) fputs(line, stdout);
    if (!strncmp(line, "ok ", 3)) smokeSteps++;
    // this one measures the machine: here it counts if the interrupts came (checked after the run)
    // and there is no compute program for Turing
    else if (!strncmp(line, "FAIL", 4) ? !strstr(line, "completion event") : !strncmp(line, "skip", 4) && !(model_turing && strstr(line, "this compute class"))) { printf("%s", line); fail("a smoke test step", __LINE__); }
    return 0;
}
}

// ---- beyond the smoke test: the limits, and closing with everything in use ------------------------------------------------
static unsigned C;
static uint32_t call(uint32_t sel, const uint64_t *in, uint32_t nin, const void *si, size_t sil, uint64_t *out = nullptr, uint32_t nout = 0,
                     void *so = nullptr, size_t sol = 0)
{
    return (uint32_t)IOConnectCallMethod(C, sel, in, nin, si, sil, out, out ? &nout : nullptr, so, so ? &sol : nullptr);
}
static uint32_t boNew(uint32_t domain, uint64_t size, uint32_t **cpu)
{
    agpu_bo_new n = {};
    uint64_t at = 0, len = 0;
    n.info.domain = domain | AGPU_BO_DOMAIN_MAPPABLE; n.info.size = size;
    *cpu = nullptr;
    if (domain == AGPU_BO_DOMAIN_VRAM) n.info.domain = domain;     // the CPU cannot map it
    if (call(AGPU_BO_NEW, nullptr, 0, &n, sizeof n, nullptr, 0, &n, sizeof n)) return 0;
    if (n.info.map_handle && !IOConnectMapMemory64(C, (uint32_t)n.info.map_handle, 1, &at, &len, 1)) *cpu = (uint32_t *)at;
    return n.info.handle;
}
static uint32_t bindOps(const agpu_vm_bind_op *op, uint32_t n, const agpu_sync *w = nullptr, uint32_t nw = 0, const agpu_sync *s = nullptr, uint32_t ns = 0)
{
    agpu_vm_bind b = {};
    b.op_count = n; b.op_ptr = (uint64_t)op; b.wait_count = nw; b.wait_ptr = (uint64_t)w; b.sig_count = ns; b.sig_ptr = (uint64_t)s;
    if (nw || ns) b.flags = AGPU_VM_BIND_RUN_ASYNC;
    return call(AGPU_VM_BIND, nullptr, 0, &b, sizeof b);
}
static uint32_t execN(uint32_t ch, const agpu_exec_push *p, uint32_t n, const agpu_sync *w, uint32_t nw, const agpu_sync *s, uint32_t ns)
{
    agpu_exec e = {};
    e.channel = ch; e.push_count = n; e.push_ptr = (uint64_t)p; e.wait_count = nw; e.wait_ptr = (uint64_t)w; e.sig_count = ns; e.sig_ptr = (uint64_t)s;
    return call(AGPU_EXEC, nullptr, 0, &e, sizeof e);
}
static uint32_t waitPoints(const agpu_sync_point *p, uint32_t n, uint64_t ns)
{
    std::vector<uint8_t> b(sizeof(agpu_sync_wait) + n * sizeof *p);
    agpu_sync_wait w = {};
    uint64_t hit = 0;
    w.timeout_ns = ns; w.flags = AGPU_SYNC_WAIT_ALL; w.count = n;
    memcpy(b.data(), &w, sizeof w); memcpy(b.data() + sizeof w, p, n * sizeof *p);
    return call(AGPU_SYNC_WAIT, nullptr, 0, b.data(), b.size(), &hit, 1);
}
static void *waitForever(void *rc) { agpu_sync_point p = { 1, 0, ~0ull }; *(uint32_t *)rc = waitPoints(&p, 1, ~0ull); return nullptr; }
static uint32_t chanNew(int32_t *ch)
{
    agpu_channel_alloc a = {};
    a.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_GR;
    a.subchan[0] = { 0, model_turing ? 0xc597u : 0xce97u }; a.subchan[1] = { 1, model_turing ? 0xc5c0u : 0xcec0u };
    a.subchan[2] = { 4, model_turing ? 0xc5b5u : 0xcab5u };
    a.nr_subchan = 3;
    uint32_t rc = call(AGPU_CHANNEL_ALLOC, nullptr, 0, &a, sizeof a, nullptr, 0, &a, sizeof a);
    *ch = a.channel;
    return rc;
}
static std::atomic<bool> channelsDone{false};
static void *channels(void *)          // come and go while another thread binds
{
    for (int i = 0; i < 40; i++) {
        int32_t ch;
        CHECK(!chanNew(&ch));
        uint64_t h = (uint64_t)ch;
        CHECK(!call(AGPU_CHANNEL_FREE, &h, 1, nullptr, 0));
    }
    channelsDone = true;
    return nullptr;
}
enum { MAXS = 256, PUSHES = 512, VA = 0x10000000, MAPS = 0x50000000 };
#define OK(c) do { if (strict) CHECK(c); } while (0)

// strict: every step must succeed. Otherwise RM refuses one call somewhere: anything may fail, nothing may break or stay
static void limits(bool strict, bool hang)
{
    std::vector<agpu_sync> w(MAXS + 1), s(MAXS + 1);
    std::vector<agpu_sync_point> pt(MAXS + 1);
    std::vector<uint32_t> hs(MAXS);
    std::vector<uint64_t> v(MAXS);
    const uint32_t nops = strict ? 4096 : 8, nsync = strict ? MAXS : 4, rings = strict ? 3000 : 4;
    uint32_t *sys = nullptr, *vid = nullptr, hSys, hVid, rc, waiter = 0;
    pthread_t th;
    bool waiting = false;
    if (IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &C)) { OK(!"open"); return; }
    agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    rc = call(AGPU_VM_INIT, nullptr, 0, &vi, sizeof vi);
    OK(!rc);
    hSys = boNew(AGPU_BO_DOMAIN_GART, 1 << 20, &sys);
    hVid = boNew(AGPU_BO_DOMAIN_VRAM, 1 << 20, &vid);
    OK(hSys && hVid && sys && !vid);

    for (uint32_t i = 0; i < nsync; i++) {
        uint64_t zero = 0, h = 0;
        OK(!call(AGPU_SYNC_CREATE, &zero, 1, nullptr, 0, &h, 1));
        hs[i] = (uint32_t)h;
        pt[i] = { hs[i], 0, 1 };
        w[i] = { AGPU_SYNC_TIMELINE, hs[i], 1 };
        s[i] = { AGPU_SYNC_TIMELINE, hs[i], 2 };
    }
    OK(!call(AGPU_SYNC_SIGNAL, nullptr, 0, pt.data(), nsync * sizeof pt[0]));
    OK(!call(AGPU_SYNC_QUERY, nullptr, 0, hs.data(), nsync * 4, nullptr, 0, v.data(), nsync * 8) && v[0] == 1 && v[nsync - 1] == 1);
    OK(!waitPoints(pt.data(), nsync, 0));
    if (strict) {
        pt[MAXS] = pt[0]; w[MAXS] = w[0]; s[MAXS] = s[0];
        CHECK(waitPoints(pt.data(), MAXS + 1, 0) == (uint32_t)kIOReturnBadArgument);
        std::vector<agpu_surface_write_fence> f(MAXS);
        for (uint32_t i = 0; i < MAXS; i++) { memset(&f[i], 0, sizeof f[i]); f[i].surface_id = i + 1; f[i].sync = w[i]; }
        CHECK(!call(AGPU_SURFACE_WRITE_FENCE, nullptr, 0, f.data(), MAXS * sizeof f[0]));
    }

    // sizes and addresses that don't fit RM's page sizes of 64 KiB and 2 MiB (the model checks RM's choice of the page size)
    if (strict) {
        const uint64_t at = 0x7200000000ull, K4 = 4096, K64 = 65536, M2 = 2 << 20;
        uint32_t *none, big = boNew(AGPU_BO_DOMAIN_VRAM, M2, &none), wide = boNew(AGPU_BO_DOMAIN_GART, M2, &none), map = AGPU_VM_BIND_OP_MAP, unmap = AGPU_VM_BIND_OP_UNMAP, sparse = AGPU_VM_BIND_SPARSE;
        agpu_vm_bind_op in[] = { { map, 0, big, 0, at, 0, M2 }, { map, 0, big, 0, at + M2, 0, K64 }, { map, 0, big, 0, at + M2 + K64, K64, K64 }, { map, 0, big, 0, at + 2 * M2, K64, M2 / 2 },
                                 { map, 0, big, 0, at + 3 * M2, K4, K64 }, { map, 0, big, 0, at + 4 * M2 - K4, 0, K4 }, { map, 0, hSys, 0, at + 4 * M2, 0, K4 }, { map, 0, hSys, 0, at + 4 * M2 + K4, K4, K64 },
                                 { map, sparse, 0, 0, at + 5 * M2 + K4, 0, M2 }, { map, 0, big, 0, at + 5 * M2 + K64, 0, K64 }, { map, 0, hSys, 0, at + 5 * M2 + K4, 0, K4 },
                                 { map, sparse, 0, 0, at + 7 * M2, 0, M2 }, { map, 0, big, 0, at + 7 * M2 + K4, K4, K4 }, { map, 0, big, 0, at + 7 * M2 + K64, K64, K64 },
                                 { map, 0, wide, 0, at + 9 * M2 + K64, 0, M2 }, { map, 0, big, 0, at + 11 * M2 + K64, 0, M2 }, { map, 0, big, 0, at + 12 * M2 + K64, 0, K64 },
                                 { map, sparse, 0, 0, at + 13 * M2 + K64, 0, M2 }, { map, 0, big, 0, at + 13 * M2 + 2 * K64, K64, K64 } };
        const uint32_t n = sizeof in / sizeof in[0];
        OK(big && wide);
        for (uint32_t i = 0; i < n; i++) CHECK(!bindOps(&in[i], 1));
        for (uint32_t i = n; i-- > 0;) { in[i].op = unmap; in[i].handle = 0; in[i].bo_offset = 0; CHECK(!bindOps(&in[i], 1)); }
        for (const uint64_t h : { big, wide }) CHECK(!call(AGPU_BO_CLOSE, &h, 1, nullptr, 0));
    }

    // as many bindings as one call takes, waiting for and signalling as many syncs: pages of the buffer come and go
    std::vector<agpu_vm_bind_op> op(nops + 1);
    for (uint32_t i = 0; i <= nops; i++)
        op[i] = { (uint32_t)(i & 1 ? AGPU_VM_BIND_OP_UNMAP : AGPU_VM_BIND_OP_MAP), 0, i & 1 ? 0 : hVid, 0, MAPS + (uint64_t)(i / 2) * 4096, 0, 4096 };
    OK(!bindOps(op.data(), nops, w.data(), nsync, s.data(), nsync));
    OK(!call(AGPU_SYNC_QUERY, nullptr, 0, hs.data(), nsync * 4, nullptr, 0, v.data(), nsync * 8) && v[0] == 2 && v[nsync - 1] == 2);
    if (strict) {
        CHECK(bindOps(op.data(), nops + 1) == (uint32_t)kIOReturnBadArgument);
        CHECK(bindOps(op.data(), 2, w.data(), MAXS + 1) == (uint32_t)kIOReturnBadArgument);
        CHECK(bindOps(op.data(), 2, w.data(), 1, s.data(), MAXS + 1) == (uint32_t)kIOReturnBadArgument);
        s[1].handle = 9999;     // a bad signal after good waits: refused, nothing kept
        CHECK(bindOps(op.data(), 2, w.data(), MAXS, s.data(), 2) == (uint32_t)kIOReturnBadArgument);
        s[1].handle = hs[1];
    }
    // the middle page of a binding goes: both sides still reach the buffer
    agpu_vm_bind_op keep[] = { { AGPU_VM_BIND_OP_MAP, 0, hSys, 0, VA, 0, 1 << 20 }, { AGPU_VM_BIND_OP_MAP, 0, hVid, 0, MAPS, 0, 3 * 4096 },
                               { AGPU_VM_BIND_OP_UNMAP, 0, 0, 0, MAPS + 4096, 0, 4096 } };
    OK(!bindOps(keep, 3));

    // a channel: as many pushes, waits and signals as one EXEC takes
    if (strict) {
        // one page a call: a call holds the connection's lock from its first operation to its last
        slowRm = true;
        CHECK(!pthread_create(&th, nullptr, channels, nullptr));
        for (uint32_t i = 0; !channelsDone && !fails; i++) {
            uint64_t va = 2ull * MAPS + (uint64_t)(i % 8) * 8192;
            agpu_vm_bind_op o = { (uint32_t)(i & 8 ? AGPU_VM_BIND_OP_UNMAP : AGPU_VM_BIND_OP_MAP), 0, i & 8 ? 0 : hVid, 0, va, 0, 4096 };
            CHECK(!bindOps(&o, 1));
            usleep(10);
        }
        pthread_join(th, nullptr);
        slowRm = false;
    }
    int32_t ch;
    rc = chanNew(&ch);
    OK(!rc);
    if (!rc && sys) {
        const uint32_t npush = strict ? PUSHES : 3;
        std::vector<agpu_exec_push> p(npush + 1);
        for (uint32_t i = 0; i <= npush; i++) {     // push i writes i + 1 to its own word, the last two to what is left of MAPS
            uint64_t to = i == npush - 1 ? MAPS + 8192 : i == npush - 2 ? MAPS : VA + 0x80000 + i * 4;
            uint32_t d[6] = { 1u << 29 | 5u << 16 | 0x5c >> 2, (uint32_t)to, 0, i + 1, 0, 1 | 1u << 20 };
            memcpy(sys + i * 8, d, sizeof d);
            p[i] = {}; p[i].va = VA + i * 32; p[i].va_len = 24;
        }
        for (uint32_t i = 0; i < nsync; i++) { w[i].timeline_value = 2; s[i].timeline_value = 3; pt[i].value = 3; }
        model_hang = hang;
        rc = execN((uint32_t)ch, p.data(), npush, w.data(), nsync, s.data(), nsync);
        OK(!rc);
        if (!rc) rc = waitPoints(pt.data(), nsync, hang ? 1000000000 : 5000000000ull);
        if (hang) CHECK(rc == (uint32_t)kIOReturnTimeout && model_dumps == 1);     // what is known of the stuck channel is in the log
        else OK(!rc && sys[0x20000] == 1 && sys[0x20000 + npush - 3] == npush - 2);
        if (strict && !hang) {
            // what the last two wrote is in video memory, on either side of the hole: the copy engine brings it back
            agpu_exec_push back[2];
            for (uint32_t k = 0; k < 2; k++) {
                uint32_t d[11] = { 1u << 29 | 8u << 16 | 4u << 13 | 0x400 >> 2, 0, MAPS + k * 8192, 0, VA + 0xc0000 + k * 8192, 4096, 4096, 4096, 1,
                                   1u << 29 | 1u << 16 | 4u << 13 | 0x300 >> 2, 2 | 1u << 2 | 1u << 7 | 1u << 8 };
                memcpy(sys + 0x24000 + k * 16, d, sizeof d);
                back[k] = { VA + 0x90000 + k * 64, sizeof d, 0 };
            }
            agpu_sync one = { AGPU_SYNC_TIMELINE, hs[1], 4 };
            agpu_sync_point done = { hs[1], 0, 4 };
            CHECK(!execN((uint32_t)ch, back, 2, nullptr, 0, &one, 1) && !waitPoints(&done, 1, 5000000000ull));
            CHECK(sys[0x30000] == npush - 1 && sys[0x30000 + 2048] == npush);
            CHECK(execN((uint32_t)ch, p.data(), PUSHES + 1, nullptr, 0, nullptr, 0) == (uint32_t)kIOReturnBadArgument);
            CHECK(execN((uint32_t)ch, p.data(), 1, w.data(), MAXS + 1, nullptr, 0) == (uint32_t)kIOReturnBadArgument);
        }
        // around the ring and the kernel's push slots several times, not waiting in between
        for (uint32_t i = 0; !hang && i < rings; i++) {
            agpu_sync one = { AGPU_SYNC_TIMELINE, hs[0], 4 + i };
            rc = execN((uint32_t)ch, p.data(), 1, nullptr, 0, &one, 1);
            OK(!rc);
            if (rc) break;
        }
        agpu_sync_point end = { hs[0], 0, 3 + rings };
        if (!hang && !rc) OK(!waitPoints(&end, 1, 5000000000ull));
    }
    // a buffer closed while bound goes with its last binding
    uint64_t h = hVid;
    if (hVid) OK(!call(AGPU_BO_CLOSE, &h, 1, nullptr, 0));
    agpu_vm_bind_op rest = { AGPU_VM_BIND_OP_UNMAP, 0, 0, 0, MAPS, 0, 4096 };
    OK(!bindOps(&rest, 1));
    // close with a channel, bindings and buffers alive and another thread asleep in a call
    if (strict) { waiting = !pthread_create(&th, nullptr, waitForever, &waiter); usleep(20000); }
    CHECK(!IOServiceClose(C));
    if (waiting) { pthread_join(th, nullptr); CHECK(waiter == (uint32_t)kIOReturnNotAttached); }
    CHECK(model_dumps == hang);         // once, and never for a channel that works
    model_hang = 0;
}

static bool within(bool (*ok)(void)) { for (int i = 0; i < 2000; i++) { if (ok()) return true; usleep(1000); } return false; }
static bool clean(void) { model_enter(); bool c = model_clean(); model_leave(); return c && !allocs; }
// What the CPU can map (no AGPU_FEATURE_VRAM_MAP): system memory, which stays the program's own for as long as it maps it,
// after BO_CLOSE, after the last binding and after the connection is closed. Video memory never, however it is asked for.
static void mappings(int)
{
    agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    unsigned first, second;
    uint32_t *a, *b, hA, hB, words = (1 << 20) / 4;
    uint64_t h, at = 0, len = 0, v = 1, p = AGPU_PARAM_VRAM_BAR_SIZE;
    CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &first)); CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &second));
    C = second; CHECK(!call(AGPU_VM_INIT, nullptr, 0, &vi, sizeof vi));
    C = first; CHECK(!call(AGPU_VM_INIT, nullptr, 0, &vi, sizeof vi));

    // the card says so in every place a program may look
    agpu_device_info di;
    CHECK(!call(AGPU_GETPARAM, &p, 1, nullptr, 0, &v, 1) && v == 0);
    p = AGPU_PARAM_FEATURES; CHECK(!call(AGPU_GETPARAM, &p, 1, nullptr, 0, &v, 1) && !(v & AGPU_FEATURE_VRAM_MAP) && v & AGPU_FEATURE_EXEC);
    CHECK(!call(AGPU_DEVICE_INFO, nullptr, 0, nullptr, 0, nullptr, 0, &di, sizeof di) && di.vram_bar_size == 0 && di.vram_size);
    // asked for outright: refused. With system memory allowed: that. Not asked for: video memory with no number to map it by
    agpu_bo_new n = {}; agpu_bo_info i = {};
    int before = model_memories();
    n.info.size = 1 << 20; n.info.domain = AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_MAPPABLE;
    CHECK(call(AGPU_BO_NEW, nullptr, 0, &n, sizeof n, nullptr, 0, &n, sizeof n) == (uint32_t)kIOReturnUnsupported && model_memories() == before);
    n.info.domain |= AGPU_BO_DOMAIN_GART;
    CHECK(!call(AGPU_BO_NEW, nullptr, 0, &n, sizeof n, nullptr, 0, &n, sizeof n) && (n.info.domain & 6) == AGPU_BO_DOMAIN_GART && n.info.map_handle);
    CHECK(!IOConnectMapMemory64(first, (uint32_t)n.info.map_handle, 1, &at, &len, 1) && len == 1 << 20);
    h = n.info.handle; CHECK(!IOConnectUnmapMemory64(first, (uint32_t)h, 1, at) && !call(AGPU_BO_CLOSE, &h, 1, nullptr, 0));
    for (uint32_t d : { (uint32_t)AGPU_BO_DOMAIN_VRAM, AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_GART }) {
        n = {}; n.info.size = 1 << 20; n.info.domain = d; n.info.map_handle = 77;
        CHECK(!call(AGPU_BO_NEW, nullptr, 0, &n, sizeof n, nullptr, 0, &n, sizeof n) && (n.info.domain & 6) == AGPU_BO_DOMAIN_VRAM && !n.info.map_handle);
        h = n.info.handle;
        CHECK(!call(AGPU_BO_INFO, &h, 1, nullptr, 0, nullptr, 0, &i, sizeof i) && i.size == 1 << 20 && !i.map_handle);
        CHECK(IOConnectMapMemory64(first, (uint32_t)h, 1, &at, &len, 1) == (int)kIOReturnUnsupported);
        CHECK(!call(AGPU_BO_CLOSE, &h, 1, nullptr, 0));
        CHECK(IOConnectMapMemory64(first, (uint32_t)h, 1, &at, &len, 1) == (int)kIOReturnNotFound);
    }
    CHECK(IOConnectMapMemory64(first, 0, 1, &at, &len, 1) && model_memories() == before);

    // another program that fills new buffers of its own: none may show through a mapping of an old one
    auto others = [&](uint32_t *old, uint32_t value) {
        C = second;
        for (uint32_t k = 0; k < 6; k++) {
            uint32_t *q, hN = boNew(AGPU_BO_DOMAIN_GART, 1 << 20, &q);
            CHECK(hN && q && q != old);
            if (q) for (uint32_t k = 0; k < words; k += 1024) { CHECK(!q[k]); q[k] = 0xbad; }
            h = hN; CHECK(!IOConnectUnmapMemory64(C, hN, 1, (uint64_t)q) && !call(AGPU_BO_CLOSE, &h, 1, nullptr, 0));
        }
        C = first;
        CHECK(old[0] == value && old[words - 1024] == value);
    };
    auto fill = [&](uint32_t *q, uint32_t value) { for (uint32_t k = 0; k < words; k += 1024) q[k] = value; };
    hA = boNew(AGPU_BO_DOMAIN_GART, 1 << 20, &a); hB = boNew(AGPU_BO_DOMAIN_GART, 1 << 20, &b);
    CHECK(a && b); if (!a || !b) return;
    fill(a, 1); fill(b, 2);
    h = hA; CHECK(!call(AGPU_BO_CLOSE, &h, 1, nullptr, 0));
    others(a, 1);
    CHECK(IOConnectMapMemory64(C, hA, 1, &at, &len, 1) == (int)kIOReturnNotFound);      // no handle, no new mapping
    agpu_vm_bind_op on = { AGPU_VM_BIND_OP_MAP, 0, hB, 0, VA, 0, 1 << 20 }, off = { AGPU_VM_BIND_OP_UNMAP, 0, 0, 0, VA, 0, 1 << 20 };
    h = hB; CHECK(!bindOps(&on, 1) && !call(AGPU_BO_CLOSE, &h, 1, nullptr, 0) && !bindOps(&off, 1) && model_memories() == before);
    others(b, 2); others(a, 1);
    closeOnly(first);
    others(a, 1); others(b, 2);
    dropPort(first);
    CHECK(!IOServiceClose(second));
}

// two programs ask for the classes at once: each gets all of them
static void *classes(void *c)
{
    uint64_t all = 0x7f;
    for (int i = 0; i < 300 && !fails; i++) {
        uint32_t k[16] = {};
        size_t l = sizeof k;
        CHECK(!IOConnectCallMethod((unsigned)(uintptr_t)c, AGPU_CLASS_LIST, &all, 1, nullptr, 0, nullptr, nullptr, k, &l) && l == 5 * 4 && k[0] && k[4]);
    }
    return nullptr;
}
static void twoAsk(int)
{
    unsigned c[4];
    pthread_t t[4];
    for (auto &x : c) CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &x));
    slowRm = true;
    for (int i = 0; i < 4; i++) CHECK(!pthread_create(&t[i], nullptr, classes, (void *)(uintptr_t)c[i]));
    for (auto &x : t) pthread_join(x, nullptr);
    slowRm = false;
    for (auto &x : c) CHECK(!IOServiceClose(x));
}

static void *gpuThread(void *) { for (;;) if (!model_gpu()) usleep(20); }
static void start(void)
{
    pthread_t t;
    clientcheck_rm_init();
    gpu.up = true;
    pthread_create(&t, nullptr, gpuThread, nullptr);
}
static int inChild(void (*fn)(int), int arg)
{
    fflush(stdout);
    pid_t p = fork();
    if (!p) { alarm(120); start(); fn(arg); CHECK(within(clean)); fflush(stdout); _exit(fails ? 1 : 0); }
    return (int)p;
}
static int result(int pid) { int st = 0; waitpid(pid, &st, 0); return st; }

static int32_t raceCh; static uint32_t raceRc = 0xffffffff;
static void *raceExec(void *) { agpu_sync w = { AGPU_SYNC_TIMELINE, 1, 1 }; raceRc = execN((uint32_t)raceCh, nullptr, 0, &w, 1, nullptr, 0); return nullptr; }
// a thread's EXEC waits for a sync object while another thread frees its channel
static void execAndFree(void)
{
    agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    uint64_t zero = 0, h = 0;
    pthread_t th;
    CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &C) && !call(AGPU_VM_INIT, nullptr, 0, &vi, sizeof vi) && !chanNew(&raceCh));
    CHECK(!call(AGPU_SYNC_CREATE, &zero, 1, nullptr, 0, &h, 1) && h == 1);
    pthread_create(&th, nullptr, raceExec, nullptr);
    usleep(100000);
    h = (uint64_t)raceCh;
    CHECK(!call(AGPU_CHANNEL_FREE, &h, 1, nullptr, 0));
    agpu_sync_point pt = { 1, 0, 1 };
    call(AGPU_SYNC_SIGNAL, nullptr, 0, &pt, sizeof pt);
    pthread_join(th, nullptr);
    CHECK(raceRc == (uint32_t)kIOReturnNoDevice);
    printf("race: EXEC came back with 0x%x\n", raceRc);
    IOServiceClose(C);
}
// The limits per process and in total: system memory (counted while a mapping keeps its pages, also after BO_CLOSE),
// video memory (with system memory where the buffer may go there instead) and channels; all of it gone after the last close.
static uint32_t boOf(unsigned c, uint32_t domain, uint64_t mib, uint32_t *h, uint32_t *got = nullptr)
{
    agpu_bo_new n = {};
    C = c; n.info.size = mib << 20; n.info.domain = domain;
    uint32_t rc = call(AGPU_BO_NEW, nullptr, 0, &n, sizeof n, nullptr, 0, &n, sizeof n);
    *h = rc ? 0 : n.info.handle;
    if (got) *got = n.info.domain & (AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_GART);
    return rc;
}
static uint32_t closeBo(unsigned c, uint32_t h) { uint64_t x = h; C = c; return call(AGPU_BO_CLOSE, &x, 1, nullptr, 0); }
static uint32_t chanOf(unsigned c, int32_t *ch) { C = c; return chanNew(ch); }
static void quotas(int)
{
    const uint32_t full = (uint32_t)kIOReturnNoResources, G = AGPU_BO_DOMAIN_GART, V = AGPU_BO_DOMAIN_VRAM;
    const char *names[] = { "nvc_lim_sys", "nvc_lim_sys_all", "nvc_lim_vram", "nvc_lim_vram_all", "nvc_lim_chan", "nvc_lim_chan_all" };
    const uint64_t values[] = { 4, 6, 4, 6, 2, 3 };
    for (int i = 0; i < 6; i++) bootArgs[i] = { names[i], values[i] };
    agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    unsigned a = 0, a2 = 0, b = 0;
    uint32_t h[8], got = 0;
    int32_t ch[4];
    uint64_t at = 0, len = 0;
    openTask = 2; CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &a) && !IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &a2));
    openTask = 3; CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &b));
    for (unsigned c : { a, a2, b }) { C = c; CHECK(!call(AGPU_VM_INIT, nullptr, 0, &vi, sizeof vi)); }
    CHECK(limOne[kSys] == 4 << 20 && limAll[kChan] == 3);

    // system memory: two connections of one process share its 4 MiB, the other process gets what is left of the 6
    CHECK(!boOf(a, G, 3, &h[0]) && !boOf(a2, G, 1, &h[1]));
    CHECK(boOf(a, G, 1, &h[2]) == full && boOf(a2, G, 1, &h[2]) == full);
    CHECK(!boOf(b, G, 2, &h[3]) && boOf(b, G, 1, &h[4]) == full);
    // closed but still mapped: its pages still count, until the mapping goes
    CHECK(!IOConnectMapMemory64(a, h[0], 1, &at, &len, 1) && !closeBo(a, h[0]));
    CHECK(boOf(b, G, 1, &h[4]) == full);
    dropPort(a);            // the program unmaps it (IOKit finds the mapping without a handle)
    CHECK(!boOf(b, G, 1, &h[4]) && useAll[kSys] == 4 << 20);
    CHECK(!closeBo(b, h[3]) && !closeBo(b, h[4]) && !closeBo(a2, h[1]) && useAll[kSys] == 0);

    // video memory: per process, in total, and system memory where the buffer may also go there
    CHECK(!boOf(a, V, 4, &h[0]) && boOf(a2, V, 1, &h[1]) == full);
    CHECK(!boOf(a2, V | G, 1, &h[1], &got) && got == G);
    CHECK(!boOf(b, V, 2, &h[2]) && boOf(b, V, 1, &h[3]) == full);
    CHECK(useAll[kVram] == 6 << 20 && useAll[kSys] == 1 << 20);
    CHECK(!closeBo(a, h[0]) && !boOf(b, V, 1, &h[3]) && !closeBo(b, h[3]) && !closeBo(b, h[2]) && !closeBo(a2, h[1]));

    // channels: 2 a process, 3 in all; a freed one is back
    CHECK(!chanOf(a, &ch[0]) && !chanOf(a2, &ch[1]) && chanOf(a, &ch[2]) == full);
    CHECK(!chanOf(b, &ch[2]) && chanOf(b, &ch[3]) == full);
    uint64_t x = (uint64_t)ch[1]; C = a2; CHECK(!call(AGPU_CHANNEL_FREE, &x, 1, nullptr, 0));
    CHECK(!chanOf(b, &ch[3]) && useAll[kChan] == 3);

    // closing with all of it in use gives every bit back, and the processes are forgotten
    CHECK(!boOf(a, G, 2, &h[0]) && !boOf(b, V, 2, &h[1]));
    CHECK(!IOConnectMapMemory64(a, h[0], 1, &at, &len, 1));
    for (unsigned c : { a2, b }) CHECK(!IOServiceClose(c));
    closeOnly(a);
    CHECK(useAll[kSys] == 2 << 20 && useAll[kChan] == 0 && useAll[kVram] == 0 && uses && !uses->conns);
    dropPort(a);
    openTask = 4; CHECK(!IOServiceOpen(5, 1, AGPU_CLIENT_TYPE, &a) && !IOServiceClose(a));     // the next one sweeps
    CHECK(!useAll[kSys] && !uses && !orphans);
    printf("quotas: ok\n");
}

int main(int argc, char **argv)
{
    struct sigaction sa = {};
    sa.sa_sigaction = overflow; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, nullptr); sigaction(SIGBUS, &sa, nullptr);
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    const char *family = getenv("FAMILY");         // turing: a family whose channels have run only here
    model_turing = family && !strcmp(family, "turing");

    if (argc > 1 && !strcmp(argv[1], "quotas")) return result(inChild(quotas, 0)) ? 1 : 0;
    if (argc > 1 && !strcmp(argv[1], "race")) return result(inChild([](int) { execAndFree(); }, 0)) ? 1 : 0;
    if (argc > 2) return result(inChild([](int op) { model_fail_op = op; limits(false, false); }, atoi(argv[2]))) ? 1 : 0;

    // each part in a process of its own, side by side: what it prints is whole lines
    int *shared = (int *)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0), bad = 0, n = 0;
    static int *sh;
    sh = shared;
    // the smoke test alone, for one engine, with or without the card refusing a method: SMOKE="args" REFUSE=method
    if (const char *args = getenv("SMOKE")) {
        static char line[256], *av[16] = { (char *)"agpu-smoke" };
        static int ac = 1;
        snprintf(line, sizeof line, "%s", args);
        for (char *w = strtok(line, " "); w && ac < 16; w = strtok(nullptr, " ")) av[ac++] = w;
        model_refuse = getenv("REFUSE") ? (int)strtol(getenv("REFUSE"), nullptr, 0) : 0;
        return result(inChild([](int) { smoke_main(ac, av); }, 0)) ? 1 : 0;
    }
    int smoke = inChild([](int) {
        char a0[] = "agpu-smoke", a1[] = "--fault", a2[] = "--engines", *av[] = { a0, a1, a2, nullptr };
        smoke_main(3, av);
        CHECK(model_interrupts > 200);
        sh[1] = smokeSteps; sh[2] = (int)least.load();
    }, 0);
    int lim = inChild([](int) { limits(true, false); sh[3] = (int)least.load(); }, 0);
    int hang = inChild([](int) { limits(true, true); }, 0);
    int maps_ = inChild(mappings, 0);
    int ask = inChild(twoAsk, 0);
    int probe = inChild([](int) { limits(false, false); sh[0] = model_ops; }, 0);
    int race = inChild([](int) { execAndFree(); }, 0);
    int quota = inChild(quotas, 0);
    if (result(smoke)) { printf("clientcheck: the smoke test part failed\n"); bad++; }
    if (result(lim)) { printf("clientcheck: the limits part failed\n"); bad++; }
    if (result(hang)) { printf("clientcheck: the hung GPU part failed\n"); bad++; }
    if (result(maps_)) { printf("clientcheck: the mappings part failed\n"); bad++; }
    if (result(ask)) { printf("clientcheck: the class list part failed\n"); bad++; }
    if (result(probe)) { printf("clientcheck: the short run failed\n"); bad++; }
    if (result(race)) { printf("clientcheck: the EXEC and CHANNEL_FREE race part failed\n"); bad++; }
    if (result(quota)) { printf("clientcheck: the limits per process and in total part failed\n"); bad++; }
    // RM refuses its first call, its second, ...: nothing may break or be left over
    if (!bad) for (n = 1; n <= shared[0]; n += 8) {
        int pid[8];
        for (int k = 0; k < 8; k++) pid[k] = inChild([](int op) { model_fail_op = op; limits(false, false); }, n + k);
        for (int k = 0; k < 8; k++) if (result(pid[k])) { printf("clientcheck: failed with RM call %d refused\n", n + k); bad++; }
    }
    if (bad) return 1;
    printf("clientcheck: ok (%s, %d smoke test steps, %d refused RM calls, at least %d bytes of stack left for RM)\n", model_turing ? "Turing" : "GB20x", shared[1], shared[0],
           shared[2] < shared[3] ? shared[2] : shared[3]);
    return 0;
}
