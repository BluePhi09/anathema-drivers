// mk.cpp: the neutral kernel API of src/mk.h, on IOKit and Mach. Only MacKernelSDK headers here.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/OSDebug.h>
#include <libkern/version.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <i386/machine_routines.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <pexpert/pexpert.h>
#include "../mk.h"
#include "kext.h"
#include "cutaddr.h"
#include "keep.h"

extern "C" int vsnprintf(char *, size_t, const char *, va_list);
extern "C" boolean_t lck_mtx_try_lock(lck_mtx_t *);   // what IOLockTryLock uses

static lck_grp_t *grp;
static IOLock *screenLock;
static uint64_t t_start;

void mk_init(void)
{
    if (!grp) grp = lck_grp_alloc_init("nvclean", LCK_GRP_ATTR_NULL);
    if (!t_start) t_start = mk_now_ns();
    if (!screenLock) screenLock = IOLockAlloc();
    keep_init();
    mk_maps_init();
    trace_init();
    mk_stack_watch_init();
}

uint64_t mk_load_ns(void) { return t_start ? mk_now_ns() - t_start : 0; }

// ---- logging ---------------------------------------------------------------------------------------------------
int mk_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) { return vsnprintf(buf, size, fmt, ap); }

// Near the end of a stack nothing goes to the kernel's log, which needs about 3 KiB; the record's trace still gets it.
static const uint32_t kLogStack = 4096;

static void __attribute__((noinline)) vlogNow(const char *fmt, va_list ap)
{
    char buf[512];
    mk_stack_probe("log");
    uint64_t ms = (mk_now_ns() - t_start) / 1000000;
    vsnprintf(buf, sizeof(buf), fmt, ap);
    size_t n = strlen(buf);
    while (n && buf[n - 1] == '\n') buf[--n] = 0;
    keep_private(buf);
    IOLog("nvclean %llu.%03llu: %s\n", ms / 1000, ms % 1000, buf);
    char stamp[24];
    snprintf(stamp, sizeof(stamp), "%llu.%03llu ", ms / 1000, ms % 1000);
    keep_line(stamp, buf);
}

void mk_vlog(const char *fmt, va_list ap) { if (mk_stack_left() >= kLogStack) vlogNow(fmt, ap); }

void mk_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    mk_vlog(fmt, ap);
    va_end(ap);
}

// the screen console: printf reaches it in a verbose boot (-v)
void mk_console(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    if (mk_stack_left() < kLogStack) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    keep_private(buf);
    printf("%s\n", buf);
    mk_log("%s", buf);
}

void mk_backtrace(void) { if (mk_stack_left() >= kLogStack) OSReportWithBacktrace("nvclean: backtrace"); }

uint64_t mk_boot_arg(const char *name, uint64_t def)
{
    uint64_t v = 0;
    return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : def;
}

int mk_boot_arg_str(const char *name, char *buf, size_t size)
{
    if (!size) return 0;
    buf[0] = 0;
    return PE_parse_boot_argn(name, buf, (int)size) ? 1 : 0;
}

// ---- memory ----------------------------------------------------------------------------------------------------
void *mk_alloc(size_t size) { mk_stack_probe("alloc"); return IOMallocZero(size); }
void mk_free(void *p, size_t size) { mk_stack_probe("free"); if (p) IOFree(p, size); }
void *mk_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *mk_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
void *mk_memset(void *d, int c, size_t n) { return memset(d, c, n); }
int mk_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
// clang emits __bzero for zeroing on Darwin targets
extern "C" void __bzero(void *p, size_t n) { memset(p, 0, n); }

static IOOptionBits cacheBits(int cache)
{
    return cache == MK_CACHE_UNCACHED ? kIOMapInhibitCache : cache == MK_CACHE_WC ? kIOMapWriteCombineCache
                                                                                : kIOMapDefaultCache;
}

struct mk_dma { IOBufferMemoryDescriptor *md; };

static mk_dma *dmaAlloc(uint64_t size, int contiguous, int cache, unsigned addr_bits, uint64_t align, bool quiet)
{
    mk_dma *d = (mk_dma *)IOMallocZero(sizeof(*d));
    if (!d) return nullptr;
    size = round_page(size ? size : 1);
    mach_vm_address_t mask = addr_bits >= 64 ? ~(mach_vm_address_t)(align - 1)
                                             : (((mach_vm_address_t)1 << addr_bits) - 1) & ~(mach_vm_address_t)(align - 1);
    IOOptionBits opt = kIODirectionInOut | cacheBits(cache) | (contiguous ? kIOMemoryPhysicallyContiguous : 0);
    mk_trace("dma alloc %llu KiB %s cache %d %u-bit", size >> 10, contiguous ? "contig" : "scattered", cache, addr_bits);
    d->md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opt, size, mask);
    if (!d->md || d->md->prepare() != kIOReturnSuccess) {
        if (d->md) d->md->release();
        IOFree(d, sizeof(*d));
        if (quiet) return nullptr;
        mk_log("DMA allocation of %llu bytes (%s, %u address bits) failed", size, contiguous ? "contiguous" : "scattered",
               addr_bits);
        mk_trace_error("dma alloc %llu KiB FAILED", size >> 10);
        return nullptr;
    }
    bzero(d->md->getBytesNoCopy(), (size_t)size);
    return d;
}

mk_dma *mk_dma_alloc(uint64_t size, int contiguous, int cache, unsigned addr_bits)
{
    return dmaAlloc(size, contiguous, cache, addr_bits, PAGE_SIZE, false);
}

mk_dma *mk_dma_alloc_aligned(uint64_t size, uint64_t align, int cache, unsigned addr_bits)
{
    return dmaAlloc(size, 1, cache, addr_bits, align, true);
}

void mk_dma_free(mk_dma *d)
{
    if (!d) return;
    d->md->complete();
    d->md->release();
    IOFree(d, sizeof(*d));
}

void *mk_dma_va(mk_dma *d) { return d->md->getBytesNoCopy(); }

uint64_t mk_dma_page(mk_dma *d, uint64_t index)
{
    IOByteCount len = 0;
    return d->md->getPhysicalSegment(index * PAGE_SIZE, &len, kIOMemoryMapperNone);
}

// Mappings of physical ranges, kept in a table so that mk_unmap and mk_mapped_phys can find them by address.
struct Map { uintptr_t va; uint64_t size, phys; IOMemoryMap *map; };
static IOLock *maps_lock;
static Map *maps;
static unsigned nmaps, capmaps;

void mk_maps_init(void) { if (!maps_lock) maps_lock = IOLockAlloc(); }

static void *addMap(IOMemoryDescriptor *md, uint64_t off, uint64_t phys, int cache)
{
    IOMemoryMap *m = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | cacheBits(cache));
    md->release();
    if (!m) return nullptr;
    uintptr_t va = (uintptr_t)m->getVirtualAddress() + (uintptr_t)off;
    IOLockLock(maps_lock);
    if (nmaps == capmaps) {
        unsigned ncap = capmaps ? capmaps * 2 : 64;
        Map *n = (Map *)IOMallocZero(ncap * sizeof(Map));
        if (!n) { IOLockUnlock(maps_lock); m->release(); return nullptr; }
        if (maps) { memcpy(n, maps, nmaps * sizeof(Map)); IOFree(maps, capmaps * sizeof(Map)); }
        maps = n;
        capmaps = ncap;
    }
    maps[nmaps++] = { va, m->getLength() - off, phys, m };
    IOLockUnlock(maps_lock);
    return (void *)va;
}

void *mk_map_phys(uint64_t phys, uint64_t size, int cache)
{
    uint64_t base = trunc_page(phys), off = phys - base;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress((IOPhysicalAddress)base, round_page(size + off),
                                                                     kIODirectionInOut);
    if (!md) return nullptr;
    void *va = addMap(md, off, phys, cache);
    if (!va) {
        mk_log("mapping 0x%llx (+0x%llx) failed", phys, size);
        mk_trace_error("map phys 0x%llx +0x%llx cache %d FAILED", phys, size, cache);
    } else {
        mk_trace("map phys 0x%llx +0x%llx cache %d", phys, size, cache);
    }
    return va;
}

void *mk_map_pages(const uint64_t *phys, uint64_t n, int cache)
{
    if (!n) return nullptr;
    uint64_t runs = 1;
    for (uint64_t i = 1; i < n; i++) if (phys[i] != phys[i - 1] + PAGE_SIZE) runs++;
    IOAddressRange *r = (IOAddressRange *)IOMallocZero(runs * sizeof(*r));
    if (!r) return nullptr;
    uint64_t k = 0;
    r[0] = { phys[0], PAGE_SIZE };
    for (uint64_t i = 1; i < n; i++) {
        if (phys[i] == r[k].address + r[k].length) r[k].length += PAGE_SIZE;
        else r[++k] = { phys[i], PAGE_SIZE };
    }
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRanges(r, (UInt32)runs,
                                                                   kIODirectionInOut | kIOMemoryTypePhysical64, TASK_NULL);
    IOFree(r, runs * sizeof(*r));
    if (!md) return nullptr;
    mk_trace("map %llu pages in %llu runs, first 0x%llx, cache %d", n, runs, phys[0], cache);
    return addMap(md, 0, runs == 1 ? phys[0] : 0, cache);
}

void mk_unmap(void *va)
{
    IOMemoryMap *m = nullptr;
    IOLockLock(maps_lock);
    for (unsigned i = 0; i < nmaps; i++) {
        if (maps[i].va != (uintptr_t)va) continue;
        m = maps[i].map;
        maps[i] = maps[--nmaps];
        break;
    }
    IOLockUnlock(maps_lock);
    if (m) { mk_trace("unmap %p", va); m->release(); }
    else mk_log("unmap of %p: not a mapping of ours", va);
}

uint64_t mk_mapped_phys(const void *va)
{
    uint64_t r = 0;
    IOLockLock(maps_lock);
    for (unsigned i = 0; i < nmaps; i++) {
        uintptr_t a = (uintptr_t)va;
        if (maps[i].phys && a >= maps[i].va && a < maps[i].va + maps[i].size) { r = maps[i].phys + (a - maps[i].va); break; }
    }
    IOLockUnlock(maps_lock);
    return r;
}

// ---- time ------------------------------------------------------------------------------------------------------
uint64_t mk_now_ns(void)
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

void mk_wall_time(uint32_t *sec, uint32_t *usec)
{
    clock_sec_t s;
    clock_usec_t u;
    clock_get_calendar_microtime(&s, &u);
    *sec = (uint32_t)s;
    *usec = (uint32_t)u;
}

int mk_can_block(void) { return ml_get_interrupts_enabled() && !ml_at_interrupt_context(); }

// IODelay blocks the thread (other threads run) when it is preemptible and the wait is not tiny; otherwise it spins.
void mk_delay_us(uint64_t us)
{
    mk_stack_probe("delay");
    if (us >= 2000 && mk_can_block()) { IOSleep((unsigned)((us + 999) / 1000)); return; }
    while (us) {
        unsigned n = us > 1000000 ? 1000000 : (unsigned)us;
        IODelay(n);
        us -= n;
    }
}

void mk_sleep_ms(uint32_t ms) { IOSleep(ms); }
void mk_yield(void) { IOSleep(0); }

// ---- threads, locks --------------------------------------------------------------------------------------------
struct ThreadStart { mk_thread_fn *fn; void *arg; };

static void threadMain(void *p, wait_result_t)
{
    ThreadStart s = *(ThreadStart *)p;
    IOFree(p, sizeof(ThreadStart));
    mk_stack_probe("thread");       // our threads are watched from their start
    s.fn(s.arg);
    thread_terminate(current_thread());
}

static volatile UInt32 threadsRan;
bool mk_threads_ran(void) { return threadsRan != 0; }

int mk_thread_start(mk_thread_fn *fn, void *arg)
{
    ThreadStart *s = (ThreadStart *)IOMallocZero(sizeof(*s));
    if (!s) return -1;
    s->fn = fn;
    s->arg = arg;
    thread_t t;
    OSBitOrAtomic(1, &threadsRan);      // before the thread: an unload must not get in between
    if (kernel_thread_start(threadMain, s, &t) != KERN_SUCCESS) { IOFree(s, sizeof(*s)); return -1; }
    thread_deallocate(t);
    return 0;
}

// How much of the marking thread's stack was never used since: a pattern below the stack pointer, looked for from the
// far end. Interrupts of the kernel run on their own stack after a few words on this one.
static const uint8_t kStackFill = 0xA5;
static thread_t markThread;
static volatile uint8_t *markLow, *markHigh;

// Fills the caller's unused stack; false if its size makes no sense. Inline: the callers' own frames stay out of it.
static inline __attribute__((always_inline)) bool stackFill(volatile uint8_t **low, volatile uint8_t **high)
{
    mk_stack_check("mark");     // the deepest use so far is read before the marking fills the stack again
    volatile uint8_t *sp;
    __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
    uintptr_t left = OSKernelStackRemaining();
    if (left < 2048 || left > 65536) return false;
    *low = sp - left + 256;
    *high = sp - 512;
    for (volatile uint8_t *p = *low; p < *high; p++) *p = kStackFill;
    return true;
}

static uint32_t stackUnused(volatile uint8_t *low, volatile uint8_t *high)
{
    volatile uint8_t *p = low;
    while (p < high && *p == kStackFill) p++;
    return (uint32_t)(p - low);
}

__attribute__((noinline)) void mk_stack_mark(void)
{
    markThread = stackFill(&markLow, &markHigh) ? current_thread() : nullptr;
}

uint32_t mk_stack_low(void)
{
    return markThread && markThread == current_thread() ? stackUnused(markLow, markHigh) : 0;
}

static const uint32_t kStackRuns = 3000;        // measured calls of each kind: filling costs about a microsecond
static uint32_t stackLeast[MK_STACK_KINDS], stackCalls[MK_STACK_KINDS];

__attribute__((noinline)) void mk_stack_run(int kind, mk_thread_fn *fn, void *arg)
{
    volatile uint8_t *low, *high;
    if (__sync_fetch_and_add(&stackCalls[kind], 1) >= kStackRuns || !stackFill(&low, &high)) { fn(arg); return; }
    fn(arg);
    uint32_t n = stackUnused(low, high), was;
    if (!n) n = 1;
    do { was = stackLeast[kind]; } while ((!was || n < was) && !__sync_bool_compare_and_swap(&stackLeast[kind], was, n));
}

uint32_t mk_stack_least(int kind, uint32_t *calls) { *calls = stackCalls[kind]; return stackLeast[kind]; }

uint32_t mk_stack_left(void)
{
    uintptr_t left = OSKernelStackRemaining();
    return left > 65536 ? 65536 : (uint32_t)left;
}

// ---- deepest stack use per thread (nvc_stackwatch=0 turns it off) --------------------------------------------------
// The callbacks RM and the modesetting core call most (memory, locks, delays, time, logging) note how deep the
// calling thread is in its kernel stack; a new deepest point keeps a backtrace. The first time a thread is seen, the
// unused part of its stack is filled; the thread itself reads later how far the fill was overwritten, which counts
// what the kernel's own functions under ours took. mk_stack_report logs what is new: which path does not fit 16 KiB.
namespace {
struct StackRec {
    volatile uint64_t tid;
    uintptr_t base;                     // lowest address of the thread's stack
    volatile uint32_t used, told;       // deepest callback seen; how much of it is logged
    volatile uint32_t fillUsed, fillTold, calls;
    const char *where;
    uint32_t nbt;
    void *bt[20];
};
const int kStackRecs = 128;
StackRec stackRec[kStackRecs];
uint32_t stackSize;                     // 0: not watching
}

void mk_stack_watch_init(void)
{
    if (!mk_boot_arg("nvc_stackwatch", 1)) return;
    uint64_t pages = mk_boot_arg("kernel_stack_pages", 4);
    stackSize = (uint32_t)((pages >= 4 && pages <= 64 ? pages : 4) * 4096);
    mk_log("stack watch: %u-byte kernel stacks; backtrace addresses below are relative to mk_stack_probe at %p",
           stackSize, (void *)&mk_stack_probe);
}

static StackRec *stackRecOf(uint64_t tid, bool claim)
{
    for (int i = 0; i < kStackRecs; i++) {
        uint64_t t = stackRec[i].tid;
        if (t == tid) return &stackRec[i];
        if (!t && claim && OSCompareAndSwap64(0, tid, (volatile UInt64 *)&stackRec[i].tid)) return &stackRec[i];
        if (!t && !claim) return nullptr;
    }
    return nullptr;
}

static void stackFill(StackRec *r, uintptr_t sp, uint32_t left)
{
    r->base = sp - left;
    for (volatile uint64_t *p = (volatile uint64_t *)((r->base + 256 + 7) & ~(uintptr_t)7); (uintptr_t)p < sp - 512; p++)
        *p = 0xA5A5A5A5A5A5A5A5ULL;
}

static void stackScan(StackRec *r)
{
    const volatile uint64_t *p = (const volatile uint64_t *)((r->base + 256 + 7) & ~(uintptr_t)7), *end;
    uintptr_t sp;
    __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
    // a thread that blocked with a continuation may run on another stack now: that one is filled, the old one not read
    uint32_t left = (uint32_t)OSKernelStackRemaining();
    if (sp - left != r->base) { stackFill(r, sp, left); return; }
    end = (const volatile uint64_t *)(sp - 512);
    while (p < end && *p == 0xA5A5A5A5A5A5A5A5ULL) p++;
    uint32_t u = stackSize - (uint32_t)((uintptr_t)p - r->base);
    if (u > r->fillUsed) r->fillUsed = u;
}

__attribute__((noinline)) void mk_stack_probe(const char *where)
{
    if (!stackSize || ml_at_interrupt_context()) return;
    uintptr_t sp;
    __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
    uint32_t left = (uint32_t)OSKernelStackRemaining();
    if (left >= stackSize) return;
    uint32_t used = stackSize - left;
    uint64_t tid = thread_tid(current_thread());
    StackRec *r = stackRecOf(tid, true);
    if (!r) return;
    if (!r->base) { stackFill(r, sp, left); r->calls = 0; }
    else if ((++r->calls & 255) == 0) stackScan(r);
    if (used < 3072 || used < r->used + 128) return;     // shallow points take no backtrace
    // past three quarters of the stack: said at once on the console (serial), before an overflow takes the log along
    if (used > stackSize / 4 * 3 && r->used <= stackSize / 4 * 3) printf("nvclean: stack: thread %llu %u of %u bytes in %s\n", (unsigned long long)tid, used, stackSize, where);
    r->where = where;
    r->nbt = OSBacktrace(r->bt, 20);
    r->used = used;
}

void mk_stack_check(const char *where)
{
    if (!stackSize || ml_at_interrupt_context()) return;
    StackRec *r = stackRecOf(thread_tid(current_thread()), false);
    if (r && r->base) stackScan(r);
    (void)where;
}

void mk_stack_report(const char *when)
{
    if (!stackSize) return;
    mk_stack_check(when);
    for (int i = 0; i < kStackRecs; i++) {
        StackRec *r = &stackRec[i];
        if (!r->tid) break;
        uint32_t used = r->used, fill = r->fillUsed;
        if (used <= r->told && fill <= r->fillTold) continue;
        r->told = used; r->fillTold = fill;
        char bt[20 * 12 + 1];
        size_t n = 0;
        uintptr_t ref = (uintptr_t)&mk_stack_probe;
        for (uint32_t k = 1; k < r->nbt && n + 13 < sizeof(bt); k++)   // frame 0 is mk_stack_probe itself
        {
            uintptr_t a = (uintptr_t)r->bt[k];
            n += snprintf(bt + n, sizeof(bt) - n, a >= ref ? " +%llx" : " -%llx", (unsigned long long)(a >= ref ? a - ref : ref - a));
        }
        bt[n] = 0;
        mk_log("stack (%s): thread %llu at most %u of %u bytes in a callback (%s), %u counting the kernel's under it;%s",
               when, (unsigned long long)r->tid, used, stackSize, r->where ? r->where : "?", fill, bt);
        mk_trace_pin("stack: thread %llu %u/%u (%s), filled %u", (unsigned long long)r->tid, used, stackSize,
                     r->where ? r->where : "?", fill);
    }
}

uint64_t mk_thread_id(void) { return thread_tid(current_thread()); }
uint32_t mk_cpu_number(void) { return 0; }

uint32_t mk_cpu_count(void)
{
    static uint32_t n;
    if (!n) {
        int v = 0;
        size_t len = sizeof(v);
        n = (sysctlbyname("hw.logicalcpu", &v, &len, nullptr, 0) == 0 && v > 0) ? (uint32_t)v : 1;
    }
    return n;
}

uint64_t mk_memory_size(void)
{
    uint64_t v = 0;
    size_t len = sizeof(v);
    return sysctlbyname("hw.memsize", &v, &len, nullptr, 0) == 0 ? v : 0;
}

mk_mutex *mk_mutex_alloc(void) { return (mk_mutex *)lck_mtx_alloc_init(grp, LCK_ATTR_NULL); }
void mk_mutex_free(mk_mutex *m) { if (m) lck_mtx_free((lck_mtx_t *)m, grp); }
void mk_mutex_lock(mk_mutex *m) { mk_stack_probe("lock"); lck_mtx_lock((lck_mtx_t *)m); }
int mk_mutex_trylock(mk_mutex *m) { return lck_mtx_try_lock((lck_mtx_t *)m) ? 1 : 0; }
void mk_mutex_unlock(mk_mutex *m) { lck_mtx_unlock((lck_mtx_t *)m); }

int mk_mutex_sleep(mk_mutex *m, void *ev, uint64_t timeout_us)
{
    wait_result_t r;
    if (timeout_us) {
        uint64_t deadline;
        // the interval in units of scale_factor nanoseconds: microseconds
        clock_interval_to_deadline((uint32_t)(timeout_us > 0xffffffffULL ? 0xffffffffULL : timeout_us), NSEC_PER_USEC,
                                   &deadline);
        r =lck_mtx_sleep_deadline((lck_mtx_t *)m, LCK_SLEEP_DEFAULT, (event_t)ev, THREAD_UNINT, deadline);
    } else {
        r = lck_mtx_sleep((lck_mtx_t *)m, LCK_SLEEP_DEFAULT, (event_t)ev, THREAD_UNINT);
    }
    return r == THREAD_AWAKENED ? 1 : 0;
}

SYSCTL_DECL(_debug);
static struct sysctl_oid testOid;
static void (*testChanged)(void);
static int testSwitch(struct sysctl_oid *oid, void *arg, int, struct sysctl_req *req)
{
    int n = (int)*(volatile uint32_t *)arg, err = sysctl_handle_int(oid, &n, 0, req);
    if (err || !req->newptr) return err;
    *(volatile uint32_t *)arg = (uint32_t)n;
    if (testChanged) testChanged();
    return 0;
}
void mk_test_switch(const char *name, volatile uint32_t *value, void (*changed)(void))
{
    if (testOid.oid_arg1) { sysctl_unregister_oid(&testOid); testOid.oid_arg1 = nullptr; }
    if (!value) return;
    testChanged = changed;
    testOid.oid_parent = &sysctl__debug_children;
    testOid.oid_number = OID_AUTO;
    testOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    testOid.oid_name = name;
    testOid.oid_handler = testSwitch;
    testOid.oid_fmt = "I";
    testOid.oid_descr = "tests: which made-up screens have a monitor";
    testOid.oid_version = SYSCTL_OID_VERSION;
    testOid.oid_arg1 = (void *)value;
    sysctl_register_oid(&testOid);
}
void mk_wakeup(void *ev, int all) { thread_wakeup_prim((event_t)ev, all ? FALSE : TRUE, THREAD_AWAKENED); }

mk_rwlock *mk_rw_alloc(void) { return (mk_rwlock *)lck_rw_alloc_init(grp, LCK_ATTR_NULL); }
void mk_rw_free(mk_rwlock *l) { if (l) lck_rw_free((lck_rw_t *)l, grp); }
void mk_rw_read(mk_rwlock *l) { lck_rw_lock_shared((lck_rw_t *)l); }
void mk_rw_write(mk_rwlock *l) { lck_rw_lock_exclusive((lck_rw_t *)l); }
int mk_rw_try_read(mk_rwlock *l) { return lck_rw_try_lock((lck_rw_t *)l, LCK_RW_TYPE_SHARED) ? 1 : 0; }
int mk_rw_try_write(mk_rwlock *l) { return lck_rw_try_lock((lck_rw_t *)l, LCK_RW_TYPE_EXCLUSIVE) ? 1 : 0; }
void mk_rw_unlock_read(mk_rwlock *l) { lck_rw_unlock_shared((lck_rw_t *)l); }
void mk_rw_unlock_write(mk_rwlock *l) { lck_rw_unlock_exclusive((lck_rw_t *)l); }

// Timers on thread calls. thread_call_cancel does not wait for a running call, and a call may free itself: the
// running call holds its own reference until it returns.
struct mk_timer { thread_call_t tc; mk_thread_fn *fn; void *arg; };

static void timerMain(thread_call_param_t p0, thread_call_param_t)
{
    mk_timer *t = (mk_timer *)p0;
    mk_stack_run(MK_STACK_TIMER, t->fn, t->arg);     // may free t
}

mk_timer *mk_timer_alloc(mk_thread_fn *fn, void *arg)
{
    mk_timer *t = (mk_timer *)IOMallocZero(sizeof(*t));
    if (!t) return nullptr;
    t->fn = fn;
    t->arg = arg;
    t->tc = thread_call_allocate_with_options(timerMain, t, THREAD_CALL_PRIORITY_KERNEL, 0);
    if (!t->tc) { IOFree(t, sizeof(*t)); return nullptr; }
    return t;
}

void mk_timer_arm(mk_timer *t, uint64_t us)
{
    if (!us) { thread_call_enter(t->tc); return; }
    uint64_t deadline;
    nanoseconds_to_absolutetime(us * 1000, &deadline);
    thread_call_enter_delayed(t->tc, mach_absolute_time() + deadline);
}

int mk_timer_cancel(mk_timer *t) { return thread_call_cancel(t->tc) ? 1 : 0; }
void mk_timer_cancel_wait(mk_timer *t)
{
    if (ml_get_interrupts_enabled()) thread_call_cancel_wait(t->tc);
    else thread_call_cancel(t->tc);         // under a spin lock: waiting would panic
}

void mk_timer_free(mk_timer *t)
{
    if (!t) return;
    thread_call_cancel(t->tc);
    if (!thread_call_free(t->tc)) {
        mk_log("timer %p was armed again while being freed: kept", t);
        return;                 // it is going to run, and timerMain reads t
    }
    IOFree(t, sizeof(*t));
}

// ---- PCI -------------------------------------------------------------------------------------------------------
mk_pci *mk_pci_find(uint32_t domain, uint8_t bus, uint8_t dev, uint8_t fn)
{
    IOPCIDevice *found = nullptr;
    OSDictionary *match = IOService::serviceMatching("IOPCIDevice");
    if (!match) return nullptr;
    OSIterator *it = IOService::getMatchingServices(match);
    match->release();
    if (!it) return nullptr;
    while (OSObject *o = it->getNextObject()) {
        IOPCIDevice *p = OSDynamicCast(IOPCIDevice, o);
        if (p && p->getBusNumber() == bus && p->getDeviceNumber() == dev && p->getFunctionNumber() == fn) {
            found = p;
            found->retain();
            break;
        }
    }
    it->release();
    return (mk_pci *)found;
}

void mk_pci_put(mk_pci *p) { if (p) ((IOPCIDevice *)p)->release(); }

// Config space, width in bytes. RM reaches the GPU and the bridges above it here; each access goes to the trace,
// since a config access the platform does not complete stops the machine.
static bool pciArgsOk(IOPCIDevice *d, uint32_t off, int width, const char *what)
{
    if ((width == 1 || width == 2 || width == 4) && off < 4096 && (off & (uint32_t)(width - 1)) == 0) return true;
    mk_trace_error("pci %s %02x:%02x.%x +0x%x width %d refused (unaligned or out of range)", what,
                   d->getBusNumber(), d->getDeviceNumber(), d->getFunctionNumber(), off, width);
    return false;
}

uint32_t mk_pci_read(mk_pci *p, uint32_t off, int width)
{
    IOPCIDevice *d = (IOPCIDevice *)p;
    if (!pciArgsOk(d, off, width, "read")) return ~0u;
    uint32_t v;
    switch (width) {
    case 1: v = d->configRead8((IOByteCount)off); break;
    case 2: v = d->configRead16((IOByteCount)off); break;
    default: v = d->configRead32((IOByteCount)off); break;
    }
    // 0xbc and 0xc0 are the mailbox through which RM reads the card's UUID (src/nvos/gpu.c): the record goes into reports, that must not
    const bool uuid = off >= 0xbc && off < 0xc4;
    mk_trace("pci rd%d %02x:%02x.%x +0x%03x = 0x%x%s", width * 8, d->getBusNumber(), d->getDeviceNumber(),
             d->getFunctionNumber(), off, uuid ? 0 : v, uuid ? " (value left out)" : "");
    return v;
}

void mk_pci_write(mk_pci *p, uint32_t off, uint32_t val, int width)
{
    IOPCIDevice *d = (IOPCIDevice *)p;
    if (!pciArgsOk(d, off, width, "write")) return;
    mk_trace("pci wr%d %02x:%02x.%x +0x%03x <- 0x%x", width * 8, d->getBusNumber(), d->getDeviceNumber(),
             d->getFunctionNumber(), off, val);
    switch (width) {
    case 1: d->configWrite8((IOByteCount)off, (UInt8)val); break;
    case 2: d->configWrite16((IOByteCount)off, (UInt16)val); break;
    default: d->configWrite32((IOByteCount)off, val); break;
    }
}

uint8_t mk_inb(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
uint16_t mk_inw(uint16_t port) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
uint32_t mk_inl(uint16_t port) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }
void mk_outb(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }
void mk_outw(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port)); }
void mk_outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(port)); }

// ---- platform --------------------------------------------------------------------------------------------------
// The screen as the firmware handed it over. Kept from the first call: once the native mode is lit the platform's
// console points at the new surface, and the resource manager asks about the firmware's.
static mk_screen bootScreen;
static bool bootScreenKnown;

// ---- who may draw on the boot screen ---------------------------------------------------------------------------
// RM needs BAR1 quiet while it and GSP switch it to virtual mode (osapi.c, rm_init_adapter; kbusBar1InstBlkBind_TU102
// on requests during a bind). kPEDisableScreen stops the kernel's text, cursor and progress drawing under the locks
// they draw with, so none is in flight when it returns. WindowServer draws through its own mapping, which it gets only
// by opening the framebuffer: that open waits.
//
// screenLock guards all of this, so that an open and the start see each other in one order: either the open waits for the
// start, or the start finds the framebuffer open and leaves the card alone.
static unsigned screenHolds;
static uint64_t screenHeldNs;
static bool screenPending, screenOpened, screenWaiting;
static bool screenTaken;        // screenResume gave the text console the new screen
static PE_Video screenNew;
static bool screenMove;

// 0 when nothing draws any more; -1, with nothing held, when the framebuffer is open already.
void mk_screen_hold_asleep(void)
{
    if (!screenLock) return;
    IOLockLock(screenLock);
    if (screenHolds++ == 0) {
        IOService::getPlatform()->setConsoleInfo(nullptr, kPEDisableScreen);
        screenHeldNs = mk_now_ns();
    }
    IOLockUnlock(screenLock);
    IOSleep(20);            // writes still in other CPUs' write-combining buffers
}

int mk_screen_hold(void)
{
    if (!screenLock) return 0;
    IOLockLock(screenLock);
    if (!screenHolds && screenOpened) { IOLockUnlock(screenLock); return -1; }
    bool first = screenHolds++ == 0;
    if (first) {
        IOService::getPlatform()->setConsoleInfo(nullptr, kPEDisableScreen);
        screenHeldNs = mk_now_ns();
    }
    IOLockUnlock(screenLock);
    if (!first) return 0;
    mk_trace_pin("boot screen: drawing stopped");
    IOSleep(20);        // writes still in other CPUs' write-combining buffers
    picture_keep();
    return 0;
}

// With screenLock held. The console moves the way IOFramebuffer moves it (findConsole): release and enable with the
// new surface's virtual address and geometry. (kPEBaseAddressChange would keep the old width and pitch, and takes a
// physical address only with bit 0 set.) If nobody has the framebuffer open or is opening it, the text console then
// takes the screen again; otherwise IOFramebuffer does what comes next.
static void screenResume(void)
{
    IOPlatformExpert *pe = IOService::getPlatform();
    if (!screenMove) { pe->setConsoleInfo(nullptr, kPEEnableScreen); return; }
    screenMove = false;
    // First without the new geometry, so that the text buffers are freed while it is still the old one: given both at
    // once, xnu resets the tab stops for the new width in the buffer of the old width (gc_initialize, gc_reset_tabs)
    // and writes past its end when the new screen is wider.
    pe->setConsoleInfo(nullptr, kPEReleaseScreen);
    pe->setConsoleInfo(&screenNew, kPEReleaseScreen);
    pe->setConsoleInfo(&screenNew, kPEEnableScreen);
    if (!screenWaiting && !screenOpened) {
        pe->setConsoleInfo(nullptr, kPEAcquireScreen);
        screenTaken = true;
    }
}

void mk_screen_release(void)
{
    if (!screenLock) return;
    IOLockLock(screenLock);
    bool last = screenHolds && --screenHolds == 0, moved = screenMove;
    if (last) screenResume();
    IOLockUnlock(screenLock);
    if (last) mk_trace_pin("%s screen: drawing allowed again after %llu ms", moved ? "new" : "boot",
                           (mk_now_ns() - screenHeldNs) / 1000000);
}

// No tracing here: the stuck thread may be inside a record write.
void mk_screen_force_release(void)
{
    if (!screenLock) return;
    IOLockLock(screenLock);
    if (screenHolds) {
        screenHolds = 0;
        screenMove = false;
        screenResume();
    }
    screenPending = false;
    IOLockWakeup(screenLock, &screenPending, false);
    IOLockUnlock(screenLock);
}

void screen_move(const PE_Video *v)
{
    IOLockLock(screenLock);
    screenNew = *v;
    screenMove = true;
    IOLockUnlock(screenLock);
}

bool screen_is_open(void) { return screenOpened; }


static uint32_t startLimit = 100;
void mk_start_limit(uint32_t seconds) { startLimit = seconds; }

uint32_t mk_start_limit_s(void)
{
    uint64_t s = mk_boot_arg("nvc_timeout", startLimit);
    return s < 10 ? 10 : s > 3600 ? 3600 : (uint32_t)s;
}

void screen_start_pending(bool on)
{
    if (!screenLock) return;
    IOLockLock(screenLock);
    screenPending = on;
    if (!on) IOLockWakeup(screenLock, &screenPending, false);
    IOLockUnlock(screenLock);
}

static volatile bool screenWanted;     // WindowServer, or another program, has asked for the framebuffer
bool screen_wanted(void) { return screenWanted; }

// With screenLock held: waits until the start is over; is it? It ends by itself: once drawing is stopped, by its time limit.
// Before that it waits for the Data volume, at most 30 s once someone waits here, and sets the resource manager up. The two limits here only back that up.
static bool screenWaitStart(uint64_t t0)
{
    uint64_t deadline;
    while (screenPending) {
        uint64_t since = screenHolds ? screenHeldNs : t0, max = screenHolds ? mk_start_limit_s() + 15 : 90;
        if (mk_now_ns() - since > max * 1000000000ULL) break;
        clock_interval_to_deadline(1000, NSEC_PER_MSEC, &deadline);
        IOLockSleepDeadline(screenLock, &screenPending, deadline, THREAD_UNINT);
    }
    return !screenPending;
}

// Nothing is open or being opened yet, so the text console may still take the new screen: IOFramebuffer makes it give that up
// when the open comes.
void screen_client_wait(void)
{
    if (!screenLock) return;
    uint64_t t0 = mk_now_ns();
    IOLockLock(screenLock);
    screenWanted = true;
    bool waits = screenPending && !screenOpened, over = true;
    if (waits) {
        IOLockUnlock(screenLock);
        mk_trace_pin("framebuffer client: waiting for the GPU start");
        IOLockLock(screenLock);
        over = screenWaitStart(t0);
    }
    IOLockUnlock(screenLock);
    if (!waits) return;
    uint64_t ms = (mk_now_ns() - t0) / 1000000;
    if (over) mk_trace_pin("framebuffer client: went on after %llu ms", ms);
    else mk_trace_pin_error("framebuffer client: the GPU start is not over after %llu ms, going on", ms);
    mk_log("framebuffer client: came before the display, waited %llu ms", ms);
}

// An open that goes on without the start makes mk_screen_hold refuse, so the start cannot begin under a WindowServer that draws.
void screen_opening(void)
{
    if (!screenLock) return;
    uint64_t t0 = mk_now_ns();
    IOLockLock(screenLock);
    bool waits = screenWaiting = screenPending;
    if (waits) {
        IOLockUnlock(screenLock);
        mk_trace_pin("framebuffer open: waiting for the GPU start");
        IOLockLock(screenLock);
    }
    bool over = screenWaitStart(t0), taken = screenTaken;
    screenOpened = true;
    screenWaiting = screenTaken = false;
    // IOFramebuffer gave the text console up before it came here (newUserClient). If the new screen was handed over in
    // between, the console took it again and would write over the desktop: give it up once more.
    if (taken) IOService::getPlatform()->setConsoleInfo(nullptr, kPEReleaseScreen);
    IOLockUnlock(screenLock);
    if (!waits) mk_trace_pin("framebuffer open: no GPU start running%s", taken ? "; text console released" : "");
    else if (over) mk_trace_pin("framebuffer open: went on after %llu ms%s", (mk_now_ns() - t0) / 1000000,
                                taken ? "; text console released" : "");
    else mk_trace_pin_error("framebuffer open: the GPU start is not over after %llu ms, going on", (mk_now_ns() - t0) / 1000000);
}

int mk_boot_screen(mk_screen *s)
{
    static bool bootScreenBad;
    if (bootScreenBad) return 0;
    if (!bootScreenKnown) {
        PE_Video v = {};
        if (IOService::getPlatform()->getConsoleInfo(&v) != kIOReturnSuccess || !v.v_baseAddr) return 0;
        // A boot display without a linear framebuffer (a blt-only GOP, or none) leaves the console info unset: the
        // fields are whatever was there. Only a plausible framebuffer is used, or printed.
        uint64_t w = v.v_width, h = v.v_height, d = v.v_depth, pitch = v.v_rowBytes;
        if ((d != 8 && d != 16 && d != 24 && d != 32) || !w || !h || w > 16384 || h > 16384 || pitch < w * d / 8 ||
            pitch > 16384 * 4 || ((uint64_t)v.v_baseAddr & ~1ULL) >> 52) {
            bootScreenBad = true;
            mk_log("the boot display has no linear framebuffer this driver can use (console info not plausible)");
            return 0;
        }
        bootScreen.base = (uint64_t)v.v_baseAddr & ~1ULL;
        bootScreen.width = (uint32_t)w;
        bootScreen.height = (uint32_t)h;
        bootScreen.depth = (uint32_t)d;
        bootScreen.pitch = (uint32_t)pitch;
        bootScreenKnown = true;
    }
    *s = bootScreen;
    return 1;
}

// The memory BARs of the graphics devices other than `card`. The registry is walked, not matched: a device that is not registered yet counts too.
static unsigned otherDisplayBars(IOPCIDevice *card, AddrRange *out, unsigned max)
{
    unsigned n = 0;
    IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively);
    OSOrderedSet *all = it ? it->iterateAll() : nullptr;        // starts again by itself when the registry changes
    for (unsigned i = 0; all && i < all->getCount(); i++) {
        IOPCIDevice *p = OSDynamicCast(IOPCIDevice, all->getObject(i));
        if (!p || p == card || p->configRead32(kIOPCIConfigRevisionID) >> 24 != 0x03) continue;
        for (unsigned m = 0; m < p->getDeviceMemoryCount() && n < max; m++) {
            IODeviceMemory *mem = p->getDeviceMemoryWithIndex(m);
            if (mem) out[n++] = { mem->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), mem->getLength() };
        }
    }
    OSSafeReleaseNULL(all);
    OSSafeReleaseNULL(it);
    return n;
}

bool mk_other_display(IOPCIDevice *card)
{
    AddrRange r;
    return otherDisplayBars(card, &r, 1) != 0;
}

void mk_boot_screen_rebase(IOPCIDevice *card, uint64_t bar1, uint64_t size)
{
    mk_screen sc;
    if (!mk_boot_screen(&sc)) return;
    mk_trace_pin("boot screen from the platform: 0x%llx %ux%u %u bpp pitch %u", sc.base, sc.width, sc.height, sc.depth,
                 sc.pitch);
    if (sc.base >= bar1 && sc.base < bar1 + size) return;
    if (!cutAddress(sc.base, bar1, size, nullptr, 0)) return;
    AddrRange others[32];
    const uint64_t whole = cutAddress(sc.base, bar1, size, others, otherDisplayBars(card, others, 32));
    if (!whole) {
        mk_trace_pin("boot screen 0x%llx is another graphics card's, not the low half of BAR1's 0x%llx", sc.base, bar1);
    } else {
        bootScreen.base = whole;
        mk_trace_pin_error("boot screen 0x%llx is the low half of 0x%llx in BAR1: using the full address", sc.base,
                       bootScreen.base);
    }
}

// IOPMPowerSource (AppleSmartBattery and other battery drivers): "ExternalConnected". No such service: no battery.
int mk_on_mains(void)
{
    int mains = 1;
    OSDictionary *m = IOService::serviceMatching("IOPMPowerSource");
    OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
    while (OSObject *o = it ? it->getNextObject() : nullptr) {
        IOService *s = OSDynamicCast(IOService, o);
        OSBoolean *b = s ? OSDynamicCast(OSBoolean, s->getProperty("ExternalConnected")) : nullptr;
        if (b && b->isFalse()) mains = 0;
    }
    OSSafeReleaseNULL(it);
    OSSafeReleaseNULL(m);
    return mains;
}

void mk_random(void *buf, size_t n) { read_random(buf, (u_int)n); }

void mk_os_version(uint32_t *major, uint32_t *minor, uint32_t *build)
{
    *major = (uint32_t)version_major;
    *minor = (uint32_t)version_minor;
    *build = (uint32_t)version_revision;
}
