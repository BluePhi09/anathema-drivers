/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "andrm.h"
#include "andrm_backend.h"

struct conn {
	uint32_t port;
	int refs;	/* descriptors, mappings, and calls inside */
};
struct slot { int fd; struct conn *c; };
struct map { void *addr; size_t len; struct conn *c; };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct slot *slots;
static struct map *maps;
static size_t nslots, nmaps;

/* under lock */
static struct slot *
slot_of(int fd)
{
	size_t i;

	for (i = 0; i < nslots; i++)
		if (slots[i].c != NULL && slots[i].fd == fd)
			return &slots[i];
	return NULL;
}

static int
slot_add(int fd, struct conn *c)
{
	struct slot *s;
	size_t i;

	for (i = 0; i < nslots && slots[i].c != NULL; i++)
		;
	if (i == nslots) {
		s = realloc(slots, (nslots + 1) * sizeof(*s));
		if (s == NULL)
			return -1;
		slots = s;
		nslots++;
	}
	slots[i].fd = fd;
	slots[i].c = c;
	return 0;
}

static void
unref(struct conn *c)
{
	int last;

	pthread_mutex_lock(&lock);
	last = --c->refs == 0;
	pthread_mutex_unlock(&lock);
	if (last) {
		andrm_be_close(c->port);
		free(c);
	}
}

static struct conn *
ref(int fd)
{
	struct slot *s;
	struct conn *c = NULL;

	pthread_mutex_lock(&lock);
	s = slot_of(fd);
	if (s != NULL) {
		c = s->c;
		c->refs++;
	}
	pthread_mutex_unlock(&lock);
	return c;
}

int
andrm_open(void)
{
	struct conn *c = calloc(1, sizeof(*c));
	int fd, r;

	if (c == NULL)
		return -1;
	if (andrm_be_open(&c->port) != 0) {
		free(c);
		errno = ENODEV;
		return -1;
	}
	c->refs = 1;
	fd = open("/dev/null", O_RDWR | O_CLOEXEC);
	pthread_mutex_lock(&lock);
	r = fd >= 0 ? slot_add(fd, c) : -1;
	pthread_mutex_unlock(&lock);
	if (r != 0) {
		if (fd >= 0)
			close(fd);
		unref(c);
		errno = ENOMEM;
		return -1;
	}
	return fd;
}

int
andrm_is(int fd)
{
	int r;

	pthread_mutex_lock(&lock);
	r = slot_of(fd) != NULL;
	pthread_mutex_unlock(&lock);
	return r;
}

int
andrm_dup(int fd)
{
	struct conn *c = ref(fd);	/* the new descriptor's reference */
	int n, r;

	n = fcntl(fd, F_DUPFD_CLOEXEC, 0);
	if (c == NULL)
		return n;
	pthread_mutex_lock(&lock);
	r = n >= 0 ? slot_add(n, c) : -1;
	pthread_mutex_unlock(&lock);
	if (r != 0) {
		if (n >= 0)
			close(n);
		unref(c);
		return -1;
	}
	return n;
}

int
andrm_close(int fd)
{
	struct slot *s;
	struct conn *c = NULL;

	pthread_mutex_lock(&lock);
	s = slot_of(fd);
	if (s != NULL) {
		c = s->c;
		s->c = NULL;
	}
	pthread_mutex_unlock(&lock);
	if (c != NULL)
		unref(c);
	return close(fd);
}

int
andrm_info(int fd, struct anradeon_info *info)
{
	struct conn *c = ref(fd);
	int r;

	if (c == NULL) {
		errno = EBADF;
		return -1;
	}
	r = andrm_be_call(c->port, ANRADEON_INFO, NULL, 0, NULL, 0, info, sizeof(*info));
	unref(c);
	if (r != 0 || info->abi != ANRADEON_ABI) {
		errno = ENODEV;
		return -1;
	}
	return 0;
}

/* FreeBSD's numbers (the kernel side's) to Darwin's; 1 to 35 are the same */
enum { K_EOPNOTSUPP = 45, K_ETIME = 60, K_ECANCELED = 85 };

static int
darwin_errno(uint64_t e)
{
	switch (e) {
	case K_EOPNOTSUPP: return EOPNOTSUPP;
	case K_ETIME: return ETIME;	/* linuxkpi's ETIME is FreeBSD's ETIMEDOUT */
	case K_ECANCELED: return ECANCELED;
	default: return (int)e;
	}
}

/* one call: 0 or a kernel errno */
static uint64_t
call(struct conn *c, unsigned long cmd, void *arg)
{
	uint64_t in[2] = { cmd, (uint64_t)(uintptr_t)arg }, out = 0;

	if (andrm_be_call(c->port, ANRADEON_IOCTL, in, 2, &out, 1, NULL, 0) != 0)
		return ENXIO;
	return out;
}

/* The waiting commands: where the absolute deadline is, and how the answer says "timed out". The kernel gives up after
 * ANRADEON_WAIT_NS (xkpi_gate.h), so ask again until the program's own deadline. */
enum { W_NONE, W_BUSY32, W_BUSY64, W_EXPIRED32, W_ETIME };

static int
wait_kind(unsigned int nr, size_t *off)
{
	*off = 8;
	switch (nr) {
	case 0x47: return W_BUSY32;			/* AMDGPU_GEM_WAIT_IDLE: out.status 1 */
	case 0x49: return W_BUSY64;			/* AMDGPU_WAIT_CS: out.status 1 */
	case 0x52: *off = 16; return W_EXPIRED32;	/* AMDGPU_WAIT_FENCES: out.status 0 */
	case 0xc3: return W_ETIME;			/* SYNCOBJ_WAIT */
	case 0xca: *off = 16; return W_ETIME;		/* SYNCOBJ_TIMELINE_WAIT */
	default: return W_NONE;
	}
}

static uint64_t
wait_call(struct conn *c, unsigned long cmd, unsigned char *arg, size_t len, int kind, size_t off)
{
	unsigned char orig[256];
	int64_t until, k, left;
	uint64_t e, s64;
	uint32_t s32;
	int late;

	memcpy(orig, arg, len);
	memcpy(&until, orig + off, sizeof(until));
	if (until < 0)	/* amdgpu: infinite (the deadline is unsigned); a sync object's: long past */
		until = kind == W_ETIME ? 0 : INT64_MAX;
	for (;;) {
		memcpy(arg, orig, len);	/* the answer overwrites the question (they are unions) */
		left = until == INT64_MAX ? INT64_MAX : until - andrm_be_user_now();
		if (until == INT64_MAX)
			k = INT64_MAX;
		else
			k = left <= 0 ? 0 : andrm_be_kernel_now() + left;
		memcpy(arg + off, &k, sizeof(k));
		e = call(c, cmd, arg);
		memcpy(&s32, arg, sizeof(s32));
		memcpy(&s64, arg, sizeof(s64));
		late = kind == W_ETIME ? e == K_ETIME : e == 0 && (kind == W_BUSY32 ? s32 != 0 :
		    kind == W_BUSY64 ? s64 != 0 : s32 == 0);
		if (!late || left <= 0)
			break;
	}
	if (kind == W_ETIME)	/* these are not unions: give the program its deadline back */
		memcpy(arg + off, orig + off, sizeof(k));
	return e;
}

int
andrm_ioctl(int fd, unsigned long cmd, void *arg)
{
	struct conn *c = ref(fd);
	size_t len = cmd >> 16 & 0x1fff, off;	/* <sys/ioccom.h> */
	int kind = wait_kind(cmd & 0xff, &off);
	uint64_t e;

	if (c == NULL) {
		errno = EBADF;
		return -1;
	}
	if (kind != W_NONE && len >= off + 8 && len <= 256)
		e = wait_call(c, cmd, arg, len, kind, off);
	else
		e = call(c, cmd, arg);
	unref(c);
	if (e == 0)
		return 0;
	if (getenv("ANDRM_DEBUG") != NULL)
		fprintf(stderr, "andrm: ioctl %#lx failed: %llu\n", cmd, (unsigned long long)e);
	errno = darwin_errno(e);
	return -1;
}

void *
andrm_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
	struct conn *c = ref(fd);
	uint64_t in[3], out[2] = { 0, 0 };
	size_t page = (size_t)sysconf(_SC_PAGESIZE);
	struct map *m;

	if (c == NULL)
		return mmap(addr, len, prot, flags, fd, offset);
	in[0] = (uint64_t)offset;
	in[1] = (len + page - 1) & ~(page - 1);
	in[2] = flags & MAP_FIXED ? (uint64_t)(uintptr_t)addr : 0;
	if (in[2] != 0)
		munmap(addr, in[1]);	/* the caller's reservation: the kernel only maps into free space */
	if (andrm_be_call(c->port, ANRADEON_MMAP, in, 3, out, 2, NULL, 0) != 0 || out[0] != 0) {
		unref(c);
		fprintf(stderr, "andrm: mapping %#llx bytes at %#llx failed: %s %llu\n", (unsigned long long)in[1],
		    (unsigned long long)in[0], out[0] != 0 ? "kext error" : "the call did not reach the kext",
		    (unsigned long long)out[0]);
		errno = out[0] != 0 ? darwin_errno(out[0]) : ENXIO;
		return MAP_FAILED;
	}
	pthread_mutex_lock(&lock);
	m = realloc(maps, (nmaps + 1) * sizeof(*m));
	if (m != NULL) {
		maps = m;
		maps[nmaps].addr = (void *)(uintptr_t)out[1];
		maps[nmaps].len = in[1];
		maps[nmaps++].c = c;	/* keeps the reference, as a mapping keeps a file open */
	}
	pthread_mutex_unlock(&lock);
	if (m == NULL) {
		in[0] = out[1];
		andrm_be_call(c->port, ANRADEON_MUNMAP, in, 1, out, 1, NULL, 0);
		unref(c);
		errno = ENOMEM;
		return MAP_FAILED;
	}
	return (void *)(uintptr_t)out[1];
}

int
andrm_munmap(void *addr, size_t len)
{
	struct conn *c = NULL;
	uint64_t in = (uint64_t)(uintptr_t)addr, out = 0;
	size_t i;
	int r;

	pthread_mutex_lock(&lock);
	for (i = 0; i < nmaps; i++)
		if (maps[i].addr == addr) {
			c = maps[i].c;
			maps[i] = maps[--nmaps];
			break;
		}
	pthread_mutex_unlock(&lock);
	if (c == NULL)
		return munmap(addr, len);
	r = andrm_be_call(c->port, ANRADEON_MUNMAP, &in, 1, &out, 1, NULL, 0);
	unref(c);
	if (r != 0 || out != 0) {
		errno = out != 0 ? darwin_errno(out) : ENXIO;
		return -1;
	}
	return 0;
}
