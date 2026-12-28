/* SPDX-License-Identifier: MIT */
/* What stands between a program and the other users of the GPU (xkpi_apps.c, xkpi_sched.c): who made a buffer, how much of the machine's memory one
 * program may hold, and what happens to a program whose job never ends. */
#ifndef XKPI_APPS_H
#define XKPI_APPS_H
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/types.h>

struct amdgpu_device;
struct amdgpu_fpriv;
struct amdgpu_job;
struct amdgpu_ring;

enum { XKPI_CTXS = 64, XKPI_LISTS = 4096, XKPI_SYNCS = 65536 };	/* of each at most, for one connection */

/* a connection, as this file needs it; part of xkpi_gate.c's client. Lives until its last buffer is gone, refs counts them */
struct xkpi_app {
	struct list_head link;		/* xkpi_apps, under its lock */
	struct amdgpu_fpriv *fpriv;	/* NULL once the connection closes */
	int refs;
	int system;			/* root or WindowServer: no limit of its own, and never locked out */
	int pid;
	int out;			/* its job hung: no work is taken any more */
	int closing;
	int busy;			/* its fpriv is in use by the time-out code; xkpi_app_close waits */
	uint64_t bytes;
	int ctxs, lists, syncs;
};

extern struct list_head xkpi_apps;
extern spinlock_t xkpi_apps_lock;
int xkpi_struck(int pid, int add);	/* how often this program's jobs hung lately; under the lock */

struct xkpi_app *xkpi_app_new(struct amdgpu_fpriv *fpriv, int pid, int system);	/* NULL: refused */
void xkpi_app_close(struct amdgpu_device *adev, struct xkpi_app *a);	/* ends its jobs; before drm_release */
void xkpi_app_gone(struct xkpi_app *a);					/* after it */
extern int xkpi_ended_left, xkpi_ended_hung;	/* xkpi_sched.c: jobs the driver ended, of closed programs and of others */
extern int xkpi_block_resets;			/* xkpi_block.c */
/* around every call of a program's: whose thread this is */
struct xkpi_app_call { struct list_head link; uint64_t thread; struct xkpi_app *app; };
void xkpi_app_enter(struct xkpi_app_call *c, struct xkpi_app *a);
void xkpi_app_leave(struct xkpi_app_call *c);
int xkpi_gpu_is_lost(void);
void xkpi_end(struct amdgpu_device *adev, const char *why);	/* gives the GPU up: software draws */
struct work_struct;
void xkpi_settle(struct work_struct *w);			/* until w neither runs nor is queued */
int xkpi_ring_empty(struct amdgpu_ring *ring);
/* xkpi_block.c */
void xkpi_flush_vmid(struct amdgpu_device *adev, uint32_t vmid, uint32_t hub, uint32_t type);
int xkpi_fault_of(struct amdgpu_ring *ring, u32 *pasid);	/* the ring stopped at something the chip refuses */
void xkpi_fault_done(struct amdgpu_ring *ring);
void xkpi_fault_call(struct amdgpu_ring *ring);			/* xkpi_sched.c: look at the ring until that is done */
int xkpi_is_out(u32 pasid);
int xkpi_ring_restart(struct amdgpu_ring *ring, u32 pasid);
int xkpi_block_reset(struct amdgpu_device *adev, struct amdgpu_job *bad, u32 pasid);
void xkpi_standing(struct amdgpu_ring *ring);
enum { XKPI_USE = 8 };
int xkpi_apps_use(uint64_t *v);	/* connections of programs, their bytes, of the system, its bytes, closed ones with buffers left, jobs ended (left behind, hung), resets */
void xkpi_gate_shut(void);		/* xkpi_gate.c: no new connection, no new work */

#endif
