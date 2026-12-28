/*
 * copycheck.cpp: the card's copy of a picture (src/kext/cardcopy.cpp as it is) on the build machine, with a card that is late, one that
 * loses the channel and one that never answers. Late isn't broken: another program's draw holds the engine for up to a second.
 * SPDX-License-Identifier: MIT
 */
#include "kern.h"
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#ifndef kIOMemoryMapperNone
#define kIOMemoryMapperNone 0
#endif
static void IODelay(unsigned us) { usleep(us); }
#include "../../src/kext/cardcopy.cpp"
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(task_t, IOOptionBits, uint64_t, uint64_t) { return nullptr; }

int test_tasks;
uid_t test_uid;
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "copycheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
#include "speed.h"

void *kern_alloc(size_t n) { return calloc(1, n); }
void kern_free(void *p, size_t) { free(p); }
struct IOLock { pthread_mutex_t m; };
IOLock *IOLockAlloc(void) { IOLock *l = (IOLock *)malloc(sizeof(IOLock)); pthread_mutex_init(&l->m, nullptr); return l; }
void IOLockFree(IOLock *l) { pthread_mutex_destroy(&l->m); free(l); }
void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); }
void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->m); }
void IOSleep(unsigned ms) { usleep(ms * 1000); }
void IOBufferMemoryDescriptor::free() {}
void IOMemoryDescriptor::free() { ::free(bytes); this->~IOMemoryDescriptor(); ::free(this); }
bool IOMemoryDescriptor::wireUser(int) { return true; }      // memory of a program (BO_FROM_USER): no copy goes there
void IOMemoryDescriptor::unwireUser() {}

/* the card: a copy pushed now is done `late` ms later (0: never), or its channel is lost after `lost` ms */
static uint64_t pushed, seqs, late, lost;
static int bosAt;
static uint64_t boVa;
extern "C" {
uint64_t mk_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
uint64_t mk_boot_arg(const char *, uint64_t def) { return def; }
void mk_log(const char *, ...) {}
uint32_t nvc_accel_limit_ms(void) { return 1000; }
int nvc_accel_ready(void) { return 1; }
int nvc_accel_chan_push(nvc_accel_chan *, const struct agpu_exec_push *, uint32_t, uint64_t *seq) { pushed = mk_now_ns(); *seq = ++seqs; return 0; }
static int awayMs;      // once: this thread doesn't run for so long while the copy is out
uint64_t nvc_accel_chan_completed(nvc_accel_chan *) { if (awayMs) { usleep(awayMs * 1000); awayMs = 0; } return late && mk_now_ns() - pushed >= late * 1000000 ? seqs : seqs - 1; }
int nvc_accel_chan_error(nvc_accel_chan *) { return lost && mk_now_ns() - pushed >= lost * 1000000; }
/* not called here: they belong to making the copy and its slots */
int nvc_accel_open(nvc_accel_conn **out) { return -1; }
void nvc_accel_close(nvc_accel_conn *c) {  }
int nvc_accel_vm_init(nvc_accel_conn *c, uint64_t kernel_addr, uint64_t kernel_size) { return -1; }
int nvc_accel_bo_lit(nvc_accel_conn *c, int, nvc_accel_bo **out, uint64_t *size) { return -1; }
int nvc_accel_bo_at(nvc_accel_conn *from, uint64_t va, uint64_t size, nvc_accel_conn *c, nvc_accel_bo **out, uint64_t *off) { bosAt++; boVa = va; return -1; }
int nvc_accel_bo_pages(nvc_accel_conn *c, const uint64_t *phys, uint64_t npages, int cached, nvc_accel_bo **out) { return -1; }
void nvc_accel_bo_free(nvc_accel_conn *c, nvc_accel_bo *bo) {  }
int nvc_accel_map(nvc_accel_conn *c, nvc_accel_bo *bo, uint64_t bo_offset, uint64_t va, uint64_t size, uint32_t kind) { return -1; }
static int unmapped;
int nvc_accel_unmap(nvc_accel_conn *c, uint64_t va, uint64_t size) { unmapped++; return 0; }
int nvc_accel_class_list(nvc_accel_conn *c, uint32_t engines, uint32_t *classes, uint32_t max, uint32_t *n) { return -1; }
int nvc_accel_chan_alloc(nvc_accel_conn *c, uint32_t runlist, const uint32_t *classes, const uint32_t *subchannels, uint32_t n, int first, nvc_accel_chan **out) { return -1; }
void nvc_accel_chan_free(nvc_accel_conn *c, nvc_accel_chan *ch) {  }
void nvc_accel_chan_dump(nvc_accel_chan *, const char *) {}
}

static int asked;
void nvc_card_busy(char *out, size_t n) { asked++; strlcpy(out, "somebody", n); }

/* one picture; how long it took in ms */
static bool once(CardCopy *c, uint64_t isLate, uint64_t isLost, uint64_t *ms)
{
    bool twin;
    late = isLate; lost = isLost;
    const uint64_t t = mk_now_ns();
    const bool ok = card_copy(c, 7, nullptr, 0, 64 * 4, 0, &twin);
    *ms = (mk_now_ns() - t) / 1000000;
    CHECK(twin);
    return ok;
}

/* a copy without the parts that need RM: one surface with a twin, so that no pages are asked for */
static void make(CardCopy *c)
{
    static uint32_t words[1024];
    bzero(c, sizeof(*c));
    c->lock = IOLockAlloc();
    c->w = 64; c->h = 16; c->pitch = 256; c->litSize = 4096;
    c->push = OSTypeAlloc(IOBufferMemoryDescriptor); c->push->bytes = (decltype(c->push->bytes))words;
    c->twin[0].sid = 7; c->twin[0].va = kSlotVA; c->twin[0].pitch = 256; c->twin[0].order = 1;
}

int main()
{
    static CardCopy c, silent;
    uint64_t ms;
    make(&c);
    CHECK(once(&c, 1, 0, &ms)); SPEED(ms < 200);
    CHECK(once(&c, 900, 0, &ms) && ms >= 890);              // behind a draw of 0.9 s
    CHECK(once(&c, 2300, 0, &ms) && ms >= 2290);            // behind several programs' first draws
    CHECK(!card_copy_dead(&c));
    // why it was late: behind somebody's draw this thread looked all the time; and one that did not run itself
    uint64_t away = 0;
    char who[32];
    CHECK(card_copy_long(&c, &away, who, sizeof(who)) >= 2290000000ull && !strcmp(who, "somebody") && asked == 2);
    SPEED(away < 200000000ull);
    CHECK(!card_copy_long(&c, &away, who, sizeof(who)) && !*who);
    awayMs = 500;
    CHECK(once(&c, 1, 0, &ms) && ms >= 490 && card_copy_long(&c, &away, who, sizeof(who)) >= 490000000ull && away >= 490000000ull);
    CHECK(once(&c, 1, 0, &ms)); SPEED(ms < 200 && !card_copy_long(&c, &away, who, sizeof(who)) && !away);                 // and the next one is by the card again
    CHECK(!once(&c, 0, 50, &ms) && ms < 1000 && card_copy_dead(&c));       // a lost channel: at once
    /* another size: the twins of the old one are gone, a copy that doesn't fit isn't made; a dead copy keeps its twins mapped */
    static CardCopy r;
    make(&r);
    card_copy_resize(&r, 32, 8, 128);
    CHECK(r.w == 32 && r.h == 8 && r.pitch == 128 && !r.twin[0].sid && unmapped == 1);
    r.twin[0].sid = 7; r.twin[0].order = 1;
    card_copy_resize(&r, 64, 32, 256);
    { bool twin; const uint64_t n = seqs; CHECK(!card_copy(&r, 7, nullptr, 0, 256, 0, &twin) && seqs == n && !r.dead); }
    card_copy_resize(&c, 32, 8, 128);
    CHECK(c.w == 32 && c.twin[0].sid == 7 && c.twin[0].fresh && unmapped == 2);
    card_copy_resize(nullptr, 1, 1, 4);
    /* a twin is taken over by another screen's copy: only a surface it has, only from one that works. Here the card's side always says no */
    static CardCopy a, b;
    make(&a); make(&b);
    b.twin[0].sid = 0;
    CHECK(card_twin_known(&a, 7) && !card_twin_known(&a, 8) && !card_twin_known(&a, 0) && !card_twin_known(&b, 7));
    a.twin[0].size = 0x3000;                                // as a real one: without a size every share is refused, whatever was asked for
    CHECK(card_twin_share(&b, &a, 8) == AGPU_EINVAL && card_twin_share(&b, &a, 0) == AGPU_EINVAL && !bosAt);
    CHECK(card_twin_share(&b, &a, 7) && bosAt == 1 && boVa == kSlotVA && !card_twin_known(&b, 7) && card_twin_known(&a, 7));
    a.dead = true;
    CHECK(card_twin_share(&b, &a, 7) == AGPU_EINVAL && bosAt == 1);
    make(&silent);
    CHECK(!once(&silent, 0, 0, &ms) && ms >= 2900 && ms < 6000 && card_copy_dead(&silent));      // a card that never answers: not for ever
    if (!fails) puts("copycheck: ok");
    return fails != 0;
}
