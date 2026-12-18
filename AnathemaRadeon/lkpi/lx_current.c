/* SPDX-License-Identifier: MIT */
/* Linux's current: a task_struct per thread, made the first time a thread asks (as linux_current.c does), with
 * one mm_struct shared by everything (the kext is one "process"). Freed when a kthread_add thread exits. */
#include "xkpi.h"
#include <linux/sched.h>
#include <linux/mm_types.h>
#include <linux/completion.h>
#include <linux/compat.h>

static struct mm_struct xkpi_mm;
static int mm_ready;

static int
xkpi_alloc_current(struct thread *td, int flags)
{
	struct task_struct *ts;

	if (td->td_lkpi_task != NULL)
		return (0);
	ts = malloc(sizeof(*ts), M_DEVBUF, M_WAITOK | M_ZERO);
	atomic_set(&ts->kthread_flags, 0);
	ts->task_thread = td;
	ts->comm = td->td_name;
	ts->pid = td->td_tid;
	ts->group_leader = ts;
	atomic_set(&ts->usage, 1);
	atomic_set(&ts->state, TASK_RUNNING);
	init_completion(&ts->parked);
	init_completion(&ts->exited);
	if (!mm_ready) {
		init_rwsem(&xkpi_mm.mmap_sem);
		atomic_set(&xkpi_mm.mm_count, 1);
		atomic_set(&xkpi_mm.mm_users, 1);
		mm_ready = 1;
	}
	atomic_inc(&xkpi_mm.mm_users);
	ts->mm = &xkpi_mm;
	td->td_lkpi_task = ts;
	return (0);
}

int (*lkpi_alloc_current)(struct thread *, int) = xkpi_alloc_current;

int
linux_alloc_current_noop(struct thread *td, int flags)
{
	return (0);
}

void
linux_free_current(struct task_struct *ts)
{
	if (ts->mm == &xkpi_mm)
		atomic_dec(&xkpi_mm.mm_users);
	free(ts, M_DEVBUF);
}

/* the shared mm never goes away */
void
linux_mm_dtor(struct mm_struct *mm)
{
	if (mm != &xkpi_mm)
		panic("xkpi: linux_mm_dtor on a foreign mm");
}

bool
linux_task_exiting(struct task_struct *task)
{
	return (false);
}

/* kthread_exit: drop the thread's reference, like linuxkpi_thread_dtor */
void
xkpi_thread_exit_hook(struct thread *td)
{
	struct task_struct *ts = td->td_lkpi_task;

	if (ts == NULL)
		return;
	td->td_lkpi_task = NULL;
	put_task_struct(ts);
}

struct domainset *
linux_get_vm_domain_set(int node)
{
	return (NULL);
}

/* no FPU state to protect: the kext is soft-float */
void
lkpi_fpu_safe_exec(fpu_safe_exec_cb_t func, void *ctx)
{
	func(ctx);
}
