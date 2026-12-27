/*
 * unset.h: finds bytes that a driver hands to its card although nobody ever wrote them. A made-up card calls sentLook() on
 * everything it takes (commands, descriptors, frames, tables); in a build with clang's -fsanitize=memory each byte that
 * holds nothing but what the memory happened to hold before is reported with its place, once for each kind of thing.
 * Neither ASan nor UBSan see this fault, and a plain test passes: 0.1.3 left two bytes of every frame's header unset, one
 * compiler put zeros there and another 0xffff.
 *
 * sentLookOver() is for a piece of DMA memory that is used again: once the card has it, what is in it counts as never
 * written, so that whatever is left of an older frame or command in a later one is found as well.
 * Without that sanitizer SENT_DUMP=1 in the environment prints everything as hex, for a comparison of two builds
 * (-ftrivial-auto-var-init=pattern and =zero).
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__has_feature)
#if __has_feature(memory_sanitizer)
#include <sanitizer/msan_interface.h>
#define SENT_MSAN 1
#endif
#endif

static unsigned sentLooks, sentHoles;		/* pieces looked at; kinds of holes found */
static unsigned long sentBytes;

static inline void sentLook(const char *what, const void *mem, size_t n)
{
	const uint8_t *p = (const uint8_t *)mem;
	sentLooks++; sentBytes += n;
#ifdef SENT_MSAN
	static struct { char what[72]; size_t from, to; } seen[256];
	for (size_t i = 0; i < n; ) {
		long d = __msan_test_shadow(p + i, n - i);
		if (d < 0) return;
		size_t from = i + (size_t)d, to = from + 1;
		while (to < n && __msan_test_shadow(p + to, 1) == 0) to++;
		i = to;
		unsigned k = 0;
		while (k < sentHoles && k < 256 && (strcmp(seen[k].what, what) || seen[k].from != from)) k++;
		if (k < sentHoles || k == 256) continue;
		snprintf(seen[k].what, sizeof seen[k].what, "%s", what); seen[k].from = from; seen[k].to = to;
		sentHoles++;
		printf("UNSET %s: bytes %zu to %zu of %zu\n", what, from, to - 1, n);
		fflush(stdout);
		if (getenv("SENT_WHERE")) __msan_check_mem_is_initialized(p + from, to - from);	/* names the variable; MSAN_OPTIONS=halt_on_error=0 */
	}
#else
	static int dump = -1;
	if (dump < 0) dump = getenv("SENT_DUMP") != NULL;
	if (!dump) return;
	printf("sent %s %zu ", what, n);
	for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
	putchar('\n');
#endif
}
/* the card has fetched it: from here on nothing of it may count as written */
static inline void sentLookOver(const void *p, size_t n)
{
#ifdef SENT_MSAN
	__msan_poison(p, n);
#else
	(void)p; (void)n;
#endif
}
static inline int sentEnd(const char *test, unsigned least)
{
	if (sentLooks < least) { printf("%s: FAILED, only %u pieces reached the card, not %u\n", test, sentLooks, least); return 1; }
	printf("%s: %u pieces, %lu bytes looked at, %u holes%s\n", test, sentLooks, sentBytes, sentHoles, sentHoles ? ": FAILED" : "");
	return sentHoles != 0;
}
