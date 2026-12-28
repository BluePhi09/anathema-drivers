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
static uint64_t speed = 1;                // the driver's clock runs so many times faster than ours; never changed while a pipe lives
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
struct CardCopy { int asked; };
CardCopy *card_copy_create(uint32_t, uint32_t, uint32_t) { return (CardCopy *)kern_alloc(sizeof(CardCopy)); }
void card_copy_destroy(CardCopy *c) { if (c) kern_free(c, sizeof(*c)); }
bool card_copy_dead(const CardCopy *c) { return !c; }
uint64_t card_copy_long(CardCopy *, uint64_t *awayNs, char *who, size_t n) { *awayNs = 0; if (n) *who = 0; return 0; }
void nvc_link_now(uint32_t *gen, uint32_t *lanes) { *gen = 3; *lanes = 16; }
static uint32_t resized;
void card_copy_resize(CardCopy *, uint32_t w, uint32_t h, uint32_t pitch) { resized = w * 1000 + h + pitch; }
static uint8_t *cardTo;                 // set: it does copy, into this surface and the one behind it
static uint64_t cardSecond;
static int flips, pictureOver, shownSecond;
/* the display: which surface is on the screen, and a flip that is on its way. It can be late, never happen, or happen without a report */
static std::atomic<int> lateMs, dropFlips, dropReports, onScreen, flipTo = -1, unreported, torn;
static std::atomic<uint64_t> flipAt;
static void displayRuns(void) { if (flipTo >= 0 && mk_now_ns() >= flipAt) { onScreen = flipTo.load(); flipTo = -1; } }
static bool flipRefused;
static std::atomic<int> flipMs;             // how long the call for a flip takes
static std::atomic<int> copyMs, copying;     // how long a copy waits behind other programs' draws
static uint64_t limitNs = 3000000000ull;
uint64_t card_copy_limit_ns(void) { return limitNs; }
bool card_copy(CardCopy *, uint32_t, IOMemoryDescriptor *md, uint64_t, uint32_t, uint64_t to, bool *) { if (!cardTo) return false; if (copyMs) { copying = 1; usleep(copyMs * 1000); } displayRuns(); torn += onScreen == (to ? 1 : 0); memcpy(cardTo + to, md->bytes, md->length); return true; }
void picture_over(void) { pictureOver++; }
int card_twin_set(CardCopy *c, const void *, uint32_t, nvc_accel_conn *, uint64_t, uint64_t, uint32_t) { __atomic_add_fetch(&c->asked, 1, __ATOMIC_RELAXED); return 0; }
void card_twin_clear(CardCopy *c, const void *, uint32_t) { __atomic_add_fetch(&c->asked, 1, __ATOMIC_RELAXED); }
bool card_twin_is_set(CardCopy *c, uint32_t) { __atomic_add_fetch(&c->asked, 1, __ATOMIC_RELAXED); return true; }
bool card_twin_stale(CardCopy *, uint32_t) { return false; }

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
uint64_t nvc_display_second(void) { return cardSecond; }
int nvc_display_flip(int second)
{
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
int nvc_display_flip_pending(void) { displayRuns(); return !cardSecond ? -1 : unreported || flipTo >= 0; }
void nvc_display_flip_forget(void) { unreported = 0; }
}

static std::atomic<bool> over;
static void *asks(void *task)
{
    uint64_t state;
    while (!over) { scan_twin(task, 7, AGPU_TWIN_QUERY, nullptr, 0, 0, 0, &state); scan_twin_gone(task); scan_busy(task, 7, 5, true); scan_busy(task, 7, 5, false); }
    return nullptr;
}

int main()
{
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
        ScanPipe *b = scan_create(lit, 64, 16, 256);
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
        ScanPipe *p = scan_create(lit, 64, 16, 256);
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
    ScanPipe *p = scan_create(two, 128, 128, 512);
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
        p = scan_create(two, 128, 128, 512);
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
        p = scan_create(two, 128, 128, 512);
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
        p = scan_create(two, 128, 128, 512);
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
        p = scan_create(two, 128, 128, 512);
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
        p = scan_create(two, 128, 128, 512);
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
        else for (int i = 0; i < 5000 && !p->ended; i++) usleep(1000);
        copyMs = 0; speed = 1;
        if (took <= 1500000000ull) {
            CHECK(p->ended && md->getRetainCount() == 1);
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
        p = scan_create(two, 128, 128, 512);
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
        p = scan_create(two, 128, 128, 512);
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
    if (!fails) puts("pipecheck: ok");
    return fails != 0;
}
