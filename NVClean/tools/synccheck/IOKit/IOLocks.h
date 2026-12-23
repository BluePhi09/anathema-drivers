/* host stand-in: one thread, so locks only count; a sleep records that the waiter would block. SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
struct IOLock { int held; };
enum { THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, THREAD_INTERRUPTED = 2, THREAD_ABORTSAFE = 1, THREAD_UNINT = 0 };
extern int synccheck_wakeups, synccheck_sleeps;
static inline IOLock *IOLockAlloc(void) { static IOLock l; return &l; }
static inline void IOLockLock(IOLock *l) { l->held++; }
static inline void IOLockUnlock(IOLock *l) { l->held--; }
static inline void IOLockWakeup(IOLock *, void *, bool) { synccheck_wakeups++; }
static inline int IOLockSleep(IOLock *, void *, int) { synccheck_sleeps++; return THREAD_TIMED_OUT; }
static inline int IOLockSleepDeadline(IOLock *, void *, uint64_t, int) { synccheck_sleeps++; return THREAD_TIMED_OUT; }
