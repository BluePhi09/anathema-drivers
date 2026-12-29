/*
 * pipecheck.cpp: the display pipe (src/kext/scanpipe.cpp as it is) on the build machine, over threads and with the address
 * sanitizer: frames are shown and the GPU's connections ask about twins while pipes are made and taken away.
 * SPDX-License-Identifier: MIT
 */
#include "kern.h"
#include <atomic>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "../../src/kext/scanpipe.cpp"

int test_tasks;
uid_t test_uid;
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "pipecheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

void *kern_alloc(size_t n) { return calloc(1, n); }
void kern_free(void *p, size_t) { free(p); }
struct IOLock { pthread_mutex_t m; pthread_cond_t c; };
static std::atomic<uint64_t> speed{1};    // the driver's clock runs so many times faster than ours
IOLock *IOLockAlloc(void) { IOLock *l = (IOLock *)malloc(sizeof(IOLock)); pthread_mutex_init(&l->m, nullptr); pthread_cond_init(&l->c, nullptr); return l; }
void IOLockFree(IOLock *l) { pthread_cond_destroy(&l->c); pthread_mutex_destroy(&l->m); free(l); }
void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); }
void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->m); }
void IOLockWakeup(IOLock *l, void *, bool) { pthread_cond_broadcast(&l->c); }
int IOLockSleep(IOLock *l, void *, int) { pthread_cond_wait(&l->c, &l->m); return THREAD_AWAKENED; }
int IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int)
{
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    const uint64_t left = until > mk_now_ns() ? until - mk_now_ns() : 0, at = t.tv_sec * 1000000000ull + t.tv_nsec + left / speed;
    t.tv_sec = at / 1000000000ull; t.tv_nsec = at % 1000000000ull;
    return pthread_cond_timedwait(&l->c, &l->m, &t) ? THREAD_TIMED_OUT : THREAD_AWAKENED;
}
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *out) { *out = mk_now_ns() + (uint64_t)n * scale; }
void IOSleep(unsigned ms) { usleep(ms * 1000 / speed); }
void IOMemoryDescriptor::free() { ::free(bytes); this->~IOMemoryDescriptor(); ::free(this); }
IOMemoryMap *IOMemoryDescriptor::createMappingInTask(task_t, uint64_t, IOOptionBits, uint64_t off, uint64_t) { IOMemoryMap *m = OSTypeAlloc(IOMemoryMap); m->at = bytes + off; return m; }
void IOMemoryMap::free() { OSObject::free(); }
bool IOMemoryDescriptor::wireUser(int) { return true; }
void IOMemoryDescriptor::unwireUser() {}
bool sfr_snapshot(uint32_t, uint64_t, uint64_t, SfrSnapshot *out) { out->n = 0; return false; }
IOReturn sfr_wait(const SfrSnapshot *, uint64_t) { return kIOReturnSuccess; }
uint32_t sfr_penalize(const SfrSnapshot *, uint64_t) { return 0; }
void sfr_release(SfrSnapshot *) {}

/* a card that copies nothing, but whose twins are asked for: its memory is touched, so that a use after the end shows */
struct CardCopy { int asked, head; };
/* several screens: each with its own two surfaces, its own flips and its own card copy, whose twin of one surface is told by its number */
struct Screen { uint8_t *to; int flips, second; bool dead, refuse, refuseShare; std::atomic<uint32_t> twin; int sets, clears, shares; };
static Screen screens[SCAN_PIPES];
static bool many, far;                      // far: the second surface is out of the processor's reach
CardCopy *card_copy_create(int head, uint32_t, uint32_t, uint32_t) { CardCopy *c = (CardCopy *)kern_alloc(sizeof(CardCopy)); c->head = head; return c; }
void card_copy_destroy(CardCopy *c) { if (c) kern_free(c, sizeof(*c)); }
bool card_copy_dead(const CardCopy *c) { return !c || (many && screens[c->head].dead); }
uint64_t card_copy_long(CardCopy *, uint64_t *awayNs, char *who, size_t n) { *awayNs = 0; if (n) *who = 0; return 0; }
void nvc_link_now(uint32_t *gen, uint32_t *lanes) { *gen = 3; *lanes = 16; }
static uint32_t resized;
void card_copy_resize(CardCopy *, uint32_t w, uint32_t h, uint32_t pitch) { resized = w * 1000 + h + pitch; }
static uint8_t *cardTo;                 // set: it does copy, into this surface and the one behind it
static uint64_t cardSecond;
static std::atomic<int> flips, pictureOver, shownSecond;
/* the display: which surface is on the screen, and a flip that is on its way. It can be late, never happen, or happen without a report */
static std::atomic<int> lateMs, dropFlips, dropReports, onScreen, flipTo = -1, unreported, torn;
static std::atomic<uint64_t> flipAt;
static void displayRuns(void) { if (flipTo >= 0 && mk_now_ns() >= flipAt) { onScreen = flipTo.load(); flipTo = -1; } }
static bool flipRefused;
static std::atomic<int> flipMs;             // how long the call for a flip takes
static std::atomic<int> copyMs, copying;     // how long a copy waits behind other programs' draws
static uint64_t limitNs = 3000000000ull;
uint64_t card_copy_limit_ns(void) { return limitNs; }
static const uint8_t kTwinColour = 0x99;     // what a twin holds: never what the surface's pages say
bool card_copy(CardCopy *c, uint32_t sid, IOMemoryDescriptor *md, uint64_t, uint32_t, uint64_t to, bool *twin)
{
    if (many) {
        Screen &s = screens[c->head];
        if (s.dead) return false;
        *twin = s.twin == sid;
        if (*twin) memset(s.to + to, kTwinColour, md->length); else memcpy(s.to + to, md->bytes, md->length);
        return true;
    }
    if (!cardTo) return false; if (copyMs) { copying = 1; usleep(copyMs * 1000); } displayRuns(); torn += onScreen == (to ? 1 : 0); memcpy(cardTo + to, md->bytes, md->length); return true; }
void picture_over(void) { pictureOver++; }
int card_twin_set(CardCopy *c, const void *, uint32_t sid, nvc_accel_conn *, uint64_t, uint64_t, uint32_t)
{
    if (many) { Screen &s = screens[c->head]; s.sets++; if (s.refuse) return -12; s.twin = sid; return 0; }
    __atomic_add_fetch(&c->asked, 1, __ATOMIC_RELAXED); return 0; }
void card_twin_clear(CardCopy *c, const void *, uint32_t sid)
{
    if (many) { Screen &s = screens[c->head]; s.clears++; if (!sid || s.twin == sid) s.twin = 0; return; }
    __atomic_add_fetch(&c->asked, 1, __ATOMIC_RELAXED); }
bool card_twin_is_set(CardCopy *c, uint32_t sid)
{
    if (many) return screens[c->head].twin == sid;
    __atomic_add_fetch(&c->asked, 1, __ATOMIC_RELAXED); return true; }
bool card_twin_stale(CardCopy *c, uint32_t sid) { return many && sid && screens[c->head].twin == sid; }
bool card_twin_known(const CardCopy *c, uint32_t sid) { return many && sid && screens[c->head].twin == sid; }
int card_twin_share(CardCopy *c, CardCopy *from, uint32_t sid)
{
    Screen &s = screens[c->head];
    s.shares++;
    if (s.refuseShare || screens[from->head].twin != sid) return -12;
    s.twin = sid;
    return 0;
}

extern "C" {
static uint64_t realNs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
uint64_t mk_now_ns(void) { return realNs() * speed; }
uint64_t mk_boot_arg(const char *n, uint64_t def) { return !strcmp(n, "nvc_pipecopy") ? 1 : def; }
static std::atomic<int> saidGivenUp, saidLate;
void mk_log(const char *f, ...) { if (strstr(f, "given up (number")) saidGivenUp++; if (strstr(f, "came late")) saidLate++; }
void mk_console(const char *, ...) {}
struct go { mk_thread_fn *fn; void *arg; };
static void *run(void *p) { go g = *(go *)p; free(p); g.fn(g.arg); return nullptr; }
int mk_thread_start(mk_thread_fn *fn, void *arg)
{
    go *g = (go *)malloc(sizeof(*g)); g->fn = fn; g->arg = arg;
    pthread_t t; const int e = pthread_create(&t, nullptr, run, g);
    if (!e) pthread_detach(t);
    return e;
}
uint64_t nvc_head_second(int) { return cardSecond; }
int nvc_head_second_near(int) { return cardSecond && !far; }
int nvc_head_flip(int head, int second)
{
    if (many) { screens[head].flips++; screens[head].second = second; return 0; }
    if (flipRefused || !cardSecond) return -1;
    if (flipMs) usleep(flipMs * 1000);
    displayRuns();
    flips++; shownSecond = second; unreported = 0;
    if (dropFlips) { dropFlips--; unreported = 1; return 0; }
    if (dropReports) { dropReports--; unreported = 1; }
    flipAt = mk_now_ns() + lateMs * 1000000ull;
    flipTo = second;
    return 0;
}
int nvc_head_flip_pending(int) { if (many) return cardSecond ? 0 : -1; displayRuns(); return !cardSecond ? -1 : unreported || flipTo >= 0; }
void nvc_head_flip_forget(int) { unreported = 0; }
}

static std::atomic<bool> over;
static void *asks(void *task)
{
    uint64_t state;
    while (!over) { scan_twin(task, 7, AGPU_TWIN_QUERY, nullptr, 0, 0, 0, &state); scan_twin_gone(task); scan_busy(task, 7, 5, true); scan_busy(task, 7, 5, false); }
    return nullptr;
}

static uint32_t eight[4][2][64 * 16];
static const uint32_t kPic = sizeof eight[0][0];
static uint8_t onIt(int head) { return ((uint8_t *)eight[head][screens[head].second])[500]; }
static void screenPipe0(int head, void *to)
{
    Screen &s = screens[head];
    s.to = (uint8_t *)to;
    s.flips = s.second = s.sets = s.clears = s.shares = 0;
    s.dead = s.refuse = s.refuseShare = false;
    s.twin = 0;
}
static ScanPipe *screenPipe(int head)
{
    screenPipe0(head, eight[head]);
    memset(eight[head], 0x11 * (head + 1), sizeof eight[head]);
    return scan_create(head, eight[head], 64, 16, 256);
}
static void give(ScanPipe *p, uint32_t sid, uint8_t colour, uint32_t bytes = kPic)
{
    IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
    md->length = bytes;
    md->bytes = (uint8_t *)malloc(bytes);
    memset(md->bytes, colour, bytes);
    AnaScanoutFrame f = {};
    f.sid = sid; f.w = 64; f.h = bytes / 256; f.stride = 256; f.format = 0x42475241; f.md = md; f.surface = md;
    CHECK(scan_show(p, &f) == kIOReturnSuccess);
    const uint64_t t0 = mk_now_ns();
    while (!scan_done(p, f.seq) && mk_now_ns() - t0 < 1000000000ull) usleep(20);
    CHECK(scan_done(p, f.seq));
    md->release();
}

/* several screens on one card */
static void severalScreens(const void *server)
{
    uint64_t state = 0, mark = 0;
    nvc_accel_conn *const conn = nullptr;
    const auto twin = [&](uint32_t op, uint32_t sid = 7) { return scan_twin(server, sid, op, conn, 0x1000, kPic, 256, &state); };
    many = true; cardSecond = kPic; pictureOver = 0;
    CHECK(!scan_create(SCAN_PIPES, eight[0], 64, 16, 256) && !scan_create(-1, eight[0], 64, 16, 256));
    ScanPipe *p[4];
    for (int i = 0; i < 4; i++) p[i] = screenPipe(i);

    /* each its own pictures and flips; the picture from the start is over with the first screen's, not with another's */
    give(p[2], 12, 0x42);
    CHECK(onIt(2) == 0x42 && screens[2].flips == 1 && !screens[0].flips && !screens[1].flips && onIt(0) == 0x11 && onIt(1) == 0x22 && !pictureOver);
    give(p[0], 10, 0x40);
    CHECK(onIt(0) == 0x40 && onIt(2) == 0x42 && pictureOver == 1);
    for (int i = 0; i < 4; i++) { give(p[i], 20 + i, 0x50 + i); give(p[i], 30 + i, 0x60 + i); }
    for (int i = 0; i < 4; i++) CHECK(onIt(i) == 0x60 + i && scan_shown(p[i]) == (i == 0 || i == 2 ? 3 : 2));

    /* a surface that two screens show has its twin on both, and on no other */
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && !state);
    CHECK(twin(AGPU_TWIN_SET) == kIOReturnNotReady);
    give(p[1], 7, 0x31); give(p[3], 7, 0x31);
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && state == AGPU_TWIN_SHOWN);
    CHECK(twin(AGPU_TWIN_SET) == kIOReturnSuccess && state == (AGPU_TWIN_SHOWN | AGPU_TWIN_IS_SET));
    CHECK(screens[1].twin == 7 && screens[3].twin == 7 && !screens[0].sets && !screens[2].sets);
    give(p[1], 7, 0x32);
    CHECK(onIt(1) == kTwinColour && onIt(3) == 0x31);
    /* it comes to a third one: from the twin there as well, not from its pages */
    give(p[0], 7, 0x33);
    CHECK(onIt(0) == kTwinColour && screens[0].shares == 1 && screens[0].twin == 7);
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && state == (AGPU_TWIN_SHOWN | AGPU_TWIN_IS_SET));
    /* one that can't have it keeps its last picture, never the old pages; and the owner is told, until it has given the twin back */
    screens[2].refuseShare = true;
    give(p[2], 7, 0x34);
    CHECK(onIt(2) == 0x62 && screens[2].shares == 1);
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && !state);
    CHECK(twin(AGPU_TWIN_QUERY, 31) == kIOReturnSuccess && state == AGPU_TWIN_SHOWN);           // another surface: as ever
    give(p[2], 32, 0x62);                           // also one that this very screen shows: its twin is not refused for surface 7's sake
    CHECK(twin(AGPU_TWIN_QUERY, 32) == kIOReturnSuccess && state == AGPU_TWIN_SHOWN);
    scan_server(server);                            // a new server's surface 7 is another one
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && state == (AGPU_TWIN_SHOWN | AGPU_TWIN_IS_SET));
    give(p[2], 7, 0x34);
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && !state);
    CHECK(twin(AGPU_TWIN_CLEAR) == kIOReturnSuccess);
    for (int i = 0; i < 4; i++) CHECK(!screens[i].twin);
    give(p[2], 7, 0x35);
    CHECK(onIt(2) == 0x35 && twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && state == AGPU_TWIN_SHOWN);
    /* given back: also on a screen that has not shown it for a while. The number may be another surface's next, whose picture isn't in there */
    CHECK(twin(AGPU_TWIN_SET) == kIOReturnSuccess && screens[0].twin == 7 && screens[2].twin == 7);
    IOLockLock(p[0]->lock);
    for (auto &s : p[0]->shown) if (s.sid == 7) s.at -= 11000000000ULL;
    IOLockUnlock(p[0]->lock);
    CHECK(twin(AGPU_TWIN_CLEAR) == kIOReturnSuccess && !screens[0].twin && !screens[2].twin);
    give(p[0], 7, 0x37);
    CHECK(onIt(0) == 0x37);
    /* one refuses it: none has it */
    screens[2].refuse = true;
    CHECK(twin(AGPU_TWIN_SET) == kIOReturnNoResources && !state);
    for (int i = 0; i < 4; i++) CHECK(!screens[i].twin);
    screens[2].refuse = false;
    /* a screen whose copy is dead gets its picture from the pages: they must be right, for all */
    CHECK(twin(AGPU_TWIN_SET) == kIOReturnSuccess && screens[0].twin == 7 && screens[2].twin == 7);
    screens[3].dead = true;
    CHECK(twin(AGPU_TWIN_QUERY) == kIOReturnSuccess && !state);
    CHECK(twin(AGPU_TWIN_CLEAR) == kIOReturnSuccess && !screens[0].twin && !screens[3].twin);
    give(p[3], 7, 0x36);
    CHECK(onIt(3) == 0x36);
    screens[3].dead = false;
    CHECK(twin(AGPU_TWIN_SET) == kIOReturnSuccess && screens[3].twin == 7);
    scan_twin_gone(server);
    for (int i = 0; i < 4; i++) CHECK(!screens[i].twin);

    /* marks: on every screen or on none; none for a surface no screen has shown, and one screen that has is enough */
    CHECK(scan_busy(server, 7, 1, true) == kIOReturnNoResources);
    for (int i = 0; i < 4; i++) CHECK(!p[i]->busy.busy(7, &(mark = 99), mk_now_ns(), kBusyStaleNs));
    CHECK(!scan_surface_busy(p[1], 7, &(mark = 0)));
    CHECK(scan_busy(server, 7, 1, true) == kIOReturnSuccess);
    for (int i = 0; i < 4; i++) CHECK(scan_surface_busy(p[i], 7, &(mark = 0)) && mark == 1);
    CHECK(scan_busy(server, 7, 1, false) == kIOReturnSuccess);
    for (int i = 0; i < 4; i++) CHECK(!scan_surface_busy(p[i], 7, &(mark = 0)));
    IOLockLock(p[2]->lock);
    for (uint32_t i = 0; i < 64; i++) CHECK(p[2]->busy.put(9, 100 + i, mk_now_ns(), kBusyStaleNs));
    IOLockUnlock(p[2]->lock);
    CHECK(scan_busy(server, 7, 2, true) == kIOReturnNoResources);
    for (int i = 0; i < 4; i++) CHECK(!scan_surface_busy(p[i], 7, &(mark = 0)));

    /* one goes home, or away: the others go on */
    if (screens[1].second == 0) give(p[1], 31, 0x70);
    CHECK(scan_rest(p[1]) && !screens[1].second);
    give(p[2], 32, 0x71);
    CHECK(onIt(2) == 0x71);
    scan_resume(p[1]);
    scan_destroy(p[1]);
    give(p[3], 7, 0x72);
    CHECK(onIt(3) == 0x72 && twin(AGPU_TWIN_SET) == kIOReturnSuccess && screens[3].twin == 7 && screens[1].twin == 0);
    scan_twin_gone(server);
    scan_destroy(p[0]); scan_destroy(p[2]); scan_destroy(p[3]);

    /* a second surface that only the card reaches: the processor's picture goes into the first and that is shown; it never writes into the other */
    far = true;
    p[1] = screenPipe(1);
    give(p[1], 7, 0);                               // black or not can't be read there: shown as it is
    CHECK(screens[1].second == 1 && onIt(1) == 0);
    give(p[1], 8, 0x21); give(p[1], 7, 0x22);
    CHECK(screens[1].second == 1 && onIt(1) == 0x22 && p[1]->begun);
    screens[1].dead = true;
    give(p[1], 8, 0x23);
    CHECK(!screens[1].second && onIt(1) == 0x23 && ((uint8_t *)eight[1][1])[500] == 0x22);
    give(p[1], 7, 0x24);
    CHECK(!screens[1].second && onIt(1) == 0x24 && ((uint8_t *)eight[1][1])[500] == 0x22);
    screens[1].dead = false;                        // by the card again: into the one that is not shown, so the second, and that is shown
    give(p[1], 8, 0x25);
    CHECK(screens[1].second == 1 && onIt(1) == 0x25 && ((uint8_t *)eight[1][0])[500] == 0x24);
    scan_destroy(p[1]);
    /* the first picture is black (64 rows: smaller ones are never told black): it is not looked for in the second surface, where the processor has no
       mapping and would stop the kernel; it is shown as it is */
    static uint32_t dark[2][64 * 64];
    screenPipe0(1, dark);
    cardSecond = sizeof dark[0];
    p[1] = scan_create(1, dark, 64, 64, 256);
    give(p[1], 7, 0, sizeof dark[0]);
    CHECK(screens[1].flips == 1 && screens[1].second == 1 && !p[1]->held && !scan_begun(p[1]));
    scan_destroy(p[1]);
    cardSecond = kPic;
    far = false;

    /* the same surface on two screens while twins come and go: no lock is taken the wrong way round, nothing is used after its end */
    over = false;
    pthread_t t[2];
    for (pthread_t &x : t) pthread_create(&x, nullptr, asks, const_cast<void *>(server));
    for (int n = 0; n < 300; n++) {
        for (int i = 0; i < 4; i++) p[i] = screenPipe(i);
        for (int k = 0; k < 3; k++) { for (int i = 0; i < 4; i++) give(p[i], 7, 0x40 + k); twin(k == 1 ? AGPU_TWIN_CLEAR : AGPU_TWIN_SET); }
        for (int i = 0; i < 4; i++) scan_destroy(p[(i + n) % 4]);
    }
    over = true;
    for (pthread_t x : t) pthread_join(x, nullptr);
    many = false; cardSecond = 0;
}

/* four screens at work at once, a GPU connection that sets and takes back twins, and the watch that looks how far they are: for the thread checker,
 * which finds what two of them touch without a lock ("pipecheck threads", run.sh) */
static bool ended(ScanPipe *p) { IOLockLock(p->lock); const bool e = p->ended; IOLockUnlock(p->lock); return e; }
static ScanPipe *atOnce[4];
static void *giveMany(void *arg)
{
    const int i = (int)(intptr_t)arg;
    for (int k = 0; k < 200; k++) give(atOnce[i], k % 5 ? 40 + i : 7, k % 5 ? (uint8_t)k : kTwinColour);    // surface 7 has one picture, twin or not
    give(atOnce[i], 40 + i, 0xa0 + i);
    return nullptr;
}
static std::atomic<uint64_t> looks;
static void *watches(void *)
{
    while (!over) { for (ScanPipe *p : atOnce) { looks += scan_shown(p) != 0; looks += scan_begun(p); } usleep(20); }
    return nullptr;
}
static void *twinsToo(void *server)
{
    uint64_t state;
    while (!over) { scan_twin(server, 7, AGPU_TWIN_SET, nullptr, 0x1000, kPic, 256, &state); scan_twin(server, 7, AGPU_TWIN_QUERY, nullptr, 0, 0, 0, &state); scan_twin(server, 7, AGPU_TWIN_CLEAR, nullptr, 0, 0, 0, &state); usleep(10); }
    return nullptr;
}
static void allAtOnce(void *server)
{
    many = true; cardSecond = kPic; over = false; looks = 0;
    scan_server((task_t)server);
    for (int i = 0; i < 4; i++) atOnce[i] = screenPipe(i);
    pthread_t t[4], w, c;
    pthread_create(&w, nullptr, watches, nullptr);
    pthread_create(&c, nullptr, twinsToo, server);
    for (int i = 0; i < 4; i++) pthread_create(&t[i], nullptr, giveMany, (void *)(intptr_t)i);
    for (pthread_t &x : t) pthread_join(x, nullptr);
    over = true;
    pthread_join(w, nullptr); pthread_join(c, nullptr);
    for (int i = 0; i < 4; i++) {
        uint64_t mark;
        CHECK(scan_shown(atOnce[i]) == 201 && scan_begun(atOnce[i]) && !scan_surface_busy(atOnce[i], 7, &mark));
        CHECK(onIt(i) == 0xa0 + i);
    }
    CHECK(looks > 0);
    for (ScanPipe *p : atOnce) scan_destroy(p);
    scan_server(nullptr);
    over = false; many = false; cardSecond = 0;
}

#include "scan_copy_test.cpp"

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "threads")) { allAtOnce((void *)0x1000); printf("pipecheck threads: %s\n", fails ? "FAILED" : "ok"); return fails != 0; }
    check_scan_copy();
    void *const server = (void *)0x1000, *const other = (void *)0x2000;
    static uint32_t lit[64 * 16];
    uint64_t state = 9;

    /* who may ask: the server that opened last, before any pipe too; one reference on it and none on those before */
    CHECK(scan_twin(server, 7, AGPU_TWIN_QUERY, nullptr, 0, 0, 0, &state) == kIOReturnNotPrivileged && !state);
    scan_server(other);
    scan_server(server);
    CHECK(test_tasks == 1);
    CHECK(scan_twin(server, 7, AGPU_TWIN_QUERY, nullptr, 0, 0, 0, &state) == kIOReturnSuccess);
    CHECK(scan_twin(other, 7, AGPU_TWIN_QUERY, nullptr, 0, 0, 0, &state) == kIOReturnNotPrivileged);

    /* the server's busy marks: nobody else's, none without a pipe, gone with the server, and a frame waits only for work before it */
    CHECK(scan_busy(server, 7, 1, true) == kIOReturnNoResources && scan_busy(server, 7, 1, false) == kIOReturnSuccess);
    {
        ScanPipe *b = scan_create(0, lit, 64, 16, 256);
        uint64_t mark = 0;
        CHECK(scan_busy(other, 7, 1, true) == kIOReturnNotPrivileged && scan_busy(server, 7, 0, true) == kIOReturnBadArgument);
        CHECK(!scan_surface_busy(b, 7, &mark) && !mark);
        CHECK(scan_busy(server, 7, 1, true) == kIOReturnSuccess && scan_surface_busy(b, 7, &mark) && mark == 1);
        CHECK(scan_busy(server, 7, 2, true) == kIOReturnSuccess && !scan_surface_busy(b, 8, &(mark = 0)));
        CHECK(scan_busy(server, 7, 1, false) == kIOReturnSuccess && !scan_surface_busy(b, 7, &(mark = 1)));
        CHECK(scan_surface_busy(b, 7, &(mark = 0)) && mark == 2);
        CHECK(scan_busy(server, 9, 3, true) == kIOReturnNoResources);       // the display never showed 9: a program may read it
        CHECK(!scan_surface_busy(b, 9, &(mark = 0)));
        for (uint32_t i = 0; i < 63; i++) CHECK(scan_busy(server, 9, i + 3, true) == kIOReturnSuccess);
        CHECK(scan_busy(server, 9, 99, true) == kIOReturnNoResources);      // 64 are taken
        scan_server(server);
        CHECK(!scan_surface_busy(b, 7, &(mark = 0)) && !scan_surface_busy(b, 9, &(mark = 0)));
        scan_destroy(b);
    }

    pthread_t t[2];
    for (pthread_t &x : t) pthread_create(&x, nullptr, asks, server);
    for (int i = 0; i < 3000; i++) {
        ScanPipe *p = scan_create(0, lit, 64, 16, 256);
        IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
        md->bytes = (uint8_t *)calloc(1, sizeof lit);
        md->length = sizeof lit;
        AnaScanoutFrame f = {};
        f.sid = 7; f.w = 64; f.h = 16; f.stride = 256; f.format = 0x42475241; f.md = md; f.surface = md;
        CHECK(p && scan_show(p, &f) == kIOReturnSuccess);
        const uint64_t t0 = mk_now_ns();
        while (!scan_done(p, f.seq) && mk_now_ns() - t0 < 1000000000ull) usleep(1);
        scan_destroy(p);
        CHECK(md->getRetainCount() == 1);
        md->release();
    }
    over = true;
    for (pthread_t x : t) pthread_join(x, nullptr);

    /* WindowServer's first frames are black: answered, but the picture from the start stays until one shows something */
    static uint32_t two[2][128 * 128];
    cardTo = (uint8_t *)two; cardSecond = sizeof two[0];
    pictureOver = 0;
    ScanPipe *p = scan_create(0, two, 128, 128, 512);
    const int want[] = { 0, 0, 0, 1, 2 };       // flips after each frame; the fourth is lit, the fifth black again
    for (int i = 0; i < 5; i++) {
        IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
        md->length = sizeof two[0];
        md->bytes = (uint8_t *)calloc(1, md->length);
        if (i == 3) memset(md->bytes, 0x80, md->length);
        AnaScanoutFrame f = {};
        f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
        CHECK(p && scan_show(p, &f) == kIOReturnSuccess);
        const uint64_t t0 = mk_now_ns();
        while (scan_shown(p) != (uint64_t)i + 1 && mk_now_ns() - t0 < 1000000000ull) usleep(100);
        while (!scan_done(p, f.seq) && mk_now_ns() - t0 < 1000000000ull) usleep(100);
        CHECK(scan_shown(p) == (uint64_t)i + 1 && flips == want[i]);
        IOLockLock(p->lock); IOLockUnlock(p->lock);
        if (i == 2) CHECK(!pictureOver && two[0][5000] == 0);
        md->release();
    }
    scan_destroy(p);
    CHECK(pictureOver == 1);

    /* the desktop goes on without the card: whichever surface is shown, the framebuffer's own comes back, and nothing is shown after it. A card
       that refuses (it is gone): said, not taken for done */
    for (int refuse = 0; refuse < 2; refuse++) for (int frames = 0; frames < 4; frames++) {
        p = scan_create(0, two, 128, 128, 512);
        shownSecond = 0; flipRefused = false;
        const auto show = [&] {
            IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
            md->length = sizeof two[0];
            md->bytes = (uint8_t *)malloc(md->length);
            memset(md->bytes, 0x80, md->length);
            AnaScanoutFrame f = {};
            f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
            CHECK(scan_show(p, &f) == kIOReturnSuccess);
            const uint64_t t0 = mk_now_ns();
            while (!scan_done(p, f.seq) && mk_now_ns() - t0 < 1000000000ull) usleep(100);
            while (md->getRetainCount() != 1 && mk_now_ns() - t0 < 1000000000ull) usleep(100);
            md->release();
        };
        for (int i = 0; i < frames; i++) show();
        CHECK(shownSecond == frames % 2);
        flipRefused = refuse;
        CHECK(scan_home(p) == (!refuse || frames % 2 == 0));
        CHECK(shownSecond == (refuse ? frames % 2 : 0));
        flipRefused = false;
        const int before = flips;
        const uint64_t shown = scan_shown(p);
        show();
        CHECK(flips == before && scan_shown(p) == shown);
        scan_destroy(p);
    }
    CHECK(scan_home(nullptr));

    /* a copy that is still waiting behind a program's long draw is no dead card: the way back waits for it */
    {
        p = scan_create(0, two, 128, 128, 512);
        copyMs = 3100;
        IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
        md->length = sizeof two[0];
        md->bytes = (uint8_t *)malloc(md->length);
        memset(md->bytes, 0x80, md->length);
        AnaScanoutFrame f = {};
        f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
        copying = 0;
        CHECK(scan_show(p, &f) == kIOReturnSuccess);
        while (!copying) usleep(100);
        CHECK(scan_home(p) && !shownSecond);
        copyMs = 0;
        scan_destroy(p);
        md->release();
    }
    /* flips that are late, never happen, are never reported, or are refused, once and ten in a row: the screen goes on showing new pictures, and in
       the end they are made in the hidden surface again */
    static const char *const what[] = { "late", "never happen", "never reported", "refused" };
    speed = 10;
    for (int fault = 0; fault < 4; fault++) for (int times = 1; times <= 10; times += 9) {
        onScreen = 0; flipTo = -1; unreported = 0; lateMs = 0; dropFlips = dropReports = 0; shownSecond = 0;
        p = scan_create(0, two, 128, 128, 512);
        uint8_t colour = 0x20;
        const auto seen = [&] { displayRuns(); return ((uint8_t *)two[onScreen])[5000] == colour; };
        const auto show = [&] {
            IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
            md->length = sizeof two[0];
            md->bytes = (uint8_t *)malloc(md->length);
            colour = colour > 0xf0 ? 0x20 : colour + 1;
            memset(md->bytes, colour, md->length);
            AnaScanoutFrame f = {};
            f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
            CHECK(scan_show(p, &f) == kIOReturnSuccess);
            const uint64_t t0 = realNs();
            while (md->getRetainCount() != 1 && realNs() - t0 < 1000000000ull) usleep(50);
            while (!scan_done(p, f.seq) && realNs() - t0 < 1000000000ull) usleep(50);
            md->release();
            return seen();
        };
        for (int i = 0; i < 5; i++) CHECK(show());
        const int before = flips;
        int old = 0, frames = 0;
        if (fault == 0) lateMs = 400;
        if (fault == 1) dropFlips = times;
        if (fault == 2) dropReports = times;
        if (fault == 3) flipRefused = true;
        show();
        for (const uint64_t t0 = realNs(); realNs() - t0 < (times > 1 ? 14000000000ull : 500000000ull); frames++) {
            if (fault == 0 && flips - before >= times) lateMs = 0;
            if (fault == 3 && p->flip.refused >= (uint64_t)times) flipRefused = false;
            const int f = flips;
            const uint64_t refused = p->flip.refused;
            const bool on = show();
            const bool tried = flips != f || p->flip.refused != refused;
            if (!on && !tried) old++;                   // a picture whose own flip has the fault is seen with the next one
            usleep(1000);
        }
        torn = 0;
        const int again = flips;
        for (int i = 0; i < 20; i++) CHECK(show());
        const bool good = !old && flips == again + 20 && !torn && (fault != 3 || p->flip.refused == (uint64_t)times);
        if (!good) { fails++; fprintf(stderr, "pipecheck: FAILED: flips %s, %d times: %d of %d pictures not on the screen, %d of 20 flips at the end, %d torn\n", what[fault], times, old, frames, flips - again, torn.load()); }
        CHECK(scan_home(p));
        displayRuns();
        CHECK(!onScreen);
        scan_destroy(p);
    }

    /* the last picture before a quiet time: its flip never happens. And the desktop taken off the card in that moment */
    for (int home = 0; home < 2; home++) for (int frames = 4; frames < 6; frames++) {
        onScreen = 0; flipTo = -1; unreported = 0; shownSecond = 0;
        p = scan_create(0, two, 128, 128, 512);
        for (int i = 0; i < frames; i++) {
            if (i == frames - 1) dropFlips = home ? 1 : 2;
            IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
            md->length = sizeof two[0];
            md->bytes = (uint8_t *)malloc(md->length);
            memset(md->bytes, 0x30 + i, md->length);
            AnaScanoutFrame f = {};
            f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
            CHECK(scan_show(p, &f) == kIOReturnSuccess);
            while (md->getRetainCount() != 1 || !scan_done(p, f.seq)) usleep(50);
            md->release();
        }
        if (home) CHECK(scan_home(p)); else usleep(400000);     // 4 s
        displayRuns();
        if (home ? onScreen != 0 : ((uint8_t *)two[onScreen])[5000] != 0x30 + frames - 1) { fails++; fprintf(stderr, "pipecheck: FAILED: a quiet desktop, %s\n", home ? "taken off the card: its own surface isn't on the screen" : "the last flip never happened: the picture before it stays"); }
        scan_destroy(p);
    }
    speed = 1;

    /* a copy that hangs in the card: the end takes its 10 s, not for ever, and the thread still finds its pipe afterwards */
    {
        p = scan_create(0, two, 128, 128, 512);
        IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
        md->length = sizeof two[0];
        md->bytes = (uint8_t *)malloc(md->length);
        memset(md->bytes, 0x55, md->length);
        AnaScanoutFrame f = {};
        f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
        copying = 0; copyMs = 2000; speed = 50;
        CHECK(scan_show(p, &f) == kIOReturnSuccess);
        while (!copying) usleep(100);
        // asked about again and again, it is given up after half a second and that is said once
        const int before = saidGivenUp;
        for (int i = 0; i < 100; i++) { scan_done(p, f.seq); usleep(500); }
        CHECK(scan_done(p, f.seq) && saidGivenUp == before + 1 && p->late.givenUp == 1);
        const uint64_t t0 = realNs();
        scan_destroy(p);
        const uint64_t took = realNs() - t0;
        if (took > 1500000000ull) { fails++; fprintf(stderr, "pipecheck: FAILED: the end waited %llu ms for a copy that hangs\n", (unsigned long long)took / 1000000); }
        else for (int i = 0; i < 5000 && !ended(p); i++) usleep(1000);
        copyMs = 0; speed = 1;
        if (took <= 1500000000ull) {
            CHECK(ended(p) && md->getRetainCount() == 1);
            CHECK(saidLate >= 1 && p->late.shown == 1 && p->late.worstNs >= kScanGiveUpNs);      // and once it came, how late
            scan_destroy(p);                                // only here: what was left behind, or the leak check complains
        }
        md->release();
    }
    /* another size: the first surface is on the screen, nothing is copied while the pipe rests, the newest frame waits and is shown in the new
       size afterwards; by the card and by the processor; a rest that the card is too slow for ends without a pipe that stands still */
    for (int byCard = 0; byCard < 2; byCard++) for (int frames = 1; frames < 4; frames++) {
        onScreen = 0; flipTo = -1; unreported = 0; shownSecond = 0; lateMs = 0; limitNs = 3000000000ull;
        cardTo = byCard ? (uint8_t *)two : nullptr;
        memset(two, 0, sizeof two);
        p = scan_create(0, two, 128, 128, 512);
        const auto give = [&](uint32_t w, uint32_t h, uint8_t colour, AnaScanoutFrame *f) {
            IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
            md->length = w * h * 4;
            md->bytes = (uint8_t *)malloc(md->length);
            memset(md->bytes, colour, md->length);
            *f = {};
            f->sid = 7; f->w = w; f->h = h; f->stride = w * 4; f->format = 0x42475241; f->md = md; f->surface = md;
            CHECK(scan_show(p, f) == kIOReturnSuccess);
            return md;
        };
        const auto wait = [&](IOMemoryDescriptor *md, AnaScanoutFrame *f) {
            const uint64_t t0 = realNs();
            while ((md->getRetainCount() != 1 || !scan_done(p, f->seq)) && realNs() - t0 < 1000000000ull) usleep(50);
            CHECK(md->getRetainCount() == 1);
            md->release();
        };
        AnaScanoutFrame f;
        for (int i = 0; i < frames; i++) wait(give(128, 128, 0x40 + i, &f), &f);
        displayRuns();
        CHECK(scan_rest(p));
        displayRuns();
        CHECK(!onScreen);
        memset(two, 0, sizeof two);
        const uint64_t before = scan_shown(p);
        IOMemoryDescriptor *md = give(64, 32, 0x77, &f);
        usleep(20000);
        CHECK(scan_shown(p) == before && !two[0][0] && !two[1][0]);
        scan_resize(p, 64, 32, 256);
        CHECK(resized == 64 * 1000 + 32 + 256);
        scan_resume(p);
        wait(md, &f);
        displayRuns();
        const uint8_t *at = (uint8_t *)two[onScreen];
        CHECK(scan_shown(p) == before + 1 && at[0] == 0x77 && at[32 * 256 - 1] == 0x77 && !at[32 * 256]);
        for (int i = 0; i < 4; i++) { wait(give(64, 32, 0x50 + i, &f), &f); displayRuns(); CHECK(((uint8_t *)two[onScreen])[100] == 0x50 + i); }
        CHECK(scan_home(p));                                // for good: a resume after it starts nothing
        scan_resume(p);
        const uint64_t last = scan_shown(p);
        wait(give(64, 32, 0x60, &f), &f);
        CHECK(scan_shown(p) == last);
        scan_destroy(p);
    }
    {
        cardTo = (uint8_t *)two; onScreen = 0; flipTo = -1; unreported = 0; shownSecond = 0;
        p = scan_create(0, two, 128, 128, 512);
        AnaScanoutFrame f = {};
        const auto show = [&] {
            IOMemoryDescriptor *md = OSTypeAlloc(IOMemoryDescriptor);
            md->length = sizeof two[0];
            md->bytes = (uint8_t *)malloc(md->length);
            memset(md->bytes, 0x44, md->length);
            f = {};
            f.sid = 7; f.w = 128; f.h = 128; f.stride = 512; f.format = 0x42475241; f.md = md; f.surface = md;
            CHECK(scan_show(p, &f) == kIOReturnSuccess);
            return md;
        };
        IOMemoryDescriptor *md = show();
        while (!scan_done(p, f.seq)) usleep(50);
        md->release();
        flipMs = 1500; limitNs = 0;                         // the way home takes 1.5 s, scan_rest waits 1 s
        CHECK(!scan_rest(p));
        scan_resume(p);
        usleep(800000);
        flipMs = 0; limitNs = 3000000000ull;
        const uint64_t before = scan_shown(p);
        md = show();
        const uint64_t t0 = realNs();
        while (scan_shown(p) == before && realNs() - t0 < 1000000000ull) usleep(50);
        CHECK(scan_shown(p) == before + 1);
        scan_destroy(p);
        md->release();
    }
    severalScreens(server);
    if (!fails) puts("pipecheck: ok");
    return fails != 0;
}
