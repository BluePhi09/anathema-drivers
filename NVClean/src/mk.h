/*
 * mk.h: the boundary between the two halves of the driver.
 *
 * NVIDIA's resource manager and modesetting core are built against NVIDIA's own headers (the C files in src/nvos), the
 * IOKit side against MacKernelSDK (src/kext). The two header sets do not mix in one file, so they meet only here: plain C,
 * fixed-width integers, opaque pointers. src/kext/mk.cpp implements the mk_* functions with IOKit and Mach; src/nvos
 * implements the nvc_* functions the kext calls.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_MK_H
#define NVCLEAN_MK_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- logging ------------------------------------------------------------------------------------------------- */
/* Every line goes to the kernel log with a timestamp since driver start. mk_console also prints it to the screen
 * console (seen with -v), for the short progress lines the person at the PC reads. */
void mk_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void mk_vlog(const char *fmt, va_list ap);
void mk_console(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int mk_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
void mk_backtrace(void);
/* the boot argument value as a number, or def when absent */
uint64_t mk_boot_arg(const char *name, uint64_t def);
/* the boot argument as a string; 0 when absent */
int mk_boot_arg_str(const char *name, char *buf, size_t size);

/* ---- memory -------------------------------------------------------------------------------------------------- */
void *mk_alloc(size_t size);            /* zeroed, may block */
void mk_free(void *p, size_t size);
void *mk_memcpy(void *d, const void *s, size_t n);
void *mk_memmove(void *d, const void *s, size_t n);
void *mk_memset(void *d, int c, size_t n);
int mk_memcmp(const void *a, const void *b, size_t n);

/* Wired system memory the GPU reads and writes. contiguous: one physical range. cache: MK_CACHE_*. addr_bits: the
 * highest DMA address bit the device takes (32..64). The physical address of each 4 KiB page is in pages[]. */
enum { MK_CACHE_DEFAULT = 0, MK_CACHE_UNCACHED = 1, MK_CACHE_WC = 2 };
typedef struct mk_dma mk_dma;
mk_dma *mk_dma_alloc(uint64_t size, int contiguous, int cache, unsigned addr_bits);
/* One physical range that starts on a multiple of align (a power of two, 4096 or more). Says nothing when there is none. */
mk_dma *mk_dma_alloc_aligned(uint64_t size, uint64_t align, int cache, unsigned addr_bits);
void mk_dma_free(mk_dma *d);
void *mk_dma_va(mk_dma *d);
uint64_t mk_dma_page(mk_dma *d, uint64_t index);   /* physical address of 4 KiB page index */

/* Map a physical range (PCI window or RAM) into the kernel; mk_unmap with the same va. */
void *mk_map_phys(uint64_t phys, uint64_t size, int cache);
/* Map n 4 KiB pages at the given physical addresses into one contiguous kernel range; mk_unmap to undo. */
void *mk_map_pages(const uint64_t *phys, uint64_t n, int cache);
void mk_unmap(void *va);
/* The physical address behind a kernel virtual address that mk_map_phys returned (0 if unknown). */
uint64_t mk_mapped_phys(const void *va);

/* ---- time ---------------------------------------------------------------------------------------------------- */
uint64_t mk_now_ns(void);               /* monotonic */
void mk_wall_time(uint32_t *sec, uint32_t *usec);
/* Wait at least us microseconds. Sleeps (lets other threads run) unless the caller cannot block. */
void mk_delay_us(uint64_t us);
void mk_sleep_ms(uint32_t ms);
void mk_yield(void);
int mk_can_block(void);                 /* preemption and interrupts enabled */

/* ---- threads, locks ------------------------------------------------------------------------------------------ */
typedef void mk_thread_fn(void *arg);
int mk_thread_start(mk_thread_fn *fn, void *arg);   /* detached kernel thread; 0 on success */
uint64_t mk_thread_id(void);
uint32_t mk_cpu_number(void);
uint32_t mk_cpu_count(void);
uint64_t mk_memory_size(void);          /* the machine's, in bytes */
/* The kernel stack is 16 KiB and NVIDIA's calls nest deeply. mark fills the unused part of this thread's stack with a
 * pattern; low returns how many bytes never got used since (0: marked by another thread, or not at all). */
void mk_stack_mark(void);
uint32_t mk_stack_low(void);
/* The same for what runs on other threads: calls fn(arg), and keeps the least that was left for each kind. */
enum { MK_STACK_IRQ, MK_STACK_WORK, MK_STACK_TIMER, MK_STACK_KINDS };
void mk_stack_run(int kind, mk_thread_fn *fn, void *arg);
uint32_t mk_stack_least(int kind, uint32_t *calls);     /* 0: never ran */
/* Bytes left below the caller; a large number where that means nothing (an interrupt's own stack). */
uint32_t mk_stack_left(void);
/* Deepest use per thread (nvc_stackwatch, on by default): probe in the callbacks RM calls most, check from a thread
 * that reads its own fill, report (any thread) logs what is deeper than before, with a backtrace. */
void mk_stack_watch_init(void);
void mk_stack_probe(const char *where);
void mk_stack_check(const char *where);
void mk_stack_report(const char *when);

typedef struct mk_mutex mk_mutex;       /* sleeping mutex */
mk_mutex *mk_mutex_alloc(void);
void mk_mutex_free(mk_mutex *m);
void mk_mutex_lock(mk_mutex *m);
int mk_mutex_trylock(mk_mutex *m);      /* 1 if taken */
void mk_mutex_unlock(mk_mutex *m);
/* sleep on ev with m held (released while asleep); 1 if woken, 0 on timeout (timeout_us 0: none) */
int mk_mutex_sleep(mk_mutex *m, void *ev, uint64_t timeout_us);
void mk_wakeup(void *ev, int all);
/* tests: `sysctl debug.NAME=N` in macOS changes *value and calls changed. One at a time; value NULL takes it away again */
void mk_test_switch(const char *name, volatile uint32_t *value, void (*changed)(void));

typedef struct mk_rwlock mk_rwlock;
mk_rwlock *mk_rw_alloc(void);
void mk_rw_free(mk_rwlock *l);
void mk_rw_read(mk_rwlock *l);
void mk_rw_write(mk_rwlock *l);
int mk_rw_try_read(mk_rwlock *l);
int mk_rw_try_write(mk_rwlock *l);
void mk_rw_unlock_read(mk_rwlock *l);
void mk_rw_unlock_write(mk_rwlock *l);

/* One-shot timer that runs fn(arg) on a thread after us microseconds. cancel does not wait for a callback that
 * already runs (callers may hold a lock the callback takes); free may be called from the callback itself. */
typedef struct mk_timer mk_timer;
mk_timer *mk_timer_alloc(mk_thread_fn *fn, void *arg);
void mk_timer_arm(mk_timer *t, uint64_t us);
int mk_timer_cancel(mk_timer *t);       /* 1 if it was pending and will not run */
void mk_timer_cancel_wait(mk_timer *t); /* also waits for a running callback; never from the callback itself */
void mk_timer_free(mk_timer *t);

/* ---- PCI ----------------------------------------------------------------------------------------------------- */
/* Handles are IOPCIDevice objects. mk_pci_find returns any PCI function by address (retained, mk_pci_put). */
typedef struct mk_pci mk_pci;
mk_pci *mk_pci_find(uint32_t domain, uint8_t bus, uint8_t dev, uint8_t fn);
void mk_pci_put(mk_pci *p);
/* width in bytes: 1, 2 or 4; off must be aligned to it */
uint32_t mk_pci_read(mk_pci *p, uint32_t off, int width);
void mk_pci_write(mk_pci *p, uint32_t off, uint32_t val, int width);

uint8_t mk_inb(uint16_t port);
uint16_t mk_inw(uint16_t port);
uint32_t mk_inl(uint16_t port);
void mk_outb(uint16_t port, uint8_t v);
void mk_outw(uint16_t port, uint16_t v);
void mk_outl(uint16_t port, uint32_t v);

/* ---- platform ------------------------------------------------------------------------------------------------ */
typedef struct {
    uint64_t base;      /* physical */
    uint32_t width, height, depth, pitch;
} mk_screen;
int mk_boot_screen(mk_screen *s);       /* the firmware framebuffer macOS booted with; 0 if none */
/* Stop everything that draws on the boot screen (kernel text and cursor, progress bar; a framebuffer open by
 * WindowServer waits), as Linux's console_lock does for RM. Counted: drawing resumes at the last release. Text printed
 * meanwhile still goes to the kernel log. From a thread that can block. */
void mk_screen_hold_asleep(void);  /* the same with the framebuffer open: the caller knows that nobody draws (system sleep) */
int mk_screen_hold(void);         /* -1: the framebuffer is open already, nothing held */
void mk_screen_release(void);
/* The picture from before the start and a line of text, on a surface that was just cleared: before it is shown. text NULL:
 * nothing is wrong. va NULL: the firmware's own screen. off: before that surface goes away. (src/kext/bootpic.cpp) */
void mk_picture_on(void *va, uint32_t pitch, uint32_t w, uint32_t h, const char *text);
void mk_picture_off(void);
/* Drop every hold at once (the start's time limit); the releases still to come then do nothing. */
void mk_screen_force_release(void);
void mk_random(void *buf, size_t n);
void mk_os_version(uint32_t *major, uint32_t *minor, uint32_t *build);
/* The stage of the start, kept in the record that survives a reset (src/kext/persist.cpp). */
void mk_breadcrumb(const char *stage);

/* ---- trace: what the record shows after a hang --------------------------------------------------------------- */
/* One line per OS-layer call worth knowing about, with the time since the driver loaded, in a ring that a flusher
 * thread writes to the record every 250 ms while the GPU starts. A line with the same format as the one before it
 * replaces it and counts a repeat, and a line identical to one of the last four only counts there (polling loops
 * of several calls stay a few lines). mk_trace_error also keeps the line in a short list
 * of errors that the polling lines cannot push out. Never call from a primary interrupt. */
void mk_trace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void mk_trace_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* a line that is never merged with the one before (lists: windows, BARs) */
void mk_trace_all(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* 1 while a start is being watched (the console then gets a progress line every 2 s) */
void mk_trace_watch(int on);
/* Kept in the record's "pinned" section, which the trace cannot push out (BARs, windows, MCFG, state after start). */
void mk_trace_pin(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void mk_trace_pin_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Which new trace lines are in the record before the thread that made them goes on (a writer thread writes them, so the
 * file system does not run on that thread's stack); the others wait for the flusher or the next stage. With drive set
 * every write also has the drive flush its cache (F_FULLFSYNC), so that it survives a reset. */
enum { MK_SYNC_NONE, MK_SYNC_ERRORS, MK_SYNC_ALL };
void mk_trace_sync(int lines, int drive);
/* 1: the boot before this one ended inside the start (a hang, a reset, a panic) */
int mk_start_died(void);
int mk_boot_died(void);                  /* the last boot stopped in the card's start; mk_start_died also counts the ones before it */

/* ---- embedded firmware --------------------------------------------------------------------------------------- */
/* The xz-compressed images linked into the kext by the build (see tools/embed_firmware.sh). */
typedef struct {
    const char *name;
    const uint8_t *xz;
    uint64_t xz_size;
    uint64_t size;                      /* uncompressed */
    uint8_t sha256[32];                 /* of the uncompressed image */
} mk_blob;
extern const mk_blob nvc_firmware[];    /* name == 0 ends the list */
/* Mains power: 1, also for a machine without a battery; 0 on battery */
int mk_on_mains(void);
/* Firmware too large for the kext collection is read from the Data volume (src/kext/persist.cpp), from the start-up
 * thread before rm_init_adapter. Allocated with mk_alloc(*size); 0 if missing, unreadable or larger than max. */
int mk_file_read(const char *path, uint64_t max, uint8_t **data, uint64_t *size);
/* The GPU test's file, /private/var/db/nvclean.gpu (gputest.c). write: all of it in place and on the drive when it returns;
 * 0 or an errno. read: how many bytes there were. Only while the record is open. */
int mk_report_write(const char *text, uint32_t size);
uint32_t mk_report_read(char *text, uint32_t size);
void mk_date(char *to, size_t size);    /* "2026-12-21 18:00:00", UTC as the kernel's clock has it */
const char *mk_build_id(void);

/* ============================================================================================================ */
/* What src/nvos provides to the kext.                                                                          */
/* ============================================================================================================ */

/* Card families, by the register layout the driver touches directly and the GSP firmware it needs. */
enum {
    NVC_FAMILY_NONE = 0,
    NVC_FAMILY_TURING,          /* TU10x/TU11x: gsp_tu10x, PBUS/VF BAR1 block at 0x1704/0xB80F40, MMU format 2 */
    NVC_FAMILY_GB20X,           /* Blackwell GB202..GB207: gsp_ga10x, VF FUNC BAR1 block at 0xB80F60, MMU format 3 */
    NVC_FAMILY_GA10X_AD10X,     /* Ampere GA10x (Ada has its own since): gsp_ga10x, Turing's register layout; GA104 and GA107 ran, the rest opt-in */
    NVC_FAMILY_AD10X,           /* Ada AD102..AD107: as Ampere, with its own start programs and classes; no card has run, opt-in */
};

/* The GPU as the kext sees it: filled by the kext before nvc_gpu_start. */
typedef struct {
    mk_pci *pci;
    uint32_t domain; uint8_t bus, dev, fn;
    uint16_t vendor, device, subvendor, subdevice;
    struct { uint64_t phys, size; } bar[3];     /* BAR0 regs, BAR1 fb window, BAR3 instance memory */
    int msi;                                    /* the kext delivers interrupts through nvc_gpu_interrupt */
    int bars_ok;                                /* every BAR is decoded by the host bridge and clear of ECAM */
    int family;                                 /* NVC_FAMILY_*: nvc_gpu_family */
    uint32_t boot42;                            /* NV_PMC_BOOT_42 as read for the family (0: Turing, by device ID) */
    int headless;                               /* no outputs (PCI class 3D controller): the boot screen is another card's */
    uint64_t bar1_reach;                        /* bytes from BAR1's start the CPU can reach (bridge, address width) */
} nvc_gpu_desc;

/* Which family the card is (fills d->family and d->boot42) and whether this build may drive it. Turing is told by its
 * device ID alone, as before; any other card by NV_PMC_BOOT_42, read through BAR0 (BAR0 must have passed the window
 * checks). 0: not taken, with a log line that says why. */
int nvc_gpu_family(nvc_gpu_desc *d);
const char *nvc_family_name(int family);

/* A display mode and the surface scanned out with it. */
typedef struct {
    uint32_t width, height, refresh_mhz;       /* refresh in millihertz */
    uint32_t pclk_khz;
    uint16_t h_active, h_sync_start, h_sync_end, h_total;
    uint16_t v_active, v_sync_start, v_sync_end, v_total;
    uint8_t h_sync_pos, v_sync_pos;
} nvc_mode;
#include "modes.h"

typedef struct {
    nvc_mode mode;
    nvc_timing shown;                           /* the monitor's timing; its size is not the picture's when the card scales */
    uint64_t phys;                              /* CPU physical address of the surface (in BAR1) */
    void *va;                                   /* kernel mapping, write-combined */
    uint32_t pitch;
    uint64_t size;
    uint8_t edid[512];
    uint32_t edid_len;
    int dark;                                   /* no monitor: nobody sees it (kms.c) */
    uint32_t serial;                            /* nvc_display_serial() as long as this is what the card shows */
} nvc_display;

/* The time limit for the whole start, seconds (boot-arg nvc_timeout, default 100, at least 10). */
uint32_t mk_start_limit_s(void);
void mk_start_limit(uint32_t seconds);  /* for this start, unless nvc_timeout is given */
void mk_start_ran_late(void);           /* the time limit fired: before drawing is released (src/kext/fb.cpp) */

/* progress, called from the start-up thread */
typedef void nvc_progress_fn(void *ctx, const char *stage, int done, int ok);

/* Blocks for seconds: own thread. Drawing on the boot screen is held from its start (mk_screen_hold). On failure, and
 * with nvc_gsponly=1, BAR1 is back in physical mode and drawing released when it returns (nvc_gsponly=2: drawing
 * released, BAR1 left to RM when the boot screen still shows through it). On success BAR1 is in
 * virtual mode, where the boot screen no longer is what the card shows, and drawing is still held: call
 * nvc_display_start next. */
int nvc_gpu_start(const nvc_gpu_desc *desc, nvc_progress_fn *cb, void *ctx);
void nvc_gpu_stop(void);
int nvc_start_late(void);               /* 1: the start's time limit passed; what is stuck may still use the card */
/* From the panic callback only (gpu.c, kms.c): the start's state, BAR1's two mode registers as found and now. */
typedef struct nvc_panic_state { uint32_t vf, bus, vf_now, bus_now; int virt; } nvc_panic_state;
enum { NVC_PANIC_BEFORE, NVC_PANIC_STARTING, NVC_PANIC_DONE, NVC_PANIC_LATE };
int nvc_panic(nvc_panic_state *s);
void nvc_panic_bar1(int physical, nvc_panic_state *s);      /* 0: as found */
int nvc_panic_lands(volatile void *px, uint64_t phys);      /* a write to px is at that video memory: 1, 0, -1 unknown */
void *nvc_panic_surface(uint32_t *pitch, uint32_t *width, uint32_t *height);    /* NULL: not mapped */
int nvc_gpu_interrupt(void);            /* from the kext's interrupt thread; 1 if the GPU raised it */
void nvc_stack_report(const char *when);           /* stack use of the other threads, into the record */
/* After nvc_gpu_start: light the head at the monitor's native mode with a fresh surface. 0: lit, drawing still held
 * until the caller has moved the console to the surface and calls mk_screen_release. Otherwise everything is undone:
 * BAR1 physical, drawing released. */
int nvc_display_start(nvc_display *out);
/* Several monitors on one card (kms.c). Screen 0 is the one nvc_display_start makes; the others start after it, each by itself. */
enum { NVC_SCREENS = 4 };                   /* the most there can be */
int nvc_heads(void);                        /* how many screens there may be (boot-arg nvc_heads, 1 without it); the card may have fewer heads */
int nvc_head_start(int head, nvc_display *out);     /* 0: it has its memory, and is lit or out->dark. Otherwise: no memory for it, the others are as before */
void nvc_display_stop(void);
int nvc_display_free(void);                 /* 0: a call into NVKMS hangs, and the display is given up */
/* Monitors that come and go while the display is up: kms.c */
int nvc_display_wait(uint64_t us);          /* until something was plugged in or pulled (1), us at most (0) */
void nvc_display_ask(void);                 /* somebody wants a look now (Detect Displays): as if something had been plugged in; doesn't wait */
/* A sleep that keeps RM, its clients and their video memory (nvc_sleep=2): pm.c */
int nvc_pm_on(void);                        /* nvc_sleep=2 */
int nvc_pm_prepare(void);                   /* while everything still runs: memory for what is in the card's. Up to 20 s. 0: reserved */
void nvc_pm_unprepare(void);                /* no sleep after all */
int nvc_pm_down(void);                      /* 0: at rest, nothing reaches the card any more; otherwise it is lost at the wake */
int nvc_pm_up(int there);                   /* 0: programs, pictures and screens go on. Otherwise the card is lost, everybody is told */
int nvc_pm_fits(void);                      /* 0: what is in the card's memory now is too much for a sleep */
uint32_t nvc_card_peek(const nvc_gpu_desc *desc);   /* its ID by a single read, whatever the state */
void nvc_display_leave(void);               /* the driver goes: nobody waits, looks or lights any more */
uint32_t nvc_head_serial(int head);
int nvc_head_seen(int head);                /* a monitor is lit and still there */
int nvc_head_look(int head, nvc_display *out, int any_size, uint32_t keep_mhz);    /* 1: there is a monitor to light, with this mode and EDID; 2: there is one for a screen without memory: nvc_head_start; any_size=0: the picture keeps its size, scaled if need be */
int nvc_head_light(int head, nvc_display *out);    /* lights it. 0: lit. Another size than before: only while the display pipe rests (scan_rest) */
int nvc_head_chosen(int head, uint32_t *w, uint32_t *h, uint32_t *mhz);    /* the size and rate chosen last for the monitor that is lit now. 0: none remembered */
/* The modes of the lit monitor that the picture d shows can change to: so far the other rates at its size. The caller keeps l (zeroed at first) for as long as the
 * machine runs, for the numbers. Returns how many, 0: d is not what the card shows any more. */
int nvc_head_modes(int head, nvc_modelist *l, const nvc_display *d);
/* Changes to want, a mode of l whose picture has d's size; d is told what is shown then. 0: done. -1: refused, nothing has changed. -2: failed; the mode before is back with its picture,
 * or the screen is dark and nvc_display_look finds the monitor again. */
int nvc_head_set(int head, nvc_display *d, const nvc_modelist *l, const nvc_listed *want);
int mk_desktop_offered(void);               /* fb.cpp: the desktop is to be drawn on the card in this start */
uint64_t nvc_head_second(int head);         /* kms.c, as the next two: a second surface to make pictures in (nvc_pipeflip) */
int nvc_head_second_near(int head);         /* 1: the processor can draw into it too */
int nvc_head_flip(int head, int second);
int nvc_head_flip_pending(int head);
void nvc_head_flip_forget(int head);
#define NVC_COLOURS 1024
int nvc_head_crc(int head, uint32_t v[3], uint32_t is[3]);      /* olut.h: the head's checksums of a frame and the table it was sent with, for tests */
int nvc_head_colours(int head, const uint16_t *rgb);    /* olut.h: the picture's colour table, 3 x NVC_COLOURS; NULL: plain. 0: the card took the request, 1: kept for the next mode set, -1: not taken */
void nvc_head_table(int head, uint32_t is[2]);  /* olut.h: the table the card was told last for this screen: its place (1 to 4; 0: none) and its checksum */
int nvc_mock_injected(const char *stage);       /* mock.c: nvc_mock=1 and nvc_mock_fail or nvc_mock_hang names this stage */
uint32_t nvc_card_look(const nvc_gpu_desc *desc);  /* gpu.c: PMC_BOOT_0 as it reads now; all ones: no answer */
int nvc_card_given_up(void);                /* os.c: RM found the card gone (Xid 79) and refuses everything from then on */
int nvc_head_memory(int head, uint32_t *hClient, uint32_t *hMem, uint64_t *size);   /* RM handles of the lit surface; 0: none */
/* the same for screen 0 */
static inline uint32_t nvc_display_serial(void) { return nvc_head_serial(0); }
static inline int nvc_display_seen(void) { return nvc_head_seen(0); }
static inline int nvc_display_look(nvc_display *out, int any_size, uint32_t keep_mhz) { return nvc_head_look(0, out, any_size, keep_mhz); }
static inline int nvc_display_light(nvc_display *out) { return nvc_head_light(0, out); }
static inline int nvc_display_modes(nvc_modelist *l, const nvc_display *d) { return nvc_head_modes(0, l, d); }
static inline int nvc_display_set(nvc_display *d, const nvc_modelist *l, const nvc_listed *want) { return nvc_head_set(0, d, l, want); }
static inline uint64_t nvc_display_second(void) { return nvc_head_second(0); }
static inline int nvc_display_crc(uint32_t v[3], uint32_t is[3]) { return nvc_head_crc(0, v, is); }
static inline void nvc_display_table(uint32_t is[2]) { nvc_head_table(0, is); }
static inline int nvc_display_colours(const uint16_t *rgb) { return nvc_head_colours(0, rgb); }
static inline int nvc_display_flip(int second) { return nvc_head_flip(0, second); }
static inline int nvc_display_flip_pending(void) { return nvc_head_flip_pending(0); }
static inline void nvc_display_flip_forget(void) { nvc_head_flip_forget(0); }
static inline int nvc_display_memory(uint32_t *hClient, uint32_t *hMem, uint64_t *size) { return nvc_head_memory(0, hClient, hMem, size); }

/* The GPU tests (gputest.c): start their own threads if nvc_gputest is 1 to 4, once the display is up. */
void nvc_gputest_start(void);
int nvc_gputest_busy(void);

#ifdef __cplusplus
}
#endif
#endif
