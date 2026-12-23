/*
 * agpu-smoke: exercises the GPU user client of src/uapi/AnathemaGPU.h on a running driver, step by step, and says
 * which step failed. A failed step does not end the run: what depends on it is listed as skipped, the rest still runs.
 * The CPU never maps video memory: the driver must refuse that, and the test says so if it does not. For a macOS
 * guest or PC with NVClean (or AnathemaNouveau) up; run as root. Built without Apple's SDK by build_smoke.sh (the IOKit and CoreFoundation calls it needs are declared here from their documentation).
 *
 *   agpu-smoke [--sync] [--engines | --engine NAME] [--limits] [--speed] [--fault] [--race] [--ranges] [--console] [--log FILE]
 *     --sync   only parameters and sync objects (all that works under nvc_mock=1); with --engines also that a second program starts
 *     --engines  also compute, 3D and tiled copies, a full ring, two channels, a second program (this one again, with
 *              --worker), and whether new video memory shows what was in it before
 *     --engine NAME  one of those only: inline, compute, clear, tiled (2 steps), ring, channels, programs, memory (2 steps)
 *     --limits  the limits the driver worked out, from the kernel's message buffer (root), against the card's memory; then video memory, system
 *              memory, channels and connections taken up to them: one more must be refused, and work again once something is given back
 *     --speed  copies between system and video memory and 3D clears for a while each, with the speed as it goes: a card that is slow
 *              only at first was saving power. Takes 20 s
 *     --log FILE  every line also there, on the drive before the next thing happens
 *     --race   last but the fault: channels, buffers and sync objects freed by one thread while others use them, half a second each.
 *              A driver that gets this wrong uses freed memory in the kernel: run it where a panic does no harm
 *     --console  every line also to /dev/console (the serial port with serial=3): a panic takes this program's own output along
 *     --fault  last, a push that copies from an address nothing is mapped at: the channel must die, the rest not
 *
 * Exit status: 0 all passed, 1 a step failed, 2 no device or it could not be opened.
 * MIT licence, like the rest of Anathema.
 */
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../src/uapi/AnathemaGPU.h"
#include "agpu-shader.h"

/* IOKit and CoreFoundation, the parts used */
typedef mach_port_t io_object_t;
typedef const void *CFTypeRef;
extern void *IOServiceMatching(const char *name);
extern io_object_t IOServiceGetMatchingService(mach_port_t mainPort, void *matching);    /* takes the dictionary */
extern kern_return_t IOServiceOpen(io_object_t service, mach_port_t task, uint32_t type, io_object_t *connect);
extern kern_return_t IOServiceClose(io_object_t connect);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOConnectCallMethod(mach_port_t connect, uint32_t selector, const uint64_t *in, uint32_t inCnt,
                                         const void *inStruct, size_t inStructCnt, uint64_t *out, uint32_t *outCnt,
                                         void *outStruct, size_t *outStructCnt);
extern kern_return_t IOConnectMapMemory64(io_object_t connect, uint32_t type, mach_port_t task, uint64_t *address,
                                          uint64_t *size, uint32_t options);
extern kern_return_t IOConnectUnmapMemory64(io_object_t connect, uint32_t type, mach_port_t task, uint64_t address);
extern CFTypeRef IORegistryEntryCreateCFProperty(io_object_t entry, CFTypeRef key, CFTypeRef alloc, uint32_t options);
extern CFTypeRef CFStringCreateWithCString(CFTypeRef alloc, const char *s, uint32_t encoding);
extern unsigned char CFNumberGetValue(CFTypeRef number, long type, void *value);
extern void CFRelease(CFTypeRef cf);
/* <sys/sysctl.h>, <mach/mach_vm.h> */
extern int fsync(int fd);
extern int proc_kmsgbuf(void *buffer, uint32_t size);           /* <libproc.h>: what dmesg shows */
extern int sysctlbyname(const char *name, void *old, size_t *oldLen, void *new_, size_t newLen);
extern kern_return_t mach_vm_remap(mach_port_t task, uint64_t *address, uint64_t size, uint64_t mask, int flags, mach_port_t from,
                                   uint64_t fromAddress, int copy, int *cur, int *max, unsigned inherit);
extern kern_return_t mach_vm_deallocate(mach_port_t task, uint64_t address, uint64_t size);
#define kCFStringEncodingUTF8 0x08000100u
#define kCFNumberSInt32Type 3
#define kIOMapAnywhere 1u

#define R_NODEVICE   0xe00002c0u
#define R_BADARG     0xe00002c2u
#define R_EXCLUSIVE  0xe00002c5u
#define R_UNSUPPORTED 0xe00002c7u
#define R_TIMEOUT    0xe00002d6u
#define R_NOTREADY   0xe00002d8u
#define R_NORESOURCES 0xe00002beu
#define R_NOTFOUND   0xe00002f0u

/* one a connection: host tests run the second program as a thread */
#ifdef SMOKE_THREADS
#define OWN __thread
#else
#define OWN
#endif
static OWN io_object_t C;
static OWN int quiet;
static int failed, passed, skipped;
#define US(t) ((t) / 1000)      /* mach_absolute_time counts nanoseconds on x86_64 */

static int console = -1, logFile = -1;
/* one line, out before the next thing happens: a hang or a panic must not take it along */
static void say(const char *fmt, ...)
{
    char l[352];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(l, sizeof l - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof l - 2) n = (int)sizeof l - 2;
    printf("%s\n", l);
    fflush(stdout);
    l[n] = '\n';
    if (console >= 0 && write(console, l, (size_t)n + 1) < 0) console = -1;
    if (logFile >= 0 && (write(logFile, l, (size_t)n + 1) < 0 || fsync(logFile))) logFile = -1;
}

static int step(int ok, const char *name, const char *fmt, ...)
{
    char d[256] = "";
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d, sizeof d, fmt, ap);
    va_end(ap);
    say("%s %-22s %s", ok ? "ok  " : "FAIL", name, d);
    if (ok) passed++; else failed++;
    return ok;
}

static void skip(const char *name, const char *why) { say("skip %-22s %s", name, why); skipped++; }

/* before a call that makes the driver or the GPU do something new: the first few of each kind */
static void asking(uint32_t sel)
{
    static const struct { uint32_t sel; const char *name; } names[] = {
        { AGPU_DEVICE_INFO, "DEVICE_INFO" }, { AGPU_CLASS_LIST, "CLASS_LIST" }, { AGPU_VM_INIT, "VM_INIT" }, { AGPU_VM_BIND, "VM_BIND" },
        { AGPU_BO_NEW, "BO_NEW" }, { AGPU_BO_CLOSE, "BO_CLOSE" }, { AGPU_CHANNEL_ALLOC, "CHANNEL_ALLOC" },
        { AGPU_CHANNEL_FREE, "CHANNEL_FREE" }, { AGPU_EXEC, "EXEC" },
    };
    static int n[sizeof names / sizeof names[0]];
    unsigned i;
    if (quiet) return;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i].sel == sel && n[i]++ < 10) say("     -> %s %d", names[i].name, n[i]);
}

static uint32_t call(uint32_t sel, const uint64_t *in, uint32_t nin, const void *si, size_t sil, uint64_t *out, uint32_t nout,
                     void *so, size_t sol)
{
    size_t l = sol;
    uint32_t n = nout;
    asking(sel);
    return (uint32_t)IOConnectCallMethod(C, sel, in, nin, si, sil, out, out ? &n : 0, so, so ? &l : 0);
}
static uint32_t in1(uint32_t sel, uint64_t a) { return call(sel, &a, 1, 0, 0, 0, 0, 0, 0); }
static uint32_t st(uint32_t sel, const void *s, size_t l) { return call(sel, 0, 0, s, l, 0, 0, 0, 0); }
static uint64_t param(uint32_t p, uint32_t *rc) { uint64_t a = p, v = 0; uint32_t r = call(AGPU_GETPARAM, &a, 1, 0, 0, &v, 1, 0, 0); if (rc) *rc = r; return v; }

/* ---- sync objects ---------------------------------------------------------------------------------------------------- */
static uint32_t syncNew(uint64_t v) { uint64_t h = 0; return call(AGPU_SYNC_CREATE, &v, 1, 0, 0, &h, 1, 0, 0) ? 0 : (uint32_t)h; }
static uint32_t syncSignal(uint32_t h, uint64_t v) { struct agpu_sync_point p = { h, 0, v }; return st(AGPU_SYNC_SIGNAL, &p, sizeof p); }
static uint64_t syncValue(uint32_t h) { uint64_t v = ~0ull; call(AGPU_SYNC_QUERY, 0, 0, &h, 4, 0, 0, &v, 8); return v; }
static uint32_t syncWait(uint32_t h, uint64_t v, uint64_t ns, uint32_t flags)
{
    struct { struct agpu_sync_wait w; struct agpu_sync_point p; } a = { { ns, flags, 1 }, { h, 0, v } };
    uint64_t i;
    return call(AGPU_SYNC_WAIT, 0, 0, &a, sizeof a, &i, 1, 0, 0);
}
struct later { uint32_t h; uint64_t v; uint32_t us; uint64_t at; io_object_t c; };
static void *signalLater(void *p) { struct later *l = p; C = l->c; usleep(l->us); l->at = mach_absolute_time(); syncSignal(l->h, l->v); return 0; }

/* One thread sleeps in a wait; meanwhile another asks for a mapping, signals, or closes the connection. None of that may have to
 * wait for the sleeper: with IOKit's own lock around the calls (IOUserClientDefaultLocking) the map stood until the wait was over,
 * and the signal behind the map. Every wait here ends by itself after 3 s, so a driver that gets it wrong fails and does not hang. */
static io_object_t service(int *abi, int talk);
struct sleeper { io_object_t c; uint32_t h, rc; };
static void *sleepOn(void *p)
{
    struct sleeper *s = p;
    struct { struct agpu_sync_wait w; struct agpu_sync_point p; } a = { { 3000000000ull, 0, 1 }, { s->h, 0, 1 } };
    uint64_t i;
    uint32_t n = 1;
    s->rc = (uint32_t)IOConnectCallMethod(s->c, AGPU_SYNC_WAIT, 0, 0, &a, sizeof a, &i, &n, 0, 0);
    return 0;
}
static void whileAsleep(void)
{
    struct sleeper s = { C, syncNew(0), 0 };
    const io_object_t mine = C;
    io_object_t svc;
    uint64_t t0, t1, t2, at = 0, len = 0;
    int abi = 0;
    pthread_t th;
    uint32_t r;
    pthread_create(&th, 0, sleepOn, &s);
    usleep(50000);
    t0 = mach_absolute_time();
    r = (uint32_t)IOConnectMapMemory64(C, 0x7fffffff, mach_task_self(), &at, &len, kIOMapAnywhere);       /* no such buffer: only the way there counts */
    t1 = mach_absolute_time();
    syncSignal(s.h, 1);
    t2 = mach_absolute_time();
    pthread_join(th, 0);
    step(r && !s.rc && US(t1 - t0) < 1000000 && US(t2 - t1) < 1000000, "map while one waits", "the map 0x%x after %llu us, the signal %llu us, the wait 0x%x",
         r, (unsigned long long)US(t1 - t0), (unsigned long long)US(t2 - t1), s.rc);
    in1(AGPU_SYNC_DESTROY, s.h);
    if (!(svc = service(&abi, 0))) { step(0, "close while one waits", "no service"); return; }
    r = (uint32_t)IOServiceOpen(svc, mach_task_self(), AGPU_CLIENT_TYPE, &s.c);
    IOObjectRelease(svc);
    if (r) { step(0, "close while one waits", "IOServiceOpen: 0x%x", r); return; }
    C = s.c; s.h = syncNew(0); C = mine;        /* no other thread runs here */
    pthread_create(&th, 0, sleepOn, &s);
    usleep(50000);
    t0 = mach_absolute_time();
    r = (uint32_t)IOServiceClose(s.c);
    t1 = mach_absolute_time();
    pthread_join(th, 0);
    step(!r && s.rc && s.rc != R_TIMEOUT && US(t1 - t0) < 1000000, "close while one waits", "0x%x after %llu us, the wait 0x%x", r,
         (unsigned long long)US(t1 - t0), s.rc);
}

static void syncs(void)
{
    uint32_t a = syncNew(5), b = syncNew(0), r, r2;
    uint64_t t, v = 0;
    struct later l = { b, 7, 20000, 0, C };
    pthread_t th;
    struct agpu_token tok;
    uint64_t h = a, imp = 0;
    if (!step(a && b, "sync create", "handles %u %u", a, b)) return;
    r = syncSignal(a, 9); syncSignal(a, 3);
    step(!r && syncValue(a) == 9, "sync signal", "value %llu (only goes up: want 9)", (unsigned long long)syncValue(a));
    t = mach_absolute_time(); r = syncWait(b, 1, 10000000, 0); t = mach_absolute_time() - t;
    step(r == R_TIMEOUT && t > 9000000, "sync timeout", "0x%x after %llu us (asked 10000)", r, (unsigned long long)US(t));
    pthread_create(&th, 0, signalLater, &l);
    r = syncWait(b, 7, 2000000000, AGPU_SYNC_WAIT_ALL); t = mach_absolute_time();
    pthread_join(th, 0);
    step(!r && t >= l.at, "sync wake", "0x%x, woken %lld us after the signal", r, (long long)US((int64_t)(t - l.at)));
    r = call(AGPU_SYNC_EXPORT, &h, 1, 0, 0, 0, 0, &tok, sizeof tok);
    r2 = call(AGPU_SYNC_IMPORT, 0, 0, &tok, sizeof tok, &imp, 1, 0, 0);
    if (!r && !r2) { syncSignal((uint32_t)imp, 20); v = syncValue(a); }
    step(!r && !r2 && v == 20, "sync export/import", "0x%x 0x%x, a signal on the import shows as %llu", r, r2, (unsigned long long)v);
    {
        struct agpu_sync_transfer x = { a, b, 20, 30, 0, 0 };
        r = st(AGPU_SYNC_TRANSFER, &x, sizeof x);
        step(!r && syncValue(b) == 30, "sync transfer", "0x%x value %llu", r, (unsigned long long)syncValue(b));
    }
    if (imp) in1(AGPU_SYNC_DESTROY, imp);
    in1(AGPU_SYNC_DESTROY, a);
    r = in1(AGPU_SYNC_DESTROY, b); r2 = in1(AGPU_SYNC_DESTROY, b);
    step(!r && r2 == R_NOTFOUND, "sync destroy", "0x%x, again 0x%x", r, r2);
}

#define SEC 1000000000ull
#define SZ (1u << 20)
/* ---- memory ------------------------------------------------------------------------------------------------------------ */
struct bo { struct agpu_bo_info i; volatile uint32_t *cpu; uint64_t len; uint32_t mapRc; };
/* the BO_NEW result; the CPU mapping's is in mapRc (IOKit may report any failure of it as a bad argument) */
static uint32_t boNew(struct bo *b, uint32_t domain, uint64_t size)
{
    struct agpu_bo_new n;
    uint32_t r;
    uint64_t at = 0;
    memset(&n, 0, sizeof n);
    memset(b, 0, sizeof *b);
    n.info.domain = domain == AGPU_BO_DOMAIN_VRAM ? domain : domain | AGPU_BO_DOMAIN_MAPPABLE;
    n.info.size = size;
    n.align = size > SZ ? 65536 : 0;
    if ((r = call(AGPU_BO_NEW, 0, 0, &n, sizeof n, 0, 0, &n, sizeof n))) return r;
    b->i = n.info;
    if (domain == AGPU_BO_DOMAIN_VRAM) return 0;        /* the CPU sees it through copies by the GPU */
    if (!quiet) say("     -> map buffer %u", n.info.handle);
    b->mapRc = (uint32_t)IOConnectMapMemory64(C, (uint32_t)n.info.map_handle, mach_task_self(), &at, &b->len, kIOMapAnywhere);
    if (!b->mapRc && b->len >= size) b->cpu = (volatile uint32_t *)(uintptr_t)at;
    return 0;
}
static void unmap(const struct bo *b)
{
    if (b->cpu) IOConnectUnmapMemory64(C, (uint32_t)b->i.map_handle, mach_task_self(), (uint64_t)(uintptr_t)b->cpu);
}
static uint32_t bind(uint32_t op, uint32_t flags, uint32_t handle, uint64_t va, uint64_t off, uint64_t range)
{
    struct agpu_vm_bind_op o = { op, flags, handle, 0, va, off, range };
    struct agpu_vm_bind b = { 1, 0, 0, 0, 0, 0, (uint64_t)(uintptr_t)&o };
    return st(AGPU_VM_BIND, &b, sizeof b);
}
static uint32_t pattern(uint32_t i, uint32_t seed) { return (i * 2654435761u) ^ seed; }
static uint32_t wrong(const struct bo *b, uint64_t bytes, uint32_t seed)
{
    uint32_t i, n = 0;
    for (i = 0; i < bytes / 4; i++) n += b->cpu[i] != pattern(i, seed);
    return n;
}
static void fill(const struct bo *b, uint64_t bytes, uint32_t seed)
{
    uint32_t i;
    for (i = 0; i < bytes / 4; i++) b->cpu[i] = pattern(i, seed);
    __asm__ volatile("mfence" ::: "memory");
}

/* ---- pushes: incrementing methods on a subchannel ------------------------------------------------------------------------ */
static OWN uint32_t P[64], pn;
static OWN struct bo pushBo;
#define PUSH_VA 0x10000000ull
#define SYS_VA  0x20000000ull
#define VID_VA  0x30000000ull
#define SPARSE_VA 0x40000000ull
#define HOLE_VA 0x7000000000ull
static OWN uint32_t pushAt;
static void m(uint32_t sub, uint32_t method, uint32_t n) { P[pn++] = 1u << 29 | n << 16 | sub << 13 | method >> 2; }
static void d(uint32_t v) { P[pn++] = v; }
/* host semaphore release of a 32-bit value (SEM_ADDR_LO 0x5c .. SEM_EXECUTE 0x6c: the same on c46f and ca6f) */
static void release(uint64_t va, uint32_t v) { m(0, 0x5c, 5); d((uint32_t)va); d((uint32_t)(va >> 32)); d(v); d(0); d(1 | 1u << 20); }
/* copy engine on subchannel 4, pitch to pitch, one line, virtual addresses (OFFSET_IN 0x400 .., LAUNCH_DMA 0x300) */
static void copy(uint64_t from, uint64_t to, uint32_t bytes)
{
    m(4, 0x400, 8); d((uint32_t)(from >> 32)); d((uint32_t)from); d((uint32_t)(to >> 32)); d((uint32_t)to);
    d(bytes); d(bytes); d(bytes); d(1);
    m(4, 0x300, 1); d(2 | 1u << 2 | 1u << 7 | 1u << 8);
}
static uint32_t exec(int32_t ch, uint32_t waitH, uint64_t waitV, uint32_t sigH, uint64_t sigV)
{
    struct agpu_exec_push p;
    struct agpu_sync w = { AGPU_SYNC_TIMELINE, waitH, waitV }, s = { AGPU_SYNC_TIMELINE, sigH, sigV };
    struct agpu_exec e;
    uint32_t i, at = pushAt;
    pushAt = (pushAt + 64) % (uint32_t)(pushBo.i.size / 4);         /* 1024 slots: never reused while in use here */
    for (i = 0; i < pn; i++) pushBo.cpu[at + i] = P[i];
    __asm__ volatile("mfence" ::: "memory");
    p.va = PUSH_VA + at * 4ull; p.va_len = pn * 4; p.flags = 0;
    pn = 0;
    e.channel = (uint32_t)ch; e.push_count = 1; e.wait_count = waitH ? 1 : 0; e.sig_count = sigH ? 1 : 0;
    e.wait_ptr = (uint64_t)(uintptr_t)&w; e.sig_ptr = (uint64_t)(uintptr_t)&s; e.push_ptr = (uint64_t)(uintptr_t)&p;
    return st(AGPU_EXEC, &e, sizeof e);
}

/* run what was built: signal the next point of s when it is done and wait for that, at most 2 s */
static OWN uint64_t point;
static uint32_t run(int32_t ch, uint32_t s, uint32_t *waited)
{
    uint32_t r = exec(ch, 0, 0, s, ++point);
    *waited = r ? r : syncWait(s, point, 2 * SEC, 0);
    return r;
}

/* without AGPU_FEATURE_VRAM_MAP a program gets no address of video memory, whichever way it asks */
static void directMap(const struct bo *vid, uint64_t window)
{
    struct agpu_bo_new n;
    uint64_t at = 0, len = 0, par;
    uint32_t r, r2 = R_UNSUPPORTED, rp;
    if (param(AGPU_PARAM_FEATURES, 0) & AGPU_FEATURE_VRAM_MAP) { skip("direct map refused", "this driver allows it"); return; }
    memset(&n, 0, sizeof n);
    n.info.domain = AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_MAPPABLE;
    n.info.size = SZ;
    r = call(AGPU_BO_NEW, 0, 0, &n, sizeof n, 0, 0, &n, sizeof n);
    if (!r) in1(AGPU_BO_CLOSE, n.info.handle);
    if (vid->i.handle) {
        r2 = (uint32_t)IOConnectMapMemory64(C, vid->i.handle, mach_task_self(), &at, &len, kIOMapAnywhere);
        if (!r2) IOConnectUnmapMemory64(C, vid->i.handle, mach_task_self(), at);
    }
    par = param(AGPU_PARAM_VRAM_BAR_SIZE, &rp);
    step(r == R_UNSUPPORTED && r2 && !vid->i.map_handle && !rp && !par && !window, "direct map refused", "BO_NEW 0x%x (want 0x%x), map 0x%x, "
         "map handle %llu, window %llu", r, R_UNSUPPORTED, r2, (unsigned long long)vid->i.map_handle, (unsigned long long)(par | window));
}

/* A buffer closed while mapped, and one whose mapping was copied (mach_vm_remap) before it was dropped and the buffer closed:
 * the memory stays this program's, new buffers must not show through */
static void leftover(void)
{
    struct bo old, nw[4];
    uint64_t twin;
    uint32_t r, r2, k, bad;
    int pass, cur, max;
    for (pass = 0; pass < 2; pass++) {
        const char *name = pass ? "copied mapping" : "closed while mapped";
        r = boNew(&old, AGPU_BO_DOMAIN_GART, SZ);
        if (r || !old.cpu) { step(0, name, "0x%x, map 0x%x", r, old.mapRc); continue; }
        fill(&old, SZ, 11 + (uint32_t)pass);
        if (pass) {
            twin = 0;
            r = (uint32_t)mach_vm_remap(mach_task_self(), &twin, SZ, 0, 1 /* anywhere */, mach_task_self(), (uint64_t)(uintptr_t)old.cpu, 0, &cur, &max, 2 /* none */);
            unmap(&old);
            if (r) { in1(AGPU_BO_CLOSE, old.i.handle); skip(name, "the system refuses the copy"); continue; }
            old.cpu = (volatile uint32_t *)(uintptr_t)twin;
        }
        r = in1(AGPU_BO_CLOSE, old.i.handle);
        for (k = 0, r2 = 0; k < 4; k++) {
            uint32_t e = boNew(&nw[k], AGPU_BO_DOMAIN_GART, SZ);
            if (e) r2 = e; else if (nw[k].cpu) fill(&nw[k], SZ, 20 + k);
        }
        bad = wrong(&old, SZ, 11 + (uint32_t)pass);
        for (k = 0; k < 4; k++) if (nw[k].i.handle) { unmap(&nw[k]); in1(AGPU_BO_CLOSE, nw[k].i.handle); }
        step(!r && !r2 && !bad, name, "0x%x 0x%x, wrong words %u", r, r2, bad);
        if (pass) mach_vm_deallocate(mach_task_self(), twin, SZ);
    }
}

static int cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }

static int doLimits, doSpeed;
static int32_t channel(uint32_t eng3d, uint32_t compute, uint32_t ce, uint32_t *rc)
{
    struct agpu_channel_alloc a;
    memset(&a, 0, sizeof a);
    a.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_GR;
    a.subchan[0].handle = 0; a.subchan[0].grclass = eng3d;
    a.subchan[1].handle = 1; a.subchan[1].grclass = compute;
    a.subchan[2].handle = 4; a.subchan[2].grclass = ce;
    a.nr_subchan = 3;
    *rc = call(AGPU_CHANNEL_ALLOC, 0, 0, &a, sizeof a, 0, 0, &a, sizeof a);
    return a.channel;
}
/* the newest of each kind: 3D xx97, compute xxc0, copy xxb5. Returns the error, n classes in all */
static uint32_t classes(uint32_t *k3d, uint32_t *kc, uint32_t *kce, uint32_t *n)
{
    uint32_t cls[256], r, i;
    size_t l = sizeof cls;
    uint64_t eng = 0x7f;
    asking(AGPU_CLASS_LIST);
    r = (uint32_t)IOConnectCallMethod(C, AGPU_CLASS_LIST, &eng, 1, 0, 0, 0, 0, cls, &l);
    *n = r ? 0 : (uint32_t)(l / 4);
    *k3d = *kc = *kce = 0;
    for (i = 0; i < *n; i++) {
        if ((cls[i] & 0xff) == 0x97 && cls[i] > *k3d) *k3d = cls[i];
        if ((cls[i] & 0xff) == 0xc0 && cls[i] > *kc) *kc = cls[i];
        if ((cls[i] & 0xff) == 0xb5 && cls[i] > *kce) *kce = cls[i];
    }
    return r;
}

/* ---- --engines: the engines beyond plain copies, more than one channel and more than one program ------------------------- */
#define SYS2    0x80000u                /* second half of the system memory buffer */
#define TILE_VA 0x50000000ull           /* one buffer twice: in blocks, and as it lies in memory */
#define RAW_VA  0x50800000ull
#define NEW_VA  0x60000000ull
#define M2      (2u << 20)
#define MARK    0x5ec2e75eu

/* compute engine, subchannel 1: the words of a pattern from the push itself (LINE_LENGTH_IN 0x180 .., LAUNCH_DMA 0x1b0, then the
 * data at LOAD_INLINE_DATA: "increment once") */
static void inlineWrite(uint64_t to, uint32_t n, uint32_t seed)
{
    uint32_t i;
    m(1, 0x180, 4); d(n * 4); d(1); d((uint32_t)(to >> 32)); d((uint32_t)to);
    P[pn++] = 5u << 29 | (n + 1) << 16 | 1u << 13 | 0x1b0 >> 2;
    d(1 | 1u << 4);
    for (i = 0; i < n; i++) d(pattern(i, seed));
}
/* shared and local memory windows where nothing is mapped, then the launch descriptor's address and the method that starts it
 * (up to Turing SEND_SIGNALING_PCAS_B: invalidate, schedule; then SEND_SIGNALING_PCAS2_B: invalidate, copy, schedule) */
static void dispatch(const struct agpu_shader *p, uint64_t qmd)
{
    m(1, 0x2a0, 2); d((uint32_t)(p->shared_window >> 32)); d((uint32_t)p->shared_window);
    m(1, 0x7b0, 2); d(0); d(0xff000000u);
    m(1, 0x298, 1); d(0);
    m(1, 0x2b4, 1); d((uint32_t)(qmd >> 8));
    m(1, p->start, 1); d(p->start_v);
}
/* 3D engine, subchannel 0: fill a rectangle of a target with one 32-bit integer a pixel (RU32), stored in lines */
static void clear(uint64_t at, uint32_t pitch, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t colour)
{
    m(0, 0x1558, 1); d(1);                                      /* SET_RENDER_ENABLE_C */
    m(0, 0x800, 9); d((uint32_t)(at >> 32)); d((uint32_t)at); d(pitch); d(h); d(0xe4); d(1u << 12); d(1); d(0); d(0);
    m(0, 0x19e0, 1); d(0);                                      /* no compression */
    m(0, 0x121c, 1); d(1); m(0, 0x1538, 1); d(0);               /* one colour target, no depth */
    m(0, 0xff4, 2); d(pitch / 4 << 16); d(h << 16);
    m(0, 0x15cc, 1); d(0);
    m(0, 0x10f8, 1); d(1u << 4);                                /* the clear rectangle counts */
    m(0, 0xd6c, 2); d(x1 << 16 | x0); d(y1 << 16 | y0);
    m(0, 0xd80, 4); d(colour); d(0); d(0); d(0);
    m(0, 0x19d0, 1); d(0x3c);
    m(0, 0x110, 1); d(0);                                       /* WAIT_FOR_IDLE */
}
/* copy engine between lines and blocks one GOB wide and two high */
static void copyTiled(uint64_t from, uint64_t to, uint32_t w, uint32_t h, int toTiled)
{
    m(4, 0x400, 8); d((uint32_t)(from >> 32)); d((uint32_t)from); d((uint32_t)(to >> 32)); d((uint32_t)to); d(w); d(w); d(w); d(h);
    m(4, toTiled ? 0x70c : 0x728, 5); d(1u << 4 | 1u << 12); d(w); d(h); d(1); d(0);
    m(4, toTiled ? 0x74c : 0x744, 2); d(0); d(0);
    m(4, 0x300, 1); d(2 | 1u << 2 | 1u << 9 | (toTiled ? 1u << 7 : 1u << 8));
}
/* where byte (x, y) of such a surface lies: a GOB is 64 bytes by 8 lines, in 16-byte pieces */
static uint32_t tiledAt(uint32_t x, uint32_t y, uint32_t w)
{
    return (y / 16 * (w / 64) + x / 64) * 1024 + y / 8 % 2 * 512 + x / 32 % 2 * 256 + y / 4 % 2 * 128 + x / 16 % 2 * 64 + y % 4 * 16 + x % 16;
}
/* host semaphore acquire: wait until the word has come this far, and let other channels run meanwhile */
static void acquire(uint64_t va, uint32_t v) { m(0, 0x5c, 5); d((uint32_t)va); d((uint32_t)(va >> 32)); d(v); d(0); d(3 | 1u << 12); }

static uint32_t wrongAt(const struct bo *b, uint32_t at, uint64_t bytes, uint32_t seed)
{
    struct bo part = *b;
    part.cpu += at / 4;
    return wrong(&part, bytes, seed);
}

/* what a second program does to this one's memory, if anything: both copy at the same addresses at the same time, and the
 * other one's turn can come between the write and the read */
static __thread uint32_t roundErr[3];   /* the last round that failed: which copy (1, 2), its exec's and its wait's error */
static int round_(const struct bo *sys, int32_t ch, uint32_t s, uint32_t seed, uint32_t *bad)
{
    uint32_t r, r2, k = 1;
    fill(sys, 65536, seed);
    copy(SYS_VA, VID_VA, 65536);
    r = run(ch, s, &r2);
    if (!r && !r2) {
        k = 2;
        copy(VID_VA, SYS_VA + SYS2, 65536);
        r = run(ch, s, &r2);
        *bad += wrongAt(sys, SYS2, 65536, seed);
    }
    if (!r && !r2) return 1;
    roundErr[0] = k; roundErr[1] = r; roundErr[2] = r2;
    return 0;
}

/* n buffers of 2 MiB of video memory: fill them with MARK, or count the words that still have it. Returns 0 or the error. */
static uint32_t marks(const struct bo *sys, int32_t ch, uint32_t s, uint32_t n, int write, uint32_t *found, uint32_t *other, int *go)
{
    struct bo b[16];
    uint32_t i, k, j, r, r2, rc = 0;
    if (write) for (i = 0; i < SZ / 4; i++) sys->cpu[i] = MARK;
    memset(b, 0, sizeof b);
    for (k = 0; k < n && !rc; k++) {
        if ((rc = boNew(&b[k], AGPU_BO_DOMAIN_VRAM, M2)) || (rc = bind(AGPU_VM_BIND_OP_MAP, 0, b[k].i.handle, NEW_VA + (uint64_t)k * M2, 0, M2))) break;
        for (j = 0; j < 2 && !rc; j++) {
            uint64_t at = NEW_VA + (uint64_t)k * M2 + j * SZ;
            copy(write ? SYS_VA : at, write ? at : SYS_VA, SZ);
            r = run(ch, s, &r2);
            if ((rc = r ? r : r2)) { *go = 0; return rc; }       /* it may still run: leave everything in place */
            if (!write) for (i = 0; i < SZ / 4; i++) { *found += sys->cpu[i] == MARK; *other += sys->cpu[i] != 0; }
        }
    }
    for (k = 0; k < n; k++) if (b[k].i.handle) {
        bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, NEW_VA + (uint64_t)k * M2, 0, M2);
        in1(AGPU_BO_CLOSE, b[k].i.handle);
    }
    return rc;
}

/* the second program (agpu-smoke --worker): its own connection, channel and memory. It ends without giving anything back. */
static int worker(void)
{
    struct agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    struct bo sys, vid;
    uint32_t k3d, kc, kce, n, r, s, bad = 0, i, x = 0;
    int32_t ch;
    int abi, go = 1;
    io_object_t svc = service(&abi, 0);
    quiet = 1;
    if (!svc || IOServiceOpen(svc, mach_task_self(), AGPU_CLIENT_TYPE, &C)) return 2;
    IOObjectRelease(svc);
    if (st(AGPU_VM_INIT, &vi, sizeof vi) || classes(&k3d, &kc, &kce, &n)) return 3;
    if (boNew(&sys, AGPU_BO_DOMAIN_GART, SZ) || boNew(&vid, AGPU_BO_DOMAIN_VRAM, SZ) || boNew(&pushBo, AGPU_BO_DOMAIN_GART, 1u << 18) || !sys.cpu || !pushBo.cpu) return 4;
    if (bind(AGPU_VM_BIND_OP_MAP, 0, pushBo.i.handle, PUSH_VA, 0, pushBo.i.size) || bind(AGPU_VM_BIND_OP_MAP, 0, sys.i.handle, SYS_VA, 0, SZ) ||
        bind(AGPU_VM_BIND_OP_MAP, 0, vid.i.handle, VID_VA, 0, SZ)) return 5;
    ch = channel(k3d, kc, kce, &r);
    if (r || !(s = syncNew(0))) return 6;
    for (i = 0; i < 200; i++) if (!round_(&sys, ch, s, 0x40000000 + i, &bad)) return 7;
    if (bad) return 8;
    return marks(&sys, ch, s, 8, 1, &x, &x, &go) ? 9 : 0;
}
#ifdef SMOKE_THREADS                    /* host tests: a thread with a connection of its own */
static int peerRc;
static void *peerMain(void *p) { (void)p; peerRc = worker(); IOServiceClose(C); return 0; }
static pthread_t peerThread;
static int peerStart(void) { return !pthread_create(&peerThread, 0, peerMain, 0); }
static int peerDone(int *rc) { if (pthread_tryjoin_np(peerThread, 0)) return 0; *rc = peerRc; return 1; }
#else
extern int posix_spawn(int *pid, const char *path, const void *actions, const void *attr, char *const argv[], char *const envp[]);
extern int waitpid(int pid, int *status, int options);
extern int _NSGetExecutablePath(char *buf, uint32_t *size);
static int peerPid;
static int peerStart(void)
{
    static char path[1024];
    char *av[] = { path, (char *)"--worker", 0 }, *none[] = { 0 };
    uint32_t n = sizeof path;
    return !_NSGetExecutablePath(path, &n) && !posix_spawn(&peerPid, path, 0, 0, av, none);
}
static int peerDone(int *rc)
{
    int status = 0, r = waitpid(peerPid, &status, 1 /* WNOHANG */);
    if (!r) return 0;
    *rc = r == peerPid && !(status & 0x7f) ? status >> 8 & 0xff : 100 + (status & 0x7f);        /* 100 and up: killed by a signal */
    return 1;
}
#endif

/* After a step whose push ended with the wrong result: did the card refuse it? Then RM has killed the channel, and the steps
 * after this one get a new one. Says which it was. Returns whether there is a working channel. */
static int refused(const struct bo *sys, int32_t *ch, uint32_t s, uint32_t k3d, uint32_t kc, uint32_t kce)
{
    uint32_t r, r2 = 0;
    int ok;
    sys->cpu[0] = 0;
    release(SYS_VA, 0x600df00d);
    r = run(*ch, s, &r2);
    if (r != R_NODEVICE) { say("     -> not refused: the channel is still there (0x%x 0x%x)", r, r2); return !r && !r2; }
    say("     -> refused: the channel was killed");
    in1(AGPU_CHANNEL_FREE, (uint64_t)*ch);
    *ch = channel(k3d, kc, kce, &r);
    release(SYS_VA, 0x600df00d);
    if (!r) r = run(*ch, s, &r2);
    ok = !r && !r2 && sys->cpu[0] == 0x600df00d;
    step(ok, "channel after refusal", "0x%x 0x%x, memory 0x%x", r, r2, sys->cpu[0]);
    return ok;
}

#define RING 3000u
static unsigned want = 0x1ff;           /* which steps of engines(), by their place in names[] */
static const struct { const char *name; unsigned steps; } parts[] = {
    { "inline", 1 }, { "compute", 2 }, { "clear", 4 }, { "tiled", 0x18 }, { "ring", 0x20 }, { "channels", 0x40 }, { "programs", 0x80 },
    { "memory", 0x180 },                /* the second program leaves the old data */
};
/* every step needs the one before to have left a working channel. Returns whether there still is one. */
static int engines(const struct bo *sys, int32_t *chan, uint32_t s, uint32_t k3d, uint32_t kc, uint32_t kce, int go)
{
    static const char *const names[] = { "inline write", "compute", "3D clear", "tiled copy", "tiled layout", "full ring", "two channels", "two programs",
                                         "new video memory" };
    uint32_t r, r2 = 0, i, x, y, bad, done = 0;
    uint64_t t;
    int32_t ch = *chan;
#define WANT(k) (go && (want >> (k) & 1))
#define REFUSED() (*chan = ch, go = refused(sys, chan, s, k3d, kc, kce), ch = *chan)
    if (WANT(0)) {
        fill(sys, 4096, 30);
        inlineWrite(SYS_VA + 256, 32, 31);
        r = run(ch, s, &r2); go = !r && !r2; done |= 1;
        for (bad = 0, i = 0; i < 1024; i++) bad += sys->cpu[i] != (i >= 64 && i < 96 ? pattern(i - 64, 31) : pattern(i, 30));
        if (!step(go && !bad, names[0], "exec 0x%x, wait 0x%x, wrong words %u", r, r2, bad) && go) REFUSED();
    }
    if (WANT(1) && !agpu_shader_for(kc)) { skip(names[1], "no program for this compute class"); done |= 2; }
    else if (WANT(1)) {
        const struct agpu_shader *p = agpu_shader_for(kc);
        uint64_t data = SYS_VA + AT_DATA;
        for (i = 0; i < p->code_n; i++) sys->cpu[AT_CODE / 4 + i] = p->code[i];
        for (i = 0; i < p->qmd_n; i++) sys->cpu[AT_QMD / 4 + i] = p->qmd[i];
        for (i = 0; i < 64; i++) sys->cpu[AT_CB0 / 4 + i] = i == 0 ? (uint32_t)data : i == 1 ? (uint32_t)(data >> 32) : 0;
        for (i = 0; i < SHADER_COUNT + 64; i++) sys->cpu[AT_DATA / 4 + i] = pattern(i, 32);
        dispatch(p, SYS_VA + AT_QMD);
        r = run(ch, s, &r2); go = !r && !r2; done |= 2;
        for (bad = 0, i = 0; i < SHADER_COUNT + 64; i++)
            bad += sys->cpu[AT_DATA / 4 + i] != (i < SHADER_COUNT ? pattern(i, 32) * SHADER_MUL + i : pattern(i, 32));
        if (!step(go && !bad, names[1], "exec 0x%x, wait 0x%x, %u invocations, wrong words %u", r, r2, SHADER_COUNT, bad) && go) REFUSED();
    }
    if (WANT(2)) {  /* 256 x 64 pixels in video memory, a smaller rectangle in it, and the lines below left alone */
        fill(sys, 131072, 33);
        copy(SYS_VA, VID_VA, 131072);
        clear(VID_VA, 1024, 64, 0, 0, 256, 64, 0xc1ea2001);
        r = run(ch, s, &r2); go = !r && !r2;
        if (go) { clear(VID_VA, 1024, 64, 33, 9, 97, 23, 0xc1ea2002); copy(VID_VA, SYS_VA + SYS2, 131072); r = run(ch, s, &r2); go = !r && !r2; }
        for (bad = 0, i = 0; i < 32768; i++) {
            x = i % 256; y = i / 256;
            bad += sys->cpu[SYS2 / 4 + i] != (y >= 64 ? pattern(i, 33) : x >= 33 && x < 97 && y >= 9 && y < 23 ? 0xc1ea2002 : 0xc1ea2001);
        }
        done |= 4;
        if (!step(go && !bad, names[2], "exec 0x%x, wait 0x%x, wrong pixels %u", r, r2, bad) && (go || r == R_NODEVICE)) REFUSED();
    }
    if (WANT(3)) {  /* 512 bytes by 64 lines */
        struct bo t2;
        uint32_t e = boNew(&t2, AGPU_BO_DOMAIN_VRAM, M2), plain = 0, b2 = 0;
        if (!e) e = bind(AGPU_VM_BIND_OP_MAP, 6, t2.i.handle, TILE_VA, 0, M2);          /* GENERIC_MEMORY on Turing to Blackwell */
        if (!e) e = bind(AGPU_VM_BIND_OP_MAP, 0, t2.i.handle, RAW_VA, 0, M2);
        done |= 0x18;
        if (e) { step(0, names[3], "memory 0x%x", e); skip(names[4], "nothing tiled"); }
        else {
            fill(sys, 32768, 34);
            copyTiled(SYS_VA, TILE_VA, 512, 64, 1);
            copyTiled(TILE_VA, SYS_VA + SYS2, 512, 64, 0);
            copy(RAW_VA, SYS_VA + SYS2 + 65536, 32768);
            r = run(ch, s, &r2); go = !r && !r2;
            bad = wrongAt(sys, SYS2, 32768, 34);
            x = (uint32_t)step(go && !bad, names[3], "exec 0x%x, wait 0x%x, wrong words %u", r, r2, bad);
            for (i = 0; x && i < 8192; i++) {
                b2 += sys->cpu[(SYS2 + 65536 + tiledAt(i * 4 % 512, i / 128, 512)) / 4] != pattern(i, 34);
                plain += sys->cpu[(SYS2 + 65536) / 4 + i] == pattern(i, 34);
            }
            if (x) step(!b2 && plain < 8192, names[4], "words not where a block has them %u, in line order %u of 8192", b2, plain);
            else { skip(names[4], "the copies went wrong"); if (go) REFUSED(); }
        }
        if (go) {
            bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, TILE_VA, 0, M2); bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, RAW_VA, 0, M2);
            if (t2.i.handle) in1(AGPU_BO_CLOSE, t2.i.handle);
        }
    }
    if (WANT(5)) {  /* the ring has 1024 entries, two a submission: EXEC has to wait for room and nothing may be lost */
        for (i = 0; i < RING; i++) sys->cpu[i] = 0;
        t = mach_absolute_time();
        for (i = 0, r = 0; i < RING && !r; i++) { release(SYS_VA + i * 4, i + 1); r = exec(ch, 0, 0, s, ++point); }
        r2 = r ? r : syncWait(s, point, 10 * SEC, 0); t = mach_absolute_time() - t;
        go = !r && !r2; done |= 0x20;
        for (bad = 0, i = 0; i < RING; i++) bad += sys->cpu[i] != i + 1;
        step(go && !bad, names[5], "exec 0x%x, wait 0x%x, %u submissions in %llu us, lost %u", r, r2, RING, (unsigned long long)US(t), bad);
    }
    if (WANT(6)) {  /* neither push can end unless the other channel runs too, four times back and forth */
        uint32_t s2 = syncNew(0), rc;
        int32_t c2 = channel(k3d, kc, kce, &rc);
        uint64_t X = SYS_VA + 256, Y = SYS_VA + 512;
        done |= 0x40;
        if (rc || !s2) step(0, names[6], "second channel 0x%x", rc);
        else {
            sys->cpu[64] = sys->cpu[128] = 0;
            for (i = 1; i <= 4; i++) { acquire(X, i); release(Y, i); }
            r = exec(ch, 0, 0, s, ++point);
            for (i = 1; i <= 4; i++) { release(X, i); acquire(Y, i); }
            t = mach_absolute_time();
            r2 = exec(c2, 0, 0, s2, 1);
            if (!r && !r2) { r = syncWait(s, point, 5 * SEC, 0); r2 = syncWait(s2, 1, 5 * SEC, 0); }
            t = mach_absolute_time() - t;
            go = !r && !r2;
            step(go && sys->cpu[64] == 4 && sys->cpu[128] == 4, names[6], "0x%x 0x%x, values %u %u, %llu us", r, r2, sys->cpu[64], sys->cpu[128], (unsigned long long)US(t));
            in1(AGPU_CHANNEL_FREE, (uint64_t)c2);
        }
        if (s2) in1(AGPU_SYNC_DESTROY, s2);
    }
    if (WANT(7)) {
        int rc = -1, late = 0;
        done |= 0x80; bad = 0;
        if (!peerStart()) step(0, names[7], "the second program did not start");
        else {
            t = mach_absolute_time();
            for (i = 0; !peerDone(&rc) && !late; i++) {
                if (go) go = round_(sys, ch, s, 0x20000000 + i, &bad); else usleep(1000);
                late = mach_absolute_time() - t > 60 * SEC;
            }
            step(go && !bad && !rc, names[7], "the other ended with %d%s, %u rounds here meanwhile, wrong words %u, failed copy %u: exec 0x%x, wait 0x%x", rc,
                 late ? " (still running after 60 s)" : "", i, bad, roundErr[0], roundErr[1], roundErr[2]);
        }
    }
    if (WANT(8)) {  /* after the other program left its marks in 16 MiB without giving it back, and this one in 16 MiB more */
        uint32_t found = 0, other = 0, zero = 0;
        r = marks(sys, ch, s, 8, 1, &zero, &zero, &go); done |= 0x100;
        r2 = r ? r : marks(sys, ch, s, 16, 0, &found, &other, &go);
        step(!r && !r2 && !found, names[8], "0x%x 0x%x, words of old data in 32 MiB %u, words not 0 %u", r, r2, found, other);
    }
    for (i = 0; i < sizeof names / sizeof names[0]; i++) if ((want & ~done) >> i & 1) skip(names[i], "no working channel");
    return go;
#undef WANT
#undef REFUSED
}

/* ---- freed while in use ---------------------------------------------------------------------------------------------------
 * One thread makes an object, shows its handle to the others and frees it a moment later, again and again. The others use
 * whatever handle they see: a call may work or be refused, and what it says has to be one of the two. Nothing here uses the
 * program's static push state, which has one owner. */
struct race {
    io_object_t c;
    volatile uint32_t h;                /* the object that comes and goes */
    volatile int stop;
    uint32_t gate; volatile uint64_t at;        /* a sync object that the freeing thread signals after each free */
    uint32_t mine, handle; int32_t ch;  /* the caller's sync object, buffer and channel, which stay */
    uint32_t classes[3];
    uint32_t good, refused, odd, oddRc;
};
struct racer { struct race *r; int kind; uint32_t word; };      /* word: of a buffer, its own */
static uint32_t rcall(struct race *r, uint32_t sel, const void *si, size_t sil, const uint64_t *in, uint64_t *out, void *so, size_t sol)
{
    uint32_t n = 1;
    return (uint32_t)IOConnectCallMethod(r->c, sel, in, in ? 1 : 0, si, sil, out, out ? &n : 0, so, so ? &sol : 0);
}
static void rnote(struct race *r, uint32_t rc, uint32_t also)
{
    if (!rc) __atomic_add_fetch(&r->good, 1, __ATOMIC_RELAXED);
    else if (rc == R_NOTFOUND || rc == R_NODEVICE || rc == also) __atomic_add_fetch(&r->refused, 1, __ATOMIC_RELAXED);
    else { __atomic_add_fetch(&r->odd, 1, __ATOMIC_RELAXED); r->oddRc = rc; }
}
#define RACE_VA 0x7a000000ull
#define RACE_PUSH (PUSH_VA + (1u << 18) - 256)          /* the end of the push buffer: a release of a word of its own */
#define RACE_WORD (SZ - 64)
static uint32_t rexec(struct race *r, uint32_t ch, uint32_t waitH, uint64_t waitV, uint32_t sigH, uint64_t sigV)
{
    struct agpu_exec_push p = { RACE_PUSH, 24, 0 };
    struct agpu_sync w = { AGPU_SYNC_TIMELINE, waitH, waitV }, s = { AGPU_SYNC_TIMELINE, sigH, sigV };
    struct agpu_exec e;
    memset(&e, 0, sizeof e);
    e.channel = ch; e.push_count = 1; e.wait_count = waitH ? 1 : 0; e.sig_count = sigH ? 1 : 0;
    e.wait_ptr = (uint64_t)(uintptr_t)&w; e.sig_ptr = (uint64_t)(uintptr_t)&s; e.push_ptr = (uint64_t)(uintptr_t)&p;
    return rcall(r, AGPU_EXEC, &e, sizeof e, 0, 0, 0, 0);
}
static uint32_t rbind(struct race *r, uint32_t op, uint32_t h, uint64_t va)
{
    struct agpu_vm_bind_op o = { op, 0, h, 0, va, 0, 16384 };
    struct agpu_vm_bind b = { 1, 0, 0, 0, 0, 0, (uint64_t)(uintptr_t)&o };
    return rcall(r, AGPU_VM_BIND, &b, sizeof b, 0, 0, 0, 0);
}
/* a fault in this program: where, and which racing thread (kind) was in it */
static __thread int raceKind = -1;
static void faulted(int sig, siginfo_t *si, void *uc)
{
    char l[160];
    int n = snprintf(l, sizeof l, "FAIL fault                   signal %d at %p, racing thread kind %d\n", sig, si ? si->si_addr : 0, raceKind);
    (void)uc;
    if (write(1, l, (size_t)n) < 0 || (console >= 0 && write(console, l, (size_t)n) < 0)) {}
    _exit(3);
}
static void *raceUser(void *p)
{
    struct race *r = ((struct racer *)p)->r;
    const int kind = ((struct racer *)p)->kind;
    const uint32_t word = ((struct racer *)p)->word;
    raceKind = kind;
    uint64_t own = 0, h, v, at, len;
    uint32_t i, e;
    for (i = 0; !r->stop; i++) {
        const uint32_t x = r->h;
        if (!x) { usleep(20); continue; }
        h = x;
        switch (kind) {
        case 0: rnote(r, rexec(r, x, 0, 0, 0, 0), 0); break;
        case 1: rnote(r, rexec(r, x, r->gate, r->at + 1, 0, 0), 0); break;            /* asleep in it while the channel goes */
        case 10:        /* bound, read by the GPU's front end as it is, unbound: the last of it goes with the binding */
            e = rbind(r, AGPU_VM_BIND_OP_MAP, x, RACE_VA);
            rnote(r, e, 0);
            if (!e && (e = rbind(r, AGPU_VM_BIND_OP_UNMAP, 0, RACE_VA))) rnote(r, e, 0);
            break;
        case 11: {      /* mapped, written, unmapped, by its map handle, while the buffer is closed */
            struct agpu_bo_info b;
            at = len = 0;
            if (rcall(r, AGPU_BO_INFO, 0, 0, &h, 0, &b, sizeof b) || !b.map_handle) { rnote(r, R_NOTFOUND, 0); break; }
            if (!IOConnectMapMemory64(r->c, (uint32_t)b.map_handle, mach_task_self(), &at, &len, kIOMapAnywhere)) {
                volatile uint32_t *q = (volatile uint32_t *)(uintptr_t)at;
                q[word] = i; q[len / 4 - 1 - word] = i;
                e = q[word] != i;          /* the pages are this program's for as long as it has them mapped */
                rnote(r, e ? 1 : 0, 0);
                IOConnectUnmapMemory64(r->c, (uint32_t)b.map_handle, mach_task_self(), at);
            }
            break; }
        case 12: { struct agpu_bo_info b; rnote(r, rcall(r, AGPU_BO_INFO, 0, 0, &h, 0, &b, sizeof b), 0); break; }
        case 20: {
            struct { struct agpu_sync_wait w; struct agpu_sync_point p; } w = { { 200000, 0, 1 }, { x, 0, 5 } };
            rnote(r, rcall(r, AGPU_SYNC_WAIT, &w, sizeof w, 0, &v, 0, 0), R_TIMEOUT);
            break; }
        case 21: {
            struct agpu_sync_point s = { x, 0, 1 };
            struct agpu_sync_transfer t = { r->mine, x, ~0ull, 1, 0, 0 }, u = { x, r->mine, 3, ++own, 0, 0 };
            struct agpu_token k;
            rnote(r, rcall(r, AGPU_SYNC_TRANSFER, &t, sizeof t, 0, 0, 0, 0), 0xe00002beu);    /* only so many pending on one object */
            rnote(r, rcall(r, AGPU_SYNC_TRANSFER, &u, sizeof u, 0, 0, 0, 0), 0xe00002beu);
            rnote(r, rcall(r, AGPU_SYNC_SIGNAL, &s, sizeof s, 0, 0, 0, 0), 0);
            if (!rcall(r, AGPU_SYNC_EXPORT, 0, 0, &h, 0, &k, sizeof k) && !rcall(r, AGPU_SYNC_IMPORT, &k, sizeof k, 0, &v, 0, 0))
                rnote(r, rcall(r, AGPU_SYNC_DESTROY, 0, 0, &v, 0, 0, 0), 0);
            break; }
        case 22: rnote(r, rexec(r, (uint32_t)r->ch, 0, 0, x, 2), R_BADARG); usleep(50); break;   /* EXEC calls a handle that is gone a bad argument */
        }
    }
    return 0;
}
static uint32_t raceMake(struct race *r, int what)
{
    uint64_t v = 0;
    if (what == 0) {
        struct agpu_channel_alloc a;
        static const uint32_t sub[3] = { 0, 1, 4 };
        int i;
        memset(&a, 0, sizeof a);
        a.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_GR; a.nr_subchan = 3;
        for (i = 0; i < 3; i++) { a.subchan[i].handle = sub[i]; a.subchan[i].grclass = r->classes[i]; }
        return rcall(r, AGPU_CHANNEL_ALLOC, &a, sizeof a, 0, 0, &a, sizeof a) ? 0 : (uint32_t)a.channel;
    }
    if (what == 1) {
        struct agpu_bo_new n;
        memset(&n, 0, sizeof n);
        n.info.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE; n.info.size = 16384;
        return rcall(r, AGPU_BO_NEW, &n, sizeof n, 0, 0, &n, sizeof n) ? 0 : n.info.handle;
    }
    return rcall(r, AGPU_SYNC_CREATE, 0, 0, &v, &v, 0, 0) ? 0 : (uint32_t)v;
}
/* One thread maps the buffers: IOKit gives every map of one buffer in a task the same mapping (kIOMapUnique is not among the
 * options a program may pass) and IOConnectUnmapMemory64 takes it, whatever the address, from under any other thread that
 * has it (SIGSEGV on the 5060 Ti in land4-race and land5-race; xnu IOUserClient.cpp, is_io_connect_unmap_memory_from_task). */
static int races(const struct bo *sys, int32_t ch, uint32_t s, const uint32_t *classes)
{
    static const struct { const char *name; uint32_t end; int kinds[4]; } t[] = {
        { "race: channels", AGPU_CHANNEL_FREE, { 0, 0, 1, 1 } }, { "race: buffers", AGPU_BO_CLOSE, { 10, 11, 12, 12 } },
        { "race: sync objects", AGPU_SYNC_DESTROY, { 20, 20, 21, 22 } } };
    uint32_t i, k, n, r, r2 = 0, bad;
    int go = 1;
    release(SYS_VA + RACE_WORD, 0x0ace0ace);
    for (i = 0; i < pn; i++) pushBo.cpu[(RACE_PUSH - PUSH_VA) / 4 + i] = P[i];
    pn = 0;
    __asm__ volatile("mfence" ::: "memory");
    for (k = 0; k < 3 && go; k++) {
        struct race x;
        struct racer who[4];
        pthread_t th[4];
        uint64_t t0 = mach_absolute_time(), h;
        memset(&x, 0, sizeof x);
        x.c = C; x.ch = ch; memcpy(x.classes, classes, sizeof x.classes);
        x.gate = syncNew(0); x.mine = syncNew(0);
        bad = !x.gate || !x.mine;
        for (i = 0; i < 4; i++) { who[i].r = &x; who[i].kind = t[k].kinds[i]; who[i].word = i; pthread_create(&th[i], 0, raceUser, &who[i]); }
        for (n = 0; !bad && n < 3000 && mach_absolute_time() - t0 < SEC / 2; n++) {
            if (!(h = raceMake(&x, (int)k))) { bad = 1; break; }
            x.h = (uint32_t)h;
            usleep(n * 37 % 300);
            r = rcall(&x, t[k].end, 0, 0, &h, 0, 0, 0);
            if (r) bad = 1;
            x.at++; syncSignal(x.gate, x.at);
        }
        x.h = 0; x.stop = 1;
        syncSignal(x.gate, ~0ull >> 1);
        for (i = 0; i < 4; i++) pthread_join(th[i], 0);
        syncSignal(x.mine, ~0ull);
        in1(AGPU_SYNC_DESTROY, x.gate); in1(AGPU_SYNC_DESTROY, x.mine);
        /* the channel that stayed has to work as before */
        sys->cpu[0] = 0;
        release(SYS_VA, 0x5afe0000 + k);
        r = run(ch, s, &r2);
        go = !r && !r2;
        step(!bad && !x.odd && x.good && x.refused && go && sys->cpu[0] == 0x5afe0000 + k, t[k].name,
             "%u made and freed, uses: %u worked, %u refused, %u with another answer (0x%x); afterwards 0x%x 0x%x", n, x.good, x.refused, x.odd, x.oddRc, r, r2);
    }
    return go;
}

/* Addresses, offsets and sizes in 4 KiB steps, as the interface promises, next to each other and off RM's page sizes of 64 KiB and
 * 2 MiB; what goes through them is checked through the aligned mappings. Returns 0 if the channel no longer works. */
#define SMALL_VA 0x70000000ull
#define BIG_VA   0x70400000ull
static int smallPages(const struct bo *sys, const struct bo *vid, int32_t ch, uint32_t s)
{
    const uint32_t K4 = 4096, K64 = 65536;
    struct bo big;
    struct { uint32_t h; uint64_t va, off, size; } m[] = {
        { sys->i.handle, SMALL_VA + K4, 2 * K4, K4 }, { vid->i.handle, SMALL_VA + 2 * K4, K4, K4 }, { sys->i.handle, SMALL_VA + 3 * K4, SYS2, K64 + K4 },
        { vid->i.handle, SMALL_VA + K64 + 4 * K4, 3 * K4, K64 + K4 }, { 0, BIG_VA, 0, M2 }, { 0, BIG_VA + M2, K64, K64 }, { 0, BIG_VA + 2 * M2, K64, M2 - K64 } };
    uint32_t r, r2 = 0, n, bad = 0, i, e = 0;
    int go = 1;
    r = boNew(&big, AGPU_BO_DOMAIN_VRAM, M2);
    for (n = 0; !r && n < sizeof m / sizeof m[0]; n++)
        if ((r = bind(AGPU_VM_BIND_OP_MAP, 0, m[n].h ? m[n].h : big.i.handle, m[n].va, m[n].off, m[n].size))) break;
#define GO(a, b, len) do { if (go && !r) { copy(a, b, len); r = run(ch, s, &r2); go = !r && !r2; } } while (0)
#define SAME(at, from, words) do { if (go && !r) for (i = 0; i < (words); i++) bad += sys->cpu[(at) / 4 + i] != sys->cpu[(from) / 4 + i]; } while (0)
    if (!r) {
        fill(sys, SYS2, 71); memset((char *)sys->cpu + SYS2, 0, SYS2);
        GO(SYS_VA, VID_VA, SYS2);                                       /* video memory has the pattern */
        GO(m[1].va, m[2].va, K4); SAME(SYS2, K4, 1024);                 /* a page of it into the odd range of system memory */
        GO(m[3].va, m[2].va, K64 + K4); SAME(SYS2, 3 * K4, (K64 + K4) / 4);
        GO(m[2].va, m[0].va, K4); SAME(2 * K4, 3 * K4, 1024);           /* and back into the other */
        GO(SYS_VA, BIG_VA, SYS2); GO(m[5].va, SYS_VA + SYS2, K64); SAME(SYS2, K64, K64 / 4);       /* windows into a buffer of 2 MiB */
        GO(m[6].va + K64, SYS_VA + SYS2, K64); SAME(SYS2, 2 * K64, K64 / 4);
    }
    step(!r && !r2 && !bad, "4 KiB steps", "0x%x 0x%x, %u of %u mappings, wrong words %u", r, r2, n, (uint32_t)(sizeof m / sizeof m[0]), bad);
    if (go) {
        while (n-- > 0) e |= bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, m[n].va, 0, m[n].size);
        if (big.i.handle) e |= in1(AGPU_BO_CLOSE, big.i.handle);
        if (e) say("     unmapping them: 0x%x", e);
    }
    return go;
#undef GO
#undef SAME
}

/* --ranges: which addresses, sizes and offsets the driver and RM take. Only tells: the model of RM (tools/rmmodel.h) with the same driver
 * has to give the same lines, or it is wrong about RM. Binds only, the GPU uses none of them */
static int tellRanges;
static void ranges(void)
{
    enum { SYS = 1, VID = 2, KEEP = 4 };
    const uint64_t K = 1024, M = 1 << 20, R = 0x78000000ull;
    const struct { const char *name; int what; uint64_t va, off, size; } t[] = {
        { "64K at 64K", SYS, 64 * K, 0, 64 * K }, { "64K at 128K", SYS, 128 * K, 0, 64 * K }, { "4K at 0", SYS, 0, 0, 4 * K },
        { "4K at 4K", SYS | KEEP, 4 * K, 0, 4 * K }, { "4K at 8K, beside it", SYS, 8 * K, 0, 4 * K }, { "4K at 64K, the next 64K", SYS, 64 * K, 0, 4 * K },
        { "68K at 1M", SYS | KEEP, M, 0, 68 * K }, { "64K at 1M+128K, after it", SYS, M + 128 * K, 0, 64 * K }, { "4K at 1M+68K, after it", SYS, M + 68 * K, 0, 4 * K },
        { "2M at 4M", SYS, 4 * M, 0, 2 * M }, { "2M at 4M+64K", SYS, 4 * M + 64 * K, 0, 2 * M }, { "2M-64K at 4M+64K", SYS, 4 * M + 64 * K, 0, 2 * M - 64 * K },
        { "2M+64K at 8M", SYS | KEEP, 8 * M, 0, 2 * M + 64 * K }, { "64K at 10M+128K, after it", SYS, 10 * M + 128 * K, 0, 64 * K },
        { "video 2M at 12M", VID, 12 * M, 0, 2 * M }, { "video 2M at 12M+64K", VID, 12 * M + 64 * K, 0, 2 * M }, { "video 2M at 12M from 64K", VID, 12 * M, 64 * K, 2 * M },
        { "video 64K at 12M from 64K", VID, 12 * M, 64 * K, 64 * K }, { "video 64K at 12M+64K from 64K", VID, 12 * M + 64 * K, 64 * K, 64 * K },
        { "video 4K at 12M+4K from 8K", VID, 12 * M + 4 * K, 8 * K, 4 * K } };
    enum { N = sizeof t / sizeof t[0] };
    uint32_t r[N], i, n, e, took = 0;
    struct bo a, b;
    memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
    e = boNew(&a, AGPU_BO_DOMAIN_GART, 4 * M) | boNew(&b, AGPU_BO_DOMAIN_VRAM, 4 * M);
    for (n = 0; !e && n < N; n++) {
        r[n] = bind(AGPU_VM_BIND_OP_MAP, 0, t[n].what & VID ? b.i.handle : a.i.handle, R + t[n].va, t[n].off, t[n].size);
        say("     range: %-30s 0x%08x", t[n].name, r[n]);
        took += !r[n];
        if (!r[n] && !(t[n].what & KEEP)) e |= bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, R + t[n].va, 0, t[n].size);
    }
    for (i = 0; i < n; i++) if (!r[i] && t[i].what & KEEP) e |= bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, R + t[i].va, 0, t[i].size);
    if (a.i.handle) e |= in1(AGPU_BO_CLOSE, a.i.handle);
    if (b.i.handle) e |= in1(AGPU_BO_CLOSE, b.i.handle);
    step(!e, "ranges", "%u of %u taken, making and clearing up 0x%x", took, n, e);
}

/* ---- --limits ------------------------------------------------------------------------------------------------------------ */
#define MIB (1ull << 20)
/* the driver's own line, made at the first connection since the start: "client: limits of a program / in total: system memory
 * 4096 / 8192 MiB, video memory 2900 / 3300 MiB, ...". The four numbers in MiB, or 0 if the line is no longer there. Root only */
static int told(unsigned long long v[4])
{
#ifndef SMOKE_THREADS
    int size = 0, n, k;         /* the buffer's size, in bytes */
    size_t len = sizeof size;
    char *b, *at = 0, *q;
    if (sysctlbyname("kern.msgbuf", &size, &len, 0, 0) || size <= 0 || !(b = malloc((size_t)size + 1))) return 0;
    if ((n = proc_kmsgbuf(b, (uint32_t)size)) <= 0) { free(b); return 0; }      /* root only */
    if (n > size) n = size;
    for (k = 0; k < n; k++) if (!b[k]) b[k] = '\n';
    b[n] = 0;
    for (q = b; (q = strstr(q, "limits of a program")); ) at = q++;
    if (!at) { free(b); return 0; }
    if ((q = strchr(at, '\n'))) *q = 0;
    say("     the driver: %.200s", at);
    k = sscanf(at, "limits of a program / in total: system memory %llu / %llu MiB, video memory %llu / %llu MiB", &v[0], &v[1], &v[2], &v[3]) == 4;
    free(b);
    return k;
#else
    (void)v;
    return 0;
#endif
}
static uint64_t ramSize(void)
{
#ifndef SMOKE_THREADS
    uint64_t v = 0;
    size_t n = sizeof v;
    return sysctlbyname("hw.memsize", &v, &n, 0, 0) ? 0 : v;
#else
    extern uint64_t mk_memory_size(void);
    return mk_memory_size();
#endif
}
static uint32_t gart(uint64_t size, uint32_t *h)
{
    struct agpu_bo_new n;
    uint32_t r;
    memset(&n, 0, sizeof n);
    n.info.domain = AGPU_BO_DOMAIN_GART; n.info.size = size;
    r = call(AGPU_BO_NEW, 0, 0, &n, sizeof n, 0, 0, &n, sizeof n);
    *h = r ? 0 : n.info.handle;
    return r;
}
static void limits(uint64_t card, uint32_t k3d, uint32_t kc, uint32_t kce, int haveChannel)
{
    enum { VMAX = 256, HELD = 8 };
    unsigned long long v[4] = { 0, 0, 0, 0 };
    uint32_t h[VMAX], n = 0, i, r = 0, r2, r3, e = 0;
    uint64_t piece, got = 0, u0 = param(AGPU_PARAM_VRAM_USED, 0), u1, u2, ram = ramSize(), t;
    int known = told(v);
    struct bo b;
    if (known) {
        step(v[2] && v[2] <= v[3] && v[3] < card / MIB && v[2] <= card / MIB / 4 * 3 && v[3] <= card / MIB / 8 * 7, "limits: video fit",
             "a program %llu, all %llu, the card %llu MiB: %llu MiB always left over", v[2], v[3], (unsigned long long)(card / MIB),
             (unsigned long long)(card / MIB) - v[3]);
        step(v[0] == ram / 4 / MIB && v[1] == ram / 2 / MIB, "limits: system fit", "a program %llu, all %llu, this computer %llu MiB", v[0], v[1], (unsigned long long)(ram / MIB));
    } else say("     the driver's line with its limits is no longer in the kernel's message buffer: only measured here");

    /* video memory costs the computer nothing: up to the limit, in smaller and smaller pieces. Nothing is written into it */
    quiet = 1;
    t = mach_absolute_time();
    for (piece = 256 * MIB; piece >= 2 * MIB; piece /= 2)
        while (n < VMAX && !(r = boNew(&b, AGPU_BO_DOMAIN_VRAM, piece))) { h[n++] = b.i.handle; got += piece; }
    t = mach_absolute_time() - t;
    u1 = param(AGPU_PARAM_VRAM_USED, 0);
    say("     video memory: %llu MiB in %u buffers until refused, %llu us; in use on the card %llu, then %llu MiB", (unsigned long long)(got / MIB), n,
        (unsigned long long)US(t), (unsigned long long)(u0 / MIB), (unsigned long long)(u1 / MIB));
    step(r == R_NORESOURCES && got && got <= card / 4 * 3 && (!known || (got / MIB <= v[2] && got / MIB + 16 >= v[2])), "limits: video memory",
         "one more: 0x%x (want 0x%x)", r, R_NORESOURCES);
    if (n) { e |= in1(AGPU_BO_CLOSE, h[--n]); r = boNew(&b, AGPU_BO_DOMAIN_VRAM, 2 * MIB); if (!r) h[n++] = b.i.handle; }
    else r = R_NOTFOUND;
    while (n) e |= in1(AGPU_BO_CLOSE, h[--n]);
    for (i = 0; i < 100 && (u2 = param(AGPU_PARAM_VRAM_USED, 0)) > u0 + 16 * MIB; i++) usleep(20000);
    step(!r && !e && u2 <= u0 + 16 * MIB, "limits: video back", "after one was given back 0x%x, all given back 0x%x, in use %llu MiB", r, e, (unsigned long long)(u2 / MIB));

    /* system memory is taken from the computer for real, so only half a GiB of it; what is refused is refused before anything is taken */
    if (ram >= 6ull << 30 || known) {      /* 8 GiB machines say a little less */
        const uint64_t lim = ram / 4, one = 64 * MIB;
        uint32_t x;
        r = gart(lim + 4096, &x); if (!r) in1(AGPU_BO_CLOSE, x);
        for (e = 0, n = 0; n < HELD && !(e = gart(one, &h[n])); n++) ;
        r2 = gart(lim - n * one + 4096, &x); if (!r2) in1(AGPU_BO_CLOSE, x);
        while (n) e |= in1(AGPU_BO_CLOSE, h[--n]);
        r3 = gart(one, &x); if (!r3) e |= in1(AGPU_BO_CLOSE, x);
        step(r == R_NORESOURCES && r2 == R_NORESOURCES && !e && !r3, "limits: system memory", "%llu MiB and a page: 0x%x; the rest and a page with 512 MiB held: 0x%x; "
             "held 0x%x, again 0x%x", (unsigned long long)(lim / MIB), r, r2, e, r3);
    } else skip("limits: system memory", "less than 6 GiB of memory");

    if (haveChannel) {
        int32_t c[32];
        for (n = 0, r = 0; n < 32 && !r; ) { c[n] = channel(k3d, kc, kce, &r); if (!r) n++; }
        for (r2 = 1, e = 0, i = n; n > 0; ) {
            e |= in1(AGPU_CHANNEL_FREE, (uint64_t)c[--n]);
            if (r2 == 1) { c[n] = channel(k3d, kc, kce, &r2); if (!r2) n++; }
        }
        step(i == 15 && r == R_NORESOURCES && !r2 && !e, "limits: channels", "%u beside this one (want 15), then 0x%x; after one was freed 0x%x, all freed 0x%x", i, r, r2, e);
    } else skip("limits: channels", "no channel");
    {
        io_object_t c[64], x = 0, svc;
        int abi;
        svc = service(&abi, 0);
        for (n = 0, r = 0; n < 64 && !r; ) { r = (uint32_t)IOServiceOpen(svc, mach_task_self(), AGPU_CLIENT_TYPE, &c[n]); if (!r) n++; }
        i = n;
        for (e = 0, r2 = 1; n > 0; ) {
            e |= (uint32_t)IOServiceClose(c[--n]);
            if (r2 == 1) {              /* closing may finish a moment later */
                for (t = 0; t < 50 && (r2 = (uint32_t)IOServiceOpen(svc, mach_task_self(), AGPU_CLIENT_TYPE, &x)); t++) usleep(20000);
                if (!r2) c[n++] = x;
            }
        }
        IOObjectRelease(svc);
        step(i == 31 && r == R_NORESOURCES && !r2 && !e, "limits: connections", "%u beside this one (want 31), then 0x%x; after one was closed 0x%x, all closed 0x%x", i, r, r2, e);
    }
    quiet = 0;
}

/* ---- --speed ------------------------------------------------------------------------------------------------------------- */
#ifdef SMOKE_THREADS
#define SPEED_MS 40
#define SPEED_REST 1000
#define BIG (1ull << 20)                /* the model's buffers are small */
#else
#define SPEED_MS 1500
#define SPEED_REST 3000000
#define BIG (64ull << 20)
#endif
#define QUARTER ((uint32_t)(BIG / 4))
#define FROM_VA 0x80000000ull           /* system memory, and two buffers in video memory */
#define ONE_VA  0x88000000ull
#define TWO_VA  0x90000000ull
/* 64 MiB a push, two pushes in flight, so the card never waits for this program. In 10^6 bytes a second */
static int speed(int32_t ch, uint32_t s)
{
    static const struct { const char *name; uint64_t from, to; } t[] = {
        { "RAM to video", FROM_VA, ONE_VA }, { "video to video", ONE_VA, TWO_VA }, { "video to RAM", TWO_VA, FROM_VA },
        { "3D clear", 0, TWO_VA }, { "RAM to video, again", FROM_VA, ONE_VA } };
    struct bo sys, one, two;
    uint32_t r, r2 = 0, i, k, n = 0;
    int go = 1;
    memset(&one, 0, sizeof one); memset(&two, 0, sizeof two);
    r = boNew(&sys, AGPU_BO_DOMAIN_GART, BIG);
    if (!r) r = boNew(&one, AGPU_BO_DOMAIN_VRAM, BIG);
    if (!r) r = boNew(&two, AGPU_BO_DOMAIN_VRAM, BIG);
    if (!r) { r = bind(AGPU_VM_BIND_OP_MAP, 0, sys.i.handle, FROM_VA, 0, BIG); n += !r; }
    if (!r) { r = bind(AGPU_VM_BIND_OP_MAP, 0, one.i.handle, ONE_VA, 0, BIG); n += !r; }
    if (!r) { r = bind(AGPU_VM_BIND_OP_MAP, 0, two.i.handle, TWO_VA, 0, BIG); n += !r; }
    if (sys.cpu) fill(&sys, BIG, 77);
    for (k = 0; !r && go && k < sizeof t / sizeof t[0]; k++) {
        uint64_t t0, now, last, first = 0, at[2] = { 0, 0 }, done = 0, mark = 0;
        char l[200] = "";
        int used = 0;
        usleep(k == 0 || k == 4 ? SPEED_REST : 1000);           /* long enough for the card to go back to its slow clocks */
        if (k == 2) memset((void *)(uintptr_t)sys.cpu, 0, BIG);    /* the pattern has to come back from video memory */
        t0 = last = mach_absolute_time();
        do {
            if (t[k].from) for (i = 0; i < 4; i++) copy(t[k].from + i * (uint64_t)QUARTER, t[k].to + i * (uint64_t)QUARTER, QUARTER);
            else clear(t[k].to, 16384, (uint32_t)(BIG / 16384), 0, 0, 4096, (uint32_t)(BIG / 16384), 0xc1ea0000 + (uint32_t)done);
            r = exec(ch, 0, 0, s, ++point);
            at[0] = at[1]; at[1] = point;
            r2 = r ? r : at[0] ? syncWait(s, at[0], 5 * SEC, 0) : 0;
            go = !r && !r2;
            now = mach_absolute_time();
            if (at[0] && go) {
                done++;
                if (!first) first = now - t0;
                if (now - last >= SPEED_MS * (SEC / 1000) / 6) {
                    used += snprintf(l + used, sizeof l - (size_t)used, " %llu", (unsigned long long)((done - mark) * BIG * 1000 / (now - last)));
                    last = now; mark = done;
                }
            }
        } while (go && now - t0 < SPEED_MS * (SEC / 1000) && used < 180);
        if (go) { r2 = syncWait(s, at[1], 5 * SEC, 0); go = !r2; done++; now = mach_absolute_time(); }
        say("     speed: %-20s %6llu MB/s (the first push %llu us); as it went:%s", t[k].name, (unsigned long long)(done * BIG * 1000 / (now - t0)),
            (unsigned long long)US(first), l);
    }
    /* the pattern went RAM - video - video - RAM */
    step(!r && !r2 && go && sys.cpu && !wrong(&sys, BIG, 77), "speed", "0x%x 0x%x, %u of %u kinds", r, r2, k, (uint32_t)(sizeof t / sizeof t[0]));
    if (go) {
        for (i = 0; i < n; i++) bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, i == 0 ? FROM_VA : i == 1 ? ONE_VA : TWO_VA, 0, BIG);
        unmap(&sys);
        if (sys.i.handle) in1(AGPU_BO_CLOSE, sys.i.handle);
        if (one.i.handle) in1(AGPU_BO_CLOSE, one.i.handle);
        if (two.i.handle) in1(AGPU_BO_CLOSE, two.i.handle);
    }
    return go;
}

static void gpu(int more, int race, int fault)
{
    static uint64_t lat[200];
    struct agpu_device_info di;
    struct agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    struct bo sys, vid;
    uint32_t n, i, r, r2, k3d, kc, kce, s, bad;
    uint64_t t;
    int32_t ch = -1;
    int pushOn = 0, sysOn = 0, vidOn = 0, sparseOn = 0, chOn = 0, go;

    memset(&sys, 0, sizeof sys); memset(&vid, 0, sizeof vid);

    r = boNew(&sys, AGPU_BO_DOMAIN_GART, 4096);
    step(r == R_NOTREADY, "order", "BO_NEW before VM_INIT: 0x%x (want 0x%x)", r, R_NOTREADY);
    r = st(AGPU_VM_INIT, &vi, sizeof vi);
    if (!step(!r, "VM_INIT", "0x%x", r)) return;
    memset(&di, 0, sizeof di);
    r = call(AGPU_DEVICE_INFO, 0, 0, 0, 0, 0, 0, &di, sizeof di);
    step(!r && di.vendor_id == 0x10de && di.vram_size, "DEVICE_INFO", "0x%x %.64s, %.16s 0x%x, %04x:%04x, VRAM %llu MiB, CPU window %llu MiB, "
         "%u GPC %u TPC", r, di.name, di.chip, di.chipset, di.vendor_id, di.device_id, (unsigned long long)(di.vram_size >> 20),
         (unsigned long long)(di.vram_bar_size >> 20), di.gpc_count, di.tpc_count);
    {   /* told, not judged: NVK divides by some of these as soon as a program makes a depth image */
        struct agpu_zcull_info z;
        memset(&z, 0, sizeof z);
        r = call(AGPU_GET_ZCULL_INFO, 0, 0, 0, 0, 0, 0, &z, sizeof z);
        say("     zcull: 0x%x, align %ux%u, pixel squares %u, aliquots %u, region %u + %u, subregion header %u, %u subregions of %ux%u", r,
            z.width_align_pixels, z.height_align_pixels, z.pixel_squares_by_aliquots, z.aliquot_total, z.zcull_region_byte_multiplier,
            z.zcull_region_header_size, z.zcull_subregion_header_size, z.subregion_count, z.subregion_width_align_pixels, z.subregion_height_align_pixels);
    }
    r = classes(&k3d, &kc, &kce, &n);
    step(k3d && kc && kce, "CLASS_LIST", "0x%x, %u classes: 3D 0x%x, compute 0x%x, copy 0x%x", r, n, k3d, kc, kce);

    r = boNew(&sys, AGPU_BO_DOMAIN_GART, SZ);
    step(!r && sys.cpu, "BO system memory", "0x%x, map 0x%x, %llu bytes", r, sys.mapRc, (unsigned long long)sys.len);
    r = boNew(&vid, AGPU_BO_DOMAIN_VRAM, SZ);
    step(!r && (vid.i.domain & AGPU_BO_DOMAIN_VRAM), "BO video memory", "0x%x, domain 0x%x", r, vid.i.domain);
    directMap(&vid, di.vram_bar_size);
    r = boNew(&pushBo, AGPU_BO_DOMAIN_GART, 1u << 18);
    step(!r && pushBo.cpu, "BO pushes", "0x%x, map 0x%x", r, pushBo.mapRc);
    if (sys.cpu) { fill(&sys, SZ, 1); bad = wrong(&sys, SZ, 1); step(!bad, "CPU access", "wrong words in system memory: %u", bad); }
    else skip("CPU access", "system memory not mapped");

    /* each on its own: a push buffer and system memory are enough for a channel */
    if (pushBo.cpu) { r = bind(AGPU_VM_BIND_OP_MAP, 0, pushBo.i.handle, PUSH_VA, 0, pushBo.i.size); pushOn = step(!r, "VM_BIND pushes", "0x%x", r); }
    else skip("VM_BIND pushes", "no buffer");
    if (sys.cpu) { r = bind(AGPU_VM_BIND_OP_MAP, 0, sys.i.handle, SYS_VA, 0, SZ); sysOn = step(!r, "VM_BIND system", "0x%x", r); }
    else skip("VM_BIND system", "no buffer");
    if (vid.i.handle && (vid.i.domain & AGPU_BO_DOMAIN_VRAM)) {
        r = bind(AGPU_VM_BIND_OP_MAP, 0, vid.i.handle, VID_VA, 0, SZ); vidOn = step(!r, "VM_BIND video", "0x%x", r);
    } else skip("VM_BIND video", "no buffer");
    if (sysOn) {
        r = bind(AGPU_VM_BIND_OP_MAP, 0, sys.i.handle, SYS_VA, 0, 4096);
        step(r == R_EXCLUSIVE, "VM_BIND overlap", "0x%x (want 0x%x)", r, R_EXCLUSIVE);
    } else skip("VM_BIND overlap", "nothing bound to overlap");
    r = bind(AGPU_VM_BIND_OP_MAP, AGPU_VM_BIND_SPARSE, 0, SPARSE_VA, 0, 4 * SZ);
    sparseOn = step(!r, "VM_BIND sparse", "0x%x", r);

    if (!(param(AGPU_PARAM_FEATURES, 0) & AGPU_FEATURE_EXEC)) skip("CHANNEL_ALLOC", "no channels on this card (EXEC feature bit clear)");
    else if (!(k3d && kc && kce)) skip("CHANNEL_ALLOC", "classes missing");
    else { ch = channel(k3d, kc, kce, &r); chOn = step(!r, "CHANNEL_ALLOC", "0x%x, channel %d", r, ch); }
    s = syncNew(0);
    /* from here a push runs only while every push before it has finished: a channel that stalls gets no more work */
    go = chOn && pushOn && sysOn && s;

    if (go) {
        sys.cpu[0] = 0;
        release(SYS_VA, 0x600df00d);
        r = run(ch, s, &r2);
        go = step(!r && !r2 && sys.cpu[0] == 0x600df00d, "EXEC value", "exec 0x%x, wait 0x%x, memory 0x%x", r, r2, sys.cpu[0]);
    } else skip("EXEC value", "no channel, or nothing bound for it");

    /* 1 MiB each way on the copy engine */
    if (go && vidOn) {
        fill(&sys, SZ, 3);
        copy(SYS_VA, VID_VA, SZ);
        r = run(ch, s, &r2);
        go = step(!r && !r2, "copy to video", "exec 0x%x, wait 0x%x", r, r2);
    } else skip("copy to video", go ? "video memory not bound" : "no working channel");
    if (go && vidOn) {
        fill(&sys, SZ, 9);
        copy(VID_VA, SYS_VA, SZ);
        r = run(ch, s, &r2); bad = wrong(&sys, SZ, 3);
        go = !r && !r2;
        step(go && !bad, "copy from video", "exec 0x%x, wait 0x%x, wrong words %u", r, r2, bad);
    } else skip("copy from video", go ? "video memory not bound" : "no working channel");
    if (go && vidOn && tellRanges) ranges();
    else if (go && vidOn) go = smallPages(&sys, &vid, ch, s);
    else skip("4 KiB steps", go ? "video memory not bound" : "no working channel");
    /* unbacked sparse pages read as zero */
    if (go && sparseOn) {
        fill(&sys, 65536, 5);
        copy(SPARSE_VA, SYS_VA, 65536);
        r = run(ch, s, &r2);
        go = !r && !r2;
        for (bad = 0, i = 0; i < 65536 / 4; i++) bad += sys.cpu[i] != 0;
        step(go && !bad, "sparse reads 0", "exec 0x%x, wait 0x%x, non-zero words %u", r, r2, bad);
    } else skip("sparse reads 0", go ? "no sparse range" : "no working channel");

    /* an EXEC that waits for a point the CPU signals 20 ms later must not run before it */
    if (go) {
        uint32_t g = syncNew(0);
        struct later lt = { g, 1, 20000, 0, C };
        pthread_t th;
        t = mach_absolute_time();
        pthread_create(&th, 0, signalLater, &lt);
        release(SYS_VA, 0x11111111);
        r = exec(ch, g, 1, s, ++point); r2 = r ? r : syncWait(s, point, 2 * SEC, 0); t = mach_absolute_time() - t;
        pthread_join(th, 0);
        go = !r && !r2;
        step(go && t >= 20000000 && sys.cpu[0] == 0x11111111, "EXEC after a wait", "0x%x 0x%x, %llu us (at least 20000)", r, r2,
             (unsigned long long)US(t));
        in1(AGPU_SYNC_DESTROY, g);
    } else skip("EXEC after a wait", "no working channel");

    /* 200 submissions one by one: the GPU's event wakes the waiter. Through the 2 ms fallback alone the median would
     * be about 1-2 ms */
    if (go) {
        for (i = 0, bad = 0; i < 200 && !bad; i++) {
            release(SYS_VA, i);
            t = mach_absolute_time();
            r = run(ch, s, &r2);
            lat[i] = mach_absolute_time() - t;
            go = !r && !r2;
            bad = !go || sys.cpu[0] != i;
        }
        qsort(lat, i, 8, cmp);
        step(!bad && lat[i / 2] < 800000, "completion event", "%u submissions, failed %u, median %llu us, worst %llu us", i, bad,
             (unsigned long long)US(lat[i / 2]), (unsigned long long)US(lat[i - 1]));
    } else skip("completion event", "no working channel");

    if (more) go = engines(&sys, &ch, s, k3d, kc, kce, go && vidOn);

    if (doLimits) limits(di.vram_size, k3d, kc, kce, chOn);
    if (doSpeed && go && vidOn) go = speed(ch, s);
    else if (doSpeed) skip("speed", "no working channel");

    if (race && go) { const uint32_t k[3] = { k3d, kc, kce }; go = races(&sys, ch, s, k); }
    else if (race) skip("race", "no working channel");

    /* not under a push that may still run */
    if (go || !chOn) {
        r = vidOn ? bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, VID_VA, 0, SZ) : 0;
        r2 = sparseOn ? bind(AGPU_VM_BIND_OP_UNMAP, AGPU_VM_BIND_SPARSE, 0, SPARSE_VA, 0, 4 * SZ) : 0;
        if (vidOn || sparseOn) step(!r && !r2, "VM_BIND unmap", "0x%x, sparse 0x%x", r, r2);
        else skip("VM_BIND unmap", "nothing bound");
    } else skip("VM_BIND unmap", "a push may still be running");

    if (fault && !go) skip("fault", "no working channel");
    else if (fault) {
        uint32_t s2 = syncNew(0);
        copy(HOLE_VA, SYS_VA, 4096);
        r = exec(ch, 0, 0, s2, 1);
        t = mach_absolute_time(); r2 = syncWait(s2, 1, 10 * SEC, 0); t = mach_absolute_time() - t;
        step(!r && !r2, "fault: waiter freed", "exec 0x%x, wait 0x%x after %llu us", r, r2, (unsigned long long)US(t));
        release(SYS_VA, 1);
        r = exec(ch, 0, 0, s2, 2);
        step(r == R_NODEVICE, "fault: channel dead", "EXEC 0x%x (want 0x%x)", r, R_NODEVICE);
        in1(AGPU_CHANNEL_FREE, (uint64_t)ch);
        ch = channel(k3d, kc, kce, &r);
        chOn = !r;
        sys.cpu[0] = 0;
        release(SYS_VA, 0x22222222);
        r = r ? r : exec(ch, 0, 0, s2, 3); r2 = r ? r : syncWait(s2, 3, 2 * SEC, 0);
        step(!r && !r2 && sys.cpu[0] == 0x22222222, "fault: new channel", "0x%x 0x%x, memory 0x%x", r, r2, sys.cpu[0]);
        in1(AGPU_SYNC_DESTROY, s2);
    }
    /* the channel before its memory */
    r = 0;
    if (chOn) { r = in1(AGPU_CHANNEL_FREE, (uint64_t)ch); step(!r, "CHANNEL_FREE", "0x%x", r); }
    else skip("CHANNEL_FREE", "no channel");
    if (vid.i.handle && !r) {
        r = in1(AGPU_BO_CLOSE, vid.i.handle); r2 = in1(AGPU_BO_CLOSE, vid.i.handle);
        step(!r && r2 == R_NOTFOUND, "BO_CLOSE", "0x%x, again 0x%x", r, r2);
    } else skip("BO_CLOSE", "no buffer, or the channel is still there");
    leftover();
    if (s) in1(AGPU_SYNC_DESTROY, s);
}

static io_object_t service(int *abi, int talk)
{
    static const char *const names[] = { "NVCleanGPU", "AnathemaNouveauGPU" };
    io_object_t svc = 0;
    CFTypeRef key = CFStringCreateWithCString(0, AGPU_SERVICE_PROPERTY, kCFStringEncodingUTF8), num = 0;
    int i;
    *abi = 0;
    for (i = 0; i < 2 && !num; i++) {
        if (!(svc = IOServiceGetMatchingService(0, IOServiceMatching(names[i])))) continue;
        num = IORegistryEntryCreateCFProperty(svc, key, 0, 0);
        if (talk) say("%s: %s", names[i], num ? "offers the GPU interface" : "there, but without the " AGPU_SERVICE_PROPERTY " property");
        if (!num) IOObjectRelease(svc);
    }
    CFRelease(key);
    if (!num) return 0;
    CFNumberGetValue(num, kCFNumberSInt32Type, abi);
    CFRelease(num);
    return svc;
}

int main(int argc, char **argv)
{
    int i, only = 0, more = 0, race = 0, fault = 0, abi = 0;
    uint32_t r;
    uint64_t ver, feat;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = faulted; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
    io_object_t svc;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sync")) only = 1;
        else if (!strcmp(argv[i], "--engines")) more = 1;
        else if (!strcmp(argv[i], "--engine") && i + 1 < argc) {
            unsigned k = 0;
            while (k < sizeof parts / sizeof parts[0] && strcmp(argv[i + 1], parts[k].name)) k++;
            if (k == sizeof parts / sizeof parts[0]) { printf("no engine test called %s\n", argv[i + 1]); return 2; }
            want = parts[k].steps; more = 1; i++;
        }
        else if (!strcmp(argv[i], "--fault")) fault = 1;
        else if (!strcmp(argv[i], "--race")) race = 1;
        else if (!strcmp(argv[i], "--ranges")) tellRanges = 1;
        else if (!strcmp(argv[i], "--limits")) doLimits = 1;
        else if (!strcmp(argv[i], "--speed")) doSpeed = 1;
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) logFile = open(argv[++i], O_WRONLY | O_CREAT | O_APPEND, 0644);
        else if (!strcmp(argv[i], "--console")) console = open("/dev/console", O_WRONLY | O_NOCTTY);
        else if (!strcmp(argv[i], "--worker")) return worker();
        else { printf("usage: agpu-smoke [--sync] [--engines | --engine NAME] [--limits] [--speed] [--fault] [--race] [--ranges] [--console] [--log FILE]\n"); return 2; }
    }
    if (!(svc = service(&abi, 1))) { say("no GPU with this interface is up"); return 2; }
    r = (uint32_t)IOServiceOpen(svc, mach_task_self(), AGPU_CLIENT_TYPE, &C);
    IOObjectRelease(svc);
    if (r) { say("IOServiceOpen: 0x%x", r); return 2; }
    ver = param(AGPU_PARAM_ABI_VERSION, &r); feat = param(AGPU_PARAM_FEATURES, 0);
    step(!r && abi == AGPU_ABI_MAJOR && ver >> 16 == AGPU_ABI_MAJOR, "ABI", "property %d, version %u.%u, features 0x%llx, driver %llu", abi,
         (unsigned)(ver >> 16), (unsigned)(ver & 0xffff), (unsigned long long)feat, (unsigned long long)param(AGPU_PARAM_DRIVER, 0));
    param(0xfff, &r);
    step(r == R_BADARG, "unknown parameter", "0x%x (want 0x%x)", r, R_BADARG);
    syncs();
    whileAsleep();
    if (!only) gpu(more, race, fault);
    else if (more) {        /* no GPU work here: the second program must start, and end at VM_INIT (3) */
        int rc = -1, k = 0;
        if (peerStart()) while (!peerDone(&rc) && ++k < 10000) usleep(1000);
        step(rc == 3, "second program", "ended with %d (want 3: no VM_INIT without RM)", rc);
    }
    say("     -> close");
    r = (uint32_t)IOServiceClose(C);
    step(!r, "close", "0x%x", r);
    say("agpu-smoke: %d passed, %d failed, %d skipped", passed, failed, skipped);
    return failed ? 1 : 0;
}
