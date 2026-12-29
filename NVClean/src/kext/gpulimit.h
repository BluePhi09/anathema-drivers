// gpulimit.h: what one program, and all programs together, may take through the GPU user client.
//
// A program is a task: its connections share one account. Everything that a program can make the kernel or the card hold is
// taken from its account first and given back when it is really gone. A buffer that is closed but still mapped by the program
// keeps its pages, so it stays in the account; so does a connection's account after the last close, until nothing is left in it. The
// task itself is held only while the program is connected: an account may stay for good, a task must not (glimit_close).
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_GPULIMIT_H
#define NVCLEAN_GPULIMIT_H
#include <stdint.h>
#include <IOKit/IOUserClient.h>

enum GLimit {
    GL_SYSTEM,      // bytes: buffers' wired pages, and what the kernel keeps for each object (kObjectCost)
    GL_VIDEO,       // bytes, as RM hands them out: buffers and page tables
    GL_CHANNELS,
    GL_CLIENTS,     // connections
    GL_HOOKS,       // points of sync objects that threads wait for. A signal of the object walks through them under a lock that everybody needs
    GL_IMPORTS,     // buffers over a program's own memory (BO_FROM_USER). Each can be over the same page, and xnu panics at 65536 wirings of one
    GL_KINDS
};

struct GAccount;

bool glimit_init(void);                                     // before the first client, from one thread
// 0 until set: nothing is allowed. others: what all programs but WindowServer may have together, so that some is left for it
void glimit_set(GLimit what, uint64_t program, uint64_t total, uint64_t others = UINT64_MAX);
void glimit_get(GLimit what, uint64_t *program, uint64_t *total);
uint64_t glimit_used(GLimit what);                          // by all programs
uint64_t glimit_left(GAccount *a, GLimit what);             // so much the program could still take

GAccount *glimit_open(task_t task, bool windowServer = false);                         // the program's account, with one connection more; nullptr: too many
void glimit_close(GAccount *a);
bool glimit_take(GAccount *a, GLimit what, uint64_t n);     // all of n or nothing
void glimit_give(GAccount *a, GLimit what, uint64_t n);     // a may be gone after it, if nothing else is in it

#endif
