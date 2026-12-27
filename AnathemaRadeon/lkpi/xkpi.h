/* SPDX-License-Identifier: MIT */
/* Internal header of the FreeBSD side of the layer (lkpi/): FreeBSD kernel headers plus the XNU bridge. */
#ifndef XKPI_H
#define XKPI_H

#include <sys/param.h>
#include <machine/stdarg.h>
#include <sys/unistd.h>
#include <sys/smp.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/rwlock.h>
#include <sys/proc.h>
#include <sys/sleepqueue.h>
#include <sys/condvar.h>
#include <sys/callout.h>
#include <sys/malloc.h>
#include <sys/kthread.h>
#include <sys/time.h>

#include "../xb/xb.h"

#define XKPI_MAXCPU 64

/* kern_mutex.c/kern_rwlock.c keep these to themselves */
#ifndef mtxlock2mtx
#define mtxlock2mtx(c)	(__containerof(c, struct mtx, mtx_lock))
#endif
#ifndef rwlock2rw
#define rwlock2rw(c)	(__containerof(c, struct rwlock, rw_lock))
#endif

/* our struct thread: FreeBSD's, plus what the layer keeps per XNU thread */
struct xthread {
	struct thread td;		/* first: (struct thread *) and (struct xthread *) are the same pointer */
	uint64_t id;			/* xb_thread_id() */
	struct xthread *hnext;		/* hash chain */
	struct mtx lock;		/* td_lock */
	/* sleepq */
	const void *sq_wchan;
	int sq_queue;
	uint64_t sq_deadline;		/* xb_uptime_ns, 0 = none */
	unsigned long sq_spin;		/* interrupt state of the chain lock this thread holds */
	/* kthread start */
	void (*start_fn)(void *);
	void *start_arg;
	int started;
	int owned;			/* created by kthread_add: freed on kthread_exit */
	/* RCU read sections (lx_rcu.c), per RCU type */
	int rcu_nest[2];
	u_int rcu_idx[2];
} __aligned(64);

static inline struct xthread *
xthread(struct thread *td)
{
	return ((struct xthread *)td);
}

void xkpi_thread_init(void);
uint64_t xkpi_sbt_to_ns(sbintime_t sbt);
void xkpi_printf_flush(void);

/* lock classes in lo_flags (LO_CLASSINDEX), our own numbering */
enum { XKPI_LC_MTX = 1, XKPI_LC_MTX_SPIN = 2, XKPI_LC_SX = 3, XKPI_LC_RW = 4 };
/* releases lock (any of our classes) and returns how to take it again; xkpi_lock_again takes it */
int xkpi_lock_release(struct lock_object *lock);
void xkpi_lock_again(struct lock_object *lock, int how);
int xkpi_lock_owned(struct lock_object *lock);	/* held by this thread (shared: held by someone) */
unsigned long xkpi_jiffies(void);
void xkpi_sleepq_init(void);
void xkpi_callout_init(void);
void xkpi_callout_start(void);

#endif
