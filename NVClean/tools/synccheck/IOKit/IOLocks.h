/* host stand-in: one thread, so locks only count; a sleep records that the waiter would block. SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
struct IOLock { int held; };
enum { THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, THREAD_INTERRUPTED = 2, THREAD_ABORTSAFE = 1, THREAD_UNINT = 0 };
extern int synccheck_wakeups, synccheck_sleeps;
static inline IOLock *IOLockAlloc(void) { static IOLock l; return &l; }
static inline void IOLockLock(IOLock *l) { l->held++; }
static inline void IOLockUnlock(IOLock *l) { l->held--; }
/* What another thread does while this one sleeps: synccheck_other, once. The sleep ends well only if that wakes the very event it is on;
 * else it is counted as overslept: with a wait without a limit the program would hang there. */
extern void (*synccheck_other)(void);
extern void *synccheck_event;
extern int synccheck_overslept;
static inline void IOLockWakeup(IOLock *, void *e, bool) { synccheck_wakeups++; if (e == synccheck_event) synccheck_event = nullptr; }
static inline int IOLockSleep(IOLock *l, void *e, int)
{
    void (*other)(void) = synccheck_other;
    synccheck_sleeps++;
    if (!other) return THREAD_TIMED_OUT;
    synccheck_other = nullptr; synccheck_event = e;
    l->held--; other(); l->held++;
    if (!synccheck_event) return THREAD_AWAKENED;
    synccheck_event = nullptr; synccheck_overslept++;
    return THREAD_TIMED_OUT;
}
static inline int IOLockSleepDeadline(IOLock *l, void *e, uint64_t, int) { return IOLockSleep(l, e, 0); }
