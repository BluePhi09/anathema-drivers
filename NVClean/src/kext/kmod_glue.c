/* Kext start/stop glue in place of the SDK's libkmod.a, so the kext carries no Apple object code: IOKit does the
 * work, _realmain and _antimain are 0. SPDX-License-Identifier: MIT */
#include <mach/mach_types.h>
extern kmod_info_t kmod_info;
extern kmod_start_func_t *_realmain;
extern kmod_stop_func_t *_antimain;
__private_extern__ kern_return_t _start(kmod_info_t *ki, void *data) { return _realmain ? (*_realmain)(ki, data) : KERN_SUCCESS; }
__private_extern__ kern_return_t _stop(kmod_info_t *ki, void *data) { return _antimain ? (*_antimain)(ki, data) : KERN_SUCCESS; }
__private_extern__ const char *OSKextGetCurrentIdentifier(void) { return kmod_info.name; }
__private_extern__ const char *OSKextGetCurrentVersionString(void) { return kmod_info.version; }
__private_extern__ uint32_t OSKextGetCurrentLoadTag(void) { return (uint32_t)kmod_info.id; }
