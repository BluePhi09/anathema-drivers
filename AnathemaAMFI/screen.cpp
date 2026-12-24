// SPDX-License-Identifier: MIT
// screen.h's rules, asked by the kernel for every framebuffer: policy.c installs the two functions at the bottom as mpo_iokit_check_open_service (before the driver's newUserClient)
// and mpo_iokit_check_open (the connection is made, the program doesn't have it yet).
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include "screen.h"
extern "C" int printf(const char *, ...);

// The kernel asks no policy when a program maps memory of a connection, so the shared connection gets a function table of its own, the class's with this one function in front of
// Apple's. There is one such object per framebuffer, made anew when WindowServer comes back.
typedef IOReturn (*map_fn)(IOUserClient *, UInt32, IOOptionBits *, IOMemoryDescriptor **);
static uintptr_t anx_apples_map;
static uintptr_t anx_shared_table[2 + 512 + 1];

static IOReturn anx_shared_map(IOUserClient *c, UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	const uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (!anx_screen_may_map(type, uid)) {
		static int said;
		if (said < 8) said++, printf("AnathemaAMFI: framebuffer memory %u refused to uid %u: only WindowServer has the screen\n", (unsigned)type, uid);
		return kIOReturnNotPrivileged;
	}
	return ((map_fn)anx_apples_map)(c, type, options, memory);
}

static bool anx_guard_shared(OSObject *client)
{
	static volatile UInt32 state;                          // 0: no table yet, 1: somebody makes it, 2: there, 3: can't be made
	const uintptr_t **vp = (const uintptr_t **)client;
	if (OSCompareAndSwap(0, 1, &state)) {
		union { IOReturn (IOUserClient::*f)(UInt32, IOOptionBits *, IOMemoryDescriptor **); uintptr_t w[2]; } u;
		u.f = &IOUserClient::clientMemoryForType;      // a virtual function's pointer is its place in the table in bytes, plus one
		const size_t n = (u.w[0] & 1) ? anx_table_copy(*vp, anx_shared_table, 512, (u.w[0] - 1) / 8, (uintptr_t)anx_shared_map, &anx_apples_map) : 0;
		OSSynchronizeIO();
		state = n ? 2 : 3;
		if (!n) printf("AnathemaAMFI: the shared framebuffer connection can't be guarded: refused to everybody\n");
	}
	while (state == 1) IOSleep(1);
	if (state != 2) return false;
	*vp = anx_shared_table + 2;
	return true;
}

extern "C" int anx_screen_check_open_service(void *cred, void *service, unsigned int type)
{
	if (type != ANX_FB_SERVER || !service || !OSMetaClass::checkMetaCastWithName("IOFramebuffer", (OSObject *)service)) return 0;
	const uid_t uid = kauth_cred_getuid((kauth_cred_t)cred);
	if (anx_screen_may_open(type, uid)) return 0;
	static int said;
	if (said < 8) said++, printf("AnathemaAMFI: framebuffer refused to uid %u: only WindowServer has the screen\n", uid);
	return EPERM;
}

extern "C" int anx_screen_check_open(void *, void *client, unsigned int type)
{
	if (type != ANX_FB_SHARED || !client || !OSMetaClass::checkMetaCastWithName("IOFramebufferSharedUserClient", (OSObject *)client)) return 0;
	return anx_guard_shared((OSObject *)client) ? 0 : EPERM;
}
