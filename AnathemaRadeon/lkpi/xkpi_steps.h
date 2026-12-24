/* SPDX-License-Identifier: MIT */
/* lkpi/steps.c: named steps, stop points. Plain C: included from the layer and from amdgpu's side. */
#ifndef XKPI_STEPS_H
#define XKPI_STEPS_H
int xkpi_steps_start(void (*before_park)(const char *when));	/* 0, or -EINVAL for an unknown radeonstop= */
void xkpi_steps_end(void);
int xkpi_steps_on(void);
int xkpi_step_known(const char *name);
int xkpi_step_stops(const char *name);
void xkpi_step(const char *name);	/* logs, and does not return at the stop point */
void xkpi_step_failed(const char *name);	/* does not return when radeonstop= is given */
#endif
