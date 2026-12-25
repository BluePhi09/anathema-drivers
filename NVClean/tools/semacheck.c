/* semacheck.c: src/nvos/sema.h on the host: nobody gets in twice, nobody is forgotten, and one who waits beside programs that take the lock
 * again and again gets it soon. -DUNFAIR: without the hand-over, as it was: the last check has to fail then
 * SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#ifdef UNFAIR
#define SEMA_FAIR_MS 1000000
#endif
#include "../src/nvos/sema.h"

struct ev { void *at; pthread_cond_t c; struct ev *next; };
struct mk_mutex { pthread_mutex_t m; struct ev *sleeps; };
mk_mutex *mk_mutex_alloc(void) { mk_mutex *m = calloc(1, sizeof *m); pthread_mutex_init(&m->m, 0); return m; }
void mk_mutex_lock(mk_mutex *m) { pthread_mutex_lock(&m->m); }
void mk_mutex_unlock(mk_mutex *m) { pthread_mutex_unlock(&m->m); }
static mk_mutex *only;          /* the one there is: mk_wakeup isn't told */
int mk_mutex_sleep(mk_mutex *m, void *at, uint64_t us)
{
    struct ev e = { at, PTHREAD_COND_INITIALIZER, m->sleeps }, **p;
    (void)us; m->sleeps = &e;
    while (e.at) pthread_cond_wait(&e.c, &m->m);
    for (p = &m->sleeps; *p != &e; p = &(*p)->next) ;
    *p = e.next;
    return 1;
}
void mk_wakeup(void *at, int all) { (void)all; for (struct ev *e = only->sleeps; e; e = e->next) if (e->at == at) { e->at = 0; pthread_cond_signal(&e->c); } }
uint64_t mk_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static os_sema s;
static int places, inside, bad, stop;
static long takes[16];
static long taken;              /* by all the greedy ones */
static void busy(int us) { const uint64_t t = mk_now_ns(); while (mk_now_ns() - t < (uint64_t)us * 1000) ; }
static void in(void) { if (__atomic_add_fetch(&inside, 1, __ATOMIC_SEQ_CST) > places) bad = 1; }
static void *greedy(void *a)    /* gives it back only to take it again */
{
    const long i = (long)a;
    while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) {
        if (takes[i] % 7 == 3 && semaTry(&s)) ; else semaTake(&s);
        in(); busy(i % 2 ? 300 : 50); __atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST); semaGive(&s); __atomic_add_fetch(&taken, 1, __ATOMIC_SEQ_CST); takes[i]++;
    }
    return 0;
}
static int overtaken;           /* times somebody waited over 100 ms WHILE others got it again and again. On a full machine one also waits long only because
                                   the processor is elsewhere: the lock is then nobody's else, and that is no fault of it (a release build stopped at that) */
static uint64_t round_(int n, int threads)
{
    pthread_t t[16]; uint64_t worst = 0;
    places = n; stop = 0; semaInit(&s, (uint32_t)n); only = s.m;
    for (long i = 0; i < threads; i++) { takes[i] = 0; pthread_create(&t[i], 0, greedy, (void *)i); }
    for (int i = 0; i < 40; i++) {
        const long before = __atomic_load_n(&taken, __ATOMIC_SEQ_CST);
        const uint64_t a = mk_now_ns();
        semaTake(&s); const uint64_t took = mk_now_ns() - a; const long others = __atomic_load_n(&taken, __ATOMIC_SEQ_CST) - before; in(); __atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST); semaGive(&s);
        if (took > worst) worst = took;
        if (took > 100000000ull && others > 60) { overtaken++; printf("semacheck: waited %.1f ms, others took it %ld times meanwhile\n", (double)took / 1e6, others); }
        usleep(2000);
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < threads; i++) pthread_join(t[i], 0);
    if (s.count != n || s.first || s.last != &s.first) bad = 1;
    return worst;
}
int main(void)
{
    alarm(120);
    uint64_t worst = 0, w;
    for (int n = 1; n <= 3; n++) if ((w = round_(n, 6)) > worst) worst = w;
    /* six others at 0.3 ms each: 10 ms until it is due, and the others that were before it */
    printf("semacheck: longest wait beside six that take it again at once: %.1f ms\n", (double)worst / 1e6);
    if (bad) { printf("semacheck: FAILED: too many inside, or something left over\n"); return 1; }
    /* once or twice in 120: on a full machine the one that waits can stand still just before it is in the line; without the hand-over it is many times */
    if (overtaken > 2) { printf("semacheck: FAILED: one had to wait too long\n"); return 1; }
    printf("semacheck: ok\n");
    return 0;
}
