/* gatecheck.c: host check of src/nvos/cardgate.h (build.sh runs it): threads that go through the gate while it is shut, opened and lost.
 * SPDX-License-Identifier: MIT */
#include "../src/nvos/cardgate.h"
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "gatecheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
static void nap(unsigned ms) { usleep(ms * 100); }              /* ten times as fast as in the kernel */

static struct nvc_gate g;
static volatile int asleep, hit, over, calls, refused;

static void *client(void *arg)
{
    while (!over) {
        int i;
        if (!nvc_gate_enter(&g, 1, nap)) { __atomic_add_fetch(&refused, 1, __ATOMIC_SEQ_CST); return arg; }
        for (i = 0; i < 50; i++) if (__atomic_load_n(&asleep, __ATOMIC_SEQ_CST)) __atomic_store_n(&hit, 1, __ATOMIC_SEQ_CST);      /* a call while the card sleeps */
        nvc_gate_leave(&g);
        __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    }
    return arg;
}

int main(void)
{
    enum { N = 8 };
    pthread_t t[N];
    int i, before;
    /* one alone */
    CHECK(nvc_gate_enter(&g, 1, nap) && g.inside == 1);
    CHECK(!nvc_gate_shut(&g, 5, nap));                          /* somebody hangs inside: said, not waited for */
    CHECK(!nvc_gate_enter(&g, 0, nap) && g.inside == 1);        /* who can't wait is sent away */
    nvc_gate_leave(&g);
    CHECK(nvc_gate_shut(&g, 0, nap) && nvc_gate_is(&g) == NVC_GATE_SHUT);
    nvc_gate_set(&g, NVC_GATE_LOST);
    CHECK(!nvc_gate_enter(&g, 1, nap) && nvc_gate_shut(&g, 5, nap) && nvc_gate_is(&g) == NVC_GATE_LOST);        /* lost stays lost */
    nvc_gate_set(&g, NVC_GATE_OPEN);

    for (i = 0; i < N; i++) pthread_create(&t[i], 0, client, 0);
    for (i = 0; i < 300; i++) {
        CHECK(nvc_gate_shut(&g, 10000, nap));
        __atomic_store_n(&asleep, 1, __ATOMIC_SEQ_CST);
        usleep(200);
        __atomic_store_n(&asleep, 0, __ATOMIC_SEQ_CST);
        before = calls;
        nvc_gate_set(&g, NVC_GATE_OPEN);
        while (calls == before) usleep(10);                     /* they go on */
    }
    CHECK(!hit && !refused);
    CHECK(nvc_gate_shut(&g, 10000, nap));
    nvc_gate_set(&g, NVC_GATE_LOST);                            /* nobody waits for ever */
    for (i = 0; i < N; i++) pthread_join(t[i], 0);
    CHECK(refused == N && !g.inside);
    if (fails) return 1;
    printf("gatecheck: all ok (%d calls around 300 sleeps)\n", calls);
    return 0;
}
