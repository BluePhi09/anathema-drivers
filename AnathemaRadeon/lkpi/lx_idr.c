/* SPDX-License-Identifier: MIT */
/* FreeBSD's linux_idr.c with its "per-CPU" preload cache made one cache for all.
 *
 * idr_preload() locks the cache of the CPU it runs on and idr_preload_end() unlocks the cache of the CPU it runs on;
 * sched_pin() keeps the two the same on FreeBSD. It does not keep an XNU thread anywhere, so a thread that moved in
 * between released a lock it did not hold ("unlocking mutex lnxspin held by 0", seen from GEM create) and left its
 * own held. With one index the lock serializes the preload sections; it is a sleeping mutex here. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/pcpu.h>
#undef curcpu
#define curcpu 0
#include <compat/linuxkpi/common/src/linux_idr.c>
