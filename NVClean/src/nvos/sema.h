/*
 * sema.h: the counting semaphore behind os_acquire_semaphore; the resource manager's lock for the GPU is one, so every program that
 * opens the card, makes a channel or takes memory comes past it.
 *
 * Whoever is running may take it ahead of those who sleep: each of them needs a processor first, and handing it over every time would
 * make everybody wait for that. But not for ever: one who has waited for SEMA_FAIR_MS is handed it at the next release, before
 * anybody else, and those behind him in their order.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_SEMA_H
#define NVCLEAN_SEMA_H
#include "../mk.h"

#ifndef SEMA_FAIR_MS
#define SEMA_FAIR_MS 10
#endif
typedef struct sema_waiter { struct sema_waiter *next; uint64_t from; int has; } sema_waiter;
typedef struct { mk_mutex *m; int32_t count; sema_waiter *first, **last; } os_sema;

static int semaInit(os_sema *s, uint32_t count) { s->count = (int32_t)count; s->first = 0; s->last = &s->first; return (s->m = mk_mutex_alloc()) != 0; }
static int semaDue(const os_sema *s) { return s->first && mk_now_ns() - s->first->from >= SEMA_FAIR_MS * 1000000ull; }
static void semaLeaves(os_sema *s) { if (!(s->first = s->first->next)) s->last = &s->first; }
static int semaTry(os_sema *s)
{
    int got;
    mk_mutex_lock(s->m);
    if ((got = s->count > 0 && !semaDue(s))) s->count--;
    mk_mutex_unlock(s->m);
    return got;
}
static void semaTake(os_sema *s)
{
    sema_waiter w = { 0, 0, 0 };
    mk_mutex_lock(s->m);
    if (s->count > 0 && !semaDue(s)) s->count--;
    else {
        w.from = mk_now_ns();
        *s->last = &w; s->last = &w.next;
        while (!w.has) {
            if (s->count > 0 && s->first == &w) { s->count--; semaLeaves(s); break; }
            mk_mutex_sleep(s->m, &w, 0);
        }
        if (s->count > 0 && s->first) mk_wakeup(s->first, 1);       /* more than one place was free */
    }
    mk_mutex_unlock(s->m);
}
static void semaGive(os_sema *s)
{
    mk_mutex_lock(s->m);
    if (semaDue(s)) { sema_waiter *w = s->first; semaLeaves(s); w->has = 1; mk_wakeup(w, 1); }     /* w is gone once m is free */
    else { s->count++; if (s->first) mk_wakeup(s->first, 1); }
    mk_mutex_unlock(s->m);
}
#endif
