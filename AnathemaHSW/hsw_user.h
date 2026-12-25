// Whose program is it, for sharing out the engine and memory and for who may open the user client? The real user: who started a set-uid program answers for it.
// WindowServer is the exception: it runs with effective user 88 (_windowserver), real 0 and saved 0 (seen in 27.3, 2026-12-23) and is user 88 here, or it would share
// what root's programs may have and be held back like any other. Only root can get to that state, so no user's program gains by it. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
enum { HSW_DESKTOP = 88 };
static inline bool hswIsDesktop(uint32_t uid, uint32_t real, uint32_t saved) { return uid == HSW_DESKTOP && real == saved && (real == HSW_DESKTOP || !real); }
static inline uint32_t hswUserId(uint32_t uid, uint32_t real, uint32_t saved) { return hswIsDesktop(uid, real, saved) ? (uint32_t)HSW_DESKTOP : real; }
// Who may open it: root; at 2 WindowServer as well (test VMs); at 3 every program, and gpuclient.cpp's mayOpen then asks that its user is logged in at the machine, as for our
// other graphics drivers (owner's decision, 2026-12-23, once the tests have passed). Nobody else at any level
// Without anhswclient the level is HSW_CLIENT_ALL where the desktop is drawn on the chip by default (intel_desk.h), else 0
enum { HSW_CLIENT_ROOT = 1, HSW_CLIENT_DESKTOP = 2, HSW_CLIENT_ALL = 3 };
static inline bool hswMayOpen(uint64_t level, uint32_t uid, uint32_t real, uint32_t saved) { return level && (!uid || level == HSW_CLIENT_ALL || (level == HSW_CLIENT_DESKTOP && hswIsDesktop(uid, real, saved))); }
