/* SPDX-License-Identifier: MIT */
/* Time and callout(9) for FreeBSD code on XNU. The clock is xb_uptime_ns; ticks/jiffies are derived from it on
 * read (no hardclock). Callouts sit in one list sorted by due time and run, one after another, on a kernel
 * thread of their own, like FreeBSD's softclock: a callout with a lock runs with it held, and a callout stopped or
 * reset by someone holding that lock does not run any more. */
#include "xkpi.h"
#include <sys/queue.h>

int hz = 1000;
int tick = 1000000 / 1000;
sbintime_t tick_sbt = SBT_1S / 1000;
volatile int ticks;

/* jiffies start at 1000 so that 0 never means "now" */
#define JIFFIES_BASE 1000

uint64_t
xkpi_sbt_to_ns(sbintime_t sbt)
{
	return (sbt <= 0 ? 0 : sbttons(sbt));
}

unsigned long
xkpi_jiffies(void)
{
	unsigned long j = xb_uptime_ns() / (1000000000ULL / 1000) + JIFFIES_BASE;

	ticks = (int)j;
	return (j);
}

void
binuptime(struct bintime *bt)
{
	*bt = sbttobt(nstosbt(xb_uptime_ns()));
}

void
getbinuptime(struct bintime *bt)
{
	binuptime(bt);
}

void
nanouptime(struct timespec *ts)
{
	uint64_t ns = xb_uptime_ns();

	ts->tv_sec = ns / 1000000000ULL;
	ts->tv_nsec = ns % 1000000000ULL;
}

void
getnanouptime(struct timespec *ts)
{
	nanouptime(ts);
}

void
microuptime(struct timeval *tv)
{
	uint64_t ns = xb_uptime_ns();

	tv->tv_sec = ns / 1000000000ULL;
	tv->tv_usec = (ns % 1000000000ULL) / 1000;
}

void
getmicrouptime(struct timeval *tv)
{
	microuptime(tv);
}

void
nanotime(struct timespec *ts)
{
	uint64_t ns = xb_realtime_ns();

	ts->tv_sec = ns / 1000000000ULL;
	ts->tv_nsec = ns % 1000000000ULL;
}

void
getnanotime(struct timespec *ts)
{
	nanotime(ts);
}

void
microtime(struct timeval *tv)
{
	uint64_t ns = xb_realtime_ns();

	tv->tv_sec = ns / 1000000000ULL;
	tv->tv_usec = (ns % 1000000000ULL) / 1000;
}

void
getmicrotime(struct timeval *tv)
{
	microtime(tv);
}

void
timevaladd(struct timeval *t1, const struct timeval *t2)
{
	t1->tv_sec += t2->tv_sec;
	t1->tv_usec += t2->tv_usec;
	if (t1->tv_usec >= 1000000) {
		t1->tv_sec++;
		t1->tv_usec -= 1000000;
	}
}

void
timevalsub(struct timeval *t1, const struct timeval *t2)
{
	t1->tv_sec -= t2->tv_sec;
	t1->tv_usec -= t2->tv_usec;
	if (t1->tv_usec < 0) {
		t1->tv_sec--;
		t1->tv_usec += 1000000;
	}
}

/* ---- callout ---- */

static TAILQ_HEAD(, callout) cq = TAILQ_HEAD_INITIALIZER(cq);
static struct mtx cq_lock;
static struct callout *cq_curr;		/* running now */
static int cq_curr_cancelled;		/* stopped/reset by the holder of its lock while it waited for the lock */
static int cq_started;

static void
callout_thread(void *arg)
{
	struct callout *c;
	struct lock_object *lock;
	void (*func)(void *);
	void *farg;
	sbintime_t now;
	int how = 0, iflags, cancelled;

	mtx_lock(&cq_lock);
	for (;;) {
		c = TAILQ_FIRST(&cq);
		if (c == NULL) {
			msleep(&cq, &cq_lock, 0, "callout", 0);
			continue;
		}
		now = sbinuptime();
		if (c->c_time > now) {
			msleep_sbt(&cq, &cq_lock, 0, "callout", c->c_time - now, 0, 0);
			continue;
		}
		TAILQ_REMOVE(&cq, c, c_links.tqe);
		c->c_iflags &= ~CALLOUT_PENDING;
		func = c->c_func;
		farg = c->c_arg;
		lock = c->c_lock;
		iflags = c->c_iflags;
		cq_curr = c;
		cq_curr_cancelled = 0;
		mtx_unlock(&cq_lock);
		cancelled = 0;
		if (lock != NULL) {
			how = LO_CLASSINDEX(lock) == XKPI_LC_MTX || LO_CLASSINDEX(lock) == XKPI_LC_MTX_SPIN ? 0 :
			    (iflags & CALLOUT_SHAREDLOCK) ? 2 : 1;
			xkpi_lock_again(lock, how);
			mtx_lock(&cq_lock);
			cancelled = cq_curr_cancelled;
			mtx_unlock(&cq_lock);
		}
		if (!cancelled)
			func(farg);
		if (lock != NULL && (cancelled || !(iflags & CALLOUT_RETURNUNLOCKED)))
			xkpi_lock_release(lock);
		mtx_lock(&cq_lock);
		cq_curr = NULL;
		wakeup(&cq_curr);
	}
}

void
xkpi_callout_init(void)
{
	mtx_init(&cq_lock, "callout", NULL, MTX_DEF);
}

void
xkpi_callout_start(void)
{
	if (kthread_add(callout_thread, NULL, NULL, NULL, 0, 0, "xkpi callout") != 0)
		panic("xkpi: no callout thread");
	cq_started = 1;
}

static void
callout_setup(struct callout *c, struct lock_object *lock, int iflags)
{
	bzero(c, sizeof(*c));
	c->c_lock = lock;
	c->c_iflags = iflags & (CALLOUT_RETURNUNLOCKED | CALLOUT_SHAREDLOCK);
	c->c_cpu = 0;
}

void
callout_init(struct callout *c, int mpsafe)
{
	callout_setup(c, mpsafe ? NULL : &Giant.lock_object, 0);
}

void
_callout_init_lock(struct callout *c, struct lock_object *lock, int flags)
{
	callout_setup(c, lock, flags);
}

/* the caller holds cq_lock; 1 when a pending (or waiting-for-its-lock) run was cancelled */
static int
callout_unqueue(struct callout *c)
{
	if (c->c_iflags & CALLOUT_PENDING) {
		TAILQ_REMOVE(&cq, c, c_links.tqe);
		c->c_iflags &= ~CALLOUT_PENDING;
		return (1);
	}
	if (cq_curr == c && c->c_lock != NULL && !cq_curr_cancelled && xkpi_lock_owned(c->c_lock)) {
		cq_curr_cancelled = 1;
		return (1);
	}
	return (0);
}

int
callout_reset_sbt_on(struct callout *c, sbintime_t sbt, sbintime_t prec, void (*func)(void *), void *arg,
    int cpu, int flags)
{
	struct callout *n;
	int cancelled;

	if (!cq_started)
		panic("xkpi: callout before the callout thread runs");
	mtx_lock(&cq_lock);
	cancelled = callout_unqueue(c);
	c->c_time = (flags & C_ABSOLUTE) ? sbt : sbinuptime() + (sbt > 0 ? sbt : 0);
	c->c_precision = prec;
	c->c_func = func;
	c->c_arg = arg;
	c->c_iflags |= CALLOUT_PENDING;
	c->c_flags |= CALLOUT_ACTIVE;
	TAILQ_FOREACH(n, &cq, c_links.tqe)
		if (n->c_time > c->c_time)
			break;
	if (n != NULL)
		TAILQ_INSERT_BEFORE(n, c, c_links.tqe);
	else
		TAILQ_INSERT_TAIL(&cq, c, c_links.tqe);
	if (TAILQ_FIRST(&cq) == c)
		wakeup(&cq);
	mtx_unlock(&cq_lock);
	return (cancelled);
}

int
callout_schedule_on(struct callout *c, int to_ticks, int cpu)
{
	return (callout_reset_on(c, to_ticks, c->c_func, c->c_arg, cpu));
}

int
callout_schedule(struct callout *c, int to_ticks)
{
	return (callout_schedule_on(c, to_ticks, -1));
}

/* 1: was pending and is stopped; 0: runs now and could not be stopped; -1: neither (FreeBSD's values) */
int
_callout_stop_safe(struct callout *c, int flags)
{
	int r;

	mtx_lock(&cq_lock);
	if (callout_unqueue(c))
		r = 1;
	else
		r = cq_curr == c ? 0 : -1;
	c->c_flags &= ~CALLOUT_ACTIVE;
	if (flags & CS_DRAIN)
		while (cq_curr == c)
			msleep(&cq_curr, &cq_lock, 0, "codrain", 0);
	mtx_unlock(&cq_lock);
	return (r);
}
