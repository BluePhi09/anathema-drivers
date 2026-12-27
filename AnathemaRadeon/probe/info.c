#include <mach/mach_types.h>
#include <mach/kmod.h>

extern void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));

static kern_return_t radeonprobe_start(kmod_info_t *ki, void *data)
{
	IOLog("AnathemaRadeonP0: kmod start, %s %s\n", ki->name, ki->version);
	return KERN_SUCCESS;
}

static kern_return_t radeonprobe_stop(kmod_info_t *ki, void *data)
{
	return KERN_SUCCESS;
}

__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(net.summyt.anathema.radeonp0, "1.0.0", radeonprobe_start, radeonprobe_stop)
