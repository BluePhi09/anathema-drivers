/* SPDX-License-Identifier: MIT */
/* xb on a Linux host, for tests of the layer: pthreads stand in for XNU threads, one global mutex plus a condition
 * variable per thread stands in for XNU's wait queues (assert_wait/thread_block/thread_wakeup). Interrupt and
 * preemption control are counted, not real. PCI is a fake device with a config space array and one BAR of RAM. */
#define _GNU_SOURCE
#define XB_STDINT
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include "xb.h"

struct waiter {
	struct waiter *next;
	const void *chan;
	uint64_t id;
	uint64_t deadline;
	int state;	/* 0 none, 1 asserted, 2 woken */
	pthread_cond_t cv;
};

static pthread_mutex_t wq_lock = PTHREAD_MUTEX_INITIALIZER;
static struct waiter *waiters;
static uint64_t next_id = 1;
static __thread uint64_t my_id;
static __thread struct waiter me;
static __thread int me_init;
static __thread int preempt_off, intr_off;

uint64_t
xb_thread_id(void)
{
	if (my_id == 0)
		my_id = __atomic_fetch_add(&next_id, 1, __ATOMIC_RELAXED);
	return my_id;
}

int xb_cpu(void) { int c = sched_getcpu(); return c < 0 ? 0 : c % 64; }
int xb_ncpus(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 64 ? 64 : (int)n; }

struct start { void (*fn)(void *); void *arg; };
static __thread void **my_frame;	/* the jmp buffer to unwind to, as xb_xnu.cpp's frames */

static void *
trampoline(void *p)
{
	struct start s = *(struct start *)p;
	void *jmp[5];

	free(p);
	my_frame = jmp;
	if (__builtin_setjmp(jmp) == 0)
		s.fn(s.arg);
	my_frame = NULL;
	return NULL;
}

int
xb_guarded_call(int (*fn)(void *), void *arg, int *aborted)
{
	void *jmp[5], **outer = my_frame;
	volatile int r = -1;

	*aborted = 0;
	my_frame = jmp;
	if (__builtin_setjmp(jmp) == 0)
		r = fn(arg);
	else
		*aborted = 1;
	my_frame = outer;
	return r;
}

void
xb_abort_thread(void)
{
	if (my_frame == NULL || preempt_off || intr_off)
		return;
	__builtin_longjmp(my_frame, 1);
}

int
xb_thread_start(void (*fn)(void *), void *arg, const char *name)
{
	pthread_t t;
	struct start *s = malloc(sizeof(*s));

	s->fn = fn;
	s->arg = arg;
	if (pthread_create(&t, NULL, trampoline, s) != 0)
		return -1;
	pthread_detach(t);
	return 0;
}

void xb_thread_exit(void) { if (my_frame) __builtin_longjmp(my_frame, 1); pthread_exit(NULL); }
void xb_yield(void) { sched_yield(); }
void xb_preempt_disable(void) { preempt_off++; }
void xb_preempt_enable(void) { if (--preempt_off < 0) { fprintf(stderr, "xb_host: preempt underflow\n"); abort(); } }
unsigned long xb_intr_disable(void) { return intr_off++ == 0; }
void xb_intr_restore(unsigned long s) { intr_off--; if (s && intr_off) { fprintf(stderr, "xb_host: intr nesting\n"); abort(); } }
int xb_in_interrupt(void) { return 0; }

uint64_t
xb_uptime_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

uint64_t
xb_realtime_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

void
xb_delay_us(uint32_t us)
{
	uint64_t end = xb_uptime_ns() + us * 1000ULL;

	while (xb_uptime_ns() < end)
		;
}

void
xb_sleep_ns(uint64_t ns)
{
	struct timespec ts = { ns / 1000000000ULL, ns % 1000000000ULL };

	if (preempt_off || intr_off) {
		fprintf(stderr, "xb_host: sleeping with preemption/interrupts off\n");
		abort();
	}
	nanosleep(&ts, NULL);
}

static struct waiter *
self(void)
{
	if (!me_init) {
		pthread_condattr_t a;

		pthread_condattr_init(&a);
		pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
		pthread_cond_init(&me.cv, &a);
		me.id = xb_thread_id();
		me_init = 1;
	}
	return &me;
}

static void
unlink_waiter(struct waiter *w)
{
	struct waiter **p;

	for (p = &waiters; *p; p = &(*p)->next)
		if (*p == w) {
			*p = w->next;
			return;
		}
}

void
xb_wait_prepare(const void *chan, uint64_t deadline_ns)
{
	struct waiter *w = self();

	pthread_mutex_lock(&wq_lock);
	if (w->state != 0) {
		fprintf(stderr, "xb_host: wait_prepare twice\n");
		abort();
	}
	w->chan = chan;
	w->deadline = deadline_ns;
	w->state = 1;
	w->next = waiters;
	waiters = w;
	pthread_mutex_unlock(&wq_lock);
}

int
xb_wait_block(void)
{
	struct waiter *w = self();
	int r = XB_WOKEN;

	if (preempt_off || intr_off) {
		fprintf(stderr, "xb_host: blocking with preemption/interrupts off\n");
		abort();
	}
	pthread_mutex_lock(&wq_lock);
	while (w->state == 1) {
		if (w->deadline) {
			struct timespec ts = { w->deadline / 1000000000ULL, w->deadline % 1000000000ULL };

			if (pthread_cond_timedwait(&w->cv, &wq_lock, &ts) != 0 && w->state == 1) {
				unlink_waiter(w);
				r = XB_TIMEDOUT;
				break;
			}
		} else
			pthread_cond_wait(&w->cv, &wq_lock);
	}
	w->state = 0;
	pthread_mutex_unlock(&wq_lock);
	return r;
}

void
xb_wait_cancel(void)
{
	struct waiter *w = self();

	pthread_mutex_lock(&wq_lock);
	if (w->state == 1)
		unlink_waiter(w);
	w->state = 0;
	pthread_mutex_unlock(&wq_lock);
}

static int
wake(const void *chan, int one, uint64_t id)
{
	struct waiter **p = &waiters, *w;
	int n = 0;

	pthread_mutex_lock(&wq_lock);
	while ((w = *p) != NULL) {
		if (w->chan == chan && (id == 0 || w->id == id)) {
			*p = w->next;
			w->state = 2;
			pthread_cond_signal(&w->cv);
			n++;
			if (one || id)
				break;
		} else
			p = &w->next;
	}
	pthread_mutex_unlock(&wq_lock);
	return n > 0;
}

int xb_wakeup(const void *chan, int one) { return wake(chan, one, 0); }
int xb_wakeup_thread(const void *chan, uint64_t id) { return wake(chan, 1, id); }

void *
xb_spin_new(void)
{
	pthread_spinlock_t *s = malloc(sizeof(*s));

	pthread_spin_init(s, 0);
	return s;
}

void xb_spin_free(void *s) { pthread_spin_destroy(s); free(s); }
unsigned long xb_spin_lock(void *s) { unsigned long st = xb_intr_disable(); pthread_spin_lock(s); return st; }
void xb_spin_unlock(void *s, unsigned long st) { pthread_spin_unlock(s); xb_intr_restore(st); }

/* natural alignment for power-of-two sizes up to a page, like XNU's kalloc */
void *
xb_alloc(size_t size, int zero)
{
	size_t a = 16;
	void *p;

	if (intr_off) {
		fprintf(stderr, "xb_host: xb_alloc with interrupts off\n");
		abort();
	}
	while (a < size && a < 4096)
		a <<= 1;
	if (posix_memalign(&p, a, size))
		return NULL;
	if (zero)
		memset(p, 0, size);
	return p;
}

void xb_free(void *p, size_t size) { free(p); }

struct pages { void *va; size_t size; };

void *
xb_pages_alloc(size_t size, int contig, uint64_t max_phys, void **handle)
{
	struct pages *h = malloc(sizeof(*h));

	h->size = size;
	h->va = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (h->va == MAP_FAILED) {
		free(h);
		return NULL;
	}
	*handle = h;
	return h->va;
}

void
xb_pages_free(void *handle)
{
	struct pages *h = handle;

	munmap(h->va, h->size);
	free(h);
}

/* the host has no physical addresses; the identity keeps virt->phys->virt round trips working */
uint64_t xb_vtophys(const void *va) { return (uint64_t)(uintptr_t)va; }
void *xb_phys_to_virt(uint64_t pa) { return (void *)(uintptr_t)pa; }
void xb_physmap(uint64_t *base, uint64_t *size) { *base = 0; *size = 1ULL << 47; }

/* the host maps nothing anew: only physically consecutive pages (one allocation) can be "mapped" */
void *
xb_vmap(const uint64_t *phys, unsigned count, int cache, void **handle)
{
	unsigned i;

	for (i = 1; i < count; i++)
		if (phys[i] != phys[0] + i * 4096ULL)
			return NULL;
	*handle = NULL;
	return (void *)(uintptr_t)phys[0];
}

void xb_vunmap(void *handle) { }
int xb_copyin(const void *u, void *k, size_t len) { memcpy(k, u, len); return 0; }
int xb_copyout(const void *k, void *u, size_t len) { memcpy(u, k, len); return 0; }
void *xb_user_map(void *task, void *handle, size_t size, uint64_t fixed, uint64_t *addr) { return NULL; }
void xb_user_unmap(void *handle) { }
uint64_t xb_mem_bytes(void) { return (uint64_t)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE); }
void xb_on_all_cpus(void (*fn)(void *), void *arg) { fn(arg); }

void *
xb_iomap(uint64_t pa, uint64_t len, int cache, void **handle)
{
	*handle = NULL;
	return (void *)(uintptr_t)pa;
}

void xb_iounmap(void *handle) { }

void
xb_log(const char *text, size_t len)
{
	fwrite(text, 1, len, stdout);
	fflush(stdout);
}

void
xb_panic(const char *text)
{
	fprintf(stderr, "PANIC: %s\n", text);
	abort();
}

void xb_backtrace(void) { }
void xb_log_durable(int on) { }

int
xb_boot_arg(const char *name, char *buffer, size_t len)
{
	const char *v = getenv(name);

	if (v == NULL)
		return -1;
	snprintf(buffer, len, "%s", v);
	return (int)strlen(buffer);
}

int xb_boot_fb(uint64_t *phys, uint64_t *size, uint32_t *w, uint32_t *h, uint32_t *row, uint32_t *depth) { return -1; }

/* AppleACPIPlatform's AcpiGetTable on XNU; the host has no tables (AE_NOT_FOUND) */
uint32_t AcpiGetTable(char *sig, uint32_t instance, void **table) { return 5; }
int xb_acpi_table(const char *sig, uint32_t instance, const void **table, uint32_t *len) { return -1; }

/* firmware: files from $XB_FIRMWARE_DIR/<name> */
int
xb_firmware(const char *name, const void **data, size_t *size)
{
	char path[512];
	const char *dir = getenv("XB_FIRMWARE_DIR");
	FILE *f;
	long n;
	void *p;

	if (dir == NULL)
		return -1;
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if ((f = fopen(path, "rb")) == NULL)
		return -1;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	p = malloc(n ? n : 1);
	if (fread(p, 1, n, f) != (size_t)n) {
		fclose(f);
		free(p);
		return -1;
	}
	fclose(f);
	*data = p;
	*size = n;
	return 0;
}

void xb_firmware_release(const char *name, const void *data, size_t size) { free((void *)data); }
int xb_firmware_count(void) { return getenv("XB_FIRMWARE_DIR") != NULL ? 1 : 0; }

/* the fake PCI function: 4 KiB of config space, BAR0 = 1 MiB of RAM */
struct fake_pci { uint8_t cfg[4096]; void *bar0; };
struct fake_pci xb_host_pci;

void
xb_pci_info(void *dev, struct xb_pci_info *info)
{
	struct fake_pci *p = dev;

	memset(info, 0, sizeof(*info));
	memcpy(&info->vendor, p->cfg + 0, 2);
	memcpy(&info->device, p->cfg + 2, 2);
	info->revision = p->cfg[8];
	info->class_code = p->cfg[9] | p->cfg[10] << 8 | p->cfg[11] << 16;
	memcpy(&info->subvendor, p->cfg + 0x2c, 2);
	memcpy(&info->subdevice, p->cfg + 0x2e, 2);
	if (p->bar0 == NULL)
		p->bar0 = calloc(1, 1 << 20);
	info->bar_phys[0] = (uint64_t)(uintptr_t)p->bar0;
	info->bar_len[0] = 1 << 20;
}

uint32_t
xb_pci_read(void *dev, uint16_t off, int width)
{
	struct fake_pci *p = dev;
	uint32_t v = 0;

	memcpy(&v, p->cfg + (off & 4095), width);
	return v;
}

void
xb_pci_write(void *dev, uint16_t off, int width, uint32_t value)
{
	struct fake_pci *p = dev;

	memcpy(p->cfg + (off & 4095), &value, width);
}

void xb_pci_enable(void *dev, int memory, int bus_master) { }
int xb_host_lost;
void xb_pci_lost(void *dev, const char *why) { xb_host_lost++; printf("xb: card lost, software draws: %s\n", why); }
int xb_pci_has_mapper(void *dev) { return 0; }
void *xb_irq_register(void *dev, void (*handler)(void *), void *arg, int *is_msi) { *is_msi = 1; return (void *)1; }
void xb_irq_enable(void *irq) { }
void xb_irq_disable(void *irq) { }
void xb_irq_free(void *irq) { }

/* glibc before 2.38 has no strlcpy and strlcat; the layer's imports expect them, as XNU has them */
__attribute__((weak)) size_t
strlcpy(char *dst, const char *src, size_t size)
{
	size_t n = strlen(src);

	if (size != 0) {
		size_t c = n < size ? n : size - 1;

		memcpy(dst, src, c);
		dst[c] = '\0';
	}
	return n;
}

__attribute__((weak)) size_t
strlcat(char *dst, const char *src, size_t size)
{
	size_t d = strnlen(dst, size);

	return d == size ? size + strlen(src) : d + strlcpy(dst + d, src, size - d);
}
