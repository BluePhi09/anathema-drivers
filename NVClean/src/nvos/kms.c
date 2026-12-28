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
#include "plug.h"
#include "heads.h"
#ifdef NVC_TEST_MONITOR
#include "../../../../../common/sdk/nvidia/inc/nvos.h"
#include "nv-kernel-rmapi-ops.h"
#include "ctrl/ctrl0073.h"
#endif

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
#ifdef NVC_TEST_MONITOR
static void testmon_saw(void *ops);
void nvkms_call_rm(void *ops) { testmon_saw(ops); nvc_rmapi_op(ops); }
#else
void nvkms_call_rm(void *ops) { nvc_rmapi_op(ops); }
#endif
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

/* NVKMS's own timers and events over a sleep, as nvkms_pm_lock on Linux: they wait from before its suspend until after its resume. */
static struct nvc_gate kms_gate;

static void timer_fire(void *arg)
{
    struct nvkms_timer_t *t = arg;
    int free_it;
    const int go = nvc_gate_enter(&kms_gate, 1, nvc_gate_nap);
    mk_mutex_lock(kms_lock);
    if (go && !t->cancelled) {
        void *data = t->data;
        if (t->ref) data = t->ref->ptr;     /* NULL once the object is gone */
        if (!t->ref || data) t->proc(data, t->data32);
    }
    /* Decided under the lock: a timer with a handle is freed by nvkms_free_timer, unless that already happened
     * (cancelled); timers made with a ref pointer have no handle and are freed here. */
    free_it = t->ref || t->cancelled;
    if (!free_it) t->cancelled = -1;        /* ran: nvkms_free_timer frees it */
    mk_mutex_unlock(kms_lock);
    if (go) nvc_gate_leave(&kms_gate);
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
    if (!nvc_gate_enter(&kms_gate, 1, nvc_gate_nap)) return;
    nvKmsKapiHandleEventQueueChange(p->device);     /* takes kms_lock itself, through ioctls */
    nvc_gate_leave(&kms_gate);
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

/* A picture of another size than the monitor's mode is scaled by the head: it fetches w x h and puts them at out. kapi always asks for the
 * mode's size and has no word for this; the scaler of a layer is no way, as NVKMS reports none on a chip whose heads have one (Turing and
 * later: seen on a RTX 3070, the mode set is turned down). So it is written into kapi's mode set on its way. w 0: nothing to scale. */
static struct { NvU32 head, w, h; plug_rect out; } head_view;

static void scale_head(struct NvKmsSetModeParams *m)
{
    struct NvKmsSetModeOneDispRequest *d = &m->request.disp[0];
    struct NvKmsSetModeOneHeadRequest *r = &d->head[head_view.head];
    if (!head_view.w || !(d->requestedHeadsBitMask & 1u << head_view.head)) return;
    r->viewPortSizeIn.width = (NvU16)head_view.w;
    r->viewPortSizeIn.height = (NvU16)head_view.h;
    r->viewPortOut.x = (NvU16)head_view.out.x;
    r->viewPortOut.y = (NvU16)head_view.out.y;
    r->viewPortOut.width = (NvU16)head_view.out.w;
    r->viewPortOut.height = (NvU16)head_view.out.h;
    r->viewPortOutSpecified = NV_TRUE;
}

/* The kernel API says whether a mode is good, not why it isn't; the call under it would. While this is set, the text goes there. Under plug_take(). */
static char *mode_said;

/* What NVKMS says about each display when it is asked for it: its limit for the pixel clock, which kapi keeps to itself. */
static struct { NvU32 display, khz; } clock_limit[PLUG_MAX];

static void note_limit(const struct NvKmsQueryDpyDynamicDataParams *q)
{
    const NvU32 display = nvDpyIdToNvU32(q->request.dpyId);
    NvU32 i;
    for (i = 0; i < PLUG_MAX && clock_limit[i].display && clock_limit[i].display != display; i++) { }
    if (i == PLUG_MAX) return;
    clock_limit[i].display = display;
    clock_limit[i].khz = q->reply.maxPixelClockKHz;
}

NvBool nvkms_ioctl_from_kapi(struct nvkms_per_open *p, NvU32 cmd, void *params, const size_t size)
{
    NvBool r;
    if (cmd == NVKMS_IOCTL_SET_MODE && size == sizeof(struct NvKmsSetModeParams)) scale_head(params);
    if (cmd == NVKMS_IOCTL_VALIDATE_MODE_INDEX && mode_said && size == sizeof(struct NvKmsValidateModeIndexParams)) {
        struct NvKmsValidateModeIndexRequest *q = &((struct NvKmsValidateModeIndexParams *)params)->request;
        mode_said[0] = 0;
        q->pInfoString = nvKmsPointerToNvU64(mode_said);
        q->infoStringSize = NVKMS_MODE_VALIDATION_MAX_INFO_STRING_LENGTH;
    }
    /* before the call, so that the synchronous record names the call the machine was in (numbers: nvkms-api.h) */
    if (cmd == NVKMS_IOCTL_GET_NEXT_EVENT) mk_trace("nvkms: next event");
    else mk_trace_all("nvkms ioctl %u (%s)", cmd, ioctl_name(cmd));
    mk_mutex_lock(kms_lock);
    r = nvKmsIoctl(p->data, cmd, (NvU64)(NvUPtr)params, size);
    if (r && cmd == NVKMS_IOCTL_QUERY_DPY_DYNAMIC_DATA && size == sizeof(struct NvKmsQueryDpyDynamicDataParams)) note_limit(params);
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
static struct NvKmsKapiGpuInfo kgpu;
static int kgpus;

/* What belongs to one picture: its monitor, the memory and surfaces it is shown from, the flips under way. The card, its lock and
 * the reports of plugging are there once. heads[n] is macOS's nth screen of this card; which head of the card shows it is khead.
 * Each has its memory from the start, with a monitor or without, and at the same place for as long as macOS runs: macOS asks a framebuffer
 * only once where its memory is, and goes on drawing there when the answer changes (seen in 26C62, 12-28). */
enum { NVC_HEADS = NVKMS_KAPI_MAX_HEADS };
static struct head_state {
    NvKmsKapiDisplay kdisplay;                      /* the monitor, and the card's head that shows it */
    NvU32 khead;
    struct NvKmsKapiMemory *kmem;
    void *kmem_va;
    struct NvKmsKapiSurface *ksurf, *ksurf2;        /* ksurf2 (nvc_pipeflip): in the same memory, surf2_off further */
    NvU64 surf2_off, surf_cap;                      /* surf_cap: bytes there are for each surface */
    int second_far;                                 /* the second surface is not in the mapping: only the card draws into it */
    NvU64 cap_first;                                /* surf_cap of the first start, and so of every start after a sleep; 0: none yet */
    NvU32 surf_w, surf_h, surf_pitch, surf_align;
    int shown2;                                     /* the second surface was the last one asked for */
    struct NvKmsKapiRequestedModeSetConfig *flip_req;
    NvU32 flip_head;
    /* flips asked for and flips that have happened; NVKMS reports each at the blank (kapi.getFlipPendingStatus is declared, but
     * this release never fills it in) */
    volatile NvU32 flips_asked, flips_done;
    NvU32 flips_made;                               /* tests: flip_test */
    NvU64 flip_held;
    plug_state plug;
    int home;                                       /* the socket its monitor was last lit in, + 1; 0: none yet */
    volatile NvU32 display_serial;                  /* another one with every start and every monitor lit */
    int dark;                                       /* no monitor: no head is on, and a flip "happens" 16 ms after it was asked for */
    NvU64 dark_flip_at;
    struct { int at; NvKmsKapiDisplay display; NvU32 head; struct NvKmsKapiDisplayMode mode; int scaled; } next;     /* what look found, for light */
    int next_ok;
    NvU32 lit_sum, next_sum;                        /* the EDID of the monitor that is lit, of the one look found; 0: it gave none */
    struct { void *volatile va; NvU32 pitch, width, height; } panic_surf;
    void *mock_va;                                  /* nvc_mock: a picture without a card */
    nvc_timing mock_lit;                            /* the simulated monitor's own mode */
    NvU64 mock_second, mock_flip_at;                /* nvc_pipeflip on the mock card: a flip "happens" 16 ms after it was asked for */
    int mock_asked;                                 /* how often its monitor was asked since something was plugged (nvc_mock_swap) */
    int mock_no;                                    /* its made-up monitor was refused: not again before something was pulled or plugged in */
} heads[NVC_HEADS];
static int heads_n = 1;                             /* how many of them are used: nvc_heads(), and no more than the card has */

int nvc_heads(void)
{
    const NvU64 n = mk_boot_arg("nvc_heads", 1);
    return n < 1 ? 1 : n > NVC_HEADS ? NVC_HEADS : (int)n;
}


static void gpu_cb(const struct NvKmsKapiGpuInfo *info) { if (!kgpus++) kgpu = *info; }
/* tests: nvc_flip_late=N: every Nth flip is reported 300 ms late, nvc_flip_lost=N: every Nth never */
static void flip_test(struct head_state *hs)
{
    NvU32 late = (NvU32)mk_boot_arg("nvc_flip_late", 0), lost = (NvU32)mk_boot_arg("nvc_flip_lost", 0);
    hs->flips_made++;
    hs->flip_held = lost && !(hs->flips_made % lost) ? ~0ULL : late && !(hs->flips_made % late) ? mk_now_ns() + 300000000ULL : 0;
}
/* Monitors that come and go after the start (nvc_display_look). plug_lock: kdev, the surfaces and the mode are replaced only under it;
 * never taken with kms_lock held. */
static mk_mutex *plug_lock;
static mk_mutex *wait_lock;                         /* nvc_display_wait's own, so that it sleeps whoever holds the other */
static volatile NvU64 plug_since;                   /* since when plug_lock is held (ns), 0: it is free */
static volatile int plug_lost;                      /* the PC slept with an NVKMS call under way: the display is left alone until the next start */
static volatile int plug_asleep;                    /* the PC sleeps with NVKMS suspended: nobody calls it, and nobody waits for that either */
static volatile NvU32 plug_events;                  /* NVKMS says that something was plugged in or pulled */
static volatile NvU32 plug_which;                   /* the displays it named, but for what our own mode set stirred up */
static volatile NvU64 plug_own;                     /* until then (ns) a report is about our own mode set */
static volatile int plug_asked;                     /* nvc_display_ask: the next look compares the EDID too */
static volatile int plug_over;                      /* the driver is leaving: nobody waits any more */
static plug_bunch bunch;
static plug_choice choices[PLUG_CHOICES];           /* what was chosen for which monitor, under plug_lock */
static unsigned choices_used;
/* A monitor lit without an EDID may only be slow (just switched on): it is looked at again so many times, though nobody reports anything. */
enum { BLIND_LOOKS = 15 };
#define BLIND_US 2000000
static volatile int blind_looks;

/* An NVKMS call may never come back, and the framebuffer's gate, the display pipe and the sleep all come by here. So nobody waits for
 * somebody who has had the lock for longer than the longest mode change. 1: taken. 0: not now, or never again. */
#define PLUG_LIMIT_NS 10000000000ULL
static int plug_take(void)
{
    if (!plug_lock) return 0;
    while (!mk_mutex_trylock(plug_lock)) {
        const NvU64 since = plug_since, now = mk_now_ns();
        if (plug_lost || plug_asleep || (since && now > since && now - since > PLUG_LIMIT_NS)) return 0;
        mk_sleep_ms(1);
    }
    if (plug_lost || plug_asleep) { mk_mutex_unlock(plug_lock); return 0; }
    plug_since = mk_now_ns();
    return 1;
}

static void plug_give(void)
{
    plug_since = 0;
    mk_mutex_unlock(plug_lock);
}

static void event_cb(const struct NvKmsKapiEvent *e)
{
    if (e->type == NVKMS_EVENT_TYPE_DPY_CHANGED || e->type == NVKMS_EVENT_TYPE_DYNAMIC_DPY_CONNECTED) {
        /* on the event thread, without a lock and without a word: there may be thousands (nvc_display_look tells) */
        if (mk_now_ns() >= plug_own) __sync_fetch_and_or(&plug_which, e->type == NVKMS_EVENT_TYPE_DPY_CHANGED ? e->u.displayChanged.display :
                                                         e->u.dynamicDisplayConnected.display);
        __sync_fetch_and_add(&plug_events, 1);
        mk_wakeup((void *)&plug_events, 1);
    } else if (e->type != NVKMS_EVENT_TYPE_FLIP_OCCURRED) mk_log("nvkms event %d", (int)e->type);
    else if (e->u.flipOccurred.layer == NVKMS_KAPI_LAYER_PRIMARY_IDX) {
        struct head_state *hs;
        for (hs = heads; hs < heads + heads_n; hs++)
            if (e->u.flipOccurred.head == hs->flip_head && !hs->dark && hs->flips_done != hs->flips_asked) { __sync_fetch_and_add(&hs->flips_done, 1); break; }
    }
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

void *nvc_panic_surface(NvU32 *pitch, NvU32 *width, NvU32 *height)
{
    struct head_state *hs = heads;
    *pitch = hs->panic_surf.pitch; *width = hs->panic_surf.width; *height = hs->panic_surf.height;
    return hs->panic_surf.va;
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

/* VESA DMT, for a monitor that says nothing of itself: 0: 1024x768, 1: 640x480, both at 60 Hz, both syncs negative */
static void vesa_mode(struct NvKmsKapiDisplayMode *m, int i)
{
    static const struct { unsigned hz, clock, h[4], v[4]; } k[2] = {
        { 60004, 65000000, { 1024, 1048, 1184, 1344 }, { 768, 771, 777, 806 } },
        { 59940, 25175000, { 640, 656, 752, 800 }, { 480, 490, 492, 525 } },
    };
    struct NvKmsKapiDisplayModeTimings *t = &m->timings;
    mk_memset(m, 0, sizeof(*m));
    t->refreshRate = k[i].hz; t->pixelClockHz = k[i].clock;
    t->hVisible = k[i].h[0]; t->hSyncStart = k[i].h[1]; t->hSyncEnd = k[i].h[2]; t->hTotal = k[i].h[3];
    t->vVisible = k[i].v[0]; t->vSyncStart = k[i].v[1]; t->vSyncEnd = k[i].v[2]; t->vTotal = k[i].v[3];
    t->flags.hSyncNeg = t->flags.vSyncNeg = 1;
}

static NvU64 ms_since(NvU64 t0) { return (mk_now_ns() - t0) / 1000000; }

/* Into the record's pinned section as well as the log: the record is what is left after a reset. */
#define DLOG(...) do { mk_log(__VA_ARGS__); mk_trace_pin(__VA_ARGS__); } while (0)
#define DFAIL(...) do { mk_log(__VA_ARGS__); mk_trace_pin_error(__VA_ARGS__); } while (0)
#ifdef NVC_TEST_MONITOR
#include "testmon.h"
#endif

/* what comes of our own mode set comes at once; a hand is slower */
#define PLUG_OWN_NS 300000000ULL
static const NvU32 plug_mask = 1u << NVKMS_EVENT_TYPE_DPY_CHANGED | 1u << NVKMS_EVENT_TYPE_DYNAMIC_DPY_CONNECTED;
static plug_ms now_ms(void) { return mk_now_ns() / 1000000; }

/* room for each surface when no monitor is there: 3840x2160 */
#define DARK_CAP ((3840ULL * 4 * 2160 + 0xffff) & ~0xffffULL)

/* What one socket says. The answer's EDID is in dyn->edid. */
static int ask_display(NvKmsKapiDisplay display, struct NvKmsKapiDynamicDisplayParams *dyn)
{
    mk_memset(dyn, 0, sizeof(*dyn));
    dyn->handle = display;
#ifdef NVC_TEST_MONITOR
    testmon_params(display, dyn);
#endif
    return kapi.getDynamicDisplayInfo(kdev, dyn) && dyn->connected;
}

/* The mode to light a monitor with, whose surface needs at most cap bytes: 1080p60 when it is wanted, else the monitor's preferred one, else its largest,
 * else 1080p60 if the modesetting core takes it, else a size every monitor should know. only_w (0: any) x only_h: no other size, and its rate keep_mhz
 * if the monitor has that, else the one nearest to 60 Hz. 0: none; 1: largest, 2: preferred, 3: 1080p60, 4: a smaller standard one. */
static int choose_mode(NvKmsKapiDisplay display, NvU32 align, NvU64 cap, NvU32 only_w, NvU32 only_h, NvU32 keep_mhz, struct NvKmsKapiDisplayMode *best)
{
    struct NvKmsKapiDisplayMode mode;
    const int want60 = !only_w && mk_boot_arg("nvc_60hz", 0) != 0;
    int found = 0;
    NvU32 i;
    for (i = 0; ; i++) {
        NvBool valid = NV_FALSE, preferred = NV_FALSE;
        int r = kapi.getDisplayMode(kdev, display, i, &mode, &valid, &preferred);
        if (r <= 0) break;
        if (!valid || !plug_pitch(mode.timings.hVisible, mode.timings.vVisible, align, cap)) continue;
        if (only_w) {
            const NvU32 hz = mode.timings.refreshRate, old = best->timings.refreshRate;
            if (mode.timings.hVisible != only_w || mode.timings.vVisible != only_h) continue;
            if (mode.timings.flags.interlaced || mode.timings.flags.doubleScan) continue;
            if (keep_mhz && modes_apart(hz, keep_mhz) < MODES_SAME_MHZ) { *best = mode; found = 1; break; }
            if (!found || modes_apart(hz, 60000) < modes_apart(old, 60000)) { *best = mode; found = 1; }
            continue;
        }
        if (want60 && is_1080p60(&mode.timings)) { *best = mode; found = 3; break; }
        if (found == 2) continue;                       /* only looking for 60 Hz now */
        if (preferred) { *best = mode; found = 2; if (want60) continue; break; }
        if (!found || (NvU64)mode.timings.hVisible * mode.timings.vVisible > (NvU64)best->timings.hVisible * best->timings.vVisible) {
            *best = mode; found = 1;
        }
    }
    if ((want60 && found != 3) || !found) {
        /* the monitor does not list it: the standard timing, if the modesetting core accepts it for this monitor */
        cta_1080p60(&mode);
        if ((!only_w || (only_w == 1920 && only_h == 1080)) && plug_pitch(1920, 1080, align, cap) && kapi.validateDisplayMode(kdev, display, &mode)) { *best = mode; found = 3; }
        else if (!only_w && !found) {
            for (i = 0; i < 2 && !found; i++) { vesa_mode(&mode, (int)i); if (plug_pitch(mode.timings.hVisible, mode.timings.vVisible, align, cap) && kapi.validateDisplayMode(kdev, display, &mode)) { *best = mode; found = 4; } }
        }
        if (want60 && found != 3) DFAIL("display: nvc_60hz=1, but 1920x1080 at 60 Hz is not valid for this monitor: not used");
    }
    return found;
}

static nvc_timing timing_of(const struct NvKmsKapiDisplayModeTimings *k);

/* A size somebody may choose: 720x400 and the like are the firmware's text modes. */
static int size_offered(const nvc_timing *t) { return t->h >= 640 && t->v >= 480; }

/* Bytes of the largest picture this monitor can be given, `least` if none is larger. */
static NvU64 most_bytes(NvKmsKapiDisplay display, NvU32 align, NvU64 least)
{
    struct NvKmsKapiDisplayMode mode;
    NvU32 i;
    for (i = 0; ; i++) {
        NvBool valid = NV_FALSE, preferred = NV_FALSE;
        nvc_timing t;
        NvU64 n;
        if (kapi.getDisplayMode(kdev, display, i, &mode, &valid, &preferred) <= 0) return least;
        t = timing_of(&mode.timings);
        if (!valid || !modes_usable(&t) || !size_offered(&t)) continue;
        n = ((NvU64)plug_pitch(t.h, t.v, align, ~0ULL) * t.v + 0xffff) & ~0xffffULL;
        if (n > least) least = n;
    }
}

/* src/rm/kapi_mem.c */
void nvc_kapi_memory(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU32 *hClient, NvU32 *hMem, NvU64 *size);
void *nvc_kapi_map(const struct NvKmsKapiDevice *dev, const struct NvKmsKapiMemory *mem, NvU64 bytes);

/* The processor's way to a screen's memory: size bytes for each surface, total of all. Four 4K screens with two surfaces each need 264 MB of BAR1,
 * which is 256 MB without Resizable BAR. With several screens only the first one's second surface is mapped (a panic is drawn into what is shown,
 * and the picture from the start stays until the desktop has one), and that only if as much as this is left for each of the others. */
static int map_surfaces(struct head_state *hs, NvU64 size, NvU64 total)
{
    const NvU64 each = size > DARK_CAP ? size : DARK_CAP, bar1 = nvc_the_dev ? nvc_the_dev->desc.bar[1].size : 0;
    const int all = total == size || heads_n == 1 || (hs == heads && total + (heads_n - 1) * each + (32ull << 20) <= bar1);
    hs->second_far = 0;
    hs->kmem_va = NULL;
    if (all && kapi.mapMemory(kdev, hs->kmem, NVKMS_KAPI_MAPPING_TYPE_KERNEL, &hs->kmem_va) && hs->kmem_va) return 1;
    hs->kmem_va = NULL;
    if (total == size || heads_n == 1 || !(hs->kmem_va = nvc_kapi_map(kdev, hs->kmem, size))) return 0;
    hs->second_far = 1;
    DLOG("display: screen %d: second surface only for the card, %llu bytes of BAR1 (%llu MB) taken", (int)(hs - heads), (unsigned long long)size,
         (unsigned long long)bar1 >> 20);
    return 1;
}

/* The surfaces of another size, in the memory there is, black. The first one lies where the picture is that is shown now. */
static int make_surfaces(struct head_state *hs, NvU32 w, NvU32 h, NvU32 pitch, struct NvKmsKapiSurface **a, struct NvKmsKapiSurface **b)
{
    struct NvKmsKapiCreateSurfaceParams sp;
    mk_memset(&sp, 0, sizeof(sp));
    sp.planes[0].memory = hs->kmem;
    sp.planes[0].pitch = pitch;
    sp.width = w;
    sp.height = h;
    sp.format = NvKmsSurfaceMemoryFormatX8R8G8B8;
    *a = kapi.createSurface(kdev, &sp);
    if (*a && hs->ksurf2) {
        sp.planes[0].offset = hs->surf2_off;
        *b = kapi.createSurface(kdev, &sp);
    }
    if (!*a || (hs->ksurf2 && !*b)) { DFAIL("display: no surface of %ux%u", w, h); return 0; }
    return 1;
}

static void clear_surfaces(struct head_state *hs, NvU32 h, NvU32 pitch)
{
    mk_memset(hs->kmem_va, 0, (NvU64)pitch * h);
    if (hs->ksurf2 && !hs->second_far) mk_memset((NvU8 *)hs->kmem_va + hs->surf2_off, 0, (NvU64)pitch * h);
    __asm__ volatile("sfence" ::: "memory");
}

/* They are the ones now; a and b are the old ones, for the caller to destroy. */
static void take_surfaces(struct head_state *hs, NvU32 w, NvU32 h, NvU32 pitch, struct NvKmsKapiSurface **a, struct NvKmsKapiSurface **b)
{
    struct NvKmsKapiSurface *x = hs->ksurf, *y = hs->ksurf2;
    hs->ksurf = *a; hs->ksurf2 = *b;
    *a = x; *b = y;
    hs->shown2 = 0;
    hs->surf_w = w; hs->surf_h = h; hs->surf_pitch = pitch;
    hs->panic_surf.va = NULL;
    hs->panic_surf.pitch = pitch; hs->panic_surf.width = w; hs->panic_surf.height = h;
    hs->panic_surf.va = hs->kmem_va;
    if (hs == heads) mk_picture_on(hs->kmem_va, pitch, w, h, NULL);
}

#include "olut.h"
#include "mocklut.h"

static struct NvKmsKapiRequestedModeSetConfig *olut_request(struct head_state *hs)
{
    if (hs->mock_va) return mock_request(hs);
    return kdev && hs->flip_req && hs->flip_req->headsMask ? hs->flip_req : NULL;
}

/* Lights display on head with this mode and surface; without commit NVKMS only says whether it could. The request is left in req. */
static int set_mode(struct head_state *hs, struct NvKmsKapiRequestedModeSetConfig *req, struct NvKmsKapiModeSetReplyConfig *reply, NvU32 head, NvKmsKapiDisplay display,
                    const struct NvKmsKapiDisplayMode *best, struct NvKmsKapiSurface *surface, NvU32 sw, NvU32 sh, NvBool commit)
{
    struct NvKmsKapiHeadRequestedConfig *h = &req->headRequestedConfig[head];
    struct NvKmsKapiLayerRequestedConfig *l = &h->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX];
    NvU32 i;
    int ok;
    mk_memset(req, 0, sizeof(*req));
    mk_memset(reply, 0, sizeof(*reply));
    req->headsMask = 1u << head;
    h->modeSetConfig.bActive = NV_TRUE;
    h->modeSetConfig.numDisplays = 1;
    h->modeSetConfig.displays[0] = display;
    h->modeSetConfig.mode = *best;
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
    l->config.surface = surface;
    l->config.compParams.compMode = NVKMS_COMPOSITION_BLENDING_MODE_OPAQUE;
    l->config.srcWidth = (NvU16)sw;
    l->config.srcHeight = (NvU16)sh;
    l->config.dstWidth = (NvU16)sw;
    l->config.dstHeight = (NvU16)sh;
    l->config.minPresentInterval = 1;
    head_view.head = head;
    head_view.out = plug_fit(sw, sh, best->timings.hVisible, best->timings.vVisible);
    head_view.h = sh;
    head_view.w = sw != best->timings.hVisible || sh != best->timings.vVisible ? sw : 0;
    olut_into(hs, &h->modeSetConfig);
    if (mk_boot_arg("nvc_crc", 0)) {                    /* the output's own noise would make every frame's checksum another one */
        h->modeSetConfig.dithering.state = NV_KMS_DPY_ATTRIBUTE_REQUESTED_DITHERING_DISABLED;
        h->flags.ditheringChanged = NV_TRUE;
    }
    ok = kapi.applyModeSetConfig(kdev, req, reply, commit) && reply->flipResult == NV_KMS_FLIP_RESULT_SUCCESS;
    if (!ok && h->modeSetConfig.olut.enabled) {         /* never dark for the sake of its colours */
        mk_memset(&h->modeSetConfig.olut, 0, sizeof(h->modeSetConfig.olut));
        ok = kapi.applyModeSetConfig(kdev, req, reply, commit) && reply->flipResult == NV_KMS_FLIP_RESULT_SUCCESS;
        if (ok) DLOG("display: the mode is only taken without the colour table");
    }
    head_view.w = 0;
    if (ok && commit) olut_taken(hs, &h->modeSetConfig);
    return ok;
}

/* a flip is the same request with nothing changed but the primary layer's surface */
static void arm_flips(struct head_state *hs, const struct NvKmsKapiRequestedModeSetConfig *req, NvU32 head)
{
    struct NvKmsKapiHeadRequestedConfig *h = &hs->flip_req->headRequestedConfig[head];
    NvU32 i;
    *hs->flip_req = *req;
    mk_memset(&h->flags, 0, sizeof(h->flags));
    mk_memset(&h->cursorRequestedConfig, 0, sizeof(h->cursorRequestedConfig));
    for (i = 0; i < NVKMS_KAPI_LAYER_MAX; i++) mk_memset(&h->layerRequestedConfig[i].flags, 0, sizeof(h->layerRequestedConfig[i].flags));
    h->layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].flags.surfaceChanged = NV_TRUE;
    hs->flip_head = head;
    hs->flips_asked = hs->flips_done = 0;
}

static nvc_timing timing_of(const struct NvKmsKapiDisplayModeTimings *k)
{
    nvc_timing t;
    t.mhz = k->refreshRate; t.pclk_hz = k->pixelClockHz;
    t.h = k->hVisible; t.h_sync_start = k->hSyncStart; t.h_sync_end = k->hSyncEnd; t.h_total = k->hTotal; t.h_skew = k->hSkew;
    t.v = k->vVisible; t.v_sync_start = k->vSyncStart; t.v_sync_end = k->vSyncEnd; t.v_total = k->vTotal;
    t.flags = (k->flags.interlaced ? MODE_INTERLACED : 0) | (k->flags.doubleScan ? MODE_DOUBLESCAN : 0) | (k->flags.hSyncPos ? MODE_HPOS : 0) |
              (k->flags.hSyncNeg ? MODE_HNEG : 0) | (k->flags.vSyncPos ? MODE_VPOS : 0) | (k->flags.vSyncNeg ? MODE_VNEG : 0);
    t.width_mm = k->widthMM; t.height_mm = k->heightMM;
    return t;
}

static void mode_from(struct NvKmsKapiDisplayMode *m, const nvc_timing *t)
{
    struct NvKmsKapiDisplayModeTimings *k = &m->timings;
    mk_memset(m, 0, sizeof(*m));
    k->refreshRate = t->mhz; k->pixelClockHz = t->pclk_hz;
    k->hVisible = t->h; k->hSyncStart = t->h_sync_start; k->hSyncEnd = t->h_sync_end; k->hTotal = t->h_total; k->hSkew = t->h_skew;
    k->vVisible = t->v; k->vSyncStart = t->v_sync_start; k->vSyncEnd = t->v_sync_end; k->vTotal = t->v_total;
    k->flags.interlaced = (t->flags & MODE_INTERLACED) != 0; k->flags.doubleScan = (t->flags & MODE_DOUBLESCAN) != 0;
    k->flags.hSyncPos = (t->flags & MODE_HPOS) != 0; k->flags.hSyncNeg = (t->flags & MODE_HNEG) != 0;
    k->flags.vSyncPos = (t->flags & MODE_VPOS) != 0; k->flags.vSyncNeg = (t->flags & MODE_VNEG) != 0;
    k->widthMM = t->width_mm; k->heightMM = t->height_mm;
}

static void say_mode(nvc_display *out, const struct NvKmsKapiDisplayMode *best, NvU32 w, NvU32 h)
{
    out->shown = timing_of(&best->timings);
    modes_tell(&out->mode, w, h, &out->shown);
}

static void say_edid(nvc_display *out, const struct NvKmsKapiDynamicDisplayParams *dyn)
{
    out->edid_len = dyn->edid.bufferSize < sizeof(out->edid) ? dyn->edid.bufferSize : sizeof(out->edid);
    mk_memcpy(out->edid, dyn->edid.buffer, out->edid_len);
}

static NvU32 edid_sum(const struct NvKmsKapiDynamicDisplayParams *dyn)
{
    NvU32 i, h = 2166136261u;
    if (!dyn->edid.bufferSize || dyn->edid.bufferSize > sizeof(dyn->edid.buffer)) return 0;
    for (i = 0; i < dyn->edid.bufferSize; i++) h = (h ^ ((const unsigned char *)dyn->edid.buffer)[i]) * 16777619u;
    return h ? h : 1;
}

/* The simulated monitor's own data, `mm` wide: macOS picks its sizes (sharp or not) by the size in millimetres. */
static void mock_edid(nvc_display *out, NvU32 mm, int which)
{
    static const NvU8 head[54] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x05, 0xd4, 2, 0, 1, 0, 0, 0, 1, 36, 1, 4,
        0xa5, 0, 0, 120, 0x06, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, 0, 0, 0,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
    static const NvU8 name[18] = { 0, 0, 0, 0xfc, 0, 'M', 'o', 'c', 'k', ' ', 'm', 'o', 'n', 'i', 't', 'o', 'r', '\n' };
    const nvc_timing *t = &out->shown;
    const NvU32 clk = t->pclk_hz / 10000, hb = t->h_total - t->h, vb = t->v_total - t->v, mv = mm * t->v / t->h;
    const NvU32 hs = t->h_sync_start - t->h, hw = t->h_sync_end - t->h_sync_start, vs = t->v_sync_start - t->v, vw = t->v_sync_end - t->v_sync_start;
    NvU8 *e = out->edid, *d = e + 54, sum = 0;
    NvU32 i;
    if (clk > 0xffff || t->h > 4095 || t->v > 4095 || mm > 2550) return;
    mk_memset(e, 0, 128);
    mk_memcpy(e, head, sizeof(head));
    e[12] = (NvU8)(1 + which);                              /* serial number: macOS tells equal monitors apart by it */
    e[21] = (NvU8)(mm / 10); e[22] = (NvU8)(mv / 10);
    d[0] = (NvU8)clk; d[1] = (NvU8)(clk >> 8);
    d[2] = (NvU8)t->h; d[3] = (NvU8)hb; d[4] = (NvU8)(t->h >> 8 << 4 | hb >> 8);
    d[5] = (NvU8)t->v; d[6] = (NvU8)vb; d[7] = (NvU8)(t->v >> 8 << 4 | vb >> 8);
    d[8] = (NvU8)hs; d[9] = (NvU8)hw; d[10] = (NvU8)((vs & 15) << 4 | (vw & 15));
    d[12] = (NvU8)mm; d[13] = (NvU8)mv; d[14] = (NvU8)(mm >> 8 << 4 | mv >> 8); d[17] = 0x1e;
    mk_memcpy(e + 72, name, 18);
    if (which) { mk_memcpy(e + 77, "Mock screen 1", 13); e[89] = (NvU8)('1' + which); }
    e[93] = e[111] = 0x10;
    if (mk_boot_arg("nvc_mock_edid_rates", 0) && clk <= 0x7fff) {       /* the monitor names 59.94 and twice the rate as well, as detailed timings */
        const NvU32 other[2] = { (clk * 1000 + 500) / 1001, clk * 2 };
        for (i = 0; i < 2; i++) { NvU8 *o = e + 90 + 18 * i; mk_memcpy(o, d, 18); o[0] = (NvU8)other[i]; o[1] = (NvU8)(other[i] >> 8); }
    }
    for (i = 0; i < 127; i++) sum += e[i];
    e[127] = (NvU8)-sum;
    out->edid_len = 128;
}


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

/* Several screens on the simulated card (nvc_heads=N): bit n of nvc_mock_screens = screen n has a monitor, bit 8+n = the card refuses it.
 * A boot-arg for the start, and in the running macOS `sysctl debug.nvc_mock_screens=N` plugs and pulls. */
static volatile NvU32 mock_screens, mock_word;      /* what counts now, and what was asked for last. Bit 30: not before the next wake */
static int mock_screens_set;
static void mock_changed(void)
{
    int h;
    if (mock_word >> 30 & 1) return;
    mock_screens = mock_word;
    for (h = 0; h < NVC_HEADS; h++) heads[h].mock_no = heads[h].mock_asked = 0;
    __sync_fetch_and_add(&plug_events, 1);
    mk_wakeup((void *)&plug_events, 1);
}

/* The made-up monitors of screens 1 to 3, each with a size of its own; their pictures lie in BAR1 at fixed places, 48 MB each. */
static const struct { NvU16 w, h, mm; } mock_size[NVC_HEADS] = { { 0, 0, 0 }, { 1920, 1080, 530 }, { 1280, 1024, 380 }, { 2560, 1440, 600 } };
enum { MOCK_FIRST = 64 << 20, MOCK_EACH = 48 << 20 };

static void mock_timing(nvc_timing *t, NvU32 w, NvU32 h)
{
    mk_memset(t, 0, sizeof(*t));
    t->mhz = 60000;
    t->h = w; t->h_sync_start = w + 48; t->h_sync_end = w + 80; t->h_total = w + 160;
    t->v = h; t->v_sync_start = h + 3; t->v_sync_end = h + 8; t->v_total = h + 45;
    t->pclk_hz = t->h_total * t->v_total * 60;
}

/* A made-up monitor's mode and EDID, as nvc_head_look says them. */
static void mock_monitor(struct head_state *hs, nvc_display *out, int any_size)
{
    const int h = (int)(hs - heads);
    if (h) mock_timing(&hs->mock_lit, mock_size[h].w, mock_size[h].h);
    out->shown = hs->mock_lit;
    if (h) mock_edid(out, mock_size[h].mm, h);
    else if (mk_boot_arg("nvc_mock_edid", 0)) mock_edid(out, (NvU32)mk_boot_arg("nvc_mock_edid", 0), 0);
    if (!any_size) mock_timing(&out->shown, hs->surf_w, hs->surf_h);        /* macOS goes on with the size it had chosen */
    modes_tell(&out->mode, out->shown.h, out->shown.v, &out->shown);
}

/* nvc_mock_swap=1: monitors that are swapped, on one screen too. Four bits a screen from bit 16 of nvc_mock_screens name the made-up monitor in its socket
 * (0: the screen's usual one). They answer as the modesetting core does, so the choice of the mode, the list and what is remembered are the real ones. */
static const struct { NvU16 w, h, mm; } mock_kind[16] = { { 0, 0, 0 }, { 1280, 1024, 380 }, { 1920, 1080, 530 }, { 2560, 1440, 600 }, { 3840, 2160, 610 }, { 5120, 2880, 600 },
    { 0, 0, 0 }, { 1920, 1080, 530 }, { 2560, 1440, 600 } };
enum { MOCK_5K = 5, MOCK_NO_EDID, MOCK_BAD_EDID, MOCK_SLOW_EDID, MOCK_ROOM = 68 << 20 };
static int mock_swap(void) { return mk_boot_arg("nvc_mock_swap", 0) == 1; }
static NvU32 mock_kind_of(const struct head_state *hs) { return mock_swap() ? mock_screens >> (16 + 4 * (hs - heads)) & 15 : 0; }

/* display: 1 + 16 x its kind + the screen */
static int mock_get_mode(struct NvKmsKapiDevice *dev, NvKmsKapiDisplay display, NvU32 i, struct NvKmsKapiDisplayMode *m, NvBool *valid, NvBool *preferred)
{
    static const NvU16 more[][2] = { { 2560, 1440 }, { 1920, 1080 }, { 1280, 1024 }, { 1280, 720 }, { 1024, 768 } };
    const NvU32 k = (display - 1) >> 4, w = mock_kind[k].w, h = mock_kind[k].h;
    nvc_timing t;
    NvU32 n;
    (void)dev;
    if (!w || k == MOCK_BAD_EDID || (k == MOCK_SLOW_EDID && heads[(display - 1) & 15].mock_asked < 3)) return 0;
    *valid = NV_TRUE; *preferred = !i;
    mock_timing(&t, w, h);
    if (i == 1) { t.mhz = 120000; t.pclk_hz *= 2; }
    for (n = 0; i > 1; n++) {
        if (n == sizeof(more) / sizeof(more[0])) return 0;
        if (more[n][0] < w && more[n][1] < h && !(--i - 1)) { mock_timing(&t, more[n][0], more[n][1]); break; }
    }
    mode_from(m, &t);
    return 1;
}

static NvBool mock_takes(struct NvKmsKapiDevice *dev, NvKmsKapiDisplay display, const struct NvKmsKapiDisplayMode *m) { (void)dev; (void)display; (void)m; return NV_TRUE; }

/* The EDID of the monitor in the socket now, and its sum as edid_sum's. */
static NvU32 mock_kind_edid(struct head_state *hs, nvc_display *out)
{
    const NvU32 k = mock_kind_of(hs), w = mock_kind[k].w;
    NvU32 i, sum = 2166136261u;
    NvU8 c = 0;
    out->edid_len = 0;
    if (!w || (k == MOCK_SLOW_EDID && hs->mock_asked < 3)) return 0;
    mock_timing(&out->shown, k == MOCK_5K ? 2560 : w, k == MOCK_5K ? 1440 : mock_kind[k].h);       /* one block has no room for the 5K timing */
    mock_edid(out, mock_kind[k].mm, 0);
    out->edid[10] = (NvU8)(2 + k);                          /* a product code of its own: macOS takes a monitor of a known kind for the known one */
    out->edid[12] = (NvU8)(k << 4 | (NvU32)(hs - heads));
    out->edid[89] = (NvU8)('0' + k);
    for (i = 0; i < 127; i++) c += out->edid[i];
    out->edid[127] = (NvU8)-c;
    if (k == MOCK_BAD_EDID) for (i = 20; i < 128; i++) out->edid[i] ^= (NvU8)(0x5a + i);
    for (i = 0; i < out->edid_len; i++) sum = (sum ^ out->edid[i]) * 16777619u;
    return sum;
}

static int next_mode(struct head_state *hs, NvKmsKapiDisplay display, NvU32 sum, int any_size, int tries, NvU32 keep_mhz);
static int mock_swap_look(struct head_state *hs, nvc_display *out, int any_size, NvU32 keep_mhz)
{
    const NvU32 k = mock_kind_of(hs);
    NvU32 sum;
    hs->mock_asked++;
    sum = mock_kind_edid(hs, out);
    if (!hs->dark && !hs->plug.gone && (!sum || sum == hs->lit_sum)) return 0;
    kapi.getDisplayMode = mock_get_mode;
    kapi.validateDisplayMode = mock_takes;
    if (!next_mode(hs, 1 + 16 * k + (NvU32)(hs - heads), sum, any_size, 0, keep_mhz)) { DLOG("display: mock: no mode for monitor %u on screen %d", k, (int)(hs - heads)); return 0; }
    say_mode(out, &hs->next.mode, hs->next.scaled ? hs->surf_w : hs->next.mode.timings.hVisible, hs->next.scaled ? hs->surf_h : hs->next.mode.timings.vVisible);
    hs->next_sum = sum;
    DLOG("display: mock: monitor %u on screen %d, EDID %u bytes: %ux%u%s", k, (int)(hs - heads), out->edid_len, out->shown.h, out->shown.v, hs->next.scaled ? ", scaled" : "");
    return 1;
}

/* nvc_head_look, _start and _light for the simulated card; plug_lock is held. */
static int mock_look(struct head_state *hs, nvc_display *out, int any_size, NvU32 keep_mhz)
{
    const int h = (int)(hs - heads), there = mock_screens >> h & 1;
    if (!there) {
        if (!hs->plug.gone && !hs->dark) {
            DLOG("display: mock: the monitor of screen %d is unplugged", h);
            hs->plug.gone = 1;
            if (heads_n > 1) { hs->dark = 1; hs->dark_flip_at = mk_now_ns(); mock_head_off(hs); }
        }
        return 0;
    }
    if (hs->mock_no || (!hs->dark && !hs->plug.gone && !mock_kind_of(hs))) return 0;
    if (!hs->mock_va) return 2;
    if (mock_kind_of(hs)) return mock_swap_look(hs, out, any_size, keep_mhz);
    mock_monitor(hs, out, any_size);
    return 1;
}

static int mock_refuses(struct head_state *hs)
{
    const int h = (int)(hs - heads);
    if (!(mock_screens >> (8 + h) & 1)) return 0;
    hs->mock_no = 1;
    DLOG("display: mock: no room on the card for the monitor of screen %d: it stays dark", h);
    return 1;
}

static int mock_light(struct head_state *hs, nvc_display *out)
{
    if (!hs->mock_va || mock_refuses(hs)) return -1;
    if ((hs != heads || mock_kind_of(hs)) && (out->mode.width != hs->surf_w || out->mode.height != hs->surf_h)) {
        hs->surf_pitch = out->mode.width * 4u;
        if (mock_swap()) mk_memset(hs->mock_va, 0, hs->surf_cap);
    }
    if (mock_kind_of(hs)) {
        hs->mock_lit = out->shown;
        hs->lit_sum = hs->next_sum;
        blind_looks = hs->lit_sum ? 0 : BLIND_LOOKS;
        if (hs == heads) mk_picture_on(hs->mock_va, hs->surf_pitch, out->mode.width, out->mode.height, NULL);
    }
    out->va = hs->mock_va;
    out->phys = mk_mapped_phys(hs->mock_va);
    out->pitch = hs->surf_pitch;
    out->size = hs->surf_cap + hs->mock_second;
    hs->surf_w = out->mode.width; hs->surf_h = out->mode.height;
    out->dark = 0;
    mock_head_on(hs, hs->surf_w, hs->surf_h, hs->surf_pitch, out->shown.mhz);
    __sync_synchronize();
    hs->dark = hs->plug.gone = 0;
    out->serial = __sync_add_and_fetch(&hs->display_serial, 1);
    DLOG("display: mock: screen %d lit, %ux%u, for a monitor that came later", (int)(hs - heads), out->mode.width, out->mode.height);
    return 0;
}

static int mock_head_start(struct head_state *hs, nvc_display *out)
{
    const int h = (int)(hs - heads);
    const NvU32 most_w = mock_size[h].w > 1920 ? mock_size[h].w : 1920, most_h = mock_size[h].h > 1080 ? mock_size[h].h : 1080;
    const NvU64 one = mock_swap() ? DARK_CAP : ((NvU64)most_w * 4 * most_h + 0xffff) & ~0xffffULL;
    const NvU64 off = mock_swap() ? 80ULL * (1 << 20) + (NvU64)(h - 1) * MOCK_ROOM : MOCK_FIRST + (NvU64)(h - 1) * MOCK_EACH;
    const NvU64 second = mk_boot_arg("nvc_pipeflip", 0) == 1 ? one : 0;
    nvc_dev *d = nvc_the_dev;
    mk_memset(out, 0, sizeof(*out));
    hs->dark = out->dark = 1;
    if (!d) return -1;
    if (off + one + second > d->desc.bar[1].size || !(hs->mock_va = mk_map_phys(d->desc.bar[1].phys + off, one + second, MK_CACHE_WC))) {
        DLOG("display: mock: no memory for screen %d", h);
        hs->mock_no = 1;
        return -1;
    }
    hs->mock_second = second;
    mk_memset(hs->mock_va, 0, one + second);
    hs->surf_cap = one;
    DLOG("display: mock: screen %d, surface at BAR1 offset 0x%llx, %llu bytes", h, (unsigned long long)off, (unsigned long long)one);
    hs->surf_align = 256;
    if (mock_screens >> h & 1) {
        int there = 1;
        if (mock_kind_of(hs)) there = mock_swap_look(hs, out, 1, 0);
        else mock_monitor(hs, out, 1);
        if (there && !mock_light(hs, out)) return 0;
    }
    /* as display_start: 1920x1080 for nobody */
    mk_memset(out, 0, sizeof(*out));
    mock_timing(&out->shown, 1920, 1080);
    modes_tell(&out->mode, 1920, 1080, &out->shown);
    hs->surf_w = 1920; hs->surf_h = 1080; hs->surf_pitch = 1920 * 4;
    out->va = hs->mock_va; out->phys = mk_mapped_phys(hs->mock_va); out->pitch = hs->surf_pitch; out->size = one;
    out->dark = 1;
    out->serial = __sync_add_and_fetch(&hs->display_serial, 1);
    return 0;
}

int nvc_mock_display_start(nvc_display *out)
{
    struct head_state *hs = heads;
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
    if (mock_swap() && size < DARK_CAP) size = DARK_CAP;        /* as display_start */
    hs->mock_second = mk_boot_arg("nvc_pipeflip", 0) == 1 ? size : 0;
    size += hs->mock_second;
    off = mk_boot_arg("nvc_mock_surface", 0);
    if (off == 1) off = 0;      /* over the boot screen: a mock that only knows the firmware's place shows it too */
    else if (!off) off = (sc.base - bar1 + (NvU64)sc.pitch * sc.height + 0xffff) & ~0xffffULL;
    if (nvc_mock_at("surface")) { DFAIL("display: mock: injected failure at stage surface"); goto done; }
    if (off + size > bsize) {
        DFAIL("display: mock: surface at BAR1+0x%llx (%llu bytes) not usable in a BAR1 of %llu bytes",
              (unsigned long long)off, (unsigned long long)size, (unsigned long long)bsize);
        goto done;
    }
    hs->mock_va = mk_map_phys(bar1 + off, size, MK_CACHE_WC);
    if (!hs->mock_va) { DFAIL("display: mock: mapping the surface failed"); goto done; }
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
        volatile NvU32 *p = hs->mock_va;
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
        mk_memset(hs->mock_va, 0, size);
        __asm__ volatile("sfence" ::: "memory");
        hs->panic_surf.pitch = pitch; hs->panic_surf.width = w; hs->panic_surf.height = h;
        hs->panic_surf.va = hs->mock_va;
        mk_picture_on(hs->mock_va, pitch, w, h, NULL);
    }

    STEP("mock: mode set");
    if (!plug_lock) plug_lock = mk_mutex_alloc();
    if (nvc_heads() > 1 || mock_swap()) {
        struct head_state *g;
        if (!wait_lock) wait_lock = mk_mutex_alloc();
        plug_over = 0;
        heads_n = nvc_heads();
        for (g = heads; g < heads + NVC_HEADS; g++) { plug_init(&g->plug, -1); g->mock_no = 0; g->dark = g != heads; }
        if (!mock_screens_set++) mock_word = (NvU32)mk_boot_arg("nvc_mock_screens", 1);
        mock_word &= 0xbfffffffu;
        mock_screens = mock_word;
        mk_test_switch("nvc_mock_screens", &mock_word, mock_changed);
    }
    if (nvc_mock_at("modeset")) { DFAIL("display: mock: injected failure at stage modeset"); goto done; }
    mock_timing(&out->shown, w, h);
    hs->mock_lit = out->shown;
    hs->surf_w = w; hs->surf_h = h; hs->surf_pitch = pitch; hs->surf_cap = size - hs->mock_second;
    mock_head_on(hs, w, h, pitch, out->shown.mhz);
    modes_tell(&out->mode, w, h, &out->shown);
    if (mk_boot_arg("nvc_mock_edid", 0)) mock_edid(out, (NvU32)mk_boot_arg("nvc_mock_edid", 0), 0);
    hs->surf_align = 256;
    if (mock_swap() && !(mock_screens & 1)) {           /* nobody there: as display_start */
        mock_timing(&out->shown, 1920, 1080);
        modes_tell(&out->mode, 1920, 1080, &out->shown);
        hs->mock_lit = out->shown;
        hs->surf_w = 1920; hs->surf_h = 1080; hs->surf_pitch = pitch = 1920 * 4;
        hs->dark = out->dark = 1;
        mock_head_off(hs);
        DLOG("display: mock: no monitor: 1920x1080 for nobody until one comes");
    } else if (mock_kind_of(hs)) {
        hs->dark = 1;
        if (mock_swap_look(hs, out, 1, 0)) {
            hs->surf_w = out->mode.width; hs->surf_h = out->mode.height; hs->surf_pitch = pitch = hs->surf_w * 4u;
            hs->mock_lit = out->shown;
            hs->lit_sum = hs->next_sum;
            mock_head_on(hs, hs->surf_w, hs->surf_h, pitch, out->shown.mhz);
        }
        hs->dark = 0;
    }
    if (mock_swap()) mk_picture_on(hs->mock_va, pitch, hs->surf_w, hs->surf_h, NULL);
    out->va = hs->mock_va;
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

/* ---- which monitor belongs to which of macOS's screens (more than one: nvc_heads) ---- */

/* The socket belongs to another screen: its monitor is lit there, is about to be, or was until it was pulled or the PC slept. */
static int socket_taken(const struct head_state *hs, int i)
{
    const struct head_state *g;
    for (g = heads; g < heads + heads_n; g++)
        if (g != hs && ((g->kmem && (g->plug.lit == i || (g->next_ok && g->next.at == i))) || (g->home == i + 1 && (g->dark || !g->kmem)))) return 1;
    return 0;
}

/* The card's head for the monitor in socket at; there: the sockets with a monitor. -1: every head it could have shows another one. */
static int head_for(const struct head_state *hs, NvU32 mask, const NvKmsKapiDisplay *displays, const unsigned char *there, int n, int at)
{
    struct NvKmsKapiStaticDisplayInfo st;
    unsigned free = ~0u, others[PLUG_MAX];
    int i, m = 0;
    const struct head_state *g;
    if (heads_n < 2) return __builtin_ctz(mask);
    for (g = heads; g < heads + heads_n; g++) if (g != hs && g->kmem) {
        if (!g->dark) free &= ~(1u << g->khead);
        if (g->next_ok) free &= ~(1u << g->next.head);
    }
    for (i = 0; i < n && m < PLUG_MAX; i++) {
        int lit = i == at || !there[i];
        for (g = heads; g < heads + heads_n && !lit; g++) lit = g != hs && g->kmem && !g->dark && g->plug.lit == i;
        mk_memset(&st, 0, sizeof(st));
        if (!lit && kapi.getStaticDisplayInfo(kdev, displays[i], &st) && st.headMask) others[m++] = st.headMask;
    }
    return heads_pick(mask, free, hs->kmem && !hs->dark ? (int)hs->khead : -1, others, m);
}

/* No room for this monitor: no other screen that is free asks for it either, until some monitor was pulled or plugged in. */
static void leave_dark(int at)
{
    struct head_state *g;
    for (g = heads + 1; g < heads + heads_n; g++) g->plug.tries[at] = PLUG_TRIES;
}

static void display_stop(void);
static void head_free(struct head_state *hs);
/* Several screens: the socket for this one, + 1, with its monitor asked last; 0: none. The one it had before, else the first that is nobody's. */
static int start_socket(struct head_state *hs, const NvKmsKapiDisplay *displays, NvU32 n, struct NvKmsKapiDynamicDisplayParams *dyn,
                        struct NvKmsKapiStaticDisplayInfo *st, int *head)
{
    unsigned char there[16];
    int i, pass;
    for (i = 0; i < (int)n; i++) there[i] = (unsigned char)ask_display(displays[i], dyn);
    for (pass = 0; pass < 2; pass++) for (i = 0; i < (int)n; i++) {
        if (!there[i] || hs->plug.tries[i] >= PLUG_TRIES || (!pass && hs->home != i + 1) || socket_taken(hs, i)) continue;
        mk_memset(st, 0, sizeof(*st));
        if (!kapi.getStaticDisplayInfo(kdev, displays[i], st) || !st->headMask) continue;
        if ((*head = head_for(hs, st->headMask, displays, there, (int)n, i)) < 0) {
            DLOG("display: the monitor in socket %d (0x%x) could only have heads that show others: it stays dark", i, displays[i]);
            leave_dark(i);
            continue;
        }
        if (ask_display(displays[i], dyn)) return i + 1;
    }
    return 0;
}

/* The first screen starts the card's display with it; the others come after it, one by one, each with a mode set of its own: whatever
 * NVKMS says to them, what is lit stays as it is. */
static int display_start(struct head_state *hs, nvc_display *out)
{
    struct NvKmsKapiAllocateDeviceParams ap;
    struct NvKmsKapiDeviceResourcesInfo *res = NULL;
    struct NvKmsKapiDynamicDisplayParams *dyn = NULL;
    struct NvKmsKapiStaticDisplayInfo st;
    struct NvKmsKapiConnectorInfo conn;
    struct NvKmsKapiDisplayMode best;
    struct NvKmsKapiAllocateMemoryParams mp;
    struct NvKmsKapiCreateSurfaceParams sp;
    struct NvKmsKapiRequestedModeSetConfig *req = NULL;
    struct NvKmsKapiModeSetReplyConfig *reply = NULL;
    NvKmsKapiDisplay displays[16];
    NvU32 ndisp = 16, i, pitch, align;
    NvU64 size, least, most, total, t0 = mk_now_ns();
    NvU8 compressible = 0;                  /* in: no compression wanted; out: what RM gave. Never NULL. */
    int found = 0, rc = -1, head = 0;
    const int first = hs == heads;
    int found_at = -1;

    mk_memset(out, 0, sizeof(*out));
    mk_stack_mark();
    nvc_steps_begin();
    if (nvc_the_dev && !nvc_the_dev->bar1_ok && mk_boot_arg("nvc_bar1check", 1)) {
        DFAIL("display: not started: CPU writes to video memory through BAR1 did not read back");
        goto done;
    }
    if (!first && (!kdev || hs >= heads + heads_n)) goto done;
    /* Each step is a breadcrumb (a record write that the drive has flushed); every RM call the modesetting core makes
     * is traced in check.c. */
    if (first) {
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
    }
    STEP("resources");

    res = mk_alloc(sizeof(*res));
    dyn = mk_alloc(sizeof(*dyn));
    req = mk_alloc(sizeof(*req));
    reply = mk_alloc(sizeof(*reply));
    if (!res || !dyn || !req || !reply) goto done;
    if (!kapi.getDeviceResourcesInfo(kdev, res)) { DFAIL("display: getDeviceResourcesInfo failed"); goto done; }
    DLOG("display: %u heads, %u connectors, pitch alignment %u, vidmem %u", res->numHeads, res->numConnectors,
           res->caps.pitchAlignment, res->caps.hasVideoMemory);
    if (first) {
        struct head_state *g;
        for (g = heads + 1; g < heads + NVC_HEADS; g++) { plug_init(&g->plug, -1); g->dark = 1; g->next_ok = 0; }
    }
    if (first) heads_n = res->numHeads && (NvU32)nvc_heads() > res->numHeads ? (int)res->numHeads : nvc_heads();
    if (first) olut_caps(res);

    /* the first connected display, its EDID and its preferred mode */
    STEP("reading the monitor (EDID)");
    if (!kapi.getDisplays(kdev, &ndisp, displays)) { DFAIL("display: getDisplays failed"); goto done; }
#ifdef NVC_TEST_MONITOR
    testmon_choose(displays, ndisp);
#endif
    if (heads_n > 1) {
        found = start_socket(hs, displays, ndisp, dyn, &st, &head);
        i = (NvU32)found;                               /* as after the loop below: one more than the socket */
        if (found) hs->kdisplay = displays[found - 1];
        if (found) hs->khead = (NvU32)head;
    } else for (i = 0; i < ndisp && !found; i++) {
        if (!ask_display(displays[i], dyn)) continue;
        mk_memset(&st, 0, sizeof(st));
        if (!kapi.getStaticDisplayInfo(kdev, displays[i], &st) || !st.headMask) continue;
        hs->kdisplay = displays[i];
        hs->khead = (NvU32)__builtin_ctz(st.headMask);
        found = 1;
    }
    align = res->caps.pitchAlignment ? res->caps.pitchAlignment : 256;
    hs->dark = !found;
    found_at = found ? (int)i - 1 : -1;
    if (first) plug_init(&hs->plug, found_at);
    if (found) {
        say_edid(out, dyn);
        hs->lit_sum = edid_sum(dyn);
        DLOG("display: monitor 0x%x on head %u, EDID %u bytes", hs->kdisplay, hs->khead, dyn->edid.bufferSize);
        found = choose_mode(hs->kdisplay, align, hs->cap_first ? hs->cap_first : ~0ULL, 0, 0, 0, &best);
        if ((!found && hs->cap_first) || found == 4) {
            DLOG(found ? "display: this monitor names no mode: it is lit later, scaled" : "display: no mode of this monitor fits into the memory macOS knows: it is lit later, scaled");
            hs->lit_sum = 0;
            hs->dark = 1;
            found_at = -1;
            if (first) plug_init(&hs->plug, -1);
            cta_1080p60(&best);
            goto surface;
        }
        if (!found) { DFAIL("display: no valid mode"); goto done; }
        mk_memset(&conn, 0, sizeof(conn));
        conn.type = NVKMS_CONNECTOR_TYPE_UNKNOWN;
        if (!kapi.getConnectorInfo(kdev, st.connectorHandle, &conn)) conn.type = NVKMS_CONNECTOR_TYPE_UNKNOWN;
        DLOG("display: %s mode %ux%u, %u.%03u Hz, %u kHz pixel clock, connector %s%s",
             found == 3 ? "1080p60" : found == 2 ? "preferred" : "largest",
             best.timings.hVisible, best.timings.vVisible, best.timings.refreshRate / 1000, best.timings.refreshRate % 1000,
             best.timings.pixelClockHz / 1000, NvKmsConnectorTypeString(conn.type),
             conn.type == NVKMS_CONNECTOR_TYPE_HDMI && best.timings.pixelClockHz > 340000000 ?
             ", above 340 MHz: needs HDMI 2.0 scrambling" : "");
    } else {
        /* The PC was started with its monitor off or unplugged. macOS needs a display to draw the login screen on, and one that comes later is lit
         * with what is there then: the pictures are made as always, in surfaces no head shows. */
        if (first) DLOG("display: no monitor in any of %u sockets: 1920x1080 for nobody until one comes", ndisp);
        else DLOG("display: no monitor for screen %d: 1920x1080 for nobody until one comes", (int)(hs - heads));
        hs->lit_sum = 0;
        cta_1080p60(&best);
    }

surface:
    /* the surface: X8R8G8B8, pitch layout, in video memory */
    STEP("surface in video memory");
    pitch = plug_pitch(best.timings.hVisible, best.timings.vVisible, align, ~0ULL);
    if (!pitch) { DFAIL("display: no surface for %ux%u", best.timings.hVisible, best.timings.vVisible); goto done; }
    size = ((NvU64)pitch * best.timings.vVisible + 0xffff) & ~0xffffULL;
    /* The memory stays where it is for the whole run (WindowServer and the display pipe have it mapped), so there is room for a 4K monitor that may come later */
    least = size;
    if (!hs->dark) size = most_bytes(hs->kdisplay, align, size);           /* macOS may choose a larger one later */
    if (hs->cap_first >= least) size = hs->cap_first;
    most = size;
    if (!hs->cap_first && size < DARK_CAP) size = DARK_CAP;
again:
    /* nvc_pipeflip: a second surface behind the first, for pictures made while the other is shown */
    total = mk_desktop_offered() && mk_boot_arg("nvc_pipeflip", 1) == 1 ? 2 * size : size;
    mk_memset(&mp, 0, sizeof(mp));
    mp.layout = NvKmsSurfaceMemoryLayoutPitch;
    mp.type = NVKMS_KAPI_ALLOCATION_TYPE_SCANOUT;
    mp.size = total;
    mp.useVideoMemory = NV_TRUE;
    mp.noDisplayCaching = NV_TRUE;          /* the CPU draws into it while it is shown */
    mp.compressible = &compressible;        /* written without a check (nvKmsKapiAllocateVideoMemory) */
    hs->kmem = kapi.allocateMemory(kdev, &mp);
    if (hs->kmem && size > least && !map_surfaces(hs, size, total)) {
        kapi.freeMemory(kdev, hs->kmem);                /* BAR1 may be as small as 256 MB */
        hs->kmem = NULL;
        hs->kmem_va = NULL;
    }
    if (!hs->kmem && size > least) {
        DLOG("display: no %llu bytes for %s: only as much as is shown now", (unsigned long long)total, size > most ? "a 4K monitor that may come" : "the largest mode");
        size = size > most ? most : least;
        goto again;
    }
    if (!hs->kmem) { DFAIL("display: allocateMemory (%llu bytes) failed", (unsigned long long)total); goto done; }
    DLOG("display: surface memory allocated: %llu bytes, pitch %u, compressible %u", (unsigned long long)total, pitch,
         compressible);
    STEP("mapping the surface");
    if (!hs->kmem_va && !map_surfaces(hs, size, total)) {
        DFAIL("display: screen %d: no room in BAR1 for %llu bytes", (int)(hs - heads), (unsigned long long)size); goto done;
    }
    out->phys = mk_mapped_phys(hs->kmem_va);
    DLOG("display: surface mapped at %p, physical 0x%llx", hs->kmem_va, (unsigned long long)out->phys);
    if (!out->phys) { DFAIL("display: the surface's mapping is not a BAR1 range we know"); goto done; }

    STEP("test writes to the surface");
    /* The CPU's writes must land and be what the head reads: write a pattern through the mapping, read it back
     * (on another PC, writes far into a large BAR1 were lost). Then clear to black. */
    {
        volatile NvU32 *p = hs->kmem_va;
        const NvU64 there = hs->second_far ? size : total;
        NvU64 n = there / 4, k, bad = 0;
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
        mk_memset(hs->kmem_va, 0, there);
        __asm__ volatile("sfence" ::: "memory");
        DLOG("display: surface cleared (last word reads 0x%08x)", p[n - 1]);
        hs->panic_surf.pitch = pitch; hs->panic_surf.width = best.timings.hVisible; hs->panic_surf.height = best.timings.vVisible;
        hs->panic_surf.va = hs->kmem_va;
        if (first) mk_picture_on(hs->kmem_va, pitch, hs->panic_surf.width, hs->panic_surf.height, NULL);
    }

    mk_memset(&sp, 0, sizeof(sp));
    sp.planes[0].memory = hs->kmem;
    sp.planes[0].offset = 0;
    sp.planes[0].pitch = pitch;
    sp.width = best.timings.hVisible;
    sp.height = best.timings.vVisible;
    sp.format = NvKmsSurfaceMemoryFormatX8R8G8B8;
    STEP("surface object");
    hs->ksurf = kapi.createSurface(kdev, &sp);
    if (!hs->ksurf) { DFAIL("display: createSurface failed"); goto done; }
    DLOG("display: surface object made");
    if (total > size) {
        sp.planes[0].offset = size;
        hs->ksurf2 = kapi.createSurface(kdev, &sp);
        hs->surf2_off = size;
        /* asked for before the mode set, which arms the display's completion notice */
        if (hs->ksurf2 && (!kapi.declareEventInterest || !kapi.declareEventInterest(kdev, plug_mask | 1u << NVKMS_EVENT_TYPE_FLIP_OCCURRED))) {
            DLOG("display: no flip events");
            kapi.destroySurface(kdev, hs->ksurf2);
            hs->ksurf2 = NULL;
        }
        DLOG("display: second surface %s", hs->ksurf2 ? "made" : "refused: pictures go into the one that is shown");
    }

    /* NVKMS reports only what was asked for */
    if (first && !hs->ksurf2 && (!kapi.declareEventInterest || !kapi.declareEventInterest(kdev, plug_mask)))
        DLOG("display: no reports about monitors: looking now and then only");
    if (!hs->cap_first) hs->cap_first = size;
    if (!hs->dark && !hs->lit_sum) blind_looks = BLIND_LOOKS;
    hs->surf_cap = size; hs->surf_w = sp.width; hs->surf_h = sp.height; hs->surf_pitch = pitch; hs->surf_align = align;
    hs->shown2 = 0; hs->next_ok = 0;
    hs->flip_req = mk_alloc(sizeof(*hs->flip_req));              /* also without a second surface: for the colour table */
    if (hs->flip_req) mk_memset(hs->flip_req, 0, sizeof(*hs->flip_req));

    /* light the head */
    STEP("mode set");
    if (hs->dark) {
        hs->dark_flip_at = 0;
    } else {
        if (!set_mode(hs, req, reply, hs->khead, hs->kdisplay, &best, hs->ksurf, hs->surf_w, hs->surf_h, NV_TRUE)) {
            if (first) { DFAIL("display: mode set failed (flip result %d)", (int)reply->flipResult); goto done; }
            /* most likely too much for the card beside what is lit: not again before some monitor was pulled or plugged in */
            DLOG("display: no room on the card for the monitor in socket %d (0x%x) beside the others (%d): it stays dark", found_at, hs->kdisplay, (int)reply->flipResult);
            hs->dark = 1;
            hs->dark_flip_at = 0;
            leave_dark(found_at);
        } else if (hs->flip_req) arm_flips(hs, req, hs->khead);
    }

    say_mode(out, &best, best.timings.hVisible, best.timings.vVisible);
    out->va = hs->kmem_va;
    out->pitch = pitch;
    out->size = size;
    if (hs->dark) DLOG("display: %ux%u without a monitor, surface 0x%llx pitch %u (%llu ms)", out->mode.width, out->mode.height,
                   (unsigned long long)out->phys, pitch, (unsigned long long)ms_since(t0));
    else DLOG("display: lit %ux%u on head %u, surface 0x%llx pitch %u (%llu ms)", out->mode.width, out->mode.height,
              hs->khead, (unsigned long long)out->phys, pitch, (unsigned long long)ms_since(t0));
    out->dark = hs->dark;
    out->serial = __sync_add_and_fetch(&hs->display_serial, 1);
    if (!hs->dark) hs->home = found_at + 1;
    if (!first && !hs->dark) plug_tried(&hs->plug, found_at, 1, now_ms());
    plug_own = mk_now_ns() + PLUG_OWN_NS;
    if (first) plug_which = 0;
    rc = 0;

done:
    nvc_steps_end();
    /* the surface is lit: from here the time limit must not put BAR1 back any more */
    if (!rc && first && !nvc_start_done()) { DFAIL("display: lit after the time limit: undone"); rc = -1; }
    if (res) mk_free(res, sizeof(*res));
    if (dyn) mk_free(dyn, sizeof(*dyn));
    if (req) mk_free(req, sizeof(*req));
    if (reply) mk_free(reply, sizeof(*reply));
    if (rc && !first) {
        head_free(hs);
        hs->dark = 1;
        if (found_at >= 0) {
            DLOG("display: no memory on the card for the monitor in socket %d (0x%x) beside the others: it stays dark", found_at, hs->kdisplay);
            leave_dark(found_at);
        }
    } else if (rc) {
        nvc_stage("display: undoing the display start");
        display_stop();
        mk_trace_pin("stack: the display start and its undoing left at least %u bytes never used", mk_stack_low());
        nvc_display_failed();
    }
    return rc;
}

int nvc_display_start(nvc_display *out)
{
    int rc;
    if (nvc_mock()) return nvc_mock_display_start(out);
    if (!plug_lock) plug_lock = mk_mutex_alloc();
    if (!wait_lock) wait_lock = mk_mutex_alloc();
    if (!wait_lock || !plug_take()) { nvc_display_failed(); return -1; }
    plug_over = 0;
    plug_own = ~0ULL;
    rc = display_start(heads, out);
    plug_give();
    return rc;
}

/* One more screen, after nvc_display_start: 1 to nvc_heads() - 1. 0: it has its memory, and is lit, or dark (out->dark):
 * no monitor for it, or no room for that. Otherwise there is no memory for it, and nothing has changed for the others. */
int nvc_head_start(int head, nvc_display *out)
{
    int rc;
    if (head < 1 || head >= heads_n || heads[head].kmem || !plug_take()) return -1;
    plug_own = ~0ULL;
    rc = plug_over || heads[head].mock_va ? -1 : nvc_mock() ? mock_head_start(heads + head, out) : display_start(heads + head, out);
    plug_own = mk_now_ns() + PLUG_OWN_NS;
    plug_give();
    return rc;
}

/* The lit surface's memory object, to be duplicated (accel.c). 0: nothing is lit. */
int nvc_head_memory(int head, NvU32 *hClient, NvU32 *hMem, uint64_t *size)
{
    struct head_state *hs = heads + head;
    if (!kdev || !hs->kmem || !hs->ksurf) return 0;
    NvU64 bytes = 0;
    nvc_kapi_memory(kdev, hs->kmem, hClient, hMem, &bytes);
    *size = bytes;
    return 1;
}

/* The second surface's offset from the first, in the memory and (nvc_head_second_near) in the mapping. 0: there is none. */
uint64_t nvc_head_second(int head) { struct head_state *hs = heads + head; return hs->mock_va ? hs->mock_second : kdev && hs->ksurf2 && hs->flip_req ? hs->surf2_off : 0; }

/* 1: the processor can draw into the second one too */
int nvc_head_second_near(int head) { return nvc_head_second(head) && !heads[head].second_far; }

/* Asleep the flip only says what the wake has to show, and counts as done: whoever draws the desktop does not take it for a card that refuses. */
static int asleep_flip(struct head_state *hs, int second)
{
    if (!plug_asleep) return -1;
    hs->shown2 = second;
    hs->dark_flip_at = mk_now_ns();
    return 0;
}

/* Shows the first (0) or second (1) surface from the next vertical blank on. Returns before that. 0: accepted. */
int nvc_head_flip(int head, int second)
{
    struct head_state *hs = heads + head;
    struct NvKmsKapiModeSetReplyConfig *reply;
    int ok;
    if (hs->mock_va) { flip_test(hs); mock_head_of(hs)->second = second; hs->mock_flip_at = mk_now_ns(); return 0; }
    if (!nvc_head_second(head) || !(reply = mk_alloc(sizeof(*reply)))) return -1;
    mk_memset(reply, 0, sizeof(*reply));
    if (!plug_take()) { mk_free(reply, sizeof(*reply)); return asleep_flip(hs, second); }
    if (!nvc_head_second(head)) { ok = 0; goto out; }
    if (hs->dark) {
        flip_test(hs);
        hs->dark_flip_at = mk_now_ns();
        ok = 1;
        goto shown;
    }
    hs->flip_req->headRequestedConfig[hs->flip_head].layerRequestedConfig[NVKMS_KAPI_LAYER_PRIMARY_IDX].config.surface = second ? hs->ksurf2 : hs->ksurf;
    flip_test(hs);
    __sync_fetch_and_add(&hs->flips_asked, 1);              /* before the request: the event may come at once */
    ok = kapi.applyModeSetConfig(kdev, hs->flip_req, reply, NV_TRUE) && reply->flipResult == NV_KMS_FLIP_RESULT_SUCCESS;
    if (!ok) __sync_fetch_and_sub(&hs->flips_asked, 1);     /* refused: no report will come for it */
shown:
    if (ok) {
        hs->shown2 = second;
        hs->panic_surf.va = second && hs->second_far ? NULL : (NvU8 *)hs->kmem_va + (second ? hs->surf2_off : 0);
    }
out:
    plug_give();
    mk_free(reply, sizeof(*reply));
    return ok ? 0 : -1;
}

/* 1: the last flip has not happened yet, 0: it has, -1: there is no second surface */
int nvc_head_flip_pending(int head)
{
    struct head_state *hs = heads + head;
    if (!nvc_head_second(head)) return -1;
    if (hs->flip_held && mk_now_ns() < hs->flip_held) return 1;
    if (hs->mock_va || hs->dark) return mk_now_ns() - (hs->mock_va ? hs->mock_flip_at : hs->dark_flip_at) < 16000000ULL;
    return hs->flips_done != hs->flips_asked;
}

/* The last flip's report counts as lost. Should it come after all, the next flip counts as happened too early: one picture
 * may tear. */
void nvc_head_flip_forget(int head)
{
    struct head_state *hs = heads + head;
    hs->flip_held = 0;
    hs->flips_done = hs->flips_asked;
}

/* ---- monitors that come and go (src/kext/fb.cpp, plugWatch) ---- */

/* Until NVKMS has reported a change and it is quiet again (1), us microseconds at most (0), or nvc_display_leave (0). The reports come without
 * a lock (NVKMS waits for them when it is stopped), so a wakeup may be missed: never asleep for more than a second. */
int nvc_display_wait(uint64_t us)
{
    const NvU64 t0 = mk_now_ns();
    int told = 0;
    if (!wait_lock) { mk_sleep_ms((NvU32)(us / 1000)); return 0; }
    mk_mutex_lock(wait_lock);
    while (!plug_over) {
        const NvU64 gone = (mk_now_ns() - t0) / 1000;
        const int ms = plug_settle(&bunch, plug_events, now_ms());
        NvU64 nap = ms > 0 ? (NvU64)ms * 1000 : us > gone ? us - gone : 0;
        if (ms < 0) { told = 1; break; }
        if (blind_looks > 0 && gone >= BLIND_US) { blind_looks--; told = 1; break; }
        if (!nap) break;
        mk_mutex_sleep(wait_lock, (void *)&plug_events, nap < 1000000 ? nap : 1000000);
    }
    mk_mutex_unlock(wait_lock);
    return told;
}

/* A look although NVKMS has reported nothing: a report can be lost, and while the picture moves nobody looks by himself. The look is the same
 * one, on nvc_display_wait's thread, but it also sees that the monitor in the lit socket is another one; a monitor that is lit and still the same stays as it is. */
void nvc_display_ask(void)
{
    __sync_lock_test_and_set(&plug_asked, 1);
    __sync_fetch_and_add(&plug_events, 1);
    mk_wakeup((void *)&plug_events, 1);
}

/* The driver is leaving: nvc_display_wait returns, and nothing is looked at or lit any more. */
void nvc_display_leave(void)
{
    plug_over = 1;
    mk_wakeup((void *)&plug_events, 1);
}

int nvc_head_seen(int head) { struct head_state *hs = heads + head; return !hs->dark && !hs->plug.gone && !hs->plug.late; }
uint32_t nvc_head_serial(int head) { struct head_state *hs = heads + head; return hs->display_serial; }

/* No monitor on this screen's head any more. Until another one is lit nobody reports its flips. */
static void head_off(struct head_state *hs)
{
    struct NvKmsKapiRequestedModeSetConfig *req = mk_alloc(sizeof(*req));
    struct NvKmsKapiModeSetReplyConfig *reply = mk_alloc(sizeof(*reply));
    if (req && reply) {
        mk_memset(req, 0, sizeof(*req));
        mk_memset(reply, 0, sizeof(*reply));
        req->headsMask = 1u << hs->khead;
        req->headRequestedConfig[hs->khead].flags.activeChanged = req->headRequestedConfig[hs->khead].flags.displaysChanged = NV_TRUE;
        plug_own = ~0ULL;
        if (!kapi.applyModeSetConfig(kdev, req, reply, NV_TRUE)) DLOG("display: head %u stays on", hs->khead);
        plug_own = mk_now_ns() + PLUG_OWN_NS;
    }
    hs->dark = 1;
    hs->dark_flip_at = mk_now_ns();
    if (req) mk_free(req, sizeof(*req));
    if (reply) mk_free(reply, sizeof(*reply));
}

/* What to light a monitor with, into hs->next. Another one than the one lit last (sum: of its EDID) gets its own size, or the one chosen for it before; the
 * same one, one that can't say what it is, and one for which that failed twice get the size there is, scaled if they have no such mode. 0: nothing suits. */
static int next_mode(struct head_state *hs, NvKmsKapiDisplay display, NvU32 sum, int any_size, int tries, NvU32 keep_mhz)
{
    struct NvKmsKapiDisplayMode *m = &hs->next.mode, other;
    const NvU32 align = hs->surf_align;
    const NvU64 cap = hs->surf_cap;
    hs->next.scaled = 0;
    if (tries < 2 && (any_size || (sum && sum != hs->lit_sum))) {
        const plug_choice *c = tries ? NULL : plug_recall(choices, sum, &choices_used);
        int r;
        if (c && choose_mode(display, align, cap, c->w, c->h, c->mhz, m)) return 1;
        r = choose_mode(display, align, cap, 0, 0, 0, m);
        /* its preferred one is too large for the memory and the largest that isn't is smaller than what is shown now: rather that, scaled */
        if (r == 1 && (NvU64)m->timings.hVisible * m->timings.vVisible < (NvU64)hs->surf_w * hs->surf_h && choose_mode(display, align, ~0ULL, 0, 0, 0, &other) == 2) r = 0;
        if (r == 1 || r == 2) return 1;
    }
    if (choose_mode(display, align, cap, hs->surf_w, hs->surf_h, tries ? 0 : keep_mhz, m)) return 1;
    return hs->next.scaled = choose_mode(display, align, ~0ULL, 0, 0, 0, m) != 0;
}

/* What was chosen for the monitor that is lit now. 0: nothing. */
int nvc_head_chosen(int head, uint32_t *w, uint32_t *h, uint32_t *mhz)
{
    const plug_choice *c;
    if (!plug_take()) return 0;
    if ((c = plug_recall(choices, heads[head].lit_sum, &choices_used))) { *w = c->w; *h = c->h; *mhz = c->mhz; }
    plug_give();
    return c != NULL;
}

/* Looks at every socket. 1: a monitor is to be lit (nvc_display_light), out says with which mode and EDID;
 * next_mode chooses it; any_size: its own size also for a monitor that is the one lit last, or can't say which it is. keep_mhz: the rate somebody
 * chose, for a monitor that comes back; not again when lighting it has failed.
 * 2: one for a screen that has no memory yet: nvc_head_start. 0: nothing to do. */
int nvc_head_look(int head, nvc_display *out, int any_size, uint32_t keep_mhz)
{
    struct head_state *hs = heads + head;
    struct NvKmsKapiDynamicDisplayParams *dyn;
    struct NvKmsKapiStaticDisplayInfo st;
    NvKmsKapiDisplay displays[PLUG_MAX];
    struct head_state *g;
    unsigned char there[PLUG_MAX], mine[PLUG_MAX];
    NvU32 n = PLUG_MAX, i, which;
    int at, gone, to, asked, rc = 0;

    if (!plug_lock || (hs->mock_va && heads_n < 2 && !mock_swap()) || !(dyn = mk_alloc(sizeof(*dyn)))) return 0;
    mk_memset(out, 0, sizeof(*out));
    if (!plug_take()) { mk_free(dyn, sizeof(*dyn)); return 0; }
    if (nvc_mock()) { rc = !plug_over && head < heads_n && (heads_n > 1 || mock_swap()) ? mock_look(hs, out, any_size, keep_mhz) : 0; goto out; }
    hs->next_ok = 0;
    if (plug_over || !kdev || (!hs->ksurf && hs == heads) || hs >= heads + heads_n || nvc_card_given_up() || !kapi.getDisplays(kdev, &n, displays)) goto out;
    which = __sync_lock_test_and_set(&plug_which, 0);           /* before the questions: what comes meanwhile is for the next look */
    asked = __sync_lock_test_and_set(&plug_asked, 0);
    for (i = 0; i < n; i++) {
        there[i] = (unsigned char)ask_display(displays[i], dyn);
        if (there[i])                                       /* another monitor in a lit socket, and its report was lost: whichever screen it is on; or its EDID is there at last */
            for (g = heads; g < heads + heads_n; g++)
                if ((int)i == g->plug.lit && (asked || !g->lit_sum) && edid_sum(dyn) && edid_sum(dyn) != g->lit_sum) which |= displays[i];
    }
    for (g = heads; g < heads + heads_n; g++)               /* a report is told once, and to whom it belongs only the look shows */
        for (i = 0; i < n; i++) {
            /* only so many are believed: a screen that is lit doesn't spend them on another one's restless plug */
            if (!(which & displays[i]) || (heads_n > 1 && !g->dark && !g->plug.gone && g->plug.lit != (int)i)) continue;
            plug_told(&g->plug, (int)i, now_ms());
        }
    if (which) mk_log("display: reports about sockets 0x%x (%u in all)", which, plug_events);
    gone = hs->plug.gone;
    for (i = 0; i < n; i++) mine[i] = there[i] && !socket_taken(hs, (int)i);
    at = plug_look(&hs->plug, mine, (int)n, now_ms());
    if (hs->plug.gone && !gone) DLOG("display: the monitor 0x%x is unplugged or off", hs->kdisplay);
    if (hs->plug.gone && !gone && heads_n > 1) {
        /* its head and what it took of the card are there for the others, and one that didn't fit may fit now */
        if (!hs->dark) head_off(hs);
        for (g = heads; g < heads + heads_n; g++) mk_memset(g->plug.tries, 0, sizeof(g->plug.tries));
        at = plug_look(&hs->plug, mine, (int)n, now_ms());      /* on this screen: it has its memory already */
    }
    if (at < 0) goto out;
    if (!hs->ksurf) { rc = 2; goto out; }
    mk_memset(&st, 0, sizeof(st));
    if (!ask_display(displays[at], dyn) || !kapi.getStaticDisplayInfo(kdev, displays[at], &st) || !st.headMask ||
        !next_mode(hs, displays[at], edid_sum(dyn), any_size, hs->plug.tries[at], keep_mhz)) {
        DLOG("display: a monitor in socket %d (0x%x, EDID %u bytes), but no mode for it yet", at, displays[at], dyn->edid.bufferSize);
        plug_tried(&hs->plug, at, 0, now_ms());
        goto out;
    }
    if ((to = head_for(hs, st.headMask, displays, there, (int)n, at)) < 0) {
        DLOG("display: the monitor in socket %d (0x%x) could only have heads that show others: it stays dark", at, displays[at]);
        plug_tried(&hs->plug, at, 0, now_ms());
        goto out;
    }
    hs->next.at = at;
    hs->next.display = displays[at];
    hs->next.head = (NvU32)to;
    hs->next_ok = rc = 1;
    say_mode(out, &hs->next.mode, hs->next.scaled ? hs->surf_w : hs->next.mode.timings.hVisible, hs->next.scaled ? hs->surf_h : hs->next.mode.timings.vVisible);
    say_edid(out, dyn);
    hs->next_sum = edid_sum(dyn);
    DLOG("display: a monitor in socket %d (0x%x, EDID %u bytes): %ux%u, %u.%03u Hz", at, hs->next.display, dyn->edid.bufferSize, hs->next.mode.timings.hVisible,
         hs->next.mode.timings.vVisible, out->mode.refresh_mhz / 1000, out->mode.refresh_mhz % 1000);
out:
    plug_give();
    mk_free(dyn, sizeof(*dyn));
    return rc;
}

/* Lights what nvc_display_look found. Another size: the caller has stopped the display pipe, and the picture starts black in the first surface.
 * 0: lit, and out is whole. Otherwise everything is as it was, but for the picture. */
int nvc_head_light(int head, nvc_display *out)
{
    struct head_state *hs = heads + head;
    struct NvKmsKapiRequestedModeSetConfig *req = mk_alloc(sizeof(*req));
    struct NvKmsKapiModeSetReplyConfig *reply = mk_alloc(sizeof(*reply));
    struct NvKmsKapiSurface *a = NULL, *b = NULL;
    NvU64 t0 = mk_now_ns();
    NvU32 w, h, pitch;
    int rc = -1, resize = 0;

    if (!req || !reply || !plug_take()) goto freed;
    if (nvc_mock()) { rc = plug_over ? -1 : mock_light(hs, out); plug_give(); goto freed; }
    if (plug_over || !kdev || !hs->ksurf || !hs->next_ok) { plug_give(); goto freed; }
    hs->next_ok = 0;
    plug_own = ~0ULL;
    w = hs->next.scaled ? hs->surf_w : hs->next.mode.timings.hVisible; h = hs->next.scaled ? hs->surf_h : hs->next.mode.timings.vVisible;
    pitch = plug_pitch(w, h, hs->surf_align, hs->surf_cap);
    resize = w != hs->surf_w || h != hs->surf_h;
    if (!pitch) goto out;
    if (resize) {
        if (!make_surfaces(hs, w, h, pitch, &a, &b)) goto out;
        clear_surfaces(hs, h, pitch);
    }
    if (!hs->dark && hs->next.head != hs->khead) {
        /* the one before went with another head: that would light its monitor too, should it come back */
        head_off(hs);
        plug_own = ~0ULL;
    }
    if (!set_mode(hs, req, reply, hs->next.head, hs->next.display, &hs->next.mode, resize ? a : hs->shown2 && hs->ksurf2 ? hs->ksurf2 : hs->ksurf, w, h, NV_TRUE)) {
        DFAIL("display: the monitor could not be lit (flip result %d)", (int)reply->flipResult);
        goto out;
    }
    if (resize) take_surfaces(hs, w, h, pitch, &a, &b);
    if (hs->flip_req) arm_flips(hs, req, hs->next.head);
    hs->khead = hs->next.head;
    hs->kdisplay = hs->next.display;
    hs->home = hs->next.at + 1;
    __sync_synchronize();
    hs->dark = 0;
    out->va = hs->kmem_va;
    out->phys = mk_mapped_phys(hs->kmem_va);
    out->pitch = hs->surf_pitch;
    out->size = hs->surf_cap;
    out->dark = 0;
    out->serial = __sync_add_and_fetch(&hs->display_serial, 1);
    if (hs->next.scaled) {
        /* macOS goes on with the size there is; the blanks are the monitor's */
        DLOG("display: the monitor has no %ux%u: scaled to its %ux%u", w, h, hs->next.mode.timings.hVisible, hs->next.mode.timings.vVisible);
        say_mode(out, &hs->next.mode, w, h);
    }
    rc = 0;
    DLOG("display: lit %ux%u on head %u for a monitor that came later (%llu ms)", w, h, hs->khead, (unsigned long long)ms_since(t0));
out:
    plug_tried(&hs->plug, hs->next.at, !rc, now_ms());
    if (!rc) { hs->lit_sum = hs->next_sum; blind_looks = hs->lit_sum ? 0 : BLIND_LOOKS; }
    plug_own = mk_now_ns() + PLUG_OWN_NS;
    if (b) kapi.destroySurface(kdev, b);
    if (a) kapi.destroySurface(kdev, a);
    plug_give();
freed:
    if (req) mk_free(req, sizeof(*req));
    if (reply) mk_free(reply, sizeof(*reply));
    return rc;
}

/* ---- the modes macOS may choose (src/kext/fb.cpp) ---- */

/* The monitor's way in, for the modes that are refused: once per monitor (its EDID), not at each wake. 1: say the reasons in full too. */
static int say_way(struct head_state *hs, const nvc_display *d)
{
    static const char *const sent_as[] = { "VGA", "LVDS", "TMDS", "DisplayPort", "DSI" };
    static NvU32 said;
    struct NvKmsKapiStaticDisplayInfo st;
    struct NvKmsKapiConnectorInfo conn;
    NvU32 i, sum = 2166136261u ^ hs->kdisplay;
    int known;
    for (i = 0; i < d->edid_len && i < sizeof(d->edid); i++) sum = (sum ^ d->edid[i]) * 16777619u;
    if (sum == said) return 0;
    said = sum;
    mk_memset(&st, 0, sizeof(st));
    mk_memset(&conn, 0, sizeof(conn));
    known = kapi.getStaticDisplayInfo(kdev, hs->kdisplay, &st) && kapi.getConnectorInfo(kdev, st.connectorHandle, &conn);
    for (i = 0; i < PLUG_MAX && clock_limit[i].display != hs->kdisplay; i++) { }
    mk_log("display: monitor 0x%x: connector %s, sent as %s, pixel clock up to %u kHz", hs->kdisplay, known ? NvKmsConnectorTypeString(conn.type) : "unknown",
           known && (NvU32)conn.signalFormat < sizeof(sent_as) / sizeof(sent_as[0]) ? sent_as[conn.signalFormat] : "unknown", i < PLUG_MAX ? clock_limit[i].khz : 0);
    return 1;
}

/* All that the core wrote about a refused mode, a line of the log for each of its own. */
static void say_all(NvU32 mode, const char *said)
{
    while (*said) {
        char line[200];
        NvU32 n = 0;
        while (*said == '\n' || *said == ' ') said++;
        while (*said && *said != '\n' && n + 1 < sizeof(line)) line[n++] = *said++;
        line[n] = 0;
        if (n) mk_log("display: monitor mode %u: | %s", mode, line);
    }
}

/* Every mode the modesetting core names, also those macOS is not offered, and why not. */
static void say_named(NvU32 i, const nvc_timing *t, int valid, int preferred, int offered)
{
    char why[160];
    const char *w = "";
    if (!valid) w = mode_said && modes_why(why, sizeof(why), mode_said) ? why : "no reason given";
    else if (!modes_usable(t)) w = "interlaced or doubled lines";
    else if (!offered) w = "too small, or no room for it";
    mk_log("display: monitor mode %u: %ux%u, %u.%03u Hz, %u kHz%s: %s%s", i, t->h, t->v, t->mhz / 1000, t->mhz % 1000, t->pclk_hz / 1000,
           preferred ? ", preferred" : "", !valid ? "refused: " : *w ? "left out: " : "good", w);
}

int nvc_head_modes(int head, nvc_modelist *l, const nvc_display *d)
{
    struct head_state *hs = heads + head;
    struct NvKmsKapiDisplayMode mode;
    NvU32 i;
    int full;
    modes_clear(l, d->serial);
    if (hs->mock_va) {
        /* the simulated card, for macOS's side: a monitor of four rates */
        static const NvU32 more[] = { 59940, 120000, 144000 }, sizes[][2] = { { 1024, 768 }, { 800, 600 }, { 640, 480 } };
        nvc_timing t = hs->mock_lit;
        /* after a change of size: what is lit, then the monitor's own */
        modes_add(l, d->mode.width, d->mode.height, &d->shown, 0, d->shown.mhz);
        if (mock_kind_of(hs)) {
            const int scaled = d->shown.h != d->mode.width || d->shown.v != d->mode.height;
            for (i = 0; !hs->dark; i++) {
                NvBool valid = NV_FALSE, preferred = NV_FALSE;
                if (mock_get_mode(NULL, 1 + 16 * mock_kind_of(hs) + (NvU32)head, i, &mode, &valid, &preferred) <= 0) break;
                t = timing_of(&mode.timings);
                if (scaled && t.h == d->shown.h && t.v == d->shown.v) modes_add(l, d->mode.width, d->mode.height, &t, 0, d->shown.mhz);
                if (plug_pitch(t.h, t.v, hs->surf_align, hs->surf_cap)) modes_add(l, t.h, t.v, &t, preferred, d->shown.mhz);
            }
            modes_number(l);
            for (i = 0; i < l->n; i++) l->m[i].pitch = plug_pitch(l->m[i].w, l->m[i].h, hs->surf_align, hs->surf_cap);
            return (int)l->n;
        }
        if (t.h != d->mode.width || t.v != d->mode.height) modes_add(l, t.h, t.v, &t, 1, d->shown.mhz);
        for (i = 0; mk_boot_arg("nvc_mock_modes", 0) && i < sizeof(more) / sizeof(more[0]); i++) {
            t.mhz = more[i];
            t.pclk_hz = (NvU32)((NvU64)t.h_total * t.v_total * t.mhz / 1000);
            modes_add(l, t.h, t.v, &t, 0, d->shown.mhz);
        }
        /* nvc_mock_modes=2: smaller ones too. The simulated card's screen is read with the start's bytes per row, so they keep those */
        for (i = 0; mk_boot_arg("nvc_mock_modes", 0) == 2 && i < sizeof(sizes) / sizeof(sizes[0]); i++) {
            const NvU32 w = sizes[i][0], h = sizes[i][1];
            if (w >= hs->mock_lit.h || h >= hs->mock_lit.v) continue;
            t = hs->mock_lit;
            t.h = w; t.h_sync_start = w + 48; t.h_sync_end = w + 80; t.h_total = w + 160;
            t.v = h; t.v_sync_start = h + 3; t.v_sync_end = h + 8; t.v_total = h + 45;
            t.pclk_hz = t.h_total * t.v_total * 60;
            modes_add(l, w, h, &t, 0, d->shown.mhz);
        }
        modes_number(l);
        for (i = 0; i < l->n; i++) l->m[i].pitch = d->pitch;
        return (int)l->n;
    }
    if (!plug_take()) return 0;
    if (!plug_over && kdev && hs->ksurf && d->serial == hs->display_serial && d->mode.width == hs->surf_w && d->mode.height == hs->surf_h) {
        const int scaled = d->shown.h != hs->surf_w || d->shown.v != hs->surf_h;
        /* what is lit is in the list whatever NVKMS says: it may be the standard mode of a monitor that lists nothing */
        modes_add(l, hs->surf_w, hs->surf_h, &d->shown, 0, d->shown.mhz);
        mode_said = mk_alloc(NVKMS_MODE_VALIDATION_MAX_INFO_STRING_LENGTH);     /* no memory: the reasons are missing, nothing else */
        full = say_way(hs, d);
        for (i = 0; !hs->dark; i++) {
            NvBool valid = NV_FALSE, preferred = NV_FALSE;
            nvc_timing t;
            int offered;
            if (kapi.getDisplayMode(kdev, hs->kdisplay, i, &mode, &valid, &preferred) <= 0) break;
            t = timing_of(&mode.timings);
            offered = valid && size_offered(&t) && plug_pitch(t.h, t.v, hs->surf_align, hs->surf_cap);
            say_named(i, &t, valid, preferred, offered);
            if (!valid && full && mode_said) say_all(i, mode_said);
            if (!valid) continue;
            /* scaled: macOS goes on with a size the monitor hasn't, at any rate of what is lit; the monitor's own sizes are there beside it */
            if (scaled && t.h == d->shown.h && t.v == d->shown.v) modes_add(l, hs->surf_w, hs->surf_h, &t, 0, d->shown.mhz);
            if (offered) modes_add(l, t.h, t.v, &t, preferred, d->shown.mhz);
        }
        if (mode_said) { char *b = mode_said; mode_said = NULL; mk_free(b, NVKMS_MODE_VALIDATION_MAX_INFO_STRING_LENGTH); }
        modes_number(l);
        for (i = 0; i < l->n; i++) l->m[i].pitch = plug_pitch(l->m[i].w, l->m[i].h, hs->surf_align, hs->surf_cap);
    }
    plug_give();
    return (int)l->n;
}

/* Before the PC sleeps. 0: a call into NVKMS hangs; the card must not be stopped under it, and nothing uses the display from now on. */
int nvc_display_free(void)
{
    if (!plug_lock) return 1;
    if (plug_take()) { plug_give(); return 1; }
    if (!plug_lost) DFAIL("display: a call has not come back for %llu ms: the display is given up", (unsigned long long)ms_since(plug_since));
    plug_lost = 1;
    return 0;
}

#include "restkms.h"

/* The picture's memory stays, so the display pipe goes on: its flips wait for plug_lock meanwhile. */
struct set_job {
    struct head_state *hs;
    nvc_display d;                                  /* copies: whoever asked may have given up */
    nvc_listed want;
    NvU32 list_serial;
    int rc, state;
};
enum { SET_RUNS, SET_DONE, SET_LEFT };              /* LEFT: nobody waits any more, the thread frees the job */

static int set_left(struct set_job *job) { return __atomic_load_n(&job->state, __ATOMIC_ACQUIRE) == SET_LEFT; }

/* A thread of its own for each change: the call may hang (nvc_display_set). */
static void set_thread(void *arg)
{
    struct set_job *job = arg;
    struct head_state *hs = job->hs;
    nvc_display *d = &job->d;
    const nvc_listed *want = &job->want;
    struct NvKmsKapiRequestedModeSetConfig *req = mk_alloc(sizeof(*req));
    struct NvKmsKapiModeSetReplyConfig *reply = mk_alloc(sizeof(*reply));
    struct NvKmsKapiDisplayMode mode, before;
    struct NvKmsKapiSurface *surface = NULL, *a = NULL, *b = NULL;      /* a, b: of the new size; after it the old ones */
    const NvU64 t0 = mk_now_ns();
    const NvU32 mhz = want->t.mhz, was = d->shown.mhz, want_w = want->w, want_h = want->h;     /* the job may be gone at the end */
    int late = 0;
    NvU32 pitch = 0;
    int rc = -1, i, locked = 0, touched = 0, back = 0, resize = 0;

    if (hs->mock_va) {
        if (!plug_take()) goto tell;                /* as with a real card */
        locked = 1;
        /* nvc_mock_hangmode=HZ, nvc_mock_hangwidth=W: the call for this rate or this size comes back only after nvc_mock_hangs=S */
        if (mk_boot_arg("nvc_mock_hangmode", 0) == mhz / 1000 || mk_boot_arg("nvc_mock_hangwidth", 0) == want->w) mk_sleep_ms((NvU32)mk_boot_arg("nvc_mock_hangs", 20) * 1000);
        if (mk_boot_arg("nvc_mock_nomode", 0) == mhz / 1000) { DLOG("display: mock: no to %u mHz", mhz); goto tell; }
        if (heads_n > 1 && (hs->dark || hs->plug.gone)) { DLOG("display: mock: no monitor on screen %d: no other mode", (int)(hs - heads)); goto tell; }
        hs->surf_w = want->w; hs->surf_h = want->h;
        if (mock_kind_of(hs)) {
            hs->surf_pitch = d->pitch = want->pitch;
            plug_remember(choices, hs->lit_sum, want->w, want->h, mhz, &choices_used);
            if (hs == heads) mk_picture_on(hs->mock_va, hs->surf_pitch, want->w, want->h, NULL);
        }
        d->shown = want->t;
        modes_tell(&d->mode, want->w, want->h, &d->shown);
        mock_head_on(hs, want->w, want->h, hs->surf_pitch, mhz);
        DLOG("display: mock: %ux%u at %u mHz", want->w, want->h, mhz);
        rc = 0;
        goto tell;
    }
    if (!req || !reply || !plug_take()) goto tell;
    locked = 1;
    if (set_left(job) || plug_over || !kdev || !hs->ksurf || hs->dark || hs->plug.gone || nvc_card_given_up() || d->serial != hs->display_serial ||
        job->list_serial != hs->display_serial || !(pitch = plug_pitch(want->w, want->h, hs->surf_align, hs->surf_cap)) || pitch != want->pitch) {
        DLOG("display: %ux%u at %u mHz is not for what is on the card now: refused", want->w, want->h, mhz);
        goto tell;
    }
    mode_from(&mode, &want->t);
    mode_from(&before, &d->shown);
    surface = hs->shown2 && hs->ksurf2 ? hs->ksurf2 : hs->ksurf;
    resize = want->w != hs->surf_w || want->h != hs->surf_h;
    if (resize && !make_surfaces(hs, want->w, want->h, pitch, &a, &b)) goto tell;
    if (!set_mode(hs, req, reply, hs->khead, hs->kdisplay, &mode, resize ? a : surface, want->w, want->h, NV_FALSE)) {
        DLOG("display: the card says no to %ux%u at %u mHz (%d)", want->t.h, want->t.v, mhz, (int)reply->flipResult);
        goto tell;
    }
    /* A flip under way is reported before the head changes; its report after that would count for a later one. */
    for (i = 0; i < 50 && hs->flips_done != hs->flips_asked; i++) mk_sleep_ms(2);
    if (plug_lost || set_left(job)) goto tell;
    plug_own = ~0ULL;
    touched = 1;
    if (set_mode(hs, req, reply, hs->khead, hs->kdisplay, &mode, resize ? a : surface, want->w, want->h, NV_TRUE)) {
        rc = 0;
        say_mode(d, &mode, want->w, want->h);
        d->pitch = pitch;
        DLOG("display: %ux%u at %u.%03u Hz (%llu ms), picture %ux%u pitch %u, second +0x%llx", mode.timings.hVisible, mode.timings.vVisible, mhz / 1000,
             mhz % 1000, (unsigned long long)ms_since(t0), want->w, want->h, pitch, (unsigned long long)hs->surf2_off);
    } else {
        rc = -2;
        back = 1;
        DFAIL("display: %ux%u at %u mHz could not be set (%d): back to %u mHz", want->t.h, want->t.v, mhz, (int)reply->flipResult, was);
    }
again:
    if (back && !plug_lost && !set_mode(hs, req, reply, hs->khead, hs->kdisplay, &before, surface, hs->surf_w, hs->surf_h, NV_TRUE)) {
        DFAIL("display: nor that (%d): the monitor is looked for again", (int)reply->flipResult);
        hs->dark = 1;                                   /* flips go on without a report */
        hs->dark_flip_at = mk_now_ns();
        plug_init(&hs->plug, -1);
        __sync_fetch_and_add(&plug_events, 1);
        mk_wakeup((void *)&plug_events, 1);
    }
tell:
    if (job) {
        job->rc = rc;
        if (__atomic_exchange_n(&job->state, SET_DONE, __ATOMIC_ACQ_REL) == SET_LEFT) {
            mk_free(job, sizeof(*job));
            DFAIL("display: the change to %u mHz was over after %llu ms, too late (%d): %u mHz stays", mhz, (unsigned long long)ms_since(t0), rc, was);
            back = !rc && touched;                  /* macOS was told no and counts on the mode before */
            late = 1;
        } else back = 0;
        job = NULL;                                 /* whoever asked frees it now */
        if (back) goto again;
    }
    if (resize && locked && !rc && !late) take_surfaces(hs, want_w, want_h, pitch, &a, &b);
    if (locked && !rc && !late) plug_remember(choices, hs->lit_sum, want_w, want_h, mhz, &choices_used);
    if (b) kapi.destroySurface(kdev, b);
    if (a) kapi.destroySurface(kdev, a);
    if (touched) {
        if (hs->flip_req && !hs->dark && !plug_lost) arm_flips(hs, req, hs->khead);
        plug_own = mk_now_ns() + PLUG_OWN_NS;
    }
    if (locked) plug_give();
    if (req) mk_free(req, sizeof(*req));
    if (reply) mk_free(reply, sizeof(*reply));
}

/* 0: set, and d says so. -1: this mode can't be, nothing was touched. -2: failed, the mode before is back or the monitor is looked for again.
 * -3: no answer within PLUG_LIMIT_NS. The caller holds the framebuffer's gate and must have it back; should the answer come after all, the
 * thread returns to the mode before, which is the one macOS counts on. */
int nvc_head_set(int head, nvc_display *d, const nvc_modelist *l, const nvc_listed *want)
{
    struct head_state *hs = heads + head;
    struct set_job *job = mk_alloc(sizeof(*job));
    const NvU64 t0 = mk_now_ns();
    int rc;

    if (!job) return -1;
    mk_memset(job, 0, sizeof(*job));
    job->hs = hs;
    job->d = *d;
    job->want = *want;
    job->list_serial = l->serial;
    if (mk_thread_start(set_thread, job)) { mk_free(job, sizeof(*job)); return -1; }
    while (__atomic_load_n(&job->state, __ATOMIC_ACQUIRE) != SET_DONE) {
        int runs = SET_RUNS;
        if (mk_now_ns() - t0 > PLUG_LIMIT_NS && __atomic_compare_exchange_n(&job->state, &runs, SET_LEFT, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            DFAIL("display: no answer to %u mHz for 10 s: not waited for any longer", want->t.mhz);
            return -3;
        }
        mk_sleep_ms(2);
    }
    rc = job->rc;
    /* Another size starts black. Only now that it is lit and counts: until here the memory holds the picture of before, and a change that fails or comes too
     * late goes back to it; macOS doesn't draw that one again by itself. The display pipe still rests, nobody else draws. */
    if (!rc && !hs->mock_va && (want->w != d->mode.width || want->h != d->mode.height)) clear_surfaces(hs, want->h, job->d.pitch);
    if (!rc) *d = job->d;
    mk_free(job, sizeof(*job));
    return rc;
}

void nvc_display_stop(void)
{
    if (plug_lock && !plug_take()) return;              /* not under a call that hangs */
    display_stop();
    if (plug_lock) plug_give();
}

static void display_stop(void)
{
    struct head_state *hs = heads;
    hs->panic_surf.va = NULL;
    mk_picture_off();
    if (heads_n > 1) mk_test_switch("nvc_mock_screens", NULL, NULL);
    for (; hs < heads + NVC_HEADS; hs++) if (hs->mock_va) { olut_free(hs); mock_head_off(hs); mk_unmap(hs->mock_va); hs->mock_va = NULL; }
    if (!kdev) return;
    for (hs = heads; hs < heads + NVC_HEADS; hs++) head_free(hs);
    kapi.releaseOwnership(kdev);
    kapi.freeDevice(kdev);
    kdev = NULL;
}

static void head_free(struct head_state *hs)
{
    hs->next_ok = 0;
    if (hs->flip_req) { mk_free(hs->flip_req, sizeof(*hs->flip_req)); hs->flip_req = NULL; }
    olut_free(hs);
    if (hs->ksurf2) { kapi.destroySurface(kdev, hs->ksurf2); hs->ksurf2 = NULL; }
    if (hs->ksurf) { kapi.destroySurface(kdev, hs->ksurf); hs->ksurf = NULL; }
    if (hs->kmem) {
        if (hs->kmem_va) kapi.unmapMemory(kdev, hs->kmem, NVKMS_KAPI_MAPPING_TYPE_KERNEL, hs->kmem_va);
        hs->kmem_va = NULL;
        kapi.freeMemory(kdev, hs->kmem);
        hs->kmem = NULL;
    }
}
