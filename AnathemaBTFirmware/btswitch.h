/* SPDX-License-Identifier: MIT */
/* Has the user switched Bluetooth off? Nothing in the IORegistry says so, but the service (26C62) keeps the switch in its
 * preference file, "defaultPoweredState" = "on" or "off", written the moment it is moved (seen from outside on a running
 * 27.3). No such file or key: never moved, a fresh system. This reads just that one key of a binary property list; whatever
 * else it finds is UNKNOWN, and then nobody may act.
 * No IOKit here: test/test_switch.c. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BTSWITCH_FILE "/private/var/root/Library/Preferences/com.apple.BTServer.plist"
#define BTSWITCH_KEY "defaultPoweredState"
enum { BTSWITCH_MAX = 16384 };
enum btswitch { BTSWITCH_ON, BTSWITCH_OFF, BTSWITCH_UNSET, BTSWITCH_UNKNOWN };

struct btswitch_list { const uint8_t *b; size_t end; uint8_t wide, ref; uint64_t count, table; };   /* objects lie in [8, end) */

static inline uint64_t btswitch_be(const uint8_t *p, unsigned n)
{
	uint64_t v = 0;
	while (n--)
		v = v << 8 | *p++;
	return v;
}
/* where object `i` begins; 0: nowhere */
static inline size_t btswitch_at(const struct btswitch_list *l, uint64_t i)
{
	if (i >= l->count)
		return 0;
	uint64_t o = btswitch_be(l->b + l->table + i * l->wide, l->wide);
	return o >= 8 && o < l->end ? (size_t)o : 0;
}
/* an object of `kind` (upper half of its first byte): how many elements, and *at moves behind the count; -1: no */
static inline int64_t btswitch_len(const struct btswitch_list *l, size_t *at, uint8_t kind)
{
	const uint8_t m = *at ? l->b[*at] : 0;
	if (!*at || m >> 4 != kind)
		return -1;
	++*at;
	if ((m & 15) != 15)
		return m & 15;
	if (*at >= l->end || l->b[*at] >> 4 != 1 || (l->b[*at] & 15) > 2)
		return -1;
	unsigned n = 1u << (l->b[*at] & 15);
	if (l->end - *at < 1 + n)
		return -1;
	int64_t v = (int64_t)btswitch_be(l->b + *at + 1, n);
	*at += 1 + n;
	return v;
}
static inline bool btswitch_is(const struct btswitch_list *l, uint64_t i, const char *text)
{
	size_t at = btswitch_at(l, i), n = strlen(text);
	return btswitch_len(l, &at, 5) == (int64_t)n && l->end - at >= n && !memcmp(l->b + at, text, n);
}

static inline enum btswitch btswitch_read(const uint8_t *b, size_t n)
{
	if (n < 8 + 32 || memcmp(b, "bplist00", 8))
		return BTSWITCH_UNKNOWN;
	const uint8_t *t = b + n - 32;
	struct btswitch_list l = { b, 0, t[6], t[7], btswitch_be(t + 8, 8), btswitch_be(t + 24, 8) };
	if (!l.wide || l.wide > 8 || !l.ref || l.ref > 8 || l.table < 8 || l.table > n - 32 || !l.count || l.count > (n - 32 - l.table) / l.wide)
		return BTSWITCH_UNKNOWN;
	l.end = (size_t)l.table;
	size_t at = btswitch_at(&l, btswitch_be(t + 16, 8));
	int64_t pairs = btswitch_len(&l, &at, 13);
	if (pairs < 0 || (uint64_t)pairs > (l.end - at) / l.ref / 2)
		return BTSWITCH_UNKNOWN;
	for (int64_t i = 0; i < pairs; i++) {
		if (!btswitch_is(&l, btswitch_be(b + at + i * l.ref, l.ref), BTSWITCH_KEY))
			continue;
		uint64_t v = btswitch_be(b + at + (pairs + i) * l.ref, l.ref);
		return btswitch_is(&l, v, "on") ? BTSWITCH_ON : btswitch_is(&l, v, "off") ? BTSWITCH_OFF : BTSWITCH_UNKNOWN;
	}
	return BTSWITCH_UNSET;
}
