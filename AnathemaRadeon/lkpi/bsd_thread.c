/* SPDX-License-Identifier: MIT */
/* curthread, per-CPU data, kernel threads and critical sections of FreeBSD on XNU threads.
 * Every XNU thread that runs FreeBSD/Linux code gets a struct thread (struct xthread) the first time it asks
 * for curthread; it is found again by XNU's thread id, which is never reused. */
#include "xkpi.h"
#include <sys/pcpu.h>
#include <sys/sched.h>
#include <sys/ucred.h>
#include <machine/cpufunc.h>

#define HASH 256

static struct xthread *threads[HASH];
static void *threads_spin;
static struct pcpu pcpus[XKPI_MAXCPU];
static struct proc proc0;
static struct ucred cred0;	/* uid 0, for current_euid() */

int mp_ncpus = 1, mp_ncores = 1;
u_int mp_maxid = 0;
cpuset_t all_cpus;
int cold = 0;
int kdb_active = 0;
const char *panicstr = NULL;
int bootverbose = 0;

static unsigned
hash(uint64_t id)
{
	return ((unsigned)(id ^ (id >> 8) ^ (id >> 16)) % HASH);
}

void
xkpi_thread_init(void)
{
	int i;

	threads_spin = xb_spin_new();
	mp_ncpus = xb_ncpus();
	if (mp_ncpus > XKPI_MAXCPU)
		mp_ncpus = XKPI_MAXCPU;
	mp_ncores = mp_ncpus;
	mp_maxid = mp_ncpus - 1;
	for (i = 0; i < XKPI_MAXCPU; i++)
		pcpus[i].pc_cpuid = i;
	CPU_ZERO(&all_cpus);
	for (i = 0; i < mp_ncpus; i++)
		CPU_SET(i, &all_cpus);
	proc0.p_pid = 0;
	strlcpy(proc0.p_comm, "anathema-radeon", sizeof(proc0.p_comm));
}

struct pcpu *
xkpi_pcpu(void)
{
	int cpu = xb_cpu();

	return (&pcpus[cpu < XKPI_MAXCPU ? cpu : 0]);
}

#define XTHREAD_BYTES (1ul << flsl(sizeof(struct xthread) - 1))

static struct xthread *
xthread_new(uint64_t id)
{
	struct xthread *x;

	x = xb_alloc(XTHREAD_BYTES, 1);	/* a power of two: aligned by xb_alloc's rule, whatever zone it comes from */
	if (x == NULL)
		return (NULL);
	if ((uintptr_t)x & 63)	/* the lock words keep flags in the owner pointer's low bits */
		xb_panic("xkpi: struct thread not 64-byte aligned");
	x->id = id;
	x->td.td_tid = (lwpid_t)(id & 0x7fffffff);
	x->td.td_proc = &proc0;
	x->td.td_ucred = &cred0;
	mtx_init(&x->lock, "xkpi td_lock", NULL, MTX_SPIN);
	x->td.td_lock = &x->lock;
	snprintf(x->td.td_name, sizeof(x->td.td_name), "xnu%llu", (unsigned long long)id);
	return (x);
}

static void
xthread_insert(struct xthread *x)
{
	unsigned long s = xb_spin_lock(threads_spin);

	x->hnext = threads[hash(x->id)];
	threads[hash(x->id)] = x;
	xb_spin_unlock(threads_spin, s);
}

static void
xthread_remove(struct xthread *x)
{
	struct xthread **p;
	unsigned long s = xb_spin_lock(threads_spin);

	for (p = &threads[hash(x->id)]; *p != NULL; p = &(*p)->hnext)
		if (*p == x) {
			*p = x->hnext;
			break;
		}
	xb_spin_unlock(threads_spin, s);
}

struct thread *
xkpi_curthread(void)
{
	uint64_t id = xb_thread_id();
	struct xthread *x;
	unsigned long s;

	s = xb_spin_lock(threads_spin);
	for (x = threads[hash(id)]; x != NULL; x = x->hnext)
		if (x->id == id)
			break;
	xb_spin_unlock(threads_spin, s);
	if (x != NULL)
		return (&x->td);
	/* first time on this thread. The layer asks for curthread before it turns interrupts off (spinlock_enter,
	 * sleepq_lock), so a thread that only ever runs our code with interrupts off would panic in xb_alloc. */
	x = xthread_new(id);
	if (x == NULL)
		xb_panic("xkpi: no memory for a struct thread");
	xthread_insert(x);
	return (&x->td);
}

/* the thread a kthread_add with RFSTOPPED made runs from here once sched_add starts it */
static void
kthread_trampoline(void *arg)
{
	struct xthread *x = arg;

	x->id = xb_thread_id();
	xthread_insert(x);
	x->start_fn(x->start_arg);
	kthread_exit();
}

static int
xthread_run(struct xthread *x)
{
	if (x->started)
		return (0);
	x->started = 1;
	return (xb_thread_start(kthread_trampoline, x, x->td.td_name) == 0 ? 0 : ENOMEM);
}

int
kthread_add(void (*func)(void *), void *arg, struct proc *p, struct thread **newtdp, int flags, int pages,
    const char *fmt, ...)
{
	struct xthread *x;
	va_list ap;

	x = xthread_new(0);
	if (x == NULL)
		return (ENOMEM);
	x->owned = 1;
	x->start_fn = func;
	x->start_arg = arg;
	va_start(ap, fmt);
	vsnprintf(x->td.td_name, sizeof(x->td.td_name), fmt, ap);
	va_end(ap);
	if (newtdp != NULL)
		*newtdp = &x->td;
	if (flags & RFSTOPPED)
		return (0);
	return (xthread_run(x));
}

void xkpi_thread_exit_hook(struct thread *td);

void
kthread_exit(void)
{
	struct xthread *x = xthread(curthread);

	xkpi_thread_exit_hook(&x->td);	/* drops the Linux task_struct, if any */
	xthread_remove(x);
	if (x->owned) {
		mtx_destroy(&x->lock);
		xb_free(x, XTHREAD_BYTES);
	}
	xb_thread_exit();
}

/* a thread of a user process that leaves our code (xkpi_gate.c's callers): it may never come back, so nothing of it stays */
void
xkpi_thread_release(void)
{
	struct xthread *x = xthread(curthread);

	if (x->owned || x->td.td_critnest != 0)
		panic("xkpi: thread released inside a critical section, or not a visitor");
	xkpi_thread_exit_hook(&x->td);
	xthread_remove(x);
	mtx_destroy(&x->lock);
	xb_free(x, XTHREAD_BYTES);
}

/* the scheduler: a stopped kthread starts when it is added; priorities stay XNU's */
void
sched_add(struct thread *td, int flags)
{
	if (xthread_run(xthread(td)) != 0)
		xb_panic("xkpi: sched_add could not start a kernel thread");
	if (!(flags & SRQ_HOLDTD))	/* called with the thread locked; drops the lock unless told to hold it */
		thread_unlock(td);
}

void
sched_prio(struct thread *td, u_char prio)
{
	td->td_priority = prio;
}

void
thread_lock_flags_(struct thread *td, int opts, const char *file, int line)
{
	__mtx_lock_spin_flags(&td->td_lock->mtx_lock, opts, file, line);
}

void
sched_relinquish(struct thread *td)
{
	xb_yield();
}

bool scheduler_stopped;

void
tdsignal(struct thread *td, int sig)
{
	/* no signals reach kernel threads here */
}

/* critical sections disable preemption; spinlock sections (local_irq_save) also interrupts */
void
critical_enter_KBI(void)
{
	xb_preempt_disable();
	curthread->td_critnest++;
}

void
critical_exit_KBI(void)
{
	curthread->td_critnest--;
	xb_preempt_enable();
}

void
spinlock_enter(void)
{
	struct thread *td = curthread;

	if (td->td_md.md_spinlock_count == 0) {
		unsigned long s = xb_intr_disable();

		td->td_md.md_spinlock_count = 1;
		td->td_md.md_saved_flags = s;
		critical_enter_KBI();
	} else
		td->td_md.md_spinlock_count++;
}

void
spinlock_exit(void)
{
	struct thread *td = curthread;

	if (--td->td_md.md_spinlock_count == 0) {
		register_t s = td->td_md.md_saved_flags;

		critical_exit_KBI();
		xb_intr_restore(s);
	}
}
