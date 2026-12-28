/* SPDX-License-Identifier: MIT */
/* The PC's sleep (radeonsleep=, AnathemaRadeon.cpp). Two kinds. In one the chip keeps its power: a PC without S3, whose devices stay on, or a
 * virtual machine with the real chip. There the driver only comes to rest, and on waking looks whether the chip is still as it was. amdgpu's
 * own way through S3 is wrong for it: a chip that has kept its power would need a reset of the whole GPU afterwards, which isn't done here
 * (xkpi_amdgpu.c). In the other, S3 on a laptop, the chip is off meanwhile: there amdgpu puts it to sleep and starts it again, firmware
 * included; the memory it uses is the PC's and stays. Whatever isn't as expected on waking ends in software drawing (xkpi_end), never in a wait without end. */
#include "amdgpu.h"
#include "amdgpu_gmc.h"
#include "amdgpu_atombios.h"
#include "amdgpu_ih.h"
#include "amdgpu_ring.h"
#include "soc15.h"
#include "soc15_common.h"
#include "gc/gc_9_0_offset.h"
#include <drm/gpu_scheduler.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include "xb/xb.h"
#include "xkpi_apps.h"
#include "xkpi_chip.h"
#include "xkpi_sleep.h"

enum { CALLS_MS = 2000, JOBS_MS = 14000 };	/* a hung job costs its 5 s and a reset, and a ring holds two */

static DEFINE_SPINLOCK(door_lock);
static DECLARE_WAIT_QUEUE_HEAD(door);
static int shut, inside;
static struct amdgpu_device *sleeping;		/* its schedulers stand still */
static int off;					/* and the chip was taken down for S3 */

/* ---- the way in: every call of a program's, and the desktop's frames ---- */

static int
come_in(void)
{
	unsigned long f;
	int ok;

	spin_lock_irqsave(&door_lock, f);
	ok = !shut;
	inside += ok;
	spin_unlock_irqrestore(&door_lock, f);
	return (ok);
}

/* fn(arg), but not while the PC goes to sleep, sleeps or wakes. wait: the caller stands here until then; otherwise it is told ENXIO at once */
int
xkpi_awake_call(int (*fn)(void *), void *arg, int wait)
{
	unsigned long f;
	int r;

	while (!come_in()) {
		if (!wait)
			return (ENXIO);
		wait_event(door, !READ_ONCE(shut));
	}
	r = fn(arg);
	spin_lock_irqsave(&door_lock, f);
	inside--;
	spin_unlock_irqrestore(&door_lock, f);
	return (r);
}

static void
set_door(int to)
{
	unsigned long f;

	spin_lock_irqsave(&door_lock, f);
	shut = to;
	spin_unlock_irqrestore(&door_lock, f);
	if (!to)
		wake_up_all(&door);
}

/* after a panic in xkpi_sleep or xkpi_wake, whose end was not reached: who waits goes on, to be turned away by the kext */
void
xkpi_awake_open(void)
{
	set_door(0);
}

/* ---- to rest ---- */

static int
has_jobs(struct amdgpu_ring *r)
{
	return (r != NULL && !r->no_scheduler && r->fence_drv.initialized);
}

/* What is on the rings ends, or its time runs out and the driver ends it as always (xkpi_sched.c). What still waits in a program's own queue
 * stays there and runs after waking. 0: nothing is on the chip any more */
static int
drain(struct amdgpu_device *adev)
{
	uint64_t t0 = xb_uptime_ns();
	int i, busy, calm = 0;

	for (;;) {
		busy = 0;
		for (i = 0; i < adev->num_rings; i++) {
			struct amdgpu_ring *r = adev->rings[i];

			if (!has_jobs(r))
				continue;
			if (!READ_ONCE(r->sched.pause_submit)) {	/* also after a reset, which starts it again */
				drm_sched_wqueue_stop(&r->sched);
				busy = 1;
			}
			busy |= !xkpi_ring_empty(r);
		}
		if (xkpi_gpu_is_lost())
			return (0);
		if (busy)
			calm = 0;
		else if (calm++)	/* twice, with no time-out under way in between */
			return (0);
		else
			for (i = 0; i < adev->num_rings; i++)
				if (has_jobs(adev->rings[i]))
					xkpi_settle(&adev->rings[i]->sched.work_tdr.work);
		if (xb_uptime_ns() - t0 > JOBS_MS * 1000000ull)
			return (-ETIMEDOUT);
		xb_sleep_ns(1000000);
	}
}

/* ---- is it still the chip we left? ---- */

/* what the driver has written there and a chip that lost its power has not. In this order: a block that is off is not asked, the read might not
 * come back. The memory hub is always on; if it is as it was, so is the rest */
static struct { u32 reg, was; const char *name; } marks[5];
static int nmarks;

static void
mark(struct amdgpu_device *adev, u32 reg, const char *name)
{
	marks[nmarks].reg = reg;
	marks[nmarks].name = name;
	marks[nmarks++].was = RREG32(reg);
}

static void
remember(struct amdgpu_device *adev)
{
	nmarks = 0;
	mark(adev, adev->vmhub[AMDGPU_MMHUB0(0)].ctx0_ptb_addr_lo32, "the memory hub's page table");
	mark(adev, adev->vmhub[AMDGPU_GFXHUB(0)].ctx0_ptb_addr_lo32, "the graphics hub's page table");
	mark(adev, SOC15_REG_OFFSET(GC, 0, mmCP_RB0_BASE), "the graphics ring's place");
	mark(adev, SOC15_REG_OFFSET(GC, 0, mmCP_CPC_IC_BASE_LO), "the compute firmware's place");
	mark(adev, SOC15_REG_OFFSET(GC, 0, mmRLC_CSIB_ADDR_LO), "the clear state's place");
}

static const char *
changed(struct amdgpu_device *adev)
{
	int i;

	for (i = 0; i < nmarks; i++) {
		u32 v = RREG32(marks[i].reg);

		if (v == marks[i].was)
			continue;
		printf("AnathemaRadeon: sleep: %s is %#x, it was %#x\n", marks[i].name, v, marks[i].was);
		return (v == ~0u ? "the Radeon does not answer after the PC's sleep" : "the Radeon lost its state in the PC's sleep");
	}
	return (NULL);
}

/* after S3: may the driver start the chip? Only one that has lost everything, and that the PC's firmware has set up again. asic_init (the video
 * BIOS' tables, which set clocks) and a reset of the whole GPU would be amdgpu's answers to the other two; neither is done here */
static const char *
not_fresh(struct amdgpu_device *adev)
{
	u32 v = RREG32(marks[0].reg);

	printf("AnathemaRadeon: sleep: %s is %#x, it was %#x\n", marks[0].name, v, marks[0].was);
	if (v == ~0u)
		return ("the Radeon does not answer after the PC's sleep");
	if (v == marks[0].was)
		return ("the Radeon kept its power in a sleep that should have switched it off");
	if (amdgpu_device_need_post(adev))
		return ("the PC's firmware did not start the Radeon after the sleep");
	return (NULL);
}

static const char *
start_again(struct amdgpu_device *adev)
{
	const char *why = not_fresh(adev);
	int r;

	if (why != NULL)
		return (why);
	r = amdgpu_device_resume(adev_to_drm(adev), false);
	if (r == 0)
		return (NULL);
	printf("AnathemaRadeon: sleep: amdgpu_device_resume: %d\n", r);
	return ("the Radeon did not start again after the PC's sleep");
}

/* every ring takes work and says so by its interrupt, before a program's work is on it. The schedulers stand still */
static const char *
try_rings(struct amdgpu_device *adev)
{
	u32 seen = adev->irq.ih.rptr;
	int i, r = 0;

	for (i = 0; i < adev->num_rings; i++)
		if (has_jobs(adev->rings[i]) && !adev->rings[i]->sched.ready)
			return ("a queue of the Radeon was not ready after the PC's sleep");
	if (adev->gfx.kiq[0].ring.funcs != NULL)
		r = amdgpu_ring_test_ring(&adev->gfx.kiq[0].ring);
	if (r == 0)
		r = amdgpu_ib_ring_tests(adev);
	if (r != 0) {
		printf("AnathemaRadeon: sleep: a ring's test: %d\n", r);
		return ("the Radeon takes no work after the PC's sleep");
	}
	/* a fence is also seen without the interrupt, by a timer, only much too late for a desktop */
	for (i = 0; i < 100 && READ_ONCE(adev->irq.ih.rptr) == seen; i++)
		xb_sleep_ns(1000000);
	return (READ_ONCE(adev->irq.ih.rptr) != seen ? NULL : "the Radeon's interrupt does not come after the PC's sleep");
}

/* ---- the two calls of the power driver, never at the same time ---- */

/* 0: at rest. Everybody who comes from now on waits for xkpi_wake, whatever this returns. power_off: the chip will lose its power (S3) */
int
xkpi_sleep(struct amdgpu_device *adev, int power_off)
{
	uint64_t t0 = xb_uptime_ns(), t1;
	int left, r;

	set_door(1);
	if (xkpi_gpu_is_lost())
		return (0);
	if (xkpi_chip->gc != XKPI_GC9)
		return (-EOPNOTSUPP);
	/* A call under way may need its jobs to run, so the schedulers go on for now. Who is inside after that waits for something of its own, and
	 * may do so through the sleep: the chip keeps its power */
	while ((left = READ_ONCE(inside)) != 0 && xb_uptime_ns() - t0 < CALLS_MS * 1000000ull)
		xb_sleep_ns(1000000);
	t1 = xb_uptime_ns();
	sleeping = adev;
	if (drain(adev) != 0) {
		xkpi_end(adev, "work on the Radeon did not end when the PC went to sleep");
		sleeping = NULL;
		return (-ETIMEDOUT);
	}
	if (xkpi_gpu_is_lost()) {
		sleeping = NULL;
		return (0);
	}
	remember(adev);
	off = power_off;
	if (off) {
		/* adev->in_s3 stays unset: FreeBSD's pm_resume_via_firmware() is always false, and with it amdgpu takes every waking for an
		 * S3 that was called off and resets the whole GPU. not_fresh() asks the chip instead */
		if ((r = amdgpu_device_suspend(adev_to_drm(adev), false)) != 0) {
			printf("AnathemaRadeon: sleep: amdgpu_device_suspend: %d\n", r);
			xkpi_end(adev, "the Radeon could not be stopped for the PC's sleep");
			sleeping = NULL;
			return (r);
		}
	}
	printf("AnathemaRadeon: sleep: at rest%s after %llu ms, %llu of them for calls (%d still wait)\n", off ? " and switched off" : "",
	    (unsigned long long)((xb_uptime_ns() - t0) / 1000000), (unsigned long long)((t1 - t0) / 1000000), left);
	return (0);
}

/* 0: programs go on. Otherwise the GPU is given up, and they are told so */
int
xkpi_wake(void)
{
	struct amdgpu_device *adev = sleeping;
	uint64_t t0 = xb_uptime_ns();
	const char *why = NULL;
	int i;

	sleeping = NULL;
	if (adev != NULL && (why = off ? start_again(adev) : changed(adev)) == NULL && (why = try_rings(adev)) == NULL) {
		for (i = 0; i < adev->num_rings; i++)
			if (has_jobs(adev->rings[i]))
				drm_sched_wqueue_start(&adev->rings[i]->sched);
		printf("AnathemaRadeon: sleep: awake, every ring works, %llu ms\n", (unsigned long long)((xb_uptime_ns() - t0) / 1000000));
	}
	if (why != NULL)
		xkpi_end(adev, why);		/* starts the schedulers itself */
	set_door(0);
	return (why != NULL ? -EIO : 0);
}
