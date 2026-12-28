/* SPDX-License-Identifier: MIT */
/* Brings the layer up: allocator, threads, CPU features, sleep queues, the callout thread, then every
 * SYSINIT of the code linked in (FreeBSD's own, linuxkpi's, drm's, amdgpu's module_init) in FreeBSD's order. */
#include "xkpi.h"

void xkpi_malloc_init(void);
void xkpi_cpu_init(void);
void xkpi_dmap_init(void);
void xkpi_bus_init(void);
int xkpi_sysinit_run(int verbose);

static int initialized;

int
xkpi_init(int verbose)
{
	int n;

	if (initialized)
		return (0);
	xkpi_malloc_init();
	xkpi_thread_init();
	xkpi_cpu_init();
	xkpi_dmap_init();
	xkpi_bus_init();
	xkpi_sleepq_init();
	xkpi_callout_init();
	xkpi_callout_start();
	n = xkpi_sysinit_run(verbose);
	initialized = 1;
	printf("xkpi: up, %d CPUs, %d sysinits\n", mp_ncpus, n);
	return (0);
}
