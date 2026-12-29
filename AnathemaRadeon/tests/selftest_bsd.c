/* SPDX-License-Identifier: MIT */
/* Self-test of the FreeBSD side of the layer: locks under contention, sleep/wakeup with and without timeout,
 * cv, callout order/stop/drain/lock semantics, taskqueue, sema, malloc bookkeeping, sysinit. Built into the kext
 * (boot-arg radeon=selftest) and into the host test (build.py --host-test). */
#include "../lkpi/xkpi.h"
#include <sys/taskqueue.h>
#include <sys/sema.h>
#include "selftest.h"

int st_fail, st_ok;

void
st_check(int cond, const char *what, const char *file, int line)
{
	if (cond) {
		st_ok++;
		return;
	}
	st_fail++;
	printf("selftest FAIL %s:%d: %s\n", file, line, what);
}

/* ---- mutex/sx under contention ---- */

static struct mtx m;
static struct sx sx;
static volatile long counter, sx_counter;
static volatile int done_threads;
#define NTHR 4
#define ITER 20000

static void
mtx_worker(void *arg)
{
	int i;

	for (i = 0; i < ITER; i++) {
		mtx_lock(&m);
		counter++;
		if ((i & 1023) == 0)
			DELAY(5);	/* hold it a moment: waiters sleep */
		mtx_unlock(&m);
		sx_xlock(&sx);
		sx_counter++;
		sx_xunlock(&sx);
		sx_slock(&sx);
		sx_sunlock(&sx);
	}
	atomic_add_int(&done_threads, 1);
	wakeup(&done_threads);
	kthread_exit();
}

static void
test_locks(void)
{
	int i;

	mtx_init(&m, "st", NULL, MTX_DEF);
	sx_init(&sx, "st sx");
	counter = sx_counter = done_threads = 0;
	for (i = 0; i < NTHR; i++)
		ST(kthread_add(mtx_worker, NULL, NULL, NULL, 0, 0, "st%d", i) == 0);
	mtx_lock(&m);
	while (done_threads < NTHR)
		msleep(&done_threads, &m, 0, "stjoin", hz / 10);
	mtx_unlock(&m);
	ST(counter == NTHR * ITER);
	ST(sx_counter == NTHR * ITER);
	ST(m.mtx_lock == MTX_UNOWNED);
	ST(sx.sx_lock == SX_LOCK_UNLOCKED);

	/* recursion and ownership */
	mtx_destroy(&m);
	mtx_init(&m, "st rec", NULL, MTX_DEF | MTX_RECURSE);
	mtx_lock(&m);
	mtx_lock(&m);
	ST(mtx_owned(&m) && mtx_recursed(&m));
	mtx_unlock(&m);
	ST(mtx_owned(&m) && !mtx_recursed(&m));
	mtx_unlock(&m);
	ST(!mtx_owned(&m));
	ST(mtx_trylock(&m));
	mtx_unlock(&m);
	mtx_destroy(&m);

	/* a try at a lock one holds already is not taken, and nothing else: TTM's walk for buffers to move out counts on it */
	mtx_init(&m, "st once", NULL, MTX_DEF);
	mtx_lock(&m);
	ST(!mtx_trylock(&m));
	mtx_unlock(&m);
	ST(!mtx_owned(&m));
	mtx_destroy(&m);
	sx_xlock(&sx);
	ST(!sx_try_xlock(&sx));
	ST(sx_xlocked(&sx));
	sx_xunlock(&sx);
	ST(sx.sx_lock == SX_LOCK_UNLOCKED);

	sx_slock(&sx);
	ST(!sx_try_xlock(&sx));
	ST(sx_try_upgrade(&sx));
	ST(sx_xlocked(&sx));
	sx_downgrade(&sx);
	ST(sx_try_slock(&sx));
	sx_sunlock(&sx);
	sx_sunlock(&sx);
	ST(sx.sx_lock == SX_LOCK_UNLOCKED);
	sx_destroy(&sx);
}

/* ---- sleep/wakeup, timeouts, cv ---- */

static struct mtx wm;
static struct cv wcv;
static volatile int flag;

static void
waker(void *arg)
{
	pause("stw", hz / 20);	/* 50 ms */
	mtx_lock(&wm);
	flag = 1;
	if (arg)
		cv_signal(&wcv);
	else
		wakeup(&flag);
	mtx_unlock(&wm);
	kthread_exit();
}

static void
test_sleep(void)
{
	uint64_t t0;
	int r;

	mtx_init(&wm, "st wm", NULL, MTX_DEF);
	cv_init(&wcv, "st cv");

	t0 = xb_uptime_ns();
	mtx_lock(&wm);
	r = msleep(&flag, &wm, 0, "stto", hz / 10);
	mtx_unlock(&wm);
	ST(r == EWOULDBLOCK);
	ST(xb_uptime_ns() - t0 >= 90000000ULL);

	flag = 0;
	ST(kthread_add(waker, NULL, NULL, NULL, 0, 0, "stwaker") == 0);
	mtx_lock(&wm);
	while (!flag) {
		r = msleep(&flag, &wm, 0, "stwk", 2 * hz);
		ST(r == 0);
	}
	ST(mtx_owned(&wm));
	mtx_unlock(&wm);

	flag = 0;
	ST(kthread_add(waker, (void *)1, NULL, NULL, 0, 0, "stwaker2") == 0);
	mtx_lock(&wm);
	while (!flag)
		ST(cv_timedwait(&wcv, &wm, 2 * hz) == 0);
	mtx_unlock(&wm);

	mtx_lock(&wm);
	ST(cv_timedwait(&wcv, &wm, hz / 50) == EWOULDBLOCK);
	mtx_unlock(&wm);
	mtx_destroy(&wm);
}

/* ---- callout ---- */

static int order[4], norder;
static struct mtx cm;
static struct callout c1, c2, c3, c4;

static void
cfn(void *arg)
{
	order[norder++] = (int)(intptr_t)arg;
	wakeup(order);
}

static void
slow(void *arg)
{
	pause("stslow", hz / 10);
	order[norder++] = 9;
}

static void
test_callout(void)
{
	mtx_init(&cm, "st cm", NULL, MTX_DEF);
	norder = 0;
	callout_init(&c1, 1);
	callout_init(&c2, 1);
	callout_init_mtx(&c3, &cm, 0);
	callout_reset_sbt(&c1, SBT_1MS * 40, 0, cfn, (void *)1, 0);
	callout_reset_sbt(&c2, SBT_1MS * 20, 0, cfn, (void *)2, 0);
	callout_reset_sbt(&c3, SBT_1MS * 30, 0, cfn, (void *)3, 0);
	ST(callout_pending(&c1) && callout_active(&c1));
	ST(callout_stop(&c1) == 1);
	ST(!callout_pending(&c1) && !callout_active(&c1));
	ST(callout_stop(&c1) == -1);
	pause("stco", hz / 10);
	ST(norder == 2 && order[0] == 2 && order[1] == 3);

	/* holding the callout's lock: a due callout waits for it, and a stop then cancels it for good */
	norder = 0;
	mtx_lock(&cm);
	callout_reset_sbt(&c3, SBT_1MS * 1, 0, cfn, (void *)3, 0);
	pause("stco2", hz / 20);	/* due long ago: the callout thread waits for cm now */
	ST(callout_stop(&c3) == 1);
	mtx_unlock(&cm);
	pause("stco3", hz / 20);
	ST(norder == 0);

	/* drain waits for a running callout */
	norder = 0;
	callout_init(&c4, 1);
	callout_reset_sbt(&c4, SBT_1MS, 0, slow, NULL, 0);
	pause("stco4", hz / 50);
	ST(callout_drain(&c4) == 0);
	ST(norder == 1 && order[0] == 9);
	mtx_destroy(&cm);
}

/* ---- taskqueue, sema ---- */

static volatile int tasks_run;

static void
tfn(void *ctx, int pending)
{
	atomic_add_int(&tasks_run, pending);
}

static void
test_taskqueue(void)
{
	struct taskqueue *tq;
	struct task t;
	struct sema s;
	int i;

	tq = taskqueue_create("st", M_WAITOK, taskqueue_thread_enqueue, &tq);
	ST(tq != NULL);
	ST(taskqueue_start_threads(&tq, 1, PWAIT, "st taskq") == 0);
	TASK_INIT(&t, 0, tfn, NULL);
	tasks_run = 0;
	for (i = 0; i < 5; i++)
		taskqueue_enqueue(tq, &t);
	taskqueue_drain(tq, &t);
	ST(tasks_run >= 1 && tasks_run <= 5);
	taskqueue_free(tq);

	sema_init(&s, 1, "st sema");
	ST(sema_trywait(&s));
	ST(!sema_trywait(&s));
	ST(sema_timedwait(&s, hz / 50) == EWOULDBLOCK);
	sema_post(&s);
	sema_wait(&s);
	sema_destroy(&s);
}

static void
test_malloc(void)
{
	u_long before, bytes, after;
	char *p, *q;

	before = xkpi_malloc_live(&bytes);
	p = malloc(4096, M_TEMP, M_WAITOK | M_ZERO);
	ST(((uintptr_t)p & 4095) == 0);
	ST(p[0] == 0 && p[4095] == 0);
	ST(malloc_usable_size(p) == 4096);
	q = malloc(64, M_TEMP, M_WAITOK);
	ST(((uintptr_t)q & 63) == 0);
	p = realloc(p, 10000, M_TEMP, M_WAITOK | M_ZERO);
	ST(p[9999] == 0);
	free(p, M_TEMP);
	free(q, M_TEMP);
	free(NULL, M_TEMP);
	after = xkpi_malloc_live(&bytes);
	ST(after == before);
}

/* ---- contained panics ---- */

static volatile int panicker_before, panicker_after;

static void
panicker(void *arg)
{
	panicker_before = 1;
	panic("selftest: deliberate panic on a kthread");
	panicker_after = 1;
}

static int
guarded_panicker(void *arg)
{
	panic("selftest: deliberate panic in a guarded call");
	return (7);
}

static int
guarded_ok(void *arg)
{
	return (7);
}

static void
test_contained_panic(void)
{
	int aborted, i;

	panicker_before = panicker_after = 0;
	ST(kthread_add(panicker, NULL, NULL, NULL, 0, 0, "stpanic") == 0);
	for (i = 0; i < 100 && !panicker_before; i++)
		pause("stpan", 1);
	pause("stpan2", hz / 20);
	ST(panicker_before && !panicker_after);
	ST(xb_guarded_call(guarded_panicker, NULL, &aborted) == -1 && aborted == 1);
	ST(xb_guarded_call(guarded_ok, NULL, &aborted) == 7 && aborted == 0);
}

int
xkpi_selftest_bsd(void)
{
	st_fail = st_ok = 0;
	test_malloc();
	test_locks();
	test_sleep();
	test_callout();
	test_taskqueue();
	test_contained_panic();
	ST(xkpi_lset_entries("sysinit_set") > 0);
	printf("selftest bsd: %d ok, %d failed\n", st_ok, st_fail);
	return (st_fail);
}
