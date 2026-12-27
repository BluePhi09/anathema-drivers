/* Our own kext start/stop glue, replacing the SDK's libkmod.a / libkmodc++.a so the
 * prebuilt kext carries no Apple object code. Same behaviour: call _realmain/_antimain
 * (both 0 here, IOKit does the work) and expose the current kext's identity. */
#include <mach/mach_types.h>
extern kmod_info_t kmod_info;
extern kmod_start_func_t *_realmain;
extern kmod_stop_func_t *_antimain;
extern void btfwStop(void);  /* AnathemaBTFirmware.cpp */
extern void anxFwStop(void); /* ../shared/fw_file.cpp */
__private_extern__ kern_return_t _start(kmod_info_t *ki, void *data) {
    return _realmain ? (*_realmain)(ki, data) : KERN_SUCCESS;
}
__private_extern__ kern_return_t _stop(kmod_info_t *ki, void *data) {
    kern_return_t r = _antimain ? (*_antimain)(ki, data) : KERN_SUCCESS;
    if (r == KERN_SUCCESS) {
        btfwStop();
        anxFwStop();
    }
    return r;
}
__private_extern__ const char *OSKextGetCurrentIdentifier(void) { return kmod_info.name; }
__private_extern__ const char *OSKextGetCurrentVersionString(void) { return kmod_info.version; }
__private_extern__ uint32_t OSKextGetCurrentLoadTag(void) { return (uint32_t)kmod_info.id; }
