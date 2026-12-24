// gpulimit.cpp: the accounts of gpulimit.h. One lock, taken last: nothing else is locked under it.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "gpulimit.h"
#include "../mk.h"
#ifdef AGPU_USER_QUARTERS             // so many quarters of the total for one user's programs together; undefined: no limit for a user
#include <sys/kauth.h>
#ifdef AGPU_USER_ID                  // the driver's own rule for whose program it is; else the real user
uint32_t AGPU_USER_ID(kauth_cred_t);
#else
#define AGPU_USER_ID kauth_cred_getruid
#endif
#endif

struct GAccount {
    GAccount *next;
    task_t task;            // referenced: no other program gets its address while the account is there
    bool windowServer;
    uint64_t used[GL_KINDS];
#ifdef AGPU_USER_QUARTERS
    uint32_t uid;           // the real user: who started a set-uid program answers for it
#endif
};

static IOLock *gl;
static GAccount *accounts;
static uint64_t perProgram[GL_KINDS], inTotal[GL_KINDS], forOthers[GL_KINDS], used[GL_KINDS], usedByOthers[GL_KINDS];

bool glimit_init(void)
{
    if (!gl) gl = IOLockAlloc();
    return gl != nullptr;
}

void glimit_set(GLimit what, uint64_t program, uint64_t total, uint64_t others)
{
    IOLockLock(gl);
    perProgram[what] = program; inTotal[what] = total; forOthers[what] = others;
    IOLockUnlock(gl);
}

void glimit_get(GLimit what, uint64_t *program, uint64_t *total)
{
    IOLockLock(gl);
    *program = perProgram[what]; *total = inTotal[what];
    IOLockUnlock(gl);
}

uint64_t glimit_used(GLimit what) { IOLockLock(gl); uint64_t n = used[what]; IOLockUnlock(gl); return n; }

// used may be over a limit that was lowered since
static bool room(uint64_t have, uint64_t limit, uint64_t n) { return !n || (have <= limit && n <= limit - have); }

static const char *const kWhat[GL_KINDS] = { "system memory", "video memory", "channels", "connections", "waits", "imports" };
static const char *const kArg[GL_KINDS] = { "nvc_lim_sys", "nvc_lim_vram", "nvc_lim_chan", "nvc_lim_conn", "nvc_lim_hook", "nvc_lim_import" };

// a refusal in the log, the first 16 times a boot: which limit, what was asked, what is in use, the boot argument for it
static void tellRefused(GAccount *a, GLimit what, uint64_t n, bool program)
{
    static uint32_t told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) >= 16) return;
    const bool bytes = what == GL_SYSTEM || what == GL_VIDEO;
    const uint64_t have = program ? a->used[what] : used[what], lim = program ? perProgram[what] : inTotal[what];
    mk_log("client: %s refused for task %p: %llu%s more is over the limit %s of %llu%s (%llu in use); boot arg %s%s",
           kWhat[what], (void *)a->task, (unsigned long long)(bytes ? (n + 0xfffff) >> 20 : n), bytes ? " MiB" : "",
           program ? "for one program" : "for all programs", (unsigned long long)(bytes ? lim >> 20 : lim), bytes ? " MiB" : "",
           (unsigned long long)(bytes ? have >> 20 : have), kArg[what], program ? "" : "_all");
}

static bool takeLocked(GAccount *a, GLimit what, uint64_t n)
{
    const bool program = !room(a->used[what], perProgram[what], n);
    if (program || !room(used[what], inTotal[what], n) || (!a->windowServer && !room(usedByOthers[what], forOthers[what], n))) { tellRefused(a, what, n, program); return false; }
#ifdef AGPU_USER_QUARTERS
    // Two programs of one user could take all there is and leave WindowServer, another user, none
    uint64_t users = 0;
    for (GAccount *x = accounts; x; x = x->next) if (x->uid == a->uid) users += x->used[what];
    if (!room(users, inTotal[what] / 4 * AGPU_USER_QUARTERS, n)) { tellRefused(a, what, n, false); return false; }
#endif
    a->used[what] += n;
    used[what] += n;
    if (!a->windowServer) usedByOthers[what] += n;
    return true;
}

// an account with nothing in it, connections included, goes: the caller frees it after the lock
static GAccount *emptyLocked(GAccount *a)
{
    for (uint64_t n : a->used) if (n) return nullptr;
    for (GAccount **pp = &accounts; *pp; pp = &(*pp)->next)
        if (*pp == a) { *pp = a->next; return a; }
    return nullptr;
}

static void freeAccount(GAccount *a)
{
    if (!a) return;
    if (a->task) task_deallocate(a->task);
    IOFree(a, sizeof(*a));
}

GAccount *glimit_open(task_t task, bool windowServer)
{
    GAccount *fresh = (GAccount *)IOMallocZero(sizeof(GAccount)), *a, *gone = nullptr;
    if (!fresh) return nullptr;
    fresh->task = task;
#ifdef AGPU_USER_QUARTERS
    fresh->uid = AGPU_USER_ID(kauth_cred_get());      // the opening program calls
#endif
    fresh->windowServer = windowServer;
    if (task) task_reference(task);
    IOLockLock(gl);
    for (a = accounts; a && a->task != task; a = a->next) ;
    if (!a) { a = fresh; fresh = nullptr; a->next = accounts; accounts = a; }
    if (!takeLocked(a, GL_CLIENTS, 1)) { gone = emptyLocked(a); a = nullptr; }
    IOLockUnlock(gl);
    freeAccount(fresh);
    freeAccount(gone);
    return a;
}

bool glimit_take(GAccount *a, GLimit what, uint64_t n)
{
    IOLockLock(gl);
    bool ok = takeLocked(a, what, n);
    IOLockUnlock(gl);
    return ok;
}

void glimit_give(GAccount *a, GLimit what, uint64_t n)
{
    if (!n) return;             // the caller may have given back the last of it already: then a is gone
    IOLockLock(gl);
    bool sane = n <= a->used[what] && n <= used[what];
    if (sane) { a->used[what] -= n; used[what] -= n; if (!a->windowServer) usedByOthers[what] -= n; }
    GAccount *gone = emptyLocked(a);
    IOLockUnlock(gl);
    if (!sane) mk_trace_error("gpulimit: more of kind %d given back than was taken", (int)what);
    freeAccount(gone);
}

void glimit_close(GAccount *a) { glimit_give(a, GL_CLIENTS, 1); }
