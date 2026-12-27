// accelkeep.cpp: the record of accelstate.h on the disk, "may this start draw the desktop on the card?". Used by NVClean (nvclean.accel,
// read by the companion app) and by AnathemaHSW (its build.sh gives ACCEL_NAME). Whoever builds it has persist_context().
// SPDX-License-Identifier: MIT
#ifndef NVC_BUILD_ID
#define NVC_BUILD_ID "unknown"
#endif
#ifndef ACCEL_NAME
#define ACCEL_NAME "nvclean"
#endif
#include <IOKit/IOLib.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include "../mk.h"
#include "accelkeep.h"

void persist_field(const char *rec, const char *key, char *out, size_t size)
{
    size_t k = strlen(key);
    for (const char *p = rec; *p; ) {
        if (!strncmp(p, key, k) && p[k] == ' ') {
            p += k + 1;
            size_t i = 0;
            while (*p && *p != '\n' && i + 1 < size) out[i++] = *p++;
            out[i] = 0;
            return;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    out[0] = 0;
}

// Text of a fixed size in one sector, on the drive before anything is tried. The companion app reads it for its message.
// One thread writes it as long as the system runs: a failure may come hours after persist_close, and on WindowServer's own
// thread, whose user may not write there.
static const char kAccelPath[] = "/private/var/db/" ACCEL_NAME ".accel";
static const unsigned kAccelSize = 512;
static IOLock *accelLock;
static AccelRecord accel;               // under accelLock, as the rest here
static char accelCard[32];              // the card it is about
static char accelWhy[160];
static uint32_t accelAsked, accelDone;
static bool accelKept;

static int accelFile(vfs_context_t c, char *t, bool write)
{
    vnode_t v = nullptr;
    int e = vnode_open(kAccelPath, O_CREAT | FREAD | FWRITE, 0644, 0, &v, c);
    if (e) return e;
    uio_t u = vnode_isreg(v) ? uio_create(1, 0, UIO_SYSSPACE, write ? UIO_WRITE : UIO_READ) : nullptr;
    if (!u) {
        e = EINVAL;
    } else {
        uio_addiov(u, CAST_USER_ADDR_T(t), kAccelSize);
        e = write ? VNOP_WRITE(v, u, IO_SYNC, c) : VNOP_READ(v, u, 0, c);
        if (write && !e && uio_resid(u)) e = ENOSPC;
        uio_free(u);
        if (write && !e) VNOP_IOCTL(v, F_FULLFSYNC, nullptr, 0, c);
    }
    vnode_close(v, FREAD | FWRITE, c);
    return e;
}

static void accelKeeper(void *)
{
    vfs_context_t c = vfs_context_create(nullptr);
    char *t = (char *)IOMallocZero(kAccelSize);
    IOLockLock(accelLock);
    for (;;) {
        while (accelAsked == accelDone) IOLockSleep(accelLock, &accelAsked, THREAD_UNINT);
        const uint32_t n = accelAsked;
        int e = ENOMEM;
        if (c && t) {
            memset(t, '\n', kAccelSize);
            const int len = snprintf(t, kAccelSize, ACCEL_NAME "-accel 1\nbuild %s\ncard %s\nstate %s\nbad %u\nhung %u\nlate %u\nlost %u\nlostoff %u\nwhy %s\n",
                                     NVC_BUILD_ID, accelCard, kAccelName[accel.state], accel.bad, accel.hung, accel.late, accel.lostAt, accel.lostOff, accelWhy[0] ? accelWhy : "-");
            if (len > 0 && len < (int)kAccelSize) t[len] = '\n';
            IOLockUnlock(accelLock);
            e = accelFile(c, t, true);
            IOLockLock(accelLock);
        }
        if (e) mk_log("acceleration record: write failed (%d)", e);
        accelKept = !e;
        accelDone = n;
        IOLockWakeup(accelLock, &accelDone, false);
    }
}

// accelLock held. Written when it returns true; a disk that takes longer than five seconds is not waited for.
static bool accelKeep(const char *why)
{
    AbsoluteTime until;
    strlcpy(accelWhy, why ? why : "", sizeof(accelWhy));
    const uint32_t mine = ++accelAsked;
    IOLockWakeup(accelLock, &accelAsked, false);
    clock_interval_to_deadline(5, NSEC_PER_SEC, &until);
    while ((int32_t)(accelDone - mine) < 0)
        if (IOLockSleepDeadline(accelLock, &accelDone, until, THREAD_UNINT) == THREAD_TIMED_OUT) return false;
    return accelKept;
}

// On the start-up thread after persist_open, before the card is touched.
int persist_accel_start(bool want, bool force, const char *cardId, int *card, char *why, size_t size)
{
    char b[32] = {}, c[32] = {}, st[16] = {}, bad[8] = {}, hung[8] = {}, late[8] = {}, lost[16] = {}, lostOff[8] = {};
    *card = kCardStart;
    vfs_context_t const ctx = accelLock ? nullptr : persist_context();
    if (!ctx) return kAccelNoRecord;       // no Data volume to write to; a second card has no record of its own
    char *t = (char *)IOMallocZero(kAccelSize + 1);
    if (!t || !(accelLock = IOLockAlloc()) || mk_thread_start(accelKeeper, nullptr)) {
        if (t) IOFree(t, kAccelSize + 1);
        return kAccelNoRecord;
    }
    accelFile(ctx, t, false);
    persist_field(t, "build", b, sizeof(b));
    persist_field(t, "state", st, sizeof(st));
    persist_field(t, "card", c, sizeof(c));
    persist_field(t, "bad", bad, sizeof(bad));
    persist_field(t, "hung", hung, sizeof(hung));
    persist_field(t, "late", late, sizeof(late));
    persist_field(t, "lost", lost, sizeof(lost));
    persist_field(t, "lostoff", lostOff, sizeof(lostOff));
    persist_field(t, "why", why, size);
    IOFree(t, kAccelSize + 1);
    IOLockLock(accelLock);
    accel.state = accelStateOf(st);
    accel.bad = bad[0] >= '0' && bad[0] <= '9' ? (uint32_t)(bad[0] - '0') : 0;
    accel.hung = hung[0] >= '0' && hung[0] <= '9' ? (uint32_t)(hung[0] - '0') : 0;
    accel.late = late[0] == '1';
    accel.lostAt = 0;
    for (const char *p = lost; *p >= '0' && *p <= '9'; p++) accel.lostAt = accel.lostAt * 10 + (uint32_t)(*p - '0');
    accel.lostOff = lostOff[0] == '1';
    strlcpy(accelCard, cardId, sizeof(accelCard));
    const bool same = (!strcmp(b, NVC_BUILD_ID) || accel.lostOff) && !strcmp(c, cardId), any = b[0] != 0;
    const AccelRecord before = accel;
    *card = accelCardAtStart(accel, same, force, mk_boot_died());
    const bool stopped = same && accel.state == kAccelTrying;
    const bool leave = *card == kCardLeave;
    const bool use = !leave && want && !force && accelAtStart(accel, true, false);
    if (leave) strlcpy(why, "the card did not finish starting, twice in a row", size);
    else if (stopped && !use) strlcpy(why, "the last start stopped before the desktop had run for a while", size);
    const bool changed = !any || !same || force || use || accel.state != before.state || accel.bad != before.bad || accel.hung != before.hung || accel.late != before.late;
    // a card that never draws the desktop gets a file only when there is something to say
    const bool kept = !changed || (!want && !any && !accel.hung) || accelKeep(use ? "" : why);
    const int rc = leave ? kAccelStaysOff : force || !want ? kAccelNotWanted : !kept ? kAccelNoRecord : use ? kAccelUse
                 : accel.state == kAccelOff ? kAccelStaysOff : kAccelRests;
    IOLockUnlock(accelLock);
    return rc;
}

void persist_accel_result(bool good, const char *why)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    if (good) accelGood(accel); else accelFailed(accel);
    accelKeep(why);
    IOLockUnlock(accelLock);
}

// The processes that ran or wanted to in the last minute, on average: a slow PC shows there. (WindowServer's own processor time would say more,
// but no interface for kexts has it.)
struct LoadText { char text[16]; };
static LoadText loadNow()
{
    LoadText t = { "unknown" };
    struct { uint32_t ldavg[3]; long fscale; } l = {};      // struct loadavg, which not every SDK shows to kexts
    size_t size = sizeof(l);
    if (!sysctlbyname("vm.loadavg", &l, &size, nullptr, 0) && l.fscale > 0)
        snprintf(t.text, sizeof(t.text), "%u.%02u", (unsigned)(l.ldavg[0] / l.fscale), (unsigned)(l.ldavg[0] % l.fscale * 100 / l.fscale));
    return t;
}

// What there is to see when acceleration is switched off because no picture came.
void accel_no_picture_log(AccelWait verdict, uint64_t waited, uint64_t limit, uint64_t firstOpen, const AccelJobs &jobs)
{
    char age[64];
    if (jobs.out) snprintf(age, sizeof(age), "one is out, the card finished nothing for %u ms", jobs.ageMs);
    else strlcpy(age, jobs.known ? "none is out" : "nobody has looked at them yet", sizeof(age));
    mk_log("desktop: no picture in %llu ms (limit %llu ms, WindowServer's first open %llu ms after the start): %s", waited / 1000000,
           limit / 1000000, firstOpen / 1000000, verdict == kAccelStuck ? "the card is stuck" : "the PC is slow, nothing against the card");
    mk_log("desktop: WindowServer's jobs on the card: %u submitted, %u finished, %s; load %s", jobs.submitted, jobs.finished, age, loadNow().text);
}

void persist_accel_slow(const char *why)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    accelSlow(accel);
    accelKeep(why);
    IOLockUnlock(accelLock);
}

void persist_accel_lost(const char *why, bool shown)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    uint32_t sec, usec;
    mk_wall_time(&sec, &usec);
    accelLost(accel, sec, shown);
    accelKeep(why);
    IOLockUnlock(accelLock);
}

void persist_accel_card(bool late, bool write)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    if (accelCardOver(accel, late) && write) accelKeep(accelWhy[0] ? accelWhy : late ? "the card did not finish starting" : "");
    IOLockUnlock(accelLock);
}

void persist_accel_server(bool there, bool some)
{
    if (!accelLock) return;
    IOLockLock(accelLock);
    if (accelServerThere(accel, there, some)) accelKeep("");
    IOLockUnlock(accelLock);
}
