// SPDX-License-Identifier: MIT
// screen.h's rules, asked by the kernel for every framebuffer: policy.c installs the two functions at the bottom as mpo_iokit_check_open_service (before the driver's newUserClient)
// and mpo_iokit_check_open (the connection is made, the program doesn't have it yet). Without the policy: anx_screen_policy at the end.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/thread.h>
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
		const size_t n = (u.w[0] == ANX_SHARED_MAP_SLOT * 8 + 1) ? anx_table_copy(*vp, anx_shared_table, 512, (u.w[0] - 1) / 8, (uintptr_t)anx_shared_map, &anx_apples_map) : 0;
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

// ---- without the policy. The kernel asks the two functions above only once policy.c's policy is registered. If it can't be, or takes so long that launchd is about to go on without it,
// every framebuffer gets a function table of its own, too: its newUserClient gives a program neither connection until the policy is there.
// AnathemaAccel gives a framebuffer a copy of its table as well, before or after this one: so what the class did is found by the class, not by the table.
struct anx_fb_table { anx_fb_table *next; const OSMetaClass *cls; const uintptr_t *of; uintptr_t was; uintptr_t words[]; };
static anx_fb_table *volatile anx_fb_tables;          // only ever longer
static volatile UInt32 anx_policy_in, anx_fb_guarded;
enum { ANX_FB_FUNCTIONS = 2048, ANX_POLICY_MS = 20000 };                // launchd waits 30 s for the policy (launchd_wait.c)

typedef IOReturn (*new_client_fn)(IOService *, task_t, void *, UInt32, OSDictionary *, IOUserClient **);

static IOReturn anx_fb_new_client(IOService *fb, task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **client)
{
	const OSMetaClass *cls = fb->getMetaClass();
	const uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (!anx_policy_in && !anx_screen_may_open_unguarded(type, uid)) {
		static int said;
		if (said < 8) said++, printf("AnathemaAMFI: no policy: framebuffer connection %u refused to uid %u\n", (unsigned)type, uid);
		return kIOReturnNotPrivileged;
	}
	for (anx_fb_table *t = anx_fb_tables; t; t = t->next)
		if (t->cls == cls) return ((new_client_fn)t->was)(fb, task, security, type, properties, client);
	return kIOReturnError;
}

static bool anx_fb_guard(void *, void *, IOService *fb, IONotifier *)
{
	const uintptr_t **vp = (const uintptr_t **)fb;
	for (anx_fb_table *t = anx_fb_tables; t; t = t->next)
		if (t->of == *vp) { *vp = t->words + 2; return true; }
	union { IOReturn (IOService::*f)(task_t, void *, UInt32, OSDictionary *, IOUserClient **); uintptr_t w[2]; } u;
	u.f = &IOService::newUserClient;
	const size_t slot = (u.w[0] - 1) / 8, size = sizeof(anx_fb_table) + (2 + ANX_FB_FUNCTIONS) * sizeof(uintptr_t);
	if ((u.w[0] & 1) && (*vp)[slot] == (uintptr_t)anx_fb_new_client) return true;          // has it already
	anx_fb_table *t = (anx_fb_table *)IOMalloc(size);                  // stays: the object uses it for good
	if (!t || !(u.w[0] & 1) || !anx_table_copy(*vp, t->words, ANX_FB_FUNCTIONS, slot, (uintptr_t)anx_fb_new_client, &t->was))
		panic("AnathemaAMFI: no policy, and %s can't be kept from programs", fb->getName());
	t->cls = fb->getMetaClass();
	t->of = *vp;
	t->next = anx_fb_tables;
	OSSynchronizeIO();
	anx_fb_tables = t;
	*vp = t->words + 2;
	printf("AnathemaAMFI: no policy: %s gives its connections to WindowServer only\n", fb->getName());
	return true;
}

static void anx_fb_guard_all(void)
{
	if (!OSCompareAndSwap(0, 1, &anx_fb_guarded)) return;
	OSDictionary *match = IOService::serviceMatching("IOFramebuffer");
	// those that are there before this returns, and every later one before a program can find it
	if (!match || !IOService::addMatchingNotification(gIOFirstPublishNotification, match, anx_fb_guard, nullptr))
		panic("AnathemaAMFI: no policy, and framebuffers can't be kept from programs");
	match->release();
}

static void anx_policy_late(void *, wait_result_t)
{
	IOSleep(ANX_POLICY_MS);
	if (!anx_policy_in) anx_fb_guard_all();
}

// before policy.c asks for the registration
extern "C" void anx_screen_expect_policy(void)
{
	thread_t t;
	if (kernel_thread_start(anx_policy_late, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
	else anx_fb_guard_all();
}

// what came of it: 0, or the error
extern "C" void anx_screen_policy(int error)
{
	if (error) anx_fb_guard_all();
	else anx_policy_in = 1;
}
