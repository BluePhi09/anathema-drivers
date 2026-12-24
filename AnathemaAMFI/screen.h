// SPDX-License-Identifier: MIT
/* The screen belongs to WindowServer's account (_windowserver, 88) and to root, as which it runs in the installer. Every IOFramebuffer has two connections:
 *   type 0, the server's: everything. Nobody else gets it.
 *   type 1, shared by all programs: the pointer's memory (100, read only), which Safari, Maps, System Settings, Calculator and others map. The connection stays open to all, but 100
 *           is the only memory it gives them: every other number is refused, the picture's (110) and whatever a driver hands out besides.
 * Our own framebuffer drivers ask for type 0 themselves (shared/screen_rights.h); this file is for all drivers, Apple's IONDRVFramebuffer included, which shows the picture on every
 * card that no driver of ours takes. The rules are here, apart from the kernel, for tests/screen_test.c; screen.cpp asks them. */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { ANX_FB_SERVER = 0, ANX_FB_SHARED = 1, ANX_FB_POINTER = 100 };   /* kIOFBServerConnectType, kIOFBSharedConnectType, kIOFBCursorMemory */

/* IOUserClient::clientMemoryForType's place in 27.3's function table, counted from the first function. screen.cpp guards nothing if the headers it is built with say another one (then the
 * shared connection is refused), and the collection isn't linked if Apple's table does (crates/anathema-core/src/kc.rs, whose number a test compares with this line). */
#define ANX_SHARED_MAP_SLOT 292

static inline int anx_screen_owner(unsigned int uid) { return uid == 0 || uid == 88; }

/* may this account open a framebuffer's connection of this type? */
static inline int anx_screen_may_open(unsigned int type, unsigned int uid) { return type != ANX_FB_SERVER || anx_screen_owner(uid); }

/* may this account map this memory through the shared connection? */
static inline int anx_screen_may_map(unsigned int memory, unsigned int uid) { return memory == ANX_FB_POINTER || anx_screen_owner(uid); }

/* the same while the security policy that asks for the two above isn't in: a program gets neither connection, as nothing would look at what it maps */
static inline int anx_screen_may_open_unguarded(unsigned int type, unsigned int uid) { return type > ANX_FB_SHARED || anx_screen_owner(uid); }

/* A copy of a class's function table (two words in front, then the functions up to a 0, as kexts have them) with one function replaced; the old one goes to *was.
 * Entries copied, or 0: no room, or the table ends before the slot. */
static inline size_t anx_table_copy(const uintptr_t *table, uintptr_t *to, size_t room, size_t slot, uintptr_t fn, uintptr_t *was) {
    size_t n = 0;
    while (n < room && table[n]) n++;
    if (n == room || slot >= n) return 0;
    to[0] = table[-2]; to[1] = table[-1];
    for (size_t i = 0; i <= n; i++) to[2 + i] = table[i];
    *was = table[slot];
    to[2 + slot] = fn;
    return n;
}
