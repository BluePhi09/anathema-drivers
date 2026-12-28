/* SPDX-License-Identifier: MIT */
/* RCU and SRCU for the Linux code, without FreeBSD's scheduler (linux_rcu.c binds threads to CPUs).
 * Readers: two counters per RCU type and an index; a reader counts itself in the current half and may sleep.
 * synchronize_rcu flips the index and waits until the old half drains. A reader that read the old index but
 * counted itself after the flip sees the index changed and recounts in the new half, so it never enters a
 * section the waiter missed. Callbacks (call_rcu, kfree_rcu) run like linux_rcu.c: a task on linux_irq_work_tq
 * takes the queued ones, waits a grace period and calls them; rcu_barrier drains that task. */
#include "xkpi.h"
#include <sys/taskqueue.h>
#include <linux/rcupdate.h>
#include <linux/srcu.h>
#include <linux/slab.h>
#include <linux/llist.h>

extern struct taskqueue *linux_irq_work_tq;

struct callback_head_x {	/* linux_rcu.c's layout of struct rcu_head */
	union {
		STAILQ_ENTRY(callback_head_x) entry;
		struct llist_node node;
	};
	rcu_callback_t func;
};
CTASSERT(sizeof(struct callback_head_x) == sizeof(struct rcu_head));

struct rcu_kind {
	volatile u_int count[2];
	volatile u_int idx;
	struct sx gp;		/* one grace period at a time */
	struct task task;
	struct llist_head cbs;
};

static struct rcu_kind kinds[RCU_TYPE_MAX];

static void rcu_cleaner(void *context, int pending);

static void
rcu_init(void *arg)
{
	int t;

	for (t = 0; t < RCU_TYPE_MAX; t++) {
		sx_init(&kinds[t].gp, "xkpi rcu gp");
		TASK_INIT(&kinds[t].task, 0, rcu_cleaner, &kinds[t]);
		init_llist_head(&kinds[t].cbs);
	}
}
SYSINIT(xkpi_rcu, SI_SUB_CPU, SI_ORDER_ANY, rcu_init, NULL);

void
linux_rcu_read_lock(unsigned type)
{
	struct xthread *x = xthread(curthread);
	struct rcu_kind *k = &kinds[type];
	u_int i;

	if (x->rcu_nest[type]++ != 0)
		return;
	for (;;) {
		i = k->idx;
		atomic_add_acq_int(&k->count[i], 1);
		if (atomic_load_acq_int(&k->idx) == i)
			break;
		if (atomic_fetchadd_int(&k->count[i], -1) == 1)
			wakeup(&k->count[i]);
	}
	x->rcu_idx[type] = i;
}

void
linux_rcu_read_unlock(unsigned type)
{
	struct xthread *x = xthread(curthread);
	struct rcu_kind *k = &kinds[type];
	u_int i;

	if (x->rcu_nest[type] <= 0)
		panic("xkpi: rcu_read_unlock without rcu_read_lock");
	if (--x->rcu_nest[type] != 0)
		return;
	i = x->rcu_idx[type];
	if (atomic_fetchadd_int(&k->count[i], -1) == 1)
		wakeup(&k->count[i]);
}

bool
linux_rcu_read_lock_held(unsigned type)
{
	return (xthread(curthread)->rcu_nest[type] > 0);
}

void
linux_synchronize_rcu(unsigned type)
{
	struct rcu_kind *k = &kinds[type];
	u_int i;

	if (xthread(curthread)->rcu_nest[type] > 0)
		panic("xkpi: synchronize_rcu inside an RCU read section");
	sx_xlock(&k->gp);
	i = k->idx;
	atomic_store_rel_int(&k->idx, !i);
	/* a reader leaving wakes us; the 1-tick timeout only bounds a missed race on the counter */
	while (atomic_load_acq_int(&k->count[i]) != 0)
		tsleep(&k->count[i], 0, "rcusync", 1);
	sx_xunlock(&k->gp);
}

static void
rcu_cleaner(void *context, int pending)
{
	struct rcu_kind *k = context;
	struct callback_head_x *rcu;
	STAILQ_HEAD(, callback_head_x) tmp;
	struct llist_node *node, *next;
	uintptr_t offset;

	STAILQ_INIT(&tmp);
	llist_for_each_safe(node, next, llist_del_all(&k->cbs)) {
		rcu = container_of(node, struct callback_head_x, node);
		STAILQ_INSERT_HEAD(&tmp, rcu, entry);	/* the llist is newest first */
	}
	linux_synchronize_rcu(k - kinds);
	while ((rcu = STAILQ_FIRST(&tmp)) != NULL) {
		STAILQ_REMOVE_HEAD(&tmp, entry);
		offset = (uintptr_t)rcu->func;
		if (offset < LINUX_KFREE_RCU_OFFSET_MAX)
			kfree((char *)rcu - offset);
		else
			rcu->func((struct rcu_head *)rcu);
	}
}

void
linux_call_rcu(unsigned type, struct rcu_head *context, rcu_callback_t func)
{
	struct callback_head_x *rcu = (struct callback_head_x *)context;

	rcu->func = func;
	llist_add(&rcu->node, &kinds[type].cbs);
	taskqueue_enqueue(linux_irq_work_tq, &kinds[type].task);
}

void
linux_rcu_barrier(unsigned type)
{
	taskqueue_drain(linux_irq_work_tq, &kinds[type].task);
}

int
init_srcu_struct(struct srcu_struct *srcu)
{
	return (0);
}

void
cleanup_srcu_struct(struct srcu_struct *srcu)
{
}

int
srcu_read_lock(struct srcu_struct *srcu)
{
	linux_rcu_read_lock(RCU_TYPE_SLEEPABLE);
	return (0);
}

void
srcu_read_unlock(struct srcu_struct *srcu, int key)
{
	linux_rcu_read_unlock(RCU_TYPE_SLEEPABLE);
}

void
synchronize_srcu(struct srcu_struct *srcu)
{
	linux_synchronize_rcu(RCU_TYPE_SLEEPABLE);
}

void
srcu_barrier(struct srcu_struct *srcu)
{
	linux_rcu_barrier(RCU_TYPE_SLEEPABLE);
}
