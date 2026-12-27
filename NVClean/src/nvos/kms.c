/*
 * kms.c: the OS layer under NVIDIA's modesetting core (nvidia-modeset-os-interface.h), and the display bring-up
 * through its kernel API (KAPI, nvkms-kapi.h), the interface NVIDIA's own DRM driver uses.
 *
 * nvkms is single-threaded: every entry into it (ioctls, timers, event delivery) holds kms_lock, as nvkms_lock on
 * Linux. Timers and event callbacks run on threads.
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "nv-gpu-info.h"
#include "nvidia-modeset-os-interface.h"
#include "nvkms.h"
#include "nvkms-api.h"
#include "nvkms-kapi.h"
#include "nvUnixVersion.h"

NvU32 nvc_enumerate_gpus(nv_gpu_info_t *info);
int nvc_open_gpu(NvU32 gpu_id);
void nvc_rmapi_op(void *ops);

static mk_mutex *kms_lock;
static int kms_loaded;

/* ---- options (NVIDIA's module parameter defaults) ----------------------------------------------------------- */
NvBool nvkms_test_fail_alloc_core_channel(enum NvKmsFailAllocCoreChannelMethod m) { return NV_FALSE; }
enum NvKmsFrlRateForce nvkms_force_frl_rate(void) { return NVKMS_FRL_RATE_FORCE_NONE; }
NvBool nvkms_conceal_vrr_caps(void) { return NV_FALSE; }
NvBool nvkms_enhanced_pcon_support(void) { return NV_FALSE; }
NvBool nvkms_output_rounding_fix(void) { return NV_TRUE; }
NvBool nvkms_disable_hdmi_frl(void) { return NV_FALSE; }
NvBool nvkms_disable_vrr_memclk_switch(void) { return NV_FALSE; }
NvBool nvkms_hdmi_deepcolor(void) { return NV_TRUE; }
NvU32 nvkms_max_output_color_bpc(void) { return 10; }
NvBool nvkms_opportunistic_display_sync(void) { return NV_TRUE; }
enum NvKmsDebugForceColorSpace nvkms_debug_force_color_space(void) { return NVKMS_DEBUG_FORCE_COLOR_SPACE_NONE; }
NvBool nvkms_enable_overlay_layers(void) { return NV_TRUE; }
NvBool nvkms_opportunistic_flip_sync(void) { return NV_TRUE; }
NvBool nvkms_debug_logging(void) { return mk_boot_arg("nvc_kmsdbg", 0) ? NV_TRUE : NV_FALSE; }
void nvkms_extcon_report_hdmi(NvBool s) {}
void nvkms_extcon_report_hdmi_audio(NvBool s) {}
NvBool nvkms_allow_write_combining(void) { return NV_TRUE; }
NvBool nvkms_kernel_supports_syncpts(void) { return NV_FALSE; }
NvBool nvkms_syncpt_op(enum NvKmsSyncPtOp op, NvKmsSyncPtOpParams *p) { return NV_FALSE; }
NvBool nvkms_fd_is_nvidia_chardev(int fd) { return NV_FALSE; }
void *nvkms_get_per_open_data(int fd) { return NULL; }

/* ---- basics ------------------------------------------------------------------------------------------------ */
void nvkms_call_rm(void *ops) { nvc_rmapi_op(ops); }
void *nvkms_alloc(size_t size, NvBool zero) { return mk_alloc(size ? size : 1); }  /* always zeroed */
void nvkms_free(void *p, size_t size) { if (p) mk_free(p, size ? size : 1); }
void *nvkms_memset(void *p, NvU8 c, size_t n) { return mk_memset(p, c, n); }
void *nvkms_memcpy(void *d, const void *s, size_t n) { return mk_memcpy(d, s, n); }
void *nvkms_memmove(void *d, const void *s, size_t n) { return mk_memmove(d, s, n); }
int nvkms_memcmp(const void *a, const void *b, size_t n) { return mk_memcmp(a, b, n); }
size_t nvkms_strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int nvkms_strcmp(const char *a, const char *b) { return os_string_compare(a, b); }
void nvkms_usleep(NvU64 us) { mk_delay_us(us); }
NvU64 nvkms_get_usec(void) { mk_stack_probe("kms time"); return mk_now_ns() / 1000; }
void nvkms_yield(void) { mk_yield(); }
void nvkms_dump_stack(void) { mk_backtrace(); }
/* kernel clients only: "user" addresses are kernel addresses */
int nvkms_copyin(void *k, NvU64 u, size_t n) { mk_memcpy(k, (const void *)(NvUPtr)u, n); return 0; }
int nvkms_copyout(NvU64 u, const void *k, size_t n) { mk_memcpy((void *)(NvUPtr)u, k, n); return 0; }
int nvkms_vsnprintf(char *s, size_t n, const char *f, va_list ap) { return mk_vsnprintf(s, n, f, ap); }
int nvkms_snprintf(char *s, size_t n, const char *f, ...)
{
    va_list ap; int r;
    va_start(ap, f); r = mk_vsnprintf(s, n, f, ap); va_end(ap);
    return r;
}
void nvkms_log(const int level, const char *gpuPrefix, const char *msg)
{
    static const char *lv[] = { "info", "warning", "error" };
    if (level == NVKMS_LOG_LEVEL_INFO && !nvkms_debug_logging()) return;
    if (level != NVKMS_LOG_LEVEL_INFO) mk_trace_error("nvkms: %s%s", gpuPrefix ? gpuPrefix : "", msg);
    mk_log("nvkms %s: %s%s", lv[level >= 0 && level <= 2 ? level : 2], gpuPrefix ? gpuPrefix : "", msg);
}

/* ---- reference-counted pointers --------------------------------------------------------------------------- */
struct nvkms_ref_ptr { void *ptr; volatile NvS32 refs; };
struct nvkms_ref_ptr *nvkms_alloc_ref_ptr(void *ptr)
{
    struct nvkms_ref_ptr *r = mk_alloc(sizeof(*r));
    if (r) { r->ptr = ptr; r->refs = 1; }
    return r;
}
void nvkms_inc_ref(struct nvkms_ref_ptr *r) { __atomic_add_fetch(&r->refs, 1, __ATOMIC_ACQ_REL); }
void *nvkms_dec_ref(struct nvkms_ref_ptr *r)
{
    void *p = r->ptr;
    if (__atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL) == 0) mk_free(r, sizeof(*r));
    return p;
}
void nvkms_free_ref_ptr(struct nvkms_ref_ptr *r) { if (r) { r->ptr = NULL; nvkms_dec_ref(r); } }

/* ---- semaphores (binary, as Linux's nvkms_sema) ------------------------------------------------------------- */
nvkms_sema_handle_t *nvkms_sema_alloc(void) { return (nvkms_sema_handle_t *)mk_mutex_alloc(); }
void nvkms_sema_free(nvkms_sema_handle_t *s) { if (s) mk_mutex_free((mk_mutex *)s); }
void nvkms_sema_down(nvkms_sema_handle_t *s) { mk_mutex_lock((mk_mutex *)s); }
void nvkms_sema_up(nvkms_sema_handle_t *s) { mk_mutex_unlock((mk_mutex *)s); }

/* ---- timers ------------------------------------------------------------------------------------------------ */
/* The callback takes kms_lock. nvkms frees timers with kms_lock held, so a free never waits for a callback: one that
 * already fired finds the cancel mark under the lock and frees itself. */
struct nvkms_timer_t {
    mk_timer *t;
    nvkms_timer_proc_t *proc;
    void *data; NvU32 data32;
    struct nvkms_ref_ptr *ref;
    int cancelled;
};

static void timer_free(struct nvkms_timer_t *t)
{
    if (t->ref) nvkms_dec_ref(t->ref);
    mk_timer_free(t->t);
    mk_free(t, sizeof(*t));
}

static void timer_fire(void *arg)
{
    struct nvkms_timer_t *t = arg;
    int free_it;
    mk_mutex_lock(kms_lock);
    if (!t->cancelled) {
        void *data = t->data;
        if (t->ref) data = t->ref->ptr;     /* NULL once the object is gone */
        if (!t->ref || data) t->proc(data, t->data32);
    }
    /* Decided under the lock: a timer with a handle is freed by nvkms_free_timer, unless that already happened
     * (cancelled); timers made with a ref pointer have no handle and are freed here. */
    free_it = t->ref || t->cancelled;
    if (!free_it) t->cancelled = -1;        /* ran: nvkms_free_timer frees it */
    mk_mutex_unlock(kms_lock);
    if (free_it) timer_free(t);
}

static struct nvkms_timer_t *timer_new(nvkms_timer_proc_t *proc, void *data, NvU32 d32, struct nvkms_ref_ptr *ref, NvU64 us)
{
    struct nvkms_timer_t *t = mk_alloc(sizeof(*t));
    if (!t) return NULL;
    t->proc = proc; t->data = data; t->data32 = d32; t->ref = ref;
    t->t = mk_timer_alloc(timer_fire, t);
    if (!t->t) { mk_free(t, sizeof(*t)); return NULL; }
    if (ref) nvkms_inc_ref(ref);
    mk_timer_arm(t->t, us);
    return t;
}

nvkms_timer_handle_t *nvkms_alloc_timer(nvkms_timer_proc_t *proc, void *data, NvU32 d32, NvU64 us)
{
    return timer_new(proc, data, d32, NULL, us);
}
NvBool nvkms_alloc_timer_with_ref_ptr(nvkms_timer_proc_t *proc, struct nvkms_ref_ptr *ref, NvU32 d32, NvU64 us)
{
    return timer_new(proc, NULL, d32, ref, us) ? NV_TRUE : NV_FALSE;
}
void nvkms_free_timer(nvkms_timer_handle_t *t)
{
    if (!t) return;
    if (t->cancelled == -1) { timer_free(t); return; }     /* already ran */
    if (mk_timer_cancel(t->t)) { timer_free(t); return; }  /* never ran */
    t->cancelled = 1;                                       /* running, waiting for kms_lock: it frees itself */
}

/* ---- clients ----------------------------------------------------------------------------------------------- */
struct nvkms_per_open { void *data; struct NvKmsKapiDevice *device; mk_timer *event; };

static void event_fire(void *arg)
{
    struct nvkms_per_open *p = arg;
    nvKmsKapiHandleEventQueueChange(p->device);     /* takes kms_lock itself, through ioctls */
}

struct nvkms_per_open *nvkms_open_from_kapi(struct NvKmsKapiDevice *device)
{
    struct nvkms_per_open *p = mk_alloc(sizeof(*p));
    if (!p) return NULL;
    p->device = device;
    p->event = mk_timer_alloc(event_fire, p);
    mk_mutex_lock(kms_lock);
    p->data = nvKmsOpen(0, NVKMS_CLIENT_KERNEL_SPACE, p);
    mk_mutex_unlock(kms_lock);
    if (!p->data) { if (p->event) mk_timer_free(p->event); mk_free(p, sizeof(*p)); return NULL; }
    return p;
}
void nvkms_close_from_kapi(struct nvkms_per_open *p)
{
    if (!p) return;
    mk_mutex_lock(kms_lock);
    nvKmsClose(p->data);
    mk_mutex_unlock(kms_lock);
    if (p->event) { mk_timer_cancel_wait(p->event); mk_timer_free(p->event); }  /* event_fire uses p; no lock held here */
    mk_free(p, sizeof(*p));
}
static const char *ioctl_name(NvU32 cmd)
{
    switch (cmd) {
    case NVKMS_IOCTL_ALLOC_DEVICE: return "alloc device";
    case NVKMS_IOCTL_FREE_DEVICE: return "free device";
    case NVKMS_IOCTL_QUERY_DISP: return "query disp";
    case NVKMS_IOCTL_QUERY_CONNECTOR_STATIC_DATA: return "connector, static";
    case NVKMS_IOCTL_QUERY_CONNECTOR_DYNAMIC_DATA: return "connector, dynamic";
    case NVKMS_IOCTL_QUERY_DPY_STATIC_DATA: return "monitor, static";
    case NVKMS_IOCTL_QUERY_DPY_DYNAMIC_DATA: return "monitor, dynamic";
    case NVKMS_IOCTL_VALIDATE_MODE_INDEX: return "validate mode index";
    case NVKMS_IOCTL_VALIDATE_MODE: return "validate mode";
    case NVKMS_IOCTL_SET_MODE: return "SET MODE";
    case NVKMS_IOCTL_FLIP: return "flip";
    case NVKMS_IOCTL_REGISTER_SURFACE: return "register surface";
    case NVKMS_IOCTL_UNREGISTER_SURFACE: return "unregister surface";
    case NVKMS_IOCTL_GRAB_OWNERSHIP: return "grab ownership";
    case NVKMS_IOCTL_RELEASE_OWNERSHIP: return "release ownership, restore console";
    default: return "other";
    }
}

NvBool nvkms_ioctl_from_kapi(struct nvkms_per_open *p, NvU32 cmd, void *params, const size_t size)
{
    NvBool r;
    /* before the call, so that the synchronous record names the call the machine was in (numbers: nvkms-api.h) */
    if (cmd == NVKMS_IOCTL_GET_NEXT_EVENT) mk_trace("nvkms: next event");
    else mk_trace_all("nvkms ioctl %u (%s)", cmd, ioctl_name(cmd));
    mk_mutex_lock(kms_lock);
    r = nvKmsIoctl(p->data, cmd, (NvU64)(NvUPtr)params, size);
    mk_mutex_unlock(kms_lock);
    if (cmd != NVKMS_IOCTL_GET_NEXT_EVENT) mk_trace_all("nvkms ioctl %u (%s) -> %s", cmd, ioctl_name(cmd), r ? "ok" : "FAILED");
    return r;
}
NvBool nvkms_ioctl_from_kapi_try_pmlock(struct nvkms_per_open *p, NvU32 cmd, void *params, const size_t size)
{
    return nvkms_ioctl_from_kapi(p, cmd, params, size);
}
void nvkms_event_queue_changed(nvkms_per_open_handle_t *p, NvBool available)
{
    if (available && p && p->event) mk_timer_arm(p->event, 0);
}

/* ---- the GPU, through gpu.c ------------------------------------------------------------------------------- */
NvBool nvkms_open_gpu(NvU32 gpu_id, NvBool reset_aware) { return nvc_open_gpu(gpu_id) ? NV_TRUE : NV_FALSE; }
void nvkms_close_gpu(NvU32 gpu_id, NvBool reset_aware) {}
NvU32 nvkms_enumerate_gpus(nv_gpu_info_t *info) { return nvc_enumerate_gpus(info); }
struct nvkms_backlight_device *nvkms_register_backlight(NvU32 g, NvU32 d, void *p, NvU32 b) { return NULL; }
void nvkms_unregister_backlight(struct nvkms_backlight_device *b) {}

/* ============================================================================================================ */
/* Display bring-up                                                                                             */
/* ============================================================================================================ */
static struct NvKmsKapiFunctionsTable kapi = { .versionString = NV_VERSION_STRING };
static struct NvKmsKapiDevice *kdev;
static struct NvKmsKapiMemory *kmem;
static struct NvKmsKapiSurface *ksurf;
static struct NvKmsKapiSurface *ksurf2;             /* nvc_pipeflip: in the same memory, surf2_off further */
static NvU64 surf2_off;
static struct NvKmsKapiRequestedModeSetConfig *flip_req;
static NvU32 flip_head;
static void *kmem_va;
static NvU32 khead;
static NvKmsKapiDisplay kdisplay;
static struct NvKmsKapiGpuInfo kgpu;
static int kgpus;

static void gpu_cb(const struct NvKmsKapiGpuInfo *info) { if (!kgpus++) kgpu = *info; }
/* flips asked for and flips that have happened; NVKMS reports each at the blank (kapi.getFlipPendingStatus is declared, but
 * this release never fills it in) */
static volatile NvU32 flips_asked, flips_done;
/* tests: nvc_flip_late=N: every Nth flip is reported 300 ms late, nvc_flip_lost=N: every Nth never */
static NvU32 flips_made;
static NvU64 flip_held;
static void flip_test(void)
{
    NvU32 late = (NvU32)mk_boot_arg("nvc_flip_late", 0), lost = (NvU32)mk_boot_arg("nvc_flip_lost", 0);
    flips_made++;
    flip_held = lost && !(flips_made % lost) ? ~0ULL : late && !(flips_made % late) ? mk_now_ns() + 300000000ULL : 0;
}
static void event_cb(const struct NvKmsKapiEvent *e)
{
    if (e->type != NVKMS_EVENT_TYPE_FLIP_OCCURRED) mk_log("nvkms event %d", (int)e->type);
    else if (e->u.flipOccurred.head == flip_head && e->u.flipOccurred.layer == NVKMS_KAPI_LAYER_PRIMARY_IDX &&
             flips_done != flips_asked)
        __sync_fetch_and_add(&flips_done, 1);
}

static int kms_start(void)
{
    NvBool ok;
    if (kms_loaded) return 1;
    if (!kms_lock) kms_lock = mk_mutex_alloc();
    if (!kms_lock) return 0;
    mk_mutex_lock(kms_lock);
    ok = nvKmsModuleLoad();
    mk_mutex_unlock(kms_lock);
    if (!ok) { mk_log("nvKmsModuleLoad failed"); return 0; }
    if (!nvKmsKapiGetFunctionsTableInternal(&kapi)) { mk_log("KAPI version mismatch (%s)", kapi.versionString); return 0; }
    kms_loaded = 1;
    return 1;
}

/* Where the new surface is while it is mapped, for the panic handler (src/kext/panic.cpp): it may be what the monitor
 * shows. va last when set, first when cleared. */
static struct { void *volatile va; NvU32 pitch, width, height; } panic_surf;

void *nvc_panic_surface(NvU32 *pitch, NvU32 *width, NvU32 *height)
{
    *pitch = panic_surf.pitch; *width = panic_surf.width; *height = panic_surf.height;
    return panic_surf.va;
}

static int is_1080p60(const struct NvKmsKapiDisplayModeTimings *t)
{
    return t->hVisible == 1920 && t->vVisible == 1080 && !t->flags.interlaced && !t->flags.doubleScan &&
           t->refreshRate >= 59900 && t->refreshRate <= 60100;
}

/* CTA-861 format 16: 1920x1080 at 60 Hz, 148.5 MHz */
static void cta_1080p60(struct NvKmsKapiDisplayMode *m)
{
    struct NvKmsKapiDisplayModeTimings *t = &m->timings;
    mk_memset(m, 0, sizeof(*m));
    t->refreshRate = 60000; t->pixelClockHz = 148500000;
    t->hVisible = 1920; t->hSyncStart = 2008; t->hSyncEnd = 2052; t->hTotal = 2200;
    t->vVisible = 1080; t->vSyncStart = 1084; t->vSyncEnd = 1089; t->vTotal = 1125;
    t->flags.hSyncPos = t->flags.vSyncPos = 1;
}

static NvU64 ms_since(NvU64 t0) { return (mk_now_ns() - t0) / 1000000; }

/* Into the record's pinned section as well as the log: the record is what is left after a reset. */
#define DLOG(...) do { mk_log(__VA_ARGS__); mk_trace_pin(__VA_ARGS__); } while (0)
#define DFAIL(...) do { mk_log(__VA_ARGS__); mk_trace_pin_error(__VA_ARGS__); } while (0)
/* A step: written to the record before it begins. After the start's time limit nothing new begins. */
#define STEP(name) do { \
        nvc_stage("display: " name); \
        if (nvc_start_late()) { DFAIL("display: the time limit passed before: " name); goto done; } \
        if (nvc_steps_stage(name)) { DFAIL("display: stopped by nvc_stop before: " name); goto done; } \
    } while (0)

/* nvc_mock=1 (mock.c): a display start without the modesetting core. A surface in BAR1 (physical mode there: no page
 * tables), the boot mode, the test writes and the clear as below, then the caller's real hand-over. The mock device
 * has no display engine: the harness shows the surface from the line logged here. The numbering began in the GPU
 * start (mock_gpu_start), so nvc_stop=N counts across both. */
static void *mock_va;
static NvU64 mock_second, mock_flip_at;            /* nvc_pipeflip on the mock card: a flip "happens" 16 ms after it was asked for */

int nvc_mock_display_start(nvc_display *out)
{
    nvc_dev *d = nvc_the_dev;
    mk_screen sc;
    NvU64 bar1, bsize, off, size, t0 = mk_now_ns();
    NvU32 pitch, w, h;
    int rc = -1;

    mk_memset(out, 0, sizeof(*out));
    mk_stack_mark();
    if (!d) goto done;
    /* the drive flushes with each write, as nvc_steps_begin has it in a real display start */
    mk_trace_sync(nvc_sync_lines(), nvc_sync_lines() != MK_SYNC_NONE);
    if (!d->bar1_ok && mk_boot_arg("nvc_bar1check", 1)) {
        if (nvc_mock_injected("bar1test")) DFAIL("display: not started: injected failure at stage bar1test");
        else DFAIL("display: not started: CPU writes to video memory through BAR1 did not read back");
        goto done;
    }
    STEP("mock: surface in BAR1");
    bar1 = d->desc.bar[1].phys; bsize = d->desc.bar[1].size;
    if (!mk_boot_screen(&sc) || sc.base < bar1 || sc.base >= bar1 + bsize || !sc.width || !sc.height) {
        DFAIL("display: mock: no boot screen in BAR1 to take the mode from"); goto done;
    }
    w = sc.width; h = sc.height;
    pitch = (w * 4 + 255) & ~255u;
    size = ((NvU64)pitch * h + 0xffff) & ~0xffffULL;
    mock_second = mk_boot_arg("nvc_pipeflip", 0) == 1 ? size : 0;
    size += mock_second;
    off = mk_boot_arg("nvc_mock_surface", 0);
    if (off == 1) off = 0;      /* over the boot screen: a mock that only knows the firmware's place shows it too */
    else if (!off) off = (sc.base - bar1 + (NvU64)sc.pitch * sc.height + 0xffff) & ~0xffffULL;
    if (nvc_mock_at("surface")) { DFAIL("display: mock: injected failure at stage surface"); goto done; }
    if (off + size > bsize) {
        DFAIL("display: mock: surface at BAR1+0x%llx (%llu bytes) not usable in a BAR1 of %llu bytes",
              (unsigned long long)off, (unsigned long long)size, (unsigned long long)bsize);
        goto done;
    }
    mock_va = mk_map_phys(bar1 + off, size, MK_CACHE_WC);
    if (!mock_va) { DFAIL("display: mock: mapping the surface failed"); goto done; }
    out->phys = bar1 + off;

    /* nvc_mock_lines=N: as many trace lines as the modesetting core's RM calls make on a card (1900), and no calls */
    if (mk_boot_arg("nvc_mock_lines", 0)) {
        NvU32 k, n = (NvU32)mk_boot_arg("nvc_mock_lines", 0);
        NvU64 t = mk_now_ns();
        STEP("mock: trace lines");
        for (k = 0; k < n && k < 100000; k++) mk_trace_all("mock: line %u of %u, as long as an RM call's", k + 1, n);
        DLOG("display: mock: %u trace lines in %llu ms", k, (unsigned long long)ms_since(t));
    }

    STEP("mock: test writes to the surface");
    {
        volatile NvU32 *p = mock_va;
        NvU64 n = size / 4, k, bad = 0;
        NvU64 probe[4] = { 0, n / 3, (2 * n) / 3, n - 1 };
        for (k = 0; k < 4; k++) p[probe[k]] = 0x5a000000u | (NvU32)k;
        __asm__ volatile("sfence" ::: "memory");
        for (k = 0; k < 4; k++) if (p[probe[k]] != (0x5a000000u | (NvU32)k)) bad++;
        if (nvc_mock_at("pattern")) { DFAIL("display: mock: injected failure at stage pattern"); goto done; }
        if (bad) {
            DFAIL("display: surface at 0x%llx: %llu of 4 test writes did not land: not using it",
                  (unsigned long long)out->phys, (unsigned long long)bad);
            goto done;
        }
        DLOG("display: 4 of 4 test writes read back");
        STEP("mock: clearing the surface");
        mk_memset(mock_va, 0, size);
        __asm__ volatile("sfence" ::: "memory");
        panic_surf.pitch = pitch; panic_surf.width = w; panic_surf.height = h;
        panic_surf.va = mock_va;
        mk_picture_on(mock_va, pitch, w, h, NULL);
    }

    STEP("mock: mode set");
    if (nvc_mock_at("modeset")) { DFAIL("display: mock: injected failure at stage modeset"); goto done; }
    out->mode.width = w; out->mode.height = h; out->mode.refresh_mhz = 60000;
    out->mode.h_active = (NvU16)w; out->mode.h_sync_start = (NvU16)(w + 48);
    out->mode.h_sync_end = (NvU16)(w + 80); out->mode.h_total = (NvU16)(w + 160);
    out->mode.v_active = (NvU16)h; out->mode.v_sync_start = (NvU16)(h + 3);
    out->mode.v_sync_end = (NvU16)(h + 8); out->mode.v_total = (NvU16)(h + 45);
    out->mode.pclk_khz = (NvU32)((NvU64)out->mode.h_total * out->mode.v_total * 60 / 1000);
    out->va = mock_va;
    out->pitch = pitch;
    out->size = size;
    DLOG("display: mock surface at BAR1 offset 0x%llx, %llu bytes, pitch %u, %ux%u", (unsigned long long)off,
         (unsigned long long)size, pitch, w, h);
    DLOG("display: lit %ux%u (mock: no display engine), surface 0x%llx pitch %u (%llu ms)", w, h,
         (unsigned long long)out->phys, pitch, (unsigned long long)ms_since(t0));
    rc = 0;

done:
    nvc_steps_end();
    if (!rc && !nvc_start_done()) { DFAIL("display: lit after the time limit: undone"); rc = -1; }
    if (rc) {
        nvc_stage("display: undoing the display start");
        nvc_display_stop();
        nvc_display_failed();
    }
    return rc;
}

int nvc_display_start(nvc_display *out)
{
    struct NvKmsKapiAllocateDeviceParams ap;
    struct NvKmsKapiDeviceResourcesInfo *res = NULL;
    struct NvKmsKapiDynamicDisplayParams *dyn = NULL;
    struct NvKmsKapiStaticDisplayInfo st;
    struct NvKmsKapiConnectorInfo conn;
    struct NvKmsKapiDisplayMode mode, best;
    struct NvKmsKapiAllocateMemoryParams mp;
    struct NvKmsKapiCreateSurfaceParams sp;
    struct NvKmsKapiRequestedModeSetConfig *req = NULL;
    struct NvKmsKapiModeSetReplyConfig *reply = NULL;
    NvKmsKapiDisplay displays[16];
    NvU32 ndisp = 16, i, pitch, align;
    NvU64 size, total, t0 = mk_now_ns();
    NvU8 compressible = 0;                  /* in: no compression wanted; out: what RM gave. Never NULL. */
    int found = 0, rc = -1, want60 = mk_boot_arg("nvc_60hz", 0) != 0;

    if (nvc_mock()) return nvc_mock_display_start(out);
    mk_memset(out, 0, sizeof(*out));
    mk_stack_mark();
    nvc_steps_begin();
    if (nvc_the_dev && !nvc_the_dev->bar1_ok && mk_boot_arg("nvc_bar1check", 1)) {
        DFAIL("display: not started: CPU writes to video memory through BAR1 did not read back");
        goto done;
    }
    /* Each step is a breadcrumb (a record write that the drive has flushed); every RM call the modesetting core makes
     * is traced in check.c. */
    STEP("modesetting core (nvKmsModuleLoad)");
    if (!kms_start()) goto done;
    STEP("enumerate GPUs");
    kgpus = 0;
    kapi.enumerateGpus(gpu_cb);
    if (!kgpus) { DFAIL("display: nvkms sees no GPU"); goto done; }

    mk_memset(&ap, 0, sizeof(ap));
    ap.gpuId = kgpu.gpuInfo.gpu_id;
    ap.migDevice = kgpu.migDevice;
    ap.eventCallback = event_cb;
    STEP("allocate device (RM objects, display core channel)");
    kdev = kapi.allocateDevice(&ap);
    if (!kdev) { DFAIL("display: allocateDevice failed"); goto done; }
    STEP("grab ownership");
    if (!kapi.grabOwnership(kdev)) { DFAIL("display: grabOwnership failed"); goto done; }
    STEP("resources");

    res = mk_alloc(sizeof(*res));
    dyn = mk_alloc(sizeof(*dyn));
    req = mk_alloc(sizeof(*req));
    reply = mk_alloc(sizeof(*reply));
    if (!res || !dyn || !req || !reply) goto done;
    if (!kapi.getDeviceResourcesInfo(kdev, res)) { DFAIL("display: getDeviceResourcesInfo failed"); goto done; }
    DLOG("display: %u heads, %u connectors, pitch alignment %u, vidmem %u", res->numHeads, res->numConnectors,
           res->caps.pitchAlignment, res->caps.hasVideoMemory);

    /* the first connected display, its EDID and its preferred mode */
    STEP("reading the monitor (EDID)");
    if (!kapi.getDisplays(kdev, &ndisp, displays)) { DFAIL("display: getDisplays failed"); goto done; }
    for (i = 0; i < ndisp && !found; i++) {
        mk_memset(dyn, 0, sizeof(*dyn));
        dyn->handle = displays[i];
        if (!kapi.getDynamicDisplayInfo(kdev, dyn) || !dyn->connected) continue;
        mk_memset(&st, 0, sizeof(st));
        if (!kapi.getStaticDisplayInfo(kdev, displays[i], &st) || !st.headMask) continue;
        kdisplay = displays[i];
        khead = (NvU32)__builtin_ctz(st.headMask);
        found = 1;
    }
    if (!found) { DFAIL("display: no connected monitor among %u displays", ndisp); goto done; }
    out->edid_len = dyn->edid.bufferSize < sizeof(out->edid) ? dyn->edid.bufferSize : sizeof(out->edid);
    mk_memcpy(out->edid, dyn->edid.buffer, out->edid_len);
    DLOG("display: monitor 0x%x on head %u, EDID %u bytes", kdisplay, khead, dyn->edid.bufferSize);

    found = 0;
    for (i = 0; ; i++) {
        NvBool valid = NV_FALSE, preferred = NV_FALSE;
        int r = kapi.getDisplayMode(kdev, kdisplay, i, &mode, &valid, &preferred);
        if (r <= 0) break;
        if (!valid) continue;
        if (want60 && is_1080p60(&mode.timings)) { best = mode; found = 3; break; }
        if (found == 2) continue;                       /* only looking for 60 Hz now */
        if (preferred) { best = mode; found = 2; if (want60) continue; break; }
        if (!found || (NvU64)mode.timings.hVisible * mode.timings.vVisible > (NvU64)best.timings.hVisible * best.timings.vVisible) {
            best = mode; found = 1;
        }
    }
    if (want60 && found != 3) {
        /* the monitor does not list it: the standard timing, if the modesetting core accepts it for this monitor */
        cta_1080p60(&mode);
        if (kapi.validateDisplayMode(kdev, kdisplay, &mode)) { best = mode; found = 3; }
        else DFAIL("display: nvc_60hz=1, but 1920x1080 at 60 Hz is not valid for this monitor: not used");
    }
    if (!found) { DFAIL("display: no valid mode"); goto done; }
    mk_memset(&conn, 0, sizeof(conn));
    conn.type = NVKMS_CONNECTOR_TYPE_UNKNOWN;
    if (!kapi.getConnectorInfo(kdev, st.connectorHandle, &conn)) conn.type = NVKMS_CONNECTOR_TYPE_UNKNOWN;
    DLOG("display: %s mode %ux%u, %u.%03u Hz, %u kHz pixel clock, connector %s%s",
         found == 3 ? "1080p60 (nvc_60hz)" : found == 2 ? "preferred" : "largest",
         best.timings.hVisible, best.timings.vVisible, best.timings.refreshRate / 1000, best.timings.refreshRate % 1000,
         best.timings.pixelClockHz / 1000, NvKmsConnectorTypeString(conn.type),
         conn.type == NVKMS_CONNECTOR_TYPE_HDMI && best.timings.pixelClockHz > 340000000 ?
         ", above 340 MHz: needs HDMI 2.0 scrambling" : "");

    /* the surface: X8R8G8B8, pitch layout, in video memory */
    STEP("surface in video memory");
    align = res->caps.pitchAlignment ? res->caps.pitchAlignment : 256;
    pitch = (best.timings.hVisible * 4 + align - 1) / align * align;
    size = ((NvU64)pitch * best.timings.vVisible + 0xffff) & ~0xffffULL;
    /* nvc_pipeflip: a second surface behind the first, for pictures made while the other is shown */
    total = mk_desktop_offered() && mk_boot_arg("nvc_pipeflip", 1) == 1 ? 2 * size : size;
    mk_memset(&mp, 0, sizeof(mp));
    mp.layout = NvKmsSurfaceMemoryLayoutPitch;
    mp.type = NVKMS_KAPI_ALLOCATION_TYPE_SCANOUT;
    mp.size = total;
    mp.useVideoMemory = NV_TRUE;
    mp.noDisplayCaching = NV_TRUE;          /* the CPU draws into it while it is shown */
    mp.compressible = &compressible;        /* written without a check (nvKmsKapiAllocateVideoMemory) */
    kmem = kapi.allocateMemory(kdev, &mp);
    if (!kmem) { DFAIL("display: allocateMemory (%llu bytes) failed", (unsigned long long)total); goto done; }
    DLOG("display: surface memory allocated: %llu bytes, pitch %u, compressible %u", (unsigned long long)total, pitch,
         compressible);
    STEP("mapping the surface");
    if (!kapi.mapMemory(kdev, kmem, NVKMS_KAPI_MAPPING_TYPE_KERNEL, &kmem_va) || !kmem_va) {
        DFAIL("display: mapping the surface failed"); goto done;
    }
    out->phys = mk_mapped_phys(kmem_va);
    DLOG("display: surface mapped at %p, physical 0x%llx", kmem_va, (unsigned long long)out->phys);
    if (!out->phys) { DFAIL("display: the surface's mapping is not a BAR1 range we know"); goto done; }

    STEP("test writes to the surface");
    /* The CPU's writes must land and be what the head reads: write a pattern through the mapping, read it back
     * (on another PC, writes far into a large BAR1 were lost). Then clear to black. */
    {
        volatile NvU32 *p = kmem_va;
        NvU64 n = total / 4, k, bad = 0;
        NvU64 probe[4] = { 0, n / 3, (2 * n) / 3, n - 1 };
        for (k = 0; k < 4; k++) p[probe[k]] = 0x5a000000u | (NvU32)k;
        __asm__ volatile("sfence" ::: "memory");
        for (k = 0; k < 4; k++) if (p[probe[k]] != (0x5a000000u | (NvU32)k)) bad++;
        if (bad) {
            DFAIL("display: surface at 0x%llx: %llu of 4 test writes did not land: not using it",
                   (unsigned long long)out->phys, (unsigned long long)bad);
            goto done;
        }
        DLOG("display: 4 of 4 test writes read back");
        STEP("clearing the surface");
        mk_memset(kmem_va, 0, total);
        __asm__ volatile("sfence" ::: "memory");
        DLOG("display: surface cleared (last word reads 0x%08x)", p[n - 1]);
        panic_surf.pitch = pitch; panic_surf.width = best.timings.hVisible; panic_surf.height = best.timings.vVisible;
        panic_surf.va = kmem_va;
        mk_picture_on(kmem_va, pitch, panic_surf.width, panic_surf.height, NULL);
    }

    mk_memset(&sp, 0, sizeof(sp));
    sp.planes[0].memory = kmem;
    sp.planes[0].offset = 0;
    sp.planes[0].pitch = pitch;
    sp.width = best.timings.hVisible;
    sp.height = best.timings.vVisible;
    sp.format = NvKmsSurfaceMemoryFormatX8R8G8B8;
    STEP("surface object");
    ksurf = kapi.createSurface(kdev, &sp);
    if (!ksurf) { DFAIL("display: createSurface failed"); goto done; }
    DLOG("display: surface object made");
    if (total > size) {
        sp.planes[0].offset = size;
        ksurf2 = kapi.createSurface(kdev, &sp);
        surf2_off = size;
        /* asked for before the mode set, which arms the display's completion notice */
        if (ksurf2 && (!kapi.declareEventInterest || !kapi.declareEventInterest(kdev, 1u << NVKMS_EVENT_TYPE_FLIP_OCCURRED))) {
            DLOG("display: no flip events");
            kapi.destroySurface(kdev, ksurf2);
            ksurf2 = NULL;
        }
        DLOG("display: second surface %s", ksurf2 ? "made" : "refused: pictures go into the one that is shown");
    }

    /* light the head */
    STEP("mode set");
    mk_memset(req, 0, sizeof(*req));
    req->headsMask = 1u << khead;
    {
        struct NvKmsKapiHeadRequestedConfig *h = &req->headRequestedConfig[khead];
        struct NvKmsKapiLayerRequestedConfig *l = &h->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX];
        h->modeSetConfig.bActive = NV_TRUE;
        h->modeSetConfig.numDisplays = 1;
        h->modeSetConfig.displays[0] = kdisplay;
        h->modeSetConfig.mode = best;
        /* not an enum whose 0 means 'default': 0 goes to the head's output LUT as a scale of zero */
        h->modeSetConfig.olutFpNormScale = NVKMS_OLUT_FP_NORM_SCALE_DEFAULT;
        /* nor here: 0 would insist on RGB; nvidia-drm's default is no preference (depth: 0 is that already) */
        h->modeSetConfig.colorFormat = NV_KMS_DPY_ATTRIBUTE_REQUESTED_COLOR_FORMAT_UNKNOWN;
        h->flags.activeChanged = h->flags.displaysChanged = h->flags.modeChanged = NV_TRUE;
        for (i = 0; i < NVKMS_KAPI_LAYER_MAX; i++) {
            struct NvKmsKapiLayerRequestedConfig *x = &h->layerRequestedConfig[i];
            x->config.csc = (struct NvKmsCscMatrix)NVKMS_IDENTITY_CSC_MATRIX;
            x->flags.surfaceChanged = x->flags.srcXYChanged = x->flags.srcWHChanged = NV_TRUE;
            x->flags.dstXYChanged = x->flags.dstWHChanged = x->flags.cscChanged = NV_TRUE;
            x->flags.inputTfChanged = x->flags.outputTfChanged = NV_TRUE;
            x->flags.inputColorSpaceChanged = x->flags.inputColorRangeChanged = NV_TRUE;
            x->flags.hdrMetadataChanged = x->flags.matrixOverridesChanged = NV_TRUE;
            x->flags.ilutChanged = x->flags.tmoChanged = x->flags.precompColorPassthroughChanged = NV_TRUE;
        }
        l->config.surface = ksurf;
        l->config.compParams.compMode = NVKMS_COMPOSITION_BLENDING_MODE_OPAQUE;
        l->config.srcWidth = l->config.dstWidth = (NvU16)best.timings.hVisible;
        l->config.srcHeight = l->config.dstHeight = (NvU16)best.timings.vVisible;
        l->config.minPresentInterval = 1;
    }
    if (!kapi.applyModeSetConfig(kdev, req, reply, NV_TRUE) || reply->flipResult != NV_KMS_FLIP_RESULT_SUCCESS) {
        DFAIL("display: mode set failed (flip result %d)", (int)reply->flipResult);
        goto done;
    }

    /* a flip is the same request with nothing changed but the primary layer's surface */
    if (ksurf2 && (flip_req = mk_alloc(sizeof(*flip_req)))) {
        struct NvKmsKapiHeadRequestedConfig *h = &flip_req->headRequestedConfig[khead];
        *flip_req = *req;
        mk_memset(&h->flags, 0, sizeof(h->flags));
        mk_memset(&h->cursorRequestedConfig, 0, sizeof(h->cursorRequestedConfig));
        for (i = 0; i < NVKMS_KAPI_LAYER_MAX; i++)
            mk_memset(&h->layerRequestedConfig[i].flags, 0, sizeof(h->layerRequestedConfig[i].flags));
        h->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].flags.surfaceChanged = NV_TRUE;
        flip_head = khead;
        flips_asked = flips_done = 0;
    }

    out->mode.width = best.timings.hVisible;
    out->mode.height = best.timings.vVisible;
    out->mode.refresh_mhz = best.timings.refreshRate;
    out->mode.pclk_khz = best.timings.pixelClockHz / 1000;
    out->mode.h_active = (NvU16)best.timings.hVisible;
    out->mode.h_sync_start = (NvU16)best.timings.hSyncStart;
    out->mode.h_sync_end = (NvU16)best.timings.hSyncEnd;
    out->mode.h_total = (NvU16)best.timings.hTotal;
    out->mode.v_active = (NvU16)best.timings.vVisible;
    out->mode.v_sync_start = (NvU16)best.timings.vSyncStart;
    out->mode.v_sync_end = (NvU16)best.timings.vSyncEnd;
    out->mode.v_total = (NvU16)best.timings.vTotal;
    out->mode.h_sync_pos = best.timings.flags.hSyncPos;
    out->mode.v_sync_pos = best.timings.flags.vSyncPos;
    out->va = kmem_va;
    out->pitch = pitch;
    out->size = size;
    DLOG("display: lit %ux%u on head %u, surface 0x%llx pitch %u (%llu ms)", out->mode.width, out->mode.height,
           khead, (unsigned long long)out->phys, pitch, (unsigned long long)ms_since(t0));
    rc = 0;

done:
    nvc_steps_end();
    /* the surface is lit: from here the time limit must not put BAR1 back any more */
    if (!rc && !nvc_start_done()) { DFAIL("display: lit after the time limit: undone"); rc = -1; }
    if (res) mk_free(res, sizeof(*res));
    if (dyn) mk_free(dyn, sizeof(*dyn));
    if (req) mk_free(req, sizeof(*req));
    if (reply) mk_free(reply, sizeof(*reply));
    if (rc) {
        nvc_stage("display: undoing the display start");
        nvc_display_stop();
        mk_trace_pin("stack: the display start and its undoing left at least %u bytes never used", mk_stack_low());
        nvc_display_failed();
    }
    return rc;
}

/* src/rm/kapi_mem.c */
void nvc_kapi_memory(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU32 *hClient, NvU32 *hMem, NvU64 *size);

/* The lit surface's memory object, to be duplicated (accel.c). 0: nothing is lit. */
int nvc_display_memory(NvU32 *hClient, NvU32 *hMem, uint64_t *size)
{
    if (!kdev || !kmem || !ksurf) return 0;
    NvU64 bytes = 0;
    nvc_kapi_memory(kdev, kmem, hClient, hMem, &bytes);
    *size = bytes;
    return 1;
}

/* The second surface's offset from the first, in the memory and in the mapping. 0: there is none. */
uint64_t nvc_display_second(void) { return mock_va ? mock_second : kdev && ksurf2 && flip_req ? surf2_off : 0; }

/* Shows the first (0) or second (1) surface from the next vertical blank on. Returns before that. 0: accepted. */
int nvc_display_flip(int second)
{
    struct NvKmsKapiModeSetReplyConfig *reply;
    int ok;
    if (mock_va) { flip_test(); mock_flip_at = mk_now_ns(); return 0; }
    if (!nvc_display_second() || !(reply = mk_alloc(sizeof(*reply)))) return -1;
    mk_memset(reply, 0, sizeof(*reply));
    flip_req->headRequestedConfig[flip_head].layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].config.surface = second ? ksurf2 : ksurf;
    flip_test();
    __sync_fetch_and_add(&flips_asked, 1);              /* before the request: the event may come at once */
    ok = kapi.applyModeSetConfig(kdev, flip_req, reply, NV_TRUE) && reply->flipResult == NV_KMS_FLIP_RESULT_SUCCESS;
    mk_free(reply, sizeof(*reply));
    if (ok) panic_surf.va = (NvU8 *)kmem_va + (second ? surf2_off : 0);
    else __sync_fetch_and_sub(&flips_asked, 1);         /* refused: no report will come for it */
    return ok ? 0 : -1;
}

/* 1: the last flip has not happened yet, 0: it has, -1: there is no second surface */
int nvc_display_flip_pending(void)
{
    if (!nvc_display_second()) return -1;
    if (flip_held && mk_now_ns() < flip_held) return 1;
    return mock_va ? mk_now_ns() - mock_flip_at < 16000000ULL : flips_done != flips_asked;
}

/* The last flip's report counts as lost. Should it come after all, the next flip counts as happened too early: one picture
 * may tear. */
void nvc_display_flip_forget(void)
{
    flip_held = 0;
    flips_done = flips_asked;
}

void nvc_display_stop(void)
{
    panic_surf.va = NULL;
    mk_picture_off();
    if (mock_va) { mk_unmap(mock_va); mock_va = NULL; }
    if (!kdev) return;
    if (flip_req) { mk_free(flip_req, sizeof(*flip_req)); flip_req = NULL; }
    if (ksurf2) { kapi.destroySurface(kdev, ksurf2); ksurf2 = NULL; }
    if (ksurf) { kapi.destroySurface(kdev, ksurf); ksurf = NULL; }
    if (kmem) {
        if (kmem_va) kapi.unmapMemory(kdev, kmem, NVKMS_KAPI_MAPPING_TYPE_KERNEL, kmem_va);
        kmem_va = NULL;
        kapi.freeMemory(kdev, kmem);
        kmem = NULL;
    }
    kapi.releaseOwnership(kdev);
    kapi.freeDevice(kdev);
    kdev = NULL;
}
