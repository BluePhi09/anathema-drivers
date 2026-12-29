/* SPDX-License-Identifier: MIT */
/* FreeBSD's locks and sleeping on XNU: mtx, sx, rwlock, cv, sleep/wakeup and sleepqueue(9).
 * The lock words keep FreeBSD's encoding (owner thread pointer plus flag bits, sharer count), so the inline
 * macros of the headers (mtx_owned, sx_xlocked, ...) still read them right. Contention spins briefly, then sleeps
 * on the lock word through XNU's assert_wait/thread_block (xb_wait_*); a release with the waiter bit set wakes all
 * sleepers, who race again. Spin mutexes (MTX_SPIN) are sleep mutexes here: nothing runs at interrupt level,
 * the interrupt handler is a thread (xb_irq_register). */
#include "xkpi.h"
#include <sys/sched.h>
#include <machine/cpu.h>

struct mtx Giant;

#define SPINS 2000

_Static_assert(SX_LOCK_SHARED == RW_LOCK_READ && SX_LOCK_SHARED_WAITERS == RW_LOCK_READ_WAITERS &&
    SX_LOCK_EXCLUSIVE_WAITERS == RW_LOCK_WRITE_WAITERS && SX_LOCK_RECURSED == RW_LOCK_WRITER_RECURSED &&
    SX_SHARERS_SHIFT == RW_READERS_SHIFT, "sx and rw share one implementation");

/* sleeps until *w differs from v or a release woke us */
static void
word_wait(volatile uintptr_t *w, uintptr_t v)
{
	xb_wait_prepare((const void *)w, 0);
	if (*w != v) {
		xb_wait_cancel();
		return;
	}
	xb_wait_block();
}

static void
word_wake(volatile uintptr_t *w)
{
	xb_wakeup((const void *)w, 0);
}

static void
xlock_init(struct lock_object *lo, const char *name, int class, int recursable)
{
	lo->lo_name = name;
	lo->lo_flags = LO_INITIALIZED | (class << LO_CLASSSHIFT) | (recursable ? LO_RECURSABLE : 0);
	lo->lo_data = 0;
	lo->lo_witness = NULL;
}

/* ---- mtx ---- */

void
_mtx_init(volatile uintptr_t *c, const char *name, const char *type, int opts)
{
	struct mtx *m = mtxlock2mtx(c);

	xlock_init(&m->lock_object, name, (opts & MTX_SPIN) ? XKPI_LC_MTX_SPIN : XKPI_LC_MTX, opts & MTX_RECURSE);
	m->mtx_lock = MTX_UNOWNED;
}

void
_mtx_destroy(volatile uintptr_t *c)
{
	struct mtx *m = mtxlock2mtx(c);

	/* FreeBSD lets the owner destroy a mutex it holds (taskqueue_free does) */
	if (m->mtx_lock != MTX_UNOWNED && lv_mtx_owner(m->mtx_lock) != curthread)
		panic("xkpi: destroying mutex %s held by another thread (%#lx)", m->lock_object.lo_name,
		    (u_long)m->mtx_lock);
	m->mtx_lock = MTX_DESTROYED;
	m->lock_object.lo_flags &= ~LO_INITIALIZED;
}

void
mtx_sysinit(const void *arg)
{
	const struct mtx_args *a = arg;

	mtx_init((struct mtx *)a->ma_mtx, a->ma_desc, NULL, a->ma_opts);
}

static int
mtx_get(struct mtx *m, int try)
{
	uintptr_t tid = (uintptr_t)curthread, v;
	int spins = 0;

	for (;;) {
		v = MTX_UNOWNED;
		if (atomic_fcmpset_acq_ptr(&m->mtx_lock, &v, tid))
			return (1);
		if ((v & ~MTX_FLAGMASK) == tid) {
			if (try && !(m->lock_object.lo_flags & LO_RECURSABLE))
				return (0);	/* as _mtx_trylock_flags_ does */
			if (!(m->lock_object.lo_flags & LO_RECURSABLE))
				panic("xkpi: recursed on non-recursive mutex %s", m->lock_object.lo_name);
			m->mtx_recurse++;
			atomic_set_ptr(&m->mtx_lock, MTX_RECURSED);
			return (1);
		}
		if (v == MTX_DESTROYED)
			panic("xkpi: locking destroyed mutex %s", m->lock_object.lo_name);
		if (try)
			return (0);
		if (spins++ < SPINS) {
			cpu_spinwait();
			continue;
		}
		if (!(v & MTX_WAITERS)) {
			if (!atomic_fcmpset_ptr(&m->mtx_lock, &v, v | MTX_WAITERS))
				continue;
			v |= MTX_WAITERS;
		}
		word_wait(&m->mtx_lock, v);
	}
}

/* the return addresses up the frame pointer chain, as numbers (%p is hidden in this log): symbolize.py names them with
 * the kext's load address from the backtrace that follows the panic */
static void
print_callers(const struct mtx *m)
{
	const uintptr_t *fp = __builtin_frame_address(0);
	int i;

	printf("xkpi: mutex %#lx word %#lx flags %#x, thread %#lx, callers:", (u_long)m, (u_long)m->mtx_lock,
	    m->lock_object.lo_flags, (u_long)curthread);
	for (i = 0; i < 8 && ((uintptr_t)fp >> 47) == 0x1ffff && ((uintptr_t)fp & 7) == 0; i++) {
		printf(" %#lx", (u_long)fp[1]);
		if (fp[0] <= (uintptr_t)fp || fp[0] - (uintptr_t)fp > 0x4000)
			break;
		fp = (const uintptr_t *)fp[0];
	}
	printf("\n");
}

static void
mtx_put(struct mtx *m)
{
	uintptr_t v = m->mtx_lock;

	if (lv_mtx_owner(v) != curthread)
		print_callers(m);
	if (lv_mtx_owner(v) != curthread)
		panic("xkpi: unlocking mutex %s held by %p", m->lock_object.lo_name, lv_mtx_owner(v));
	if (v & MTX_RECURSED) {
		if (--m->mtx_recurse == 0)
			atomic_clear_ptr(&m->mtx_lock, MTX_RECURSED);
		return;
	}
	v = atomic_swap_ptr(&m->mtx_lock, MTX_UNOWNED);
	if (v & MTX_WAITERS)
		word_wake(&m->mtx_lock);
}

void
__mtx_lock_flags(volatile uintptr_t *c, int opts, const char *file, int line)
{
	mtx_get(mtxlock2mtx(c), 0);
}

void
__mtx_unlock_flags(volatile uintptr_t *c, int opts, const char *file, int line)
{
	mtx_put(mtxlock2mtx(c));
}

void
__mtx_lock_spin_flags(volatile uintptr_t *c, int opts, const char *file, int line)
{
	mtx_get(mtxlock2mtx(c), 0);
}

void
__mtx_unlock_spin_flags(volatile uintptr_t *c, int opts, const char *file, int line)
{
	mtx_put(mtxlock2mtx(c));
}

int
_mtx_trylock_flags_(volatile uintptr_t *c, int opts, const char *file, int line)
{
	return (mtx_get(mtxlock2mtx(c), 1));
}

int
__mtx_trylock_spin_flags(volatile uintptr_t *c, int opts, const char *file, int line)
{
	return (mtx_get(mtxlock2mtx(c), 1));
}

/* ---- sx and rwlock: one word, same encoding ---- */

#define RWW_UNLOCKED	SX_LOCK_UNLOCKED
#define RWW_SHARED	SX_LOCK_SHARED
#define RWW_WAITERS	(SX_LOCK_SHARED_WAITERS | SX_LOCK_EXCLUSIVE_WAITERS)
#define RWW_ONE		SX_ONE_SHARER

static int
rww_xlock(volatile uintptr_t *w, struct lock_object *lo, int try)
{
	uintptr_t tid = (uintptr_t)curthread, v;
	int spins = 0;

	for (;;) {
		v = RWW_UNLOCKED;
		if (atomic_fcmpset_acq_ptr(w, &v, tid))
			return (1);
		if (!(v & RWW_SHARED) && SX_OWNER(v) == tid) {
			if (try && !(lo->lo_flags & LO_RECURSABLE))
				return (0);	/* as sx_try_xlock does: TTM tries buffers whose lock it holds */
			if (!(lo->lo_flags & LO_RECURSABLE))
				panic("xkpi: recursed on non-recursive lock %s", lo->lo_name);
			lo->lo_data++;
			atomic_set_ptr(w, SX_LOCK_RECURSED);
			return (1);
		}
		if (v == SX_LOCK_DESTROYED)
			panic("xkpi: locking destroyed lock %s", lo->lo_name);
		if (try)
			return (0);
		if (spins++ < SPINS) {
			cpu_spinwait();
			continue;
		}
		if (!(v & SX_LOCK_EXCLUSIVE_WAITERS)) {
			if (!atomic_fcmpset_ptr(w, &v, v | SX_LOCK_EXCLUSIVE_WAITERS))
				continue;
			v |= SX_LOCK_EXCLUSIVE_WAITERS;
		}
		word_wait(w, v);
	}
}

/* readers never wait for waiting writers: a thread that holds the lock shared may take it shared again (FreeBSD
 * allows it), which writer preference would deadlock */
static int
rww_slock(volatile uintptr_t *w, struct lock_object *lo, int try)
{
	uintptr_t v;
	int spins = 0;

	for (;;) {
		v = *w;
		if (v & RWW_SHARED) {
			if (v == SX_LOCK_DESTROYED)
				panic("xkpi: locking destroyed lock %s", lo->lo_name);
			if (atomic_fcmpset_acq_ptr(w, &v, v + RWW_ONE))
				return (1);
			continue;
		}
		if (try)
			return (0);
		if (spins++ < SPINS) {
			cpu_spinwait();
			continue;
		}
		if (!(v & SX_LOCK_SHARED_WAITERS)) {
			if (!atomic_fcmpset_ptr(w, &v, v | SX_LOCK_SHARED_WAITERS))
				continue;
			v |= SX_LOCK_SHARED_WAITERS;
		}
		word_wait(w, v);
	}
}

static void
rww_xunlock(volatile uintptr_t *w, struct lock_object *lo)
{
	uintptr_t v = *w;

	if ((v & RWW_SHARED) || SX_OWNER(v) != (uintptr_t)curthread)
		panic("xkpi: unlocking %s, not held exclusively (%#lx)", lo->lo_name, (u_long)v);
	if (v & SX_LOCK_RECURSED) {
		if (--lo->lo_data == 0)
			atomic_clear_ptr(w, SX_LOCK_RECURSED);
		return;
	}
	v = atomic_swap_ptr(w, RWW_UNLOCKED);
	if (v & RWW_WAITERS)
		word_wake(w);
}

static void
rww_sunlock(volatile uintptr_t *w, struct lock_object *lo)
{
	uintptr_t v = *w;

	for (;;) {
		if (!(v & RWW_SHARED) || SX_SHARERS(v) == 0)
			panic("xkpi: unlocking %s, not held shared (%#lx)", lo->lo_name, (u_long)v);
		if (SX_SHARERS(v) == 1) {
			if (atomic_fcmpset_rel_ptr(w, &v, RWW_UNLOCKED)) {
				if (v & RWW_WAITERS)
					word_wake(w);
				return;
			}
			continue;
		}
		if (atomic_fcmpset_rel_ptr(w, &v, v - RWW_ONE))
			return;
	}
}

/* shared (the only sharer) to exclusive, without letting go */
static int
rww_try_upgrade(volatile uintptr_t *w)
{
	uintptr_t v = *w;

	while ((v & RWW_SHARED) && SX_SHARERS(v) == 1)
		if (atomic_fcmpset_acq_ptr(w, &v, (uintptr_t)curthread | (v & RWW_WAITERS)))
			return (1);
	return (0);
}

static void
rww_downgrade(volatile uintptr_t *w)
{
	uintptr_t v = *w;

	while (!atomic_fcmpset_rel_ptr(w, &v, RWW_SHARED | RWW_ONE | (v & SX_LOCK_EXCLUSIVE_WAITERS)))
		;
	if (v & SX_LOCK_SHARED_WAITERS)
		word_wake(w);
}

void
sx_init_flags(struct sx *sx, const char *description, int opts)
{
	xlock_init(&sx->lock_object, description, XKPI_LC_SX, opts & SX_RECURSE);
	sx->sx_lock = RWW_UNLOCKED;
}

void
sx_destroy(struct sx *sx)
{
	if (sx->sx_lock != RWW_UNLOCKED)
		panic("xkpi: destroying held sx %s", sx->lock_object.lo_name);
	sx->sx_lock = SX_LOCK_DESTROYED;
	sx->lock_object.lo_flags &= ~LO_INITIALIZED;
}

void
sx_sysinit(const void *arg)
{
	const struct sx_args *a = arg;

	sx_init_flags(a->sa_sx, a->sa_desc, a->sa_flags);
}

int
_sx_xlock(struct sx *sx, int opts, const char *file, int line)
{
	rww_xlock(&sx->sx_lock, &sx->lock_object, 0);
	return (0);
}

int
_sx_slock(struct sx *sx, int opts, const char *file, int line)
{
	rww_slock(&sx->sx_lock, &sx->lock_object, 0);
	return (0);
}

int
sx_try_xlock_(struct sx *sx, const char *file, int line)
{
	return (rww_xlock(&sx->sx_lock, &sx->lock_object, 1));
}

int
sx_try_slock_(struct sx *sx, const char *file, int line)
{
	return (rww_slock(&sx->sx_lock, &sx->lock_object, 1));
}

void
_sx_xunlock(struct sx *sx, const char *file, int line)
{
	rww_xunlock(&sx->sx_lock, &sx->lock_object);
}

void
_sx_sunlock(struct sx *sx, const char *file, int line)
{
	rww_sunlock(&sx->sx_lock, &sx->lock_object);
}

int
sx_try_upgrade_(struct sx *sx, const char *file, int line)
{
	return (rww_try_upgrade(&sx->sx_lock));
}

void
sx_downgrade_(struct sx *sx, const char *file, int line)
{
	rww_downgrade(&sx->sx_lock);
}

void
_rw_init_flags(volatile uintptr_t *c, const char *name, int opts)
{
	struct rwlock *rw = rwlock2rw(c);

	xlock_init(&rw->lock_object, name, XKPI_LC_RW, opts & RW_RECURSE);
	rw->rw_lock = RWW_UNLOCKED;
}

void
_rw_destroy(volatile uintptr_t *c)
{
	struct rwlock *rw = rwlock2rw(c);

	rw->rw_lock = RW_DESTROYED;
	rw->lock_object.lo_flags &= ~LO_INITIALIZED;
}

void
rw_sysinit(const void *arg)
{
	const struct rw_args *a = arg;

	rw_init_flags((struct rwlock *)a->ra_rw, a->ra_desc, a->ra_flags);
}

void
_rw_wlock_cookie(volatile uintptr_t *c, const char *file, int line)
{
	rww_xlock(c, &rwlock2rw(c)->lock_object, 0);
}

int
__rw_try_wlock(volatile uintptr_t *c, const char *file, int line)
{
	return (rww_xlock(c, &rwlock2rw(c)->lock_object, 1));
}

void
_rw_wunlock_cookie(volatile uintptr_t *c, const char *file, int line)
{
	rww_xunlock(c, &rwlock2rw(c)->lock_object);
}

void
__rw_rlock(volatile uintptr_t *c, const char *file, int line)
{
	rww_slock(c, &rwlock2rw(c)->lock_object, 0);
}

int
__rw_try_rlock(volatile uintptr_t *c, const char *file, int line)
{
	return (rww_slock(c, &rwlock2rw(c)->lock_object, 1));
}

void
_rw_runlock_cookie(volatile uintptr_t *c, const char *file, int line)
{
	rww_sunlock(c, &rwlock2rw(c)->lock_object);
}

int
__rw_try_upgrade(volatile uintptr_t *c, const char *file, int line)
{
	return (rww_try_upgrade(c));
}

void
__rw_downgrade(volatile uintptr_t *c, const char *file, int line)
{
	rww_downgrade(c);
}

int
_rw_wowned(const volatile uintptr_t *c)
{
	uintptr_t v = *c;

	return (!(v & RWW_SHARED) && SX_OWNER(v) == (uintptr_t)curthread);
}

/* ---- lock classes for sleeping with an interlock: 0 mutex, 1 exclusive, 2 shared ---- */

int
xkpi_lock_release(struct lock_object *lo)
{
	volatile uintptr_t *w;

	switch (LO_CLASSINDEX(lo)) {
	case XKPI_LC_MTX:
	case XKPI_LC_MTX_SPIN:
		mtx_put((struct mtx *)lo);
		return (0);
	case XKPI_LC_SX:
		w = &((struct sx *)lo)->sx_lock;
		break;
	case XKPI_LC_RW:
		w = &((struct rwlock *)lo)->rw_lock;
		break;
	default:
		panic("xkpi: sleeping with lock %s of unknown class %#x", lo->lo_name, lo->lo_flags);
	}
	if (*w & RWW_SHARED) {
		rww_sunlock(w, lo);
		return (2);
	}
	rww_xunlock(w, lo);
	return (1);
}

int
xkpi_lock_owned(struct lock_object *lo)
{
	uintptr_t v;

	switch (LO_CLASSINDEX(lo)) {
	case XKPI_LC_MTX:
	case XKPI_LC_MTX_SPIN:
		return (lv_mtx_owner(((struct mtx *)lo)->mtx_lock) == curthread);
	case XKPI_LC_SX:
		v = ((struct sx *)lo)->sx_lock;
		break;
	default:
		v = ((struct rwlock *)lo)->rw_lock;
		break;
	}
	return ((v & RWW_SHARED) ? SX_SHARERS(v) != 0 : SX_OWNER(v) == (uintptr_t)curthread);
}

void
xkpi_lock_again(struct lock_object *lo, int how)
{
	volatile uintptr_t *w;

	if (how == 0) {
		mtx_get((struct mtx *)lo, 0);
		return;
	}
	w = LO_CLASSINDEX(lo) == XKPI_LC_SX ? &((struct sx *)lo)->sx_lock : &((struct rwlock *)lo)->rw_lock;
	if (how == 2)
		rww_slock(w, lo, 0);
	else
		rww_xlock(w, lo, 0);
}

/* ---- sleepqueue(9): a chain spin lock per hash bucket; the sleepers are on XNU wait queues ---- */

#define SQ_CHAINS	128
#define SQ_SLOTS	16

struct sq_slot {
	const void *wchan;
	u_int count[2];
};

struct sq_chain {
	void *spin;
	struct sq_slot slot[SQ_SLOTS];
};

static struct sq_chain chains[SQ_CHAINS];

void
xkpi_sleepq_init(void)
{
	int i;

	for (i = 0; i < SQ_CHAINS; i++)
		chains[i].spin = xb_spin_new();
	mtx_init(&Giant, "Giant", NULL, MTX_DEF | MTX_RECURSE);
}

static struct sq_chain *
chain_of(const void *w)
{
	uintptr_t h = (uintptr_t)w;

	return (&chains[(h ^ (h >> 7) ^ (h >> 13)) % SQ_CHAINS]);
}

/* the XNU event for a wait channel and queue: the top bits flipped, so it never equals a lock word's address */
static const void *
sq_event(const void *w, int queue)
{
	return ((const void *)((uintptr_t)w ^ ((uintptr_t)(queue + 1) << 62)));
}

static struct sq_slot *
sq_slot(struct sq_chain *c, const void *w, int create)
{
	struct sq_slot *free = NULL;
	int i;

	for (i = 0; i < SQ_SLOTS; i++) {
		if (c->slot[i].wchan == w)
			return (&c->slot[i]);
		if (free == NULL && c->slot[i].wchan == NULL)
			free = &c->slot[i];
	}
	if (!create)
		return (NULL);
	if (free == NULL)
		xb_panic("xkpi: sleepqueue chain full");
	free->wchan = w;
	return (free);
}

void
sleepq_lock(const void *wchan)
{
	struct xthread *x = xthread(curthread);

	x->sq_spin = xb_spin_lock(chain_of(wchan)->spin);
}

void
sleepq_release(const void *wchan)
{
	xb_spin_unlock(chain_of(wchan)->spin, xthread(curthread)->sq_spin);
}

void
sleepq_add(const void *wchan, struct lock_object *lock, const char *wmesg, int flags, int queue)
{
	struct thread *td = curthread;
	struct xthread *x = xthread(td);

	x->sq_wchan = wchan;
	x->sq_queue = queue;
	x->sq_deadline = 0;
	sq_slot(chain_of(wchan), wchan, 1)->count[queue]++;
	td->td_wchan = wchan;
	td->td_wmesg = wmesg;
}

void
sleepq_set_timeout_sbt(const void *wchan, sbintime_t sbt, sbintime_t pr, int flags)
{
	struct xthread *x = xthread(curthread);

	x->sq_deadline = (flags & C_ABSOLUTE) ? xkpi_sbt_to_ns(sbt) : xb_uptime_ns() + xkpi_sbt_to_ns(sbt);
	if (x->sq_deadline == 0)
		x->sq_deadline = 1;
}

/* called with the chain locked; returns with it released */
static int
sq_block(const void *wchan)
{
	struct thread *td = curthread;
	struct xthread *x = xthread(td);
	struct sq_chain *c = chain_of(wchan);
	struct sq_slot *s;
	unsigned long st;
	int r;

	xb_wait_prepare(sq_event(wchan, x->sq_queue), x->sq_deadline);
	xb_spin_unlock(c->spin, x->sq_spin);
	r = xb_wait_block();
	st = xb_spin_lock(c->spin);
	s = sq_slot(c, wchan, 0);
	if (s != NULL && --s->count[x->sq_queue] == 0 && s->count[!x->sq_queue] == 0)
		s->wchan = NULL;
	xb_spin_unlock(c->spin, st);
	x->sq_wchan = NULL;
	x->sq_deadline = 0;
	td->td_wchan = NULL;
	td->td_wmesg = NULL;
	return (r);
}

void
sleepq_wait(const void *wchan, int pri)
{
	sq_block(wchan);
}

int
sleepq_wait_sig(const void *wchan, int pri)
{
	sq_block(wchan);
	return (0);
}

int
sleepq_timedwait(const void *wchan, int pri)
{
	return (sq_block(wchan) == XB_TIMEDOUT ? EWOULDBLOCK : 0);
}

int
sleepq_timedwait_sig(const void *wchan, int pri)
{
	return (sleepq_timedwait(wchan, pri));
}

void
sleepq_signal(const void *wchan, int flags, int pri, int queue)
{
	xb_wakeup(sq_event(wchan, queue), 1);
}

void
sleepq_broadcast(const void *wchan, int flags, int pri, int queue)
{
	xb_wakeup(sq_event(wchan, queue), 0);
}

u_int
sleepq_sleepcnt(const void *wchan, int queue)
{
	struct sq_slot *s = sq_slot(chain_of(wchan), wchan, 0);

	return (s != NULL ? s->count[queue] : 0);
}

int
sleepq_type(const void *wchan)
{
	return (sq_slot(chain_of(wchan), wchan, 0) != NULL ? SLEEPQ_SLEEP : -1);
}

void
sleepq_remove(struct thread *td, const void *wchan)
{
	struct xthread *x = xthread(td);
	struct sq_chain *c = chain_of(wchan);
	unsigned long st = xb_spin_lock(c->spin);

	if (x->sq_wchan == wchan)
		xb_wakeup_thread(sq_event(wchan, x->sq_queue), x->id);
	xb_spin_unlock(c->spin, st);
}

/* ---- sleep/wakeup, cv, pause ---- */

static int
sleep_on(const void *chan, struct lock_object *lock, int drop, const char *wmesg, int type, sbintime_t sbt,
    sbintime_t pr, int flags)
{
	int how = 0, r = 0;

	sleepq_lock(chan);
	sleepq_add(chan, lock, wmesg, type, 0);
	if (sbt != 0)
		sleepq_set_timeout_sbt(chan, sbt, pr, flags);
	if (lock != NULL)
		how = xkpi_lock_release(lock);
	if (sbt != 0)
		r = sleepq_timedwait(chan, 0);
	else
		sleepq_wait(chan, 0);
	if (lock != NULL && !drop)
		xkpi_lock_again(lock, how);
	return (r);
}

int
_sleep(const void *chan, struct lock_object *lock, int pri, const char *wmesg, sbintime_t sbt, sbintime_t pr,
    int flags)
{
	return (sleep_on(chan, lock, pri & PDROP, wmesg, SLEEPQ_SLEEP, sbt, pr, flags));
}

int
msleep_spin_sbt(const void *chan, struct mtx *mtx, const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{
	return (sleep_on(chan, &mtx->lock_object, 0, wmesg, SLEEPQ_SLEEP, sbt, pr, flags));
}

void
wakeup(const void *chan)
{
	sleepq_lock(chan);
	sleepq_broadcast(chan, SLEEPQ_SLEEP, 0, 0);
	sleepq_release(chan);
}

void
wakeup_one(const void *chan)
{
	sleepq_lock(chan);
	sleepq_signal(chan, SLEEPQ_SLEEP, 0, 0);
	sleepq_release(chan);
}

void
wakeup_any(const void *chan)
{
	wakeup_one(chan);
}

int
pause_sbt(const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{
	if (sbt <= 0)
		sbt = tick_sbt;
	xb_sleep_ns(xkpi_sbt_to_ns(sbt));
	return (EWOULDBLOCK);
}

void
DELAY(int usec)
{
	if (usec > 0)
		xb_delay_us(usec);
}

void
cv_init(struct cv *cvp, const char *desc)
{
	cvp->cv_description = desc;
	cvp->cv_waiters = 0;
}

void
cv_destroy(struct cv *cvp)
{
}

static int
cv_sleep(struct cv *cvp, struct lock_object *lock, int unlock, sbintime_t sbt, sbintime_t pr, int flags)
{
	int how, r = 0;

	sleepq_lock(cvp);
	cvp->cv_waiters++;
	sleepq_add(cvp, lock, cvp->cv_description, SLEEPQ_CONDVAR, 0);
	if (sbt != 0)
		sleepq_set_timeout_sbt(cvp, sbt, pr, flags);
	how = xkpi_lock_release(lock);
	if (sbt != 0)
		r = sleepq_timedwait(cvp, 0);
	else
		sleepq_wait(cvp, 0);
	if (!unlock)
		xkpi_lock_again(lock, how);
	return (r);
}

void
_cv_wait(struct cv *cvp, struct lock_object *lock)
{
	cv_sleep(cvp, lock, 0, 0, 0, 0);
}

void
_cv_wait_unlock(struct cv *cvp, struct lock_object *lock)
{
	cv_sleep(cvp, lock, 1, 0, 0, 0);
}

int
_cv_wait_sig(struct cv *cvp, struct lock_object *lock)
{
	return (cv_sleep(cvp, lock, 0, 0, 0, 0));
}

int
_cv_wait_sig_unlock(struct cv *cvp, struct lock_object *lock)
{
	return (cv_sleep(cvp, lock, 1, 0, 0, 0));
}

int
_cv_timedwait_sbt(struct cv *cvp, struct lock_object *lock, sbintime_t sbt, sbintime_t pr, int flags)
{
	return (cv_sleep(cvp, lock, 0, sbt > 0 ? sbt : 1, pr, flags));
}

int
_cv_timedwait_sig_sbt(struct cv *cvp, struct lock_object *lock, sbintime_t sbt, sbintime_t pr, int flags)
{
	return (cv_sleep(cvp, lock, 0, sbt > 0 ? sbt : 1, pr, flags));
}

void
cv_signal(struct cv *cvp)
{
	if (cvp->cv_waiters == 0)
		return;
	sleepq_lock(cvp);
	if (cvp->cv_waiters > 0) {
		cvp->cv_waiters--;
		sleepq_signal(cvp, SLEEPQ_CONDVAR, 0, 0);
	}
	sleepq_release(cvp);
}

void
cv_broadcastpri(struct cv *cvp, int pri)
{
	if (cvp->cv_waiters == 0)
		return;
	sleepq_lock(cvp);
	if (cvp->cv_waiters > 0) {
		cvp->cv_waiters = 0;
		sleepq_broadcast(cvp, SLEEPQ_CONDVAR, 0, 0);
	}
	sleepq_release(cvp);
}
