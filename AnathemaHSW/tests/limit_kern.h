// What NVClean/src/kext/gpulimit.cpp needs of the kernel, for limit_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
typedef struct Task *task_t;
struct IOLock { bool held; };
static inline IOLock *IOLockAlloc() { return new IOLock(); }
static inline void IOLockLock(IOLock *l) { if (l->held) abort(); l->held = true; }
static inline void IOLockUnlock(IOLock *l) { if (!l->held) abort(); l->held = false; }
static inline void *IOMallocZero(size_t n) { return calloc(1, n); }
static inline void IOFree(void *p, size_t) { free(p); }
static inline void task_reference(task_t) {}
static inline void task_deallocate(task_t) {}
typedef const uint32_t *kauth_cred_t;            // effective, real, saved
extern uint32_t testUser[3];
static inline kauth_cred_t kauth_cred_get() { return testUser; }
