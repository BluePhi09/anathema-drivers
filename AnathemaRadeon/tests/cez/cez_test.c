/* SPDX-License-Identifier: MIT */
/* amdgpu, as the kext has it, on the pretend Cezanne: cez <stage>[,unload] [test]. README.md lists the tests. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cez_host.h"
#include "cez_tests.h"

int xkpi_main(void *dev, const char *mode);
int xkpi_gpu_is_lost(void);
int xkpi_init(int verbose);
int xkpi_desk_state(uint64_t *off, uint64_t *room);
extern unsigned int cpu_feature2;

static void put(const char *s) { fputs(s, stdout); }

static void
report(void)
{
	const struct cez_stats *s = cez_stats(cez_host_chip());
	unsigned int i;

	printf("SMU messages:");
	for (i = 0; i < s->nsmu; i++)
		printf(" %02x%s", s->smu[i].msg, s->smu[i].way ? "(indirect)" : "");
	printf("\nchip: %u errors, %u page faults, %u privilege faults, %u interrupts, %u firmware images, waves killed %u, resets: queue %u "
	    "graphics %u whole %u; command buffers of VMID 0: %u\n", cez_host_errors(), s->vm_faults, s->priv_faults, s->irqs, s->fw_types,
	    s->waves_killed, s->queue_resets, s->gfx_resets, s->mode2_resets, s->ibs[0]);
	cez_dump(cez_host_chip(), put);
}

int
main(int argc, char **argv)
{
	int r, bad = 0;
	uint64_t off, room;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2)
		return (2);
	alarm(300);
	cez_host_start();
	if (getenv("CEZ_BREAK") != NULL)	/* what the chip shall not do (cez.h), from the start on */
		cez_break(cez_host_chip(), (unsigned)atoi(getenv("CEZ_BREAK")));
	if (getenv("CEZ_VM") != NULL) {		/* the chip passed through: amdgpu then reaches VRAM by BAR 0 */
		xkpi_init(0);
		cpu_feature2 |= 1u << 31;
	}
	r = xkpi_main(cez_host_pci(), argv[1]);
	printf("xkpi_main: %d\n", r);
	if (strcmp(argv[1], "discovery") == 0) {	/* it has to stop by itself, and only look */
		if (r != -EBUSY || cez_stats(cez_host_chip())->writes != 0) {
			printf("discovery: %d instead of -EBUSY, %u register writes\n", r, cez_stats(cez_host_chip())->writes);
			bad = 1;
		}
		r = 0;
	}
	if (strcmp(argv[1], "sdma") == 0 && r == 0 && !(xkpi_desk_state(&off, &room) & 1)) {
		printf("the panel's screens are not set aside\n");
		bad = 1;
	}
	if (argc > 2)
		bad += cez_test(argv[2]);
	report();
	bad += cez_host_errors() != 0;
	if (cez_host_software() != xkpi_gpu_is_lost()) {	/* software drawing exactly when the card is lost, and said once */
		printf("lost: %d, sent back to software: %d times\n", xkpi_gpu_is_lost(), cez_host_software());
		bad = 1;
	}
	printf("cez %s %s: %s\n", argv[1], argc > 2 ? argv[2] : "", r == 0 && !bad ? "ok" : "FAILED");
	fflush(stdout);
	_exit(r != 0 || bad);
}
