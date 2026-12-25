/* SPDX-License-Identifier: MIT */
/* What andrm.c needs from the system: andrm_iokit.c on macOS, a fake kernel in tests/andrm_test.c */
#include <stddef.h>
#include <stdint.h>

int andrm_be_open(uint32_t *conn);	/* 0 or -1 */
void andrm_be_close(uint32_t conn);
int andrm_be_call(uint32_t conn, uint32_t selector, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout,
    void *sout, size_t soutlen);	/* 0 or -1 */
int64_t andrm_be_user_now(void);	/* CLOCK_MONOTONIC: what programs write deadlines in */
int64_t andrm_be_kernel_now(void);	/* the kernel's clock (mach_absolute_time, CLOCK_UPTIME_RAW) */
