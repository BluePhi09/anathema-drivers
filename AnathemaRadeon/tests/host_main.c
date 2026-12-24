/* SPDX-License-Identifier: MIT */
/* host test driver: brings the layer up on xb_host.c and runs the self-tests (a made-up firmware file and the
 * fake PCI function stand in for the device; no AMD data is involved) */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int xkpi_init(int verbose);
int xkpi_selftest_bsd(void);
int xkpi_selftest_linux(void);
int xkpi_selftest_guard(void);
int xkpi_selftest_linux_pci(void *fake_device);

int xkpi_steps_start(void (*park)(const char *));
void xkpi_steps_end(void);
int xkpi_step_stops(const char *name);
void xkpi_step(const char *name);
void xkpi_step_failed(const char *name);
int xb_thread_start(void (*fn)(void *), void *arg, const char *name);

static volatile int step_before, step_after, parked;
static void on_park(const char *when) { parked = 1; }
static void
stepper(void *arg)
{
	xkpi_step("gmc-sw");
	step_before = 1;
	xkpi_step("gmc-hw");
	step_after = 1;
}

static void
failer(void *arg)
{
	xkpi_step("psp-hw");
	step_before = 1;
	xkpi_step_failed("psp-hw");
	step_after = 1;
}

/* a stop point parks its thread before the step, an unknown one starts nothing, and steps are silent when off */
static int
steps_test(void)
{
	int bad = 0, i;

	xkpi_step("gmc-hw");
	setenv("radeonstop", "gmc-hwx", 1);
	bad += xkpi_steps_start(on_park) == 0 || xkpi_step_stops("gmc-hwx");
	setenv("radeonstop", "gmc-hw", 1);
	bad += xkpi_steps_start(on_park) != 0 || !xkpi_step_stops("gmc-hw") || xkpi_step_stops("gmc-sw");
	xb_thread_start(stepper, NULL, "stepper");
	for (i = 0; i < 100 && !parked; i++)
		usleep(10000);
	usleep(50000);
	bad += !step_before || step_after || !parked;
	xkpi_steps_end();
	/* a failed step parks when a stop point was asked for, also when it is not that one; without radeonstop= it goes on */
	setenv("radeonstop", "fail", 1);
	step_before = step_after = parked = 0;
	bad += xkpi_steps_start(on_park) != 0;
	xb_thread_start(failer, NULL, "failer");
	for (i = 0; i < 100 && !parked; i++)
		usleep(10000);
	usleep(50000);
	bad += !step_before || step_after || !parked;
	xkpi_steps_end();
	unsetenv("radeonstop");
	bad += xkpi_steps_start(on_park) != 0;
	parked = 0;
	xkpi_step_failed("psp-hw");
	bad += parked;
	xkpi_steps_end();
	printf("host steps: %s\n", bad ? "FAILED" : "ok");
	return bad;
}

struct fake_pci { unsigned char cfg[4096]; void *bar0; };
extern struct fake_pci xb_host_pci;

int
main(void)
{
	char dir[] = "/tmp/xkpi-fw-XXXXXX", path[256];
	FILE *f;
	int fail = 0;

	if (mkdtemp(dir) == NULL)
		return 2;
	snprintf(path, sizeof(path), "%s/amdgpu", dir);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/amdgpu/xkpi_selftest.bin", dir);
	f = fopen(path, "wb");
	fwrite("xkpi-st", 1, 7, f);
	fclose(f);
	snprintf(path, sizeof(path), "%s/amdgpu/dcn_3_5_dmcub.bin", dir);	/* present, and must be refused */
	f = fopen(path, "wb");
	fwrite("dmcub", 1, 5, f);
	fclose(f);
	snprintf(path, sizeof(path), "%s/amdgpu/xkpi_selftest.bin", dir);
	setenv("XB_FIRMWARE_DIR", dir, 1);
	/* virtio-like 1af4:1042, class 0x018000, no capabilities */
	memcpy(xb_host_pci.cfg, "\xf4\x1a\x42\x10", 4);
	xb_host_pci.cfg[0x0b] = 0x01;
	xb_host_pci.cfg[0x0a] = 0x80;

	xkpi_init(0);
	fail += xkpi_selftest_bsd();
	fail += xkpi_selftest_linux();
	fail += xkpi_selftest_guard();
	fail += xkpi_selftest_linux_pci(&xb_host_pci);
	fail += steps_test();
	unlink(path);
	snprintf(path, sizeof(path), "%s/amdgpu/dcn_3_5_dmcub.bin", dir);
	unlink(path);
	snprintf(path, sizeof(path), "%s/amdgpu", dir);
	rmdir(path);
	rmdir(dir);
	printf("host selftest: %s\n", fail ? "FAILED" : "ok");
	return fail != 0;
}
