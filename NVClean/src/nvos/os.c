/*
 * os.c: the os_* functions NVIDIA's resource manager calls (arch/nvalloc/unix/include/os-interface.h), on macOS.
 *
 * Built with NVIDIA's headers; everything macOS-specific goes through mk.h.
 *
 * Locking model: nothing in this driver runs resource-manager code in hardware interrupt context. The GPU's interrupt
 * is delivered to a kernel thread (src/kext), timers and work items run on threads too. So os "spinlocks" are
 * sleeping mutexes and never disable preemption or interrupts: a firmware poll that holds one, or waits with
 * os_delay_us, lets USB, timers and the rest of the system run, even with a single CPU.
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "sema.h"

NvU64  os_page_size     = 4096;
NvU64  os_max_page_size = 4096;
NvU64  os_page_mask     = ~(NvU64)4095;
NvU8   os_page_shift    = 12;
NvBool os_cc_enabled = NV_FALSE, os_cc_sev_snp_enabled = NV_FALSE, os_cc_sme_enabled = NV_FALSE;
NvBool os_cc_snp_vtom_enabled = NV_FALSE, os_cc_tdx_enabled = NV_FALSE, os_tdisp_enabled = NV_FALSE;
NvBool os_dma_buf_enabled = NV_FALSE, os_imex_channel_is_supported = NV_FALSE;

/* ---- memory ------------------------------------------------------------------------------------------------- */
/* os_free_mem has no size, so each block carries one. 16 bytes keep the payload 16-aligned. */
typedef struct { NvU64 size, magic; } mem_hdr;
#define MEM_MAGIC 0x6e76636c65616e31ULL

NV_STATUS NV_API_CALL os_alloc_mem(void **address, NvU64 size)
{
    mem_hdr *h;
    if (!address || size == 0 || size > (1ULL << 34)) return NV_ERR_INVALID_ARGUMENT;
    if (size >= (1u << 20)) mk_trace("os_alloc_mem %llu KiB", (unsigned long long)(size >> 10));
    h = mk_alloc(sizeof(*h) + size);
    if (!h) {
        mk_trace_error("os_alloc_mem %llu bytes FAILED", (unsigned long long)size);
        *address = NULL;
        return NV_ERR_NO_MEMORY;
    }
    h->size = size; h->magic = MEM_MAGIC;
    *address = h + 1;
    return NV_OK;
}

void NV_API_CALL os_free_mem(void *address)
{
    mem_hdr *h;
    if (!address) return;
    h = (mem_hdr *)address - 1;
    if (h->magic != MEM_MAGIC) {
        mk_log("os_free_mem: bad block %p", address);
        mk_trace_error("os_free_mem: bad block %p", address);
        mk_backtrace();
        return;
    }
    h->magic = 0;
    mk_free(h, sizeof(*h) + h->size);
}

void *NV_API_CALL os_mem_copy(void *d, const void *s, NvU32 n) { return mk_memmove(d, s, n); }
void *NV_API_CALL os_mem_set(void *d, NvU8 c, NvU32 n) { return mk_memset(d, c, n); }
NvS32 NV_API_CALL os_mem_cmp(const NvU8 *a, const NvU8 *b, NvU32 n) { return mk_memcmp(a, b, n); }
/* no user space clients yet: there are no user pointers to copy from */
NV_STATUS NV_API_CALL os_memcpy_from_user(void *d, const void *s, NvU32 n) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_memcpy_to_user(void *d, const void *s, NvU32 n) { return NV_ERR_NOT_SUPPORTED; }

/* the kernel's memcpy/bzero are what clang emits calls to; RM's nvport also calls memset */

/* ---- strings ----------------------------------------------------------------------------------------------- */
char *NV_API_CALL os_string_copy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
NvU32 NV_API_CALL os_string_length(const char *s) { NvU32 n = 0; while (s[n]) n++; return n; }
NvS32 NV_API_CALL os_string_compare(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (NvS32)(unsigned char)*a - (NvS32)(unsigned char)*b;
}

NvU32 NV_API_CALL os_strtoul(const char *s, char **end, NvU32 base)
{
    NvU64 v = 0;
    while (*s == ' ' || *s == '\t') s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    else if (base == 0 && s[0] == '0') base = 8;
    else if (base == 0) base = 10;
    for (;; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (*s >= 'a' && *s <= 'z') d = (unsigned)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'Z') d = (unsigned)(*s - 'A' + 10);
        else break;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)s;
    return (NvU32)v;
}

NvS32 NV_API_CALL os_vsnprintf(char *buf, NvU32 size, const char *fmt, va_list ap) { return mk_vsnprintf(buf, size, fmt, ap); }
NvS32 NV_API_CALL os_snprintf(char *buf, NvU32 size, const char *fmt, ...)
{
    va_list ap; NvS32 n;
    va_start(ap, fmt); n = mk_vsnprintf(buf, size, fmt, ap); va_end(ap);
    return n;
}

/* ---- logging ----------------------------------------------------------------------------------------------- */
/* RM's own messages: NV_DBG_* levels; nvc_rm_debug_level (boot-arg nvc_dbg) picks the floor, default warnings */
NvU32 nvc_rm_debug_level = NV_DBG_WARNINGS;

/* Every line goes to the kernel log. Warnings also go to the trace in the record, errors to its error list and,
 * for the first kConsoleErrors of them, to the screen: the person at the PC sees why the card did not start. */
enum { SEV_INFO, SEV_WARNING, SEV_ERROR };
static unsigned console_errors;
#define kConsoleErrors 24

static void log_lines(int sev, const char *prefix, const char *fmt, va_list ap)
{
    char buf[512];
    int n = mk_vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    if (!n) return;
    if (sev == SEV_ERROR) {
        mk_trace_error("%s%s", prefix, buf);
        if (console_errors < kConsoleErrors) {
            console_errors++;
            mk_console("nvclean: %s%s", prefix, buf);
            return;     /* mk_console logs it too */
        }
    } else if (sev == SEV_WARNING) {
        mk_trace("%s%s", prefix, buf);
    }
    mk_log("%s%s", prefix, buf);
}

static int sev_of(NvU32 level) { return level >= NV_DBG_ERRORS ? SEV_ERROR : level >= NV_DBG_WARNINGS ? SEV_WARNING : SEV_INFO; }

int NV_API_CALL nv_vprintf(NvU32 level, const char *fmt, va_list ap)
{
    if (level < nvc_rm_debug_level) return 0;
    log_lines(sev_of(level), "", fmt, ap);
    return 0;
}

int NV_API_CALL nv_printf(NvU32 level, const char *fmt, ...)
{
    va_list ap;
    if (level < nvc_rm_debug_level) return 0;
    va_start(ap, fmt); log_lines(sev_of(level), "", fmt, ap); va_end(ap);
    return 0;
}

int NV_API_CALL nv_dev_vprintf(struct nv_state_t *nv, NV_LOG_LEVEL level, const char *fmt, va_list ap)
{
    if (level < NV_LOG_LEVEL_WARNING && nvc_rm_debug_level > NV_DBG_INFO) return 0;
    log_lines(level >= NV_LOG_LEVEL_ERROR ? SEV_ERROR : level >= NV_LOG_LEVEL_WARNING ? SEV_WARNING : SEV_INFO,
              "NVRM: ", fmt, ap);
    return 0;
}

void NV_API_CALL out_string(const char *s) { mk_log("%s", s); mk_trace("RM: %.100s", s); }
void NV_API_CALL os_log_error(const char *fmt, va_list ap) { log_lines(SEV_ERROR, "NVRM error: ", fmt, ap); }
static volatile int given_up;
int nvc_card_given_up(void) { return given_up; }
NV_STATUS NV_API_CALL nv_log_error(nv_state_t *nv, NvU32 num, const char *fmt, va_list ap)
{
    log_lines(SEV_ERROR, "NVRM Xid: ", fmt, ap);
    if (num == 79) given_up = 1;            /* ROBUST_CHANNEL_GPU_HAS_FALLEN_OFF_THE_BUS: RM never asks this card again */
    return NV_OK;
}

void NV_API_CALL os_dbg_init(void) {}
void NV_API_CALL os_dbg_set_level(NvU32 level) {}
void NV_API_CALL os_dbg_breakpoint(void) { mk_log("NVRM: breakpoint"); mk_trace_error("RM breakpoint (assertion)"); mk_backtrace(); }
void NV_API_CALL os_dump_stack(void) { mk_backtrace(); }
void NV_API_CALL os_bug_check(NvU32 code, const char *str)
{
    /* Linux panics here. A panic on this machine leaves a black screen and a reset; log it and go on, the caller
     * fails its own operation and the start-up reports the stage. */
    mk_log("NVRM: bug check 0x%x: %s", code, str ? str : "");
    mk_trace_error("RM bug check 0x%x: %s", code, str ? str : "");
    mk_backtrace();
}
void NV_API_CALL os_add_record_for_crashLog(void *p, NvU32 size) {}
void NV_API_CALL os_delete_record_for_crashLog(void *p) {}

/* ---- time -------------------------------------------------------------------------------------------------- */
NV_STATUS NV_API_CALL os_get_system_time(NvU32 *sec, NvU32 *usec) { mk_wall_time(sec, usec); return NV_OK; }
NvU64 NV_API_CALL os_get_monotonic_time_ns(void) { mk_stack_probe("time"); return mk_now_ns(); }
NvU64 NV_API_CALL os_get_monotonic_time_ns_hr(void) { return mk_now_ns(); }
NvU64 NV_API_CALL os_get_monotonic_tick_resolution_ns(void) { return 1; }
NvU64 NV_API_CALL os_get_cpu_frequency(void) { return 0; }  /* RM measures it itself when 0 is not usable */

NV_STATUS NV_API_CALL os_delay_us(NvU32 us) { mk_trace("os_delay_us %u", us); mk_delay_us(us); return NV_OK; }
NV_STATUS NV_API_CALL os_delay(NvU32 ms)
{
    mk_trace("os_delay %u ms", ms);
    if (mk_can_block()) mk_sleep_ms(ms); else mk_delay_us((NvU64)ms * 1000);
    return NV_OK;
}
NV_STATUS NV_API_CALL os_schedule(void) { mk_yield(); return NV_OK; }

/* ---- processes, threads, CPUs ------------------------------------------------------------------------------ */
NvU32 NV_API_CALL os_get_current_process(void) { return 0; }
void NV_API_CALL os_get_current_process_name(char *buf, NvU32 len) { if (len) { mk_memcpy(buf, "kernel_task", len < 12 ? len : 12); buf[len - 1] = 0; } }
NvU32 NV_API_CALL os_get_current_process_flags(void) { return OS_CURRENT_PROCESS_FLAG_KERNEL_THREAD; }
NV_STATUS NV_API_CALL os_get_current_thread(NvU64 *tid) { *tid = mk_thread_id(); return NV_OK; }
NvU32 NV_API_CALL os_get_cpu_count(void) { return mk_cpu_count(); }
NvU32 NV_API_CALL os_get_cpu_number(void) { return mk_cpu_number(); }
NvBool NV_API_CALL os_is_isr(void) { return NV_FALSE; }   /* see the locking model above */
NvBool NV_API_CALL os_is_administrator(void) { return NV_TRUE; }
NvBool NV_API_CALL os_check_access(RsAccessRight right) { return NV_TRUE; }
NV_STATUS NV_API_CALL os_get_euid(NvU32 *t) { *t = 0; return NV_OK; }
NvU64 NV_API_CALL os_get_max_user_va(void) { return 0x00007fffffffffffULL; }
void *NV_API_CALL os_get_pid_info(void) { return NULL; }
void NV_API_CALL os_put_pid_info(void *p) {}
NV_STATUS NV_API_CALL os_find_ns_pid(void *p, NvU32 *pid) { return NV_ERR_NOT_SUPPORTED; }
NvBool NV_API_CALL os_is_init_ns(void) { return NV_TRUE; }
void *NV_API_CALL os_cgroup_for_pid(int pid, void *info, int impl) { return NULL; }

NV_STATUS NV_API_CALL os_get_version_info(os_version_info *v)
{
    mk_os_version(&v->os_major_version, &v->os_minor_version, &v->os_build_number);
    v->os_build_version_str = "";
    v->os_build_date_plus_str = "";
    return NV_OK;
}
NV_STATUS NV_API_CALL os_get_random_bytes(NvU8 *b, NvU16 n) { mk_random(b, n); return NV_OK; }

/* ---- locks ------------------------------------------------------------------------------------------------- */
NV_STATUS NV_API_CALL os_alloc_spinlock(void **l) { *l = mk_mutex_alloc(); return *l ? NV_OK : NV_ERR_NO_MEMORY; }
void NV_API_CALL os_free_spinlock(void *l) { if (l) mk_mutex_free(l); }
NvU64 NV_API_CALL os_acquire_spinlock(void *l) { mk_mutex_lock(l); return 0; }
void NV_API_CALL os_release_spinlock(void *l, NvU64 old) { mk_mutex_unlock(l); }

NV_STATUS NV_API_CALL os_alloc_mutex(void **m) { *m = mk_mutex_alloc(); return *m ? NV_OK : NV_ERR_NO_MEMORY; }
void NV_API_CALL os_free_mutex(void *m) { if (m) mk_mutex_free(m); }
NV_STATUS NV_API_CALL os_acquire_mutex(void *m) { mk_mutex_lock(m); return NV_OK; }
NV_STATUS NV_API_CALL os_cond_acquire_mutex(void *m) { return mk_mutex_trylock(m) ? NV_OK : NV_ERR_TIMEOUT_RETRY; }
void NV_API_CALL os_release_mutex(void *m) { mk_mutex_unlock(m); }

void *NV_API_CALL os_alloc_semaphore(NvU32 initial)
{
    os_sema *s = mk_alloc(sizeof(*s));
    if (s && !semaInit(s, initial)) { mk_free(s, sizeof(*s)); s = NULL; }
    return s;
}
void NV_API_CALL os_free_semaphore(void *p) { os_sema *s = p; if (!s) return; mk_mutex_free(s->m); mk_free(s, sizeof(*s)); }
NV_STATUS NV_API_CALL os_acquire_semaphore(void *p) { semaTake(p); return NV_OK; }
NV_STATUS NV_API_CALL os_cond_acquire_semaphore(void *p) { return semaTry(p) ? NV_OK : NV_ERR_TIMEOUT_RETRY; }
NV_STATUS NV_API_CALL os_release_semaphore(void *p) { semaGive(p); return NV_OK; }
NvBool NV_API_CALL os_semaphore_may_sleep(void) { return mk_can_block() ? NV_TRUE : NV_FALSE; }

void *NV_API_CALL os_alloc_rwlock(void) { return mk_rw_alloc(); }
void NV_API_CALL os_free_rwlock(void *l) { if (l) mk_rw_free(l); }
NV_STATUS NV_API_CALL os_acquire_rwlock_read(void *l) { mk_rw_read(l); return NV_OK; }
NV_STATUS NV_API_CALL os_acquire_rwlock_write(void *l) { mk_rw_write(l); return NV_OK; }
NV_STATUS NV_API_CALL os_cond_acquire_rwlock_read(void *l) { return mk_rw_try_read(l) ? NV_OK : NV_ERR_TIMEOUT_RETRY; }
NV_STATUS NV_API_CALL os_cond_acquire_rwlock_write(void *l) { return mk_rw_try_write(l) ? NV_OK : NV_ERR_TIMEOUT_RETRY; }
void NV_API_CALL os_release_rwlock_read(void *l) { mk_rw_unlock_read(l); }
void NV_API_CALL os_release_rwlock_write(void *l) { mk_rw_unlock_write(l); }

/* wait queues: a flag and a sleep, as Linux's completion-like nv wait queue */
struct os_wait_queue { mk_mutex *m; int signaled; };
NV_STATUS NV_API_CALL os_alloc_wait_queue(os_wait_queue **wq)
{
    os_wait_queue *q = mk_alloc(sizeof(*q));
    if (!q) return NV_ERR_NO_MEMORY;
    q->m = mk_mutex_alloc();
    if (!q->m) { mk_free(q, sizeof(*q)); return NV_ERR_NO_MEMORY; }
    *wq = q;
    return NV_OK;
}
void NV_API_CALL os_free_wait_queue(os_wait_queue *q) { if (!q) return; mk_mutex_free(q->m); mk_free(q, sizeof(*q)); }
void NV_API_CALL os_wait_uninterruptible(os_wait_queue *q)
{
    mk_mutex_lock(q->m);
    if (!q->signaled) mk_trace("wait queue %p: waiting", (void *)q);
    while (!q->signaled) mk_mutex_sleep(q->m, q, 0);
    q->signaled = 0;
    mk_mutex_unlock(q->m);
}
void NV_API_CALL os_wait_interruptible(os_wait_queue *q) { os_wait_uninterruptible(q); }
void NV_API_CALL os_wake_up(os_wait_queue *q)
{
    mk_mutex_lock(q->m);
    q->signaled = 1;
    mk_wakeup(q, 1);
    mk_mutex_unlock(q->m);
}

/* ---- work queues ------------------------------------------------------------------------------------------- */
/* One kernel thread per queue runs rm_execute_work_item for each item in order. queue NULL: the global queue. */
typedef struct work_item { struct work_item *next; void *data; } work_item;
struct os_work_queue {
    mk_mutex *m;
    work_item *head, *tail;
    int running, busy, stop;
    NvU64 flushes;
    const char *name;
};

static void run_item(void *data) { rm_execute_work_item(NULL, data); }

static void work_thread(void *arg)
{
    struct os_work_queue *q = arg;
    mk_mutex_lock(q->m);
    for (;;) {
        work_item *w;
        while (!q->head && !q->stop) mk_mutex_sleep(q->m, q, 0);
        if (!q->head && q->stop) break;
        w = q->head;
        q->head = w->next;
        if (!q->head) q->tail = NULL;
        q->busy = 1;
        mk_mutex_unlock(q->m);
        mk_trace("work item %p on %s", w->data, q->name);
        mk_stack_run(MK_STACK_WORK, run_item, w->data);
        mk_trace("work item %p done", w->data);
        mk_free(w, sizeof(*w));
        mk_mutex_lock(q->m);
        q->busy = 0;
        mk_wakeup(&q->busy, 1);
    }
    q->running = 0;
    mk_wakeup(&q->running, 1);
    mk_mutex_unlock(q->m);
}

struct os_work_queue *nvc_work_queue_create(const char *name)
{
    struct os_work_queue *q = mk_alloc(sizeof(*q));
    if (!q) return NULL;
    q->m = mk_mutex_alloc();
    q->name = name;
    q->running = 1;
    if (!q->m || mk_thread_start(work_thread, q) != 0) {
        if (q->m) mk_mutex_free(q->m);
        mk_free(q, sizeof(*q));
        return NULL;
    }
    return q;
}

/* An item runs RM code against the card, and RM may wait in there for an answer that never comes. */
#define WORK_WAIT_NS (10 * 1000000000ULL)

int nvc_work_queue_destroy(struct os_work_queue *q)
{
    const NvU64 end = mk_now_ns() + WORK_WAIT_NS;
    if (!q) return 0;
    mk_mutex_lock(q->m);
    q->stop = 1;
    mk_wakeup(q, 1);
    while (q->running && mk_now_ns() < end) mk_mutex_sleep(q->m, &q->running, 100000);
    if (q->running) {
        mk_mutex_unlock(q->m);
        mk_trace_error("work queue %s: an item has not ended in 10 s, it is left behind", q->name);
        return -1;
    }
    mk_mutex_unlock(q->m);
    mk_mutex_free(q->m);
    mk_free(q, sizeof(*q));
    return 0;
}

struct os_work_queue *nvc_global_queue;

NV_STATUS NV_API_CALL os_queue_work_item(struct os_work_queue *q, void *data)
{
    work_item *w;
    if (!q) q = nvc_global_queue;
    if (!q) return NV_ERR_INVALID_STATE;
    w = mk_alloc(sizeof(*w));
    if (!w) return NV_ERR_NO_MEMORY;
    w->data = data;
    mk_mutex_lock(q->m);
    if (q->stop) { mk_mutex_unlock(q->m); mk_free(w, sizeof(*w)); return NV_ERR_INVALID_STATE; }
    if (q->tail) q->tail->next = w; else q->head = w;
    q->tail = w;
    mk_wakeup(q, 0);
    mk_mutex_unlock(q->m);
    return NV_OK;
}

NV_STATUS NV_API_CALL os_flush_work_queue(struct os_work_queue *q, NvBool is_unload)
{
    const NvU64 end = mk_now_ns() + WORK_WAIT_NS;
    NV_STATUS st = NV_OK;
    if (!q) q = nvc_global_queue;
    if (!q) return NV_OK;
    mk_trace("flush work queue %s", q->name);
    mk_mutex_lock(q->m);
    q->flushes++;
    while ((q->head || q->busy) && mk_now_ns() < end) mk_mutex_sleep(q->m, &q->busy, 100000);
    if (q->head || q->busy) st = NV_ERR_TIMEOUT;
    q->flushes--;
    mk_mutex_unlock(q->m);
    if (st != NV_OK) mk_trace_error("work queue %s: not empty after 10 s", q->name);
    return st;
}

NvBool NV_API_CALL os_is_queue_flush_ongoing(struct os_work_queue *q)
{
    if (!q) q = nvc_global_queue;
    return (q && q->flushes) ? NV_TRUE : NV_FALSE;
}

/* ---- PCI and I/O ports ------------------------------------------------------------------------------------- */
void *NV_API_CALL os_pci_init_handle(NvU32 domain, NvU8 bus, NvU8 slot, NvU8 fn, NvU16 *vendor, NvU16 *device)
{
    mk_pci *p = mk_pci_find(domain, bus, slot, fn);
    if (!p) return NULL;
    if (vendor) *vendor = (NvU16)mk_pci_read(p, 0, 2);
    if (device) *device = (NvU16)mk_pci_read(p, 2, 2);
    /* the handle lives as long as the driver: RM keeps handles to the GPU and its upstream bridges */
    return p;
}
NV_STATUS NV_API_CALL os_pci_read_byte(void *h, NvU32 off, NvU8 *v) { if (!h || off >= 4096) return NV_ERR_NOT_SUPPORTED; *v = (NvU8)mk_pci_read(h, off, 1); return NV_OK; }
NV_STATUS NV_API_CALL os_pci_read_word(void *h, NvU32 off, NvU16 *v) { if (!h || off >= 4096) return NV_ERR_NOT_SUPPORTED; *v = (NvU16)mk_pci_read(h, off, 2); return NV_OK; }
NV_STATUS NV_API_CALL os_pci_read_dword(void *h, NvU32 off, NvU32 *v) { if (!h || off >= 4096) return NV_ERR_NOT_SUPPORTED; *v = mk_pci_read(h, off, 4); return NV_OK; }
NV_STATUS NV_API_CALL os_pci_write_byte(void *h, NvU32 off, NvU8 v) { if (!h || off >= 4096) return NV_ERR_NOT_SUPPORTED; mk_pci_write(h, off, v, 1); return NV_OK; }
NV_STATUS NV_API_CALL os_pci_write_word(void *h, NvU32 off, NvU16 v) { if (!h || off >= 4096) return NV_ERR_NOT_SUPPORTED; mk_pci_write(h, off, v, 2); return NV_OK; }
NV_STATUS NV_API_CALL os_pci_write_dword(void *h, NvU32 off, NvU32 v) { if (!h || off >= 4096) return NV_ERR_NOT_SUPPORTED; mk_pci_write(h, off, v, 4); return NV_OK; }
NvBool NV_API_CALL os_pci_remove_supported(void) { return NV_FALSE; }
void NV_API_CALL os_pci_remove(void *h) {}
void NV_API_CALL os_pci_trigger_flr(void *h) { mk_log("NVRM: function-level reset requested (not done)"); mk_trace_error("RM asked for a function-level reset (not done)"); }
NV_STATUS NV_API_CALL os_enable_pci_req_atomics(void *h, enum os_pci_req_atomics_type t) { return NV_ERR_NOT_SUPPORTED; }
NvBool NV_API_CALL os_is_bif_reset_supported(void *h) { return NV_FALSE; }

NvU8 NV_API_CALL os_io_read_byte(NvU32 a) { mk_trace("io rd8 0x%x", a); return mk_inb((NvU16)a); }
NvU16 NV_API_CALL os_io_read_word(NvU32 a) { mk_trace("io rd16 0x%x", a); return mk_inw((NvU16)a); }
NvU32 NV_API_CALL os_io_read_dword(NvU32 a) { mk_trace("io rd32 0x%x", a); return mk_inl((NvU16)a); }
void NV_API_CALL os_io_write_byte(NvU32 a, NvU8 v) { mk_trace("io wr8 0x%x <- 0x%x", a, v); mk_outb((NvU16)a, v); }
void NV_API_CALL os_io_write_word(NvU32 a, NvU16 v) { mk_trace("io wr16 0x%x <- 0x%x", a, v); mk_outw((NvU16)a, v); }
void NV_API_CALL os_io_write_dword(NvU32 a, NvU32 v) { mk_trace("io wr32 0x%x <- 0x%x", a, v); mk_outl((NvU16)a, v); }

/* ---- mappings, caches -------------------------------------------------------------------------------------- */
static int cache_of(NvU32 mode)
{
    return mode == NV_MEMORY_CACHED ? MK_CACHE_DEFAULT : mode == NV_MEMORY_WRITECOMBINED ? MK_CACHE_WC : MK_CACHE_UNCACHED;
}
/*
 * Physical page 0. RM's x86 emulator (vbioscall.c, set up because the card is the primary VGA device) maps
 * 0x0-0x5ff for the real-mode interrupt vectors and BIOS data area. Linux hands out its direct mapping of that RAM,
 * cached only. This machine boots by UEFI: there is no legacy BIOS behind those vectors, and macOS cannot map page 0.
 * So the emulator gets a private zero-filled page: a VBIOS call then finds INT 10h outside the ROM and fails cleanly
 * ("INT10 vector not in ROM") instead of running whatever the vectors point to, and nothing ever writes real page 0.
 */
static NvU8 low_page[4096] __attribute__((aligned(4096)));

void *NV_API_CALL os_map_kernel_space(NvU64 start, NvU64 size, NvU32 mode)
{
    void *va;
    if (!size) return NULL;
    if (start < sizeof(low_page)) {
        if (mode != NV_MEMORY_CACHED || start + size > sizeof(low_page)) {
            mk_trace_error("os_map_kernel_space 0x%llx +0x%llx mode %u: page 0 only cached, refused",
                           (unsigned long long)start, (unsigned long long)size, mode);
            return NULL;
        }
        mk_trace("os_map_kernel_space 0x%llx +0x%llx: private zero page (no legacy BIOS)", (unsigned long long)start,
                 (unsigned long long)size);
        return low_page + start;
    }
    mk_trace("os_map_kernel_space mode %u", mode);
    va = mk_map_phys(start, size, cache_of(mode));
    if (!va) mk_log("NVRM: mapping 0x%llx (+0x%llx) failed", (unsigned long long)start, (unsigned long long)size);
    else nvc_note_map(start, size, va);
    return va;
}
void NV_API_CALL os_unmap_kernel_space(void *va, NvU64 size)
{
    if ((NvU8 *)va >= low_page && (NvU8 *)va < low_page + sizeof(low_page)) return;
    if (va) { nvc_note_unmap(va); mk_unmap(va); }
}
NV_STATUS NV_API_CALL os_flush_cpu_cache_all(void) { return NV_ERR_NOT_SUPPORTED; }  /* x86: coherent PCIe */
NV_STATUS NV_API_CALL os_flush_user_cache(void) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL os_flush_cpu_write_combine_buffer(void) { __asm__ volatile("sfence" ::: "memory"); }

/* ---- what this platform does not have ---------------------------------------------------------------------- */
/* RM brackets rm_init_adapter (and suspend/resume) with these when the GPU drives the console: Linux takes
 * console_lock, so no console write reaches BAR1 while it is being set up */
void NV_API_CALL os_disable_console_access(void) { nvc_console_access(0); }
void NV_API_CALL os_enable_console_access(void) { nvc_console_access(1); }
NvBool NV_API_CALL os_is_efi_enabled(void) { return NV_TRUE; }
NvBool NV_API_CALL os_is_vgx_hyper(void) { return NV_FALSE; }
NV_STATUS NV_API_CALL os_inject_vgx_msi(NvU16 a, NvU64 b, NvU32 c) { return NV_ERR_NOT_SUPPORTED; }
NvBool NV_API_CALL os_is_grid_supported(void) { return NV_FALSE; }
NvU32 NV_API_CALL os_get_grid_csp_support(void) { return 0; }
NV_STATUS NV_API_CALL os_call_vgpu_vfio(void *a, NvU32 b) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_device_vm_present(void) { return NV_ERR_NOT_SUPPORTED; }
NvBool NV_API_CALL os_is_nvswitch_present(void) { return NV_FALSE; }
NV_STATUS NV_API_CALL os_get_acpi_rsdp_from_uefi(NvU32 *p) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_lock_user_pages(void *a, NvU64 n, void **p, NvU32 f) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_lookup_user_io_memory(void *a, NvU64 n, NvU64 **p) { return NV_ERR_NOT_SUPPORTED; }
/* RM calls this whenever memory made from a page array goes (osmemdesc.c). The pages are wired by the GPU user client and
 * stay its own (nv_register_user_pages; nv_unregister_user_pages cleared p): nothing for RM to unlock. */
NV_STATUS NV_API_CALL os_unlock_user_pages(NvU64 n, void *p, NvU32 f) { return p ? NV_ERR_NOT_SUPPORTED : NV_OK; }
NV_STATUS NV_API_CALL os_numa_memblock_size(NvU64 *s) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_alloc_pages_node(NvS32 n, NvU32 a, NvU32 b, NvU64 *c) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_get_page(NvU64 a) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_put_page(NvU64 a) { return NV_ERR_NOT_SUPPORTED; }
NvU32 NV_API_CALL os_get_page_refcount(NvU64 a) { return 0; }
NvU32 NV_API_CALL os_count_tail_pages(NvU64 a) { return 0; }
NV_STATUS NV_API_CALL os_allocate_temporary_file(void **f, NvU64 s) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL os_close_file(void *f) {}
NV_STATUS NV_API_CALL os_write_file(void *f, NvU8 *b, NvU64 s, NvU64 o) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_read_file(void *f, NvU8 *b, NvU64 s, NvU64 o) { return NV_ERR_NOT_SUPPORTED; }
nv_cap_t *NV_API_CALL os_nv_cap_create_dir_entry(nv_cap_t *p, const char *n, int m) { return NULL; }
nv_cap_t *NV_API_CALL os_nv_cap_create_file_entry(nv_cap_t *p, const char *n, int m) { return NULL; }
void NV_API_CALL os_nv_cap_destroy_entry(nv_cap_t *c) {}
int NV_API_CALL os_nv_cap_validate_and_dup_fd(const nv_cap_t *c, int fd) { return -1; }
void NV_API_CALL os_nv_cap_close_fd(int fd) {}
NvS32 NV_API_CALL os_imex_channel_get(NvU64 d) { return -1; }
NvS32 NV_API_CALL os_imex_channel_count(void) { return 0; }
NV_STATUS NV_API_CALL os_tegra_igpu_perf_boost(void *a, NvBool b, NvU32 c, int d) { return NV_ERR_NOT_SUPPORTED; }
NvU64 NV_API_CALL os_get_reclaimable_memory_usage(void) { return 0; }
NV_STATUS NV_API_CALL os_get_numa_node_memory_usage(NvS32 n, NvU64 *f, NvU64 *t) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_numa_add_gpu_memory(void *h, NvU64 o, NvU64 s, NvU32 *n) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_numa_remove_gpu_memory(void *h, NvU64 o, NvU64 s, NvU32 n) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_offline_page_at_address(NvU64 a) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_iommu_sva_bind(void *a, void **h, NvU32 *p) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL os_iommu_sva_unbind(void *h) {}
NvBool NV_API_CALL os_supports_kernel_suspend_notifiers(void) { return NV_FALSE; }
NV_STATUS NV_API_CALL os_read_device_certificate(void *nv, NvU8 *b, NvU32 *s) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL os_read_device_cert_digests(void *nv, const NvU8 *c, NvU32 cs, NvU8 *t, NvU8 *l, NvU32 *ds) { return NV_ERR_NOT_SUPPORTED; }
