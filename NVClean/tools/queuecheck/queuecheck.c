/* queuecheck: the work queues of nvos/os.c, on threads. An item that never ends (RM waiting for a card that does not answer) must
 * cost the caller a limited time, and nothing may be freed under it. The clock runs 100 times too fast. SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#define CHECK(c) do { if (!(c)) { printf("queuecheck.c:%d: %s\n", __LINE__, #c); exit(1); } } while (0)
typedef uint64_t NvU64;
typedef unsigned NV_STATUS, NvBool;
enum { NV_OK = 0, NV_ERR_NO_MEMORY, NV_ERR_INVALID_STATE, NV_ERR_TIMEOUT, NV_TRUE = 1, NV_FALSE = 0, MK_STACK_WORK = 0 };
#define NV_API_CALL
#define mk_trace(...) ((void)0)
#define mk_trace_error(...) ((void)0)
typedef struct { pthread_mutex_t m; pthread_cond_t c; } mk_mutex;
static uint64_t mk_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (t.tv_sec * 1000000000ULL + t.tv_nsec) * 100; }
static void *mk_alloc(size_t n) { return calloc(1, n); }
static void mk_free(void *p, size_t n) { (void)n; free(p); }
static mk_mutex *mk_mutex_alloc(void) { mk_mutex *m = calloc(1, sizeof(*m)); pthread_mutex_init(&m->m, NULL); pthread_cond_init(&m->c, NULL); return m; }
static void mk_mutex_free(mk_mutex *m) { free(m); }
static void mk_mutex_lock(mk_mutex *m) { pthread_mutex_lock(&m->m); }
static void mk_mutex_unlock(mk_mutex *m) { pthread_mutex_unlock(&m->m); }
/* every wait looks again after 1 ms, so a wake-up needs nothing here */
static int mk_mutex_sleep(mk_mutex *m, void *ev, uint64_t us) { (void)ev; (void)us; pthread_mutex_unlock(&m->m); usleep(1000); pthread_mutex_lock(&m->m); return 1; }
static void mk_wakeup(void *ev, int all) { (void)ev; (void)all; }
static void mk_stack_run(int which, void (*fn)(void *), void *arg) { (void)which; fn(arg); }
struct start { void (*fn)(void *); void *arg; };
static void *go(void *p) { struct start s = *(struct start *)p; free(p); s.fn(s.arg); return NULL; }
static int mk_thread_start(void (*fn)(void *), void *arg)
{
    pthread_t t; struct start *s = malloc(sizeof(*s)); s->fn = fn; s->arg = arg;
    if (pthread_create(&t, NULL, go, s)) return -1;
    return pthread_detach(t);
}
static volatile int done, stuck, let;
static void rm_execute_work_item(void *sp, void *data) { (void)sp; if (data) { stuck = 1; while (!let) usleep(500); } __sync_fetch_and_add(&done, 1); }
struct os_work_queue *nvc_work_queue_create(const char *name);
extern struct os_work_queue *nvc_global_queue;
#include "parts.inc"

int main(void)
{
    struct os_work_queue *q = nvc_work_queue_create("a");
    for (int i = 0; i < 20; i++) CHECK(os_queue_work_item(q, NULL) == NV_OK);
    CHECK(os_flush_work_queue(q, NV_TRUE) == NV_OK && done == 20);
    CHECK(os_queue_work_item(q, NULL) == NV_OK && nvc_work_queue_destroy(q) == 0 && done == 21);
    alarm(20);                                      /* the old code waited for ever */
    q = nvc_work_queue_create("b");
    CHECK(os_queue_work_item(q, q) == NV_OK);
    while (!stuck) usleep(500);
    CHECK(os_flush_work_queue(q, NV_TRUE) == NV_ERR_TIMEOUT);
    CHECK(nvc_work_queue_destroy(q) == -1);
    CHECK(os_queue_work_item(q, NULL) == NV_ERR_INVALID_STATE);
    let = 1;                                        /* it ends after all: its queue is still there */
    for (int i = 0; i < 2000 && q->running; i++) usleep(1000);
    CHECK(!q->running && done == 22);
    printf("queuecheck: ok\n");
    return 0;
}
