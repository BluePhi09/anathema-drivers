/* SPDX-License-Identifier: MIT */
/* Linker sets without ELF sections: shims.py turns every set entry into a {set name, pointer} pair in the Mach-O
 * section __DATA,__xkpi_lset. lset_begin.c and lset_end.c are linked first and last and mark its ends (the linker
 * lays out one section's pieces in object order; build.py checks that in the linked kext). This file runs the
 * sysinit_set entries in FreeBSD's order (subsystem, then order, then position), and the sysuninit_set entries
 * backwards at unload. DECLARE_MODULE's sysinit (module_register_init) sends MOD_LOAD to the module's handler,
 * as FreeBSD's module loader does; modules load in object order, which build.py keeps in dependency order
 * (dmabuf, ttm, drm, amdgpu). */
#include "xkpi.h"
#include <sys/module.h>

extern const struct __xkpi_lset xkpi_lset_begin, xkpi_lset_end;

static int
lset_count(const char *set, const struct sysinit **out, int max)
{
	const struct __xkpi_lset *e;
	int n = 0;

	if (&xkpi_lset_end < &xkpi_lset_begin)
		panic("xkpi: linker set markers out of order");
	for (e = &xkpi_lset_begin + 1; e < &xkpi_lset_end; e++) {
		if (e->set == NULL || strcmp(e->set, set) != 0)
			continue;
		if (out != NULL && n < max)
			out[n] = e->item;
		n++;
	}
	return (n);
}

static int
sysinit_before(const struct sysinit *a, const struct sysinit *b)
{
	if (a->subsystem != b->subsystem)
		return (a->subsystem < b->subsystem);
	return (a->order < b->order);
}

/* a stable insertion sort; the sets have a few hundred entries */
static const struct sysinit **
sorted(const char *set, int *count)
{
	const struct sysinit **v, *t;
	int n = lset_count(set, NULL, 0), i, j;

	v = malloc(sizeof(*v) * (n + 1), M_TEMP, M_WAITOK);
	lset_count(set, v, n);
	for (i = 1; i < n; i++) {
		t = v[i];
		for (j = i; j > 0 && sysinit_before(t, v[j - 1]); j--)
			v[j] = v[j - 1];
		v[j] = t;
	}
	*count = n;
	return (v);
}

int
xkpi_sysinit_run(int verbose)
{
	const struct sysinit **v;
	int n, i;

	v = sorted("sysinit_set", &n);
	for (i = 0; i < n; i++) {
		if (verbose)
			printf("xkpi: sysinit %x.%x %p(%p)\n", v[i]->subsystem, v[i]->order, v[i]->func, v[i]->udata);
		v[i]->func(v[i]->udata);
	}
	free(v, M_TEMP);
	return (n);
}

void
xkpi_sysuninit_run(void)
{
	const struct sysinit **v;
	int n, i;

	v = sorted("sysuninit_set", &n);
	for (i = n - 1; i >= 0; i--)
		v[i]->func(v[i]->udata);
	free(v, M_TEMP);
}

int
xkpi_lset_entries(const char *set)
{
	return (lset_count(set, NULL, 0));
}

void
module_register_init(const void *arg)
{
	const moduledata_t *d = arg;
	int r;

	if (d->evhand == NULL)
		return;
	r = d->evhand(NULL, MOD_LOAD, d->priv);
	printf("xkpi: module %s loaded%s\n", d->name, r != 0 ? " with an error" : "");
	if (r != 0)
		printf("xkpi: module %s: MOD_LOAD returned %d\n", d->name, r);
}
