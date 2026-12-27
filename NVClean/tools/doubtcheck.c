/* doubtcheck.c: src/nvos/doubt.h over a made-up card that loses reads. Beside each case what NVIDIA's own rule makes of it (all ones, then the ID twice at
 * once: gone for good), so that a case the old rule passes as well proves nothing by itself.
 * SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../src/nvos/doubt.h"

#define ID 0xb74000a1u
#define ONES 0xffffffffu
enum { WELL, UNTIL /* silent for some ms from the first read on */, FIRST_N /* the first n reads */, EVERY_OTHER, ALWAYS, RESET /* silent, then another ID */ };
static struct fake {
    int kind; uint32_t n; uint32_t cost_us;     /* what a lost read takes */
    uint64_t now, first; uint32_t reads, port_reads; uint32_t value; int cannot_sleep;
    uint32_t slept, locks; int locked, slept_locked, said, last; uint32_t say_ms, say_v;
} f;
static int lost(void)
{
    f.reads++;
    if (!f.first) f.first = f.now;
    switch (f.kind) {
    case UNTIL: return f.now - f.first < f.n * 1000000ull;
    case FIRST_N: return f.reads <= f.n;
    case EVERY_OTHER: return f.reads & 1;
    case ALWAYS: case RESET: return 1;
    }
    return 0;
}
static uint32_t get(uint32_t v) { if (lost()) { f.now += f.cost_us * 1000ull; return ONES; } f.now += 1000; return v; }
static uint32_t ask(void *c) { (void)c; if (f.kind == RESET && f.reads > 5) { f.now += 1000; return 0x0badf00d; } return get(ID); }
static uint32_t reg_read(void *a) { (void)a; f.port_reads++; return get(f.value); }
static uint64_t now(void *c) { (void)c; return f.now; }
static void nap(void *c, uint32_t ms) { (void)c; f.now += ms * 1000000ull; f.slept += ms; if (f.cannot_sleep) { puts("doubtcheck: FAILED, slept where it can't"); exit(1); } }
static int may(void *c) { (void)c; return !f.cannot_sleep; }
static void lk(void *c) { (void)c; f.locked++; f.locks++; }
static void ul(void *c) { (void)c; f.locked--; }
static void say(void *c, int what, uint32_t reg, uint32_t v, uint32_t ms, uint32_t tries) { (void)c; (void)reg; (void)tries; f.said++; f.last = what; f.say_ms = ms; f.say_v = v; if (f.locked) { puts("doubtcheck: FAILED, log line under the lock"); exit(1); } }
static struct nvc_doubt d;
static void fresh(int kind, uint32_t n, uint32_t cost_us)
{
    memset(&f, 0, sizeof f); memset(&d, 0, sizeof d);
    f.now = 1000000000000ull; f.kind = kind; f.n = n; f.cost_us = cost_us; f.value = 0x1234;
    d.id = ID; d.ask = ask; d.now = now; d.sleep = nap; d.may_sleep = may; d.lock = lk; d.unlock = ul; d.say = say;
}
/* card.c's nvc_card_read */
static uint32_t rd(uint32_t reg)
{
    uint64_t t; uint32_t v;
    if (!nvc_doubt_gate(&d)) return ONES;
    t = f.now; v = reg_read(0);
    return v == ONES ? nvc_doubt_ones(&d, reg, ONES, f.now - t, reg_read, 0) : v;
}
static int old_gives_up(void) { return reg_read(0) == ONES && ask(0) == ONES && ask(0) == ONES; }
static int bad, cases;
#define CHECK(c, ...) do { cases++; if (!(c)) { bad++; printf("doubtcheck: FAILED line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

static void survives(const char *name, int kind, uint32_t n, uint32_t cost, int old_lost, uint32_t most_ms)
{
    uint32_t v; int old;
    fresh(kind, n, cost); old = old_gives_up();
    fresh(kind, n, cost); v = rd(0x1000);
    CHECK(old == old_lost, "%s: the old rule", name);
    CHECK(v == 0x1234, "%s: 0x%x", name, v);
    CHECK(d.state == NVC_CARD_WELL, "%s: state %d", name, d.state);
    CHECK(f.now - f.first <= most_ms * 1000000ull, "%s: %llu us", name, (unsigned long long)(f.now - f.first) / 1000);
    printf("  %-34s old rule: %-8s now: goes on, right value after %u ms, %u reads\n", name, old ? "GIVEN UP" : "goes on", f.say_ms, f.reads);
}

/* with real threads and real time: nobody touches the card while it is in doubt but the one who asks */
static struct nvc_doubt td;
static pthread_mutex_t tm = PTHREAD_MUTEX_INITIALIZER;
static volatile int silent, wrong, stop, writes, twice, asking;
static uint64_t tnow(void *c) { struct timespec t; (void)c; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static uint32_t task(void *c) { (void)c; if (__atomic_fetch_add(&asking, 1, __ATOMIC_SEQ_CST) && silent) twice++; __atomic_fetch_sub(&asking, 1, __ATOMIC_SEQ_CST); return silent ? ONES : ID; }
static void tnap(void *c, uint32_t ms) { (void)c; usleep(ms * 1000); }
static int tmay(void *c) { (void)c; return 1; }
static void tlk(void *c) { (void)c; pthread_mutex_lock(&tm); }
static void tul(void *c) { (void)c; pthread_mutex_unlock(&tm); }
static void tsay(void *c, int w, uint32_t r, uint32_t v, uint32_t m, uint32_t t) { (void)c; (void)w; (void)r; (void)v; (void)m; (void)t; }
static uint32_t tagain(void *a) { (void)a; return silent ? ONES : 7; }
static void *writer(void *a)
{
    (void)a;
    while (!stop) {
        if (nvc_doubt_gate(&td) && td.state == NVC_CARD_DOUBT) { usleep(200); if (td.state == NVC_CARD_DOUBT) wrong++; }
        __atomic_fetch_add(&writes, 1, __ATOMIC_RELAXED);
        usleep(50);
    }
    return 0;
}
static void *reader(void *a)
{
    (void)a;
    while (!stop) {
        if (nvc_doubt_gate(&td)) { uint32_t v = tagain(0); if (v == ONES) v = nvc_doubt_ones(&td, 0x1000, ONES, 50000, tagain, 0); if (v != 7 && td.state != NVC_CARD_GONE) wrong++; }
        usleep(100);
    }
    return 0;
}

int main(void)
{
    uint32_t i, v;
    /* the card answers again */
    survives("answers after 1 ms", UNTIL, 1, 20, 1, 5);
    survives("answers after 50 ms", UNTIL, 50, 48, 1, 110);
    survives("answers after 900 ms", UNTIL, 900, 48, 1, 960);
    survives("the same, 48 ms a lost read", UNTIL, 900, 48000, 1, 1010);
    survives("the same, 210 ms a lost read", UNTIL, 700, 210000, 1, 900);
    survives("one read lost", FIRST_N, 1, 48000, 0, 60);
    survives("two in a row", FIRST_N, 2, 48000, 0, 110);
    survives("three in a row (Xid 79)", FIRST_N, 3, 48000, 1, 160);
    survives("every other read", EVERY_OTHER, 0, 48000, 0, 160);
    /* one lost read goes on with all ones by the old rule: a value that isn't there */
    fresh(FIRST_N, 1, 48000); CHECK(reg_read(0) == ONES, "the fake"); 

    /* never again: given up once, after the limit, and nothing touches the bus from then on */
    fresh(ALWAYS, 0, 48000); v = rd(0x1000);
    CHECK(v == ONES && d.state == NVC_CARD_GONE && f.last == NVC_SAY_GONE, "never: 0x%x state %d", v, d.state);
    CHECK(f.now - f.first >= 1000000000ull && f.now - f.first < 1200000000ull, "never: %llu ms", (unsigned long long)(f.now - f.first) / 1000000);
    printf("  %-34s given up after %u ms, %u reads\n", "never again", f.say_ms, f.reads);
    i = f.reads; f.kind = WELL; for (v = 0; v < 100; v++) if (rd(0x2000 + v * 4) != ONES || nvc_doubt_gate(&d)) break;
    CHECK(v == 100 && f.reads == i && f.said == 1, "after giving up: %u reads, %d lines", f.reads - i, f.said);
    fresh(RESET, 0, 48000); rd(0x1000); CHECK(d.state == NVC_CARD_GONE, "another ID: state %d", d.state);

    /* registers that hold all ones: no doubt, no wait, no line, one question */
    fresh(WELL, 0, 0); f.value = ONES;
    for (i = 0; i < 1000; i++) if (rd(0x1000) != ONES) break;
    CHECK(i == 1000 && !f.said && !d.lost && !f.slept && !f.locks && f.port_reads == 1000 && f.reads == 2000, "all ones held: %u lost, %u reads", d.lost, f.reads);
    CHECK(nvc_doubt_ones(&d, 0x1000, ONES, 5000000, reg_read, 0) == ONES && !d.lost && d.state == NVC_CARD_WELL && !f.said, "slow (another program had the processor)");
    fresh(WELL, 0, 0); f.value = 0xff; CHECK(nvc_doubt_ones(&d, 0x1000, 0xff, 1000, reg_read, 0) == 0xff && !d.lost, "one byte");

    /* registers a read changes: never twice, however the read was lost */
    static const uint32_t ports[] = { 0x110184, 0x1101c4, 0x110ac4, 0x840ac4, 0x8f2ac4, 0x8f2acc, 0x10a1c4, 0x8f1e00, 0x8a9e08, 0x10a488 };
    for (i = 0; i < sizeof ports / sizeof *ports; i++) {
        fresh(FIRST_N, 1, 48000); v = rd(ports[i]);
        CHECK(v == ONES && f.port_reads == 1 && d.unrepeated == 1 && d.state == NVC_CARD_WELL && !f.said && !d.lost, "port 0x%x read %u times", ports[i], f.port_reads);
        fresh(FIRST_N, 3, 48000); v = rd(ports[i]);
        CHECK(v == ONES && f.port_reads == 1 && d.state == NVC_CARD_WELL && f.said == 1, "port 0x%x read %u times after a doubt", ports[i], f.port_reads);
    }
    static const uint32_t plain[] = { 0, 0xb81010, 0xb80184, 0x611c0c, 0xb830a0, 0x110040, 0x9400, 0x700000 };
    for (i = 0; i < sizeof plain / sizeof *plain; i++) CHECK(!nvc_doubt_port(plain[i]), "0x%x is no port", plain[i]);

    /* not for ever: many in a minute, or 3 s of them in all; spread over the day neither counts */
    fresh(FIRST_N, 0, 50);
    for (i = 0; i < 100 && d.state == NVC_CARD_WELL; i++) { f.kind = FIRST_N; f.reads = 0; f.n = 1; rd(0x1000); f.now += 100000000; }
    CHECK(i == 31 && f.last == NVC_SAY_TOO_MANY, "given up at lost read %u", i);
    fresh(FIRST_N, 0, 48000);
    for (i = 0; i < 100 && d.state == NVC_CARD_WELL; i++) { f.kind = UNTIL; f.first = 0; f.n = 800; rd(0x1000); f.now += 1000000000; }
    CHECK(i == 4, "given up at doubt %u of 0.8 s", i);
    { uint32_t sum = 0, k; for (k = 0; k < NVC_DOUBT_MANY; k++) sum += d.cost[k]; CHECK(sum <= 3300, "%u ms without an answer in a minute", sum); printf("  doubts of 0.8 s, one a second: given up at number %u, %u ms in all\n", i, sum); }
    fresh(FIRST_N, 0, 48000);
    for (i = 0; i < 200 && d.state == NVC_CARD_WELL; i++) { f.kind = UNTIL; f.first = 0; f.n = 800; rd(0x1000); f.now += 61000000000ull; }
    CHECK(i == 200 && d.doubts == 200, "one a minute: %u", i);

    /* where nobody may sleep: quick tries, nothing given up, no lock */
    fresh(ALWAYS, 0, 48000); f.cannot_sleep = 1; v = rd(0x1000);
    CHECK(v == ONES && d.state == NVC_CARD_WELL && !f.locks && d.hurried == 1 && f.reads <= 6, "hurried: state %d, %u reads", d.state, f.reads);
    fresh(FIRST_N, 3, 48000); f.cannot_sleep = 1; v = rd(0x1000);
    CHECK(v == 0x1234 && d.state == NVC_CARD_WELL, "hurried, three in a row: 0x%x", v);

    /* threads */
    memset(&td, 0, sizeof td); td.id = ID; td.ask = task; td.now = tnow; td.sleep = tnap; td.may_sleep = tmay; td.lock = tlk; td.unlock = tul; td.say = tsay;
    { pthread_t t[8]; int w0, w1, k;
      for (k = 0; k < 8; k++) pthread_create(&t[k], 0, k < 5 ? writer : reader, 0);
      usleep(50000);
      for (k = 0; k < 3; k++) { silent = 1; usleep(30000); w0 = writes; usleep(200000); w1 = writes; CHECK(w1 - w0 <= 5, "%d accesses in a doubt", w1 - w0); silent = 0; usleep(100000); CHECK(writes > w1 + 50, "all go on"); }
      CHECK(td.doubts >= 3 && td.doubts <= 9 && td.state == NVC_CARD_WELL, "%u doubts, state %d", td.doubts, td.state);
      silent = 1; usleep(1300000); CHECK(td.state == NVC_CARD_GONE, "threads: gone"); stop = 1;
      for (k = 0; k < 8; k++) pthread_join(t[k], 0);
      CHECK(!wrong, "%d wrong", wrong); }
    if (bad) return printf("doubtcheck: FAILED, %d of %d\n", bad, cases), 1;
    printf("doubtcheck: ok, %d checks\n", cases);
    return 0;
}
