// SPDX-License-Identifier: MIT
// host test for AnaBusyMarks.h (a frame waits only for the work submitted before it):
//   clang++ -std=gnu++17 -Wall -Wextra -Werror busymarks_test.cpp -o /tmp/t && /tmp/t
#include "AnaBusyMarks.h"
#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main()
{
	static AnaBusyMarks b;
	const uint64_t stale = 1000;
	uint64_t now = 10, mark = 0;
	b.reset();
	// a surface the display never showed (the picture of a window that a program reads) gets no mark: the caller waits
	CHECK(!b.add(6, 1, now, stale));
	CHECK(!b.busy(6, &mark, now, stale) && mark == 0);
	CHECK(!b.busy(7, &mark, now, stale) && !b.busy(9, &mark, now, stale) && mark == 0);     // their first frames

	// the GPU is behind: frame N (submissions 1, 2) draws surface 6, the flip of N comes, then frame N+1 (3) marks the
	// same surface before N is done. Once 1 and 2 are done the flip of N may go though 3 is still outstanding.
	CHECK(b.add(6, 1, now, stale) && b.add(6, 2, now, stale) && b.add(7, 2, now, stale));
	mark = 0;
	CHECK(b.busy(6, &mark, now, stale) && mark == 2);
	CHECK(b.add(6, 3, now, stale));
	uint64_t m = mark;
	CHECK(b.busy(6, &m, now, stale));
	b.remove(6, 1);
	m = mark;
	CHECK(b.busy(6, &m, now, stale));       // 2 still drawing
	b.remove(6, 2);
	m = mark;
	CHECK(!b.busy(6, &m, now, stale));      // only 3 left, submitted after the frame
	m = 0;
	CHECK(b.busy(6, &m, now, stale) && m == 3);   // the next frame waits for 3
	m = 0;
	CHECK(b.busy(7, &m, now, stale) && m == 2);   // other surfaces keep their own marks
	b.remove(6, 3);
	b.remove(7, 2);
	b.remove(7, 99);                        // an IDLE nobody marked
	m = 0;
	CHECK(!b.busy(6, &m, now, stale) && !b.busy(7, &m, now, stale));

	// a lost IDLE: gone after `stale`
	CHECK(b.add(9, 5, now, stale));
	m = 0;
	CHECK(b.busy(9, &m, now + stale - 1, stale));
	m = 0;
	CHECK(!b.busy(9, &m, now + stale, stale));

	// full: the 65th live mark is refused (the caller waits for its GPU); stale ones make room
	b.reset();
	CHECK(!b.add(4, 1, now, stale));             // a new server's display has shown nothing yet
	CHECK(!b.busy(4, &(m = 0), now, stale) && !b.busy(5, &(m = 0), now, stale));
	for (uint64_t i = 1; i <= AnaBusyMarks::kN; i++) CHECK(b.add(4, i, now, stale));
	CHECK(!b.add(4, 100, now, stale));
	CHECK(b.add(4, 100, now + stale, stale));
	b.remove(4, 7);
	CHECK(b.add(5, 101, now, stale));
	CHECK(!b.busy(0, &(m = 0), now, stale));     // surface 0 is never busy

	// ids are used again: shown long ago does not count; the frames of 16 surfaces are known, the oldest goes first
	b.reset();
	b.busy(3, &(m = 0), now, stale);
	CHECK(b.add(3, 1, now + 10 * stale - 1, stale) && !b.add(3, 2, now + 10 * stale, stale));
	b.reset();
	for (uint32_t sid = 1; sid <= 17; sid++) b.busy(sid, &(m = 0), now + sid, stale);
	CHECK(!b.add(1, 1, now + 20, stale) && b.add(2, 1, now + 20, stale) && b.add(17, 1, now + 20, stale));
	if (!fails) printf("ok\n");
	return fails != 0;
}
