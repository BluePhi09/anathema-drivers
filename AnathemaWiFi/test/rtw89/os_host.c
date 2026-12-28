/*
 * os_host.c: the rtw_os_* functions of rtw89_os.h on a normal system with threads, for the host tests. Time is virtual:
 * a sleep moves the clock at once and waits only a moment, so that the driver's long waits don't hold up a test.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "os_host.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;	/* one for all: whoever wakes looks again */
static uint64_t skipped, generation;
static __thread int have_lock;
__thread void (*host_on_sleep)(void);
void (*host_on_worker_sleep)(void);			/* the same for the driver's own threads */
static __thread int is_worker;
unsigned host_logs; char host_last[512];
const char *host_awaits; unsigned host_heard;		/* lines with this text */
size_t host_mem; int host_quiet; uint8_t host_cfg[4096];
void rtw_lnx_worker(int wiphy);

void rtw_os_lock(void) { pthread_mutex_lock(&lock); have_lock = 1; }
void rtw_os_unlock(void) { have_lock = 0; pthread_mutex_unlock(&lock); }
void rtw_os_log(const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	vsnprintf(host_last, sizeof host_last, f, ap);
	va_end(ap);
	host_logs++;
	if (host_awaits && strstr(host_last, host_awaits))
		host_heard++;
	if (!host_quiet)
		fputs(host_last, stderr);
}
int host_mem_fail; __thread bool host_mem_spare;	/* FAIL: as host_dma_fail, for ordinary memory; SPARE: this thread (the made-up card's) is not meant */
void *rtw_os_alloc(size_t n)
{
	int f = __atomic_load_n(&host_mem_fail, __ATOMIC_RELAXED);
	if (f && !host_mem_spare && (f < 0 || !__atomic_sub_fetch(&host_mem_fail, 1, __ATOMIC_RELAXED)))
		return NULL;
	__atomic_add_fetch(&host_mem, n, __ATOMIC_RELAXED);
	return malloc(n);
}
void rtw_os_free(void *p, size_t n) { __atomic_sub_fetch(&host_mem, n, __ATOMIC_RELAXED); free(p); }
uint64_t (*host_clock)(void);				/* the test's own clock instead of the real one */
bool (*host_sleeps)(uint64_t us);			/* a sleep on that clock, without the lock. false: not here, skip the time as usual */
uint64_t rtw_os_now_ns(void)
{
	struct timespec t;
	if (host_clock)
		return host_clock() + __atomic_load_n(&skipped, __ATOMIC_RELAXED);
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec + __atomic_load_n(&skipped, __ATOMIC_RELAXED);
}
uint32_t rtw_os_random(void) { return (uint32_t)random(); }
bool host_nameless;
bool rtw_os_machine(uint8_t *out, size_t n) { for (size_t i = 0; i < n; i++) out[i] = (uint8_t)(0x35 + 7 * i); return !host_nameless; }
void rtw_os_delay_us(uint32_t us) { __atomic_add_fetch(&skipped, us * 1000ull, __ATOMIC_RELAXED); }
void rtw_os_sleep_us(uint64_t us)
{
	if (!have_lock)
		abort();
	rtw_os_unlock();
	if (!host_sleeps || !host_sleeps(us)) {
		__atomic_add_fetch(&skipped, us * 1000, __ATOMIC_RELAXED);
		usleep(5);
	}
	if (host_on_sleep)
		host_on_sleep();
	else if (is_worker && host_on_worker_sleep)
		host_on_worker_sleep();
	rtw_os_lock();
}
/* The driver's own threads: how many there are, and how many wait and haven't been woken since. All of them: nothing goes on by itself */
static int workers, resting;
volatile unsigned host_worker_nap;				/* us they get no processor for after each wake-up, as on a busy PC */
static pthread_cond_t rests = PTHREAD_COND_INITIALIZER;
int rtw_os_wait(void *chan, uint64_t ns)
{
	struct timespec t;
	uint64_t g = generation;
	int r = 0;
	(void)chan;
	if (!have_lock)
		abort();
	clock_gettime(CLOCK_REALTIME, &t);
	ns += (uint64_t)t.tv_nsec;
	t.tv_sec += (time_t)(ns / 1000000000);
	t.tv_nsec = (long)(ns % 1000000000);
	if (is_worker) {
		resting++;
		pthread_cond_broadcast(&rests);
	}
	while (g == generation && !r)
		r = pthread_cond_timedwait(&cv, &lock, &t);
	if (is_worker && g == generation)
		resting--;					/* (rtw_os_wake() has counted the others) */
	if (is_worker && host_worker_nap) {
		rtw_os_unlock();
		usleep(host_worker_nap);
		rtw_os_lock();
	}
	return r;
}
void rtw_os_wake(void *chan) { (void)chan; generation++; resting = 0; pthread_cond_broadcast(&cv); }
void *rtw_os_self(void) { static __thread char me; return &me; }
static struct { uint64_t bus; size_t n; char *p; } dma[4096];
int host_dma_fail; unsigned host_dma_blocks;		/* FAIL: count down to an allocation that fails, 0 never, -1 all of them */
void *rtw_os_dma_alloc(size_t n, uint64_t *bus, void **handle)
{
	static uint64_t next = 0x10000000;		/* never the same address again: old ones are noticed */
	unsigned i = 0;
	if (host_dma_fail < 0 || (host_dma_fail && !--host_dma_fail))
		return NULL;
	while (dma[i].p)
		if (++i == 4096)
			return NULL;
	n = (n + 4095) & ~4095ull;
	dma[i].p = aligned_alloc(4096, n);
	memset(dma[i].p, 0, n);
	*bus = dma[i].bus = next;
	dma[i].n = n;
	next += n + 4096;
	if (next > 0xf0000000)
		next = 0x10000000;
	host_dma_blocks++;
	*handle = &dma[i];
	return dma[i].p;
}
void rtw_os_dma_free(void *handle)
{
	unsigned i = (unsigned)((__typeof__(&dma[0]))handle - dma);
	memset(dma[i].p, 0xdb, dma[i].n);
	free(dma[i].p);
	dma[i].p = NULL;
	host_dma_blocks--;
}
void *host_dma(uint64_t bus, size_t n)
{
	for (unsigned i = 0; i < 4096; i++)
		if (dma[i].p && bus >= dma[i].bus && bus + n <= dma[i].bus + dma[i].n)
			return dma[i].p + (bus - dma[i].bus);
	return NULL;
}
int host_locked(void) { return have_lock; }
char host_bar[1 << 20];
void *rtw_os_bar(void *os) { (void)os; return host_bar; }
size_t rtw_os_bar_len(void *os) { (void)os; return sizeof host_bar; }
__attribute__((weak)) uint32_t host_mmio_read(const volatile void *a, int size) { (void)a; (void)size; abort(); }
__attribute__((weak)) void host_mmio_write(volatile void *a, int size, uint32_t v) { (void)a; (void)size; (void)v; abort(); }
uint32_t rtw_os_cfg_read(void *os, int off, int size) { uint32_t v = 0; (void)os; memcpy(&v, host_cfg + off, (size_t)size); return v; }
void rtw_os_cfg_write(void *os, int off, int size, uint32_t v) { (void)os; memcpy(host_cfg + off, &v, (size_t)size); }
const char *host_fw_dir;
int rtw_os_firmware(const char *name, const uint8_t **p, size_t *n)
{
	char path[1024];
	/* what the kext strips, and no more (rtw89_xnu.cpp): another folder is not found there either */
	const char *b = strncmp(name, "rtw89/", 6) ? name : name + 6;
	FILE *f;
	long len;
	uint8_t *d;
	if (!host_fw_dir || strchr(b, '/'))
		return -1;
	snprintf(path, sizeof path, "%s/%s", host_fw_dir, b);
	if (!(f = fopen(path, "rb")))
		return -1;
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	rewind(f);
	d = malloc((size_t)len);
	if (fread(d, 1, (size_t)len, f) != (size_t)len)
		abort();
	fclose(f);
	*p = d;
	*n = (size_t)len;
	return 0;
}
volatile int host_kicked;
void rtw_os_kick(void) { host_kicked = 1; }
int host_master; void (*host_on_master)(int on);
void rtw_os_bus_master(void *os, bool on) { (void)os; host_master = on; if (host_on_master) host_on_master(on); }

/* until those threads have done all that is due by the test's clock, however busy the PC is. Not with the lock held */
void host_settle(void)
{
	struct timespec t;
	rtw_os_lock();
	rtw_os_wake(NULL);					/* the clock may have moved: they look again */
	clock_gettime(CLOCK_REALTIME, &t);
	t.tv_sec += 60;
	while (resting < workers)
		if (pthread_cond_timedwait(&rests, &lock, &t)) {
			fprintf(stderr, "FAIL: the driver's threads don't come to rest\n");
			abort();
		}
	rtw_os_unlock();
}

static void *worker(void *a)
{
	is_worker = 1;
	rtw_os_lock();
	rtw_lnx_worker(a != NULL);
	workers--;
	pthread_cond_broadcast(&rests);
	rtw_os_unlock();
	return NULL;
}
void host_threads(void)
{
	pthread_t t;
	__atomic_add_fetch(&workers, 2, __ATOMIC_RELAXED);
	pthread_create(&t, NULL, worker, NULL);
	pthread_detach(t);
	pthread_create(&t, NULL, worker, (void *)1);
	pthread_detach(t);
}
