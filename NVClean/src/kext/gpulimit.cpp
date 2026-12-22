// gpulimit.cpp: the accounts of gpulimit.h. One lock, taken last: nothing else is locked under it.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "gpulimit.h"
#include "../mk.h"

struct GAccount {
    GAccount *next;
    task_t task;            // referenced: no other program gets its address while the account is there
    uint64_t used[GL_KINDS];
};

static IOLock *gl;
static GAccount *accounts;
static uint64_t perProgram[GL_KINDS], inTotal[GL_KINDS], used[GL_KINDS];

bool glimit_init(void)
{
    if (!gl) gl = IOLockAlloc();
    return gl != nullptr;
}

void glimit_set(GLimit what, uint64_t program, uint64_t total)
{
    IOLockLock(gl);
    perProgram[what] = program; inTotal[what] = total;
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

static bool takeLocked(GAccount *a, GLimit what, uint64_t n)
{
    if (!room(a->used[what], perProgram[what], n) || !room(used[what], inTotal[what], n)) return false;
    a->used[what] += n;
    used[what] += n;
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

GAccount *glimit_open(task_t task)
{
    GAccount *fresh = (GAccount *)IOMallocZero(sizeof(GAccount)), *a, *gone = nullptr;
    if (!fresh) return nullptr;
    fresh->task = task;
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
    if (sane) { a->used[what] -= n; used[what] -= n; }
    GAccount *gone = emptyLocked(a);
    IOLockUnlock(gl);
    if (!sane) mk_trace_error("gpulimit: more of kind %d given back than was taken", (int)what);
    freeAccount(gone);
}

void glimit_close(GAccount *a) { glimit_give(a, GL_CLIENTS, 1); }
