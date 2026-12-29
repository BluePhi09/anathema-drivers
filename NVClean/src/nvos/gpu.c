/*
 * gpu.c: bring the GPU up with NVIDIA's resource manager and GSP firmware, and keep it running.
 *
 * This is the GPU core. It knows nothing about displays: the modesetting core (kms.c) is one client of the running
 * card, through the same RM API any later client (a user-space Vulkan driver's kernel interface) will use. The order
 * follows NVIDIA's Linux module: rm_init_rm once, then for the GPU: event locks, supported-device check, private
 * state, firmware request, interrupts, rm_init_adapter (which boots GSP and initialises the GPU).
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "nv-gpu-info.h"

nvc_dev *nvc_the_dev;
static int rm_ready;
static mk_mutex *irq_lock;      /* held while RM handles an interrupt; irq_on and the device change under it */
static int irq_on;
static int adapter_entered;     /* rm_init_adapter was called: RM may have changed how BAR1 reaches VRAM */
static nvc_progress_fn *progress;
static void *progress_ctx;

void nvc_stage(const char *stage)
{
    mk_stack_report(stage);
    mk_breadcrumb(stage);
    if (progress) progress(progress_ctx, stage, 0, 1);
}

static int timed(const char *stage, NvBool (*fn)(nvidia_stack_t *, nv_state_t *), nv_state_t *nv)
{
    NvU64 t0 = mk_now_ns();
    NvBool ok;
    nvc_stage(stage);
    ok = fn(NULL, nv);
    mk_log("%s: %s (%llu ms)", stage, ok ? "done" : "FAILED", (unsigned long long)((mk_now_ns() - t0) / 1000000));
    if (progress) progress(progress_ctx, stage, 1, ok);
    return ok;
}

static NvBool init_rm(nvidia_stack_t *sp, nv_state_t *unused)
{
    if (!nvc_global_queue) nvc_global_queue = nvc_work_queue_create("nvc-queue");
    if (!nvc_global_queue) return NV_FALSE;
    if (!rm_init_rm(sp)) return NV_FALSE;
    /* the control device's event locks, as nv_module_state_init does */
    if (!rm_init_event_locks(sp, nv_get_ctl_state())) { rm_shutdown_rm(sp); return NV_FALSE; }
    return NV_TRUE;
}

static NvBool supported(nvidia_stack_t *sp, nv_state_t *nv) { return rm_is_supported_device(sp, nv) == NV_OK; }

/*
 * After a failed start. The firmware's console is drawn through BAR1, which the GOP leaves in physical mode (BAR1
 * offset = VRAM offset). RM switches BAR1 to virtual mode early in rm_init_adapter; if it stops before giving the
 * console a mapping back, or tears down its page tables, macOS's console writes no longer reach the scanout: the
 * screen freezes. Put BAR1 back in physical mode, VRAM target, as RM's own teardown does (kbusTeardownMailbox).
 * Turing binds BAR1 through NV_VIRTUAL_FUNCTION_PRIV_BAR1_BLOCK (BAR0 + 0xB80F40) and keeps NV_PBUS_BAR1_BLOCK
 * (BAR0 + 0x1704); bit 31 is the mode (1 virtual), bits 29:28 the target (0 VRAM), 27:0 the block pointer.
 * Blackwell binds it through NV_VIRTUAL_FUNCTION_PRIV_FUNC_BAR1_BLOCK_LOW_ADDR (BAR0 + 0xB80F60): bit 9 the mode,
 * 11:10 the target; RM's teardown (kbusTeardownMailbox_GH100) clears those and keeps the rest. See family.c.
 */
/* Blackwell: a write to the high half of the block pointer is what starts a bind, the mode included
 * (kbusBar1InstBlkBind_GH100 writes LOW, then HIGH, also for physical mode). Its value is written back unchanged. */
static void bind_high(const nvc_gpu_desc *desc)
{
    volatile NvU32 *h;
    if (!nvc_r->bar1_high) return;
    h = mk_map_phys(desc->bar[0].phys + nvc_r->bar1_high, 4, MK_CACHE_UNCACHED);
    if (!h) return;
    *h = *h;
    mk_unmap((void *)h);
}

static void restore_bar1(const nvc_gpu_desc *desc)
{
    const nvc_regs *R = nvc_r;
    const NvU32 regs[2] = { R->bar1_block, R->bar1_block2 };
    unsigned i;
    for (i = 0; i < 2; i++) {
        volatile NvU32 *r = regs[i] ? mk_map_phys(desc->bar[0].phys + regs[i], 4, MK_CACHE_UNCACHED) : NULL;
        NvU32 v, after;
        if (!r) continue;
        v = *r;
        if (v == 0xffffffffu) {
            mk_trace_error("BAR1 block 0x%x reads 0xffffffff: the GPU does not answer; left alone", regs[i]);
        } else if (v & R->mode_mask) {
            *r = v & R->phys_keep;
            if (i == 0) bind_high(desc);
            after = *r;
            mk_trace_error("BAR1 block 0x%x was 0x%08x (virtual mode or system memory): set to physical VRAM, now 0x%08x",
                           regs[i], v, after);
            mk_console("nvclean: put the card's BAR1 back in physical mode so the boot screen keeps updating");
        } else {
            mk_trace("BAR1 block 0x%x: 0x%08x (physical, VRAM)", regs[i], v);
        }
        mk_unmap((void *)r);
    }
}

/*
 * After a failed start the VRAM the boot screen shows holds the failed start's own data (stray pixels) once BAR1 is
 * physical again. Clear it to black; the console carries on drawing over it. (Copying the screen first and putting it
 * back costs seconds: reads through a write-combined BAR are uncached.)
 */
static void clear_screen(void)
{
    mk_screen sc;
    void *va;
    NvU64 size, i;
    if (!mk_boot_screen(&sc) || !sc.pitch || !sc.height) return;
    /* 64K more: the modesetting core restores the console at video memory 0x10000, where RM keeps it on Turing, so after
     * a failed display start the card may show from there. RM reserves both (the first 64K and the console). */
    size = (NvU64)sc.pitch * sc.height + 0x10000;
    va = mk_map_phys(sc.base, size, MK_CACHE_WC);
    if (!va) return;
    /* 8-byte stores: an eighth of the bus transactions of a byte-wise clear (the boot screen and 64K: 8 MB at 1080p) */
    for (i = 0; i < size / 8; i++) ((volatile NvU64 *)va)[i] = 0;
    __asm__ volatile("sfence" ::: "memory");
    mk_unmap(va);
    mk_picture_on(NULL, 0, 0, 0, "The graphics card didn't start. Continuing without it.");
    mk_trace("boot screen cleared");
}

/* A card that fell off the bus (or was reset under us) answers every read with all-ones. Said once, in the record's
 * pinned errors, so that a failure after it is not mistaken for a BAR1 or RM problem; and nothing is cleared then. */
static int card_gone;
int nvc_card_gone(const nvc_gpu_desc *desc)
{
    volatile NvU32 *p;
    NvU32 v;
    if (card_gone) return 1;
    p = mk_map_phys(desc->bar[0].phys, 4, MK_CACHE_UNCACHED);
    if (!p) return 0;
    v = *p;
    mk_unmap((void *)p);
    if (v != 0xffffffffu) return 0;
    card_gone = 1;
    mk_trace_pin_error("the card is gone: PMC_BOOT_0 reads all-ones (0xffffffff); it fell off the bus or was reset");
    mk_console("nvclean: the NVIDIA card no longer answers (reads all-ones)");
    return 1;
}

/* One read and no more: a wake asks again and again, and nvc_card_ask would give the card up for good. */
uint32_t nvc_card_peek(const nvc_gpu_desc *desc)
{
    static volatile NvU32 *p;               /* one card draws the desktop, one thread asks, once a second: mapped once and kept */
    if (!p) p = mk_map_phys(desc->bar[0].phys, 4, MK_CACHE_UNCACHED);
    return p ? *p : 0;                      /* no mapping says nothing about the card */
}

uint32_t nvc_card_look(const nvc_gpu_desc *desc)
{
    static volatile NvU32 last;
    if (nvc_gate_enter(&nvc_card_gate, 0, nvc_gate_nap)) {
        last = nvc_card_id() ? nvc_card_ask() : nvc_card_peek(desc);
        nvc_card_leave();
    } else if (nvc_gate_is(&nvc_card_gate) == NVC_GATE_LOST) return 0xffffffffu;        /* whatever its ID says: nothing goes to it any more */
    return last;                            /* it sleeps, and is as it was */
}

/* Stop the time limit first, so it cannot fire in the middle of the undo; skip the clear if it already fired (drawing
 * was released without us) or the card is gone. */
static void undo_screen(const nvc_gpu_desc *desc, int clear)
{
    int late = !nvc_start_done();
    if (clear && !late && !nvc_card_gone(desc)) clear_screen();
}

/* nvc_gsponly=1 after the checks, or a failed display start: the GPU stays up, but BAR1 goes back to physical mode
 * (BAR1 offset = video memory offset), so the boot screen at BAR1 + 0 shows again. RM's own BAR1 mappings no longer translate after this. */
static int bar1_taken;
int nvc_bar1_taken(void) { return __atomic_load_n(&bar1_taken, __ATOMIC_ACQUIRE); }

static void bar1_physical(nvc_dev *d)
{
    __atomic_store_n(&bar1_taken, 1, __ATOMIC_RELEASE);
    mk_trace("BAR1 back to physical mode for the boot screen");
    restore_bar1(&d->desc);
}

/* ---- the start's time limit --------------------------------------------------------------------------------------
 * While drawing is held a start that hangs would look like a dead machine. A timer, independent of the start's thread
 * and of every RM and modesetting lock, puts BAR1 back in physical mode and lets everything draw again after
 * nvc_timeout seconds (default 100). Its registers are mapped when it is armed. The state changes once: the start or
 * the timer wins. A start that comes back after the timer undoes itself. */
enum { GUARD_OFF, GUARD_ARMED, GUARD_DONE, GUARD_FIRED };
static int guard_state;
static mk_timer *guard_timer;
static volatile NvU32 *guard_reg[2], *guard_high;
static NvU32 guard_mask, guard_keep, guard_virt;    /* nvc_r's, for the timer and the panic: no pointer chasing there */
/* for a panic only: the bind status (0xB80F50), PRAMIN's window register and the first word of the window */
static volatile NvU32 *panic_bind, *panic_win, *panic_pramin;
static NvU64 panic_bar1, panic_bar1_size;
static NvU32 panic_win_base, panic_win_clear;
static NvU32 guard_secs;

static void guard_fire(void *unused)
{
    int was = GUARD_ARMED;
    NvU32 before[2] = { 0, 0 }, after[2] = { 0, 0 };
    unsigned i;
    if (!__atomic_compare_exchange_n(&guard_state, &was, GUARD_FIRED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&bar1_taken, 1, __ATOMIC_RELEASE);
    for (i = 0; i < 2; i++) {
        if (!guard_reg[i]) continue;
        before[i] = *guard_reg[i];
        if (before[i] != 0xffffffffu && (before[i] & guard_mask)) {
            *guard_reg[i] = before[i] & guard_keep;
            if (i == 0 && guard_high) *guard_high = *guard_high;
        }
        after[i] = *guard_reg[i];
    }
    mk_start_ran_late();            /* WindowServer must find a plain display when it goes on */
    mk_screen_force_release();      /* before any trace: the start's thread may hold the record's lock */
    mk_console("nvclean: the NVIDIA card did not finish starting in %u s: back to the boot screen", guard_secs);
    mk_trace_pin_error("time limit (%u s): BAR1 block 0x%08x -> 0x%08x, vf 0x%08x -> 0x%08x, drawing released", guard_secs,
                       before[1], after[1], before[0], after[0]);
}

static void guard_arm(const nvc_gpu_desc *desc)
{
    const nvc_regs *R = nvc_r;
    guard_secs = mk_start_limit_s();
    guard_mask = R->mode_mask; guard_keep = R->phys_keep; guard_virt = R->virt_bit;
    panic_win_base = R->window_base; panic_win_clear = R->window_clear;
    if (!guard_reg[0]) guard_reg[0] = mk_map_phys(desc->bar[0].phys + R->bar1_block, 4, MK_CACHE_UNCACHED);
    if (!guard_reg[1] && R->bar1_block2) guard_reg[1] = mk_map_phys(desc->bar[0].phys + R->bar1_block2, 4, MK_CACHE_UNCACHED);
    if (!guard_high && R->bar1_high) guard_high = mk_map_phys(desc->bar[0].phys + R->bar1_high, 4, MK_CACHE_UNCACHED);
    if (!panic_bind) panic_bind = mk_map_phys(desc->bar[0].phys + R->bind_status, 4, MK_CACHE_UNCACHED);
    if (!panic_win) panic_win = mk_map_phys(desc->bar[0].phys + R->bar0_window, 4, MK_CACHE_UNCACHED);
    if (!panic_pramin) panic_pramin = mk_map_phys(desc->bar[0].phys + 0x700000, 0x10000, MK_CACHE_UNCACHED);
    panic_bar1 = desc->bar[1].phys; panic_bar1_size = desc->bar[1].size;
    if (!guard_timer) guard_timer = mk_timer_alloc(guard_fire, NULL);
    if (!guard_timer) mk_trace_pin_error("no timer: this start has no time limit");
    __atomic_store_n(&guard_state, GUARD_ARMED, __ATOMIC_RELEASE);
    if (guard_timer) mk_timer_arm(guard_timer, (NvU64)guard_secs * 1000000);
    mk_trace_pin("time limit for the start: %u s", guard_secs);
}

/* From the panic callback (src/kext/panic.cpp), with the other CPUs stopped: no locks, no tracing, short bounded waits.
 * While the start runs the monitor shows the boot screen (or, from the mode set on, the new surface) and BAR1 may be
 * virtual. nvc_panic reads the state, nvc_panic_bar1 switches between what it found and physical mode, where BAR1 + 0
 * is the start of video memory, and nvc_panic_lands asks the GPU itself whether a write to the boot screen arrived. */
static NvU32 panic_found[2];

int nvc_panic(nvc_panic_state *s)
{
    unsigned i;
    for (i = 0; i < 2; i++) panic_found[i] = guard_reg[i] ? *guard_reg[i] : 0xffffffffu;
    s->vf = panic_found[0]; s->bus = panic_found[1];
    s->virt = panic_found[0] != 0xffffffffu && (panic_found[0] & guard_virt) != 0;
    switch (__atomic_load_n(&guard_state, __ATOMIC_ACQUIRE)) {
    case GUARD_ARMED: return NVC_PANIC_STARTING;
    case GUARD_DONE: return NVC_PANIC_DONE;
    case GUARD_FIRED: return NVC_PANIC_LATE;
    default: return NVC_PANIC_BEFORE;
    }
}

void nvc_panic_bar1(int physical, nvc_panic_state *s)
{
    unsigned i;
    for (i = 0; i < 2; i++) {
        NvU32 v = panic_found[i];
        if (guard_reg[i] && v != 0xffffffffu && (v & guard_mask)) {
            *guard_reg[i] = physical ? v & guard_keep : v;
            if (i == 0 && guard_high) *guard_high = *guard_high;
        }
    }
    for (i = 0; i < 1000 && panic_bind && (*panic_bind & 3); i++) mk_delay_us(10);
    s->vf_now = guard_reg[0] ? *guard_reg[0] : 0xffffffffu;
    s->bus_now = guard_reg[1] ? *guard_reg[1] : 0xffffffffu;
}

int nvc_panic_lands(volatile void *px, NvU64 phys)
{
    const NvU32 mark = 0x00a5c33cu;
    NvU64 fb = phys - panic_bar1;
    NvU32 win, got;
    if (!panic_win || !panic_pramin || phys < panic_bar1 || fb >= panic_bar1_size) return -1;
    *(volatile NvU32 *)px = mark;
    __asm__ volatile("sfence" ::: "memory");
    (void)*(volatile NvU32 *)px;                        /* the write is out once a read behind it returns */
    win = *panic_win;
    if (win == 0xffffffffu) return -1;
    *panic_win = (win & ~panic_win_clear) | ((NvU32)(fb >> 16) & panic_win_base);
    (void)*panic_win;
    got = panic_pramin[(fb & 0xffff) >> 2];
    *panic_win = win;
    return got == mark;
}

int nvc_start_late(void) { return __atomic_load_n(&guard_state, __ATOMIC_ACQUIRE) == GUARD_FIRED; }

int nvc_start_done(void)
{
    int was = GUARD_ARMED;
    if (!__atomic_compare_exchange_n(&guard_state, &was, GUARD_DONE, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return was != GUARD_FIRED;
    if (guard_timer) mk_timer_cancel(guard_timer);
    return 1;
}

/* Back to the boot screen with the GPU and GSP left running, the state the nvc_gsponly boots run in. The time limit
 * stays armed until drawing is released. */
static void back_to_boot_screen(nvc_dev *d, int clear)
{
    bar1_physical(d);
    undo_screen(&d->desc, clear);
    mk_screen_release();        /* nothing left to release when the time limit passed */
}

void nvc_display_failed(void)
{
    if (!nvc_the_dev) return;
    nvc_card_gone(&nvc_the_dev->desc);
    back_to_boot_screen(nvc_the_dev, 1);
}

/* RM's watchdog channel writes its USERD through BAR1 all the time. It is off unless nvc_reg turns it on (registry.c),
 * so that BAR1 can go back to physical mode under a running RM. */
static void note_watchdog(void)
{
    NvU32 v = 1;
    NV_STATUS st = rm_read_registry_dword(NULL, NULL, "RmRcWatchdog", &v);
    mk_trace_pin("RM watchdog: %s (RmRcWatchdog=%u%s)", v ? "ON" : "off", v, st == NV_OK ? "" : ", RM's default");
}

/*
 * Large BAR1. On cards with a large or resizable BAR1 (16-24 GB of video memory, BAR1 as large or larger), RM spreads
 * its BAR1 mappings over the whole window, and when BAR1 can hold all of video memory once plus its own needs it maps
 * all of it statically from a 512 MB aligned offset with 2 MB pages (kbusIsStaticBar1Supported_TU102, AUTO by
 * default). The display surface then sits far into BAR1, where on one PC (RTX 30, AMD B550) CPU writes were lost.
 * Every card without resizable BAR runs with 256 MB, as the tested GTX 1650 does. So RM is told to use only the first
 * 256 MB (RMBar1ApertureSizeMB: "used to shrink BAR1", kbusDetermineBar1ApertureLength) and no static mapping
 * (RMForceStaticBar1=0). Both are per-GPU registry keys, which RmPackageRegistry also hands to GSP-RM. The BAR itself
 * is left as the firmware sized and placed it: resizing it means turning decoding off and moving it, and moving a BAR
 * hung or reset the test PC twice. If the CPU cannot reach all of BAR1 (bridge window, physical address width:
 * gpu.cpp), the window is cut to what it can reach. nvc_bar1mb=N picks another size; 0 leaves RM's defaults.
 */
static int bar1_window(nvc_dev *d)
{
    const NvU64 def = 256ULL << 20;
    NvU64 size = d->desc.bar[1].size, reach = d->desc.bar1_reach && d->desc.bar1_reach < size ? d->desc.bar1_reach : size;
    NvU64 want = mk_boot_arg("nvc_bar1mb", def >> 20) << 20, win;
    if (size <= def && (reach == size || d->desc.family == NVC_FAMILY_TURING))
        return 1;       /* as every card without resizable BAR, and Turing as it was tested: nothing to do */
    if (!want) {
        mk_trace_pin("BAR1 %llu MB, CPU reaches %llu MB: nvc_bar1mb=0, RM uses all of it (static mapping as it decides)",
                     (unsigned long long)(size >> 20), (unsigned long long)(reach >> 20));
        return 1;
    }
    win = want < reach ? want : reach & ~((1ULL << 20) - 1);
    if (win < (64ULL << 20)) {
        mk_trace_pin_error("BAR1: the CPU reaches only %llu MB of it: too little for RM and a surface, not starting",
                           (unsigned long long)(reach >> 20));
        return 0;
    }
    rm_write_registry_dword(NULL, &d->nv, "RMBar1ApertureSizeMB", (NvU32)(win >> 20));
    rm_write_registry_dword(NULL, &d->nv, "RMForceStaticBar1", 0);
    mk_trace_pin("BAR1 %llu MB, CPU reaches %llu MB: RM uses the first %llu MB (RMBar1ApertureSizeMB), no static mapping",
                 (unsigned long long)(size >> 20), (unsigned long long)(reach >> 20), (unsigned long long)(win >> 20));
    return 1;
}

/* nvc_mock=1 (mock.c): the start as below with none of NVIDIA's code. Drawing is held, the time limit armed and the
 * fault registers read exactly as before rm_init_adapter; "start" stands for rm_init_adapter and fails like it. */
static int mock_gpu_start(const nvc_gpu_desc *desc, NvU64 t0)
{
    nvc_dev *d = mk_alloc(sizeof(*d));
    if (!d) return -1;
    nvc_the_dev = d;
    d->desc = *desc;
    d->nv.os_state = d;
    mk_trace_pin("nvc_mock=1: none of NVIDIA's code runs; NVClean's own BAR1 test and display start only (test hook)");
    mk_console("nvclean: nvc_mock=1: test hook, the NVIDIA resource manager is not started");
    if (mk_screen_hold()) {     /* as in nvc_gpu_start */
        mk_trace_pin_error("the framebuffer is open already, so WindowServer may be drawing: the card is left alone");
        nvc_gpu_stop();
        return -1;
    }
    guard_arm(desc);
    nvc_check_before_start(d);
    adapter_entered = 1;
    mk_stack_mark();            /* the steps' end reports the stack left; the start may end before the display start */
    nvc_steps_begin();
    nvc_steps_on();
    nvc_stage("mock: GPU start (instead of rm_init_adapter)");
    if (nvc_steps_stage("mock: GPU start") || nvc_mock_at("start")) {
        nvc_steps_end();
        mk_log("mock: GPU start: FAILED (%s)", nvc_start_late() ? "time limit" : "nvc_stop or injected failure");
        nvc_card_gone(desc);
        nvc_gpu_stop();
        restore_bar1(desc);
        undo_screen(desc, 1);
        mk_screen_release();
        mk_console("nvclean: the NVIDIA card did not start; going on with the firmware's display (its picture may be cleared)");
        return -1;
    }
    mk_trace_sync(nvc_sync_lines(), 0);
    nvc_mock_bar1_test(d);
    if (mk_boot_arg("nvc_gsponly", 0) || nvc_start_late()) {
        nvc_steps_end();
        back_to_boot_screen(d, 0);
        if (nvc_start_late()) { mk_trace_pin_error("GPU start: came back after the time limit: not used"); return -1; }
    }
    mk_log("mock GPU up: %llu ms since start of nvc_gpu_start", (unsigned long long)((mk_now_ns() - t0) / 1000000));
    return 0;
}

int nvc_gpu_start(const nvc_gpu_desc *desc, nvc_progress_fn *cb, void *ctx)
{
    nvc_dev *d;
    nv_state_t *nv;
    static nv_state_t *unused;
    NvU64 t0 = mk_now_ns();
    int held = 0;

    if (!irq_lock) {
        mk_mutex *m = mk_mutex_alloc();
        if (!m) return -1;
        __atomic_store_n(&irq_lock, m, __ATOMIC_RELEASE);
    }
    /* RM is not stopped once it runs: connections, the modesetting core and the completion thread go on using it. So a driver
     * that starts a second time on the card must not put another nvc_dev in its place, nor free it when that start fails. */
    if (nvc_the_dev) { mk_trace_error("nvc_gpu_start: the card was started before in this boot, refused"); return -1; }
    progress = cb; progress_ctx = ctx;
    if (!desc->bars_ok) { mk_trace_error("nvc_gpu_start: BARs not usable, refused"); return -1; }
    if (!nvc_regs_for(desc->family)) { mk_trace_error("nvc_gpu_start: card family %d unknown, refused", desc->family); return -1; }
    nvc_r = nvc_regs_for(desc->family);
    if (desc->family != NVC_FAMILY_TURING || desc->boot42)     /* every card told by PMC_BOOT_42, not by device ID */
        mk_trace_pin("GPU family %s (PMC_BOOT_42 0x%08x), registers: BAR1 block 0x%x, PRAMIN window 0x%x, MMU format %d",
                     nvc_family_name(desc->family), desc->boot42, nvc_r->bar1_block, nvc_r->bar0_window, nvc_r->mmu_ver);
    nvc_rm_debug_level = (NvU32)mk_boot_arg("nvc_dbg", NV_DBG_WARNINGS);
    mk_trace("gpu %04x:%04x sub %04x:%04x at %02x:%02x.%x, %s, %u CPUs", desc->vendor, desc->device, desc->subvendor,
             desc->subdevice, desc->bus, desc->dev, desc->fn, desc->msi ? "MSI" : "INTx", mk_cpu_count());
    mk_trace_pin("GPU start: BAR0 0x%llx+%lluM BAR1 0x%llx+%lluM BAR3 0x%llx+%lluM",
             (unsigned long long)desc->bar[0].phys, (unsigned long long)(desc->bar[0].size >> 20),
             (unsigned long long)desc->bar[1].phys, (unsigned long long)(desc->bar[1].size >> 20),
             (unsigned long long)desc->bar[2].phys, (unsigned long long)(desc->bar[2].size >> 20));

    /* nvc_sync=2: write the record at every trace line from here on (slow) */
    if (mk_boot_arg("nvc_sync", 1) == 2) mk_trace_sync(MK_SYNC_ALL, 0);

    if (nvc_mock()) return mock_gpu_start(desc, t0);

    if (!rm_ready) {
        if (!timed("resource manager init", init_rm, unused)) return -1;
        rm_ready = 1;
    }

    d = mk_alloc(sizeof(*d));
    if (!d) return -1;
    nvc_the_dev = d;
    d->desc = *desc;
    nv = &d->nv;
    nv->os_state = d;
    nv->handle = desc->pci;
    nv->pci_info.domain = desc->domain;
    nv->pci_info.bus = desc->bus;
    nv->pci_info.slot = desc->dev;
    nv->pci_info.function = desc->fn;
    nv->pci_info.vendor_id = desc->vendor;
    nv->pci_info.device_id = desc->device;
    nv->subsystem_vendor = desc->subvendor;
    nv->subsystem_id = desc->subdevice;
    /* BAR0 registers (config 0x10), BAR1 framebuffer window (0x14, 64-bit), BAR3 instance memory (0x1c, 64-bit) */
    nv->bars[NV_GPU_BAR_INDEX_REGS].offset = NVRM_PCICFG_BAR_OFFSET(0);
    nv->bars[NV_GPU_BAR_INDEX_FB].offset   = NVRM_PCICFG_BAR_OFFSET(1);
    nv->bars[NV_GPU_BAR_INDEX_IMEM].offset = NVRM_PCICFG_BAR_OFFSET(3);
    nv->bars[NV_GPU_BAR_INDEX_REGS].cpu_address = desc->bar[0].phys;
    nv->bars[NV_GPU_BAR_INDEX_REGS].size        = desc->bar[0].size;
    nv->bars[NV_GPU_BAR_INDEX_FB].cpu_address   = desc->bar[1].phys;
    nv->bars[NV_GPU_BAR_INDEX_FB].size          = desc->bar[1].size;
    nv->bars[NV_GPU_BAR_INDEX_IMEM].cpu_address = desc->bar[2].phys;
    nv->bars[NV_GPU_BAR_INDEX_IMEM].size        = desc->bar[2].size;
    nv->regs = &nv->bars[NV_GPU_BAR_INDEX_REGS];
    nv->fb = &nv->bars[NV_GPU_BAR_INDEX_FB];
    nv->interrupt_line = 0;
    if (desc->msi) nv->flags |= NV_FLAG_USES_MSI;
    /* a card without outputs (NVCleanRender) shows no console: RM must not look for one behind its BAR1 */
    nv->primary_vga = nv->console_device = desc->headless ? NV_FALSE : NV_TRUE;
    nv->cpu_numa_node_id = -1;
    nv->dma_mask = ~0ULL;
    mk_memcpy(nv->cached_gpu_info.vbios_version, "??.??.??.??.??", 15);

    nvc_card_watch_begin(desc);             /* card.c: before RM's first look at a register */
    d->queue = nvc_work_queue_create("nvc-gpu-queue");
    if (!d->queue) goto fail;
    nv->queue = d->queue;

    nvc_stage("event locks");
    if (!rm_init_event_locks(NULL, nv)) { mk_log("rm_init_event_locks failed"); goto fail; }
    d->event_locks = 1;

    if (!timed("supported device check", supported, nv)) {
        mk_log("RM does not support %04x:%04x (subsystem %04x:%04x)", desc->vendor, desc->device, desc->subvendor, desc->subdevice);
        goto fail;
    }
    if (!timed("RM private state", rm_init_private_state, nv)) goto fail;
    d->private_state = 1;
    mk_mutex_lock(irq_lock); irq_on = 1; mk_mutex_unlock(irq_lock);
    /* NVIDIA's probe does this right after the private state. Among other things it creates the dynamic-power mutex,
     * which RM takes without a check when the card drives the console: the modesetting core's first VT-switch control
     * (0x801e01) is the first call to get there (RmUpdateGc6ConsoleRefCount), and without this it locks a NULL mutex. */
    rm_init_dynamic_power_management(NULL, nv, NV_FALSE);
    d->dynamic_power = 1;
    mk_trace_pin("dynamic power management set up (never powers down); console_device %d", nv->console_device);

    rm_set_rm_firmware_requested(NULL, nv);
    mk_log("GSP firmware %s", nv->request_firmware ? "requested" : "NOT requested (open RM needs it)");
    if (!nv->request_firmware) goto fail;
    nv->enable_firmware_logs = mk_boot_arg("nvc_gsplog", 0) ? NV_TRUE : NV_FALSE;
    /* the images not built into the kext (Ampere and later always; Turing in a build without firmware, NVC_NO_FIRMWARE=1),
     * from the Data volume, while the boot screen still draws. A Turing build with its images embedded reads nothing. */
    if (nvc_fw_needs_files(desc->family)) {
        nvc_stage("firmware from the Data volume");
        if (!nvc_fw_preload(desc->family)) {
            mk_console("nvclean: NVIDIA's GSP firmware for this card is missing or wrong in /private/var/db/nvclean/: "
                       "not starting the card");
            goto fail;
        }
    }
    if (!bar1_window(d)) goto fail;

    note_watchdog();
    if (desc->headless) mk_console("nvclean: starting the NVIDIA card (GSP firmware); it has no outputs, the screen is another card's");
    else mk_console("nvclean: Starting the graphics card ... The picture stands still meanwhile, usually for a few seconds, at most for %u.",
                    (unsigned)mk_start_limit_s());
    /* Nothing draws through BAR1 from here until the new surface is lit and the console points at it, or BAR1 is back
     * in physical mode. RM asks for a quiet console only around its own call (os_disable_console_access), but after it
     * BAR1 offset 0 is video memory 0x10000, not the 0 the card shows. */
    if (!desc->headless) {      /* the time limit is there to give the screen back: nothing to give back here */
        if (mk_screen_hold()) {
            mk_trace_pin_error("the framebuffer is open already, so WindowServer may be drawing: the card is left alone");
            mk_console("nvclean: the display was opened before the card could start; keeping the boot screen");
            goto fail;
        }
        held = 1;
        guard_arm(desc);
    }
    nvc_check_before_start(d);
    adapter_entered = 1;
    /* the references nv_start_device holds around it; with power management off they count nothing */
    if (rm_ref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_COARSE) != NV_OK || rm_ref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_FINE) != NV_OK)
        mk_trace_pin_error("rm_ref_dynamic_power failed");
    /* How deep RM's start goes: without kernel_stack_pages=8 (16 KiB stacks) a card start was lost here, with no panic */
    const uint32_t left = mk_stack_left();
    mk_stack_mark();
    const int adapter_ok = timed("GPU init with GSP (rm_init_adapter)", rm_init_adapter, nv);
    const uint32_t never = mk_stack_low();
    mk_trace_pin("rm_init_adapter: %u bytes of stack left at the call, %u of them used by it (at least %u never)", left,
                 never ? left - never : 0, never);
    if (!adapter_ok) goto fail;
    rm_unref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_FINE);
    d->started = 1;
    nv->flags |= NV_FLAG_INITIALIZED;
    nvc_check_adapter_done(d);
    mk_trace_sync(nvc_sync_lines(), 0);
    /* The UUID: RM first asks the card's PBI mailbox (config 0xb4: command 0xb8, mutex 0xc4), polling up to 100 ms;
     * on GSP Turing it times out and RM takes the UUID GSP reported. NVIDIA's Linux driver makes the same call. */
    nvc_stage("GPU UUID");
    rm_get_gpu_uuid_raw(NULL, nv);
    nvc_check_after_start(d);
    if (desc->headless) {
        mk_trace_pin("no outputs: BAR1 stays RM's, GPU clients can run");
    } else if (mk_boot_arg("nvc_gsponly", 0) == 2 && d->bar1_ok && !nvc_start_late() && nvc_boot_screen_mapped(d)) {
        /* BAR1 stays RM's, so that GPU clients work without the display; if the limit fires first it wins, as below */
        undo_screen(&d->desc, 0);
        mk_screen_release();
        if (nvc_start_late()) { mk_trace_pin_error("GPU start: came back after the time limit: not used"); return -1; }
        mk_trace_pin("nvc_gsponly=2: BAR1 left to RM, drawing allowed again: GPU clients can run");
    } else if (mk_boot_arg("nvc_gsponly", 0) || nvc_start_late()) {
        back_to_boot_screen(d, 0);
        if (nvc_start_late()) { mk_trace_pin_error("GPU start: came back after the time limit: not used"); return -1; }
    }
    mk_log("GPU up: gpu id 0x%x, %llu ms since start of nvc_gpu_start", nv->gpu_id,
           (unsigned long long)((mk_now_ns() - t0) / 1000000));
    return 0;

fail:
    if (adapter_entered) nvc_card_gone(desc);
    nvc_gpu_stop();
    if (adapter_entered) mk_trace_pin("stack: GPU init and its undoing left at least %u bytes never used", mk_stack_low());
    if (adapter_entered && !desc->headless) restore_bar1(desc);
    if (held) undo_screen(desc, adapter_entered);
    else if (adapter_entered && !desc->headless && !nvc_start_late() && !nvc_card_gone(desc)) clear_screen();
    if (held) {
        mk_screen_release();
        mk_console("nvclean: the NVIDIA card did not start; going on with the firmware's display (its picture may be cleared)");
    }
    return -1;
}

/* Nothing of ours calls into RM for this GPU any more: no interrupt (one being handled is waited for), no work item.
 * Linux does both between rm_disable_adapter and rm_shutdown_adapter (nv_shutdown_adapter). */
static int quiet(nvc_dev *d)
{
    struct os_work_queue *q = d->queue;
    mk_mutex_lock(irq_lock);
    irq_on = 0;
    mk_mutex_unlock(irq_lock);
    d->nv.queue = d->queue = NULL;
    return q ? nvc_work_queue_destroy(q) : 0;       /* runs what is queued first */
}

/* The once-a-second timer arms itself again: the first wait lets a callback finish, the second takes back what it armed. */
static void rc_timer_end(nvc_dev *d)
{
    nv_stop_rc_timer(&d->nv);
    if (!d->rc_timer) return;
    mk_timer_cancel_wait(d->rc_timer);
    mk_timer_cancel_wait(d->rc_timer);
}

/* ---- a sleep that keeps RM (pm.c) ---- */
static int rc_was;
int nvc_gpu_quiet(void)
{
    nvc_dev *d = nvc_the_dev;
    int bad = 0;
    if (irq_lock) { mk_mutex_lock(irq_lock); irq_on = 0; mk_mutex_unlock(irq_lock); }      /* one being handled is waited for */
    if (!d) return 0;
    if (d->rc_running) rc_was = 1;
    rc_timer_end(d);
    if (d->queue && os_flush_work_queue(d->queue, NV_FALSE) != NV_OK) bad = 1;      /* the queue stays: RESUME puts items in it */
    if (nvc_global_queue && os_flush_work_queue(nvc_global_queue, NV_FALSE) != NV_OK) bad = 1;
    return bad;
}
void nvc_gpu_listen(void) { if (irq_lock) { mk_mutex_lock(irq_lock); irq_on = 1; mk_mutex_unlock(irq_lock); } }

int nvc_gpu_save(void)
{
    nvc_dev *d = nvc_the_dev;
    NV_STATUS st;
    if (nvc_mock()) return nvc_mock_save();
    rc_was = d->rc_running;
    rc_timer_end(d);                        /* its callback works on the card */
    if (d->queue) os_flush_work_queue(d->queue, NV_FALSE);
    st = rm_power_management(NULL, &d->nv, NV_PM_ACTION_STANDBY);
    if (st != NV_OK) mk_log("sleep: RM's standby: 0x%x", st);
    else d->nv.flags |= NV_FLAG_SUSPENDED;
    return st != NV_OK;
}

/* RM says "well" whatever happened (RmPowerManagementInternal ignores gpuResumeFromStandby's word), so the card is asked. */
int nvc_gpu_restore(void)
{
    nvc_dev *d = nvc_the_dev;
    NvU32 st;
    if (nvc_mock()) return nvc_mock_restore();
    st = rm_power_management(NULL, &d->nv, NV_PM_ACTION_RESUME);
    if (st != NV_OK) { mk_log("wake: RM's resume: 0x%x", st); return 1; }
    d->nv.flags &= ~NV_FLAG_SUSPENDED;
    if (nvc_card_id() && nvc_card_ask() != nvc_card_id()) { mk_log("wake: the card has gone again while RM started it"); return 1; }
    if ((st = nvc_gsp_ask())) { mk_log("wake: the card's processor does not answer (0x%x)", st); return 1; }
    if (rc_was) { rc_was = 0; nv_start_rc_timer(&d->nv); }      /* refused where RM has started it itself */
    return 0;
}

void nvc_gpu_stop(void)
{
    nvc_dev *d = nvc_the_dev;
    if (!d) return;
    rc_timer_end(d);
    if (d->started) {
        nvc_stage("GPU stop");
        rm_disable_adapter(NULL, &d->nv);
    }
    /* RM still works on the card in there and holds d: nothing is taken away under it. nvc_the_dev stays, which refuses
     * another start of the card, and the kext is never unloaded (gpu.cpp) */
    if (quiet(d) != 0) { mk_console("nvclean: the NVIDIA card's driver is stuck and is left alone until the next restart"); return; }
    if (d->started) {
        rm_shutdown_adapter(NULL, &d->nv);
        d->started = 0;
        d->nv.flags &= ~NV_FLAG_INITIALIZED;
    }
    if (d->dynamic_power) { rm_cleanup_dynamic_power_management(NULL, &d->nv); d->dynamic_power = 0; }
    if (d->private_state) { rm_free_private_state(NULL, &d->nv); d->private_state = 0; }
    if (d->event_locks) { rm_destroy_event_locks(NULL, &d->nv); d->event_locks = 0; }
    rc_timer_end(d);                        /* RM may have started it again meanwhile */
    if (d->rc_timer) { mk_timer_free(d->rc_timer); d->rc_timer = NULL; }
    if (os_flush_work_queue(nvc_global_queue, NV_TRUE) != NV_OK) return;    /* where items went after quiet(); as above */
    nvc_the_dev = NULL;
    mk_free(d, sizeof(*d));
    /* rm_init_rm stays: RM's global state is kept for a later start, as Linux keeps it while the module is loaded */
}

/* The kext's interrupt thread: RM's top half, then its locked bottom half when it asks for one. */
static void handle_irq(void *ours)
{
    NvU32 need_bh = 0;
    if (!rm_isr(NULL, &nvc_the_dev->nv, &need_bh)) return;
    *(int *)ours = 1;
    if (need_bh) rm_isr_bh(NULL, &nvc_the_dev->nv);
}

int nvc_gpu_interrupt(void)
{
    mk_mutex *l = __atomic_load_n(&irq_lock, __ATOMIC_ACQUIRE);
    int ours = 0;
    if (!l) return 0;
    mk_mutex_lock(l);
    if (irq_on && nvc_the_dev) mk_stack_run(MK_STACK_IRQ, handle_irq, &ours);
    mk_mutex_unlock(l);
    return ours;
}

/* How close each kind of thread came to the end of its 16 KiB stack. 0 of 0 calls: it never ran. */
void nvc_stack_report(const char *when)
{
    NvU32 n[MK_STACK_KINDS], least[MK_STACK_KINDS];
    int i;
    for (i = 0; i < MK_STACK_KINDS; i++) least[i] = mk_stack_least(i, &n[i]);
    nvc_card_figures(1);
    mk_trace_pin("stack %s, least bytes never used: interrupts %u of %u calls, work items %u of %u, timers %u of %u", when,
                 least[MK_STACK_IRQ], n[MK_STACK_IRQ], least[MK_STACK_WORK], n[MK_STACK_WORK], least[MK_STACK_TIMER],
                 n[MK_STACK_TIMER]);
}

/* ---- what the modesetting core asks of the RM side (Linux: nvidia_get_rm_ops) ---------------------------------- */
NvU32 nvc_enumerate_gpus(nv_gpu_info_t *info)
{
    nvc_dev *d = nvc_the_dev;
    if (!d || !d->started) return 0;
    mk_memset(info, 0, sizeof(*info));
    info->gpu_id = d->nv.gpu_id;
    info->pci_info.domain = d->nv.pci_info.domain;
    info->pci_info.bus = d->nv.pci_info.bus;
    info->pci_info.slot = d->nv.pci_info.slot;
    info->pci_info.function = d->nv.pci_info.function;
    info->os_device_ptr = d;
    return 1;
}

int nvc_open_gpu(NvU32 gpu_id)
{
    nvc_dev *d = nvc_the_dev;
    return d && d->started && d->nv.gpu_id == gpu_id;
}

