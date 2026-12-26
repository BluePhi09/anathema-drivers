#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
extern kern_return_t usb2_start(kmod_info_t *, void *);
extern kern_return_t usb2_stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(net.summyt.anathema.usb2, "1.0.2", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = usb2_start;
__private_extern__ kmod_stop_func_t *_antimain = usb2_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
