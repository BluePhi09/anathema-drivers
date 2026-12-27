/* doubt.h: a register read got no answer. Seen on an RTX 3070 about once in 6 to 7 hours of work (PCIe completion time-out, 48 ms); the read then
 * gives all ones. NVIDIA's code asks for the card's ID (PMC_BOOT_0) twice in the same moment and otherwise gives the card up for good. Here the card is
 * IN DOUBT first: it is asked for NVC_DOUBT_MS, every other access to its registers waits meanwhile, and the lost read is read again, so that nobody
 * takes its all ones for data.
 *
 * Why the card can be trusted once its ID is there again: the PCIe link repeats a write until it is acknowledged; writes are only dropped when the
 * link goes down, and that resets the card, which then answers nothing at its old address (BAR0 and memory decoding are gone). What the card itself makes of a lost
 * read of ITS OWN is asked afterwards (card.c, aftercare).
 *
 * No kernel and no NVIDIA headers: tools/doubtcheck.c runs it over a made-up card.
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_DOUBT_H
#define NVCLEAN_DOUBT_H
#include <stdint.h>

#define NVC_DOUBT_MS 1000u          /* so long is the card asked before it is given up */
#define NVC_DOUBT_STEP_MS 50u       /* the longest wait between two questions; they begin at 1 ms */
#define NVC_DOUBT_SLOW_NS 20000u    /* an answer takes about 1 us; the shortest PCIe time limit is 50 us */
#define NVC_DOUBT_MANY 30u          /* so many lost reads within a minute: the card is no use either */
#define NVC_DOUBT_ALL_MS 3000u      /* or so long without an answer within a minute, all together: the desktop stands still in that time */
#define NVC_DOUBT_MANY_NS 60000000000ull

enum { NVC_CARD_WELL, NVC_CARD_DOUBT, NVC_CARD_GONE /* for the rest of this start */ };
enum { NVC_SAY_LOST_READ, NVC_SAY_ANSWERS, NVC_SAY_GONE, NVC_SAY_TOO_MANY };

struct nvc_doubt {
    /* set once, before the first read */
    uint32_t id;                                    /* PMC_BOOT_0 of the card that was started */
    uint32_t (*ask)(void *ctx);                     /* reads it */
    uint64_t (*now)(void *ctx);                     /* ns */
    void (*sleep)(void *ctx, uint32_t ms);
    int (*may_sleep)(void *ctx);
    void (*lock)(void *ctx);                        /* a sleeping lock: held by the one who asks, all others wait for it */
    void (*unlock)(void *ctx);
    /* no lock held. ms, tries: how long and how often it was asked; v: what the register holds */
    void (*say)(void *ctx, int what, uint32_t reg, uint32_t v, uint32_t ms, uint32_t tries);
    void *ctx;

    volatile int state;
    uint64_t at[NVC_DOUBT_MANY];                    /* the last lost reads, and what they cost */
    uint32_t cost[NVC_DOUBT_MANY];
    uint32_t next;
    uint32_t lost, doubts, longest_ms, unrepeated, hurried;
};

/* Registers that a read changes: a second read tells something else, whether or not the first one reached the card. In what NVIDIA publishes
 * (common/inc/swref; tools/doubtports.sh looks through it at every build and runs each one through this) these are the data ports of the falcons, which move on by
 * themselves: IMEMD 0x184 + 16 n, IMEMT 0x188 + 16 n, DMEMD 0x1c4 + 8 n, EMEMD 0xac4 + 8 n in a falcon's 4 KiB, and the FIFOs of FSP and OOB. Locks
 * taken by reading (the falcons' MUTEX_ID) are in none of the headers and RM reads none; their offsets, 0x488 and 0x48c in PMU's and SEC2's 4 KiB, are kept out all
 * the same. From 0xb00000 on there are no falcons, but the interrupt and time registers. */
static inline int nvc_doubt_port(uint32_t reg)
{
    const uint32_t at = reg & 0xfff;
    if (reg >= 0xb00000) return 0;
    if (reg >= 0x8f1e00 && reg < 0x8f2000) return 1;                        /* NV_PFSP_MNOC_* */
    if (reg >= 0x8a9e00 && reg < 0x8aa000) return 1;                        /* NV_POOBHUB_PEREGRINE_MNOC_* */
    return (at >= 0x184 && at < 0x1c4 && ((at & 0xf) == 4 || (at & 0xf) == 8)) || (at >= 0x1c4 && at < 0x204 && (at & 7) == 4) ||
           (at >= 0xac4 && at < 0xb04 && (at & 7) == 4) || at == 0x488 || at == 0x48c;
}

/* Before every access, so one load and one branch while all is well. 1: go on; 0: the card is gone, no access (each would take the PCIe time limit). */
static inline int nvc_doubt_gate(struct nvc_doubt *d)
{
    while (__builtin_expect(__atomic_load_n(&d->state, __ATOMIC_RELAXED) != NVC_CARD_WELL, 0)) {
        if (d->state == NVC_CARD_GONE) return 0;
        if (!d->may_sleep(d->ctx)) return 1;
        d->lock(d->ctx);
        d->unlock(d->ctx);
    }
    return 1;
}

/* With the lock. How many ms of the last minute were spent without an answer. */
static inline uint32_t nvc_doubt_spent(const struct nvc_doubt *d, uint64_t now)
{
    uint32_t i, sum = 0;
    for (i = 0; i < NVC_DOUBT_MANY; i++) if (d->at[i] && now - d->at[i] < NVC_DOUBT_MANY_NS) sum += d->cost[i];
    return sum;
}

/* With the lock: one more lost read that cost so many ms; 1: that was too much. */
static inline int nvc_doubt_count(struct nvc_doubt *d, uint64_t now, uint32_t cost)
{
    const uint64_t oldest = d->at[d->next];
    d->at[d->next] = now;
    d->cost[d->next] = cost;
    d->next = (d->next + 1) % NVC_DOUBT_MANY;
    d->lost++;
    return (oldest && now - oldest < NVC_DOUBT_MANY_NS) || nvc_doubt_spent(d, now) >= NVC_DOUBT_ALL_MS;
}

/* The register once more, the card's ID being right. 1: *v is what it holds. Twice, because of a card that loses every second read. */
static inline int nvc_doubt_again(struct nvc_doubt *d, uint32_t reg, uint32_t ones, uint32_t (*again)(void *), void *arg, uint32_t *v)
{
    *v = ones;
    if (nvc_doubt_port(reg)) { d->unrepeated++; return 1; }
    if ((*v = again(arg)) != ones || (*v = again(arg)) != ones) return 1;
    return d->ask(d->ctx) == d->id;                 /* it holds all ones, or that was lost, too */
}

static inline uint32_t nvc_doubt_ms(uint64_t from, uint64_t to) { return to > from ? (uint32_t)((to - from) / 1000000) : 0; }

/* A read of reg gave all ones after took_ns. Returns what to go on with; all ones when that is what the register holds, or when the card is gone. */
static inline uint32_t nvc_doubt_ones(struct nvc_doubt *d, uint32_t reg, uint32_t ones, uint64_t took_ns, uint32_t (*again)(void *), void *arg)
{
    const uint64_t t = d->now(d->ctx);
    const uint32_t id = d->ask(d->ctx);
    uint32_t v = ones, tries = 1, wait = 1, ms, limit;
    uint64_t t0 = t - took_ns, asked;
    int what = NVC_SAY_ANSWERS;
    if (id == d->id && took_ns < NVC_DOUBT_SLOW_NS) return ones;            /* by far the most: a register that holds all ones */
    if (id == d->id && nvc_doubt_port(reg)) { d->unrepeated++; return ones; }      /* slow or lost: a second read would tell nothing about it */
    if (!d->may_sleep(d->ctx)) {                    /* nothing is decided here: the next access from a thread does that */
        d->hurried++;
        for (tries = 0; tries < 3; tries++) if (d->ask(d->ctx) == d->id && nvc_doubt_again(d, reg, ones, again, arg, &v)) return v;
        return ones;
    }
    asked = d->now(d->ctx);
    d->lock(d->ctx);
    if (d->state == NVC_CARD_GONE) { d->unlock(d->ctx); return ones; }
    if (d->now(d->ctx) - asked > 1000000) t0 = d->now(d->ctx);              /* somebody else's doubt: that time is counted already */
    if (id == d->id && nvc_doubt_again(d, reg, ones, again, arg, &v)) {
        if (v == ones) { d->unlock(d->ctx); return ones; }      /* only slow */
        what = NVC_SAY_LOST_READ;
    } else {
        d->doubts++;
        __atomic_store_n(&d->state, NVC_CARD_DOUBT, __ATOMIC_RELEASE);
        limit = nvc_doubt_spent(d, t0);
        limit = limit >= NVC_DOUBT_ALL_MS ? 0 : NVC_DOUBT_ALL_MS - limit;
        if (limit > NVC_DOUBT_MS) limit = NVC_DOUBT_MS;
        for (;;) {
            tries++;
            if (d->ask(d->ctx) == d->id && nvc_doubt_again(d, reg, ones, again, arg, &v)) break;
            v = ones;
            if (nvc_doubt_ms(t0, d->now(d->ctx)) >= limit) { what = NVC_SAY_GONE; break; }
            d->sleep(d->ctx, wait);
            wait = wait * 2 > NVC_DOUBT_STEP_MS ? NVC_DOUBT_STEP_MS : wait * 2;
        }
    }
    ms = nvc_doubt_ms(t0, d->now(d->ctx));
    if (ms > d->longest_ms) d->longest_ms = ms;
    if (nvc_doubt_count(d, d->now(d->ctx), ms) && what != NVC_SAY_GONE) { what = NVC_SAY_TOO_MANY; v = ones; }
    __atomic_store_n(&d->state, what == NVC_SAY_GONE || what == NVC_SAY_TOO_MANY ? NVC_CARD_GONE : NVC_CARD_WELL, __ATOMIC_RELEASE);
    d->unlock(d->ctx);
    d->say(d->ctx, what, reg, v, ms, tries);
    return v;
}
#endif
