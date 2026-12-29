/*
 * card.c: every access of NVIDIA's code to the card's registers goes through here (src/rm/regs_rm.c, src/rm/kms_pio.h), for the rare read that
 * gets no answer: doubt.h. All of it runs on threads that may sleep, the card's interrupt too (os.c, gpu.cpp), so the one who meets the lost read decides, and all others wait.
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "doubt.h"
#include "../accel.h"

static volatile NvU32 *id_reg;
static mk_mutex *lock;
static struct nvc_doubt card;
static NvU64 slow_ticks;                /* NVC_DOUBT_SLOW_NS in the processor's clock */
static volatile int known, care_wanted, care_runs;
static NvU64 reads, ones_seen, began, said_at;

static NvU64 ticks(void) { NvU32 lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return (NvU64)hi << 32 | lo; }
static NvU32 ask(void *c) { return *id_reg; }
static uint64_t now(void *c) { return mk_now_ns(); }
static void nap(void *c, uint32_t ms) { mk_sleep_ms(ms); }
static int may_sleep(void *c) { return mk_can_block(); }
static void take(void *c) { mk_mutex_lock(lock); }
static void give(void *c) { mk_mutex_unlock(lock); }

/* After a lost read: messages of the card may have come while RM waited, so RM looks once; and the card's own processor (GSP) has to answer a call,
 * for the card may have lost a read of its own. If it doesn't, the card is given up the way NVIDIA's code does it. */
static void aftercare(void *unused)
{
    NvU32 st;
    while (__atomic_exchange_n(&care_wanted, 0, __ATOMIC_ACQ_REL)) {
        if (card.state != NVC_CARD_GONE) {
            nvc_gpu_interrupt();
            if (nvc_the_dev && nvc_the_dev->started) {
                NvU64 t0 = mk_now_ns();
                st = nvc_gsp_answers();
                mk_log("card: after the lost read its processor %s (0x%x, %llu us)", st ? "does NOT answer" : "answers", st,
                       (unsigned long long)((mk_now_ns() - t0) / 1000));
                if (st) {
                    mk_mutex_lock(lock);
                    __atomic_store_n(&card.state, NVC_CARD_GONE, __ATOMIC_RELEASE);
                    mk_mutex_unlock(lock);
                    mk_trace_pin_error("card: its processor does not answer after a lost read (0x%x): given up", st);
                }
            }
        }
        if (card.state == NVC_CARD_GONE && nvc_the_dev && nvc_the_dev->private_state) {
            if (nvc_card_enter()) { rm_check_for_gpu_surprise_removal(NULL, &nvc_the_dev->nv); nvc_card_leave(); }
            break;
        }
        mk_sleep_ms(1000);              /* not more often, should reads go on getting lost */
    }
    __atomic_store_n(&care_runs, 0, __ATOMIC_RELEASE);
}

static void say(void *c, int what, uint32_t reg, uint32_t v, uint32_t ms, uint32_t tries)
{
    switch (what) {
    case NVC_SAY_LOST_READ:
        mk_log("card: a read of register 0x%x got no answer, read again: 0x%x (%u ms; %u lost, %u times in doubt so far)", reg, v, ms, card.lost, card.doubts);
        mk_trace_pin("card: a read of register 0x%x got no answer, read again: 0x%x (%u ms)", reg, v, ms);
        break;
    case NVC_SAY_ANSWERS:
        mk_log("card: in doubt for %u ms at register 0x%x: it answers again, asked %u times (%u lost, %u times in doubt so far)", ms, reg, tries, card.lost, card.doubts);
        mk_trace_pin("card: in doubt for %u ms at register 0x%x: it answers again, asked %u times (0x%x now; %u lost, %u times in doubt so far)", ms, reg,
                     tries, v, card.lost, card.doubts);
        break;
    case NVC_SAY_GONE:
        mk_log("card: no answer for %u ms at register 0x%x, asked %u times: given up", ms, reg, tries);
        mk_trace_pin_error("card: no answer for %u ms at register 0x%x, asked %u times: given up", ms, reg, tries);
        break;
    default:
        mk_log("card: too many lost reads within a minute (%u in all, the last at register 0x%x, %u ms): given up", card.lost, reg, ms);
        mk_trace_pin_error("card: too many lost reads within a minute (%u in all, the last at register 0x%x, %u ms): given up", card.lost, reg, ms);
    }
    care_wanted = 1;
    if (!__atomic_exchange_n(&care_runs, 1, __ATOMIC_ACQ_REL) && mk_thread_start(aftercare, NULL)) care_runs = 0;
}

void nvc_card_watch_begin(const nvc_gpu_desc *desc)
{
    NvU64 t, c;
    if (known) return;
    if (!lock) lock = mk_mutex_alloc();
    if (!id_reg) id_reg = mk_map_phys(desc->bar[0].phys, 4, MK_CACHE_UNCACHED);
    if (!lock || !id_reg) return;
    card.id = *id_reg;
    if (card.id == 0xffffffffu) card.id = *id_reg;
    if (card.id == 0xffffffffu) return;             /* no answer even now: NVIDIA's own checks go on */
    card.ask = ask; card.now = now; card.sleep = nap; card.may_sleep = may_sleep; card.lock = take; card.unlock = give; card.say = say;
    t = mk_now_ns(); c = ticks();
    mk_delay_us(1000);
    slow_ticks = (ticks() - c) * NVC_DOUBT_SLOW_NS / (mk_now_ns() - t);
    began = said_at = mk_now_ns();
    __atomic_store_n(&known, 1, __ATOMIC_RELEASE);
    mk_trace_pin("card: ID 0x%08x; a read without an answer is repeated, and the card asked for %u ms before it is given up", card.id, NVC_DOUBT_MS);
}

NvU32 nvc_card_id(void) { return known ? card.id : 0; }
int nvc_card_here(void) { return nvc_doubt_gate(&card); }

struct one { volatile void *p; int bytes; };
static NvU32 load(void *arg)
{
    const struct one *o = arg;
    if (o->bytes == 4) return *(volatile NvU32 *)o->p;
    return o->bytes == 2 ? *(volatile NvU16 *)o->p : *(volatile NvU8 *)o->p;
}

NvU32 nvc_card_read(volatile void *p, int bytes, NvU32 reg)
{
    struct one o = { p, bytes };
    const NvU32 ones = 0xffffffffu >> (32 - 8 * bytes);
    NvU32 v;
    NvU64 t;
    if (!nvc_card_here()) return ones;
    t = ticks();
    v = load(&o);
    reads++;                                        /* threads may miss each other's: a figure for the log only */
    if (__builtin_expect(v != ones, 1) || !known) return v;
    t = ticks() - t;
    ones_seen++;
    return nvc_doubt_ones(&card, reg, ones, t * NVC_DOUBT_SLOW_NS / slow_ticks, load, &o);
}

/* The card's ID as it is now, all ones only when the card is gone. */
NvU32 nvc_card_ask(void) { return id_reg ? nvc_card_read(id_reg, 4, 0) : 0; }

/* Once a second, from RM's timer: the figures after 10 minutes, an hour, and then every hour. */
void nvc_card_figures(int at_once)
{
    const NvU64 t = mk_now_ns(), up = (t - began) / 1000000000, last = (said_at - began) / 1000000000;
    if (!known || (!at_once && !(up >= 600 && last < 600) && up / 3600 == last / 3600)) return;
    said_at = t;
    mk_log("card: %llu s, %llu register reads, %llu all ones, %u lost, %u times in doubt (longest %u ms), %u not repeated, %u in a hurry", (unsigned long long)up,
           (unsigned long long)reads, (unsigned long long)ones_seen, card.lost, card.doubts, card.longest_ms, card.unrepeated, card.hurried);
}
