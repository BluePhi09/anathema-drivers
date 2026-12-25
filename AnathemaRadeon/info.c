/* SPDX-License-Identifier: MIT */
#include <mach/mach_types.h>
#include <mach/kmod.h>

extern void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));

static kern_return_t
radeon_start(kmod_info_t *ki, void *data)
{
	IOLog("AnathemaRadeon: kmod start, %s %s\n", ki->name, ki->version);
	return KERN_SUCCESS;
}

static kern_return_t
radeon_stop(kmod_info_t *ki, void *data)
{
	return KERN_SUCCESS;
}

__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(net.summyt.anathema.radeon, "0.1.0", radeon_start, radeon_stop)
