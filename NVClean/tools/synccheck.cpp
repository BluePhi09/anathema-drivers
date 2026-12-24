/*
 * synccheck.cpp: host test of the GPU user client's sync module (src/kext/gpusync.cpp), built by build.sh with the
 * stand-ins in tools/synccheck/ for the few IOKit calls it makes (one thread: a wakeup is counted, a sleep times out
 * or, in wakes(), lets "another thread" do one thing and must be woken by it).
 *
 * The rule tested throughout: whenever a point becomes reached, those who sleep for it are woken, and nobody else is. The first case is the bug
 * AnathemaNouveau found: binding a point to a sequence number that had already completed signalled it without a wakeup.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <time.h>
#include <initializer_list>
#include "../src/kext/gpusync.h"
#include <IOKit/IOLocks.h>

int synccheck_wakeups, synccheck_sleeps, synccheck_overslept;
void (*synccheck_other)(void);
void *synccheck_event;
extern "C" void mk_random(void *buf, size_t n)       /* never the same twice: gsync_export tries again until a token is new */
{
    static uint64_t x = 1;
    uint64_t v[2] = { x++, 0 };
    for (size_t i = 0; i < n; i++) ((uint8_t *)buf)[i] = ((uint8_t *)v)[i % 16];
}
extern "C" int mk_thread_start(void (*)(void *), void *) { return 0; }         /* one thread here: settle() does what the module's does */
static int settle(void) { int n = 0; while (gsync_rest()) n++; return n; }
static int freedCount;
static void countFreed(void *) { freedCount++; }

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "synccheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)

/* whoever sleeps is woken by everything that can end its wait, each place by itself */
static GSync *wa, *wb;
static GFenceCtx *wf;
static volatile bool wClosing;
static bool woken(uint32_t flags, uint64_t point, void (*other)(void), IOReturn want)
{
    GSyncWaitPoint p = { wa, point };
    synccheck_overslept = 0; synccheck_other = other;
    const IOReturn rc = gsync_wait(&p, 1, flags, UINT64_MAX, nullptr, &wClosing);
    return rc == want && !synccheck_overslept && !synccheck_other;
}
static bool wokenFence(uint64_t seq, void (*other)(void), IOReturn want)
{
    synccheck_overslept = 0; synccheck_other = other;
    return gsync_fence_wait(wf, seq, UINT64_MAX) == want && !synccheck_overslept && !synccheck_other;
}
static void wakes(void)
{
    wa = gsync_create(0); wb = gsync_create(0); wf = gsync_fence_ctx_create();
    CHECK(woken(0, 1, [] { gsync_signal(wa, 1); }, kIOReturnSuccess));
    CHECK(gsync_transfer(wa, 2, wb, 1) == kIOReturnSuccess);
    CHECK(woken(0, 2, [] { gsync_signal(wb, 1); }, kIOReturnSuccess));
    CHECK(woken(0, 3, [] { gsync_transfer(wa, 3, wb, 1); }, kIOReturnSuccess));         /* from a point reached before */
    CHECK(woken(GSYNC_WAIT_SUBMITTED, 4, [] { gsync_note_submitted(wa, 4); }, kIOReturnSuccess));
    CHECK(woken(GSYNC_WAIT_SUBMITTED, 5, [] { gsync_bind(wa, 5, wf, 1); }, kIOReturnSuccess));
    CHECK(woken(0, 5, [] { gsync_fence_complete(wf, 1); }, kIOReturnSuccess));
    CHECK(woken(0, 6, [] { gsync_bind(wa, 6, wf, 1); }, kIOReturnSuccess));             /* to a job that is done */
    CHECK(wokenFence(2, [] { gsync_fence_complete(wf, 2); }, kIOReturnSuccess));
    CHECK(gsync_bind(wa, 7, wf, 3));
    CHECK(wokenFence(9, [] { gsync_fence_lost(wf); }, kIOReturnAborted));
    CHECK(gsync_value(wa) == 7);
    CHECK(woken(0, 99, [] { wClosing = true; gsync_kick(&wClosing); }, kIOReturnNotAttached));   /* the connection closes */
    wClosing = false;
    gsync_fence_ctx_destroy(wf); gsync_unref(wa); gsync_unref(wb); settle();
}
int main()
{
    CHECK(gsync_init());
    wakes();
    GSync *s = gsync_create(0), *t = gsync_create(0);
    GFenceCtx *c = gsync_fence_ctx_create();

    /* how many are woken when others do something while one sleeps for a point? */
    int w = 0;
    IOReturn rc = 0;
    auto during = [&](GSync *x, uint64_t v, uint32_t flags, std::function<void()> others) {
        GSyncWaitPoint q[2] = { { x, v }, { x, v + 1000 } };
        synccheck_asleep = others;
        const int before = synccheck_wakeups;
        rc = gsync_wait(q, 2, flags, 1000000, nullptr, nullptr);
        return synccheck_wakeups - before;
    };

    /* a bind to completed work: signalled at once, and waiters woken */
    gsync_fence_complete(c, 5);
    CHECK(during(s, 3, 0, [&] { CHECK(gsync_bind(s, 3, c, 4)); }) == 1 && !rc);
    CHECK(gsync_value(s) == 3);

    /* a bind to future work: submitted now (WAIT_SUBMITTED waiters woken), reached when it completes */
    CHECK(during(s, 7, GSYNC_WAIT_SUBMITTED, [&] { CHECK(gsync_bind(s, 7, c, 9)); }) == 1 && !rc);
    CHECK(gsync_value(s) == 3 && gsync_submitted(s) == 7);
    { GSync *u = gsync_create(0); CHECK(during(u, 7, 0, [&] { CHECK(gsync_bind(u, 8, c, 12)); }) == 0 && rc == kIOReturnTimeout); gsync_unref(u); }       /* promised isn't reached */
    CHECK(during(s, 7, 0, [&] { gsync_fence_complete(c, 9); }) == 2 && !rc);      /* and those in gsync_fence_wait */
    CHECK(gsync_value(s) == 7);

    /* nobody is woken for what doesn't concern him: another object, a point below his. All of two points: only with the last */
    CHECK(during(s, 9, 0, [&] { gsync_signal(t, 0); GSync *o = gsync_create(0); gsync_signal(o, 50); gsync_unref(o); }) == 0 && rc == kIOReturnTimeout);
    {
        GSync *a = gsync_create(0), *b = gsync_create(0);
        GSyncWaitPoint q[2] = { { a, 5 }, { b, 5 } };
        bool one = false, two = false;
        synccheck_asleep = [&] { w = synccheck_wakeups; gsync_signal(a, 4); CHECK(synccheck_wakeups == w); gsync_kick(&two); CHECK(synccheck_wakeups == w); gsync_signal(b, 5); gsync_signal(b, 6); CHECK(synccheck_wakeups == w + 1); gsync_signal(a, 5); };
        CHECK(!gsync_wait(q, 2, GSYNC_WAIT_ALL, 1000000, nullptr, &one));
        q[0].value = q[1].value = 9;
        synccheck_asleep = [&] { one = true; w = synccheck_wakeups; gsync_kick(&one); CHECK(synccheck_wakeups == w + 1); };
        CHECK(gsync_wait(q, 2, 0, 1000000, nullptr, &one) == kIOReturnNotAttached);
        /* nothing of a sleeper stays behind: neither object nor list remembers it */
        w = synccheck_wakeups; gsync_signal(a, 100); gsync_signal(b, 100); gsync_kick(&one); CHECK(synccheck_wakeups == w);
        gsync_unref(a); gsync_unref(b);
        synccheck_asleep = [&] { gsync_fence_complete(c, 10); };
        CHECK(!gsync_fence_wait(c, 10, 1000000));
    }

    /* waits: reached points return at once, others time out (one thread here) */
    GSyncWaitPoint p[2] = { { s, 7 }, { t, 1 } };
    uint32_t first = 99;
    CHECK(gsync_wait(p, 2, 0, 0, &first, nullptr) == kIOReturnSuccess && first == 0);
    CHECK(gsync_wait(p, 2, GSYNC_WAIT_ALL, 0, &first, nullptr) == kIOReturnTimeout);

    /* transfer: later, and at once */
    gsync_transfer(t, 2, s, 8);
    CHECK(gsync_value(t) == 0 && gsync_submitted(t) == 0);
    CHECK(during(t, 2, 0, [&] { gsync_signal(s, 8); }) == 1 && !rc);
    CHECK(gsync_value(t) == 2);
    gsync_transfer(t, 4, s, 8);
    CHECK(gsync_value(t) == 4);

    /* a lost channel signals what was bound to it, and later binds at once */
    CHECK(gsync_bind(t, 6, c, 20));
    CHECK(during(t, 6, 0, [&] { gsync_fence_lost(c); }) == 2 && !rc);       /* and those in gsync_fence_wait */
    CHECK(gsync_value(t) == 6 && gsync_fence_is_lost(c));
    CHECK(during(t, 9, 0, [&] { CHECK(gsync_bind(t, 9, c, 30)); }) == 1 && !rc && gsync_value(t) == 9);

    /* tokens */
    uint8_t tok[16];
    gsync_export(s, tok);
    GSync *i = gsync_import(tok);
    CHECK(i == s);
    gsync_unref(i);

    /* transfers: none that leads back, 64 pending from one object, and a chain signalled or dropped as a whole */
    {
        GSync *a = gsync_create(0, countFreed), *b = gsync_create(0, countFreed), *d = gsync_create(0, countFreed);
        CHECK(gsync_transfer(a, 1, a, 1) == kIOReturnNoResources);
        CHECK(!gsync_transfer(b, 1, a, 1) && !gsync_transfer(d, 1, b, 1) && gsync_transfer(a, 2, d, 1) == kIOReturnNoResources);
        for (int k = 1; k < kGSyncTransfersMax; k++) CHECK(!gsync_transfer(d, (uint64_t)k + 1, a, (uint64_t)k + 1));
        CHECK(gsync_transfer(d, 99, a, 99) == kIOReturnNoResources);
        gsync_signal(a, 1);
        CHECK(gsync_value(b) == 1 && gsync_value(d) == 1);
        CHECK(!gsync_transfer(d, 99, a, 99));           /* one has gone */
        gsync_reset(a);
        gsync_unref(d); gsync_unref(b); gsync_unref(a);
        CHECK(freedCount == 3);
        for (int pass = 0; pass < 2; pass++) {
            static GSync *l[100000];
            freedCount = 0;
            for (GSync *&x : l) x = gsync_create(0, countFreed);
            for (int k = 0; k + 1 < 100000; k++) CHECK(!gsync_transfer(l[k + 1], 1, l[k], 1));
            /* a call does 512 steps of it, the rest comes in as many pieces as it takes */
            if (!pass) { gsync_signal(l[0], 1); CHECK(gsync_value(l[500]) == 1 && gsync_value(l[600]) == 0); CHECK(settle() >= 190); CHECK(gsync_value(l[99999]) == 1); }
            for (int k = 100000; k-- > 0;) gsync_unref(l[k]);
            CHECK(pass ? freedCount < 1000 : freedCount > 99000);
            settle();
            CHECK(freedCount == 100000);
        }
        /* a call's own comes before what others left over, and a chain in pieces doesn't touch an object that has a new signal meanwhile */
        {
            GSync *l[2000], *own = gsync_create(0), *to = gsync_create(0);
            for (GSync *&x : l) x = gsync_create(0);
            for (int k = 0; k + 1 < 2000; k++) CHECK(!gsync_transfer(l[k + 1], 1, l[k], 1));
            CHECK(!gsync_transfer(to, 1, own, 1));
            gsync_signal(l[0], 1);
            gsync_signal(own, 1);
            CHECK(gsync_value(to) == 1 && gsync_value(l[1999]) == 0);
            gsync_signal(l[1500], 1);
            CHECK(gsync_value(l[1900]) == 1);
            settle();
            for (GSync *x : l) CHECK(gsync_value(x) == 1);
            /* reset where a long chain has just got to: what was reached before is still passed on */
            for (GSync *x : l) gsync_reset(x);
            for (int k = 0; k + 1 < 2000; k++) CHECK(!gsync_transfer(l[k + 1], 1, l[k], 1));
            gsync_signal(l[0], 1);
            int at = 0; while (at < 1998 && gsync_value(l[at + 1])) at++;
            CHECK(at < 1998); gsync_reset(l[at]); settle();
            CHECK(gsync_value(l[at]) == 0 && gsync_value(l[at + 1]) == 1 && gsync_value(l[1999]) == 1);
            gsync_signal(l[at], 1);
            /* an object that dies while its transfers wait can't be found by its token any more */
            freedCount = 0;
            for (GSync *x : l) gsync_unref(x);
            GSync *a = gsync_create(0, countFreed); uint8_t tok[16];
            for (int k = 0; k < 64; k++) { GSync *b = gsync_create(0, countFreed); CHECK(!gsync_transfer(b, 1, a, 1)); gsync_unref(b); }
            gsync_export(a, tok); gsync_unref(a);
            CHECK(!gsync_import(tok)); settle(); CHECK(freedCount == 65);
            gsync_unref(own); gsync_unref(to);
        }
        /* one program's leftovers don't wait for another's: that one leaves more behind with each call, without a pause */
        {
            int one, two;
            GSync *l[1200], *m[40][700];
            for (GSync *&x : l) x = gsync_create(0, countFreed, &one);
            for (int k = 0; k + 1 < 1200; k++) CHECK(!gsync_transfer(l[k + 1], 1, l[k], 1));
            for (auto &c : m) { for (GSync *&x : c) x = gsync_create(0, countFreed, &two); for (int k = 0; k + 1 < 700; k++) CHECK(!gsync_transfer(c[k + 1], 1, c[k], 1)); }
            for (int k = 0; k < 30; k++) gsync_signal(m[k][0], 1);
            gsync_signal(l[0], 1);
            int turns = 0;
            while (turns < 9 && !gsync_value(l[1199])) { gsync_signal(m[30 + turns++][0], 1); gsync_rest(); }
            CHECK(turns <= 4);
            for (auto &c : m) gsync_signal(c[0], 1);
            settle();
            for (auto &c : m) { CHECK(gsync_value(c[699]) == 1); for (GSync *x : c) gsync_unref(x); }
            freedCount = 0; for (GSync *x : l) gsync_unref(x);
            settle(); CHECK(freedCount == 1200);
            /* more programs at once than there are lists: nothing is lost */
            static char who[300 * 64]; GSync *h[300][2];
            for (int i = 0; i < 300; i++) {
                for (GSync *&x : l) x = gsync_create(0, countFreed, who + i * 64);
                for (int k = 0; k + 1 < 1200; k++) CHECK(!gsync_transfer(l[k + 1], 1, l[k], 1));
                h[i][0] = l[0]; h[i][1] = l[1199];
                for (int k = 1; k < 1199; k++) gsync_unref(l[k]);
            }
            for (auto &x : h) gsync_signal(x[0], 1);
            CHECK(settle() >= 300);
            freedCount = 0;
            for (auto &x : h) { CHECK(gsync_value(x[1]) == 1); gsync_unref(x[0]); gsync_unref(x[1]); }
            settle(); CHECK(freedCount == 600);
        }
        /* a channel that goes away: points of finished work that nobody has signalled yet are signalled, the others aren't */
        {
            GSync *a = gsync_create(0); GFenceCtx *f = gsync_fence_ctx_create();
            for (uint64_t k = 1; k <= 1000; k++) CHECK(gsync_bind(a, k, f, k));
            CHECK(gsync_fence_complete(f, 700) && gsync_value(a) == 64);
            gsync_fence_ctx_destroy(f); CHECK(gsync_value(a) == 700); gsync_unref(a);
        }
        /* a million points on one finished job: in pieces too, in the order they came, and a new one at the end costs no walk through them */
        for (int lost = 0; lost < 2; lost++) {
            GSync *a = gsync_create(0); GFenceCtx *f = gsync_fence_ctx_create();
            for (uint64_t k = 1; k <= 1000000; k++) CHECK(gsync_bind(a, k, f, 1 + k / 1000));
            CHECK(lost ? gsync_fence_lost(f) : gsync_fence_complete(f, 501));
            CHECK(gsync_value(a) == 64);
            int n = 1; while (gsync_fence_complete(f, 501)) n++;
            CHECK(lost ? n > 15000 && gsync_value(a) == 1000000 : n > 7000 && gsync_value(a) == 500999);
            gsync_fence_ctx_destroy(f); gsync_unref(a); settle();
        }
    }

    /* waits before work: for a program's own objects as long as it takes; for another's a second if nobody has promised the point, ten else (here each time limit is one sleep) */
    {
        int me = 0, other = 0;
        GFenceCtx *f = gsync_fence_ctx_create();
        GSync *own = gsync_create(0, countFreed, &me), *theirs = gsync_create(0, countFreed, &other), *hears = gsync_create(0, countFreed, &me), *far = gsync_create(0, countFreed, &me);
        auto wait = [&](GSync *x, uint64_t v, int *limited, int *forever) {
            GSyncWaitPoint q[2] = { { x, v }, { own, 0 } };
            const int n = synccheck_sleeps, e = synccheck_forever;
            IOReturn rc = gsync_wait_work(q, 2, &me, nullptr);
            *forever = synccheck_forever - e; *limited = synccheck_sleeps - n - *forever;
            return rc;
        };
        int l, e;
        CHECK(wait(theirs, 5, &l, &e) == kIOReturnSuccess && l == 1 && !e);
        CHECK(gsync_bind(theirs, 5, f, 1) && wait(theirs, 5, &l, &e) == kIOReturnSuccess && l == 2 && !e);
        CHECK(wait(theirs, 6, &l, &e) == kIOReturnSuccess && l == 1 && !e);
        CHECK(wait(own, 1, &l, &e) == kIOReturnAborted && !l && e);
        CHECK(!gsync_transfer(hears, 1, own, 1) && wait(hears, 1, &l, &e) == kIOReturnAborted && !l && e);
        CHECK(!gsync_transfer(hears, 2, theirs, 9) && !gsync_transfer(far, 1, hears, 2) && wait(hears, 2, &l, &e) == kIOReturnSuccess && l == 1 && !e && wait(far, 1, &l, &e) == kIOReturnSuccess && l == 1 && !e);
        /* it hears from another program only once it is waited for: no longer for ever */
        synccheck_asleep = [&] { CHECK(!gsync_transfer(own, 1, theirs, 9)); };
        CHECK(wait(own, 1, &l, &e) == kIOReturnSuccess && l == 2 && !e);        /* the sleep in which that came, and one with a limit */
        gsync_fence_complete(f, 1);
        CHECK(wait(theirs, 5, &l, &e) == kIOReturnSuccess && !l && !e);
        gsync_fence_ctx_destroy(f);
        freedCount = 0;
        for (GSync *x : { far, hears, theirs, own }) gsync_unref(x);
        CHECK(freedCount == 4);
    }

    /* tokens that nobody has: many exported objects don't make everybody wait for the lock */
    {
        enum { N = 100000 };
        static GSync *all[N];
        static uint8_t tok[N][16];
        for (int k = 0; k < N; k++) { all[k] = gsync_create(0); gsync_export(all[k], tok[k]); }
        timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (int k = 0; k < 1000; k++) { uint8_t none[16] = { (uint8_t)k, (uint8_t)(k >> 8), 0, 0, 0, 0, 0, 0, 1 }; CHECK(!gsync_import(none)); }
        clock_gettime(CLOCK_MONOTONIC, &b);
        const double us = ((double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec)) / 1e6;
        printf("synccheck: a token nobody has, among %d: %.2f us\n", N, us);
        CHECK(us < 100);
        for (int k = 0; k < N; k += 7) { GSync *x = gsync_import(tok[k]); CHECK(x == all[k]); gsync_unref(x); }
        for (GSync *x : all) gsync_unref(x);
        CHECK(!gsync_import(tok[5]));
    }

    gsync_fence_ctx_destroy(c);
    gsync_unref(s);
    gsync_unref(t);
    if (fails) { fprintf(stderr, "synccheck: %d failed\n", fails); return 1; }
    printf("synccheck: sync objects ok\n");
    return 0;
}
