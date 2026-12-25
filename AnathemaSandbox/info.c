#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
extern kern_return_t anx_sbx_start(kmod_info_t *, void *);
extern kern_return_t anx_sbx_stop(kmod_info_t *, void *);
/* Quarantine.kext links against com.apple.security.sandbox, so this kext carries that identity */
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(com.apple.security.sandbox, "300.0", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = anx_sbx_start;
__private_extern__ kmod_stop_func_t *_antimain = anx_sbx_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
