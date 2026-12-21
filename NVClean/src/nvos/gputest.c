/*
 * gputest.c: the first work on the GPU, done by the driver itself in one boot: a channel, a semaphore, copies, a compute
 * program, each checked. Off unless the boot argument nvc_gputest=1 is given. It exists because it needs nothing but the
 * kext and the Data volume: no program to install, no login, no stick that mounts.
 *
 * It starts nvc_gputest_delay seconds (default 40) after the display is up and uses the same backend as the GPU user
 * client (accel.c), so a user's RM client, channel and privilege. The result is /private/var/db/nvclean.gpu, ROWS lines of
 * at most COLS - 1 characters, rewritten in place and flushed to the drive:
 *
 *  - every step is in the file as RUNNING before it starts, so a freeze or reset shows where it was;
 *  - a second thread watches the steps. One that does not come back is given up and written down; nothing here panics;
 *  - the first step that fails ends the test. What it used stays allocated then: the card may still reach it, and freeing
 *    a stuck channel is one more thing that could go wrong while the display runs;
 *  - a file that still says RUNNING at the next start of the test is a boot that died in it. Then the test does not run
 *    and the file keeps what it had, until nvc_gputest=2 asks for it anyway.
 *
 * Only accel.h and mk.h are used, so tools/gputestcheck.c runs all of this on the build machine over the model of RM and
 * the GPU.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include "../mk.h"
#include "../accel.h"
#include "../uapi/agpu-shader.h"

#define COLS 80
#define ROWS 24
#define SYS_SIZE 0x100000u
#define VID_SIZE 0x200000u
#define VID_VA 0x40000000ull
/* in the system memory buffer at SHADER_VA; AT_CODE .. AT_DATA are in agpu-shader.h */
#define AT_SEM 0x30000u
#define AT_PUSH 0x40000u
#define AT_FROM 0x80000u
#define AT_TO 0xa0000u
#define COPY_BYTES 0x10000u
#define GUARD 64u                       /* words behind a target that must stay as they were */
#define FILL 0xa5a5a5a5u
#define GPU_WAIT_MS 5000u

enum { WAITING, RUNNING, PASSED, FAILED, GIVEN_UP };
static const char *const stateName[] = { "-", "RUNNING", "PASS", "FAIL", "FAIL" };

static char page[ROWS * COLS + 1];
static char title[COLS], card[COLS], before[COLS], notes[4][COLS];
static const char *result = "WAITING";
static char resultNote[56];
static struct { int state; uint32_t ms; char note[44]; } st[12];
static mk_mutex *mu;
static volatile int cur = -1, over, finished, busy;
static volatile uint64_t startedNs;

static nvc_accel_conn *conn;
static nvc_accel_chan *chan;
static nvc_accel_bo *sysBo, *vidBo;
static mk_dma *sysMem;
static volatile uint32_t *sys;
static uint32_t cls[2], pushAt;
static uint32_t *P, pn;

static void put(char *to, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void put(char *to, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    mk_vsnprintf(to, size, fmt, ap);
    va_end(ap);
}

/* ---- the work ---------------------------------------------------------------------------------------------------- */
static uint32_t pattern(uint32_t i, uint32_t seed) { return (i * 0x9e3779b9u) ^ (seed * 0x85ebca6bu) ^ (i >> 7); }
static void m(uint32_t sub, uint32_t method, uint32_t n) { P[pn++] = 1u << 29 | n << 16 | sub << 13 | method >> 2; }
static void d(uint32_t v) { P[pn++] = v; }
static void begin(void)                 /* each push gets its own 1 KiB: none is written while the card may read it */
{
    P = (uint32_t *)(uintptr_t)sys + (AT_PUSH + pushAt) / 4;
    pushAt = (pushAt + 1024) % 0x10000;
    pn = 0;
}

static void failNote(int s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void failNote(int s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    mk_vsnprintf(st[s].note, sizeof(st[s].note), fmt, ap);
    va_end(ap);
}

static int refused(int s, const char *what, int e)
{
    uint32_t w = 0, status = 0;
    nvc_accel_last_failure(&w, &status);
    if (status) failNote(s, "%s %d: RM 0x%x->0x%x", what, e, w, status);
    else failNote(s, "%s: error %d", what, e);
    return 0;
}

/* hands the push over and waits until the card has done it. *us: how long that took */
static int run(int s, uint64_t *us)
{
    struct agpu_exec_push p = { 0 };
    uint64_t seq = 0, t0;
    int e;
    p.va = SHADER_VA + (uint64_t)((uintptr_t)P - (uintptr_t)sys);
    p.va_len = pn * 4;
    t0 = mk_now_ns();
    if ((e = nvc_accel_chan_push(chan, &p, 1, &seq))) return refused(s, "push", e);
    for (;;) {
        uint64_t ns = mk_now_ns() - t0;
        if (nvc_accel_chan_completed(chan) >= seq) {
            __sync_synchronize();
            *us = ns / 1000;
            if (!nvc_accel_chan_error(chan)) return 1;
        }
        if (nvc_accel_chan_error(chan)) {
            struct nvc_accel_chan_info i;
            nvc_accel_chan_info(chan, &i);
            failNote(s, "channel killed by RM: Xid %u", i.xid);
            return 0;
        }
        if (ns > GPU_WAIT_MS * 1000000ull) {
            failNote(s, "timeout: not done after %u s", GPU_WAIT_MS / 1000);
            return 0;
        }
        if (ns < 2000000) mk_delay_us(10); else mk_sleep_ms(1);
    }
}

/* n words at `at` follow want(i); the GUARD words behind them are still FILL */
static int check(int s, uint32_t at, uint32_t n, uint32_t seed, int computed, uint64_t us)
{
    uint32_t i, bad = 0, first = 0, got = 0, want = 0;
    for (i = 0; i < n + GUARD; i++) {
        uint32_t w = i >= n ? FILL : pattern(i, seed), v = sys[at / 4 + i];
        if (computed && i < n) w = w * SHADER_MUL + i;
        if (v == w) continue;
        if (!bad++) { first = i; got = v; want = w; }
    }
    if (!bad) { failNote(s, "%u words right, %llu us", n, (unsigned long long)us); return 1; }
    failNote(s, "%u of %u words wrong", bad, n + GUARD);
    put(notes[3], COLS, "first wrong word %u: want 0x%08x, got 0x%08x", first, want, got);
    return 0;
}

static void fill(uint32_t at, uint32_t n, uint32_t seed)
{
    uint32_t i;
    for (i = 0; i < n; i++) sys[at / 4 + i] = pattern(i, seed);
}
static void blank(uint32_t at, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) sys[at / 4 + i] = FILL;
}

static int doOpen(int s)
{
    static struct agpu_device_info info;        /* not on the stack above RM */
    uint32_t n = 0;
    int e;
    if (!nvc_accel_ready()) { failNote(s, "the GPU does not take clients"); return 0; }
    if (!(nvc_accel_features() & AGPU_FEATURE_EXEC)) { failNote(s, "no channels for this card family"); return 0; }
    if ((e = nvc_accel_open(&conn))) return refused(s, "open", e);
    if ((e = nvc_accel_vm_init(conn, 1ull << 39, 1ull << 39))) return refused(s, "address space", e);
    if ((e = nvc_accel_class_list(conn, AGPU_ENGINE_COMPUTE, &cls[0], 1, &n)) || n != 1) return refused(s, "compute class", e);
    if ((e = nvc_accel_class_list(conn, AGPU_ENGINE_COPY, &cls[1], 1, &n)) || n != 1) return refused(s, "copy class", e);
    if (!nvc_accel_device_info(conn, &info))
        put(card, COLS, "%.40s, %llu MiB, compute 0x%x, copy 0x%x", info.name, (unsigned long long)(info.vram_size >> 20), cls[0], cls[1]);
    return 1;
}

static int doMemory(int s)
{
    uint64_t *pages = mk_alloc(SYS_SIZE / 4096 * sizeof(*pages));
    uint32_t i;
    int e = AGPU_ENOMEM;
    sysMem = mk_dma_alloc(SYS_SIZE, 0, MK_CACHE_DEFAULT, 40);
    if (pages && sysMem) {
        sys = mk_dma_va(sysMem);
        for (i = 0; i < SYS_SIZE / 4096; i++) pages[i] = mk_dma_page(sysMem, i);
        e = nvc_accel_bo_pages(conn, pages, SYS_SIZE / 4096, 1, &sysBo);
    }
    if (pages) mk_free(pages, SYS_SIZE / 4096 * sizeof(*pages));
    if (e) return refused(s, "system memory", e);
    if ((e = nvc_accel_bo_vram(conn, VID_SIZE, VID_SIZE, 0, &vidBo))) return refused(s, "video memory", e);
    if ((e = nvc_accel_map(conn, sysBo, 0, SHADER_VA, SYS_SIZE, 0))) return refused(s, "map system memory", e);
    if ((e = nvc_accel_map(conn, vidBo, 0, VID_VA, VID_SIZE, 0))) return refused(s, "map video memory", e);
    return 1;
}

static int doChannel(int s)
{
    /* subchannel 8 is none: the backend then leaves SET_OBJECT to the steps, and the first push has host methods only */
    static const uint32_t none[2] = { 8, 8 };
    struct nvc_accel_chan_info i;
    int e = nvc_accel_chan_alloc(conn, AGPU_ENGINE_RUNLIST_GR, cls, none, 2, &chan);
    if (e) { chan = 0; return refused(s, "channel", e); }
    nvc_accel_chan_info(chan, &i);
    failNote(s, "token 0x%x, doorbell 0x%x", i.token, i.doorbell);
    return 1;
}

static int doSemaphore(int s)
{
    uint64_t us = 0;
    blank(AT_SEM, 4);
    begin();
    m(0, 0x5c, 5); d((uint32_t)SHADER_VA + AT_SEM); d(0); d(0x600dcafe); d(0); d(1 | 1u << 20);     /* SEM_ADDR_LO .. SEM_EXECUTE: release, wait for idle */
    if (!run(s, &us)) return 0;
    if (sys[AT_SEM / 4] == 0x600dcafe && sys[AT_SEM / 4 + 1] == FILL) { failNote(s, "value right, %llu us", (unsigned long long)us); return 1; }
    failNote(s, "wrong value");
    put(notes[3], COLS, "semaphore: want 0x600dcafe 0x%08x, got 0x%08x 0x%08x", FILL, sys[AT_SEM / 4], sys[AT_SEM / 4 + 1]);
    return 0;
}

/* copy engine on subchannel 4, pitch to pitch, one line, virtual addresses: OFFSET_IN_UPPER 0x400 .. LINE_COUNT, LAUNCH_DMA */
static void copy(uint64_t from, uint64_t to, uint32_t bytes)
{
    m(4, 0x400, 8); d((uint32_t)(from >> 32)); d((uint32_t)from); d((uint32_t)(to >> 32)); d((uint32_t)to);
    d(bytes); d(bytes); d(bytes); d(1);
    m(4, 0x300, 1); d(2 | 1u << 2 | 1u << 7 | 1u << 8);
}

static int doCopySys(int s)
{
    uint64_t us = 0;
    fill(AT_FROM, COPY_BYTES / 4, 1);
    blank(AT_TO, COPY_BYTES / 4 + GUARD);
    begin();
    m(4, 0, 1); d(cls[1]);                                      /* SET_OBJECT */
    copy(SHADER_VA + AT_FROM, SHADER_VA + AT_TO, COPY_BYTES);
    return run(s, &us) && check(s, AT_TO, COPY_BYTES / 4, 1, 0, us);
}

static int doCopyVid(int s)
{
    uint64_t us = 0, us2 = 0;
    fill(AT_FROM, COPY_BYTES / 4, 2);
    blank(AT_TO, COPY_BYTES / 4 + GUARD);
    begin();
    copy(SHADER_VA + AT_FROM, VID_VA + 0x10000, COPY_BYTES);
    if (!run(s, &us)) return 0;
    fill(AT_FROM, COPY_BYTES / 4, 3);                           /* the way back has to come from video memory */
    begin();
    copy(VID_VA + 0x10000, SHADER_VA + AT_TO, COPY_BYTES);
    return run(s, &us2) && check(s, AT_TO, COPY_BYTES / 4, 2, 0, us + us2);
}

/* the compute engine without a program: a few words from the push itself (LINE_LENGTH_IN 0x180 .., LAUNCH_DMA 0x1b0,
 * LOAD_INLINE_DATA 0x1b4 with "increment once") */
static int doInline(int s)
{
    uint64_t us = 0, to = SHADER_VA + AT_TO;
    uint32_t i;
    blank(AT_TO, 32 + GUARD);
    begin();
    m(1, 0, 1); d(cls[0]);                                      /* SET_OBJECT */
    m(1, 0x180, 4); d(32 * 4); d(1); d((uint32_t)(to >> 32)); d((uint32_t)to);
    P[pn++] = 5u << 29 | 33u << 16 | 1u << 13 | 0x1b0 >> 2;
    d(1 | 1u << 4);
    for (i = 0; i < 32; i++) d(pattern(i, 4));
    return run(s, &us) && check(s, AT_TO, 32, 4, 0, us);
}

static int doCompute(int s)
{
    const struct agpu_shader *p = agpu_shader_for(cls[0]);
    uint64_t us = 0, data = SHADER_VA + AT_DATA;
    uint32_t i;
    if (!p) { failNote(s, "no program for compute class 0x%x", cls[0]); return 0; }
    for (i = 0; i < p->code_n; i++) sys[AT_CODE / 4 + i] = p->code[i];
    for (i = 0; i < p->qmd_n; i++) sys[AT_QMD / 4 + i] = p->qmd[i];
    for (i = 0; i < 64; i++) sys[AT_CB0 / 4 + i] = i == 0 ? (uint32_t)data : i == 1 ? (uint32_t)(data >> 32) : 0;
    fill(AT_DATA, SHADER_COUNT, 5);
    blank(AT_DATA + SHADER_COUNT * 4, GUARD);
    begin();
    m(1, 0x2a0, 2); d((uint32_t)(p->shared_window >> 32)); d((uint32_t)p->shared_window);  /* where nothing is mapped */
    m(1, 0x7b0, 2); d(0); d(0xff000000u);                       /* SET_SHADER_LOCAL_MEMORY_WINDOW */
    m(1, 0x298, 1); d(0);                                       /* INVALIDATE_SKED_CACHES */
    m(1, 0x2b4, 1); d((uint32_t)((SHADER_VA + AT_QMD) >> 8));   /* SEND_PCAS_A */
    m(1, p->start, 1); d(p->start_v);
    return run(s, &us) && check(s, AT_DATA, SHADER_COUNT, 5, 1, us);
}

static int doClose(int s)
{
    nvc_accel_chan_free(conn, chan);
    chan = 0;
    nvc_accel_unmap(conn, VID_VA, VID_SIZE);
    nvc_accel_unmap(conn, SHADER_VA, SYS_SIZE);
    nvc_accel_bo_free(conn, vidBo);
    nvc_accel_bo_free(conn, sysBo);
    nvc_accel_close(conn);
    conn = 0; vidBo = sysBo = 0;
    sys = 0;
    mk_dma_free(sysMem);
    sysMem = 0;
    failNote(s, "all given back");
    return 1;
}

/* after a failure with a channel: the long report goes to the kernel's log */
static int doDetails(int s)
{
    nvc_accel_chan_dump(chan, "GPU test failed");
    failNote(s, "in the kernel log, lines with 'stuck:'");
    return 1;
}

static const struct { const char *name; uint32_t limit_s; int (*fn)(int); } steps[] = {
    { "open the GPU", 30, doOpen }, { "memory", 30, doMemory }, { "channel", 30, doChannel }, { "semaphore", 15, doSemaphore },
    { "copy RAM-RAM", 15, doCopySys }, { "copy RAM-VRAM-RAM", 20, doCopyVid }, { "compute inline", 15, doInline },
    { "compute program", 15, doCompute }, { "clean up", 30, doClose }, { "details", 45, doDetails },
};
#define NSTEPS 9                        /* without the details */
#define DETAILS 9

/* ---- the file ---------------------------------------------------------------------------------------------------- */
static void line(int row, const char *text)
{
    char *l = page + row * COLS;
    int i;
    for (i = 0; i < COLS - 1 && text[i] && text[i] != '\n'; i++) l[i] = text[i];
    for (; i < COLS - 1; i++) l[i] = ' ';
    l[COLS - 1] = '\n';
}

static int save(void)
{
    char l[COLS + 16];
    int i, row;
    line(0, title);
    put(l, sizeof(l), "RESULT %s%s%s", result, resultNote[0] ? "  " : "", resultNote);
    line(1, l);
    line(2, card);
    line(3, "");
    for (i = 0; i <= DETAILS; i++) {
        row = 4 + i;
        if (i == DETAILS && st[i].state == WAITING) { line(row, ""); continue; }
        if (st[i].state == WAITING) put(l, sizeof(l), "%2d %-18s -", i + 1, steps[i].name);
        else if (st[i].state == RUNNING) put(l, sizeof(l), "%2d %-18s RUNNING", i + 1, steps[i].name);
        else put(l, sizeof(l), "%2d %-18s %s %6u ms  %s", i + 1, steps[i].name, stateName[st[i].state], st[i].ms, st[i].note);
        line(row, l);
    }
    line(14, "");
    for (i = 0; i < 4; i++) line(15 + i, notes[i]);
    line(19, "");
    line(20, before);
    for (i = 21; i < ROWS; i++) line(i, "");
    return mk_report_write(page, ROWS * COLS);
}

/* error notifier, GET and PUT, semaphore values: everything here is memory the card or RM wrote, no RM call */
static void values(void)
{
    struct nvc_accel_chan_info i;
    if (!chan) return;
    nvc_accel_chan_info(chan, &i);
    put(notes[0], COLS, "error notifier: status 0x%04x, info16 0x%04x, Xid %u%s", i.err_status, i.err_info16, i.xid,
        i.err_status == 0xffff ? "" : " (none reported)");
    put(notes[1], COLS, "GP_PUT %u, in USERD %u, GP_GET %u; token 0x%x", i.put, i.userd_put, i.userd_get, i.token);
    put(notes[2], COLS, "completed %llu of %llu; semaphore words 0x%08x 0x%08x", (unsigned long long)i.completed, (unsigned long long)i.seq,
        sys ? sys[AT_SEM / 4] : 0, sys ? sys[AT_SEM / 4 + 1] : 0);
}

/* ---- the threads ------------------------------------------------------------------------------------------------- */
/* one step on the worker thread. 0: it failed, or was given up meanwhile */
static int step(int s)
{
    uint64_t t0;
    int ok;
    mk_mutex_lock(mu);
    if (over) { mk_mutex_unlock(mu); return 0; }
    st[s].state = RUNNING;
    if (save()) {                       /* without the record a freeze would tell nothing, and the next boot would try again */
        st[s].state = FAILED;
        failNote(s, "not run: the file cannot be written");
        if (s != DETAILS) result = "FAIL";
        save();
        mk_mutex_unlock(mu);
        return 0;
    }
    mk_trace_pin("gputest: %s", steps[s].name);
    t0 = mk_now_ns();
    startedNs = t0;
    cur = s;
    mk_mutex_unlock(mu);

    ok = steps[s].fn(s);

    mk_mutex_lock(mu);
    if (over) { mk_mutex_unlock(mu); return 0; }
    cur = -1;
    st[s].ms = (uint32_t)((mk_now_ns() - t0) / 1000000);
    st[s].state = ok ? PASSED : FAILED;
    mk_trace_pin("gputest: %s: %s, %u ms, %s", steps[s].name, stateName[st[s].state], st[s].ms, st[s].note);
    if (!ok && s != DETAILS) {
        result = "FAIL";
        put(resultNote, sizeof(resultNote), "at step %d of %d, %s", s + 1, NSTEPS, steps[s].name);
        values();
    } else if (s == NSTEPS - 1) {
        result = "PASS";
        put(resultNote, sizeof(resultNote), "%d of %d steps", NSTEPS, NSTEPS);
    }
    save();
    mk_mutex_unlock(mu);
    return ok;
}

static void worker(void *arg)
{
    int s;
    (void)arg;
    for (s = 0; s < NSTEPS && step(s); s++) ;
    if (s < NSTEPS && !over && chan) step(DETAILS);
    finished = 1;
}

static int has(const char *text, const char *what)
{
    const char *a, *b;
    for (; *text; text++) {
        for (a = text, b = what; *b && *a == *b; a++, b++) ;
        if (!*b) return 1;
    }
    return 0;
}

/* The file of the last test. 1: it says that boot died in the test (or that one before it did, and it was skipped) */
static int diedBefore(int force)
{
    static char old[ROWS * COLS + 1];
    char l[COLS];
    int i, died, skipped, n = (int)mk_report_read(old, ROWS * COLS);
    old[n < 0 ? 0 : n] = 0;
    if (n < 2 * COLS) return 0;
    for (i = 0; i < COLS - 1 && old[COLS + i] && old[COLS + i] != '\n'; i++) l[i] = old[COLS + i];
    while (i && l[i - 1] == ' ') i--;
    l[i] = 0;
    i = n > 14 * COLS ? 14 * COLS : n;      /* the result and the steps, not the line about the test before */
    old[i] = 0;
    died = has(old, " RUNNING"); skipped = has(l, "SKIPPED");
    if (n > i) old[i] = page[i] = ' ';
    old[COLS - 1] = 0;
    put(before, COLS, "the test before: build %.12s, %.44s", has(old, "build ") ? old + 24 : "?",
        died || skipped ? "the PC went down in it" : l);
    old[COLS - 1] = '\n';
    if (force || (!died && !skipped)) return 0;
    /* keep what it had: only the result changes, and what was running then is what died */
    mk_memcpy(page, old, (size_t)n);
    for (i = n; i < ROWS * COLS; i++) page[i] = i % COLS == COLS - 1 ? '\n' : ' ';
    for (i = 2 * COLS; i + 8 < ROWS * COLS; i++)
        if (page[i] == ' ' && !mk_memcmp(page + i + 1, "RUNNING", 7)) mk_memcpy(page + i + 1, "DIED   ", 7);
    line(1, "RESULT SKIPPED  the PC went down in this test; nvc_gputest=2 runs it again");
    return 1;
}

static void supervisor(void *arg)
{
    uint64_t delay = mk_boot_arg("nvc_gputest_delay", 40);
    char date[24];
    uint32_t i;
    (void)arg;
    if (diedBefore(mk_boot_arg("nvc_gputest", 0) == 2)) {
        mk_report_write(page, ROWS * COLS);
        mk_trace_pin("gputest: skipped, the PC went down in it before (nvc_gputest=2 runs it)");
        mk_console("nvclean: GPU test skipped: the PC went down in it before; nvc_gputest=2 runs it again");
        busy = 0;
        return;
    }
    if (delay > 600) delay = 600;
    mk_date(date, sizeof(date));
    put(title, COLS, "nvclean GPU test  build %.12s  %s UTC", mk_build_id(), date);
    put(resultNote, sizeof(resultNote), "starts %u s after the display came up", (unsigned)delay);
    if (save()) {
        mk_trace_pin_error("gputest: not run: its file cannot be written");
        busy = 0;
        return;
    }
    mk_sleep_ms((uint32_t)delay * 1000);

    mk_console("nvclean: GPU test starts");
    result = "RUNNING";
    resultNote[0] = 0;
    if (mk_thread_start(worker, 0)) {
        result = "FAIL";
        put(resultNote, sizeof(resultNote), "no thread for it");
        save();
        busy = 0;
        return;
    }
    while (!finished) {
        mk_sleep_ms(50);
        mk_mutex_lock(mu);
        i = (uint32_t)cur;
        if (cur >= 0 && mk_now_ns() - startedNs > steps[i].limit_s * 1000000000ull) {
            over = 1;                   /* the worker, if it ever comes back, stops there */
            st[i].state = GIVEN_UP;
            st[i].ms = steps[i].limit_s * 1000;
            failNote((int)i, "the call did not come back");
            if (i != DETAILS) {
                result = "FAIL";
                put(resultNote, sizeof(resultNote), "at step %u of %d, %s", i + 1, NSTEPS, steps[i].name);
                values();
            }
            mk_trace_pin_error("gputest: %s: did not come back after %u s: given up", steps[i].name, steps[i].limit_s);
            save();
            mk_mutex_unlock(mu);
            break;
        }
        mk_mutex_unlock(mu);
    }
    mk_trace_pin("gputest: result %s %s", result, resultNote);
    mk_console("nvclean: GPU test: %s %s", result, resultNote);
    busy = 0;
}

int nvc_gputest_busy(void) { return busy; }

/* called once the display is up */
void nvc_gputest_start(void)
{
    uint64_t v = mk_boot_arg("nvc_gputest", 0);
    if (v != 1 && v != 2) return;
    if (busy || !(mu = mk_mutex_alloc())) return;
    busy = 1;
    if (mk_thread_start(supervisor, 0)) { busy = 0; mk_trace_pin_error("gputest: no thread for it"); }
}
