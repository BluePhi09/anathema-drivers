/* host stand-in: one thread, so locks only count; a sleep records that the waiter would block. SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <functional>
struct IOLock { int held; };
enum { THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, THREAD_INTERRUPTED = 2, THREAD_ABORTSAFE = 1, THREAD_UNINT = 0 };
extern int synccheck_wakeups, synccheck_sleeps;
inline std::function<void()> synccheck_asleep;     /* what others do while the next sleeper sleeps. Did it wake anybody? */
inline int synccheck_forever;      /* sleeps without a time limit; the tenth is interrupted, or a waiter would never come back */
static inline IOLock *IOLockAlloc(void) { static IOLock l; return &l; }
static inline void IOLockLock(IOLock *l) { l->held++; }
static inline void IOLockUnlock(IOLock *l) { l->held--; }
/* What another thread does while this one sleeps: synccheck_other or synccheck_asleep, once. The sleep ends well only if that wakes the very
 * event it is on. After synccheck_other it is else counted as overslept: with a wait without a limit the program would hang there. */
extern void (*synccheck_other)(void);
extern void *synccheck_event;
extern int synccheck_overslept;
static inline void IOLockWakeup(IOLock *, void *e, bool) { synccheck_wakeups++; if (e == synccheck_event) synccheck_event = nullptr; }
/* 1 woken, 0 not, -1 nobody else is there */
static inline int synccheck_woken(IOLock *l, void *e)
{
    void (*other)(void) = synccheck_other;
    auto f = std::move(synccheck_asleep);
    synccheck_sleeps++; synccheck_other = nullptr; synccheck_asleep = nullptr;
    if (!other && !f) return -1;
    synccheck_event = e;
    l->held--; if (other) other(); if (f) f(); l->held++;
    if (!synccheck_event) return 1;
    synccheck_event = nullptr; if (other) synccheck_overslept++;
    return 0;
}
static inline int IOLockSleep(IOLock *l, void *e, int)
{
    const bool other = synccheck_other;
    const int w = synccheck_woken(l, e);
    if (w > 0) return THREAD_AWAKENED;
    if (other) return THREAD_TIMED_OUT;
    return ++synccheck_forever % 10 ? THREAD_AWAKENED : THREAD_INTERRUPTED;
}
static inline int IOLockSleepDeadline(IOLock *l, void *e, uint64_t, int) { return synccheck_woken(l, e) > 0 ? THREAD_AWAKENED : THREAD_TIMED_OUT; }
