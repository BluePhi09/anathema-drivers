/* SPDX-License-Identifier: MIT */
/* Which program holds what: the connections, a limit on the memory of each (its buffers and its page tables), and who may connect again. amdgpu's
 * own files stay as they are; build.py (RENAMES) lets single calls in them come here first. */
#include "amdgpu.h"
#include "amdgpu_object.h"
#include "amdgpu_vm.h"
#include "xb/xb.h"
#include "xkpi_apps.h"

LIST_HEAD(xkpi_apps);		/* and calls, owned, the totals: all under the lock */
DEFINE_SPINLOCK(xkpi_apps_lock);
static LIST_HEAD(calls);
static uint64_t apps_bytes;	/* of all that aren't system */
static uint64_t system_bytes;	/* of those that are */
static int held;		/* closed connections whose buffers somebody still has */

/* ---- who has how much ---- */

struct owned {
	struct hlist_node link;
	struct amdgpu_bo *bo;
	struct xkpi_app *app;
	uint64_t bytes;
};
static struct hlist_head owned[4096];

static struct hlist_head *
slot(const struct amdgpu_bo *bo)
{
	return (&owned[((uintptr_t)bo >> 6 ^ (uintptr_t)bo >> 18) % nitems(owned)]);
}

static void
unref(struct xkpi_app *a)	/* under xkpi_apps_lock; the caller frees it when refs is 0 */
{
	a->refs--;
}

static struct xkpi_app *
app_here(void)			/* under xkpi_apps_lock */
{
	struct xkpi_app_call *c;
	uint64_t me = xb_thread_id();

	list_for_each_entry(c, &calls, link)
		if (c->thread == me)
			return (c->app);
	return (NULL);
}

/* A quarter of the machine's memory for one program and three eighths for all, so that WindowServer always finds some of the half TTM
 * gives out in all (ttm_device.c). 0, or -ENOMEM; *app: who pays (NULL: the driver itself), with a reference */
static int
charge(uint64_t bytes, struct xkpi_app **app)
{
	uint64_t mem = xb_mem_bytes();
	struct xkpi_app *a;
	unsigned long f;
	int r = 0;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	a = app_here();
	if (a != NULL && !a->system && (bytes > mem / 4 || a->bytes + bytes > mem / 4 || apps_bytes + bytes > mem / 8 * 3))
		r = -ENOMEM;
	else if (a != NULL) {
		a->bytes += bytes;
		if (!a->system)
			apps_bytes += bytes;
		else
			system_bytes += bytes;
		a->refs++;
	}
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	*app = a;
	return (r);
}

static void
discharge(struct xkpi_app *a, uint64_t bytes)
{
	unsigned long f;
	int last;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	a->bytes -= bytes;
	if (!a->system)
		apps_bytes -= bytes;
	else
		system_bytes -= bytes;
	unref(a);
	last = a->refs == 0;	/* only after xkpi_app_gone: the connection itself is a reference */
	held -= last;
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	if (last)
		kfree(a);
}

/* makes a buffer that counts: create() is amdgpu's */
static int
create_owned(uint64_t bytes, int (*create)(void *), void *arg, struct amdgpu_bo **bo)
{
	struct owned *o;
	struct xkpi_app *a;
	unsigned long f;
	int r;

	bytes = roundup2(bytes, PAGE_SIZE) + PAGE_SIZE;	/* and what it takes to keep track of it, so that tiny ones aren't free */
	o = kzalloc(sizeof(*o), GFP_KERNEL);
	if (o == NULL)
		return (-ENOMEM);
	r = charge(bytes, &a);
	if (r != 0) {
		kfree(o);
		return (r);
	}
	r = create(arg);
	if (r != 0 || a == NULL) {
		kfree(o);
		if (a != NULL)
			discharge(a, bytes);
		return (r);
	}
	o->bo = *bo;
	o->app = a;
	o->bytes = bytes;
	spin_lock_irqsave(&xkpi_apps_lock, f);
	hlist_add_head(&o->link, slot(o->bo));
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	return (0);
}

static void
disown(struct amdgpu_bo *bo)
{
	struct owned *o, *found = NULL;
	unsigned long f;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	hlist_for_each_entry(o, slot(bo), link)
		if (o->bo == bo) {
			found = o;
			hlist_del(&o->link);
			break;
		}
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	if (found != NULL) {
		discharge(found->app, found->bytes);
		kfree(found);
	}
}

struct mk { struct amdgpu_device *adev; struct amdgpu_bo_param *bp; struct amdgpu_bo_user *user; struct amdgpu_bo_vm *vm; struct amdgpu_bo *bo; };

static int
mk_user(void *p)
{
	struct mk *m = p;
	int r = amdgpu_bo_create_user(m->adev, m->bp, &m->user);

	if (r == 0)
		m->bo = &m->user->bo;
	return (r);
}

static int
mk_vm(void *p)
{
	struct mk *m = p;
	int r = amdgpu_bo_create_vm(m->adev, m->bp, &m->vm);

	if (r == 0)
		m->bo = &m->vm->bo;
	return (r);
}

/* amdgpu_gem.c: a program's buffer */
int xkpi_bo_create_user(struct amdgpu_device *adev, struct amdgpu_bo_param *bp, struct amdgpu_bo_user **ubo);
int
xkpi_bo_create_user(struct amdgpu_device *adev, struct amdgpu_bo_param *bp, struct amdgpu_bo_user **ubo)
{
	struct mk m = { .adev = adev, .bp = bp };
	int r = create_owned(bp->size, mk_user, &m, &m.bo);

	*ubo = m.user;
	return (r);
}

void xkpi_gem_bo_put(struct ttm_buffer_object *tbo);
void
xkpi_gem_bo_put(struct ttm_buffer_object *tbo)
{
	disown(ttm_to_amdgpu_bo(tbo));
	ttm_bo_put(tbo);
}

/* amdgpu_vm_pt.c: its page tables */
int xkpi_bo_create_vm(struct amdgpu_device *adev, struct amdgpu_bo_param *bp, struct amdgpu_bo_vm **vmbo);
int
xkpi_bo_create_vm(struct amdgpu_device *adev, struct amdgpu_bo_param *bp, struct amdgpu_bo_vm **vmbo)
{
	struct mk m = { .adev = adev, .bp = bp };
	int r = create_owned(bp->size, mk_vm, &m, &m.bo);

	*vmbo = m.vm;
	return (r);
}

void xkpi_pt_unref(struct amdgpu_bo **bo);
void
xkpi_pt_unref(struct amdgpu_bo **bo)
{
	if (*bo != NULL)
		disown(*bo);
	amdgpu_bo_unref(bo);
}

/* ---- connections ---- */

/* Programs whose jobs hung, for ten minutes: three times, and the program gets no new connection. By process, not by user: the
 * user's other programs did nothing. */
enum { STRIKES = 3, PER_PROGRAM = 16, ALL = 256 };
static struct { int pid, n; uint64_t when; } strikes[64];

int
xkpi_struck(int pid, int add)	/* under xkpi_apps_lock */
{
	uint64_t now = xb_uptime_ns(), old = ~0ull;
	int i, k = -1;

	for (i = 0; i < nitems(strikes); i++) {
		if (strikes[i].n != 0 && now - strikes[i].when > 600000000000ull)
			strikes[i].n = 0;
		if (strikes[i].n != 0 && strikes[i].pid == pid) {
			strikes[i].n += add;
			if (add)
				strikes[i].when = now;
			return (strikes[i].n);
		}
	}
	if (!add)
		return (0);
	for (i = 0; i < nitems(strikes); i++)	/* a free one, or the oldest */
		if (strikes[i].n == 0 || strikes[i].when < old) {
			k = i;
			if (strikes[i].n == 0)
				break;
			old = strikes[i].when;
		}
	strikes[k].pid = pid;
	strikes[k].n = 1;
	strikes[k].when = now;
	return (1);
}

struct xkpi_app *
xkpi_app_new(struct amdgpu_fpriv *fpriv, int pid, int system)
{
	struct xkpi_app *a = kzalloc(sizeof(*a), GFP_KERNEL), *o;
	int mine = 0, all = 0, no;
	unsigned long f;

	if (a == NULL)
		return (NULL);
	a->fpriv = fpriv;
	a->pid = pid;
	a->system = system;
	a->refs = 1;
	spin_lock_irqsave(&xkpi_apps_lock, f);
	list_for_each_entry(o, &xkpi_apps, link) {
		all += !o->system;
		mine += !o->system && o->pid == pid;
	}
	no = !system && (mine >= PER_PROGRAM || all >= ALL || xkpi_struck(pid, 0) >= STRIKES);
	if (!no)
		list_add(&a->link, &xkpi_apps);
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	if (no) {
		kfree(a);
		return (NULL);
	}
	return (a);
}

void
xkpi_app_enter(struct xkpi_app_call *c, struct xkpi_app *a)
{
	unsigned long f;

	c->thread = xb_thread_id();
	c->app = a;
	spin_lock_irqsave(&xkpi_apps_lock, f);
	list_add(&c->link, &calls);
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
}

void
xkpi_app_leave(struct xkpi_app_call *c)
{
	unsigned long f;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	list_del(&c->link);
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
}

void
xkpi_app_gone(struct xkpi_app *a)
{
	unsigned long f;
	int last;

	spin_lock_irqsave(&xkpi_apps_lock, f);
	list_del(&a->link);
	unref(a);
	last = a->refs == 0;
	held += !last;
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	if (last)
		kfree(a);
}

/* Totals for the registry (AnathemaRadeon.cpp), no program by name: what doesn't go back when programs quit is a leak */
int
xkpi_apps_use(uint64_t *v)
{
	struct xkpi_app *a;
	unsigned long f;

	memset(v, 0, XKPI_USE * sizeof(*v));
	spin_lock_irqsave(&xkpi_apps_lock, f);
	list_for_each_entry(a, &xkpi_apps, link)
		v[a->system ? 2 : 0]++;
	v[1] = apps_bytes;
	v[3] = system_bytes;
	v[4] = held;
	spin_unlock_irqrestore(&xkpi_apps_lock, f);
	v[5] = READ_ONCE(xkpi_ended_left);
	v[6] = READ_ONCE(xkpi_ended_hung);
	v[7] = READ_ONCE(xkpi_block_resets);
	return (XKPI_USE);
}
