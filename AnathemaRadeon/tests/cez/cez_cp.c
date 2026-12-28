/* SPDX-License-Identifier: MIT */
/* The pretend Cezanne's command processors: the graphics ring, the compute queues with the kernel's own queue (KIQ), and the copy engine.
 * Packets as gfx_v9_0.c, sdma_v4_0.c, soc15d.h and vega10_sdma_pkt_open.h describe them. Shaders are not run: a dispatch looks at
 * the first instruction; s_branch to itself is an endless one, everything else counts as done. */
#include "cez_int.h"

enum { POISON = 0xdeadf00d };	/* a ring entry that was read: met again, the write pointer moved before the entry was written */

static uint64_t u64(uint32_t lo, uint32_t hi) { return (lo | (uint64_t)(hi & 0xffff) << 32); }

struct ring *
cez_ring_of(struct cez *c, int me, int pipe, int q)
{
	int i;

	for (i = 1; i < NRING - 1; i++)
		if (c->ring[i].name != NULL && c->ring[i].me == me && c->ring[i].pipe == pipe && c->ring[i].q == q)
			return (&c->ring[i]);
	return (NULL);
}

const struct ring *
cez_vmid_busy(struct cez *c, int vmid)
{
	int i;

	for (i = 0; i < NRING; i++)
		if (c->ring[i].on && c->ring[i].depth > 0 && c->ring[i].ib[0].vmid == vmid)
			return (&c->ring[i]);
	return (NULL);
}

static uint32_t *hqd(struct ring *r, uint32_t reg) { return (&r->hq->hqd[reg - HQD_FIRST]); }

static void
stop(struct ring *r)
{
	r->on = r->depth = r->hung = r->waiting = r->dropping = 0;
	r->skip = 0;
}

void
cez_queue_map(struct cez *c, int me, int pipe, int q, int on)
{
	struct ring *r = cez_ring_of(c, me, pipe, q);
	int i;

	if (r == NULL)
		for (i = 1; i < NRING - 1 && r == NULL; i++)
			if (c->ring[i].name == NULL)
				r = &c->ring[i];
	if (r == NULL) {
		cez_err(c, "more compute queues than the model has");
		return;
	}
	if (!on) {
		stop(r);
		return;
	}
	memset(r, 0, sizeof(*r));
	r->name = me == 2 ? "kernel queue" : "compute";
	r->type = R_COMPUTE;
	r->hub = HUB_GFX;
	r->me = me, r->pipe = pipe, r->q = q;
	r->hq = &c->hq[me][pipe][q];
	r->base = ((uint64_t)*hqd(r, GC_CP_HQD_PQ_BASE_HI) << 32 | *hqd(r, GC_CP_HQD_PQ_BASE)) << 8;
	r->size = 2u << (*hqd(r, GC_CP_HQD_PQ_CONTROL) & 63);
	r->rptr_va = u64(*hqd(r, GC_CP_HQD_PQ_RPTR_REPORT_ADDR), *hqd(r, GC_CP_HQD_PQ_RPTR_REPORT_ADDR_HI));
	r->rptr = *hqd(r, GC_CP_HQD_PQ_RPTR);
	r->wptr = *hqd(r, GC_CP_HQD_PQ_WPTR_LO) | (uint64_t)*hqd(r, GC_CP_HQD_PQ_WPTR_HI) << 32;
	r->db = (*hqd(r, GC_CP_HQD_PQ_DOORBELL_CONTROL) >> 2 & 0x3ffffff) * 4;
	if (!(*hqd(r, GC_CP_HQD_PQ_DOORBELL_CONTROL) & 1u << 30))
		cez_err(c, "queue %d.%d.%d is started without its doorbell", me, pipe, q);
	if (!c->fw[4])
		cez_err(c, "queue %d.%d.%d is started without the MEC firmware", me, pipe, q);
	r->on = 1;
}

/* RESET: the queue and its waves are gone. 0 when it worked */
int
cez_queue_reset(struct cez *c, int me, int pipe, int q)
{
	struct ring *r = cez_ring_of(c, me, pipe, q);

	if (r == NULL || !r->on) {
		c->hq[me][pipe][q].hqd[GC_CP_HQD_ACTIVE - HQD_FIRST] = 0;
		return (0);
	}
	if ((c->how & CEZ_RING_FAILS) && r->hung)
		return (-1);
	c->st.queue_resets++;
	*hqd(r, GC_CP_HQD_ACTIVE) = 0;
	stop(r);
	return (0);
}

void
cez_kill_vmid(struct cez *c, int vmid)
{
	int i;

	for (i = 0; i < NRING; i++)
		if (c->ring[i].hung == 1 && c->ring[i].type != R_SDMA && (vmid < 0 || c->ring[i].hung_vmid == vmid)) {
			c->ring[i].hung = 0;
			c->st.waves_killed++;
			c->op.kick(c->ctx);
		}
}

/* CP_VMID_RESET: what the graphics ring runs for these VMIDs is dropped (gfx_v9_0_reset_kgq), and so is everything behind it, whoever it
 * belongs to: on a real 5900HS (2026-12-27) the next program's job was passed over, its fence too, and only the driver's own fence with
 * EXECUTE was written. What exactly ends that is not known; here it is that fence. */
void
cez_vmid_reset(struct cez *c, uint32_t mask)
{
	struct ring *r = &c->ring[0];

	if (mask == 0)
		return;
	if (r->depth > 0 && (mask >> r->ib[0].vmid & 1)) {
		if (((c->how & CEZ_RING_FAILS) && r->hung) || r->hung == 3)
			return;		/* the request stands, even after a reset of the block */
		r->depth = r->hung = r->waiting = 0;
		r->dropping = 1;
		c->st.queue_resets++;
		c->op.kick(c->ctx);
	}
	c->r[GC_CP_VMID_RESET] = 0;
}

/* GRBM_SOFT_RESET, bit 0 the command processors, bit 16 the shader units and the rest of the block. Both processors have to be halted before.
 * Afterwards nothing runs until the driver has written the rings, the queues and the interrupts anew, but the queues' places stay taken. The firmware stays (deduced from
 * gfx_v8_0_post_soft_reset, which loads none; not seen on a chip). */
void
cez_grbm_reset(struct cez *c, uint32_t bits)
{
	uint32_t reg;
	int i;

	if ((c->r[GC_CP_ME_CNTL] & (1 << 24 | 1 << 26 | 1 << 28)) != (1 << 24 | 1 << 26 | 1 << 28) ||
	    (c->r[GC_CP_MEC_CNTL] & (5u << 28)) != 5u << 28)
		cez_err(c, "GRBM_SOFT_RESET while a command processor runs");
	if (c->how & CEZ_BLOCK_FAILS) {
		c->waves_left = 1;
		return;
	}
	if (bits & 1 << 16)
		c->waves_left = 0;
	for (i = 0; i < NRING - 1; i++) {
		if (c->ring[i].hung == 1 && !(bits & 1 << 16))
			c->waves_left = 1;
		if (bits & 1)
			stop(&c->ring[i]);
	}
	if (!(bits & 1))
		return;
	/* the queues' registers stay as they are, ACTIVE as well (real Cezanne, 2026-12-27): MAP_QUEUES below */
	for (reg = GC_CP_RB0_BASE; reg <= GC_CP_RB0_CNTL + 0x20; reg++)
		c->r[reg] = 0;
	c->r[GC_CP_RB0_BASE_HI] = c->r[GC_CP_RB_DOORBELL_CONTROL] = c->r[GC_CP_INT_CNTL_RING0] = 0;
	for (i = 0; i < 4; i++)
		c->r[GC_CP_ME1_PIPE0_INT_CNTL + i] = 0;
	memset(c->sh_mem, 0, sizeof(c->sh_mem));
	c->st.gfx_resets++;
}

void
cez_gfx_setup(struct cez *c)
{
	struct ring *r = &c->ring[0];
	uint32_t cntl = c->r[GC_CP_RB0_CNTL], db = c->r[GC_CP_RB_DOORBELL_CONTROL];
	int run = !(c->r[GC_CP_ME_CNTL] & (1 << 24 | 1 << 26 | 1 << 28));

	r->name = "graphics";
	r->type = R_GFX;
	r->hub = HUB_GFX;
	r->base = ((uint64_t)c->r[GC_CP_RB0_BASE_HI] << 32 | c->r[GC_CP_RB0_BASE]) << 8;
	r->size = 2u << (cntl & 63);
	r->rptr_va = u64(c->r[GC_CP_RB0_RPTR_ADDR], c->r[GC_CP_RB0_RPTR_ADDR_HI]);
	r->db = db & 1u << 30 ? (db >> 2 & 0x3ffffff) * 4 : ~0u;
	if (run && !r->on) {
		if (!c->fw[1] || !c->fw[2] || !c->fw[3] || !c->fw[8])
			cez_err(c, "the graphics ring is started without its firmware (ME, PFP, CE, RLC)");
		r->rptr = r->wptr = c->r[GC_CP_RB0_WPTR] | (uint64_t)c->r[GC_CP_RB0_WPTR_HI] << 32;
		r->on = 1;
	} else if (!run)
		stop(r);
}

void
cez_sdma_setup(struct cez *c)
{
	struct ring *r = &c->ring[NRING - 1];
	uint32_t cntl = c->r[SDMA0_SDMA0_GFX_RB_CNTL];
	int run = (cntl & 1) && !(c->r[SDMA0_SDMA0_F32_CNTL] & 1);

	r->name = "copy";
	r->type = R_SDMA;
	r->hub = HUB_MM;
	r->base = ((uint64_t)c->r[SDMA0_SDMA0_GFX_RB_BASE_HI] << 32 | c->r[SDMA0_SDMA0_GFX_RB_BASE]) << 8;
	r->size = 1u << (cntl >> 1 & 63);
	r->rptr_va = c->r[SDMA0_SDMA0_GFX_RB_RPTR_ADDR_LO] | (uint64_t)c->r[SDMA0_SDMA0_GFX_RB_RPTR_ADDR_HI] << 32;
	r->db = c->r[SDMA0_SDMA0_GFX_DOORBELL] & 1u << 28 ? (c->r[SDMA0_SDMA0_GFX_DOORBELL_OFFSET] >> 2 & 0x3ffffff) * 4 : ~0u;
	if (run && !r->on) {
		if (!c->fw[9])
			cez_err(c, "the copy engine is started without its firmware");
		r->rptr = r->wptr = 0;
		r->on = 1;
	} else if (!run)
		stop(r);
}

void
cez_ring_doorbell(struct cez *c, uint32_t off, uint64_t v)
{
	int i;

	for (i = 0; i < NRING; i++) {
		struct ring *r = &c->ring[i];

		if (r->name == NULL || r->db != off)
			continue;
		if (!r->on) {
			if (v != 0)
				cez_err(c, "doorbell of the %s ring, which is off", r->name);
			return;
		}
		if (r->type == R_SDMA)
			v >>= 2;
		if (v < r->wptr || v - r->rptr > r->size) {
			cez_err(c, "%s ring: write pointer %#llx after %#llx, read pointer %#llx, %#x entries", r->name, (unsigned long long)v,
			    (unsigned long long)r->wptr, (unsigned long long)r->rptr, r->size);
			return;
		}
		r->wptr = v;
		c->op.kick(c->ctx);
		return;
	}
	if (v != 0)
		cez_err(c, "doorbell %#x = %#llx belongs to no queue", off, (unsigned long long)v);
}

/* ---- packets ---- */

struct pk { uint32_t dw[1024]; int vmid; };

/* registers a program's own command buffer may set: shader, context and user configuration (soc15d.h's ranges) */
static int
open_reg(uint32_t reg)
{
	return ((reg >= 0x2c00 && reg < 0x3000) || (reg >= 0xa000 && reg < 0xa400) || (reg >= 0xc000 && reg < 0xe000));
}

static void
reg_from_ring(struct cez *c, struct ring *r, int vmid, uint32_t reg, uint32_t v)
{
	if (vmid != 0 && !open_reg(reg)) {
		c->st.priv_faults++;
		if ((r->type == R_GFX ? c->r[GC_CP_INT_CNTL_RING0] : c->r[GC_CP_ME1_PIPE0_INT_CNTL + r->pipe]) & 1 << 23)
			cez_iv(c, 0x14, 184, r->me << 2 | r->pipe | r->q << 4, vmid, NULL);	/* PRIV_REG_FAULT */
		/* seen on a real 5900HX (2026-12-24): the graphics processor stops there for good. Ending waves does not help, CP_VMID_RESET neither
		 * (Linux dropped that reset for gfx 9 later). The compute processors: not seen yet, so they go on here. */
		if (r->type == R_GFX) {
			r->hung = 3;
			r->hung_vmid = vmid;
		}
		return;
	}
	if (vmid != 0)
		return;			/* kept in the context, of no interest here */
	if (reg == GC_CPC_INT_STATUS) {
		if (v & 1 << 29)
			cez_iv(c, 0x14, 178, r->me << 2 | r->pipe | r->q << 4, 0, NULL);
		return;
	}
	if ((reg >= 0xa000 && reg < 0xa400) || (reg >= 0x2c00 && reg < 0x3000)) {
		c->r[reg] = v;
		return;
	}
	cez_wreg(c, reg, v);
}

static int
holds(int fn, uint32_t v, uint32_t ref)
{
	switch (fn & 7) {
	case 0: return (1);
	case 1: return (v < ref);
	case 2: return (v <= ref);
	case 3: return (v == ref);
	case 4: return (v != ref);
	case 5: return (v >= ref);
	case 6: return (v > ref);
	}
	return (0);
}

static void
eop(struct cez *c, struct ring *r)
{
	uint32_t en = r->type == R_GFX ? c->r[GC_CP_INT_CNTL_RING0] : c->r[GC_CP_ME1_PIPE0_INT_CNTL + r->pipe];

	if (en & 1 << 26)
		cez_iv(c, 0x14, 181, r->me << 2 | r->pipe | r->q << 4, 0, NULL);
}

static void
dispatch(struct cez *c, struct ring *r, int vmid, uint32_t groups)
{
	const uint32_t *sh = r->sh;
	uint64_t pgm = ((uint64_t)(sh[GC_COMPUTE_PGM_HI - SH_FIRST] & 0xff) << 32 | sh[GC_COMPUTE_PGM_LO - SH_FIRST]) << 8, va;
	uint32_t code[1], v[64], g, i;

	if (cez_vm(c, r->hub, vmid, pgm, code, 4, 0, "shader") != 0)
		return;
	/* the real chip starts no thread without a count and without units */
	if (sh[0x207] * sh[0x208] * sh[0x209] == 0 || sh[0x216] == 0 || sh[0x212] == 0) {
		cez_err(c, "a shader without threads, units or RSRC1");
		return;
	}
	if (c->sh_mem[vmid][1] == 0)
		cez_err(c, "a shader in VMID %d without its SH_MEM_CONFIG", vmid);
	if (code[0] == 0xbf82ffff) {	/* s_branch to itself */
		r->hung = 1;
		r->hung_vmid = vmid;
	} else if (code[0] == 0x8e028602) {	/* the fill shader of cez_progs.c: the model runs no shaders, it knows what this one does */
		va = (uint64_t)sh[0x241] << 32 | sh[0x240];
		for (g = 0; g < groups; g++) {
			for (i = 0; i < 64; i++)
				v[i] = 0x5a000000 + g * 64 + i;
			if (cez_vm(c, r->hub, vmid, va + g * 256, v, sizeof(v), 1, "shader") != 0)
				return;
		}
	}
}

enum { DONE = 0, WAIT = 1, BAD = 2 };

/* one PM4 packet; n: dwords behind the header */
static int
pm4(struct cez *c, struct ring *r, int op, const uint32_t *p, uint32_t n, int vmid)
{
	uint32_t v, i, buf[4];
	uint64_t a;

	switch (op) {
	case 0x10: case 0x11: case 0x12: case 0x28: case 0x42: case 0x43: case 0x46: case 0x4a: case 0x58: case 0x8b: case 0x90: case 0x13:
	case 0x24: case 0x2a: case 0x2d: case 0x2f: case 0x35: case 0x27: case 0x1f: case 0x20:
		return (DONE);
	case 0x15:					/* DISPATCH_DIRECT */
		if (p[0] && p[1] && p[2])
			dispatch(c, r, vmid, p[0]);
		return (DONE);
	case 0x16:
		dispatch(c, r, vmid, p[0]);
		return (DONE);
	case 0x22:					/* COND_EXEC */
		if (cez_vm(c, r->hub, vmid, u64(p[0] & ~3u, p[1]), &v, 4, 0, "COND_EXEC") == 0 && v == 0)
			r->skip = p[3] & 0x3fff;
		return (DONE);
	case 0x37:					/* WRITE_DATA */
		if (n < 4)
			return (BAD);
		if ((p[0] >> 8 & 15) == 0) {
			for (i = 3; i < n; i++)
				reg_from_ring(c, r, vmid, p[1] + (p[0] & 1 << 16 ? 0 : i - 3), p[i]);
			return (DONE);
		}
		/* 8, asynchronous: amdgpu's save area for a command buffer that is interrupted (gfx_v9_0_ring_emit_ce_meta), at an address of
		 * the program's though the packet is the kernel's. How the chip knows whose is not written anywhere I may read; Linux
		 * runs so on this chip without a fault. Nothing reads it here. */
		if (vmid == 0 && (p[0] >> 8 & 15) == 8)
			return (DONE);
		cez_vm(c, r->hub, vmid, u64(p[1], p[2]), (void *)(p + 3), 4 * (n - 3), 1, "WRITE_DATA");
		return (DONE);
	case 0x3c:					/* WAIT_REG_MEM */
		if (n < 6)
			return (BAD);
		if (p[0] >> 4 & 1) {
			if (cez_vm(c, r->hub, vmid, u64(p[1] & ~3u, p[2]), &v, 4, 0, "WAIT_REG_MEM") != 0)
				return (DONE);	/* a fault gives 0 for ever; the driver is told */
		} else {
			if (vmid != 0) {
				reg_from_ring(c, r, vmid, p[1], 0);
				return (DONE);
			}
			if ((p[0] >> 6 & 3) == 1) {	/* write, then wait for the other */
				if (!r->waiting)
					cez_wreg(c, p[1], p[3]);
				/* amdgpu gives the value it writes as the one to wait for, with a mask for the bit that matters */
				return ((cez_rreg(c, p[2]) & p[4]) == (p[3] & p[4]) ? DONE : WAIT);
			} else
				v = cez_rreg(c, p[1]);
		}
		return (holds((int)(p[0] & 7), v & p[4], p[3]) ? DONE : WAIT);
	case 0x40:					/* COPY_DATA */
		if (n < 5)
			return (BAD);
		a = u64(p[1], p[2]);
		buf[0] = buf[1] = 0;
		i = p[0] & 1 << 16 ? 8 : 4;
		switch (p[0] & 15) {
		case 0:
			if (vmid != 0 && !open_reg(p[1]))
				reg_from_ring(c, r, vmid, p[1], 0);
			else
				buf[0] = vmid != 0 ? 0 : cez_rreg(c, p[1]);
			break;
		case 1: case 2: cez_vm(c, r->hub, vmid, a, buf, i, 0, "COPY_DATA"); break;
		case 5: buf[0] = p[1], buf[1] = p[2]; break;
		case 9: a = c->op.now_ns(c->ctx) / 10; memcpy(buf, &a, 8); break;
		}
		if ((p[0] >> 8 & 15) == 0)
			reg_from_ring(c, r, vmid, p[3], buf[0]);
		else
			cez_vm(c, r->hub, vmid, u64(p[3], p[4]), buf, i, 1, "COPY_DATA");
		return (DONE);
	case 0x49:					/* RELEASE_MEM */
		if (n < 7)
			return (BAD);
		if (r->no_report && vmid == 0) {
			r->no_report = 0;
			return (DONE);
		}
		a = u64(p[2], p[3]);
		i = p[1] >> 29 & 7;
		buf[0] = p[4], buf[1] = p[5];
		if (i == 3) {
			uint64_t t = c->op.now_ns(c->ctx) / 10;

			memcpy(buf, &t, 8);
		}
		if (a & (i == 1 ? 3 : 7))
			cez_err(c, "RELEASE_MEM: address %#llx", (unsigned long long)a);
		if (i != 0)
			cez_vm(c, r->hub, vmid, a, buf, i == 1 ? 4 : 8, 1, "fence");
		if ((p[1] >> 24 & 7) != 0 && vmid == 0)
			eop(c, r);
		return (DONE);
	case 0x50: {					/* DMA_DATA */
		uint32_t left = n < 6 ? 0 : p[5] & 0x3ffffff, k;
		uint64_t s = u64(p[1], p[2]), d = u64(p[3], p[4]);
		uint8_t b[4096];

		if (n < 6)
			return (BAD);
		for (; left > 0; left -= k, s += k, d += k) {
			k = left > sizeof(b) ? sizeof(b) : left;
			if ((p[0] >> 29 & 3) == 2)
				for (i = 0; i + 4 <= sizeof(b); i += 4)
					memcpy(b + i, &p[1], 4);
			else if (cez_vm(c, r->hub, vmid, s, b, k, 0, "DMA_DATA") != 0)
				break;
			if ((p[0] >> 20 & 3) != 2 && cez_vm(c, r->hub, vmid, d, b, k, 1, "DMA_DATA") != 0)
				break;
		}
		return (DONE);
	}
	case 0x69: case 0x79: case 0x68:		/* SET_CONTEXT_REG, SET_UCONFIG_REG, SET_CONFIG_REG */
		v = op == 0x69 ? 0xa000 : op == 0x79 ? 0xc000 : 0x2000;
		for (i = 1; i < n; i++)
			reg_from_ring(c, r, vmid, v + (p[0] & 0xffff) + i - 1, p[i]);
		return (DONE);
	case 0x76:					/* SET_SH_REG */
		for (i = 1; i < n; i++)
			if ((p[0] & 0xffff) + i - 1 < NSH)
				r->sh[(p[0] & 0xffff) + i - 1] = p[i];
		return (DONE);
	case 0x33: case 0x3f:				/* INDIRECT_BUFFER(_CONST) */
		if (n < 3 || (p[0] & 3) != 0 || r->depth >= IBDEPTH || (vmid != 0 && (p[2] >> 24 & 15) != 0 && (int)(p[2] >> 24 & 15) != vmid))
			return (BAD);
		i = vmid != 0 ? (uint32_t)vmid : p[2] >> 24 & 15;
		if (op == 0x33)		/* the constant engine runs beside; its packets only load its own memory */
			return (DONE);
		r->ib[r->depth++] = (struct ib){ u64(p[0], p[1]), p[2] & 0xfffff, 0, (int)i };
		if (vmid == 0)
			c->st.ibs[i]++;
		/* a request left over from before the block's reset: seen on a real 5900HS (2026-12-27), the next programs' work got stuck until it was taken back */
		if (r->type == R_GFX && (c->r[GC_CP_VMID_RESET] >> i & 1))
			r->hung = 2, r->hung_vmid = (int)i;
		return (DONE);
	case 0x98:					/* INVALIDATE_TLBS */
		if (vmid != 0)
			return (BAD);
		/* by PASID it finds only the VMIDs of compute processes (kfd), whose table that is; not those amdgpu gives to its own jobs */
		for (i = 0; i < 16; i++)
			if ((p[0] >> 2 & 3) == 1 && c->r[ATHUB_ATC_VMID0_PASID_MAPPING + i] == (1u << 31 | (p[0] >> 5 & 0xffff))) {
				cez_flush(c, HUB_GFX, (int)i);
				cez_flush(c, HUB_MM, (int)i);
			}
		return (DONE);
	}
	if (r->me != 2 || vmid != 0)
		return (BAD);
	switch (op) {					/* the kernel's own queue */
	case 0xa0:
		return (DONE);
	case 0xa2: {					/* MAP_QUEUES */
		uint32_t mqd[NHQD + 128], me = p[0] >> 18 & 1 ? 2 : 1, pipe = p[0] >> 16 & 3, q = p[0] >> 13 & 7;
		uint32_t *h = c->hq[me][pipe][q].hqd, taken = h[GC_CP_HQD_ACTIVE - HQD_FIRST] & 1;

		a = u64(p[2], p[3]);
		if ((a & 0xff) != 0 || cez_vm(c, r->hub, 0, a, mqd, sizeof(mqd), 0, "queue descriptor") != 0)
			return (BAD);
		/* v9_mqd: the registers from CP_MQD_BASE_ADDR on stand in it as they are, from dword 128 (v9_structs.h) */
		for (i = 0; i < NHQD; i++)
			h[i] = mqd[128 + i];
		if (mqd[128] != (uint32_t)a)
			cez_err(c, "queue descriptor at %#llx says it lies at %#x", (unsigned long long)a, mqd[128]);
		if ((h[GC_CP_HQD_PQ_DOORBELL_CONTROL - HQD_FIRST] >> 2 & 0x3ffffff) != (p[1] >> 2 & 0x3ffffff))
			cez_err(c, "MAP_QUEUES and the descriptor differ about the doorbell");
		h[GC_CP_HQD_ACTIVE - HQD_FIRST] = 1;
		if (cez_ring_of(c, (int)me, (int)pipe, (int)q) != NULL && cez_ring_of(c, (int)me, (int)pipe, (int)q)->on)
			cez_err(c, "queue %u.%u.%u is mapped twice", me, pipe, q);
		cez_queue_map(c, (int)me, (int)pipe, (int)q, 1);
		/* Mapped onto a place still active: on a real Cezanne about one reset in ten left the end of pipe's read position ahead of its write
		 * position, and the queue's next job ended without its fence and interrupt. Here every tenth, so that a test can count on it */
		if (taken && c->st.gfx_resets % 10 == 0 && (r = cez_ring_of(c, (int)me, (int)pipe, (int)q)) != NULL)
			r->no_report = 1;
		return (DONE);
	}
	case 0xa3:					/* UNMAP_QUEUES by doorbell */
		for (i = 1; i < NRING - 1; i++) {
			struct ring *u = &c->ring[i];

			if (u->name == NULL || !u->on || u->db != (p[1] >> 2 & 0x3ffffff) * 4)
				continue;
			if ((p[0] & 3) != 1 && u->hung)		/* PREEMPT waits for the waves, RESET (1) does not */
				return (WAIT);
			cez_queue_reset(c, u->me, u->pipe, u->q);
			return (DONE);
		}
		return (DONE);
	case 0xa4:					/* QUERY_STATUS */
		cez_vm(c, r->hub, 0, u64(p[2], p[3]), (void *)(p + 4), 4, 1, "QUERY_STATUS");
		return (DONE);
	}
	return (BAD);
}

/* ---- the copy engine ---- */

/* dwords of the packet, 0 when it is none */
static uint32_t
sdma_len(const uint32_t *d, uint32_t have)
{
	switch (d[0] & 0xff) {
	case 0: return (1 + (d[0] >> 16 & 0x3fff));
	case 1: return ((d[0] >> 8 & 0xff) == 0 ? 7 : 0);
	case 2: return (have < 4 ? 4 : (d[0] >> 8 & 0xff) == 0 ? 4 + (d[3] & 0xfffff) + 1 : 0);
	case 4: return (6);
	case 5: return (4);
	case 6: return (2);
	case 8: return (6);
	case 9: return (5);
	case 11: return (5);
	case 12: return (10);
	case 13: return (3);
	case 14: return (3);
	}
	return (0);
}

static int
sdma(struct cez *c, struct ring *r, const uint32_t *p, uint32_t n, int vmid)
{
	uint8_t b[4096];
	uint32_t i, left, k, v;
	uint64_t s, d;

	switch (p[0] & 0xff) {
	case 0: return (DONE);
	case 1:
		s = u64(p[3], p[4]), d = u64(p[5], p[6]);
		for (left = (p[1] & 0x3fffff) + 1; left > 0; left -= k, s += k, d += k) {
			k = left > sizeof(b) ? sizeof(b) : left;
			if (cez_vm(c, r->hub, vmid, s, b, k, 0, "copy source") != 0 || cez_vm(c, r->hub, vmid, d, b, k, 1, "copy target") != 0)
				break;
		}
		return (DONE);
	case 2:
		cez_vm(c, r->hub, vmid, u64(p[1], p[2]), (void *)(p + 4), 4 * (n - 4), 1, "copy engine write");
		return (DONE);
	case 4:
		if (vmid != 0 || (r->rptr & 7) != 2)	/* it has to end on a multiple of 8 */
			return (BAD);
		if ((p[1] & 31) != 0)
			return (BAD);
		r->ib[r->depth++] = (struct ib){ u64(p[1], p[2]), p[3] & 0xfffff, 0, (int)(p[0] >> 16 & 15) };
		c->st.ibs[p[0] >> 16 & 15]++;
		return (DONE);
	case 5:
		cez_vm(c, r->hub, vmid, u64(p[1], p[2]), (void *)(p + 3), 4, 1, "copy engine fence");
		return (DONE);
	case 6:
		if (vmid == 0 && (c->r[SDMA0_SDMA0_CNTL] & 1))
			cez_iv(c, 0x08, 224, 0, 0, NULL);
		return (DONE);
	case 8:
		if (p[0] >> 31) {
			if (cez_vm(c, r->hub, vmid, u64(p[1] & ~3u, p[2]), &v, 4, 0, "copy engine poll") != 0)
				return (DONE);
		} else {
			if (vmid != 0) {
				c->st.priv_faults++;
				return (DONE);
			}
			if ((p[0] >> 26 & 1) && !r->waiting)	/* the HDP flush: ask at the second, wait at the first */
				cez_wreg(c, p[2] >> 2, p[3]);
			v = cez_rreg(c, p[1] >> 2);
		}
		return (holds((int)(p[0] >> 28 & 7), v & p[4], p[3]) ? DONE : WAIT);
	case 9:
		if (cez_vm(c, r->hub, vmid, u64(p[1] & ~3u, p[2]), &v, 4, 0, "COND_EXE") == 0 && v != p[3])
			r->skip = p[4] & 0x3fff;
		return (DONE);
	case 11:
		for (i = 0; i + 4 <= sizeof(b); i += 4)
			memcpy(b + i, &p[3], 4);
		d = u64(p[1], p[2]);
		for (left = (p[4] & 0x3fffff) + 1; left > 0; left -= k, d += k) {
			k = left > sizeof(b) ? sizeof(b) : left;
			if (cez_vm(c, r->hub, vmid, d, b, k, 1, "copy engine fill") != 0)
				break;
		}
		return (DONE);
	case 12:
		if (vmid != 0)
			return (BAD);
		s = p[5] | (uint64_t)p[6] << 32;
		for (i = 0; i <= (p[9] & 0x7ffff); i++, s += p[7]) {
			d = s | p[3] | (uint64_t)p[4] << 32;
			if (cez_vm(c, r->hub, 0, u64(p[1], p[2]) + 8 * i, &d, 8, 1, "page table entry") != 0)
				break;
		}
		return (DONE);
	case 13:
		s = c->op.now_ns(c->ctx) / 10;
		cez_vm(c, r->hub, vmid, u64(p[1], p[2]), &s, 8, 1, "time stamp");
		return (DONE);
	case 14:
		if (vmid != 0) {
			c->st.priv_faults++;
			return (DONE);
		}
		cez_wreg(c, p[1] & 0x3ffff, p[2]);
		return (DONE);
	}
	return (BAD);
}

/* ---- the engine ---- */

static int
fetch(struct cez *c, struct ring *r, uint32_t at, uint32_t *d, uint32_t n)
{
	uint32_t i, k;

	if (r->depth > 0) {
		struct ib *b = &r->ib[r->depth - 1];

		return (cez_vm(c, r->hub, b->vmid, b->va + 4ull * (b->pos + at), d, 4 * n, 0, "command buffer"));
	}
	for (i = 0; i < n; i += k) {
		uint32_t o = (uint32_t)((r->rptr + at + i) & (r->size - 1));

		k = r->size - o < n - i ? r->size - o : n - i;
		if (cez_vm(c, r->hub, 0, r->base + 4ull * o, d + i, 4 * k, 0, "ring") != 0)
			return (-1);
	}
	return (0);
}

static void
consume(struct cez *c, struct ring *r, uint32_t n)
{
	static const uint32_t poison = POISON;

	if (r->depth > 0) {
		r->ib[r->depth - 1].pos += n;
		return;
	}
	for (; n > 0; n--, r->rptr++)
		cez_vm(c, r->hub, 0, r->base + 4 * (r->rptr & (r->size - 1)), (void *)&poison, 4, 1, "ring");
}

static void
dead(struct cez *c, struct ring *r, const char *why, uint32_t dw)
{
	int vmid = r->depth > 0 ? r->ib[r->depth - 1].vmid : 0;

	if (vmid == 0)
		cez_err(c, "%s ring at %#llx%s: %s (%#x)", r->name, (unsigned long long)r->rptr, r->depth ? " (command buffer)" : "", why, dw);
	else {				/* a program's nonsense: the processor stops and says so (CP_BAD_OPCODE, illegal instruction) */
		c->st.priv_faults++;
		cez_iv(c, 0x14, 183, r->me << 2 | r->pipe | r->q << 4, vmid, NULL);
	}
	r->hung = 2;			/* the processor itself: ending waves does not help */
	r->hung_vmid = vmid;
}

/* one packet; 0: nothing to do, 1: did one, 2: waits */
static int
step(struct cez *c, struct ring *r)
{
	static struct pk k;
	uint32_t have, n, *d = k.dw;
	int depth = r->depth, vmid, res;

	if (r->type != R_SDMA && c->waves_left && r->on)
		return (0);
	if (!r->on || r->hung || (r->type == R_COMPUTE && (c->r[GC_CP_MEC_CNTL] & 1u << (r->me == 2 ? 28 : 30))))
		return (0);
	while (r->depth > 0 && r->ib[r->depth - 1].pos >= r->ib[r->depth - 1].len) {
		if (r->ib[r->depth - 1].pos > r->ib[r->depth - 1].len) {
			dead(c, r, "a packet runs over the end of the command buffer", r->last_op);
			return (0);
		}
		depth = --r->depth;
	}
	have = r->depth > 0 ? r->ib[r->depth - 1].len - r->ib[r->depth - 1].pos : (uint32_t)(r->wptr - r->rptr);
	if (have == 0)
		return (0);
	vmid = r->depth > 0 ? r->ib[r->depth - 1].vmid : 0;
	if (r->skip > 0) {
		n = r->skip < have ? r->skip : have;
		r->skip -= n;
		consume(c, r, n);
		return (1);
	}
	if (fetch(c, r, 0, d, 1) != 0) {
		dead(c, r, "commands that cannot be read", 0);
		return (0);
	}
	if (r->depth == 0 && d[0] == POISON) {
		dead(c, r, "this entry was not written before the write pointer moved over it", d[0]);
		return (0);
	}
	if (r->type == R_SDMA) {
		if ((d[0] & 0xff) == 2 && have >= 4 && fetch(c, r, 0, d, 4) != 0)
			return (0);
		n = sdma_len(d, have);
	} else if (d[0] >> 30 == 2 || d[0] == 0xffff1000)
		n = 1;
	else
		n = d[0] >> 30 == 3 ? (d[0] >> 16 & 0x3fff) + 2 : 0;
	r->last_op = d[0];
	if (n == 0) {
		dead(c, r, "not a packet", d[0]);
		return (0);
	}
	if (n > have) {
		dead(c, r, "the write pointer stands inside a packet", d[0]);
		return (0);
	}
	if ((r->type == R_SDMA && (d[0] & 0xff) == 0) || (r->type != R_SDMA && (n == 1 || (d[0] >> 8 & 0xff) == 0x10))) {
		consume(c, r, n);
		goto report;
	}
	if (n > 1024) {
		dead(c, r, "a packet longer than the model takes", d[0]);
		return (0);
	}
	if (fetch(c, r, 0, d, n) != 0) {
		dead(c, r, "commands that cannot be read", d[0]);
		return (0);
	}
	for (res = 0; r->depth == 0 && res < (int)n; res++)
		if (d[res] == POISON) {
			dead(c, r, "part of this packet was not written before the write pointer moved over it", d[0]);
			return (0);
		}
	if (r->dropping && r->depth == 0) {
		if ((d[0] >> 8 & 0xff) != 0x49 || !(d[1] >> 28 & 1)) {
			consume(c, r, n);
			goto report;
		}
		r->dropping = 0;
	}
	if (r->type == R_SDMA)
		res = sdma(c, r, d, n, vmid);
	else
		res = pm4(c, r, d[0] >> 8 & 0xff, d + 1, n - 1, vmid);
	if (res == WAIT) {
		if (!r->waiting)
			memcpy(r->wait, d, sizeof(r->wait));
		r->waiting = 1;
		return (2);
	}
	r->waiting = 0;
	if (res == BAD) {
		dead(c, r, "a packet this processor does not take", d[0]);
		return (0);
	}
	if (!r->on)
		return (0);		/* it reset itself */
	if (r->depth > depth) {		/* it opened a command buffer: the packet itself belongs to the level below */
		struct ib b = r->ib[--r->depth];

		consume(c, r, n);
		r->ib[r->depth++] = b;
	} else
		consume(c, r, n);
report:
	if (r->depth == 0) {
		uint32_t rp[2];
		uint64_t v = r->type == R_SDMA ? r->rptr << 2 : r->rptr & (r->size - 1);

		memcpy(rp, &v, 8);
		if (r->rptr_va != 0)
			cez_vm(c, r->hub, 0, r->rptr_va, rp, r->type == R_SDMA ? 8 : 4, 1, "read pointer report");
	}
	return (1);
}

int
cez_run(struct cez *c)
{
	int i, n, s, more = 0, wait = 0, hung = 0;

	if (c->how & (CEZ_GONE | CEZ_DEAF))
		return (0);
	for (i = 0; i < NRING; i++) {
		for (n = 0; n < 64 && (s = step(c, &c->ring[i])) == 1; n++)
			;
		more |= n == 64;
		wait |= n < 64 && s == 2;
		hung += c->ring[i].hung;
	}
	c->st.hung = hung;
	return (more ? 1 : wait ? 2 : 0);
}

void
cez_dump(struct cez *c, void (*print)(const char *))
{
	char s[256];
	int i;

	for (i = 0; i < NRING; i++) {
		struct ring *r = &c->ring[i];

		if (r->name == NULL)
			continue;
		snprintf(s, sizeof(s), "%s %d.%d.%d: on %d read %#llx write %#llx, buffers %d, hung %d (VMID %d) waiting %d, last %#x\n", r->name, r->me,
		    r->pipe, r->q, r->on, (unsigned long long)r->rptr, (unsigned long long)r->wptr, r->depth, r->hung, r->hung_vmid, r->waiting, r->last_op);
		print(s);
		if (r->waiting) {
			snprintf(s, sizeof(s), "  waits: %#x %#x %#x %#x %#x %#x (%s, %s)\n", r->wait[1], r->wait[2], r->wait[3], r->wait[4], r->wait[5],
			    r->wait[6], cez_reg_name(r->wait[2]), cez_reg_name(r->wait[3]));
			print(s);
		}
	}
}
