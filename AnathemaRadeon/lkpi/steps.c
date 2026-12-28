/* SPDX-License-Identifier: MIT */
/* Named steps of a hardware stage. The first radeon=gmc run on the laptop reset the machine, and the log ended in the middle of
 * amdgpu's memory set-up: a reset drops the CPU's dirty cache lines, so the last lines never reached RAM. Once a stage past
 * discovery starts, every log line is therefore written back (xb_log_durable), each step is logged before it runs, and
 * radeonstop=<step> parks the GPU thread in front of that step. Parked means exactly that: amdgpu does not return, so its error
 * path (which writes registers too) does not run. macOS goes on; the GPU needs a reboot. With radeonstop= given, a step that
 * fails parks in the same way; radeonstop=fail asks for only that. Off in discovery and selftest. */
#include "xkpi.h"
#include "xkpi_steps.h"

/* in the order a stage reaches them; a stage skips the steps of the blocks it masks */
static const char *const names[] = {
	"common-sw", "common-hw", "gmc-sw", "bo-init", "vram-mgr", "vram-map", "vram-mapped", "gtt-mgr", "doorbells",
	"gart-table", "gmc-hw", "ih-sw", "irq-request", "irq-enable", "psp-sw", "smu-sw", "gfx-sw", "sdma-sw", "mes-sw",
	"ib-pool", "fw-buffer", "ih-hw", "psp-hw", "smu-hw", "gfx-hw", "sdma-hw", "mes-hw", "fences",
	"common-late", "gmc-late", "ih-late", "psp-late", "smu-late", "gfx-late", "sdma-late", "mes-late",
	"common-cg", "gmc-cg", "ih-cg", "psp-cg", "smu-cg", "gfx-cg", "sdma-cg", "mes-cg",
	"smu-pg", "gfx-pg", "sdma-pg", "apps",
	"fail",		/* no step of its own: parks where one fails */
};

static char stop_at[24];
static int on, count;
static void (*before_park)(const char *);

int
xkpi_step_known(const char *name)
{
	int i;

	for (i = 0; i < nitems(names); i++)
		if (strcmp(names[i], name) == 0)
			return (1);
	return (0);
}

int
xkpi_steps_start(void (*park)(const char *))
{
	int i;

	if (xb_boot_arg("radeonstop", stop_at, sizeof(stop_at)) <= 0)
		stop_at[0] = '\0';
	if (stop_at[0] != '\0' && !xkpi_step_known(stop_at)) {
		/* a typo must not run the whole stage */
		printf("AnathemaRadeon: radeonstop=%s is not a step; nothing is started. Steps:\n", stop_at);
		for (i = 0; i < nitems(names); i++)
			printf("AnathemaRadeon:   %s\n", names[i]);
		return (-EINVAL);
	}
	before_park = park;
	count = 0;
	on = 1;
	xb_log_durable(1);
	printf("AnathemaRadeon: steps on, %s%s\n", stop_at[0] ? "parking before " : "no stop point", stop_at);
	return (0);
}

void
xkpi_steps_end(void)
{
	if (!on)
		return;
	if (stop_at[0] != '\0')
		printf("AnathemaRadeon: step %s was never reached\n", stop_at);
	printf("AnathemaRadeon: steps done: %d\n", count);
	on = 0;
	xb_log_durable(0);
}

int
xkpi_steps_on(void)
{
	return (on);
}

int
xkpi_step_stops(const char *name)
{
	return (on && stop_at[0] != '\0' && strcmp(stop_at, name) == 0);
}

static void
park(const char *where, const char *name)
{
	if (before_park != NULL)
		before_park("at the stop point");
	printf("AnathemaRadeon: PARKED %s %s on purpose (radeonstop); reboot before the GPU is used again\n", where, name);
	for (;;)
		xb_sleep_ns(1000000000ULL);
}

void
xkpi_step(const char *name)
{
	if (!on)
		return;
	printf("AnathemaRadeon: step %d %s\n", ++count, name);
	if (xkpi_step_stops(name))
		park("before", name);
}

void
xkpi_step_failed(const char *name)
{
	if (on && stop_at[0] != '\0')
		park("after the failed step", name);
}
