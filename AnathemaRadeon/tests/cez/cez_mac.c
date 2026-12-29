/* SPDX-License-Identifier: MIT */
/* cez_progs.c in macOS, against the kext itself (radeon=sdma radeonapps=2) on QEMU's pretend Cezanne: cezmac TEST. What the host test reads from
 * the chip isn't to be had here, so its log on the host has to be looked at as well. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/sysctl.h>
#include "cez_host.h"
#include "cez_tests.h"
#include "../../user/AnathemaRadeonUser.h"
#include <CoreFoundation/CoreFoundation.h>

static struct cez_stats none;
const struct cez_stats *cez_stats(struct cez *c) { return (&none); }
void cez_break(struct cez *c, unsigned int how) { if (how) printf("(the device's break= has to be %u for this test)\n", how); }
void cez_dump(struct cez *c, void (*print)(const char *)) { }
struct cez *cez_host_chip(void) { return (NULL); }
void cez_host_lock(void) { }
void cez_host_unlock(void) { }
unsigned int cez_host_errors(void) { return (0); }
unsigned long cez_host_pages(void) { return (0); }

/* AnathemaMetalOff on a Radeon's PCI function (xb_pci_lost) */
int
cez_host_software(void)
{
	io_iterator_t it = 0;
	io_service_t s;
	int n = 0;

	IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("AnathemaRadeon"), &it);
	while ((s = IOIteratorNext(it)) != 0) {
		CFTypeRef v = IORegistryEntrySearchCFProperty(s, kIOServicePlane, CFSTR("AnathemaMetalOff"), NULL,
		    kIORegistryIterateParents | kIORegistryIterateRecursively);

		n += v == kCFBooleanTrue;
		if (v != NULL)
			CFRelease(v);
		IOObjectRelease(s);
	}
	return (n);
}

int xkpi_gpu_is_lost(void) { return (0); }	/* then no program gets in any more, and the test fails at that */

uint64_t
cez_host_mem(void)
{
	uint64_t m = 0;
	size_t n = sizeof(m);

	sysctlbyname("hw.memsize", &m, &n, NULL, 0);
	return (m >> 20);
}
void cez_prog_memory(void *p, size_t len) { }

/* the numbers of the registry's AnathemaRadeonUse; reading all properties makes the driver count anew */
int
xkpi_apps_use(uint64_t *v)
{
	io_service_t s = IOServiceGetMatchingService(0, IOServiceMatching(ANRADEON_SERVICE));
	CFMutableDictionaryRef d = NULL;
	CFStringRef t;
	unsigned long long n[8] = { 0 };
	char b[256] = "";
	int i;

	if (s != 0 && IORegistryEntryCreateCFProperties(s, &d, NULL, 0) == KERN_SUCCESS && (t = CFDictionaryGetValue(d, CFSTR("AnathemaRadeonUse"))) != NULL)
		CFStringGetCString(t, b, sizeof(b), kCFStringEncodingUTF8);
	if (sscanf(b, "programs %llu, %llu KB; system %llu, %llu KB; closed with memory left %llu; jobs ended: left behind %llu, hung %llu; resets %llu",
	    n, n + 1, n + 2, n + 3, n + 4, n + 5, n + 6, n + 7) != 8)
		printf("no numbers from the driver: '%s'\n", b);
	for (i = 0; i < 8; i++)
		v[i] = i == 1 || i == 3 ? n[i] << 10 : n[i];
	if (d != NULL)
		CFRelease(d);
	if (s != 0)
		IOObjectRelease(s);
	return (0);
}

int
xkpi_gate_open(int pid, int system, void **out)
{
	io_service_t s = IOServiceGetMatchingService(0, IOServiceMatching(ANRADEON_SERVICE));
	io_connect_t c = 0;
	kern_return_t r;
	int i;

	if (s == 0) {
		printf("no %s service\n", ANRADEON_SERVICE);
		return (ENXIO);
	}
	for (i = 0; (r = IOServiceOpen(s, mach_task_self(), 0, &c)) == kIOReturnNotReady && i < 60; i++)
		sleep(1);		/* the stage is still coming up */
	IOObjectRelease(s);
	if (r != KERN_SUCCESS) {
		printf("IOServiceOpen: %#x\n", r);
		return (r == kIOReturnNotPrivileged ? EPERM : ENXIO);
	}
	*out = (void *)(uintptr_t)c;
	return (0);
}

void xkpi_gate_close(void *c) { IOServiceClose((io_connect_t)(uintptr_t)c); }

static int
call(void *c, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout)
{
	kern_return_t r = IOConnectCallMethod((io_connect_t)(uintptr_t)c, sel, in, nin, NULL, 0, out, &nout, NULL, NULL);

	return (r != KERN_SUCCESS ? EIO : (int)out[0]);
}

int
xkpi_gate_ioctl(void *c, unsigned int cmd, void *data)
{
	uint64_t in[2] = { cmd, (uintptr_t)data }, out[1] = { 0 };

	return (call(c, ANRADEON_IOCTL, in, 2, out, 1));
}

int
xkpi_gate_mmap(void *c, void *task, uint64_t offset, uint64_t size, uint64_t fixed, uint64_t *addr)
{
	uint64_t in[3] = { offset, size, fixed }, out[2] = { 0 };
	int r = call(c, ANRADEON_MMAP, in, 3, out, 2);

	*addr = out[1];
	return (r);
}

int
xkpi_gate_munmap(void *c, uint64_t addr)
{
	uint64_t in[1] = { addr }, out[1] = { 0 };

	return (call(c, ANRADEON_MUNMAP, in, 1, out, 1));
}

void *
cez_prog_remap(void *addr, size_t len)
{
	mach_vm_address_t a = 0;
	vm_prot_t cur = 0, max = 0;
	kern_return_t r = mach_vm_remap(mach_task_self(), &a, len, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (mach_vm_address_t)addr, FALSE, &cur, &max,
	    VM_INHERIT_NONE);

	printf("mach_vm_remap: %d, protection %x/%x\n", r, cur, max);
	return (r == KERN_SUCCESS ? (void *)a : NULL);
}

void cez_prog_unmap(void *addr, size_t len) { mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)addr, len); }
void cez_prog_exit(void) { }

int
main(int argc, char **argv)
{
	int bad;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2)
		return (2);
	alarm(300);
	bad = cez_test(argv[1]);
	printf("cezmac %s as uid %d: %s\n", argv[1], getuid(), bad ? "FAILED" : "ok");
	return (bad != 0);
}
