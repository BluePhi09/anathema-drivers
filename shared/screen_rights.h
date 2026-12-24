// SPDX-License-Identifier: MIT
// The screen belongs to WindowServer's account (_windowserver, 88) and to root, as which it runs in the installer: display pipes, direct scan-out, the framebuffer's
// server connection. Framebuffers of other drivers: AnathemaAMFI/screen.h.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOReturn.h>
#include <sys/kauth.h>

#define ANA_WINDOWSERVER_UID 88

static inline bool anaScreenUid(uint32_t uid) { return uid == 0 || uid == ANA_WINDOWSERVER_UID; }

// asks for the thread that calls: only in newUserClient, before anything is made
static inline bool anaScreenAllowed(const char *what)
{
	const uint32_t uid = kauth_cred_getuid(kauth_cred_get());
	if (anaScreenUid(uid)) return true;
	static int said;
	if (said++ < 8) IOLog("anathema: %s refused to uid %u: only WindowServer has the screen\n", what, uid);
	return false;
}
