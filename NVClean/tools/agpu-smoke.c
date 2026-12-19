/*
 * agpu-smoke: exercises the GPU user client of src/uapi/AnathemaGPU.h on a running driver, step by step, and says
 * which step failed. For a macOS guest or PC with NVClean (or AnathemaNouveau) up; run as root. Built without Apple's
 * SDK by build_smoke.sh (the IOKit and CoreFoundation calls it needs are declared here from their documentation).
 *
 *   agpu-smoke [--sync] [--fault]
 *     --sync   only parameters and sync objects (all that works under nvc_mock=1)
 *     --fault  last, a push that copies from an address nothing is mapped at: the channel must die, the rest not
 *
 * Exit status: 0 all passed, 1 a step failed, 2 no device or it could not be opened.
 * MIT licence, like the rest of Anathema.
 */
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../src/uapi/AnathemaGPU.h"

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
#define kCFStringEncodingUTF8 0x08000100u
#define kCFNumberSInt32Type 3
#define kIOMapAnywhere 1u

#define R_NODEVICE   0xe00002c0u
#define R_BADARG     0xe00002c2u
#define R_EXCLUSIVE  0xe00002c5u
#define R_TIMEOUT    0xe00002d6u
#define R_NOTREADY   0xe00002d8u
#define R_NOTFOUND   0xe00002f0u

static io_object_t C;
static int failed, passed;
#define US(t) ((t) / 1000)      /* mach_absolute_time counts nanoseconds on x86_64 */

static int step(int ok, const char *name, const char *fmt, ...)
{
    char d[256] = "";
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d, sizeof d, fmt, ap);
    va_end(ap);
    printf("%s %-22s %s\n", ok ? "ok  " : "FAIL", name, d);
    fflush(stdout);             /* a hang or a panic must not take the lines before it along */
    if (ok) passed++; else failed++;
    return ok;
}

static uint32_t call(uint32_t sel, const uint64_t *in, uint32_t nin, const void *si, size_t sil, uint64_t *out, uint32_t nout,
                     void *so, size_t sol)
{
    size_t l = sol;
    uint32_t n = nout;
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
struct later { uint32_t h; uint64_t v; uint32_t us; uint64_t at; };
static void *signalLater(void *p) { struct later *l = p; usleep(l->us); l->at = mach_absolute_time(); syncSignal(l->h, l->v); return 0; }

static void syncs(void)
{
    uint32_t a = syncNew(5), b = syncNew(0), r, r2;
    uint64_t t, v = 0;
    struct later l = { b, 7, 20000, 0 };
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

/* ---- memory ------------------------------------------------------------------------------------------------------------ */
struct bo { struct agpu_bo_info i; volatile uint32_t *cpu; uint64_t len; };
static uint32_t boNew(struct bo *b, uint32_t domain, uint64_t size)
{
    struct agpu_bo_new n;
    uint32_t r;
    uint64_t at = 0;
    memset(&n, 0, sizeof n);
    memset(b, 0, sizeof *b);
    n.info.domain = domain | AGPU_BO_DOMAIN_MAPPABLE;
    n.info.size = size;
    if ((r = call(AGPU_BO_NEW, 0, 0, &n, sizeof n, 0, 0, &n, sizeof n))) return r;
    b->i = n.info;
    r = (uint32_t)IOConnectMapMemory64(C, (uint32_t)n.info.map_handle, mach_task_self(), &at, &b->len, kIOMapAnywhere);
    if (!r) b->cpu = (volatile uint32_t *)(uintptr_t)at;
    return r;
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
    __asm__ volatile("mfence" ::: "memory");       /* video memory is mapped write-combined */
}

/* ---- pushes: incrementing methods on a subchannel ------------------------------------------------------------------------ */
static uint32_t P[64], pn;
static struct bo pushBo;
#define PUSH_VA 0x10000000ull
#define SYS_VA  0x20000000ull
#define VID_VA  0x30000000ull
#define SPARSE_VA 0x40000000ull
#define HOLE_VA 0x7000000000ull
static uint32_t pushAt;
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

static int cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
#define SEC 1000000000ull
#define SZ (1u << 20)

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

static void gpu(int fault)
{
    static uint64_t lat[200];
    struct agpu_device_info di;
    struct agpu_vm_init vi = { 1ull << 39, 1ull << 39 };
    struct bo sys, vid;
    uint32_t cls[256], n, i, r, r2, k3d = 0, kc = 0, kce = 0, s, bad;
    size_t l = sizeof cls;
    uint64_t eng = 0x7f, t;
    int32_t ch;

    r = boNew(&sys, AGPU_BO_DOMAIN_GART, 4096);
    step(r == R_NOTREADY, "order", "BO_NEW before VM_INIT: 0x%x (want 0x%x)", r, R_NOTREADY);
    r = st(AGPU_VM_INIT, &vi, sizeof vi);
    if (!step(!r, "VM_INIT", "0x%x", r)) return;
    memset(&di, 0, sizeof di);
    r = call(AGPU_DEVICE_INFO, 0, 0, 0, 0, 0, 0, &di, sizeof di);
    step(!r && di.vendor_id == 0x10de && di.vram_size, "DEVICE_INFO", "0x%x %.64s, %.16s 0x%x, %04x:%04x, VRAM %llu MiB, CPU window %llu MiB, "
         "%u GPC %u TPC", r, di.name, di.chip, di.chipset, di.vendor_id, di.device_id, (unsigned long long)(di.vram_size >> 20),
         (unsigned long long)(di.vram_bar_size >> 20), di.gpc_count, di.tpc_count);
    r = (uint32_t)IOConnectCallMethod(C, AGPU_CLASS_LIST, &eng, 1, 0, 0, 0, 0, cls, &l);
    n = r ? 0 : (uint32_t)(l / 4);
    for (i = 0; i < n; i++) {       /* the newest of each kind: 3D xx97, compute xxc0, copy xxb5 */
        if ((cls[i] & 0xff) == 0x97 && cls[i] > k3d) k3d = cls[i];
        if ((cls[i] & 0xff) == 0xc0 && cls[i] > kc) kc = cls[i];
        if ((cls[i] & 0xff) == 0xb5 && cls[i] > kce) kce = cls[i];
    }
    step(k3d && kc && kce, "CLASS_LIST", "0x%x, %u classes: 3D 0x%x, compute 0x%x, copy 0x%x", r, n, k3d, kc, kce);

    r = boNew(&sys, AGPU_BO_DOMAIN_GART, SZ);
    if (!step(!r && sys.cpu, "BO system memory", "0x%x, mapped %llu bytes", r, (unsigned long long)sys.len)) return;
    r = boNew(&vid, AGPU_BO_DOMAIN_VRAM, SZ);
    if (!step(!r && vid.cpu && (vid.i.domain & AGPU_BO_DOMAIN_VRAM), "BO video memory", "0x%x, domain 0x%x, mapped %llu bytes", r,
              vid.i.domain, (unsigned long long)vid.len)) return;
    r = boNew(&pushBo, AGPU_BO_DOMAIN_GART, 1u << 18);
    if (!step(!r && pushBo.cpu, "BO pushes", "0x%x", r)) return;
    fill(&sys, SZ, 1); fill(&vid, SZ, 2);
    step(!wrong(&sys, SZ, 1) && !wrong(&vid, SZ, 2), "CPU access", "wrong words: system %u, video %u", wrong(&sys, SZ, 1), wrong(&vid, SZ, 2));

    r = bind(AGPU_VM_BIND_OP_MAP, 0, pushBo.i.handle, PUSH_VA, 0, pushBo.i.size);
    r2 = bind(AGPU_VM_BIND_OP_MAP, 0, sys.i.handle, SYS_VA, 0, SZ);
    s = bind(AGPU_VM_BIND_OP_MAP, 0, vid.i.handle, VID_VA, 0, SZ);
    if (!step(!r && !r2 && !s, "VM_BIND map", "0x%x 0x%x 0x%x", r, r2, s)) return;
    r = bind(AGPU_VM_BIND_OP_MAP, 0, sys.i.handle, SYS_VA, 0, 4096);
    step(r == R_EXCLUSIVE, "VM_BIND overlap", "0x%x (want 0x%x)", r, R_EXCLUSIVE);
    r = bind(AGPU_VM_BIND_OP_MAP, AGPU_VM_BIND_SPARSE, 0, SPARSE_VA, 0, 4 * SZ);
    step(!r, "VM_BIND sparse", "0x%x", r);

    if (!(param(AGPU_PARAM_FEATURES, 0) & AGPU_FEATURE_EXEC)) { printf("--   no channels on this card (EXEC feature bit clear)\n"); return; }
    ch = channel(k3d, kc, kce, &r);
    if (!step(!r, "CHANNEL_ALLOC", "0x%x, channel %d", r, ch)) return;
    s = syncNew(0);

    sys.cpu[0] = 0;
    release(SYS_VA, 0x600df00d);
    r = exec(ch, 0, 0, s, 1);
    r2 = r ? r : syncWait(s, 1, 2 * SEC, 0);
    if (!step(!r && !r2 && sys.cpu[0] == 0x600df00d, "EXEC value", "exec 0x%x, wait 0x%x, memory 0x%x", r, r2, sys.cpu[0])) return;

    /* 1 MiB each way on the copy engine, checked by the CPU */
    fill(&sys, SZ, 3);
    copy(SYS_VA, VID_VA, SZ);
    r = exec(ch, 0, 0, s, 2); r2 = r ? r : syncWait(s, 2, 2 * SEC, 0); bad = wrong(&vid, SZ, 3);
    step(!r && !r2 && !bad, "copy to video", "exec 0x%x, wait 0x%x, wrong words %u", r, r2, bad);
    fill(&vid, SZ, 4);
    copy(VID_VA, SYS_VA, SZ);
    r = exec(ch, 0, 0, s, 3); r2 = r ? r : syncWait(s, 3, 2 * SEC, 0); bad = wrong(&sys, SZ, 4);
    step(!r && !r2 && !bad, "copy from video", "exec 0x%x, wait 0x%x, wrong words %u", r, r2, bad);

    /* unbacked sparse pages read as zero */
    copy(SPARSE_VA, SYS_VA, 65536);
    r = exec(ch, 0, 0, s, 4); r2 = r ? r : syncWait(s, 4, 2 * SEC, 0);
    for (bad = 0, i = 0; i < 65536 / 4; i++) bad += sys.cpu[i] != 0;
    step(!r && !r2 && !bad, "sparse reads 0", "exec 0x%x, wait 0x%x, non-zero words %u", r, r2, bad);

    /* an EXEC that waits for a point the CPU signals 20 ms later must not run before it */
    {
        uint32_t g = syncNew(0);
        struct later lt = { g, 1, 20000, 0 };
        pthread_t th;
        t = mach_absolute_time();
        pthread_create(&th, 0, signalLater, &lt);
        release(SYS_VA, 0x11111111);
        r = exec(ch, g, 1, s, 5); r2 = r ? r : syncWait(s, 5, 2 * SEC, 0); t = mach_absolute_time() - t;
        pthread_join(th, 0);
        step(!r && !r2 && t >= 20000000 && sys.cpu[0] == 0x11111111, "EXEC after a wait", "0x%x 0x%x, %llu us (at least 20000)", r, r2,
             (unsigned long long)US(t));
        in1(AGPU_SYNC_DESTROY, g);
    }

    /* 200 submissions one by one: the GPU's event wakes the waiter. Through the 2 ms fallback alone the median would
     * be about 1-2 ms */
    for (i = 0, bad = 0; i < 200 && !bad; i++) {
        release(SYS_VA, i);
        t = mach_absolute_time();
        bad = exec(ch, 0, 0, s, 6 + i) || syncWait(s, 6 + i, 2 * SEC, 0);
        lat[i] = mach_absolute_time() - t;
        bad |= sys.cpu[0] != i;
    }
    qsort(lat, i, 8, cmp);
    step(!bad && lat[i / 2] < 800000, "completion event", "%u submissions, failed %u, median %llu us, worst %llu us", i, bad,
         (unsigned long long)US(lat[i / 2]), (unsigned long long)US(lat[i - 1]));

    r = bind(AGPU_VM_BIND_OP_UNMAP, 0, 0, VID_VA, 0, SZ);
    r2 = bind(AGPU_VM_BIND_OP_UNMAP, AGPU_VM_BIND_SPARSE, 0, SPARSE_VA, 0, 4 * SZ);
    step(!r && !r2, "VM_BIND unmap", "0x%x, sparse 0x%x", r, r2);

    if (fault) {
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
        sys.cpu[0] = 0;
        release(SYS_VA, 0x22222222);
        r = r ? r : exec(ch, 0, 0, s2, 3); r2 = r ? r : syncWait(s2, 3, 2 * SEC, 0);
        step(!r && !r2 && sys.cpu[0] == 0x22222222, "fault: new channel", "0x%x 0x%x, memory 0x%x", r, r2, sys.cpu[0]);
        in1(AGPU_SYNC_DESTROY, s2);
    }
    r = in1(AGPU_CHANNEL_FREE, (uint64_t)ch);
    step(!r, "CHANNEL_FREE", "0x%x", r);
    IOConnectUnmapMemory64(C, (uint32_t)vid.i.map_handle, mach_task_self(), (uint64_t)(uintptr_t)vid.cpu);
    r = in1(AGPU_BO_CLOSE, vid.i.handle); r2 = in1(AGPU_BO_CLOSE, vid.i.handle);
    step(!r && r2 == R_NOTFOUND, "BO_CLOSE", "0x%x, again 0x%x", r, r2);
    in1(AGPU_SYNC_DESTROY, s);
}

int main(int argc, char **argv)
{
    static const char *const names[] = { "NVCleanGPU", "AnathemaNouveauGPU" };
    int i, only = 0, fault = 0, abi = 0;
    uint32_t r;
    uint64_t ver, feat;
    io_object_t svc = 0;
    CFTypeRef key, num = 0;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sync")) only = 1;
        else if (!strcmp(argv[i], "--fault")) fault = 1;
        else { printf("usage: agpu-smoke [--sync] [--fault]\n"); return 2; }
    }
    key = CFStringCreateWithCString(0, AGPU_SERVICE_PROPERTY, kCFStringEncodingUTF8);
    for (i = 0; i < 2 && !num; i++) {
        if (!(svc = IOServiceGetMatchingService(0, IOServiceMatching(names[i])))) continue;
        num = IORegistryEntryCreateCFProperty(svc, key, 0, 0);
        printf("%s: %s\n", names[i], num ? "offers the GPU interface" : "there, but without the " AGPU_SERVICE_PROPERTY " property");
        if (!num) IOObjectRelease(svc);
    }
    CFRelease(key);
    if (!num) { printf("no GPU with this interface is up\n"); return 2; }
    CFNumberGetValue(num, kCFNumberSInt32Type, &abi);
    CFRelease(num);
    r = (uint32_t)IOServiceOpen(svc, mach_task_self(), AGPU_CLIENT_TYPE, &C);
    IOObjectRelease(svc);
    if (r) { printf("IOServiceOpen: 0x%x\n", r); return 2; }
    ver = param(AGPU_PARAM_ABI_VERSION, &r); feat = param(AGPU_PARAM_FEATURES, 0);
    step(!r && abi == AGPU_ABI_MAJOR && ver >> 16 == AGPU_ABI_MAJOR, "ABI", "property %d, version %u.%u, features 0x%llx, driver %llu", abi,
         (unsigned)(ver >> 16), (unsigned)(ver & 0xffff), (unsigned long long)feat, (unsigned long long)param(AGPU_PARAM_DRIVER, 0));
    param(0xfff, &r);
    step(r == R_BADARG, "unknown parameter", "0x%x (want 0x%x)", r, R_BADARG);
    syncs();
    if (!only) gpu(fault);
    r = (uint32_t)IOServiceClose(C);
    step(!r, "close", "0x%x", r);
    printf("agpu-smoke: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
