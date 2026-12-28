/* SPDX-License-Identifier: MIT */
/* host test of user/andrm.c against a fake kernel:
 * cc -I../user -pthread -o andrm_test andrm_test.c ../user/andrm.c && ./andrm_test */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "andrm.h"
#include "andrm_backend.h"

static int bad, opens, closes, calls, unmaps;
static int64_t unow = 1000000, know = 5000;
static unsigned int busy;	/* how many more calls time out */
static uint64_t fail_with;
static int64_t seen_deadline[64];
static size_t at;		/* where the deadline is */
static int shape;		/* how to say "timed out": as andrm.c's wait kinds */
#define T(c) do { if (!(c)) { printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #c); bad++; } } while (0)

int andrm_be_open(uint32_t *conn) { *conn = ++opens; return 0; }
void andrm_be_close(uint32_t conn) { (void)conn; closes++; }
int64_t andrm_be_user_now(void) { return unow; }
int64_t andrm_be_kernel_now(void) { return know; }

int
andrm_be_call(uint32_t conn, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout, void *sout, size_t len)
{
	(void)conn; (void)nin; (void)nout; (void)sout; (void)len;
	if (sel == ANRADEON_MMAP) {
		out[0] = 0;
		out[1] = 0x7000000000ull;
		return 0;
	}
	if (sel == ANRADEON_MUNMAP) {
		unmaps++;
		out[0] = 0;
		return 0;
	}
	unsigned char *arg = (unsigned char *)(uintptr_t)in[1];
	uint64_t s;
	int late = busy > 0;

	if (at != 0 && calls < 64)
		memcpy(&seen_deadline[calls], arg + at, 8);
	calls++;
	if (late) {
		busy--;
		unow += 250000000;
		know += 250000000;
	}
	out[0] = fail_with;
	if (shape == 1 || shape == 2) {	/* busy32, busy64 */
		s = late;
		memcpy(arg, &s, shape == 1 ? 4 : 8);
	} else if (shape == 3) {	/* expired32 */
		s = !late;
		memcpy(arg, &s, 4);
	} else if (shape == 4 && late)
		out[0] = 60;
	return 0;
}

#define CMD(nr, size) (0xc0000000u | (size) << 16 | 'd' << 8 | (nr))

/* a wait of command nr with the deadline `until` while the kernel times out `slices` times */
static int
waits(unsigned nr, int sh, size_t off, int64_t until, unsigned slices, uint64_t *a)
{
	memset(a, 0x11, 64);
	memcpy((char *)a + off, &until, 8);
	calls = 0;
	busy = slices;
	shape = sh;
	at = off;
	return andrm_ioctl(andrm_open(), CMD(nr, off == 16 ? 40u : 32u), a);
}

int
main(void)
{
	uint64_t a[8], v;
	int64_t far = 1000000 + 100000000000ll;
	int fd, fd2, r, i;
	void *p;

	/* a plain command: passed on once, errors translated */
	fd = andrm_open();
	T(fd >= 0 && andrm_is(fd) && !andrm_is(0));
	calls = 0; shape = 0; at = 0;
	T(andrm_ioctl(fd, CMD(0x40, 32u), a) == 0 && calls == 1);
	const int map[][2] = { { 22, EINVAL }, { 45, EOPNOTSUPP }, { 60, ETIME }, { 85, ECANCELED }, { 12, ENOMEM } };
	for (i = 0; i < 5; i++) {
		fail_with = map[i][0];
		errno = 0;
		T(andrm_ioctl(fd, CMD(0x44, 16u), a) == -1 && errno == map[i][1]);
	}
	fail_with = 0;
	T(andrm_ioctl(12345, CMD(0x40, 32u), a) == -1 && errno == EBADF);

	/* each waiting command: asked again while the kernel's slice runs out, in the kernel's clock */
	const struct { unsigned nr; int shape; size_t off; } w[] =
	    { { 0x47, 1, 8 }, { 0x49, 2, 8 }, { 0x52, 3, 16 }, { 0xc3, 4, 8 }, { 0xca, 4, 16 } };
	for (i = 0; i < 5; i++) {
		unow = 1000000; know = 5000;
		r = waits(w[i].nr, w[i].shape, w[i].off, far, 3, a);
		T(r == 0 && calls == 4);
		T(seen_deadline[0] == know - 750000000 + far - 1000000 && seen_deadline[3] == seen_deadline[0]);
		if (w[i].shape == 4)	/* the program's deadline is still there */
			T((memcpy(&v, (char *)a + w[i].off, 8), (int64_t)v == far));
		/* the deadline passes while the GPU stays busy: the timeout comes back once, as that command says it */
		unow = 1000000; know = 5000;
		r = waits(w[i].nr, w[i].shape, w[i].off, 1000000 + 600000000, 100, a);
		T(calls == 4);	/* 0, 250, 500, then a last poll past the deadline */
		if (w[i].shape == 4)
			T(r == -1 && errno == ETIME);
		else
			T(r == 0 && (w[i].shape == 3 ? *(uint32_t *)a == 0 : *(uint32_t *)a == 1));
		/* a poll */
		r = waits(w[i].nr, w[i].shape, w[i].off, 0, 100, a);
		T(calls == 1 && seen_deadline[0] == 0);
	}
	/* infinite: amdgpu writes all ones, sync objects INT64_MAX; neither ends by itself */
	r = waits(0x49, 2, 8, -1, 9, a);
	T(r == 0 && calls == 10 && seen_deadline[9] == INT64_MAX);
	r = waits(0xc3, 4, 8, INT64_MAX, 9, a);
	T(r == 0 && calls == 10);
	/* an error ends a wait at once */
	fail_with = 22;
	r = waits(0x49, 0, 8, far, 0, a);
	T(r == -1 && errno == EINVAL && calls == 1);
	fail_with = 0;

	/* a connection lives as long as a descriptor or a mapping of it does */
	opens = closes = 0;
	fd = andrm_open();
	fd2 = andrm_dup(fd);
	T(fd2 >= 0 && fd2 != fd && andrm_is(fd2) && opens == 1);
	p = andrm_mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd2, 0x100000);
	T(p == (void *)0x7000000000ull);
	andrm_close(fd);
	andrm_close(fd2);
	T(!andrm_is(fd) && closes == 0);
	T(andrm_munmap(p, 4096) == 0 && unmaps == 1 && closes == 1);
	/* other files go to the system */
	/* /dev/zero is readable but need not be mappable on macOS. Use a
	 * private, sized regular file and check the mapped contents too. */
	FILE *file = tmpfile();
	if (!file) { perror("tmpfile"); return 1; }
	fd = dup(fileno(file));
	fclose(file);
	if (fd < 0 || ftruncate(fd, 4096) || pwrite(fd, "R", 1, 0) != 1) {
		perror("mapping fixture");
		if (fd >= 0) close(fd);
		return 1;
	}
	p = andrm_mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
	T(p != MAP_FAILED);
	if (p != MAP_FAILED) {
		T(*(const char *)p == 'R');
		T(andrm_munmap(p, 4096) == 0 && unmaps == 1);
	}
	fd2 = andrm_dup(fd);
	T(fd2 >= 0 && !andrm_is(fd2) && andrm_close(fd2) == 0 && andrm_close(fd) == 0);
	printf("andrm: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
