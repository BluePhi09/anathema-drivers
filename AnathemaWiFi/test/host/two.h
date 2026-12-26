/*
 * two.h: a second thread for tests on kit.h: the one on which macOS says that the machine goes to sleep, or that unloads the
 * driver, while the first one is inside a card's start. One of the two runs at a time, and only sleeping hands over, so a
 * run comes out the same every time. The time passes for both: the second goes on once the first has slept long enough.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <pthread.h>
#include <time.h>

inline pthread_mutex_t twoLock = PTHREAD_MUTEX_INITIALIZER; inline pthread_cond_t twoTurn = PTHREAD_COND_INITIALIZER;
inline volatile bool twoRuns = false, twoLives = false;         /* the second thread's turn; it has not ended */
inline uint64_t twoDue = 0, twoSince = 0;                       /* when it wakes; the time at which its turn began */
inline int twoAt = 0, twoWaits = 0;                             /* it begins at this wait of the first thread (from 1); how many there were */
inline bool twoHangs = false;                                   /* that wait does not end before the second thread has */
inline void (*twoWork)() = nullptr;
inline thread_local bool twoSecond = false;

/* the first thread waits for its turn: not for ever, the second may need a lock that the first holds */
static inline void twoHand()
{
	timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 2;
	pthread_mutex_lock(&twoLock);
	twoSince = kitNs; twoRuns = true; pthread_cond_broadcast(&twoTurn);
	while (twoRuns && !pthread_cond_timedwait(&twoTurn, &twoLock, &t)) {}
	pthread_mutex_unlock(&twoLock);
}
static void *twoMain(void *)
{
	twoSecond = true;
	pthread_mutex_lock(&twoLock);
	while (!twoRuns) pthread_cond_wait(&twoTurn, &twoLock);
	pthread_mutex_unlock(&twoLock);
	twoWork();
	pthread_mutex_lock(&twoLock);
	twoLives = twoRuns = false; pthread_cond_broadcast(&twoTurn);
	pthread_mutex_unlock(&twoLock);
	return nullptr;
}
/* somebody sleeps: from kitOnSleep, and from whatever else the driver under test waits with */
static inline void twoSlept()
{
	if (twoSecond) {
		pthread_mutex_lock(&twoLock);
		twoDue = kitNs; if (kitNs > twoSince) kitNs = twoSince;         /* its sleep has yet to pass */
		twoRuns = false; pthread_cond_broadcast(&twoTurn);
		while (!twoRuns) pthread_cond_wait(&twoTurn, &twoLock);
		pthread_mutex_unlock(&twoLock);
		return;
	}
	if (++twoWaits == twoAt) {
		pthread_t t;
		twoLives = true; twoDue = kitNs;
		pthread_create(&t, nullptr, twoMain, nullptr); pthread_detach(t);
		twoHand();
		while (twoHangs && twoLives) { if (kitNs < twoDue) kitNs = twoDue; twoHand(); }
	} else if (twoLives && kitNs >= twoDue) {
		twoHand();
	}
}
static inline void twoBegin(int at, void (*work)(), bool hangs = false) { twoAt = at; twoWaits = 0; twoWork = work; twoHangs = hangs; }
/* the first thread is through: the second to its end. False if its moment never came */
static inline bool twoEnd()
{
	bool was = twoAt && twoWaits >= twoAt;
	twoAt = 0;
	while (twoLives) { if (kitNs < twoDue) kitNs = twoDue; twoHand(); }
	return was;
}
