/*
 * mock.c: nvc_mock=1, a test hook for a mock NVIDIA PCI device (a QEMU model with the card's IDs, BARs, PRAMIN window
 * and BAR1 bind registers, but no GSP, no FSP and no display engine). Off by default; when off nothing here runs.
 *
 * On such a device NVIDIA's resource manager fails inside rm_init_adapter, by design, and everything NVClean does after
 * that cannot be reached. With nvc_mock=1 the start keeps the BAR checks, the record, the time limit and the panic
 * handler, calls none of NVIDIA's code (no rm_init_rm .. rm_init_adapter, no modesetting core), and runs NVClean's own
 * paths on the BARs instead:
 *   1. a BAR1 test without RM: four words written and read back through a write-combined mapping (what the console and
 *      the surface use) at 0x10000, 1 MiB, every power of two below the BAR size, BAR size - 64 KiB and
 *      nvc_mock_bar1_at=OFFSET; each also read through PRAMIN (BAR1 is in physical mode: offset = video memory). The
 *      words are put back afterwards (0x10000 is inside the boot screen);
 *   2. a display start without the modesetting core (kms.c): a surface at nvc_mock_surface=OFFSET, by default the
 *      first 64 KiB boundary after the boot screen, 1 for the boot screen's own place, at the boot mode, then the real hand-over;
 *   3. every stage is a numbered step, so nvc_pause and nvc_stop=N work and take today's undo path;
 *   4. nvc_mock_fail=STAGE fails a stage as if RM had returned an error, nvc_mock_hang=STAGE blocks there until the
 *      start's time limit fires. Stages: start, bar1test, surface, pattern, modeset; with nvc_sleep=2 pm_memory, pm_shut, pm_jobs_off,
 *      pm_screens_off, pm_save (before the sleep), pm_answer (nothing answers at the wake), pm_restore, pm_screens_on, pm_head, pm_jobs_on.
 *      fb_start: the framebuffer does not start, the record's threads run already (an unload by hand then has no service in its way).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVC_HOSTCHECK
#include "nvos.h"
#endif

int nvc_mock(void) { return mk_boot_arg("nvc_mock", 0) != 0; }

/* The offsets the BAR1 test writes at, ascending, without repeats. Pure: tools/hostcheck.c checks it. */
unsigned nvc_mock_offsets(NvU64 size, NvU64 extra, NvU64 *out, unsigned max)
{
    NvU64 c[80], p;
    unsigned n = 0, i, j, k = 0;
    c[n++] = 0x10000;
    for (p = 1ULL << 20; p < size && n < 70; p <<= 1) c[n++] = p;
    if (size > 0x20000) c[n++] = size - 0x10000;
    if (extra) c[n++] = extra;
    for (i = 0; i < n; i++) {                   /* insertion sort: a handful of values */
        NvU64 v = c[i];
        for (j = i; j > 0 && c[j - 1] > v; j--) c[j] = c[j - 1];
        c[j] = v;
    }
    for (i = 0; i < n && k < max; i++) {
        if (c[i] + 16 > size) continue;         /* four words must fit */
        if (k && out[k - 1] == c[i]) continue;
        out[k++] = c[i];
    }
    return k;
}

/* nvc_mock_fail / nvc_mock_hang name this stage. Pure but for the boot arguments. */
static int names(const char *arg, const char *stage)
{
    char v[32];
    unsigned i;
    if (!mk_boot_arg_str(arg, v, sizeof(v))) return 0;
    for (i = 0; stage[i] && v[i] == stage[i]; i++) {
    }
    return !stage[i] && !v[i];
}

/* 1 if nvc_mock_fail or nvc_mock_hang names this stage (no log line: for messages about it later) */
int nvc_mock_injected(const char *stage)
{
    return nvc_mock() && (names("nvc_mock_fail", stage) || names("nvc_mock_hang", stage));
}

#ifndef NVC_HOSTCHECK
/* 1: fail this stage. A hang waits for the time limit (gpu.c's timer, which puts BAR1 back and releases drawing),
 * then fails, as a start that comes back late does. */
int nvc_mock_at(const char *stage)
{
    if (!nvc_mock()) return 0;
    if (names("nvc_mock_hang", stage)) {
        NvU64 t0 = mk_now_ns(), limit = (mk_start_limit_s() + 30) * 1000000000ULL;
        mk_trace_pin("nvc_mock_hang=%s: blocking until the time limit", stage);
        while (!nvc_start_late() && mk_now_ns() - t0 < limit) mk_sleep_ms(100);
        mk_trace_pin_error("injected hang at stage %s (nvc_mock_hang): back after %llu ms, failing it", stage, (unsigned long long)((mk_now_ns() - t0) / 1000000));
        return 1;
    }
    if (names("nvc_mock_fail", stage)) {
        mk_trace_pin_error("injected failure at stage %s (nvc_mock_fail): it fails as if RM had returned an error", stage);
        return 1;
    }
    return 0;
}

/* BAR1 offsets RM would use: what gpu.c's bar1_window leaves it (256 MB of a larger BAR, or nvc_bar1mb). Failures
 * above that are recorded but do not stop the display, as RM never maps there. */
static NvU64 rm_window(const nvc_gpu_desc *g)
{
    NvU64 size = g->bar[1].size, want = mk_boot_arg("nvc_bar1mb", 256) << 20;
    if (size <= (256ULL << 20) || !want) return size;
    return want < size ? want : size;
}

/* Every offset is written, also past the first failure, so that the record shows how far a lost-writes region
 * reaches (the "last passing before the first failure" and the "highest passing" differ when it has holes). */
void nvc_mock_bar1_test(nvc_dev *d)
{
    const nvc_gpu_desc *g = &d->desc;
    NvU64 offs[72], best = 0, prefix = 0, first_bad = 0, win = rm_window(g);
    unsigned n = nvc_mock_offsets(g->bar[1].size, mk_boot_arg("nvc_mock_bar1_at", 0), offs, 72), i, k, passed = 0, tried = 0;
    int bad_in_window = 0, injected = 0, any_bad = 0, pramin, stopped = 0;

    nvc_stage("mock: BAR1 test");
    if (nvc_mock_at("bar1test")) injected = 1;
    pramin = injected ? 0 : nvc_pramin_open(g);
    for (i = 0; i < n && !injected; i++) {
        NvU64 off = offs[i];
        volatile NvU32 *p;
        NvU32 before[4], after[4], fb[4] = { 0, 0, 0, 0 };
        int bad = 0, fbad = 0;
        if (nvc_steps_stage("mock: BAR1 offset")) { stopped = 1; break; }
        tried++;
        p = mk_map_phys(g->bar[1].phys + off, 16, MK_CACHE_WC);
        if (!p) { mk_trace_pin_error("mock BAR1 +0x%llx: not mapped", (unsigned long long)off); bad = 4; goto rec; }
        for (k = 0; k < 4; k++) before[k] = p[k];
        for (k = 0; k < 4; k++) p[k] = 0x5a000000u | (i << 8) | k;
        __asm__ volatile("sfence; mfence" ::: "memory");
        for (k = 0; k < 4; k++) { after[k] = p[k]; if (after[k] != (0x5a000000u | (i << 8) | k)) bad++; }
        if (pramin)
            for (k = 0; k < 4; k++) { fb[k] = nvc_pramin_rd32(off + 4 * k); if (fb[k] != (0x5a000000u | (i << 8) | k)) fbad++; }
        for (k = 0; k < 4; k++) p[k] = before[k];
        __asm__ volatile("sfence" ::: "memory");
        mk_unmap((void *)p);
        mk_trace_pin("mock BAR1 +0x%llx: %s: read 0x%08x 0x%08x 0x%08x 0x%08x; video memory through PRAMIN %s0x%08x 0x%08x "
                     "0x%08x 0x%08x", (unsigned long long)off, bad || fbad ? "FAILED" : "PASSED", after[0], after[1],
                     after[2], after[3], !pramin ? "(not mapped) " : fbad ? "(WRONG) " : "", fb[0], fb[1], fb[2], fb[3]);
    rec:
        if (!bad && !fbad) {
            passed++;
            best = off;
            if (!any_bad) prefix = off;
        } else {
            if (!any_bad) first_bad = off;
            any_bad = 1;
            if (off < win) bad_in_window = 1;
        }
    }
    if (pramin) nvc_pramin_close();
    if (injected) {
        mk_trace_pin_error("mock BAR1 test: injected failure at stage bar1test (nvc_mock): no offset written");
    } else if (any_bad) {
        mk_trace_pin("mock BAR1 test: %u of %u offsets passed; all passed up to 0x%llx, first failure at 0x%llx, highest "
                     "passing 0x%llx; BAR1 %llu MB, RM window %llu MB%s", passed, tried, (unsigned long long)prefix,
                     (unsigned long long)first_bad, (unsigned long long)best, (unsigned long long)(g->bar[1].size >> 20),
                     (unsigned long long)(win >> 20), stopped ? " (stopped by nvc_stop)" : "");
    } else {
        mk_trace_pin("mock BAR1 test: %u of %u offsets passed, up to 0x%llx; BAR1 %llu MB, RM window %llu MB%s", passed,
                     tried, (unsigned long long)best, (unsigned long long)(g->bar[1].size >> 20),
                     (unsigned long long)(win >> 20), stopped ? " (stopped by nvc_stop)" : "");
    }
    d->bar1_ok = !bad_in_window && !injected;
    if (injected) {
        mk_trace_error("mock BAR1 test: injected failure at stage bar1test: the display will not be started");
        mk_console("nvclean: nvc_mock: injected failure at stage bar1test: not starting the display");
    } else if (bad_in_window && nvc_card_gone(g)) {
        mk_log("BAR1 test failed because the card is gone: the display will not be started");
    } else if (bad_in_window) {
        mk_trace_error("mock BAR1 test: CPU writes through BAR1 did not reach video memory inside RM's window");
        mk_console("nvclean: writes to video memory through BAR1 do not read back: not starting the display");
        mk_log("BAR1 test failed: the display will not be started (nvc_bar1check=0 starts it anyway)");
    }
}
#endif
