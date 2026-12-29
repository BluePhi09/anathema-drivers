/*
 * pm.c: a system sleep that keeps RM, its clients and their video memory (nvc_sleep=2), NVIDIA's own way: rm_power_management and nvKmsSuspend. The order is
 * pmseq.h's, the way into RM for everybody else cardgate.h's. What NVIDIA's Linux layer does around it is kernel-open/nvidia/nv.c 4607-4990.
 *
 * Not for a card that lost its place on the bus at the wake: src/kext/fb.cpp asks for its ID before nvc_pm_up.
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "pmseq.h"
#include "tmpfile.h"
#include "../accel.h"

/* ---- RM's file for the video memory ---- */
static struct nvc_file file;
static volatile int making;                         /* nvc_pm_prepare is at it */
static NvU64 file_end;                              /* ns: the reservation gives up then */
static void *file_get(unsigned long long n) { return mk_alloc(n); }
static void file_put(void *p, unsigned long long n) { mk_free(p, n); }
static int file_late(void) { return mk_now_ns() >= file_end; }

NV_STATUS NV_API_CALL os_allocate_temporary_file(void **f, NvU64 size)
{
    if (making || file.open || !file.n || size > nvc_file_size(&file)) {
        mk_log("sleep: RM wants %llu MB for the video memory, %llu MB are reserved%s", (unsigned long long)(size >> 20),
               (unsigned long long)(nvc_file_size(&file) >> 20), file.open ? " and in use" : "");
        return NV_ERR_NO_MEMORY;
    }
    file.open = 1;
    *f = &file;
    return NV_OK;
}
void NV_API_CALL os_close_file(void *f) { if (f) ((struct nvc_file *)f)->open = 0; }
NV_STATUS NV_API_CALL os_write_file(void *f, NvU8 *b, NvU64 s, NvU64 o) { return f && !nvc_file_copy(f, b, s, o, 1) ? NV_OK : NV_ERR_GENERIC; }
NV_STATUS NV_API_CALL os_read_file(void *f, NvU8 *b, NvU64 s, NvU64 o) { return f && !nvc_file_copy(f, b, s, o, 0) ? NV_OK : NV_ERR_GENERIC; }

/* ---- the steps ---- */
#define SHUT_MS 2000                                /* RM's longest calls are shorter; one that hangs is not waited for */
#define DRAIN_MS 1500

static struct nvc_pm pm;
static int slept;                                   /* nvc_pm_down ran and nvc_pm_up not yet */

int nvc_pm_on(void) { static int on = -1; if (on < 0) on = mk_boot_arg("nvc_sleep", 0) == 2; return on; }

static int step(const char *what, int bad)
{
    mk_trace_pin("sleep: %s: %s", what, bad ? "FAILED" : "done");
    mk_log("sleep: %s: %s", what, bad ? "FAILED" : "done");
    return bad;
}

static int card_is_there(void) { return !nvc_card_id() || nvc_card_ask() == nvc_card_id(); }

static int p_shut(void)
{
    int bad = !nvc_gate_shut(&nvc_card_gate, SHUT_MS, nvc_gate_nap);
    if (!bad && !card_is_there()) { mk_log("sleep: the card does not answer"); bad = 1; }
    return step("no more calls", bad || nvc_mock_at("pm_shut"));
}
static void p_drain(void)
{
    const int left = nvc_accel_drain(DRAIN_MS);
    mk_log("sleep: jobs: %d channels were still working", left);
}
static int p_jobs_off(void)
{
    nv_state_t *nv = &nvc_the_dev->nv;
    NvU32 st = 0;
    if (nvc_mock_at("pm_jobs_off")) return step("jobs off", 1);
    if (nvc_mock()) return step("jobs off", 0);
    if ((st = rm_ref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_FINE))) mk_log("sleep: rm_ref_dynamic_power 0x%x", st);
    if ((st = rm_stop_user_channels(NULL, nv))) mk_log("sleep: rm_stop_user_channels 0x%x", st);
    return step("jobs off", st != 0);
}
static int p_screens_off(void) { return step("screens off", nvc_mock_at("pm_screens_off") || nvc_display_rest()); }
static int p_save(void) { return step("video memory saved", nvc_mock_at("pm_save") || nvc_gpu_save()); }
static void p_quiet(void) { step("quiet", nvc_gpu_quiet()); }
static void p_listen(void) { nvc_gpu_listen(); }
static int p_restore(void) { return step("card back", nvc_mock_at("pm_restore") || nvc_gpu_restore()); }
static int p_screens_on(void) { return step("screens on", nvc_mock_at("pm_screens_on") || nvc_display_wake()); }
static int p_jobs_on(void)
{
    nv_state_t *nv = &nvc_the_dev->nv;
    NvU32 st;
    if (nvc_mock_at("pm_jobs_on")) return step("jobs on", 1);
    if (nvc_mock()) return step("jobs on", 0);
    if ((st = rm_restart_user_channels(NULL, nv))) mk_log("wake: rm_restart_user_channels 0x%x", st);
    rm_unref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_FINE);
    return step("jobs on", st != 0);
}
static void p_open(void) { nvc_gate_set(&nvc_card_gate, NVC_GATE_OPEN); }
static void p_lose(const char *why)
{
    nvc_gate_set(&nvc_card_gate, NVC_GATE_LOST);
    nvc_display_lost();
    mk_trace_pin_error("wake: %s: every program using the card is told that it is gone; nothing of it is used until the next start", why);
    mk_log("wake: %s: the card counts as gone until the next start", why);
}

static const struct nvc_pm_steps steps = {
    .shut = p_shut, .drain = p_drain, .jobs_off = p_jobs_off, .screens_off = p_screens_off, .save = p_save, .quiet = p_quiet, .listen = p_listen,
    .restore = p_restore, .screens_on = p_screens_on, .jobs_on = p_jobs_on, .open = p_open, .lose = p_lose,
};

/* While everything still runs and may wait for memory: as much as is used now and a good quarter more, for what is allocated until the sleep.
 * It runs on a thread of its own and may be stuck when macOS sleeps all the same: `making` says that the file isn't one yet. */
static volatile int unwanted;

static int wanted(NvU64 *want)
{
    NvU64 used = 0;
    if (nvc_mock()) used = nvc_mock_used();
    else if (nvc_vram_used(&used)) { mk_log("sleep: RM does not say how much video memory is used"); return -1; }
    *want = used + used / 4 + (64ull << 20);
    return *want > mk_memory_size() / 2;
}

int nvc_pm_fits(void) { NvU64 want; return !nvc_the_dev || nvc_gate_is(&nvc_card_gate) != NVC_GATE_OPEN || wanted(&want) <= 0; }

int nvc_pm_prepare(void)
{
    const NvU64 t = mk_now_ns();
    NvU64 want = 0;
    int e;
    if (!nvc_the_dev || nvc_gate_is(&nvc_card_gate) != NVC_GATE_OPEN || file.open || __atomic_exchange_n(&making, 1, __ATOMIC_SEQ_CST)) return -1;
    unwanted = 0;
    file_end = t + 20 * 1000000000ULL;              /* macOS waits 30 s for an answer */
    e = wanted(&want) || nvc_mock_at("pm_memory") ? -1 : nvc_file_make(&file, want, file_get, file_put, file_late);
    mk_log("sleep: %llu MB of memory %s for what is in the card's, %llu ms", (unsigned long long)(want >> 20), e ? "could NOT be reserved" : "reserved",
           (unsigned long long)((mk_now_ns() - t) / 1000000));
    __atomic_store_n(&making, 0, __ATOMIC_SEQ_CST);
    if (__atomic_exchange_n(&unwanted, 0, __ATOMIC_SEQ_CST)) nvc_pm_unprepare();
    return e;
}

/* The sleep was called off after nvc_pm_prepare, or it is over. */
void nvc_pm_unprepare(void)
{
    __atomic_store_n(&unwanted, 1, __ATOMIC_SEQ_CST);
    if (__atomic_exchange_n(&making, 1, __ATOMIC_SEQ_CST)) return;      /* whoever is at it does it */
    if (__atomic_exchange_n(&unwanted, 0, __ATOMIC_SEQ_CST) && !slept && !file.open) nvc_file_drop(&file, file_put);
    __atomic_store_n(&making, 0, __ATOMIC_SEQ_CST);
}

/* 0: at rest. Otherwise it is lost at the wake; macOS sleeps all the same */
int nvc_pm_down(void)
{
    if (!nvc_the_dev || nvc_gate_is(&nvc_card_gate) == NVC_GATE_LOST) return -1;
    slept = 1;
    return nvc_pm_seq_down(&pm, &steps);
}

/* there: the card is on the bus and the one it was. If not it is not touched. 0: everything goes on where it was */
int nvc_pm_up(int there)
{
    int e;
    if (!slept) return -1;
    if (!there) { pm.saved = 0; pm.failed = "it does not answer after the sleep"; }
    e = nvc_pm_seq_up(&pm, &steps);
    slept = 0;
    if (e) file.open = 0;                           /* RM never closes it any more, and nobody calls RM */
    nvc_pm_unprepare();
    return e;
}
