/* SPDX-License-Identifier: MIT */
#ifndef CEZ_INT_H
#define CEZ_INT_H
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cez.h"
#include "cez_regs.h"

enum { NREG = CEZ_MMIO / 4, HQD_FIRST = GC_CP_MQD_BASE_ADDR, HQD_LAST = 0x32a0, NHQD = HQD_LAST - HQD_FIRST, SH_FIRST = 0x2c00, NSH = 0x400 };
enum { HUB_GFX, HUB_MM };
enum { R_GFX, R_COMPUTE, R_SDMA };
enum { TLB = 4096, IBDEPTH = 3 };

struct hub { uint32_t fb_base, fb_top, fb_off, sys_lo, sys_hi, l1, ctx0, ctx0_base, ctx0_start, ctx0_end, sem, req, ack, f_stat, f_lo, f_hi; };

struct queue {			/* a compute queue's registers, by me, pipe and queue */
	uint32_t hqd[NHQD];
};

struct ib { uint64_t va; uint32_t len, pos; int vmid; };

struct ring {
	const char *name;
	int type, hub, on, me, pipe, q;
	uint64_t base, rptr, wptr, rptr_va;
	uint32_t size;		/* dwords */
	uint32_t db;		/* doorbell, bytes */
	int depth;
	struct ib ib[IBDEPTH];
	uint32_t sh[NSH];	/* SET_SH_REG */
	int hung, hung_vmid;	/* 1 in an endless shader, 2 the processor stopped, 3 the same at a refused register: only a reset of the graphics block helps */
	int waiting;
	uint32_t wait[7];	/* the packet it stands at */
	uint32_t skip;		/* COND_EXEC: dwords to pass over */
	int dropping;		/* after CP_VMID_RESET: passes over whatever stands in the ring, up to a fence with EXECUTE */
	int no_report;		/* the next RELEASE_MEM does nothing */
	struct queue *hq;
	uint32_t last_op;
};

struct tlb { uint64_t vpn, pte; uint8_t hub, vmid, valid; };

enum { NRING = 11 };		/* graphics, the kernel's own queue, eight compute, the copy engine */

struct cez {
	struct cez_ops op;
	void *ctx;
	uint8_t *vram;
	uint64_t fb_pa;
	uint32_t r[NREG];
	uint8_t blk[NREG];	/* block + 1; 0: no such register */
	uint8_t off[B_COUNT];	/* the block has no power */
	struct queue hq[4][4][8];
	uint32_t sh_mem[16][2], smu_table[2];
	uint32_t mm_index, mm_index_hi, pcie_index;
	struct ring ring[NRING];
	struct tlb tlb[TLB];
	int smu_busy;
	uint32_t psp_rptr;
	uint64_t psp_ring;
	uint32_t psp_size;
	int tmr;
	uint8_t fw[128];	/* by gfx_fw_type: loaded */
	uint32_t ih_wptr;
	int ih_masked;
	int waves_left;		/* the processors were reset under running waves, but not the shader units */
	unsigned int how;
	struct cez_stats st;
	int quiet;		/* inside a fault's own report */
};

extern const struct hub cez_hubs[2];
void cez_err(struct cez *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const char *cez_reg_name(uint32_t reg);
/* who: 0 the processor, 1 a ring in VMID 0 */
uint32_t cez_rreg(struct cez *c, uint32_t reg);
void cez_wreg(struct cez *c, uint32_t reg, uint32_t v);
/* memory as a client of the hub sees it. 0, or -1 after reporting a fault */
int cez_vm(struct cez *c, int hub, int vmid, uint64_t va, void *buf, uint32_t len, int write, const char *who);
void cez_flush(struct cez *c, int hub, int vmid);
void cez_iv(struct cez *c, int client, int src, int ringid, int vmid, const uint32_t *data);
/* cez_cp.c */
void cez_ring_doorbell(struct cez *c, uint32_t off, uint64_t v);
void cez_queue_map(struct cez *c, int me, int pipe, int q, int on);
void cez_kill_vmid(struct cez *c, int vmid);
void cez_vmid_reset(struct cez *c, uint32_t mask);
int cez_queue_reset(struct cez *c, int me, int pipe, int q);
void cez_grbm_reset(struct cez *c, uint32_t bits);
void cez_gfx_setup(struct cez *c);
void cez_sdma_setup(struct cez *c);
const struct ring *cez_vmid_busy(struct cez *c, int vmid);
struct ring *cez_ring_of(struct cez *c, int me, int pipe, int q);
#endif
