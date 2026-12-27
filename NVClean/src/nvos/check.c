/*
 * check.c: what the GPU start left behind, read back before anything relies on it.
 *
 * After rm_init_adapter, before the modesetting core starts:
 *   - the card's config registers and the registers that bind BAR1 and BAR2 (Turing: BAR0 0x1704/0x1714,
 *     0xB80F40/0xB80F48; Blackwell: 0xB80F60/64, 0xB80F70/74; family.c),
 *   - every mapping RM made into BAR1 or BAR3, read back through a mapping of our own,
 *   - a test of CPU access to video memory through BAR1, made the way every RM client makes it (the watchdog, the
 *     modesetting core): allocate video memory with the RM API, map it for the kernel, write, read back.
 * On the test PC the RM watchdog's own use of that path failed (it wrote GPPut = 1 to its channel's USERD in video
 * memory and read back a value >= 32, kernel_watchdog.c:1716), and the PC was reset while the modesetting core
 * started. If the test fails, the display is not started (boot-arg nvc_bar1check=0 starts it anyway).
 * Everything goes to the record's pinned section.
 *
 * Also here: the RM API entry the modesetting core calls (nvkms_call_rm), traced op by op.
 *
 * SPDX-License-Identifier: MIT
 */
/* NVIDIA's nvos.h (the RM API parameter structures), by path: ours has the same name. Found relative to the
 * -I .../arch/nvalloc/unix/include directory of the nvos build. */
#include "../../../../../common/sdk/nvidia/inc/nvos.h"
#include "nvos.h"
#include "nv-kernel-rmapi-ops.h"
#include "class/cl0000.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "class/cl0040.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl0073/ctrl0073dp.h"
#include "ctrl/ctrl0080/ctrl0080unix.h"

/* ---- RM API ops, traced ----------------------------------------------------------------------------------------- */
static const char *op_name(NvU32 op)
{
    switch (op) {
    case NV01_FREE: return "free";
    case NV04_ALLOC: return "alloc";
    case NV04_CONTROL: return "control";
    case NV04_MAP_MEMORY: return "map";
    case NV04_UNMAP_MEMORY: return "unmap";
    case NV04_MAP_MEMORY_DMA: return "map dma";
    case NV04_UNMAP_MEMORY_DMA: return "unmap dma";
    case NV04_ALLOC_CONTEXT_DMA: return "ctxdma";
    case NV04_BIND_CONTEXT_DMA: return "bind ctxdma";
    case NV04_DUP_OBJECT: return "dup";
    case NV04_VID_HEAP_CONTROL: return "vidheap";
    case NV04_ADD_VBLANK_CALLBACK: return "vblank cb";
    default: return "op";
    }
}

/* What an op is about: the class of an alloc, the command of a control, the object of the others. */
static NvU32 op_what(const nvidia_kernel_rmapi_ops_t *o)
{
    switch (o->op) {
    case NV04_ALLOC: return o->params.alloc.hClass;
    case NV04_CONTROL: return o->params.control.cmd;
    case NV04_MAP_MEMORY: return o->params.mapMemory.hMemory;
    case NV04_UNMAP_MEMORY: return o->params.unmapMemory.hMemory;
    case NV04_MAP_MEMORY_DMA: return o->params.mapMemoryDma.hMemory;
    case NV01_FREE: return o->params.free.hObjectOld;
    default: return 0;
    }
}

static NvU32 op_status(const nvidia_kernel_rmapi_ops_t *o)
{
    switch (o->op) {
    case NV04_ALLOC: return o->params.alloc.status;
    case NV04_CONTROL: return o->params.control.status;
    case NV04_MAP_MEMORY: return o->params.mapMemory.status;
    case NV04_UNMAP_MEMORY: return o->params.unmapMemory.status;
    case NV04_MAP_MEMORY_DMA: return o->params.mapMemoryDma.status;
    case NV01_FREE: return o->params.free.status;
    default: return 0;
    }
}

/* ---- numbered steps -----------------------------------------------------------------------------------------------
 * The display start, taken slowly enough that a reset cannot hide where it happened. From the modesetting core's
 * first VT-switch control (0x801e01) on, every RM call and every stage has a number: "#N ..." goes to the record
 * before the call, then a pause if asked for (nvc_pause, ms), "#N now" after it, and "#N ... -> status" when it returns.
 * The lines are kept in memory and reach the drive at every stage, every 250 ms and at an error; each one before going
 * on only line by line (nvc_sync_lines).
 * A call that came up twice already is not paused for again and has no number in its lines, so that a loop
 * (DisplayPort, EDID) stays a few lines of the trace. The pauses end 35 s before the time limit could: 65 s into the
 * display start with the default limit.
 * nvc_stop=N ends the start after step N, nvc_stop=0x... after the first call with that class or command: the next
 * call that would go forward is refused, the modesetting core unwinds by its own error path (from its first free on,
 * everything is allowed again), and the start goes back to the boot screen. */
#define kPauseSpareS 35u
#define kSeen 256
enum { STEPS_OFF, STEPS_WAIT, STEPS_ON };
static int steps, step_no, stop_hit, refuse, refused;
static NvU32 pause_ms, paused_ms, stop_at;
static NvU64 pause_until;
static struct { NvU32 op, what, n; } seen[kSeen];
static unsigned nseen;

/* nvc_sync: 0 no waiting, 1 every line from the end of GPU init on, 2 every line of the whole start; not given: stages and
 * errors. Every line too with nvc_pause, whose point is that the step is on the drive before it runs, and when the last boot
 * died in the start: then the exact step is wanted, and the start may take the time (persist.cpp bounds it). */
int nvc_sync_lines(void)
{
    NvU64 n = mk_boot_arg("nvc_sync", 3);
    if (!n) return MK_SYNC_NONE;
    return n == 1 || n == 2 || mk_boot_arg("nvc_pause", 0) || mk_start_died() ? MK_SYNC_ALL : MK_SYNC_ERRORS;
}

void nvc_steps_begin(void)
{
    int lines = nvc_sync_lines();
    pause_ms = (NvU32)mk_boot_arg("nvc_pause", 0);
    if (pause_ms > 5000) pause_ms = 5000;
    stop_at = (NvU32)mk_boot_arg("nvc_stop", 0);
    pause_until = mk_start_limit_s() > kPauseSpareS ? mk_now_ns() + (mk_start_limit_s() - kPauseSpareS) * 1000000000ULL : 0;
    step_no = 0; stop_hit = refuse = refused = 0; paused_ms = 0; nseen = 0;
    mk_trace_pin("display steps: pause %u ms from RM control 0x%x on, stop at %s0x%x", pause_ms,
                 NV0080_CTRL_CMD_OS_UNIX_VT_SWITCH, stop_at ? "" : "(none) ", stop_at);
    mk_trace_pin("record: %s", lines == MK_SYNC_ALL ? "every line before going on (slow)" :
                 lines == MK_SYNC_ERRORS ? "stages and errors before going on, the rest right after them" : "every 250 ms");
    mk_trace_sync(lines, lines != MK_SYNC_NONE);
    steps = STEPS_WAIT;
}

void nvc_steps_end(void)
{
    if (steps == STEPS_OFF) return;
    steps = STEPS_OFF;
    refuse = 0;
    mk_trace_pin("display steps: %d taken, %u ms of pauses, at least %u bytes of stack never used", step_no, paused_ms,
                 mk_stack_low());
    mk_trace_sync(nvc_sync_lines(), 0);
}

static unsigned times_seen(NvU32 op, NvU32 what)
{
    /* nvkms calls RM from its timers too: a slot is taken with one atomic step. Two threads may both add a new entry,
     * which then only counts twice. */
    unsigned i, have = __atomic_load_n(&nseen, __ATOMIC_ACQUIRE);
    for (i = 0; i < have && i < kSeen; i++) if (seen[i].op == op && seen[i].what == what) return seen[i].n++;
    if (have < kSeen && (i = __atomic_fetch_add(&nseen, 1, __ATOMIC_ACQ_REL)) < kSeen) {
        seen[i].op = op; seen[i].what = what; seen[i].n = 1;
    }
    return 0;
}

static void step_pause(int n, unsigned times)
{
    if (!pause_ms || times >= 2 || mk_now_ns() >= pause_until || nvc_start_late()) return;
    mk_sleep_ms(pause_ms);
    paused_ms += pause_ms;
    mk_trace_all("#%d now", n);
}

static void step_ended(int n, NvU32 what)
{
    if (!stop_at || stop_hit) return;
    if (stop_at < 0x1000 ? (NvU32)n < stop_at : what != stop_at) return;
    stop_hit = refuse = 1;
    mk_trace_pin("nvc_stop: stopping after step #%d", n);
}

/* nvc_mock=1: there is no VT-switch control to start the numbering, so it starts at once */
void nvc_steps_on(void)
{
    if (steps == STEPS_WAIT) steps = STEPS_ON;
}

int nvc_steps_stage(const char *name)
{
    int n;
    if (steps != STEPS_ON) return 0;
    if (stop_hit) return 1;
    n = ++step_no;
    mk_trace_all("#%d stage %s", n, name);
    step_pause(n, 0);
    step_ended(n, 0);
    return stop_hit;
}

/* Refuse a call that would go forward. Frees and unmaps never are. */
static int refuse_op(nvidia_kernel_rmapi_ops_t *o)
{
    if (o->op == NV01_FREE || o->op == NV04_UNMAP_MEMORY || o->op == NV04_UNMAP_MEMORY_DMA) {
        if (refused) refuse = 0;        /* the modesetting core is unwinding: let it do so properly */
        return 0;
    }
    switch (o->op) {
    case NV04_ALLOC: o->params.alloc.status = NV_ERR_INSUFFICIENT_RESOURCES; break;
    case NV04_CONTROL: o->params.control.status = NV_ERR_INSUFFICIENT_RESOURCES; break;
    case NV04_MAP_MEMORY: o->params.mapMemory.status = NV_ERR_INSUFFICIENT_RESOURCES; break;
    case NV04_MAP_MEMORY_DMA: o->params.mapMemoryDma.status = NV_ERR_INSUFFICIENT_RESOURCES; break;
    default: return 0;
    }
    refused = 1;
    mk_trace_all("rm %s 0x%x refused (nvc_stop)", op_name(o->op), op_what(o));
    return 1;
}

/* DisplayPort: what the monitor says its end of the cable can do, and each attempt to train the link. The fastest one that succeeds is what the modes must
 * fit through, and nothing else tells: the kernel API hasn't got it. Link speeds are in units of 0.27 Gbit/s a lane. */
static void say_link(const nvidia_kernel_rmapi_ops_t *o, NvU32 st)
{
    static volatile int failed;
    const void *p = o->op == NV04_CONTROL ? NvP64_VALUE(o->params.control.params) : NULL;
    if (!p) return;
    if (o->params.control.cmd == NV0073_CTRL_CMD_DP_CTRL && o->params.control.paramsSize == sizeof(NV0073_CTRL_DP_CTRL_PARAMS)) {
        const NV0073_CTRL_DP_CTRL_PARAMS *c = p;
        const NvU32 mbit = (c->data >> 8 & 0xff) * 270;
        mk_log("display: DisplayPort link: %u lanes at %u.%02u Gbit/s (command 0x%x, data 0x%x) -> status 0x%x, error 0x%x", c->data & 0x1f, mbit / 1000,
               mbit % 1000 / 10, c->cmd, c->data, st, c->err);
    } else if (o->params.control.cmd == NV0073_CTRL_CMD_DP_AUXCH_CTRL && o->params.control.paramsSize == sizeof(NV0073_CTRL_DP_AUXCH_CTRL_PARAMS)) {
        const NV0073_CTRL_DP_AUXCH_CTRL_PARAMS *a = p;
        const int native = (a->cmd & 8) != 0, reads = (a->cmd & 3) == NV0073_CTRL_DP_AUXCH_CMD_REQ_TYPE_READ;
        /* 0x0000 and 0x2200: the receiver's capabilities, the second one with the speeds from 8.1 Gbit/s on */
        if (!st && native && reads && (a->addr == 0 || a->addr == 0x2200) && a->size >= 3)
            mk_log("display: DisplayPort monitor (0x%x): version 0x%x, up to %u lanes at %u.%02u Gbit/s", a->addr, a->data[0], a->data[2] & 0x1f,
                   a->data[1] * 270 / 1000, a->data[1] * 270 % 1000 / 10);
        else if (st && __atomic_add_fetch(&failed, 1, __ATOMIC_ACQ_REL) <= 16)
            mk_log("display: DisplayPort %s %s at 0x%x, %u bytes -> status 0x%x, reply 0x%x", native ? "register" : "i2c", reads ? "read" : "write", a->addr,
                   a->size, st, a->replyType);
    }
}

/* The modesetting core's RM calls (and ours). The line goes out before the call, so in the synchronous window the
 * record names the call the machine was in; a second line says that it came back. */
void nvc_rmapi_op(void *ops)
{
    nvidia_kernel_rmapi_ops_t *o = ops;
    NvU32 st, what = op_what(o);
    NvU64 t0;
    int n = 0;
    unsigned times = 0;
    if (steps == STEPS_WAIT && o->op == NV04_CONTROL && what == NV0080_CTRL_CMD_OS_UNIX_VT_SWITCH) steps = STEPS_ON;
    if (refuse && refuse_op(o)) return;
    if (steps == STEPS_ON) {
        n = __atomic_add_fetch(&step_no, 1, __ATOMIC_ACQ_REL);
        times = times_seen(o->op, what);
        if (times < 2) mk_trace_all("#%d rm %s 0x%x", n, op_name(o->op), what);
        else mk_trace_all("rm %s 0x%x", op_name(o->op), what);
        step_pause(n, times);
    } else {
        mk_trace_all("rm %s 0x%x", op_name(o->op), what);
    }
    t0 = mk_now_ns();
    rm_kernel_rmapi_op(NULL, ops);
    st = op_status(o);
    if (n && times < 2) mk_trace_all("#%d rm %s 0x%x -> 0x%x, %llu us, stack low %u", n, op_name(o->op), what, st,
                        (unsigned long long)((mk_now_ns() - t0) / 1000), mk_stack_low());
    else mk_trace_all("rm %s 0x%x -> 0x%x", op_name(o->op), what, st);
    if (n) step_ended(n, what);
    say_link(o, st);
    if (st) mk_trace_error("rm %s 0x%x -> status 0x%x", op_name(o->op), what, st);
    else if (o->op == NV04_MAP_MEMORY)
        mk_trace("rm map 0x%x +0x%llx -> %p (phys 0x%llx)", o->params.mapMemory.hMemory,
                 (unsigned long long)o->params.mapMemory.length, NvP64_VALUE(o->params.mapMemory.pLinearAddress),
                 (unsigned long long)mk_mapped_phys(NvP64_VALUE(o->params.mapMemory.pLinearAddress)));
}

/* ---- RM's mappings into BAR1 and BAR3 ---------------------------------------------------------------------------- */
#define NMAPS 32
static struct { NvU64 phys, size; void *va; } bar_maps[NMAPS];
static unsigned bar_maps_lost;

static int bar_of(NvU64 phys)
{
    nvc_dev *d = nvc_the_dev;
    int b;
    if (!d) return -1;
    for (b = 1; b < 3; b++)
        if (phys >= d->desc.bar[b].phys && phys < d->desc.bar[b].phys + d->desc.bar[b].size) return b;
    return -1;
}

/* os_map_kernel_space: note a mapping RM made into BAR1 or BAR3 */
void nvc_note_map(NvU64 phys, NvU64 size, void *va)
{
    unsigned i;
    if (!va || bar_of(phys) < 0) return;
    for (i = 0; i < NMAPS; i++) {
        if (bar_maps[i].va) continue;
        bar_maps[i].phys = phys; bar_maps[i].size = size; bar_maps[i].va = va;
        return;
    }
    bar_maps_lost++;
}

void nvc_note_unmap(void *va)
{
    unsigned i;
    for (i = 0; i < NMAPS; i++) if (bar_maps[i].va == va) bar_maps[i].va = NULL;
}

/* ---- video memory through BAR0's PRAMIN window ------------------------------------------------------------------
 * NV_PBUS_BAR0_WINDOW (BAR0 0x1700): BASE 23:0 is the video memory address >> 16, TARGET 25:24 (0 video memory);
 * BAR0 0x700000 + (address & 0xffff) then reads it. Independent of BAR1 and BAR2, so it shows what the GPU's MMU
 * reads. The window register is put back as found. Blackwell has it at 0x10FD40 (NV_XAL_EP_ZB_BAR0_WINDOW, base 22:0,
 * video memory only). */
static NvU32 rd32(NvU64 phys);
static int mk_snprintf(char *b, size_t n, const char *f, ...)
{
    va_list ap;
    int r;
    va_start(ap, f);
    r = mk_vsnprintf(b, n, f, ap);
    va_end(ap);
    return r < 0 ? 0 : ((size_t)r >= n ? (int)n - 1 : r);
}
static volatile NvU32 *win_reg, *pramin;
static void *win_page;
static NvU32 win_saved, win_cur;

static int pramin_open(const nvc_gpu_desc *g)
{
    win_page = mk_map_phys(g->bar[0].phys + (nvc_r->bar0_window & ~0xfffu), 0x1000, MK_CACHE_UNCACHED);
    pramin = mk_map_phys(g->bar[0].phys + 0x700000, 0x10000, MK_CACHE_UNCACHED);
    if (!win_page || !pramin) {
        if (win_page) mk_unmap(win_page);
        if (pramin) mk_unmap((void *)pramin);
        win_page = NULL; pramin = NULL;
        return 0;
    }
    win_reg = (volatile NvU32 *)((NvU8 *)win_page + (nvc_r->bar0_window & 0xfffu));
    win_saved = *win_reg;
    win_cur = ~0u;
    return 1;
}

static NvU32 fb_rd32(NvU64 a)
{
    NvU32 base = (NvU32)(a >> 16) & nvc_r->window_base;
    if (base != win_cur) {
        *win_reg = (win_saved & ~nvc_r->window_clear) | base;      /* target 0: video memory */
        (void)*win_reg;
        win_cur = base;
    }
    return pramin[(a & 0xffff) >> 2];
}

static NvU64 fb_rd64(NvU64 a) { return (NvU64)fb_rd32(a) | ((NvU64)fb_rd32(a + 4) << 32); }

static void pramin_close(void)
{
    if (!pramin) return;
    *win_reg = win_saved;
    (void)*win_reg;
    mk_unmap(win_page);
    mk_unmap((void *)pramin);
    win_page = NULL; pramin = NULL;
}

/* for mock.c */
int nvc_pramin_open(const nvc_gpu_desc *g) { return pramin_open(g); }
NvU32 nvc_pramin_rd32(NvU64 a) { return fb_rd32(a); }
void nvc_pramin_close(void) { pramin_close(); }

/* An instance block's page directory base (RAMIN words 128-131: PAGE_DIR_BASE lo/hi, ADR_LIMIT lo/hi). */
static NvU64 inst_pdb(const char *what, NvU32 block_reg, NvU32 block_high)
{
    NvU64 inst = nvc_block_addr(nvc_r, block_reg, block_high);
    NvU32 w0 = fb_rd32(inst + 0x200), w1 = fb_rd32(inst + 0x204), w2 = fb_rd32(inst + 0x208), w3 = fb_rd32(inst + 0x20c);
    NvU64 pdb = ((NvU64)w1 << 32) | (w0 & 0xfffff000u);
    mk_trace_pin("%s instance block fb 0x%llx (target %u): page dir 0x%08x 0x%08x (fb 0x%llx, target %u, vol %u, ver2 %u, "
                 "big page %s), limit 0x%08x 0x%08x", what, (unsigned long long)inst, nvc_block_target(nvc_r, block_reg), w0, w1,
                 (unsigned long long)pdb, w0 & 3, (w0 >> 2) & 1, (w0 >> 10) & 1, (w0 >> 11) & 1 ? "64K" : "128K", w2, w3);
    return (w0 & 3) == 0 ? pdb : 0;     /* only a page directory in video memory is walked */
}

/* The MMU's walk for one virtual address (MMU version 2: PD3 48:47, PD2 46:38, PD1 37:29, PD0 28:21 with 16-byte
 * dual entries, PT 20:12 for 4K pages or 20:16 for 64K). Entries: aperture 2:1 (0 invalid, 1 video, 2/3 system),
 * video address 32:8 in 4K units; dual PDE big half: address 32:4 in 256-byte units; PTE: valid 0, kind 63:56. */
static void leaf(const char *what, NvU64 va, const char *size, NvU64 pt, NvU32 idx, int shift)
{
    NvU64 pte = fb_rd64(pt + idx * 8);
    mk_trace_pin("%s va 0x%llx: %s PTE[%u] at fb 0x%llx = 0x%llx: %s, aperture %u, fb 0x%llx, kind 0x%x", what,
                 (unsigned long long)va, size, idx, (unsigned long long)(pt + idx * 8), (unsigned long long)pte,
                 (pte & 1) ? "valid" : (pte & 8) ? "sparse" : "not valid", (unsigned)((pte >> 1) & 3),
                 (unsigned long long)((((pte >> 8) & 0x1ffffffULL) << 12) + (va & ((1ULL << shift) - 1))),
                 (unsigned)(pte >> 56));
}

static void walk(const char *what, NvU64 pdb, NvU64 va)
{
    static const char *name[3] = { "PD3", "PD2", "PD1" };
    static const int shift[3] = { 47, 38, 29 };
    static const NvU64 mask[3] = { 3, 0x1ff, 0x1ff };
    NvU64 a = pdb, e = 0, lo, hi;
    NvU32 idx;
    int lv, ap;
    char path[96];
    int n = 0;
    path[0] = 0;
    for (lv = 0; lv < 3; lv++) {
        idx = (NvU32)((va >> shift[lv]) & mask[lv]);
        e = fb_rd64(a + idx * 8);
        ap = (int)((e >> 1) & 3);
        n += mk_snprintf(path + n, sizeof(path) - n, "%s[%u]=0x%llx ", name[lv], idx, (unsigned long long)e);
        if (ap != 1) {
            mk_trace_pin_error("%s walk va 0x%llx: %s at fb 0x%llx (%s)", what, (unsigned long long)va, path,
                               (unsigned long long)(a + idx * 8), ap ? "points to system memory" : "not valid");
            return;
        }
        a = ((e >> 8) & 0x1ffffffULL) << 12;
    }
    /* PD0: a 16-byte entry with a table of 64K pages (low half) and one of 4K pages (high half); either or both can be
     * there, and a page is mapped by the one whose PTE is valid, so both are read */
    idx = (NvU32)((va >> 21) & 0xff);
    lo = fb_rd64(a + idx * 16);
    hi = fb_rd64(a + idx * 16 + 8);
    mk_trace_pin("%s walk va 0x%llx: %sPD0[%u]=0x%llx:0x%llx", what, (unsigned long long)va, path, idx,
                 (unsigned long long)lo, (unsigned long long)hi);
    if (((lo >> 1) & 3) == 1) leaf(what, va, "64K", ((lo >> 4) & 0x1fffffffULL) << 8, (NvU32)((va >> 16) & 0x1f), 16);
    if (((hi >> 1) & 3) == 1) leaf(what, va, "4K", ((hi >> 8) & 0x1ffffffULL) << 12, (NvU32)((va >> 12) & 0x1ff), 12);
    if (((lo >> 1) & 3) != 1 && ((hi >> 1) & 3) != 1)
        mk_trace_pin_error("%s walk va 0x%llx: no page table in video memory", what, (unsigned long long)va);
}

/* Page table format 3 (Hopper and later; kern_gmmu_fmt_gh10x.c, published/hopper/gh100/dev_mmu.h): levels at VA bits
 * 56, 55:47, 46:38, 37:29 (8-byte entries), a dual level at 28:21 (16 bytes: 64K-page table low, 4K-page table high),
 * then the page tables. Entry: bit 0 IS_PTE (a large page ends the walk there) or VALID in a PTE, aperture 2:1 (PDE:
 * 1 video memory; PTE: 0 video memory), address 51:12. Dual entry: big table address 51:8, small half like a PDE. */
static void leaf3(const char *what, NvU64 va, const char *size, NvU64 pte_at, NvU64 pte, int shift)
{
    NvU32 ap = (NvU32)((pte >> 1) & 3);
    mk_trace_pin("%s va 0x%llx: %s PTE at fb 0x%llx = 0x%llx: %s, aperture %u, fb 0x%llx, kind 0x%x", what,
                 (unsigned long long)va, size, (unsigned long long)pte_at, (unsigned long long)pte,
                 (pte & 1) ? "valid" : "not valid", ap,
                 (unsigned long long)((pte & 0x000ffffffffff000ULL) + (va & ((1ULL << shift) - 1))),
                 (unsigned)((pte >> 8) & 0xf));
}

static void walk3(const char *what, NvU64 pdb, NvU64 va)
{
    static const int shift[4] = { 56, 47, 38, 29 };
    static const NvU64 mask[4] = { 1, 0x1ff, 0x1ff, 0x1ff };
    NvU64 a = pdb, e, lo, hi, big, small;
    NvU32 idx;
    int lv, ap, n = 0;
    char path[128];
    path[0] = 0;
    for (lv = 0; lv < 4; lv++) {
        idx = (NvU32)((va >> shift[lv]) & mask[lv]);
        e = fb_rd64(a + idx * 8);
        n += mk_snprintf(path + n, sizeof(path) - n, "L%d[%u]=0x%llx ", lv, idx, (unsigned long long)e);
        if (e & 1) {    /* a 256 GB or 512 MB page */
            mk_trace_pin("%s walk va 0x%llx: %s", what, (unsigned long long)va, path);
            leaf3(what, va, lv == 2 ? "256G" : "512M", a + idx * 8, e, shift[lv]);
            return;
        }
        ap = (int)((e >> 1) & 3);
        if (ap != 1) {
            mk_trace_pin_error("%s walk va 0x%llx: %s at fb 0x%llx (%s)", what, (unsigned long long)va, path,
                               (unsigned long long)(a + idx * 8), ap ? "points to system memory" : "not valid");
            return;
        }
        a = e & 0x000ffffffffff000ULL;
    }
    idx = (NvU32)((va >> 21) & 0xff);
    lo = fb_rd64(a + idx * 16);
    hi = fb_rd64(a + idx * 16 + 8);
    mk_trace_pin("%s walk va 0x%llx: %sL4[%u]=0x%llx:0x%llx", what, (unsigned long long)va, path, idx,
                 (unsigned long long)lo, (unsigned long long)hi);
    if (lo & 1) { leaf3(what, va, "2M", a + idx * 16, lo, 21); return; }
    big = ((lo >> 8) & ((1ULL << 44) - 1)) << 8;
    small = hi & 0x000ffffffffff000ULL;
    if (((lo >> 1) & 3) == 1) {
        NvU64 at = big + ((va >> 16) & 0x1f) * 8;
        leaf3(what, va, "64K", at, fb_rd64(at), 16);
    }
    if (((hi >> 1) & 3) == 1) {
        NvU64 at = small + ((va >> 12) & 0x1ff) * 8;
        leaf3(what, va, "4K", at, fb_rd64(at), 12);
    }
    if (((lo >> 1) & 3) != 1 && ((hi >> 1) & 3) != 1)
        mk_trace_pin_error("%s walk va 0x%llx: no page table in video memory", what, (unsigned long long)va);
}

static void walk_any(const char *what, NvU64 pdb, NvU64 va)
{
    if (nvc_r->mmu_ver == 3) walk3(what, pdb, va);
    else walk(what, pdb, va);
}

/* ---- reading registers through mappings of our own ---------------------------------------------------------------- */
static NvU32 rd32(NvU64 phys)
{
    volatile NvU32 *p = mk_map_phys(phys, 4, MK_CACHE_UNCACHED);
    NvU32 v;
    if (!p) return 0xdeadbeefu;
    v = *p;
    mk_unmap((void *)p);
    return v;
}

/* BAR1's instance block: Turing's copy in NV_PBUS_BAR1_BLOCK, as before; Blackwell's two halves */
static NvU64 bar1_pdb(const nvc_gpu_desc *g)
{
    NvU64 r = g->bar[0].phys;
    const nvc_regs *R = nvc_r;
    if (R->bar1_block2) return inst_pdb("BAR1", rd32(r + R->bar1_block2), 0);
    return inst_pdb("BAR1", rd32(r + R->bar1_block), rd32(r + R->bar1_high));
}

static void report(const nvc_dev *d)
{
    const nvc_gpu_desc *g = &d->desc;
    NvU64 r = g->bar[0].phys;
    static const char *bn[3] = { "BAR0", "BAR1", "BAR3" };
    unsigned i;
    mk_trace_pin("after start: config cmd/status 0x%08x, BARs 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x",
                 mk_pci_read(g->pci, 0x04, 4), mk_pci_read(g->pci, 0x10, 4), mk_pci_read(g->pci, 0x14, 4),
                 mk_pci_read(g->pci, 0x18, 4), mk_pci_read(g->pci, 0x1c, 4), mk_pci_read(g->pci, 0x20, 4),
                 mk_pci_read(g->pci, 0x24, 4));
    const nvc_regs *R = nvc_r;
    if (R->bar1_block2)
        mk_trace_pin("after start: PMC_BOOT_0 0x%08x, BAR1 block 0x%08x (vf 0x%08x), BAR2 block 0x%08x (vf 0x%08x)",
                     rd32(r), rd32(r + R->bar1_block2), rd32(r + R->bar1_block), rd32(r + R->bar2_block2),
                     rd32(r + R->bar2_block));
    else
        mk_trace_pin("after start: PMC_BOOT_0 0x%08x, BAR1 block 0x%08x:%08x, BAR2 block 0x%08x:%08x", rd32(r),
                     rd32(r + R->bar1_high), rd32(r + R->bar1_block), rd32(r + R->bar2_high), rd32(r + R->bar2_block));
    /* the BAR1 and BAR2 page tables as the GPU's MMU sees them, read through PRAMIN */
    if (pramin_open(g)) {
        NvU64 p1 = bar1_pdb(g), p2 = R->bar2_block2 ? inst_pdb("BAR2", rd32(r + R->bar2_block2), 0)
                                                     : inst_pdb("BAR2", rd32(r + R->bar2_block), rd32(r + R->bar2_high));
        if (p1) {
            mk_trace_pin("BAR1 root: 0x%016llx 0x%016llx 0x%016llx 0x%016llx", (unsigned long long)fb_rd64(p1),
                         (unsigned long long)fb_rd64(p1 + 8), (unsigned long long)fb_rd64(p1 + 16),
                         (unsigned long long)fb_rd64(p1 + 24));
            walk_any("BAR1", p1, 0);                /* the boot console RM keeps at BAR1 offset 0 */
            for (i = 0; i < NMAPS; i++) {
                if (bar_maps[i].va && bar_of(bar_maps[i].phys) == 1)
                    walk_any("BAR1", p1, bar_maps[i].phys - g->bar[1].phys);
            }
        }
        if (p2) walk_any("BAR2", p2, 0);
        pramin_close();
    } else {
        mk_trace_pin_error("PRAMIN window not mapped: no page table dump");
    }
    for (i = 0; i < NMAPS; i++) {
        int b;
        NvU64 off;
        if (!bar_maps[i].va) continue;
        b = bar_of(bar_maps[i].phys);
        if (b < 0) continue;
        off = bar_maps[i].phys - g->bar[b].phys;
        /* a channel's USERD (Nv906fControl) is 0x200 bytes; GPGet and GPPut sit at 0x88 and 0x8c */
        if (bar_maps[i].size <= 0x200 && bar_maps[i].size > 0x8c)
            mk_trace_pin("RM mapping %s+0x%llx +0x%llx: word 0 0x%08x, GPGet 0x%08x, GPPut 0x%08x", bn[b],
                         (unsigned long long)off, (unsigned long long)bar_maps[i].size, rd32(bar_maps[i].phys),
                         rd32(bar_maps[i].phys + 0x88), rd32(bar_maps[i].phys + 0x8c));
        else
            mk_trace_pin("RM mapping %s+0x%llx +0x%llx: word 0 0x%08x", bn[b], (unsigned long long)off,
                         (unsigned long long)bar_maps[i].size, rd32(bar_maps[i].phys));
    }
    if (bar_maps_lost) mk_trace_pin("(%u more RM mappings into BAR1/BAR3 not kept)", bar_maps_lost);
}

/* The MMU's last fault that did not go to a fault buffer (BAR1, BAR2 and physical accesses), and how BAR1 is bound.
 * INFO: type 4:0 (4 unbound instance block), client 14:8 (8 HOST_CPU_NB), access 19:16 (0 read, 1 write). The
 * address, instance and info registers are read-only and keep the last fault after it was acknowledged; STATUS bit 31
 * (VALID) says whether one is waiting. INST bits 11:0 of the low word hold the engine (0x80 BAR1, 0xc0 BAR2).
 * BIND_STATUS: bit 0 BAR1 bind pending, bit 1 outstanding (2 and 3: BAR2). */
static struct { NvU32 w[6]; int known; } last_fault;

static NvU32 faults(const char *when, const nvc_gpu_desc *g)
{
    static const NvU32 reg[6] = { 0xB83080, 0xB83084, 0xB83088, 0xB8308C, 0xB83090, 0xB83094 };
    NvU64 r = g->bar[0].phys;
    NvU32 v[6];
    int i, same = last_fault.known;
    for (i = 0; i < 6; i++) {
        v[i] = rd32(r + reg[i]);
        if (v[i] != last_fault.w[i]) same = 0;
        last_fault.w[i] = v[i];
    }
    mk_trace_pin("%s: fault addr 0x%08x%08x inst 0x%08x%08x info 0x%08x status 0x%08x%s", when, v[1], v[0], v[3], v[2],
                 v[4], v[5], !last_fault.known ? "" : same ? " (unchanged)" : " (CHANGED)");
    last_fault.known = 1;
    if (nvc_r->bar1_block2)
        mk_trace_pin("%s: BAR1 block 0x%08x (vf 0x%08x), bind status 0x%08x", when, rd32(r + nvc_r->bar1_block2),
                     rd32(r + nvc_r->bar1_block), rd32(r + nvc_r->bind_status));
    else
        mk_trace_pin("%s: BAR1 block 0x%08x:%08x (bind status in bits 1:0)", when, rd32(r + nvc_r->bar1_high),
                     rd32(r + nvc_r->bar1_block));
    return v[5];
}

/* Acknowledge a waiting fault as kgmmuServicePriFaults_GV100 does: write STATUS back with VALID set (VALID_CLEAR),
 * which also clears the dropped-fault bits that were read as set. */
static void clear_fault(const nvc_gpu_desc *g, NvU32 status)
{
    volatile NvU32 *p;
    if (!(status & 0x80000000u) || status == 0xffffffffu) return;
    p = mk_map_phys(g->bar[0].phys + 0xB83094, 4, MK_CACHE_UNCACHED);
    if (!p) return;
    *p = status;
    mk_trace_pin("old MMU fault cleared: status now 0x%08x", *p);
    mk_unmap((void *)p);
}

void nvc_check_before_start(nvc_dev *d)
{
    clear_fault(&d->desc, faults("before rm_init_adapter", &d->desc));
}

void nvc_check_adapter_done(nvc_dev *d)
{
    faults("after rm_init_adapter", &d->desc);
    mk_trace_pin("client_managed_console %d, sysmem_mapped_console %d (RM asks for a quiet console when 1 and 0)",
                 d->nv.client_managed_console, d->nv.sysmem_mapped_console);
}

/* RM's os_disable_console_access (on 0) and os_enable_console_access (on 1) */
void nvc_console_access(int on)
{
    nvc_dev *d = nvc_the_dev;
    int screen = !d || !d->desc.headless;       /* a card without outputs: the screen is another card's */
    if (!on && screen) mk_screen_hold();
    if (d) faults(on ? "RM enables console access" : "RM disabled console access", &d->desc);
    if (on && screen) mk_screen_release();
}

/* ---- the BAR1 test ---------------------------------------------------------------------------------------------- */
static NvU32 rm_alloc(NvHandle c, NvHandle parent, NvHandle h, NvU32 cls, void *params)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_ALLOC;
    o.params.alloc.hRoot = c;
    o.params.alloc.hObjectParent = parent;
    o.params.alloc.hObjectNew = h;
    o.params.alloc.hClass = cls;
    o.params.alloc.pAllocParms = NV_PTR_TO_NvP64(params);
    nvc_rmapi_op(&o);
    return o.params.alloc.status;
}

static NvU32 rm_control(NvHandle c, NvHandle h, NvU32 cmd, void *params, NvU32 size)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_CONTROL;
    o.params.control.hClient = c;
    o.params.control.hObject = h;
    o.params.control.cmd = cmd;
    o.params.control.params = NV_PTR_TO_NvP64(params);
    o.params.control.paramsSize = size;
    nvc_rmapi_op(&o);
    return o.params.control.status;
}

static void rm_free(NvHandle c, NvHandle parent, NvHandle h)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV01_FREE;
    o.params.free.hRoot = c;
    o.params.free.hObjectParent = parent;
    o.params.free.hObjectOld = h;
    nvc_rmapi_op(&o);
}

#define H_DEVICE 0x4e430001u
#define H_SUBDEV 0x4e430002u
#define H_MEMORY 0x4e430003u
#define TEST_SIZE 0x10000u

/* 1: writes through BAR1 landed and read back; 0: they did not; -1: the test could not be made */
static int bar1_test(nvc_dev *d, const char *name)
{
    NvHandle client = 0;
    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS id;
    NV0080_ALLOC_PARAMETERS dev;
    NV2080_ALLOC_PARAMETERS sub;
    NV_MEMORY_ALLOCATION_PARAMS mem;
    nvidia_kernel_rmapi_ops_t o;
    volatile NvU32 *p = NULL;
    static const NvU32 at[4] = { 0, 0x40, TEST_SIZE / 8 + 3, TEST_SIZE / 4 - 1 };
    NvU32 before[4], after[4], st;
    int rc = -1, bad = 0, mapped = 0;
    unsigned i;

    if (rm_alloc(0, 0, 0, NV01_ROOT, &client) || !client) { mk_trace_pin_error("BAR1 test: no RM client"); return -1; }
    mk_memset(&id, 0, sizeof(id));
    id.gpuId = d->nv.gpu_id;
    if ((st = rm_control(client, client, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &id, sizeof(id)))) goto out;
    mk_memset(&dev, 0, sizeof(dev));
    dev.deviceId = id.deviceInstance;
    dev.hClientShare = client;
    if ((st = rm_alloc(client, client, H_DEVICE, NV01_DEVICE_0, &dev))) goto out;
    mk_memset(&sub, 0, sizeof(sub));
    if ((st = rm_alloc(client, H_DEVICE, H_SUBDEV, NV20_SUBDEVICE_0, &sub))) goto out;

    /* video memory as the modesetting core allocates an off-screen pitch surface */
    mk_memset(&mem, 0, sizeof(mem));
    mem.owner = 0x4e56434c;     /* 'NVCL' */
    mem.type = NVOS32_TYPE_IMAGE;
    mem.size = TEST_SIZE;
    mem.flags = NVOS32_ALLOC_FLAGS_NO_SCANOUT | NVOS32_ALLOC_FLAGS_FORCE_MEM_GROWS_UP;
    mem.attr = DRF_DEF(OS32, _ATTR, _FORMAT, _PITCH) | DRF_DEF(OS32, _ATTR, _LOCATION, _VIDMEM) |
               DRF_DEF(OS32, _ATTR, _PHYSICALITY, _NONCONTIGUOUS);
    mem.attr2 = DRF_DEF(OS32, _ATTR2, _GPU_CACHEABLE, _NO);
    if ((st = rm_alloc(client, H_DEVICE, H_MEMORY, NV01_MEMORY_LOCAL_USER, &mem))) goto out;

    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_MAP_MEMORY;
    o.params.mapMemory.hClient = client;
    o.params.mapMemory.hDevice = H_SUBDEV;
    o.params.mapMemory.hMemory = H_MEMORY;
    o.params.mapMemory.offset = 0;
    o.params.mapMemory.length = TEST_SIZE;
    nvc_rmapi_op(&o);
    if ((st = o.params.mapMemory.status) || !NvP64_VALUE(o.params.mapMemory.pLinearAddress)) goto out;
    p = NvP64_VALUE(o.params.mapMemory.pLinearAddress);
    mapped = 1;

    for (i = 0; i < 4; i++) before[i] = p[at[i]];
    for (i = 0; i < 4; i++) p[at[i]] = 0x5a5a0000u | i;
    __asm__ volatile("sfence; mfence" ::: "memory");
    for (i = 0; i < 4; i++) { after[i] = p[at[i]]; if (after[i] != (0x5a5a0000u | i)) bad++; }
    faults(name, &d->desc);
    {
        NvU64 phys = mk_mapped_phys((const void *)p);
        int b = bar_of(phys);
        mk_trace_pin("%s: %s: %d of 4 words wrong, at CPU 0x%llx (%s+0x%llx), video memory 0x%llx", name,
                     bad ? "FAILED" : "PASSED", bad, (unsigned long long)phys,
                     b == 1 ? "BAR1" : b == 2 ? "BAR3" : "not a BAR",
                     b > 0 ? (unsigned long long)(phys - d->desc.bar[b].phys) : 0ULL, (unsigned long long)mem.offset);
        mk_trace_pin("%s: read 0x%08x 0x%08x 0x%08x 0x%08x, before the writes 0x%08x 0x%08x 0x%08x 0x%08x", name,
                     after[0], after[1], after[2], after[3], before[0], before[1], before[2], before[3]);
        /* the page tables for the test buffer, and its video memory read directly */
        if (b == 1 && pramin_open(&d->desc)) {
            NvU64 p1 = bar1_pdb(&d->desc);
            if (p1) walk_any(name, p1, phys - d->desc.bar[1].phys);
            mk_trace_pin("%s: its video memory at fb 0x%llx through PRAMIN: 0x%08x 0x%08x", name,
                         (unsigned long long)mem.offset, fb_rd32(mem.offset), fb_rd32(mem.offset + 0x100));
            pramin_close();
        }
    }
    if (bad) mk_trace_error("%s: %d of 4 words written to video memory through BAR1 read back wrong", name, bad);
    rc = bad ? 0 : 1;

out:
    if (rc < 0) mk_trace_pin_error("%s could not be made: RM status 0x%x", name, st);
    if (mapped) {
        mk_memset(&o, 0, sizeof(o));
        o.op = NV04_UNMAP_MEMORY;
        o.params.unmapMemory.hClient = client;
        o.params.unmapMemory.hDevice = H_SUBDEV;
        o.params.unmapMemory.hMemory = H_MEMORY;
        o.params.unmapMemory.pLinearAddress = NV_PTR_TO_NvP64((void *)p);
        nvc_rmapi_op(&o);
    }
    rm_free(client, client, client);     /* frees everything under the client */
    return rc;
}

/* What NVIDIA's fault handler does about a BAR1 fault: bind BAR1's instance block again and wait until the bind is
 * done (kbusBar1InstBlkBind_TU102). On a GSP client that is GSP's job; here it only answers, in nvc_gsponly mode and
 * after a failed test, whether BAR1 was stuck in an old bind or fault, or its page tables do not work. */
static void bar1_rebind(const nvc_gpu_desc *g)
{
    NvU64 r = g->bar[0].phys;
    const nvc_regs *R = nvc_r;
    NvU32 block = rd32(r + (R->bar1_block2 ? R->bar1_block2 : R->bar1_block)), st = 0;
    volatile NvU32 *p;
    int ms;
    if (!(block & R->virt_bit) || block == 0xffffffffu) {
        mk_trace_pin("BAR1 block 0x%08x is not a virtual binding: not bound again", block);
        return;
    }
    p = mk_map_phys(r + R->bar1_block, 4, MK_CACHE_UNCACHED);
    if (!p) return;
    *p = R->bar1_high ? block & ~3u : block;    /* Blackwell: bits 1:0 are the read-only bind status */
    if (R->bar1_high) {         /* its write to the high half starts the bind (kbusBar1InstBlkBind_GH100) */
        volatile NvU32 *h = mk_map_phys(r + R->bar1_high, 4, MK_CACHE_UNCACHED);
        if (h) { *h = *h; mk_unmap((void *)h); }
    }
    __asm__ volatile("sfence" ::: "memory");
    for (ms = 0; ms < 100; ms++) {
        st = rd32(r + R->bind_status);
        if (!(st & 3)) break;
        mk_sleep_ms(1);
    }
    mk_unmap((void *)p);
    mk_trace_pin("BAR1 bound again to 0x%08x: bind status 0x%08x after %d ms", block, st, ms);
}

/* nvc_gsponly=2 leaves BAR1 with RM. RM keeps the boot console mapped at BAR1 offset 0 (kbusInitBar1_GM107); whether the
 * boot screen then still lands on the video memory the card shows is asked of the page tables, page by page. */
int nvc_boot_screen_mapped(const nvc_dev *d)
{
    const nvc_gpu_desc *g = &d->desc;
    mk_screen sc;
    NvU64 off, end, va, fb = 0, pdb;
    int ok = 0;
    if (nvc_r->mmu_ver != 3 || !mk_boot_screen(&sc) || sc.base < g->bar[1].phys) return 0;
    off = sc.base - g->bar[1].phys;
    end = off + (NvU64)sc.pitch * sc.height;
    if (end > g->bar[1].size || !pramin_open(g)) return 0;
    pdb = bar1_pdb(g);
    for (va = off & ~0xfffULL, ok = pdb != 0; ok && va < end; va += 0x1000)
        if (!nvc_lookup3(fb_rd64, pdb, va, &fb) || fb != va) { ok = 0; break; }
    pramin_close();
    mk_trace_pin("boot screen under RM's BAR1 mapping: 0x%llx-0x%llx %s (0x%llx)", (unsigned long long)off,
                 (unsigned long long)end, ok ? "lands where the card shows it" : "does NOT land where the card shows it",
                 (unsigned long long)va);
    return ok;
}

void nvc_check_after_start(nvc_dev *d)
{
    int t;
    nvc_stage("check after start");
    report(d);
    t = bar1_test(d, "BAR1 test");
    if (t == 0 && mk_boot_arg("nvc_gsponly", 0)) {
        clear_fault(&d->desc, last_fault.w[5]);
        bar1_rebind(&d->desc);
        bar1_test(d, "BAR1 test after rebind");
    }
    d->bar1_ok = t != 0;    /* a test that could not be made does not stop the display; a failed one does */
    if (t == 0 && nvc_card_gone(&d->desc)) {
        mk_log("BAR1 test failed because the card is gone: the display will not be started");
    } else if (t == 0) {
        mk_console("nvclean: writes to video memory through BAR1 do not read back: not starting the display");
        mk_log("BAR1 test failed: the display will not be started (nvc_bar1check=0 starts it anyway)");
    }
}
