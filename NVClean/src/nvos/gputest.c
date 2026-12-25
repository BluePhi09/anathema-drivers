/*
 * gputest.c: the first work on the GPU, done by the driver itself in one boot: a channel, a semaphore, copies, a compute
 * program, each checked. Off unless the boot argument nvc_gputest=1 is given. It exists because it needs nothing but the
 * kext and the Data volume: no program to install, no login, no stick that mounts.
 *
 * nvc_gputest=3 is a second test, for a card that has passed the first: a 3D clear, copies in blocks, a full ring, two
 * channels that wait for each other, large copies with their speed, and the first test ROUNDS times from open to clean up.
 * With nvc_gputest_fault=1 as well, its last step makes the GPU read where nothing is mapped: RM must kill that channel
 * (Xid 31) and give out a new one that works.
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
 *    and the file keeps what it had, until nvc_gputest=2 (the first test) or 4 (the second) asks for it anyway.
 *
 * Only accel.h and mk.h are used, so tools/gputestcheck.c runs all of this on the build machine over the model of RM and
 * the GPU.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include "../mk.h"
#include "../accel.h"
#include "../../tools/agpu-shader.h"

#define COLS 80
#define ROWS 24
#define ROW_DETAILS 16                  /* 0 title, 1 result, 2 card, 4 .. 15 steps, then 5 notes and the test before */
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
/* the second test; each address range is a multiple of 2 MiB */
#define TILE_VA 0x50000000ull           /* one buffer twice: in blocks, and as it lies in memory */
#define RAW_VA 0x50800000ull
#define BIGSYS_VA 0x60000000ull
#define BIG1_VA 0x70000000ull
#define BIG2_VA 0x78000000ull
#define HOLE_VA 0x7000000000ull         /* nothing is ever mapped there */
#define RING 3000u
#define PIECE 0x400000u                 /* one copy of the large ones; PIECES of them are one push */
#define ROUNDS_MAX_S 120u

enum { WAITING, RUNNING, PASSED, FAILED, GIVEN_UP };
static const char *const stateName[] = { "-", "RUNNING", "PASS", "FAIL", "FAIL" };

static char page[ROWS * COLS + 1];
static char title[COLS], card[COLS], before[COLS], notes[5][COLS];
static const char *result = "WAITING";
static char resultNote[56];
static struct { int state; uint32_t ms; char note[44]; } st[12];
struct step { const char *name; uint32_t limit_s; int (*fn)(int); };
static const struct step *steps;        /* of the test asked for; steps[nsteps] is the details after a failure */
static int nsteps;
static uint32_t rounds = 100, pieces = 4;       /* only tools/gputestcheck.c changes these */
static mk_mutex *mu;
static volatile int cur = -1, over, finished, busy;
static volatile uint64_t startedNs;

static nvc_accel_conn *conn;
static nvc_accel_chan *chan;
static nvc_accel_bo *sysBo, *vidBo;
static mk_dma *sysMem;
static volatile uint32_t *sys;
static char doing[36];                   /* where in a long step the worker is, for the watcher */
static nvc_accel_chan *killed;          /* the one whose state is written down, if it is not chan */
static uint32_t cls[3], ncls = 2, pushAt;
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

static int submit(int s, nvc_accel_chan *ch, uint64_t *seq)
{
    struct agpu_exec_push p = { 0 };
    int e;
    p.va = SHADER_VA + (uint64_t)((uintptr_t)P - (uintptr_t)sys);
    p.va_len = pn * 4;
    return (e = nvc_accel_chan_push(ch, &p, 1, seq)) ? refused(s, "push", e) : 1;
}

/* waits until the card has done what was submitted as seq. *us: how long that took since t0 */
static int await(int s, nvc_accel_chan *ch, uint64_t seq, uint64_t t0, uint64_t *us)
{
    for (;;) {
        uint64_t ns = mk_now_ns() - t0;
        if (nvc_accel_chan_completed(ch) >= seq) {
            __sync_synchronize();
            *us = ns / 1000;
            if (!nvc_accel_chan_error(ch)) return 1;
        }
        if (nvc_accel_chan_error(ch)) {
            struct nvc_accel_chan_info i;
            nvc_accel_chan_info(ch, &i);
            failNote(s, "channel killed by RM: Xid %u", i.xid);
            killed = ch;
            return 0;
        }
        if (ns > GPU_WAIT_MS * 1000000ull) {
            failNote(s, "timeout: not done after %u s", GPU_WAIT_MS / 1000);
            killed = ch;
            return 0;
        }
        if (ns < 2000000) mk_delay_us(10); else mk_sleep_ms(1);
    }
}

/* hands the push over and waits until the card has done it. *us: how long that took */
static int run(int s, uint64_t *us)
{
    uint64_t seq = 0, t0 = mk_now_ns();
    return submit(s, chan, &seq) && await(s, chan, seq, t0, us);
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
    if (ncls > 2 && ((e = nvc_accel_class_list(conn, AGPU_ENGINE_3D, &cls[2], 1, &n)) || n != 1)) return refused(s, "3D class", e);
    if (!nvc_accel_device_info(conn, &info)) {
        put(card, COLS, "%.40s, %llu MiB, compute 0x%x, copy 0x%x", info.name, (unsigned long long)(info.vram_size >> 20), cls[0], cls[1]);
        for (n = 0; card[n]; n++) ;
        if (cls[2]) put(card + n, COLS - n, ", 3D 0x%x", cls[2]);
    }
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
    static const uint32_t none[3] = { 8, 8, 8 };
    struct nvc_accel_chan_info i;
    int e = nvc_accel_chan_alloc(conn, AGPU_ENGINE_RUNLIST_GR, cls, none, ncls, 0, &chan);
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
    nvc_accel_chan_dump(killed ? killed : chan, "GPU test failed");
    failNote(s, "in the kernel log, lines with 'stuck:'");
    return 1;
}

/* ---- the second test --------------------------------------------------------------------------------------------- */
static int progress(int s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Fill a rectangle of a colour target with one 32-bit integer a pixel (RU32, stored in lines), by the 3D engine on
 * subchannel 0. The methods are those of tools/agpu-smoke.c, class/clc597.h */
static void clear(uint64_t at, uint32_t pitch, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t colour)
{
    m(0, 0x1558, 1); d(1);                                      /* SET_RENDER_ENABLE_C: always */
    m(0, 0x800, 9); d((uint32_t)(at >> 32)); d((uint32_t)at); d(pitch); d(h); d(0xe4); d(1u << 12); d(1); d(0); d(0);   /* SET_COLOR_TARGET */
    m(0, 0x19e0, 1); d(0);                                      /* no compression */
    m(0, 0x121c, 1); d(1); m(0, 0x1538, 1); d(0);               /* one colour target, no depth */
    m(0, 0xff4, 2); d(pitch / 4 << 16); d(h << 16);             /* SET_SURFACE_CLIP */
    m(0, 0x15cc, 1); d(0);                                      /* layer 0 */
    m(0, 0x10f8, 1); d(1u << 4);                                /* the clear rectangle counts */
    m(0, 0xd6c, 2); d(x1 << 16 | x0); d(y1 << 16 | y0);
    m(0, 0xd80, 4); d(colour); d(0); d(0); d(0);
    m(0, 0x19d0, 1); d(0x3c);                                   /* CLEAR_SURFACE: red, green, blue, alpha of target 0 */
    m(0, 0x110, 1); d(0);                                       /* WAIT_FOR_IDLE */
}

/* a target of 256 x 64 pixels in video memory, then a smaller rectangle in it; the lines below it stay as they were */
static int doClear(int s)
{
    uint64_t us = 0, us2 = 0;
    uint32_t i, x, y, w, bad = 0;
    fill(AT_FROM, 32768, 6);
    blank(AT_TO, 32768);
    begin();
    m(4, 0, 1); d(cls[1]);                                      /* SET_OBJECT, for the steps after this one too */
    m(0, 0, 1); d(cls[2]);
    copy(SHADER_VA + AT_FROM, VID_VA, 131072);
    clear(VID_VA, 1024, 64, 0, 0, 256, 64, 0xc1ea2001);
    if (!run(s, &us)) return 0;
    begin();
    clear(VID_VA, 1024, 64, 33, 9, 97, 23, 0xc1ea2002);
    copy(VID_VA, SHADER_VA + AT_TO, 131072);
    if (!run(s, &us2)) return 0;
    for (i = 0; i < 32768; i++) {
        x = i % 256; y = i / 256;
        w = y >= 64 ? pattern(i, 6) : x >= 33 && x < 97 && y >= 9 && y < 23 ? 0xc1ea2002 : 0xc1ea2001;
        if (sys[AT_TO / 4 + i] == w) continue;
        if (!bad++) put(notes[3], COLS, "first wrong pixel %u,%u: want 0x%08x, got 0x%08x", x, y, w, sys[AT_TO / 4 + i]);
    }
    if (bad) { failNote(s, "%u of 32768 pixels wrong", bad); return 0; }
    failNote(s, "32768 pixels right, %llu us", (unsigned long long)(us + us2));
    return 1;
}

/* copy engine between lines and blocks one GOB wide and two high (SET_DST_BLOCK_SIZE 0x70c .., SET_SRC_BLOCK_SIZE 0x728 ..,
 * the origins 0x74c and 0x744; class/clc5b5.h) */
static void copyTiled(uint64_t from, uint64_t to, uint32_t w, uint32_t h, int toTiled)
{
    m(4, 0x400, 8); d((uint32_t)(from >> 32)); d((uint32_t)from); d((uint32_t)(to >> 32)); d((uint32_t)to); d(w); d(w); d(w); d(h);
    m(4, toTiled ? 0x70c : 0x728, 5); d(1u << 4 | 1u << 12); d(w); d(h); d(1); d(0);
    m(4, toTiled ? 0x74c : 0x744, 2); d(0); d(0);
    m(4, 0x300, 1); d(2 | 1u << 2 | 1u << 9 | (toTiled ? 1u << 7 : 1u << 8));
}
/* where byte (x, y) of such a surface lies: a GOB is 64 bytes by 8 lines, in pieces of 16 bytes (Mesa, src/nouveau/nil/copy.rs,
 * CopyGOBTuring2D) */
static uint32_t tiledAt(uint32_t x, uint32_t y, uint32_t w)
{
    return (y / 16 * (w / 64) + x / 64) * 1024 + y / 8 % 2 * 512 + x / 32 % 2 * 256 + y / 4 % 2 * 128 + x / 16 % 2 * 64 + y % 4 * 16 + x % 16;
}

/* 512 bytes by 64 lines into blocks and back, and the same memory read as it lies there */
static int doTiled(int s)
{
    static nvc_accel_bo *bo;
    const uint32_t N = 8192, RAW = AT_TO + 0x10000;
    uint64_t us = 0;
    uint32_t i, bad = 0, moved = 0;
    int e;
    if ((e = nvc_accel_bo_vram(conn, VID_SIZE, VID_SIZE, 0, &bo))) return refused(s, "video memory", e);
    if ((e = nvc_accel_map(conn, bo, 0, TILE_VA, VID_SIZE, 6))) return refused(s, "map, kind 6", e);         /* GENERIC_MEMORY */
    if ((e = nvc_accel_map(conn, bo, 0, RAW_VA, VID_SIZE, 0))) return refused(s, "map, kind 0", e);
    fill(AT_FROM, N, 7);
    blank(AT_TO, N + GUARD);
    blank(RAW, N + GUARD);
    begin();
    copyTiled(SHADER_VA + AT_FROM, TILE_VA, 512, 64, 1);
    copyTiled(TILE_VA, SHADER_VA + AT_TO, 512, 64, 0);
    copy(RAW_VA, SHADER_VA + RAW, N * 4);
    if (!run(s, &us) || !check(s, AT_TO, N, 7, 0, us)) return 0;
    for (i = 0; i < N; i++) {
        uint32_t v = sys[(RAW + tiledAt(i * 4 % 512, i / 128, 512)) / 4];
        moved += sys[RAW / 4 + i] != pattern(i, 7);
        if (v == pattern(i, 7)) continue;
        if (!bad++) put(notes[3], COLS, "first word not where a block has it: %u, want 0x%08x, got 0x%08x", i, pattern(i, 7), v);
    }
    if (bad || !moved) { failNote(s, "%u of %u words in the wrong place", bad ? bad : N, N); return 0; }
    if ((e = nvc_accel_unmap(conn, RAW_VA, VID_SIZE)) || (e = nvc_accel_unmap(conn, TILE_VA, VID_SIZE))) return refused(s, "unmap", e);
    nvc_accel_bo_free(conn, bo);
    failNote(s, "%u words right, in blocks, %llu us", N, (unsigned long long)us);
    return 1;
}

static void release(uint64_t va, uint32_t v) { m(0, 0x5c, 5); d((uint32_t)va); d((uint32_t)(va >> 32)); d(v); d(0); d(1 | 1u << 20); }
/* wait until the word has come this far (ACQ_CIRC_GEQ), and let other channels run meanwhile (SWITCH_TSG) */
static void acquire(uint64_t va, uint32_t v) { m(0, 0x5c, 5); d((uint32_t)va); d((uint32_t)(va >> 32)); d(v); d(0); d(3 | 1u << 12); }

/* The ring has 1024 entries, two a submission. The first submission waits for a word that only the CPU writes, so the ring fills;
 * then the card is let go. RING submissions in all, each with a value of its own: none may be lost. */
static int doRing(int s)
{
    const uint64_t gate = SHADER_VA + AT_SEM + 256;
    uint64_t seq = 0, t0 = mk_now_ns(), us = 0;
    uint32_t i, k, full = 0, bad = 0;
    sys[AT_SEM / 4 + 64] = 0;
    blank(AT_TO, RING + GUARD);
    for (i = 0; i < RING; i++) {
        while (nvc_accel_chan_room(chan) < 2) {
            if (!full) {
                full = i;
                if (nvc_accel_chan_completed(chan) >= seq - i + 1) { failNote(s, "the first one did not wait"); return 0; }
                sys[AT_SEM / 4 + 64] = 1;
                __sync_synchronize();
            }
            if (nvc_accel_chan_error(chan)) return await(s, chan, seq, t0, &us);
            if (mk_now_ns() - t0 > GPU_WAIT_MS * 1000000ull) { failNote(s, "the ring stayed full at %u", i); return 0; }
            mk_delay_us(10);
        }
        /* at most 512 are out: 1024 places of 64 bytes are never written while the card may read them */
        P = (uint32_t *)(uintptr_t)sys + (AT_PUSH + i % 1024 * 64) / 4;
        pn = 0;
        if (!i) acquire(gate, 1);
        release(SHADER_VA + AT_TO + i * 4, i + 1);
        if (!submit(s, chan, &seq)) return 0;
    }
    if (!await(s, chan, seq, mk_now_ns(), &us)) return 0;
    us = (mk_now_ns() - t0) / 1000;
    for (i = 0; i < RING + GUARD; i++) {
        k = i < RING ? i + 1 : FILL;
        if (sys[AT_TO / 4 + i] == k) continue;
        if (!bad++) put(notes[3], COLS, "first wrong word %u: want 0x%08x, got 0x%08x", i, k, sys[AT_TO / 4 + i]);
    }
    if (bad || !full) { failNote(s, bad ? "%u of %u lost" : "never full (%u of %u)", bad, RING); return 0; }
    failNote(s, "%u done, full at %u, %llu us", RING, full, (unsigned long long)us);
    return 1;
}

/* neither push can end unless the other channel runs too, four times back and forth */
static int doTwo(int s)
{
    static nvc_accel_chan *c2;
    static const uint32_t none[3] = { 8, 8, 8 };
    const uint32_t x = AT_SEM + 512, y = AT_SEM + 768;
    uint64_t seq = 0, seq2 = 0, t0, us = 0;
    uint32_t i;
    int e = nvc_accel_chan_alloc(conn, AGPU_ENGINE_RUNLIST_GR, cls, none, ncls, 0, &c2);
    if (e) return refused(s, "second channel", e);
    sys[x / 4] = sys[y / 4] = 0;
    t0 = mk_now_ns();
    begin();
    for (i = 1; i <= 4; i++) { acquire(SHADER_VA + x, i); release(SHADER_VA + y, i); }
    if (!submit(s, chan, &seq)) return 0;
    begin();
    for (i = 1; i <= 4; i++) { release(SHADER_VA + x, i); acquire(SHADER_VA + y, i); }
    if (!submit(s, c2, &seq2) || !await(s, chan, seq, t0, &us) || !await(s, c2, seq2, t0, &us)) return 0;
    if (sys[x / 4] != 4 || sys[y / 4] != 4) { failNote(s, "values %u and %u, want 4 and 4", sys[x / 4], sys[y / 4]); return 0; }
    nvc_accel_chan_free(conn, c2);
    failNote(s, "4 times back and forth, %llu us", (unsigned long long)us);
    return 1;
}

/* pieces copies of PIECE bytes in one push */
static int bigCopy(int s, uint64_t from, uint64_t to, uint32_t n, uint64_t *us)
{
    uint64_t t = 0;
    uint32_t i;
    begin();
    for (i = 0; i < n; i++) copy(from + (uint64_t)i * PIECE, to + (uint64_t)i * PIECE, PIECE);
    if (!run(s, &t)) return 0;
    *us += t;
    return 1;
}

/* how many words of four parts of video memory at `from` are not zero: read into b, at `to` for the card */
static int leftovers(int s, uint64_t from, uint64_t to, volatile uint32_t *b, uint32_t part, uint32_t *n)
{
    uint64_t us = 0;
    uint32_t i, k;
    for (*n = 0, k = 0; k < 4; k++) {
        for (i = 0; i < part / 4; i++) b[i] = FILL;
        if (!bigCopy(s, from + (uint64_t)k * part, to, pieces, &us)) return 0;
        for (i = 0; i < part / 4; i++) *n += b[i] != 0;
    }
    return 1;
}

/* 16 MiB at a time: 64 MiB into video memory, from there to another place in it, and back. Every word is compared.
 * The speeds are what the CPU sees, from the doorbell to the completion, in 10^6 bytes a second.
 * On the way it looks at what new video memory holds, before the first use and after it was given back and taken again. RM
 * clears it when it is freed (bScrubOnFreeEnabled, on for this chip): otherwise a program could read another one's old data.
 * That is written down and is no failure of this test. */
static int doBig(int s)
{
    static nvc_accel_bo *in, *v1, *v2;
    static mk_dma *dma;
    const uint32_t part = pieces * PIECE, all = part * 4, words = part / 4;
    uint64_t *pages = mk_alloc(part * 2 / 4096 * sizeof(*pages)), us[3] = { 0, 0, 0 }, bytes = all;
    volatile uint32_t *a, *b;
    uint32_t i, k, old = 0, again = 0;
    int e = AGPU_ENOMEM;
    dma = mk_dma_alloc(part * 2, 0, MK_CACHE_DEFAULT, 40);
    if (pages && dma) {
        for (i = 0; i < part * 2 / 4096; i++) pages[i] = mk_dma_page(dma, i);
        e = nvc_accel_bo_pages(conn, pages, part * 2 / 4096, 1, &in);
    }
    if (pages) mk_free(pages, part * 2 / 4096 * sizeof(*pages));
    if (e) return refused(s, "system memory", e);
    if ((e = nvc_accel_bo_vram(conn, all, VID_SIZE, 0, &v1)) || (e = nvc_accel_bo_vram(conn, all, VID_SIZE, 0, &v2))) return refused(s, "video memory", e);
    if ((e = nvc_accel_map(conn, in, 0, BIGSYS_VA, part * 2, 0))) return refused(s, "map system memory", e);
    if ((e = nvc_accel_map(conn, v1, 0, BIG1_VA, all, 0)) || (e = nvc_accel_map(conn, v2, 0, BIG2_VA, all, 0))) return refused(s, "map video memory", e);
    a = mk_dma_va(dma);
    b = a + words;
    if (!leftovers(s, BIG1_VA, BIGSYS_VA + part, b, part, &old)) return 0;
    for (k = 0; k < 4; k++) {
        for (i = 0; i < words; i++) a[i] = pattern(i, 40 + k);
        if (!bigCopy(s, BIGSYS_VA, BIG1_VA + (uint64_t)k * part, pieces, &us[0])) return 0;
    }
    for (k = 0; k < 4; k++) if (!bigCopy(s, BIG1_VA + (uint64_t)k * part, BIG2_VA + (uint64_t)k * part, pieces, &us[1])) return 0;
    for (k = 0; k < 4; k++) {
        for (i = 0; i < words; i++) b[i] = FILL;
        if (!bigCopy(s, BIG2_VA + (uint64_t)k * part, BIGSYS_VA + part, pieces, &us[2])) return 0;
        for (i = 0; i < words && b[i] == pattern(i, 40 + k); i++) ;
        if (i < words) {
            failNote(s, "wrong data in part %u", k + 1);
            put(notes[3], COLS, "part %u, first wrong word %u: want 0x%08x, got 0x%08x", k + 1, i, pattern(i, 40 + k), b[i]);
            return 0;
        }
    }
    if ((e = nvc_accel_unmap(conn, BIG1_VA, all))) return refused(s, "unmap", e);
    nvc_accel_bo_free(conn, v1);
    if ((e = nvc_accel_bo_vram(conn, all, VID_SIZE, 0, &v1))) return refused(s, "video memory again", e);
    if ((e = nvc_accel_map(conn, v1, 0, BIG1_VA, all, 0))) return refused(s, "map it again", e);
    if (!leftovers(s, BIG1_VA, BIGSYS_VA + part, b, part, &again)) return 0;
    put(notes[4], COLS, "not empty: new video memory %u, freed and taken again %u of %u words", old, again, all / 4);
    if ((e = nvc_accel_unmap(conn, BIG2_VA, all)) || (e = nvc_accel_unmap(conn, BIG1_VA, all)) || (e = nvc_accel_unmap(conn, BIGSYS_VA, part * 2)))
        return refused(s, "unmap", e);
    nvc_accel_bo_free(conn, v2); nvc_accel_bo_free(conn, v1); nvc_accel_bo_free(conn, in);
    mk_dma_free(dma);
    for (i = 0; i < 3; i++) if (!us[i]) us[i] = 1;
    failNote(s, "MB/s: in %llu, VRAM %llu, out %llu", (unsigned long long)(bytes / us[0]), (unsigned long long)(bytes / us[1]), (unsigned long long)(bytes / us[2]));
    return 1;
}

/* the first test from open to clean up, again and again: what it allocates has to come back each time */
static const struct step test1[];
static int doRounds(int s)
{
    uint64_t t0 = mk_now_ns(), used = 0, now = 0;
    uint32_t k, i, was = ncls;
    char why[44];
    ncls = 2;
    for (k = 1; k <= rounds; k++) {
        if ((k == 1 || !(k % 10)) && !progress(s, "round %u of %u", k, rounds)) return 0;
        for (i = 0; test1[i].fn != doDetails; i++) {
            if (over) return 0;
            put(doing, sizeof(doing), "round %u, %s", k, test1[i].name);
            if (!test1[i].fn(s)) {
                mk_memcpy(why, st[s].note, sizeof(why));
                failNote(s, "round %u at %s", k, test1[i].name);
                put(notes[4], COLS, "round %u, %s: %s", k, test1[i].name, why);
                return 0;
            }
            if (i == 0 && (k == 1 || k == rounds) && !nvc_accel_getparam(conn, AGPU_PARAM_VRAM_USED, &now) && k == 1) used = now;
        }
        if (mk_now_ns() - t0 > ROUNDS_MAX_S * 1000000000ull && k < rounds) { failNote(s, "only %u rounds in %u s", k, ROUNDS_MAX_S); return 0; }
    }
    ncls = was;
    doing[0] = 0;
    /* RM may keep memory of its own for later: told, not judged */
    failNote(s, "%u times, %llu ms each, VRAM %+lld KiB", rounds, (unsigned long long)((mk_now_ns() - t0) / 1000000 / rounds), ((long long)now - (long long)used) / 1024);
    return 1;
}

/* The GPU reads where nothing is mapped. RM must kill the channel, nothing else, and a new channel must work. */
static int doFault(int s)
{
    struct nvc_accel_chan_info i;
    uint64_t seq = 0, t0, us = 0, done = 0;
    put(doing, sizeof(doing), "the part before the bad read");
    if (!doOpen(s) || !doMemory(s) || !doChannel(s) || !doCopySys(s)) return 0;
    put(doing, sizeof(doing), "the bad read");
    if (!progress(s, "the bad read is on its way")) return 0;
    begin();
    copy(HOLE_VA, SHADER_VA + AT_TO, 4096);
    t0 = mk_now_ns();
    if (!submit(s, chan, &seq)) return 0;
    while (!nvc_accel_chan_error(chan)) {
        if (!done && nvc_accel_chan_completed(chan) >= seq) done = mk_now_ns();
        if (done && mk_now_ns() - done > 1000000000ull) { failNote(s, "the bad read was not noticed"); return 0; }
        if (mk_now_ns() - t0 > 2 * GPU_WAIT_MS * 1000000ull) { failNote(s, "RM did not kill the channel in %u s", GPU_WAIT_MS / 500); return 0; }
        mk_sleep_ms(1);
    }
    us = (mk_now_ns() - t0) / 1000;
    nvc_accel_chan_info(chan, &i);
    begin();
    release(SHADER_VA + AT_SEM, 1);
    if (nvc_accel_chan_push(chan, &(struct agpu_exec_push){ .va = SHADER_VA + AT_PUSH, .va_len = 24 }, 1, &seq) != AGPU_ENODEV) { failNote(s, "Xid %u, but the channel takes work", i.xid); return 0; }
    if (!progress(s, "Xid %u; new channel", i.xid)) return 0;
    put(doing, sizeof(doing), "freeing the dead channel");
    nvc_accel_chan_free(conn, chan);
    chan = 0;
    put(doing, sizeof(doing), "the new channel");
    if (!doChannel(s) || !doSemaphore(s) || !doCopySys(s) || !doInline(s) || !doCompute(s) || !doClose(s)) return 0;
    if (i.xid != 31) { failNote(s, "Xid %u, want 31; a new channel works", i.xid); return 0; }
    failNote(s, "Xid 31 in %llu us, new channel works", (unsigned long long)us);
    return 1;
}

static const struct step test1[] = {
    { "open the GPU", 30, doOpen }, { "memory", 30, doMemory }, { "channel", 30, doChannel }, { "semaphore", 15, doSemaphore },
    { "copy RAM-RAM", 15, doCopySys }, { "copy RAM-VRAM-RAM", 20, doCopyVid }, { "compute inline", 15, doInline },
    { "compute program", 15, doCompute }, { "clean up", 30, doClose }, { "details", 45, doDetails },
};
/* a step that reports progress has its limit from the last report on */
static const struct step test3[] = {
    { "open the GPU", 30, doOpen }, { "memory", 30, doMemory }, { "channel", 30, doChannel }, { "3D clear", 15, doClear },
    { "copy in blocks", 20, doTiled }, { "full ring", 20, doRing }, { "two channels", 30, doTwo }, { "large copies", 60, doBig },
    { "clean up", 30, doClose }, { "first test again", 45, doRounds }, { "details", 45, doDetails },
};
static const struct step test3fault[] = {
    { "open the GPU", 30, doOpen }, { "memory", 30, doMemory }, { "channel", 30, doChannel }, { "3D clear", 15, doClear },
    { "copy in blocks", 20, doTiled }, { "full ring", 20, doRing }, { "two channels", 30, doTwo }, { "large copies", 60, doBig },
    { "clean up", 30, doClose }, { "first test again", 45, doRounds }, { "fault", 60, doFault }, { "details", 45, doDetails },
};
#define COUNT(t) ((int)(sizeof(t) / sizeof((t)[0])) - 1)        /* without the details */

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
    for (i = nsteps; i < ROW_DETAILS - 4; i++) line(4 + i, "");
    for (i = 0; i <= nsteps; i++) {
        row = i == nsteps ? ROW_DETAILS : 4 + i;
        if (i == nsteps && st[i].state == WAITING) { line(row, ""); continue; }
        if (st[i].state == WAITING) put(l, sizeof(l), "%2d %-18s -", i + 1, steps[i].name);
        else if (st[i].state == RUNNING) put(l, sizeof(l), "%2d %-18s RUNNING  %s", i + 1, steps[i].name, st[i].note);
        else put(l, sizeof(l), "%2d %-18s %s %6u ms  %s", i + 1, steps[i].name, stateName[st[i].state], st[i].ms, st[i].note);
        line(row, l);
    }
    for (i = 0; i < 5; i++) line(ROW_DETAILS + 1 + i, notes[i]);
    line(ROW_DETAILS + 6, "");
    line(ROW_DETAILS + 7, before);
    return mk_report_write(page, ROWS * COLS);
}

/* error notifier, GET and PUT, semaphore values: everything here is memory the card or RM wrote, no RM call */
static void values(void)
{
    struct nvc_accel_chan_info i;
    if (!chan && !killed) return;
    nvc_accel_chan_info(killed ? killed : chan, &i);
    put(notes[0], COLS, "error notifier: status 0x%04x, info16 0x%04x, Xid %u%s", i.err_status, i.err_info16, i.xid,
        i.err_status == 0xffff ? "" : " (none reported)");
    put(notes[1], COLS, "GP_PUT %u, in USERD %u, GP_GET %u; token 0x%x", i.put, i.userd_put, i.userd_get, i.token);
    put(notes[2], COLS, "completed %llu of %llu; semaphore words 0x%08x 0x%08x", (unsigned long long)i.completed, (unsigned long long)i.seq,
        sys ? sys[AT_SEM / 4] : 0, sys ? sys[AT_SEM / 4 + 1] : 0);
}

/* from inside a long step: where it is, in the file; the step's limit starts anew. 0: it was given up meanwhile */
static int progress(int s, const char *fmt, ...)
{
    va_list ap;
    int go;
    mk_mutex_lock(mu);
    if ((go = !over)) {
        va_start(ap, fmt);
        mk_vsnprintf(st[s].note, sizeof(st[s].note), fmt, ap);
        va_end(ap);
        startedNs = mk_now_ns();
        save();
    }
    mk_mutex_unlock(mu);
    return go;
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
        if (s != nsteps) result = "FAIL";
        save();
        mk_mutex_unlock(mu);
        return 0;
    }
    doing[0] = 0;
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
    if (!ok && s != nsteps) {
        result = "FAIL";
        put(resultNote, sizeof(resultNote), "at step %d of %d, %s", s + 1, nsteps, steps[s].name);
        values();
    } else if (s == nsteps - 1) {
        result = "PASS";
        put(resultNote, sizeof(resultNote), "%d of %d steps", nsteps, nsteps);
    }
    save();
    mk_mutex_unlock(mu);
    return ok;
}

static void worker(void *arg)
{
    int s;
    (void)arg;
    for (s = 0; s < nsteps && step(s); s++) ;
    if (s < nsteps && !over && (chan || killed)) step(nsteps);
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
static int diedBefore(int asked)
{
    static char old[ROWS * COLS + 1];
    const char *build;
    char l[COLS];
    int i, died, skipped, force = asked == 2 || asked == 4, n = (int)mk_report_read(old, ROWS * COLS);
    char was;
    old[n < 0 ? 0 : n] = 0;
    if (n < 2 * COLS) return 0;
    for (i = 0; i < COLS - 1 && old[COLS + i] && old[COLS + i] != '\n'; i++) l[i] = old[COLS + i];
    while (i && l[i - 1] == ' ') i--;
    l[i] = 0;
    i = n > (ROW_DETAILS + 1) * COLS ? (ROW_DETAILS + 1) * COLS : n;    /* the result and the steps, not the line about the test before */
    was = old[i];
    old[i] = 0;
    died = has(old, " RUNNING"); skipped = has(l, "SKIPPED");
    old[i] = was;
    old[COLS - 1] = 0;
    for (build = old; *build && mk_memcmp(build, "build ", 6); build++) ;
    put(before, COLS, "the test before: build %.12s, %.44s", *build ? build + 6 : "?", died || skipped ? "the PC went down in it" : l);
    old[COLS - 1] = '\n';
    if (force || (!died && !skipped)) return 0;
    /* keep what it had: only the result changes, and what was running then is what died */
    mk_memcpy(page, old, (size_t)n);
    for (i = n; i < ROWS * COLS; i++) page[i] = i % COLS == COLS - 1 ? '\n' : ' ';
    for (i = 2 * COLS; i + 8 < ROWS * COLS; i++)
        if (page[i] == ' ' && !mk_memcmp(page + i + 1, "RUNNING", 7)) mk_memcpy(page + i + 1, "DIED   ", 7);
    put(l, sizeof(l), "RESULT SKIPPED  the PC went down in this test; nvc_gputest=%d runs it again", asked == 3 ? 4 : 2);
    line(1, l);
    return 1;
}

static void supervisor(void *arg)
{
    uint64_t delay = mk_boot_arg("nvc_gputest_delay", 40);
    int asked = (int)mk_boot_arg("nvc_gputest", 0), fault = asked > 2 && mk_boot_arg("nvc_gputest_fault", 0) == 1;
    char date[24];
    uint32_t i;
    (void)arg;
    if (asked < 3) { steps = test1; nsteps = COUNT(test1); ncls = 2; }
    else { steps = fault ? test3fault : test3; nsteps = fault ? COUNT(test3fault) : COUNT(test3); ncls = 3; }
    if (diedBefore(asked)) {
        mk_report_write(page, ROWS * COLS);
        mk_trace_pin("gputest: skipped, the PC went down in it before (nvc_gputest=%d runs it)", asked == 3 ? 4 : 2);
        mk_console("nvclean: GPU test skipped: the PC went down in it before; nvc_gputest=%d runs it again", asked == 3 ? 4 : 2);
        busy = 0;
        return;
    }
    if (delay > 600) delay = 600;
    mk_date(date, sizeof(date));
    if (asked < 3) put(title, COLS, "nvclean GPU test  build %.12s  %s UTC", mk_build_id(), date);
    else put(title, COLS, "nvclean GPU test (nvc_gputest=%d)  build %.12s  %s UTC", asked, mk_build_id(), date);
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
            if (doing[0]) failNote((int)i, "stuck in %s", doing);
            else failNote((int)i, "the call did not come back");
            if ((int)i != nsteps) {
                result = "FAIL";
                put(resultNote, sizeof(resultNote), "at step %u of %d, %s", i + 1, nsteps, steps[i].name);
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
    if (v < 1 || v > 4) return;
    if (busy || !(mu = mk_mutex_alloc())) return;
    busy = 1;
    if (mk_thread_start(supervisor, 0)) { busy = 0; mk_trace_pin_error("gputest: no thread for it"); }
}
