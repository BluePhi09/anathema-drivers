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
 */
static void restore_bar1(const nvc_gpu_desc *desc)
{
    static const NvU32 regs[2] = { 0xB80F40, 0x1704 };
    unsigned i;
    for (i = 0; i < 2; i++) {
        volatile NvU32 *r = mk_map_phys(desc->bar[0].phys + regs[i], 4, MK_CACHE_UNCACHED);
        NvU32 v, after;
        if (!r) continue;
        v = *r;
        if (v == 0xffffffffu) {
            mk_trace_error("BAR1 block 0x%x reads 0xffffffff: the GPU does not answer; left alone", regs[i]);
        } else if (v & 0xb0000000u) {
            *r = 0;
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
    NvU64 size;
    if (!mk_boot_screen(&sc) || !sc.pitch || !sc.height) return;
    /* 64K more: the modesetting core restores the console at video memory 0x10000, where RM keeps it on Turing, so after
     * a failed display start the card may show from there. RM reserves both (the first 64K and the console). */
    size = (NvU64)sc.pitch * sc.height + 0x10000;
    va = mk_map_phys(sc.base, size, MK_CACHE_WC);
    if (!va) return;
    mk_memset(va, 0, size);
    __asm__ volatile("sfence" ::: "memory");
    mk_unmap(va);
    mk_trace("boot screen cleared");
}

/* nvc_gsponly=1 after the checks, or a failed display start: the GPU stays up, but BAR1 goes back to physical mode
 * (BAR1 offset = video memory offset), so the boot screen at BAR1 + 0 shows again. RM's own BAR1 mappings no longer translate after this. */
static void bar1_physical(nvc_dev *d)
{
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
static volatile NvU32 *guard_reg[2];
/* for a panic only: the bind status (0xB80F50), PRAMIN's window register and the first word of the window */
static volatile NvU32 *panic_bind, *panic_win, *panic_pramin;
static NvU64 panic_bar1, panic_bar1_size;
static NvU32 guard_secs;

static void guard_fire(void *unused)
{
    int was = GUARD_ARMED;
    NvU32 before[2] = { 0, 0 }, after[2] = { 0, 0 };
    unsigned i;
    if (!__atomic_compare_exchange_n(&guard_state, &was, GUARD_FIRED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    for (i = 0; i < 2; i++) {
        if (!guard_reg[i]) continue;
        before[i] = *guard_reg[i];
        if (before[i] != 0xffffffffu && (before[i] & 0xb0000000u)) *guard_reg[i] = 0;
        after[i] = *guard_reg[i];
    }
    mk_screen_force_release();      /* before any trace: the start's thread may hold the record's lock */
    mk_console("nvclean: the NVIDIA card did not finish starting in %u s: back to the boot screen", guard_secs);
    mk_trace_pin_error("time limit (%u s): BAR1 block 0x%08x -> 0x%08x, vf 0x%08x -> 0x%08x, drawing released", guard_secs,
                       before[1], after[1], before[0], after[0]);
}

static void guard_arm(const nvc_gpu_desc *desc)
{
    guard_secs = mk_start_limit_s();
    if (!guard_reg[0]) guard_reg[0] = mk_map_phys(desc->bar[0].phys + 0xB80F40, 4, MK_CACHE_UNCACHED);
    if (!guard_reg[1]) guard_reg[1] = mk_map_phys(desc->bar[0].phys + 0x1704, 4, MK_CACHE_UNCACHED);
    if (!panic_bind) panic_bind = mk_map_phys(desc->bar[0].phys + 0xB80F50, 4, MK_CACHE_UNCACHED);
    if (!panic_win) panic_win = mk_map_phys(desc->bar[0].phys + 0x1700, 4, MK_CACHE_UNCACHED);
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
    s->virt = panic_found[0] != 0xffffffffu && (panic_found[0] & 0x80000000u) != 0;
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
        if (v != 0xffffffffu && (v & 0xb0000000u)) *guard_reg[i] = physical ? 0 : v;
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
    *panic_win = (win & ~0x03ffffffu) | (NvU32)(fb >> 16);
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
    if (clear && !nvc_start_late()) clear_screen();
    nvc_start_done();
    mk_screen_release();        /* nothing left to release when the time limit passed */
}

void nvc_display_failed(void)
{
    if (nvc_the_dev) back_to_boot_screen(nvc_the_dev, 1);
}

/* RM's watchdog channel writes its USERD through BAR1 all the time. It is off unless nvc_reg turns it on (registry.c),
 * so that BAR1 can go back to physical mode under a running RM. */
static void note_watchdog(void)
{
    NvU32 v = 1;
    NV_STATUS st = rm_read_registry_dword(NULL, NULL, "RmRcWatchdog", &v);
    mk_trace_pin("RM watchdog: %s (RmRcWatchdog=%u%s)", v ? "ON" : "off", v, st == NV_OK ? "" : ", RM's default");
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
    progress = cb; progress_ctx = ctx;
    if (!desc->bars_ok) { mk_trace_error("nvc_gpu_start: BARs not usable, refused"); return -1; }
    nvc_rm_debug_level = (NvU32)mk_boot_arg("nvc_dbg", NV_DBG_WARNINGS);
    mk_trace("gpu %04x:%04x sub %04x:%04x at %02x:%02x.%x, %s, %u CPUs", desc->vendor, desc->device, desc->subvendor,
             desc->subdevice, desc->bus, desc->dev, desc->fn, desc->msi ? "MSI" : "INTx", mk_cpu_count());
    mk_trace_pin("GPU start: BAR0 0x%llx+%lluM BAR1 0x%llx+%lluM BAR3 0x%llx+%lluM",
             (unsigned long long)desc->bar[0].phys, (unsigned long long)(desc->bar[0].size >> 20),
             (unsigned long long)desc->bar[1].phys, (unsigned long long)(desc->bar[1].size >> 20),
             (unsigned long long)desc->bar[2].phys, (unsigned long long)(desc->bar[2].size >> 20));

    /* nvc_sync=2: write the record at every trace line from here on (slow; normally only after rm_init_adapter) */
    if (mk_boot_arg("nvc_sync", 1) == 2) mk_trace_sync(1);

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
    nv->primary_vga = NV_TRUE;
    nv->console_device = NV_TRUE;
    nv->cpu_numa_node_id = -1;
    nv->dma_mask = ~0ULL;
    mk_memcpy(nv->cached_gpu_info.vbios_version, "??.??.??.??.??", 15);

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

    note_watchdog();
    mk_console("nvclean: starting the NVIDIA card (GSP firmware): the screen stands still meanwhile, at most %u s",
               (unsigned)mk_start_limit_s());
    /* Nothing draws through BAR1 from here until the new surface is lit and the console points at it, or BAR1 is back
     * in physical mode. RM asks for a quiet console only around its own call (os_disable_console_access), but after it
     * BAR1 offset 0 is video memory 0x10000, not the 0 the card shows. */
    if (mk_screen_hold()) {
        mk_trace_pin_error("the framebuffer is open already, so WindowServer may be drawing: the card is left alone");
        mk_console("nvclean: the display was opened before the card could start; keeping the boot screen");
        goto fail;
    }
    held = 1;
    guard_arm(desc);
    nvc_check_before_start(d);
    adapter_entered = 1;
    /* the references nv_start_device holds around it; with power management off they count nothing */
    if (rm_ref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_COARSE) != NV_OK || rm_ref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_FINE) != NV_OK)
        mk_trace_pin_error("rm_ref_dynamic_power failed");
    mk_stack_mark();
    if (!timed("GPU init with GSP (rm_init_adapter)", rm_init_adapter, nv)) goto fail;
    mk_trace_pin("stack: GPU init left at least %u bytes never used", mk_stack_low());
    rm_unref_dynamic_power(NULL, nv, NV_DYNAMIC_PM_FINE);
    d->started = 1;
    nv->flags |= NV_FLAG_INITIALIZED;
    nvc_check_adapter_done(d);
    /* from here to the end of the display start every trace line is written to the record before going on */
    if (mk_boot_arg("nvc_sync", 1)) mk_trace_sync(1);
    /* The UUID: RM first asks the card's PBI mailbox (config 0xb4: command 0xb8, mutex 0xc4), polling up to 100 ms;
     * on GSP Turing it times out and RM takes the UUID GSP reported. NVIDIA's Linux driver makes the same call. */
    nvc_stage("GPU UUID");
    rm_get_gpu_uuid_raw(NULL, nv);
    nvc_check_after_start(d);
    if (mk_boot_arg("nvc_gsponly", 0) || nvc_start_late()) {
        back_to_boot_screen(d, 0);
        if (nvc_start_late()) { mk_trace_pin_error("GPU start: came back after the time limit: not used"); return -1; }
    }
    mk_log("GPU up: gpu id 0x%x, %llu ms since start of nvc_gpu_start", nv->gpu_id,
           (unsigned long long)((mk_now_ns() - t0) / 1000000));
    return 0;

fail:
    nvc_gpu_stop();
    if (adapter_entered) mk_trace_pin("stack: GPU init and its undoing left at least %u bytes never used", mk_stack_low());
    if (adapter_entered) restore_bar1(desc);
    if (adapter_entered && !nvc_start_late()) clear_screen();
    if (held) {
        nvc_start_done();
        mk_screen_release();
        mk_console("nvclean: the NVIDIA card did not start; keeping the boot screen");
    }
    return -1;
}

/* Nothing of ours calls into RM for this GPU any more: no interrupt (one being handled is waited for), no work item.
 * Linux does both between rm_disable_adapter and rm_shutdown_adapter (nv_shutdown_adapter). */
static void quiet(nvc_dev *d)
{
    struct os_work_queue *q = d->queue;
    mk_mutex_lock(irq_lock);
    irq_on = 0;
    mk_mutex_unlock(irq_lock);
    d->nv.queue = d->queue = NULL;
    if (q) nvc_work_queue_destroy(q);       /* runs what is queued first */
}

/* The once-a-second timer arms itself again: the first wait lets a callback finish, the second takes back what it armed. */
static void rc_timer_end(nvc_dev *d)
{
    nv_stop_rc_timer(&d->nv);
    if (!d->rc_timer) return;
    mk_timer_cancel_wait(d->rc_timer);
    mk_timer_cancel_wait(d->rc_timer);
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
    quiet(d);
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
    os_flush_work_queue(nvc_global_queue, NV_TRUE);     /* where items went after quiet() */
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

