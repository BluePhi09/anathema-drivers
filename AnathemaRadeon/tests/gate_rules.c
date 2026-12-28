/* SPDX-License-Identifier: MIT */
/* host test of xkpi_gate.h: clang -pthread -o gate_rules gate_rules.c && ./gate_rules */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "../xkpi_gate.h"

#define CMD(nr) (0xc0000000u | 'd' << 8 | (nr))
static int bad;
#define T(c) do { if (!(c)) { printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #c); bad++; } } while (0)

/* four threads fail in ways of their own at the same moment, table after table: at most 32 are noted, each once */
enum { TABLES = 20000, THREADS = 4 };
static struct { struct xkg_seen t; unsigned int behind[16]; } seen[TABLES];
static unsigned int firsts[TABLES], gate;

static void *
fail(void *arg)
{
	unsigned int me = (unsigned int)(size_t)arg, i, k;

	for (i = 0; i < TABLES; i++) {
		__atomic_add_fetch(&gate, 1, __ATOMIC_ACQ_REL);
		while (__atomic_load_n(&gate, __ATOMIC_ACQUIRE) < (i + 1) * THREADS)
			;
		for (k = 0; k < 40; k++)
			if (xkg_first(&seen[i].t, 1 + me * 100 + k, -22))
				__atomic_add_fetch(&firsts[i], 1, __ATOMIC_RELAXED);
	}
	return (NULL);
}

static void
first_test(void)
{
	pthread_t th[THREADS];
	unsigned int i, k, over = 0;

	for (i = 0; i < THREADS; i++)
		pthread_create(&th[i], NULL, fail, (void *)(size_t)i);
	for (i = 0; i < THREADS; i++)
		pthread_join(th[i], NULL);
	for (i = 0; i < TABLES; i++) {
		for (k = 0; k < 16 && seen[i].behind[k] == 0; k++)
			;
		over += k < 16 || seen[i].t.n > 32 || firsts[i] != seen[i].t.n;
	}
	printf("gate rules: %u of %u tables of failures are wrong\n", over, TABLES);
	T(over == 0);
	memset(&seen[0], 0, sizeof(seen[0]));
	T(xkg_first(&seen[0].t, 1, -22) && !xkg_first(&seen[0].t, 1, -22) && xkg_first(&seen[0].t, 1, -12) && xkg_first(&seen[0].t, 2, -22));
	seen[0].t.n = 33;	/* a count that is wrong writes nothing either */
	T(!xkg_first(&seen[0].t, 3, -22) && seen[0].behind[0] == 0 && seen[0].t.n == 33);
}

int
main(void)
{
	unsigned long long d[8], now = 1000, slice = 50;
	unsigned int nr, let = 0;

	for (nr = 0; nr < 256; nr++) {
		memset(d, 0, sizeof(d));
		if (nr == 0x42)
			d[0] = 1;	/* ALLOC_CTX */
		let += xkg_check(CMD(nr), d, sizeof(d), now, slice);
	}
	T(let == sizeof(xkg_rules) / sizeof(xkg_rules[0]));
	/* file descriptors, user pointers, the scheduler override, modesetting, the legacy core */
	const unsigned char no[] = { 0x05, 0x2d, 0x2e, 0xc1, 0xc2, 0xcf, 0x51, 0x55, 0x56, 0xa0, 0xa2, 0x0a, 0x0b, 0x1e };
	for (nr = 0; nr < sizeof(no); nr++)
		T(!xkg_check(CMD(no[nr]), d, sizeof(d), now, slice));
	T(!xkg_check(0xc0000000u | 'e' << 8 | 0x44, d, sizeof(d), now, slice));	/* another ioctl group */
	/* deadlines: far ones are cut, near and past ones stay, a short argument is refused */
	const unsigned char wait[][2] = { { 0x47, 1 }, { 0x49, 1 }, { 0x52, 2 }, { 0xc3, 1 }, { 0xca, 2 } };
	for (nr = 0; nr < sizeof(wait) / sizeof(wait[0]); nr++) {
		int at = wait[nr][1];

		memset(d, 0xff, sizeof(d));
		if (wait[nr][0] == 0x52)
			d[1] = XKG_FENCES;	/* fence_count, wait_all */
		T(xkg_check(CMD(wait[nr][0]), d, sizeof(d), now, slice) && d[at] == now + slice && d[at - 1] == (wait[nr][0] == 0x52 ? XKG_FENCES : ~0ull) && d[at + 1] == ~0ull);
		d[at] = now + 10;
		T(xkg_check(CMD(wait[nr][0]), d, sizeof(d), now, slice) && d[at] == now + 10);
		d[at] = 5;
		T(xkg_check(CMD(wait[nr][0]), d, sizeof(d), now, slice) && d[at] == 5);
		T(!xkg_check(CMD(wait[nr][0]), d, at * 8 + 4, now, slice));
	}
	d[1] = XKG_FENCES + 1;
	T(!xkg_check(CMD(0x52), d, 24, now, slice));
	memset(d, 0, sizeof(d));
	T(xkg_check(CMD(0x54), d, 32, now, slice));
	d[3] = 1;	/* what = GET_SYNCOBJ_FD */
	T(!xkg_check(CMD(0x54), d, 32, now, slice));
	T(!xkg_check(CMD(0x54), d, 24, now, slice));
	memset(d, 0, sizeof(d));
	for (nr = 0; nr < 9; nr++) {	/* AMDGPU_CTX: 1 to 5; 6 is SET_STABLE_PSTATE */
		d[0] = nr;
		T(xkg_check(CMD(0x42), d, 16, now, slice) == (nr >= 1 && nr <= 5));
	}
	T(!xkg_check(CMD(0x42), d, 2, now, slice));
	memset(d, 0, sizeof(d));
	((unsigned int *)d)[2] = XKG_ENTRIES;
	T(xkg_check(CMD(0x43), d, 24, now, slice));
	((unsigned int *)d)[2]++;
	T(!xkg_check(CMD(0x43), d, 24, now, slice));
	memset(d, 0, sizeof(d));
	d[3] = 1;
	T(xkg_check(CMD(0x40), d, 32, now, slice) && d[3] == (1 | XKG_ALWAYS_VALID) && !xkg_check(CMD(0x40), d, 24, now, slice));
	T(xkg_ib_ok(0x1000, 0xfffff * 4u) && !xkg_ib_ok(0x1000, 0x100000 * 4u) && !xkg_ib_ok(0x1002, 16) && !xkg_ib_ok(0x1000, 18));
	first_test();
	printf("gate rules: %s\n", bad ? "FAILED" : "ok");
	return (bad != 0);
}
