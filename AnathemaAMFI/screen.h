// SPDX-License-Identifier: MIT
/* The screen belongs to WindowServer's account (_windowserver, 88) and to root, as which it runs in the installer: nobody else gets a framebuffer's server connection.
 * Our own framebuffer drivers ask themselves (shared/screen_rights.h); this hook does it for Apple's IONDRVFramebuffer, which shows the picture on every card that no driver
 * of ours takes. */
#pragma once
#include <mach/mach_types.h>
#include <sys/errno.h>

extern int printf(const char *, ...);
extern unsigned int kauth_cred_getuid(void *cred);
/* OSMetaClass::checkMetaCastWithName(const char *, const OSMetaClassBase *): by name, so that this kext needs no graphics family */
extern void *anx_cast_by_name(const char *name, const void *object) __asm("__ZN11OSMetaClass21checkMetaCastWithNameEPKcPK15OSMetaClassBase");

/* mpo_iokit_check_open_service: before the driver's newUserClient; anything but 0 refuses */
static int anx_screen_check_open(void *cred, void *service, unsigned int type) {
    static int said;
    unsigned int uid;
    if (type != 0 || !service) return 0;             /* kIOFBServerConnectType */
    uid = kauth_cred_getuid(cred);
    if (uid == 0 || uid == 88 || !anx_cast_by_name("IOFramebuffer", service)) return 0;
    if (said < 8) said++, printf("AnathemaAMFI: framebuffer refused to uid %u: only WindowServer has the screen\n", uid);
    return EPERM;
}
