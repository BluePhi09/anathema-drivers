/* Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
/* kext start/stop glue (no SDK libkmod): call _realmain/_antimain (both 0; IOKit does the work) */
#include <mach/mach_types.h>
extern kmod_info_t kmod_info;
extern kmod_start_func_t *_realmain;
extern kmod_stop_func_t *_antimain;
extern _Bool anxFwIdle(uint32_t ms); /* ../shared/fw_file.cpp */
extern void anxFwStop(void);
extern void anxForgetPersonalities(void); /* include/anx_offer_again.h */
__private_extern__ kern_return_t _start(kmod_info_t *ki, void *data) { return _realmain ? (*_realmain)(ki, data) : KERN_SUCCESS; }
__private_extern__ kern_return_t _stop(kmod_info_t *ki, void *data) {
	/* a thread of ours can wait for the lock of the catalogue, which an old way to unload (IOCatalogueTerminate) holds meanwhile: refuse, never hang */
	if (!anxFwIdle(5000))
		return KERN_FAILURE;
	kern_return_t r = _antimain ? (*_antimain)(ki, data) : KERN_SUCCESS;
	if (r == KERN_SUCCESS) {
		anxFwStop();
		anxForgetPersonalities();
	}
	return r;
}
__private_extern__ const char *OSKextGetCurrentIdentifier(void) { return kmod_info.name; }
__private_extern__ const char *OSKextGetCurrentVersionString(void) { return kmod_info.version; }
__private_extern__ uint32_t OSKextGetCurrentLoadTag(void) { return (uint32_t)kmod_info.id; }
