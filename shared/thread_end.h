/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * thread_end.h: a driver that goes waits for its own thread's real end, however long that takes: whoever stops waiting after some
 * seconds frees memory, locks and in the end the code under a thread that is still in a step on a card that does not answer.
 * So that it does not take long, the thread gives up: from the moment the driver goes, whatever the thread waits for comes back
 * at once as "no answer" (anaThreadGivesUp in the driver's waits), and it sends the card nothing more. The one that waits still
 * can: it switches the card off afterwards.
 *
 *	start	running = true; if (kernel_thread_start(main, this, &thread) != KERN_SUCCESS) running = false;
 *	thread	loop(); anaThreadOver(&running);
 *	end	going = true; wake the thread; anaThreadEnd(&thread, &running, "its name");
 * Copyright (c) 2026 the Anathema project.
 */
#ifndef ANA_THREAD_END_H
#define ANA_THREAD_END_H
#include <IOKit/IOLib.h>
#include <kern/thread.h>

/* asked by a wait: this is the driver's own thread, and the driver goes */
static inline bool anaThreadGivesUp(thread_t thread, bool going)
{
	return going && thread && current_thread() == thread;
}

/* the thread's last act */
static inline void anaThreadOver(volatile bool *running)
{
	__sync_synchronize();
	*running = false;
	thread_terminate(current_thread());
}

static inline void anaThreadEnd(thread_t *thread, volatile bool *running, const char *who)
{
	if (!*thread)
		return;
	for (unsigned ms = 0; *running; ms += 10) {
		if (ms && ms % 5000 == 0)
			IOLog("%s: waiting for its thread for %u s, the card does not answer\n", who, ms / 1000);
		IOSleep(10);
	}
	__sync_synchronize();
	IOSleep(10);                            /* its last few instructions are this kext's code too */
	thread_deallocate(*thread);
	*thread = nullptr;
}
#endif
