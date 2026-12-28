/* SPDX-License-Identifier: MIT */
/* Programs on the pretend Cezanne: they come in through the kext's own gate (xkpi_gate.c), with the calls RADV makes. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <amdgpu_drm.h>
#include "cez_host.h"
#include "cez_tests.h"

int xkpi_gate_open(int pid, int system, void **out);
void xkpi_gate_close(void *cookie);
int xkpi_gate_ioctl(void *cookie, unsigned int cmd, void *data);
int xkpi_gate_mmap(void *cookie, void *task, uint64_t offset, uint64_t size, uint64_t fixed, uint64_t *addr);
int xkpi_gate_munmap(void *cookie, uint64_t addr);
#include <sys/mman.h>
#include <pthread.h>
#ifndef __APPLE__
#include "xkpi_sleep.h"

/* as gate_enter in AnathemaRadeon.cpp: every call waits while the PC sleeps */
struct gated { int what, pid, system; void *cookie, **out, *data, *task; unsigned int cmd; uint64_t offset, size, fixed, *addr; };

static int
gated_body(void *p)
{
	struct gated *g = p;

	switch (g->what) {
	case 0: return (xkpi_gate_open(g->pid, g->system, g->out));
	case 1: xkpi_gate_close(g->cookie); return (0);
	case 2: return (xkpi_gate_ioctl(g->cookie, g->cmd, g->data));
	case 3: return (xkpi_gate_mmap(g->cookie, g->task, g->offset, g->size, g->fixed, g->addr));
	}
	return (xkpi_gate_munmap(g->cookie, g->fixed));
}

static int
gated(struct gated g)
{
	return (xkpi_awake_call(gated_body, &g, 1));
}
#define xkpi_gate_open(p, s, o) gated((struct gated){ .what = 0, .pid = (p), .system = (s), .out = (o) })
#define xkpi_gate_close(c) ((void)gated((struct gated){ .what = 1, .cookie = (c) }))
#define xkpi_gate_ioctl(c, n, d) gated((struct gated){ .what = 2, .cookie = (c), .cmd = (n), .data = (d) })
#define xkpi_gate_mmap(c, t, o, s, f, a) gated((struct gated){ .what = 3, .cookie = (c), .task = (t), .offset = (o), .size = (s), .fixed = (f), .addr = (a) })
#define xkpi_gate_munmap(c, a) gated((struct gated){ .what = 4, .cookie = (c), .fixed = (a) })
#endif

#define CMD(nr, data) (0xc0000000u | (unsigned)sizeof(data) << 16 | 'd' << 8 | (nr))
#define CALL(p, nr, data) xkpi_gate_ioctl((p)->cl, CMD(nr, data), &(data))
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #c); bad++; } } while (0)

#define nitems(a) (sizeof(a) / sizeof((a)[0]))

struct prog { void *cl; uint32_t ctx; };
struct buf { uint32_t h; uint64_t size, va; uint32_t *p; };

/* the driver's error numbers are FreeBSD's, as macOS's */
enum { K_ECANCELED = 85, K_ENODEV = 19 };

int xkpi_gpu_is_lost(void);
int xkpi_apps_use(uint64_t *v);	/* xkpi_apps.c */
static int bad;
#define COUNTED(x) (cez_host_chip() == NULL || (x))	/* the chip's own counts exist only on the host */

static void say(const char *s) { fputs(s, stdout); }

static uint64_t
ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return ((uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static int next_pid = 100;

static int next_system;		/* the next one is as WindowServer: the driver's word "system" */
static int
prog_open(struct prog *p)
{
	union drm_amdgpu_ctx c = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };
	int r;

	if ((r = xkpi_gate_open(getenv("CEZ_ONEPID") != NULL ? 100 : next_pid++, next_system, &p->cl)) != 0)
		return (r);
	r = CALL(p, 0x42, c);
	p->ctx = c.out.alloc.ctx_id;
	return (r);
}

static int
buf_new(struct prog *p, struct buf *b, uint64_t size, uint32_t domain, uint64_t flags)
{
	union drm_amdgpu_gem_create c = { .in = { .bo_size = size, .alignment = 4096, .domains = domain, .domain_flags = flags } };
	int r = CALL(p, 0x40, c);

	memset(b, 0, sizeof(*b));
	b->size = size;
	b->h = c.out.handle;
	return (r);
}

static int
buf_cpu(struct prog *p, struct buf *b)
{
	union drm_amdgpu_gem_mmap m = { .in.handle = b->h };
	uint64_t a = 0;
	int r = CALL(p, 0x41, m);

	if (r == 0)
		r = xkpi_gate_mmap(p->cl, NULL, m.out.addr_ptr, b->size, 0, &a);
	b->p = (uint32_t *)(uintptr_t)a;
	return (r);
}

static int
buf_gpu_flags(struct prog *p, struct buf *b, uint64_t va, int op, uint32_t flags)
{
	struct drm_amdgpu_gem_va v = { .handle = b->h, .operation = op, .va_address = va, .map_size = b->size,
	    .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE | flags };

	b->va = va;
	return (CALL(p, 0x48, v));
}

static int
buf_gpu(struct prog *p, struct buf *b, uint64_t va, int op)
{
	return (buf_gpu_flags(p, b, va, op, 0));
}

static int
buf_close(struct prog *p, struct buf *b)
{
	struct drm_gem_close c = { .handle = b->h };

	return (CALL(p, 0x09, c));
}

static int
buf_all(struct prog *p, struct buf *b, uint64_t size, uint32_t domain, uint64_t va)
{
	int r = buf_new(p, b, size, domain, 0);

	if (r == 0)
		r = buf_cpu(p, b);
	return (r != 0 ? r : buf_gpu(p, b, va, AMDGPU_VA_OP_MAP));
}

/* a command buffer of dw dwords at ib's start; *seq: what to wait for */
static int
submit(struct prog *p, const struct buf *ib, uint32_t dw, int ip, int ring, const struct buf *const *use, int nuse, uint64_t *seq)
{
	struct drm_amdgpu_bo_list_entry e[8];
	struct drm_amdgpu_bo_list_in l = { .operation = ~0u, .list_handle = ~0u, .bo_number = (uint32_t)nuse + 1, .bo_info_size = sizeof(e[0]),
	    .bo_info_ptr = (uintptr_t)e };
	struct drm_amdgpu_cs_chunk_ib c = { .va_start = ib->va, .ib_bytes = dw * 4, .ip_type = (uint32_t)ip, .ring = (uint32_t)ring };
	struct drm_amdgpu_cs_chunk k[2] = { { AMDGPU_CHUNK_ID_IB, sizeof(c) / 4, (uintptr_t)&c },
	    { AMDGPU_CHUNK_ID_BO_HANDLES, sizeof(l) / 4, (uintptr_t)&l } };
	uint64_t kp[2] = { (uintptr_t)&k[0], (uintptr_t)&k[1] };
	union drm_amdgpu_cs cs = { .in = { .ctx_id = p->ctx, .num_chunks = 2, .chunks = (uintptr_t)kp } };
	int i, r;

	e[0] = (struct drm_amdgpu_bo_list_entry){ ib->h, 0 };
	for (i = 0; i < nuse; i++)
		e[i + 1] = (struct drm_amdgpu_bo_list_entry){ use[i]->h, 0 };
	r = CALL(p, 0x44, cs);
	*seq = cs.out.handle;
	return (r);
}

/* 0 done, ETIME after so many ms, or the job's error */
static int
wait_for(struct prog *p, int ip, int ring, uint64_t seq, unsigned int limit)
{
	uint64_t end = ms() + limit;
	int r;

	for (;;) {
		union drm_amdgpu_wait_cs w = { .in = { .handle = seq, .timeout = 0, .ip_type = (uint32_t)ip, .ring = (uint32_t)ring, .ctx_id = p->ctx } };

		r = CALL(p, 0x49, w);
		if (r != 0)
			return (r);
		if (w.out.status == 0)
			return (0);
		if (ms() >= end) {
			if (limit > 1000) {
				cez_host_lock();
				cez_dump(cez_host_chip(), say);
				cez_host_unlock();
			}
			return (ETIME);
		}
		usleep(1000);
	}
}

static uint32_t
put(uint32_t *ib, uint32_t n, uint64_t va, uint32_t v)		/* WRITE_DATA to memory */
{
	ib[n++] = 0xc0033700, ib[n++] = 5 << 8 | 1 << 20, ib[n++] = (uint32_t)va, ib[n++] = (uint32_t)(va >> 32), ib[n++] = v;
	return (n);
}

static uint32_t
copy(uint32_t *ib, uint32_t n, uint64_t from, uint64_t to)	/* COPY_DATA, one dword */
{
	ib[n++] = 0xc0044000, ib[n++] = 1 | 5 << 8 | 1 << 20, ib[n++] = (uint32_t)from, ib[n++] = (uint32_t)(from >> 32);
	ib[n++] = (uint32_t)to, ib[n++] = (uint32_t)(to >> 32);
	return (n);
}

static uint32_t
fill_sdma(uint32_t *ib, uint32_t n, uint64_t va, uint32_t v, uint32_t bytes)
{
	ib[n++] = 11, ib[n++] = (uint32_t)va, ib[n++] = (uint32_t)(va >> 32), ib[n++] = v, ib[n++] = bytes - 1;
	return (n);
}

/* A compute shader: SET_SH_REG for everything a dispatch reads, then DISPATCH_DIRECT. The real chip needs all of it: without a thread count
 * or compute units nothing runs. The graphics ring wants the packets marked as compute (bit 1 of the header). groups of 64 threads. */
static uint32_t
run_shader(uint32_t *ib, uint32_t n, uint64_t code, int ip, uint64_t data, uint32_t groups)
{
	const uint32_t c = ip == AMDGPU_HW_IP_GFX ? 2 : 0;

	ib[n++] = 0xc0067600 | c, ib[n++] = 0x204, ib[n++] = 0, ib[n++] = 0, ib[n++] = 0, ib[n++] = 64, ib[n++] = 1, ib[n++] = 1;	/* START, NUM_THREAD */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x20c, ib[n++] = (uint32_t)(code >> 8), ib[n++] = (uint32_t)(code >> 40);		/* PGM */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x212, ib[n++] = 0x002c0000, ib[n++] = 0x84;	/* RSRC1: 4 VGPRs, 16 SGPRs; RSRC2: 2 user SGPRs, group id */
	ib[n++] = 0xc0047600 | c, ib[n++] = 0x215, ib[n++] = 0, ib[n++] = ~0u, ib[n++] = ~0u, ib[n++] = 0;	/* limits, units of SE0 and SE1, no scratch */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x219, ib[n++] = ~0u, ib[n++] = ~0u;		/* units of SE2 and SE3 */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x240, ib[n++] = (uint32_t)data, ib[n++] = (uint32_t)(data >> 32);	/* s0, s1 */
	ib[n++] = 0xc0031500 | c, ib[n++] = groups, ib[n++] = 1, ib[n++] = 1, ib[n++] = 1;
	return (n);
}

enum { GTT = AMDGPU_GEM_DOMAIN_GTT, VRAM = AMDGPU_GEM_DOMAIN_VRAM, GFX = AMDGPU_HW_IP_GFX, COMP = AMDGPU_HW_IP_COMPUTE, DMA = AMDGPU_HW_IP_DMA };
#define VA(i) (0x100000000ull + (uint64_t)(i) * 0x1000000)

/* one job on a ring that writes v into data[slot]; its wait's result */
static int
job(struct prog *p, struct buf *ib, struct buf *data, int ip, int ring, uint32_t slot, uint32_t v)
{
	const struct buf *use[1] = { data };
	uint64_t seq;
	uint32_t n;
	int r;

	n = ip == DMA ? fill_sdma(ib->p, 0, data->va + 4 * slot, v, 4) : put(ib->p, 0, data->va + 4 * slot, v);
	if (ip == DMA)
		while (n % 8)
			ib->p[n++] = 0;
	r = submit(p, ib, n, ip, ring, use, 1, &seq);
	return (r != 0 ? r : wait_for(p, ip, ring, seq, 8000));	/* longer than the 5 s another program can hold the queue */
}

/* every kind of ring does a program's work, and the memory is what the program sees */
static void
t_prog(void)
{
	struct prog p;
	struct buf ib, d;
	int i;

	CHECK(prog_open(&p) == 0);
	CHECK(buf_all(&p, &ib, 4096, GTT, VA(1)) == 0);
	CHECK(buf_all(&p, &d, 65536, GTT, VA(2)) == 0);
	if (bad || job(&p, &ib, &d, GFX, 0, 0, 0x10) != 0 && ++bad)
		return;
	CHECK(job(&p, &ib, &d, GFX, 0, 1, 0x11) == 0 && d.p[1] == 0x11);
	for (i = 0; i < 4; i++)
		CHECK(job(&p, &ib, &d, COMP, i, 10 + i, 0x20 + i) == 0 && d.p[10 + i] == 0x20u + i);
	CHECK(job(&p, &ib, &d, DMA, 0, 40, 0x33) == EINVAL);	/* the copy engine is the driver's */
	xkpi_gate_close(p.cl);
}

/* A real shader: every thread writes 0x5a000000 + its number. Assembled by llvm-mc for gfx90c:
 * s_lshl_b32 s2, s2, 6; v_add_u32 v0, s2, v0; v_lshlrev_b32 v3, 2, v0; v_add_co_u32 v1, vcc, s0, v3; v_mov_b32 v2, s1;
 * v_addc_co_u32 v2, vcc, 0, v2, vcc; v_add_u32 v0, 0x5a000000, v0; global_store_dword v[1:2], v0; s_endpgm */
static const uint32_t fill_code[] = { 0x8e028602, 0x68000002, 0x24060082, 0x32020600, 0x7e040201, 0x38040480, 0x680000ff, 0x5a000000,
    0xdc708000, 0x007f0001, 0xbf810000 };

static void
t_compute(void)
{
	struct prog p;
	struct buf ib, d, code;
	const struct buf *use[2] = { &d, &code };
	uint64_t seq;
	uint32_t i, wrong;
	int ip, ring, r;

	CHECK(prog_open(&p) == 0);
	CHECK(buf_all(&p, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0 && buf_all(&p, &code, 4096, GTT, VA(3)) == 0);
	if (bad)
		return;
	memcpy(code.p, fill_code, sizeof(fill_code));
	for (ip = 0; ip < 2; ip++)
		for (ring = 0; ring < (ip == COMP ? 4 : 1); ring++) {
			memset(d.p, 0, 65536);
			r = submit(&p, &ib, run_shader(ib.p, 0, code.va, ip, d.va, 128), ip, ring, use, 2, &seq);
			r = r != 0 ? r : wait_for(&p, ip, ring, seq, 8000);
			for (i = wrong = 0; i < 16384; i++)
				wrong += d.p[i] != (i < 8192 ? 0x5a000000u + i : 0);
			printf("compute: %s %d: result %d, %u of 16384 words wrong, first %#x\n", ip == GFX ? "graphics" : "compute", ring, r, wrong, d.p[0]);
			CHECK(r == 0 && wrong == 0);
		}
	xkpi_gate_close(p.cl);
}

/* one program does what the chip refuses (a register of the driver's; an address it has not mapped, from a shader), and the others must go on */
static void
refused(int by_shader, int first, int last)
{
	struct prog a, b;
	struct buf ia, ib, db, code;
	const struct buf *use[1] = { &code };
	uint64_t seq, t0;
	int ip, r;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (ip = first; ip <= last && !bad; ip++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &code, 4096, GTT, VA(3)) == 0);
		if (bad)
			return;
		if (by_shader) {
			memcpy(code.p, fill_code, sizeof(fill_code));
			r = submit(&a, &ia, run_shader(ia.p, 0, code.va, ip, VA(9), 1), ip, 0, use, 1, &seq);
		} else {
			ia.p[0] = 0xc0033700, ia.p[1] = 0, ia.p[2] = 0x28eb, ia.p[3] = 0, ia.p[4] = 0x1234;
			r = submit(&a, &ia, 5, ip, 0, use, 1, &seq);
		}
		CHECK(r == 0);
		t0 = ms();
		r = wait_for(&a, ip, 0, seq, 8000);
		printf("refused on %s: the program's job came back after %llu ms with %d\n", ip ? "compute" : "graphics", (unsigned long long)(ms() - t0), r);
		CHECK(r != ETIME);
		t0 = ms();
		r = job(&b, &ib, &db, GFX, 0, ip, 0x41 + ip);
		printf("refused: another program's next graphics job: %d after %llu ms\n", r, (unsigned long long)(ms() - t0));
		CHECK(r == 0 && db.p[ip] == 0x41u + ip);
		r = job(&b, &ib, &db, COMP, 0, 8 + ip, 0x51 + ip);
		CHECK(r == 0 && db.p[8 + ip] == 0x51u + ip);
		xkpi_gate_close(a.cl);
	}
	xkpi_gate_close(b.cl);
}

/* The same again and again, each time by a new program, with another's work before it, behind it and on a compute queue. In turn: refused at
 * once, when the job before it has only just ended; refused when the other's next job stands behind it on the ring for certain */
static void
t_again(void)
{
	const struct cez_stats *s = cez_stats(cez_host_chip());
	struct prog a, b;
	struct buf ia, d, ib[3], db;
	const struct buf *ua[1] = { &d }, *ub[1] = { &db };
	uint64_t sa, sb[3], t0, most = 0;
	int i, k, r, told = 0, n = getenv("CEZ_CALLS") != NULL ? atoi(getenv("CEZ_CALLS")) : 100;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &db, 4096, GTT, VA(5)) == 0);
	for (k = 0; k < 3; k++)
		CHECK(buf_all(&b, &ib[k], 4096, GTT, VA(1 + k)) == 0);
	for (i = 1; i <= n && !bad; i++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_new(&a, &d, 4096, GTT, 0) == 0 && buf_cpu(&a, &d) == 0 &&
		    buf_gpu_flags(&a, &d, VA(3), AMDGPU_VA_OP_MAP, AMDGPU_VM_MTYPE_UC) == 0);	/* cached, a real chip never saw the 1 written below */
		if (bad)
			return;
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)d.va, (uint32_t)(d.va >> 32), 1, ~0u, 4, 0xc0033700, 0, 0x28eb, 0, 0x1234 };
		memcpy(ia.p, w, sizeof(w));
		d.p[0] = i & 1;
		CHECK(submit(&b, &ib[0], put(ib[0].p, 0, db.va, (uint32_t)i), GFX, 0, ub, 1, &sb[0]) == 0);
		CHECK(submit(&a, &ia, 12, GFX, 0, ua, 1, &sa) == 0);
		CHECK(submit(&b, &ib[1], put(ib[1].p, 0, db.va + 4, (uint32_t)i), GFX, 0, ub, 1, &sb[1]) == 0);
		CHECK(submit(&b, &ib[2], put(ib[2].p, 0, db.va + 8, (uint32_t)i), COMP, 0, ub, 1, &sb[2]) == 0);
		if (!(i & 1)) {
			CHECK(wait_for(&b, GFX, 0, sb[0], 8000) == 0);
			usleep(20000);
			d.p[0] = 1;
		}
		t0 = ms();
		for (k = 0; k < 3; k++) {
			r = wait_for(&b, k == 2 ? COMP : GFX, 0, sb[k], 8000);
			if (r != 0 || db.p[k] != (uint32_t)i)
				printf("again: round %d, the other program's job %d (%s): %d, memory %#x\n", i, k, k == 2 ? "compute" : k ? "behind the hung one" : "before it", r, db.p[k]);
			CHECK(r == 0 && db.p[k] == (uint32_t)i);
			told += r != 0;
		}
		r = wait_for(&a, GFX, 0, sa, 8000);	/* the error of the job itself */
		CHECK(r != 0 && r != ETIME);
		if (ms() - t0 > most)
			most = ms() - t0;
		CHECK(job(&b, &ib[1], &db, GFX, 0, 3, (uint32_t)i) == 0 && db.p[3] == (uint32_t)i);
		xkpi_gate_close(a.cl);
	}
	printf("again: %d times, %u resets of the block, the other program waited %llu ms at most and lost %d jobs\n", i - 1, s->gfx_resets, (unsigned long long)most, told);
	CHECK((cez_host_chip() == NULL || s->gfx_resets == (unsigned)n) && !xkpi_gpu_is_lost());	/* NULL: in macOS, see the log there */
	CHECK(told == 0 && most < 4500);	/* 5000: the reset waited for the time-out */
	xkpi_gate_close(b.cl);
}

static void t_register(void) { refused(0, 0, 1); }
static void t_stray(void) { refused(1, 0, 1); }
/* one at a time, for a real chip: a failure of the one leaves no answer about the other */
static void t_reggfx(void) { refused(0, 0, 0); }
static void t_regcomp(void) { refused(0, 1, 1); }
static void t_straygfx(void) { refused(1, 0, 0); }
static void t_straycomp(void) { refused(1, 1, 1); }

/* two programs at the same addresses do not meet, and what one has not mapped it does not get */
static void
t_spaces(void)
{
	struct prog a, b;
	struct buf ia, ib, da, db, only;
	const struct cez_stats *s = cez_stats(cez_host_chip());
	const struct buf *use[1] = { &db };
	unsigned int faults;
	uint64_t seq;
	uint32_t n;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	CHECK(buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0);
	CHECK(buf_all(&a, &da, 4096, GTT, VA(2)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(buf_all(&a, &only, 4096, GTT, VA(3)) == 0);
	if (bad)
		return;
	CHECK(job(&a, &ia, &da, GFX, 0, 0, 0xaaaa) == 0 && job(&b, &ib, &db, GFX, 0, 0, 0xbbbb) == 0);
	CHECK(da.p[0] == 0xaaaa && db.p[0] == 0xbbbb);
	only.p[0] = 0x5ec5e7;
	db.p[1] = 0;
	faults = s->vm_faults;
	n = copy(ib.p, 0, VA(3), db.va + 4);
	n = put(ib.p, n, VA(3) + 8, 0x666);
	CHECK(submit(&b, &ib, n, GFX, 0, use, 1, &seq) == 0);
	wait_for(&b, GFX, 0, seq, 5000);
	CHECK(db.p[1] != 0x5ec5e7 && only.p[2] != 0x666 && COUNTED(s->vm_faults > faults));
	/* the driver's registers are not a program's */
	faults = s->priv_faults;
	ib.p[0] = 0xc0033700, ib.p[1] = 0, ib.p[2] = 0x28eb, ib.p[3] = 0, ib.p[4] = 0x1234;
	CHECK(submit(&b, &ib, 5, GFX, 0, use, 1, &seq) == 0);
	wait_for(&b, GFX, 0, seq, 5000);
	CHECK(COUNTED(s->priv_faults > faults));
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

/* R1: a program keeps a mapping of its own of a buffer it gave back. The machine must stand, and whoever gets memory next must not
 * share it with that program */
static void
t_alias(void)
{
	struct prog a, b;
	struct buf d, e[64];
	uint32_t *mine, i, k, seen = 0, hit = 0;
	const uint32_t domains[2] = { GTT, VRAM };
	int t;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	for (t = 0; t < 2 && !bad; t++) {
		CHECK(buf_new(&a, &d, 1 << 20, domains[t], 0) == 0 && buf_cpu(&a, &d) == 0);
		if (bad)
			return;
		for (i = 0; i < 1 << 18; i += 1024)
			d.p[i] = 0xa11a5;
		mine = cez_prog_remap(d.p, 1 << 20);
		CHECK(mine != NULL && mine[1024] == 0xa11a5);
		CHECK(xkpi_gate_munmap(a.cl, (uintptr_t)d.p) == 0 && buf_close(&a, &d) == 0);
		usleep(300000);
		for (k = 0; k < 64; k++) {
			if (buf_new(&b, &e[k], 1 << 20, domains[t], 0) != 0 || buf_cpu(&b, &e[k]) != 0) {
				CHECK(!"the second program's buffer");
				return;
			}
			for (i = 0; i < 1 << 18; i += 1024) {
				seen += e[k].p[i] == 0xa11a5;
				e[k].p[i] = 0xbbbbb;
			}
		}
		for (i = 0; i < 1 << 18; i += 1024)
			hit += mine[i] == 0xbbbbb;
		printf("alias, %s: of 256 pages the first program kept %u hold the second one's data; the second found %u of the first one's\n",
		    t ? "carve-out" : "system memory", hit, seen);
		CHECK(hit == 0 && seen == 0);
		for (k = 0; k < 64; k++) {
			xkpi_gate_munmap(b.cl, (uintptr_t)e[k].p);
			buf_close(&b, &e[k]);
		}
	}
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
	usleep(300000);
	cez_prog_exit();
}

static int
endless(struct prog *p, struct buf *ib, struct buf *code, int ip, int ring, uint64_t *seq)
{
	const struct buf *use[1] = { code };

	code->p[0] = 0xbf82ffff;
	return (submit(p, ib, run_shader(ib->p, 0, code->va, ip, 0, 1), ip, ring, use, 1, seq));
}

/* R2: a program that never ends. how: what the chip does not do for the driver (cez_break) */
static void
hang(int how, int wait_forever)
{
	struct prog a, a2, b;
	struct buf ia, ca, ia2, ca2, ib, db;
	const struct cez_stats *s = cez_stats(cez_host_chip());
	uint64_t seq, seq2, t0;
	int ip, r;

	cez_break(cez_host_chip(), (unsigned)how);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&a2) == 0 && buf_all(&a2, &ia2, 4096, GTT, VA(1)) == 0 && buf_all(&a2, &ca2, 4096, GTT, VA(2)) == 0);
	for (ip = 0; ip < 2 && !bad; ip++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
		CHECK(job(&b, &ib, &db, ip, 0, 0, 1) == 0);
		if (wait_forever) {	/* no shader: the processor itself waits for a value that never comes */
			const struct buf *use[1] = { &ca };
			uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)ca.va, (uint32_t)(ca.va >> 32), 0x7777, ~0u, 4 };

			memcpy(ia.p, w, sizeof(w));
			CHECK(submit(&a, &ia, 7, ip, 0, use, 1, &seq) == 0);
		} else
			CHECK(endless(&a, &ia, &ca, ip, 0, &seq) == 0);
		usleep(100000);
		t0 = ms();
		/* the other program's job stands behind it on the same ring */
		{
			const struct buf *use[1] = { &db };
			uint32_t n = put(ib.p, 0, db.va + 8, 0x600d + (uint32_t)ip);

			CHECK(submit(&b, &ib, n, ip, 0, use, 1, &seq2) == 0);
			r = wait_for(&b, ip, 0, seq2, 30000);
		}
		printf("hang on %s: the other program's job came back after %llu ms with %d, its memory says %#x\n", ip ? "compute" : "graphics",
		    (unsigned long long)(ms() - t0), r, db.p[2]);
		CHECK(r != ETIME);
		CHECK(r == 0 && db.p[2] == 0x600du + (uint32_t)ip);	/* it had not begun, and ran after the reset */
		CHECK(job(&b, &ib, &db, ip, 0, 1, 0x77) == 0 && db.p[1] == 0x77);
		CHECK(wait_for(&a, ip, 0, seq, 8000) != ETIME);
		/* the guilty program is out, whatever it opens; another connection is another program */
		r = endless(&a, &ia, &ca, ip, 0, &seq);
		printf("hang: the guilty program's next job: %d\n", r);
		CHECK(r == K_ECANCELED);
		{
			union drm_amdgpu_ctx c = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };

			CHECK(CALL(&a, 0x42, c) == K_ECANCELED);
		}
		CHECK(job(&a2, &ia2, &ca2, ip, 0, 5, 0x55) == 0 && ca2.p[5] == 0x55);
		xkpi_gate_close(a.cl);
	}
	printf("chip: waves killed %u, queue resets %u, whole resets %u\n", s->waves_killed, s->queue_resets, s->mode2_resets);
	CHECK(s->mode2_resets == 0);
	xkpi_gate_close(a2.cl);
	xkpi_gate_close(b.cl);
}

/* two jobs of one program in a row on the graphics ring that stop the processor itself, and another program's behind them */
static void
t_double(void)
{
	struct prog a, b;
	struct buf ia[2], ca, ib, db;
	const struct buf *ua[1] = { &ca }, *ub[1] = { &db };
	uint64_t seq, seq2, t0;
	int i, r;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(3)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (i = 0; i < 2; i++) {
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(3), (uint32_t)(VA(3) >> 32), 0x7777, ~0u, 4 };

		CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0);
		memcpy(ia[i].p, w, sizeof(w));
	}
	for (i = 0; i < 2; i++)
		CHECK(submit(&a, &ia[i], 7, GFX, 0, ua, 1, &seq) == 0);
	usleep(50000);
	t0 = ms();
	CHECK(submit(&b, &ib, put(ib.p, 0, db.va, 0x99), GFX, 0, ub, 1, &seq2) == 0);
	r = wait_for(&b, GFX, 0, seq2, 20000);
	printf("double: the other program's job after %llu ms: %d\n", (unsigned long long)(ms() - t0), r);
	CHECK(r == 0 && db.p[0] == 0x99 && ms() - t0 < 7000);
	xkpi_gate_close(a.cl);
	CHECK(job(&b, &ib, &db, GFX, 0, 1, 5) == 0);
	xkpi_gate_close(b.cl);
}

/* a compute queue starts anew after its reset: the jobs of those who shared it with the guilty program stood behind its, and run again */
enum { OTHERS = 20 };	/* more than there are queues, so that each has several */
static void
t_queue(void)
{
	struct prog a, b[OTHERS];
	struct buf ia, ca, ib[OTHERS], db[OTHERS];
	uint64_t seq, s2[OTHERS];
	int i, r, told = 0;

	cez_break(cez_host_chip(), CEZ_SOFT_FAILS);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
	/* each of the others holds its queue until it may go on, so that every queue has several of them, and one the guilty program's job */
	for (i = 0; i < OTHERS; i++) {
		const struct buf *use[1] = { &db[i] };
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(2) + 64, (uint32_t)(VA(2) >> 32), 1, ~0u, 4 };

		CHECK(prog_open(&b[i]) == 0 && buf_all(&b[i], &ib[i], 4096, GTT, VA(1)) == 0 && buf_all(&b[i], &db[i], 4096, GTT, VA(2)) == 0);
		memcpy(ib[i].p, w, sizeof(w));
		CHECK(submit(&b[i], &ib[i], put(ib[i].p, 7, VA(2), 0x90 + i), COMP, 0, use, 1, &s2[i]) == 0);
		if (i == 4)
			CHECK(endless(&a, &ia, &ca, COMP, 0, &seq) == 0);
	}
	usleep(200000);
	for (i = 0; i < OTHERS; i++)
		db[i].p[16] = 1;
	for (i = 0; i < OTHERS; i++) {
		r = wait_for(&b[i], COMP, 0, s2[i], 9000);
		CHECK(r == 0 && db[i].p[0] == 0x90u + i);
		told += r == K_ECANCELED;
		CHECK(job(&b[i], &ib[i], &db[i], COMP, 0, 3, 0xa0 + i) == 0 && db[i].p[3] == 0xa0u + i);
		xkpi_gate_close(b[i].cl);
	}
	printf("queue: of %d other programs %d lost a job and were told\n", OTHERS, told);
	CHECK(told == 0 && cez_stats(cez_host_chip())->queue_resets == 1);
	xkpi_gate_close(a.cl);
}

static void t_endless(void) { hang(0, 0); }
static void t_stubborn(void) { hang(CEZ_SOFT_FAILS, 0); }
static void t_stuck(void) { hang(0, 1); }

/* nothing helps: programs must hear it, and nobody may claim a reset */
static void
t_lost(void)
{
	struct prog a, b, c;
	struct buf ia, ca, ib, db;
	uint64_t seq, seq2;
	const struct buf *use[1] = { &db };
	int r, i;

	cez_break(cez_host_chip(), CEZ_SOFT_FAILS | CEZ_RING_FAILS | CEZ_BLOCK_FAILS);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(endless(&a, &ia, &ca, GFX, 0, &seq) == 0);
	usleep(100000);
	CHECK(submit(&b, &ib, put(ib.p, 0, db.va, 1), GFX, 0, use, 1, &seq2) == 0);
	r = wait_for(&b, GFX, 0, seq2, 40000);
	printf("lost: the other program's job: %d\n", r);
	CHECK(r != ETIME && r != 0);
	CHECK(wait_for(&a, GFX, 0, seq, 3000) != ETIME);
	r = submit(&b, &ib, put(ib.p, 0, db.va, 1), COMP, 0, use, 1, &seq2);
	CHECK(r == K_ENODEV);
	i = xkpi_gate_open(99, 0, &c.cl);
	printf("lost: its next job: %d; a new program: %d\n", r, i);
	CHECK(i != 0);
	CHECK(cez_stats(cez_host_chip())->mode2_resets == 0);
	CHECK(cez_host_software() == 1);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

/* the length of a command buffer is no way into another program's address space, and a crooked address no panic */
static void
t_length(void)
{
	struct prog v, a;
	struct buf iv, dv, ia, da;
	const struct buf *use[1] = { &da };
	uint64_t seq;
	uint32_t n, k;
	int r;

	CHECK(prog_open(&v) == 0 && buf_all(&v, &iv, 4096, GTT, VA(1)) == 0 && buf_all(&v, &dv, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &da, 4096, GTT, VA(2)) == 0);
	CHECK(job(&v, &iv, &dv, GFX, 0, 0, 1) == 0 && job(&a, &ia, &da, GFX, 0, 0, 1) == 0);
	/* both have the same addresses, so the same commands written into the other's buffer do the other's work */
	n = put(ia.p, 0, VA(2) + 4, 0xbad);
	memcpy(iv.p, ia.p, n * 4);
	for (k = 1; k < 16; k++) {
		r = submit(&a, &ia, n | k << 24, GFX, 0, use, 1, &seq);
		CHECK(r == EINVAL);
		if (r == 0)
			wait_for(&a, GFX, 0, seq, 100);
	}
	usleep(100000);
	CHECK(dv.p[1] != 0xbad);
	ia.va += 2;
	CHECK(submit(&a, &ia, n, GFX, 0, use, 1, &seq) == EINVAL);
	ia.va -= 2;
	CHECK(job(&a, &ia, &da, GFX, 0, 0, 7) == 0 && da.p[0] == 7);
	/* a wait for any of more fences than malloc's largest block has room for: refused, not a write to address 0 */
	{
		enum { MANY = 2200000 };
		struct drm_amdgpu_fence *f = calloc(MANY, sizeof(*f));
		union drm_amdgpu_wait_fences w = { .in = { .fences = (uintptr_t)f, .fence_count = MANY, .timeout_ns = ~0ull } };

		CHECK(f != NULL && submit(&a, &ia, put(ia.p, 0, VA(2), 8), GFX, 0, use, 1, &seq) == 0);
		cez_prog_memory(f, f != NULL ? MANY * sizeof(*f) : 0);
		for (k = 0; f != NULL && k < MANY; k++)
			f[k] = (struct drm_amdgpu_fence){ .ctx_id = a.ctx, .ip_type = GFX, .seq_no = seq };
		r = CALL(&a, 0x52, w);
		printf("length: a wait for any of %d fences: %d\n", MANY, r);
		CHECK(r != 0);
		w = (union drm_amdgpu_wait_fences){ .in = { .fences = (uintptr_t)f, .fence_count = 1000, .timeout_ns = ~0ull } };
		CHECK(CALL(&a, 0x52, w) == 0);
		CHECK(wait_for(&a, GFX, 0, seq, 8000) == 0 && da.p[0] == 8);
		cez_prog_memory(NULL, 0);
		free(f);
	}
	xkpi_gate_close(a.cl);
	xkpi_gate_close(v.cl);
}

/* a buffer whose handle is closed (how 1: unmapped first) while work that writes to it waits on the ring. The work doesn't name it in its
 * list: that is the program's fault, but its memory must not go to somebody else before the work is over */
static void
t_closed(void)
{
	struct prog p;
	struct buf ib[2], d, b;
	const struct buf *use[1] = { &d };
	uint64_t seq[2];
	uint32_t n;
	int how, named, i;

	for (how = 0; how < 8 && !bad; how++) {
		unsigned int errors = cez_host_errors();
		int r[2] = { 0, 0 };

		/* a connection for each round: one whose job stopped the ring at the missing memory is out, and rightly. The processor must see what
		 * is written to d below, so that one is not cached for it */
		CHECK(prog_open(&p) == 0 && buf_all(&p, &ib[0], 4096, GTT, VA(1)) == 0 && buf_all(&p, &ib[1], 4096, GTT, VA(3)) == 0 &&
		    buf_new(&p, &d, 4096, GTT, 0) == 0 && buf_cpu(&p, &d) == 0 && buf_gpu_flags(&p, &d, VA(2), AMDGPU_VA_OP_MAP, AMDGPU_VM_MTYPE_UC) == 0);
		named = how >> 2;
		CHECK(buf_new(&p, &b, 65536, GTT, 0) == 0 && buf_gpu(&p, &b, VA(8), AMDGPU_VA_OP_MAP) == 0);
		d.p[0] = 0;
		for (i = 0; i <= (how >> 1 & 1); i++) {		/* 2: a second job, sent after the buffer is gone */
			uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)d.va, (uint32_t)(d.va >> 32), 1, ~0u, 4 };

			if (i == 0)
				memcpy(ib[0].p, w, sizeof(w));
			n = put(ib[i].p, i == 0 ? 7 : 0, VA(8) + 4096 * 3, 0xdead);
			if (named && i == 0)
				use[0] = &b;
			CHECK(submit(&p, &ib[i], n, GFX, 0, use, 1, &seq[i]) == 0);
			use[0] = &d;
			if (i == 0) {
				if (how & 1)
					buf_gpu(&p, &b, b.va, AMDGPU_VA_OP_UNMAP);
				CHECK(buf_close(&p, &b) == 0);
			}
		}
		usleep(200000);
		d.p[0] = 1;
		r[0] = wait_for(&p, GFX, 0, seq[0], 8000);
		if (how & 2)
			r[1] = wait_for(&p, GFX, 0, seq[1], 8000);
		CHECK(r[0] != ETIME && r[1] != ETIME);
		printf("closed: %s, %s%s: %u errors, results %d %d\n", how & 1 ? "unmapped and closed" : "closed", named ? "named" : "not named",
		    how & 2 ? ", a second job after it" : "", cez_host_errors() - errors, r[0], r[1]);
		xkpi_gate_close(p.cl);
	}
}

/* a program that dies with work under way and more in the queue */
static void
t_exit(void)
{
	struct prog a, b;
	struct buf ia[8], ca, ib, db;
	uint64_t seq, t0;
	int i, k;
	unsigned long pages = 0;
	uint64_t none[8], use[8], one[8];

	xkpi_apps_use(none);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	xkpi_apps_use(one);
	CHECK(one[0] + one[2] == none[0] + none[2] + 1 && one[1] + one[3] > none[1] + none[3]);
	for (k = 0; k < 3 && !bad; k++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(20)) == 0);
		for (i = 0; i < 8; i++) {
			CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0);
			CHECK(endless(&a, &ia[i], &ca, i & 1, 0, &seq) == 0);
		}
		usleep(50000);
		t0 = ms();
		xkpi_gate_close(a.cl);
		printf("exit: closing with eight endless jobs took %llu ms\n", (unsigned long long)(ms() - t0));
		CHECK(ms() - t0 < 2000);
		t0 = ms();
		CHECK(job(&b, &ib, &db, GFX, 0, 0, 3) == 0 && job(&b, &ib, &db, COMP, 0, 0, 3) == 0);
		printf("exit: the other program's jobs after %llu ms, %lu pages in use\n", (unsigned long long)(ms() - t0), cez_host_pages());
		CHECK(ms() - t0 < 2000);
		usleep(500000);
		printf("exit: %lu pages half a second later\n", cez_host_pages());
		xkpi_apps_use(use);	/* the totals macOS shows: all of it given back, and its work counted as left behind, not as hung */
		CHECK(memcmp(use, one, 5 * sizeof(*use)) == 0 && use[5] > one[5] + k && use[6] == one[6]);
		if (k == 0)
			pages = cez_host_pages();
	}
	CHECK(cez_host_pages() <= pages + 4);
	xkpi_gate_close(b.cl);
	xkpi_apps_use(use);
	CHECK(memcmp(use, none, 5 * sizeof(*use)) == 0);
}

/* R3: how much one program gets, and that another still gets something. A quarter of the memory is the limit */
static void
t_hog(void)
{
	struct prog a, b;
	struct buf d;
	uint64_t got = 0;
	unsigned long before = cez_host_pages();
	int i, r = 0;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	for (i = 0; i < 4096; i++) {
		if ((r = buf_all(&a, &d, 16 << 20, GTT, 0x100000000ull + ((uint64_t)i << 24))) != 0)
			break;
		got += 16;
	}
	printf("hog: one program got %llu MiB, then %d\n", (unsigned long long)got, r);
	CHECK(got <= cez_host_mem() / 4 && got >= cez_host_mem() / 5);
	CHECK(buf_all(&b, &d, 16 << 20, GTT, VA(1)) == 0);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
	for (i = 0; i < 400 && cez_host_pages() >= before + 1024; i++)
		usleep(100000);
	printf("hog: %ld pages more in use than before\n", (long)(cez_host_pages() - before));
	CHECK(cez_host_pages() < before + 1024);
}

/* the graphics memory is full to the brim, and the driver looks for something to move out while it holds the lock of the very buffers it finds
 * there: it passes those over, as Linux does (lkpi/bsd_lock.c, a try at a lock of one's own), and everybody's work goes on */
static void
t_brim(void)
{
	static const struct { const char *what; uint32_t domain; uint64_t flags; int system; } k[] = {
		{ "a program, graphics memory", VRAM, 0, 0 },
		{ "a program, graphics memory, buffers of one lock", VRAM, AMDGPU_GEM_CREATE_VM_ALWAYS_VALID, 0 },
		{ "the system, the machine's memory", GTT, 0, 1 },
		{ "the system, the machine's memory, buffers of one lock", GTT, AMDGPU_GEM_CREATE_VM_ALWAYS_VALID, 1 },
	};
	int c;

	for (c = 0; c < (int)nitems(k) && !bad; c++) {
		static struct buf d[1024];
		struct prog a, b;
		struct buf bi, bd;
		struct drm_gem_close one;
		int n = 0, m = 0, i, r = 0, all, again;

		CHECK(prog_open(&b) == 0 && buf_all(&b, &bi, 4096, GTT, VA(1)) == 0 && buf_all(&b, &bd, 4096, GTT, VA(2)) == 0);
		next_system = k[c].system;
		CHECK(prog_open(&a) == 0);
		next_system = 0;
		while (n < (int)nitems(d) && (r = buf_new(&a, &d[n], 8 << 20, k[c].domain, k[c].flags)) == 0)
			n++;
		CHECK(n > 8);
		all = n;
		one = (struct drm_gem_close){ .handle = n > 0 ? d[--n].h : 0 };	/* room for page tables */
		CHECK(CALL(&a, 0x09, one) == 0);
		for (i = 0; i < n; i++)
			m += buf_gpu(&a, &d[i], (1ull << 40) + ((uint64_t)i << 30), AMDGPU_VA_OP_MAP) == 0;
		printf("brim: %s: %d buffers of 8 MiB, then %d; %d of them mapped\n", k[c].what, n + 1, r, m);
		CHECK(m > 0 && r == ENOMEM);
		for (i = 0; i < 4; i++)
			CHECK(job(&b, &bi, &bd, i & 1, 0, i, (uint32_t)i + 7) == 0 && bd.p[i] == (uint32_t)i + 7);
		xkpi_gate_close(a.cl);
		xkpi_gate_close(b.cl);
		for (again = 0, i = 0; i < 100 && again < all && !bad; i++) {	/* all of it comes back: the next program gets as much */
			usleep(100000);
			next_system = k[c].system;
			CHECK(prog_open(&a) == 0);
			next_system = 0;
			for (again = 0; again < all && buf_new(&a, &d[again], 8 << 20, k[c].domain, k[c].flags) == 0; again++)
				;
			xkpi_gate_close(a.cl);
		}
		printf("brim: buffers before and after: %d %d\n", all, again);
		CHECK(again == all);
	}
}

/* R4: whatever a program puts into the calls it may make, none may end in a function the kext doesn't have, or in any panic: that would shut
 * the GPU for everybody. Numbers a program could know (handles, sizes, addresses), mixed with nonsense; CEZ_SEED, CEZ_CALLS */
static void
t_fuzz(void)
{
#define C(nr, type) { nr, sizeof(type) }
	static const struct { uint8_t nr; uint16_t size; } cmds[] = {
		C(0x00, struct drm_version), C(0x09, struct drm_gem_close), C(0x0c, struct drm_get_cap), C(0x40, union drm_amdgpu_gem_create),
		C(0x41, union drm_amdgpu_gem_mmap), C(0x42, union drm_amdgpu_ctx), C(0x43, union drm_amdgpu_bo_list), C(0x44, union drm_amdgpu_cs),
		C(0x45, struct drm_amdgpu_info), C(0x46, struct drm_amdgpu_gem_metadata), C(0x47, union drm_amdgpu_gem_wait_idle),
		C(0x48, struct drm_amdgpu_gem_va), C(0x49, union drm_amdgpu_wait_cs), C(0x50, struct drm_amdgpu_gem_op),
		C(0x52, union drm_amdgpu_wait_fences), C(0x53, union drm_amdgpu_vm), C(0x54, union drm_amdgpu_fence_to_handle),
		C(0xbf, struct drm_syncobj_create), C(0xc0, struct drm_syncobj_destroy), C(0xc3, struct drm_syncobj_wait), C(0xc4, struct drm_syncobj_array),
		C(0xc5, struct drm_syncobj_array), C(0xca, struct drm_syncobj_timeline_wait), C(0xcb, struct drm_syncobj_timeline_array),
		C(0xcc, struct drm_syncobj_transfer), C(0xcd, struct drm_syncobj_timeline_array) };
	static uint64_t mem[8192];
	const char *e = getenv("CEZ_SEED");
	uint64_t x = e != NULL ? strtoull(e, NULL, 0) : 1, ok[256] = { 0 };
	int n = getenv("CEZ_CALLS") != NULL ? atoi(getenv("CEZ_CALLS")) : 60000, i, k;
	struct prog p;
	struct buf ib, d;

#define RND(m) ((x = x * 6364136223846793005ull + 1442695040888963407ull) >> 33) % (m)
	CHECK(prog_open(&p) == 0 && buf_all(&p, &ib, 65536, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0);
	cez_prog_memory(mem, sizeof(mem));
	for (i = 0; i < n && !bad; i++) {
		uint32_t a[80] = { 0 };
		int c = (int)(RND(nitems(cmds))), r;

		if (i % 2000 == 0) {		/* a new program now and then: the old one's things go away with it */
			for (k = 0; k < 8192; k++)
				mem[k] = RND(3) ? RND(8) : RND(2) ? (uintptr_t)&mem[RND(8192)] : (uint64_t)(RND(1u << 31)) << (RND(33));
			if (i != 0) {
				xkpi_gate_close(p.cl);
				CHECK(prog_open(&p) == 0 && buf_all(&p, &ib, 65536, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0);
			}
		}
		for (k = 0; k < cmds[c].size / 4; k++)
			switch (RND(9)) {
			case 0: case 1: a[k] = RND(6); break;
			case 2: a[k] = 1u << (RND(32)); break;
			case 3: a[k] = 4096 * (RND(64)); break;
			case 4: a[k] = RND(1u << 31); break;
			case 5: a[k] = ~0u - (RND(3)); break;
			case 6: if (!(k & 1)) { uint64_t q = (uintptr_t)&mem[RND(8192)]; memcpy(&a[k++], &q, 8); } break;
			case 7: if (!(k & 1)) { uint64_t q = VA(1 + RND(3)) + 4096 * (RND(16)); memcpy(&a[k++], &q, 8); } break;
			}
		if (cmds[c].nr == 0x45 && RND(2))	/* INFO: a real question and a real place for the answer */
			a[0] = (uint32_t)(uintptr_t)mem, a[1] = 0, a[2] = RND(4096), a[3] = RND(0x30);
		if (cmds[c].nr == 0x40 && RND(4))
			a[0] = 4096 * (RND(300)), a[1] = 0, a[2] = 4096, a[3] = 0, a[4] = 1u << (RND(7)), a[5] = 0, a[7] = 0;
		r = xkpi_gate_ioctl(p.cl, 0xc0000000u | (uint32_t)cmds[c].size << 16 | 'd' << 8 | cmds[c].nr, a);
		ok[cmds[c].nr] += r == 0;
		if (RND(16) == 0) {
			struct buf b = { .h = RND(8), .size = 4096 * (1 + RND(16)) };

			if (buf_cpu(&p, &b) == 0) {
				b.p[0] = 1;
				xkpi_gate_munmap(p.cl, (uintptr_t)b.p);
			}
		}
		(void)xkpi_gate_munmap(p.cl, RND(1u << 31));
	}
	xkpi_gate_close(p.cl);
	printf("fuzz: seed %s, %d calls; done, by command:", e != NULL ? e : "1", i);
	for (k = 0; k < (int)nitems(cmds); k++)
		printf(" %02x:%llu", cmds[k].nr, (unsigned long long)ok[cmds[k].nr]);
	printf("\n");
}

/* the same with calls that are right but for a word or two, so that they get far: work with chunks of every kind, mappings, sync objects */
static uint64_t rx;
#define R(m) ((uint32_t)((rx = rx * 6364136223846793005ull + 1442695040888963407ull) >> 33) % (m))

static void
spoil(void *p, size_t len, uint32_t one_in)
{
	uint32_t *d = p, v, k = R((uint32_t)len / 4);

	if (R(one_in) != 0)
		return;
	switch (R(6)) {
	case 0: v = R(8); break;
	case 1: v = 1u << R(32); break;
	case 2: v = ~0u - R(3); break;
	case 3: v = d[k] + 1; break;
	case 4: v = d[k] ^ 1u << R(32); break;
	default: v = R(1u << 31);
	}
	d[k] = v;
}

static void
t_work(void)
{
	const char *e = getenv("CEZ_SEED");
	int n = getenv("CEZ_CALLS") != NULL ? atoi(getenv("CEZ_CALLS")) : 20000, i, k, r, open = 0;
	static uint64_t chunk_mem[4096];
	uint64_t done[12] = { 0 }, seq = 0, outs = 0;
	struct prog p = { 0 };
	struct buf ib, d, more[4] = { 0 };
	uint32_t sync[4] = { 0 };

	rx = e != NULL ? strtoull(e, NULL, 0) : 1;
	cez_prog_memory(chunk_mem, sizeof(chunk_mem));
	for (i = 0; i < n && !bad; i++) {
		if (!open || R(400) == 0) {
			if (open)
				xkpi_gate_close(p.cl);
			r = prog_open(&p) == 0 && buf_all(&p, &ib, 65536, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0;
			CHECK(r);
			if (!r)
				return;
			for (k = 0; k < 4; k++) {
				struct drm_syncobj_create c = { 0 };

				CALL(&p, 0xbf, c);
				sync[k] = c.handle;
			}
			seq = 0;
			open = 1;
			memset(more, 0, sizeof(more));
		}
		if (R(6) == 0) {	/* a buffer comes or goes, whatever work still uses it */
			struct buf *b = &more[r = (int)R(4)];

			if (b->h != 0) {
				if (R(2))
					buf_gpu(&p, b, b->va, AMDGPU_VA_OP_UNMAP);
				buf_close(&p, b);
				b->h = 0;
			} else if (buf_new(&p, b, 4096u << R(6), R(2) ? GTT : VRAM, 0) == 0)
				buf_gpu(&p, b, VA(8 + r), AMDGPU_VA_OP_MAP);
		}
		switch (k = (int)R(12)) {
		case 0: case 1: case 2: {	/* work */
			struct {
				uint64_t at[6];
				struct drm_amdgpu_cs_chunk h[6];
				struct drm_amdgpu_cs_chunk_ib ib;
				struct drm_amdgpu_bo_list_in l;
				struct drm_amdgpu_bo_list_entry e[2];
				struct drm_amdgpu_cs_chunk_dep dep;
				struct drm_amdgpu_cs_chunk_sem sem[2];
				struct drm_amdgpu_cs_chunk_syncobj tl;
				struct drm_amdgpu_cs_chunk_fence uf;
			} *m = (void *)chunk_mem;
			union drm_amdgpu_cs cs = { .in = { .ctx_id = p.ctx, .chunks = (uintptr_t)m->at } };
			int c = 0;
			uint32_t dw = 0;

			memset(m, 0, sizeof(*m));
			for (r = (int)R(6); r >= 0; r--)
				dw = R(4) == 0 ? put(ib.p, dw, VA(8 + R(4)) + 4 * R(1024), 1) : R(3) ? put(ib.p, dw, d.va + 4 * R(16384), R(1000)) : copy(ib.p, dw, d.va + 4 * R(16384), d.va + 4 * R(16384));
			if (R(4) == 0)
				spoil(ib.p, dw * 4, 1);
			m->ib = (struct drm_amdgpu_cs_chunk_ib){ .va_start = ib.va, .ib_bytes = dw * 4, .ip_type = R(2), .ring = R(4) };
			m->l = (struct drm_amdgpu_bo_list_in){ ~0u, ~0u, 2, sizeof(m->e[0]), (uintptr_t)m->e };
			m->e[0].bo_handle = ib.h, m->e[1].bo_handle = d.h;
			m->dep = (struct drm_amdgpu_cs_chunk_dep){ .ip_type = R(2), .ring = R(4), .ctx_id = p.ctx, .handle = seq };
			m->sem[0].handle = sync[R(4)], m->sem[1].handle = sync[R(4)];
			m->tl = (struct drm_amdgpu_cs_chunk_syncobj){ .handle = sync[R(4)], .flags = R(2) ? DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT : 0, .point = R(5) };
			m->uf = (struct drm_amdgpu_cs_chunk_fence){ .handle = d.h, .offset = 8 * R(512) };
#define ADD(what, id) (m->h[c] = (struct drm_amdgpu_cs_chunk){ id, sizeof(what) / 4, (uintptr_t)&(what) }, m->at[c] = (uintptr_t)&m->h[c], c++)
			ADD(m->ib, AMDGPU_CHUNK_ID_IB);
			ADD(m->l, AMDGPU_CHUNK_ID_BO_HANDLES);
			if (R(3) == 0)
				ADD(m->dep, R(2) ? AMDGPU_CHUNK_ID_DEPENDENCIES : AMDGPU_CHUNK_ID_SCHEDULED_DEPENDENCIES);
			if (R(3) == 0)
				ADD(m->sem, R(2) ? AMDGPU_CHUNK_ID_SYNCOBJ_IN : AMDGPU_CHUNK_ID_SYNCOBJ_OUT);
			if (R(3) == 0)
				ADD(m->tl, R(2) ? AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_WAIT : AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_SIGNAL);
			if (R(4) == 0)
				ADD(m->uf, AMDGPU_CHUNK_ID_FENCE);
			cs.in.num_chunks = (uint32_t)c;
			spoil(m, sizeof(*m), 3);
			spoil(&cs, sizeof(cs), 12);
			r = CALL(&p, 0x44, cs);
			if (r == 0)
				seq = cs.out.handle;
			else if (r == K_ECANCELED) {	/* its nonsense stopped the processor: a new program */
				outs++;
				xkpi_gate_close(p.cl);
				open = 0;
			}
			break;
		}
		case 3: {
			union drm_amdgpu_wait_cs w = { .in = { .handle = seq, .timeout = 0, .ip_type = R(2), .ring = R(4), .ctx_id = p.ctx } };

			spoil(&w, sizeof(w), 3);
			r = CALL(&p, 0x49, w);
			break;
		}
		case 4: case 5: {
			struct drm_amdgpu_gem_va v = { .handle = R(4) ? d.h : 0, .operation = 1 + R(4), .va_address = VA(3) + 4096 * R(64), .map_size = 4096 * R(17),
			    .offset_in_bo = 4096 * R(17), .flags = R(4) ? 0xe : 1u << R(12) };

			spoil(&v, sizeof(v), 4);
			r = CALL(&p, 0x48, v);
			break;
		}
		case 6: {
			union drm_amdgpu_fence_to_handle f = { .in = { .fence = { .ctx_id = p.ctx, .ip_type = R(2), .ring = R(4), .seq_no = seq } } };

			spoil(&f, sizeof(f), 4);
			r = CALL(&p, 0x54, f);
			break;
		}
		case 7: {
			struct drm_syncobj_transfer t = { .src_handle = sync[R(4)], .dst_handle = sync[R(4)], .src_point = R(4), .dst_point = R(6) };

			spoil(&t, sizeof(t), 4);
			r = CALL(&p, 0xcc, t);
			break;
		}
		case 8: case 9: {
			struct drm_syncobj_timeline_array t = { .handles = (uintptr_t)&chunk_mem[2048], .points = (uintptr_t)&chunk_mem[2060], .count_handles = 1 + R(4) };

			memcpy(&chunk_mem[2048], sync, sizeof(sync));
			chunk_mem[2060] = chunk_mem[2061] = R(9);
			spoil(&t, sizeof(t), 4);
			r = k == 8 ? CALL(&p, 0xcb, t) : CALL(&p, 0xcd, t);
			break;
		}
		case 10: {
			struct drm_syncobj_timeline_wait t = { .handles = (uintptr_t)&chunk_mem[2048], .points = (uintptr_t)&chunk_mem[2060], .timeout_nsec = 1,
			    .count_handles = 1 + R(4), .flags = R(16) };

			memcpy(&chunk_mem[2048], sync, sizeof(sync));
			spoil(&t, sizeof(t), 4);
			r = CALL(&p, 0xca, t);
			break;
		}
		default: {
			union drm_amdgpu_wait_fences w = { .in = { .fences = (uintptr_t)&chunk_mem[3000], .fence_count = 1 + R(3), .wait_all = R(2), .timeout_ns = 1 } };
			struct drm_amdgpu_fence *f = (void *)&chunk_mem[3000];

			for (r = 0; r < 3; r++)
				f[r] = (struct drm_amdgpu_fence){ .ctx_id = p.ctx, .ip_type = R(2), .ring = R(4), .seq_no = seq > 2 ? seq - R(3) : seq };
			spoil(f, 3 * sizeof(*f), 4);
			spoil(&w, sizeof(w), 4);
			r = CALL(&p, 0x52, w);
			break;
		}
		}
		done[k < 3 ? 0 : k] += r == 0;
	}
	if (open)
		xkpi_gate_close(p.cl);
	printf("fuzz: seed %s, %d calls, %llu programs out; done: work %llu wait %llu map %llu %llu fence %llu transfer %llu query %llu signal %llu "
	    "timeline wait %llu wait fences %llu\n", e != NULL ? e : "1", i, (unsigned long long)outs, (unsigned long long)done[0], (unsigned long long)done[3],
	    (unsigned long long)done[4], (unsigned long long)done[5], (unsigned long long)done[6], (unsigned long long)done[7], (unsigned long long)done[8],
	    (unsigned long long)done[9], (unsigned long long)done[10], (unsigned long long)done[11]);
}

/* ---- the PC's sleep (xkpi_sleep.c) ---- */

struct busy { struct prog p; struct buf ib[8], d; int ip, ring, fails; volatile int stop; volatile uint32_t done; pthread_t t; };

/* eight jobs behind each other, again and again: some are always in the queue only */
static void *
busy_thread(void *arg)
{
	struct busy *b = arg;
	const struct buf *use[1] = { &b->d };
	uint64_t seq[8];
	uint32_t i, k;
	int r;

	for (k = 1; !b->stop; k++) {
		for (i = 0; i < 8; i++)
			if ((r = submit(&b->p, &b->ib[i], put(b->ib[i].p, 0, b->d.va + 4 * i, k), b->ip, b->ring, use, 1, &seq[i])) != 0 && b->fails++ == 0)
				printf("busy: submit %u of round %u: %d\n", i, k, r);
		for (i = 0; i < 8; i++)
			if (((r = wait_for(&b->p, b->ip, b->ring, seq[i], 20000)) != 0 || b->d.p[i] != k) && b->fails++ == 0)
				printf("busy: wait %u of round %u: %d, %#x in memory\n", i, k, r, b->d.p[i]);
		b->done += 8;
		if (b->fails != 0)
			break;
	}
	return (NULL);
}

static void
busy_start(struct busy *b, int ip, int ring)
{
	static int n;
	pthread_attr_t attr;
	void *at;
	int i;

	memset(b, 0, sizeof(*b));
	b->ip = ip, b->ring = ring;
	CHECK(prog_open(&b->p) == 0 && buf_all(&b->p, &b->d, 4096, GTT, VA(20)) == 0);
	for (i = 0; i < 8; i++)
		CHECK(buf_all(&b->p, &b->ib[i], 4096, GTT, VA(1 + i)) == 0);
	/* a stack where the kernel side looks for a program's (across() in cez_host.c) */
	pthread_attr_init(&attr);
#ifndef __APPLE__
	do		/* the host's own memory may lie in the first ones */
		at = mmap((void *)(0x7ff000000000ull + (uint64_t)n++ * 0x40000000), 0x100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	while (at == MAP_FAILED && n < 48);
	CHECK(at != MAP_FAILED);
	pthread_attr_setstack(&attr, at, 0x100000);
#endif
	pthread_create(&b->t, &attr, busy_thread, b);
}

/* three programs at work for CEZ_SECONDS; macOS sleeps and wakes meanwhile (nap) */
static void
t_busy(void)
{
	static struct busy b[3];
	const char *e = getenv("CEZ_SECONDS");
	int i, s;

	for (i = 0; i < 3; i++)
		busy_start(&b[i], i == 0 ? GFX : COMP, i == 0 ? 0 : i);
	for (s = e != NULL ? atoi(e) : 3; s > 0 && !bad; s--) {
		sleep(1);
		printf("busy: %ld: %u %u %u jobs, %d failures\n", (long)time(NULL), b[0].done, b[1].done, b[2].done, b[0].fails + b[1].fails + b[2].fails);
		fflush(stdout);
	}
	for (i = 0; i < 3; i++) {
		b[i].stop = 1;
		pthread_join(b[i].t, NULL);
		CHECK(b[i].fails == 0 && b[i].done != 0);
		xkpi_gate_close(b[i].p.cl);
	}
}

#ifndef __APPLE__
enum { SL_KEPT, SL_LOST, SL_GONE, SL_DEAF, SL_NO_IRQ, SL_SMU, SL_PSP, SL_STUCK, SL_NO_POST };
static const unsigned int sl_break[] = { 0, 0, CEZ_GONE, CEZ_DEAF, CEZ_NO_IRQ, CEZ_SMU_DEAD, CEZ_PSP_DEAD, CEZ_PSP_STUCK, CEZ_NO_POST };
static int s3;		/* the driver takes the chip down for it (radeonsleep=3) */

static int nothing(void *p) { return (0); }

/* the PC sleeps for so long, and this is what became of the chip. CEZ_NOSLEEP=1: the driver isn't told, as before xkpi_sleep.c */
static int
pc_sleep(int what, unsigned int len)
{
	int told = getenv("CEZ_NOSLEEP") == NULL, r = told ? xkpi_pc_sleeps(s3) : 0, w;
	uint64_t t0;

	if (told)
		CHECK(xkpi_awake_call(nothing, NULL, 0) == ENXIO);	/* the desktop's frames don't wait */
	cez_host_lock();
	cez_break(cez_host_chip(), sl_break[what]);
	if (what == SL_LOST || (s3 && what != SL_KEPT))
		cez_power_lost(cez_host_chip());
	cez_host_unlock();
	usleep(len * 1000);
	t0 = ms();
	w = told ? xkpi_wake() : 0;
	printf("sleep: down %d, up %d after %llu ms\n", r, w, (unsigned long long)(ms() - t0));
	CHECK(ms() - t0 < 10000);
	return (r != 0 ? r : w);
}

static void
t_sleep(void)
{
	struct prog p;
	struct buf ib, d;
	int i;

	CHECK(prog_open(&p) == 0 && buf_all(&p, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, VRAM, VA(2)) == 0);
	for (i = 0; i < 5 && !bad; i++) {
		CHECK(job(&p, &ib, &d, GFX, 0, i, 0x10 + i) == 0 && job(&p, &ib, &d, COMP, i & 3, 20 + i, 0x20 + i) == 0);
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
		CHECK(d.p[i] == 0x10u + i && d.p[20 + i] == 0x20u + i);
	}
	CHECK(job(&p, &ib, &d, GFX, 0, 40, 0x77) == 0 && d.p[40] == 0x77 && !xkpi_gpu_is_lost());
	xkpi_gate_close(p.cl);
}

/* twelve sleeps with three programs at work */
static void
t_sleepbusy(void)
{
	static struct busy b[3];
	uint32_t before[3];
	int i, k;

	for (i = 0; i < 3; i++)
		busy_start(&b[i], i == 0 ? GFX : COMP, i == 0 ? 0 : i);
	for (k = 0; k < 12 && !bad; k++) {
		usleep(37000 + 1300 * k);
		for (i = 0; i < 3; i++)
			before[i] = b[i].done;
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 60) == 0);
		usleep(200000);
		for (i = 0; i < 3; i++)
			CHECK(b[i].done > before[i]);
	}
	for (i = 0; i < 3; i++) {
		b[i].stop = 1;
		pthread_join(b[i].t, NULL);
		printf("sleepbusy: program %d: %u jobs, %d failures\n", i, b[i].done, b[i].fails);
		CHECK(b[i].fails == 0);
		xkpi_gate_close(b[i].p.cl);
	}
	CHECK(!xkpi_gpu_is_lost());
}

/* a job without end is on the chip: its program loses its connection as ever, the other goes on after waking */
static void
t_sleephung(void)
{
	static struct busy b;
	struct prog a;
	struct buf ia, ca;
	uint64_t seq, t0;

	busy_start(&b, COMP, 1);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
	CHECK(endless(&a, &ia, &ca, GFX, 0, &seq) == 0);
	usleep(50000);
	t0 = ms();
	CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
	printf("sleephung: %llu ms in all\n", (unsigned long long)(ms() - t0));
	CHECK(wait_for(&a, GFX, 0, seq, 3000) != ETIME);
	usleep(100000);
	b.stop = 1;
	pthread_join(b.t, NULL);
	CHECK(b.fails == 0 && b.done != 0 && !xkpi_gpu_is_lost());
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.p.cl);
}

/* the chip is not what it was: programs are told, nobody waits for ever, software draws */
static void
broken(int what)
{
	static struct busy b;
	struct prog c;
	uint64_t t0;

	busy_start(&b, GFX, 0);
	usleep(100000);
	CHECK(pc_sleep(what, 50) != 0);
	t0 = ms();
	pthread_join(b.t, NULL);
	printf("broken: the program came back after %llu ms, %d failures\n", (unsigned long long)(ms() - t0), b.fails);
	CHECK(b.fails != 0 && ms() - t0 < 5000 && xkpi_gpu_is_lost() && cez_host_software() == 1);
	CHECK(xkpi_gate_open(99, 0, &c.cl) != 0);
	t0 = ms();
	xkpi_gate_close(b.p.cl);
	printf("broken: closed after %llu ms\n", (unsigned long long)(ms() - t0));
	CHECK(ms() - t0 < 5000);
	CHECK(pc_sleep(SL_KEPT, 10) == 0);	/* the PC still sleeps and wakes */
}
static void t_sleeplost(void) { broken(SL_LOST); }
static void t_sleepgone(void) { broken(SL_GONE); }
static void t_sleepdeaf(void) { broken(SL_DEAF); }
static void t_sleepnoirq(void) { broken(SL_NO_IRQ); }
/* S3: the driver takes the chip down, its power goes, and it is started again from its firmware */
static void t_offsleep(void) { s3 = 1; t_sleep(); }
static void t_offbusy(void) { s3 = 1; t_sleepbusy(); }
static void t_offhung(void) { s3 = 1; t_sleephung(); }
static void t_offkept(void) { s3 = 1; broken(SL_KEPT); }	/* the sleep was called off: it would need a reset of the whole GPU */
static void t_offgone(void) { s3 = 1; broken(SL_GONE); }
static void t_offdeaf(void) { s3 = 1; broken(SL_DEAF); }
static void t_offnoirq(void) { s3 = 1; broken(SL_NO_IRQ); }
static void t_offsmu(void) { s3 = 1; broken(SL_SMU); }
static void t_offpsp(void) { s3 = 1; broken(SL_PSP); }
static void t_offstuck(void) { s3 = 1; broken(SL_STUCK); }
static void t_offnopost(void) { s3 = 1; broken(SL_NO_POST); }

/* The desktop's frames: its surfaces stay in the page table through the sleep, and the copy engine takes them to the panel's screens after it */
int xkpi_desk_state(uint64_t *off, uint64_t *room);
int xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out);
void xkpi_present_unbind(void *cookie);
int xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to);
void *xb_pages_alloc(size_t size, int contig, uint64_t max_phys, void **handle);
void xb_pages_free(void *handle);
uint64_t xb_vtophys(const void *va);

enum { FR_W = 1920, FR_H = 1080, FR_WORDS = FR_W * FR_H, FR_PAGES = FR_WORDS / 1024 };	/* cez_host.c's panel */
struct frame { uint32_t *p; void *mem, *bound; };

static void
frame_make(struct frame *f)
{
	static uint64_t phys[FR_PAGES];
	int i;

	f->p = xb_pages_alloc(FR_PAGES * 4096, 0, ~0ull, &f->mem);
	CHECK(f->p != NULL);
	for (i = 0; i < FR_PAGES; i++)
		phys[i] = xb_vtophys(f->p + i * 1024);
	CHECK(xkpi_present_bind(phys, FR_PAGES, &f->bound) == 0);
}

static void
frame_show(struct frame *f, uint32_t seed, int screen)
{
	const uint32_t *panel;
	uint64_t off, room;
	int i;

	CHECK(xkpi_desk_state(&off, &room) & 1);
	panel = (const uint32_t *)(uintptr_t)(cez_host_vram() + off + screen * room);
	for (i = 0; i < FR_WORDS; i++)
		f->p[i] = seed * 0x01000193u + i;
	CHECK(xkpi_present_copy(f->bound, 0, FR_W * 4, FR_W, FR_H, off + screen * room) == 0);
	CHECK(memcmp(panel, f->p, FR_WORDS * 4) == 0);
}

static void
t_sleepdesk(void)
{
	static struct frame f[4];
	int i, k;

	for (i = 0; i < 3; i++)
		frame_make(&f[i]);
	for (k = 0; k < 4 && !bad; k++) {
		for (i = 0; i < 3; i++)
			frame_show(&f[i], 10 * k + i, i);
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
		for (i = 0; i < 3 && !bad; i++)
			frame_show(&f[i], 10 * k + i + 5, (i + 1) % 3);
		frame_make(&f[3]);		/* a new surface, and one that goes, after waking */
		frame_show(&f[3], 99 + k, 0);
		xkpi_present_unbind(f[k % 3].bound);
		xb_pages_free(f[k % 3].mem);
		f[k % 3] = f[3];
	}
	for (i = 0; i < 3; i++) {
		xkpi_present_unbind(f[i].bound);
		xb_pages_free(f[i].mem);
	}
	CHECK(!xkpi_gpu_is_lost());
}
static void t_offdesk(void) { s3 = 1; t_sleepdesk(); }

static void *close_thread(void *p) { xkpi_gate_close(((struct prog *)p)->cl); return (NULL); }
static void *open_thread(void *p) { return ((void *)(uintptr_t)prog_open(p)); }

/* programs that begin and end while the PC sleeps wait until it wakes */
static void
t_sleepdoor(void)
{
	struct prog a, b;
	struct buf ib, d;
	pthread_t ta, tb;
	void *r;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&a, &d, 4096, GTT, VA(2)) == 0);
	CHECK(job(&a, &ib, &d, GFX, 0, 0, 1) == 0);
	CHECK(xkpi_pc_sleeps(0) == 0);
	pthread_create(&ta, NULL, close_thread, &a);
	pthread_create(&tb, NULL, open_thread, &b);
	usleep(100000);
	CHECK(pthread_tryjoin_np(ta, NULL) == EBUSY && pthread_tryjoin_np(tb, NULL) == EBUSY);
	CHECK(xkpi_wake() == 0);
	pthread_join(ta, NULL);
	pthread_join(tb, &r);
	CHECK(r == NULL && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &d, 4096, GTT, VA(2)) == 0 && job(&b, &ib, &d, GFX, 0, 0, 5) == 0 && d.p[0] == 5);
	xkpi_gate_close(b.cl);
}

#endif

static const struct { const char *name; void (*fn)(void); } tests[] = {
	{ "busy", t_busy },
	{ "prog", t_prog },
	{ "compute", t_compute },
	{ "register", t_register },
	{ "reggfx", t_reggfx },
	{ "regcomp", t_regcomp },
	{ "straygfx", t_straygfx },
	{ "straycomp", t_straycomp },
	{ "again", t_again },
	{ "stray", t_stray },
	{ "spaces", t_spaces },
	{ "alias", t_alias },
	{ "endless", t_endless },
	{ "stubborn", t_stubborn },
	{ "stuck", t_stuck },
	{ "queue", t_queue },
	{ "double", t_double },
	{ "lost", t_lost },
	{ "length", t_length },
	{ "closed", t_closed },
	{ "exit", t_exit },
	{ "hog", t_hog },
	{ "brim", t_brim },
	{ "fuzz", t_fuzz },
	{ "work", t_work },
#ifndef __APPLE__
	{ "sleep", t_sleep },
	{ "sleepbusy", t_sleepbusy },
	{ "sleepdesk", t_sleepdesk },
	{ "offdesk", t_offdesk },
	{ "offsleep", t_offsleep },
	{ "offbusy", t_offbusy },
	{ "offhung", t_offhung },
	{ "offkept", t_offkept },
	{ "offgone", t_offgone },
	{ "offdeaf", t_offdeaf },
	{ "offnoirq", t_offnoirq },
	{ "offsmu", t_offsmu },
	{ "offpsp", t_offpsp },
	{ "offstuck", t_offstuck },
	{ "offnopost", t_offnopost },
	{ "sleephung", t_sleephung },
	{ "sleepdoor", t_sleepdoor },
	{ "sleeplost", t_sleeplost },
	{ "sleepgone", t_sleepgone },
	{ "sleepdeaf", t_sleepdeaf },
	{ "sleepnoirq", t_sleepnoirq },
#endif
};

int
cez_test(const char *name)
{
	unsigned int i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
		if (strcmp(tests[i].name, name) == 0) {
			tests[i].fn();
			return (bad);
		}
	printf("no test %s\n", name);
	return (1);
}
