// keep.cpp: the lines of keep.h as the property "NVClean log" of the card's PCI device, where anybody can read them, without root, as long as
// the system runs. The PCI device stays when the driver refuses the card or its start fails; a service of ours might not.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "kext.h"
#include "keep.h"

static const uint32_t kPublishUs = 1000000;    // lines are collected this long; nothing runs while none come
static Keep keep;
static IOSimpleLock *keepLock;                  // also taken in interrupt context: only with interrupts off, only to copy
static mk_timer *keepTimer;
static volatile UInt32 keepArmed;
static IOPCIDevice *keepCard;                   // under keepOn
static IOLock *keepOn;
static bool keepTaken;

static void publish(void *)
{
    OSCompareAndSwap(1, 0, &keepArmed);         // first: a line that comes from here on asks again
    const unsigned size = sizeof(Keep) + Keep::kText;
    char *m = (char *)IOMalloc(size);
    if (!m) return;                             // the next line tries again
    Keep *k = (Keep *)m;
    char *text = m + sizeof(Keep);
    IOLockLock(keepOn);                         // one at a time, so that an older text never follows a newer one
    const IOInterruptState on = IOSimpleLockLockDisableInterrupt(keepLock);
    memcpy(k, &keep, sizeof(keep));
    IOSimpleLockUnlockEnableInterrupt(keepLock, on);
    char head[96];
    snprintf(head, sizeof(head), "NVClean build %s, %u lines", mk_build_id(), k->lines);
    k->text(text, Keep::kText, head);
    if (keepCard) keepCard->setProperty("NVClean log", text);
    IOLockUnlock(keepOn);
    IOFree(m, size);
}

void keep_init(void)
{
    if (!keepOn) keepOn = IOLockAlloc();
    if (!keepTimer) keepTimer = mk_timer_alloc(publish, nullptr);
    if (!keepLock && keepOn && keepTimer) keepLock = IOSimpleLockAlloc();     // last: with it the lines are taken
}

// The card whose device shows the lines: the last one looked at, until the driver starts one.
void keep_card(IOPCIDevice *pci, bool taken)
{
    if (!keepLock) return;
    pci->retain();
    IOLockLock(keepOn);
    IOPCIDevice *old = pci;
    if (!keepTaken) { old = keepCard; keepCard = pci; keepTaken = taken; }
    IOLockUnlock(keepOn);
    OSSafeReleaseNULL(old);
    if (OSCompareAndSwap(0, 1, &keepArmed)) mk_timer_arm(keepTimer, kPublishUs);
}

void keep_line(const char *stamp, const char *line)
{
    if (!keepLock) return;
    const IOInterruptState on = IOSimpleLockLockDisableInterrupt(keepLock);
    keep.add(stamp, line);
    IOSimpleLockUnlockEnableInterrupt(keepLock, on);
    if (!keepArmed && OSCompareAndSwap(0, 1, &keepArmed)) mk_timer_arm(keepTimer, kPublishUs);
}

// The kext is being unloaded: no object of ours is left, so nobody logs any more. The text stays with the device.
//
// Most of our threads (the record's writer and flusher, the clients' poller, RM's) run as long as the system does, and an unload takes
// their code and locks away: refused once there was one, xnu then keeps the kext. The start-up thread's reference (gpu.cpp) does not
// cover a card that was refused before it, whose record threads run all the same.
extern "C" kern_return_t keep_unload(kmod_info_t *, void *)
{
    if (mk_threads_ran()) return KERN_FAILURE;
    if (!keepLock) return KERN_SUCCESS;
    mk_timer_cancel_wait(keepTimer);
    publish(nullptr);
    mk_timer_free(keepTimer);
    keepTimer = nullptr;
    OSSafeReleaseNULL(keepCard);
    IOSimpleLockFree(keepLock);
    keepLock = nullptr;
    IOLockFree(keepOn);
    keepOn = nullptr;
    return KERN_SUCCESS;
}
