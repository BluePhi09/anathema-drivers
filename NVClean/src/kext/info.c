/* the kext's identity (kmod_info), as the SDK's KMOD_EXPLICIT_DECL makes it. SPDX-License-Identifier: MIT */
#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(net.summyt.anathema.nvclean, "0.2.2", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = 0;
extern kern_return_t keep_unload(kmod_info_t *, void *);     /* keep.cpp */
__private_extern__ kmod_stop_func_t *_antimain = keep_unload;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
