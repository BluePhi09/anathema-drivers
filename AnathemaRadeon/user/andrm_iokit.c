/* SPDX-License-Identifier: MIT */
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <time.h>
#include "andrm_backend.h"
#include "AnathemaRadeonUser.h"

int
andrm_be_open(uint32_t *conn)
{
	/* 0 is the default main port */
	io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching(ANRADEON_SERVICE));
	io_connect_t c = 0;
	kern_return_t r;

	if (service == 0)
		return -1;
	r = IOServiceOpen(service, mach_task_self(), 0, &c);
	IOObjectRelease(service);
	if (r != KERN_SUCCESS)
		return -1;
	*conn = c;
	return 0;
}

void
andrm_be_close(uint32_t conn)
{
	IOServiceClose(conn);
}

int
andrm_be_call(uint32_t conn, uint32_t selector, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout,
    void *sout, size_t soutlen)
{
	uint32_t n = nout;

	if (IOConnectCallMethod(conn, selector, in, nin, NULL, 0, out, &n, sout, sout != NULL ? &soutlen : NULL) != KERN_SUCCESS)
		return -1;
	return n == nout ? 0 : -1;
}

int64_t andrm_be_user_now(void) { return (int64_t)clock_gettime_nsec_np(CLOCK_MONOTONIC); }
int64_t andrm_be_kernel_now(void) { return (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
