/* host test of include/anx_beacon.h (run by ../AnathemaWiFi/test/run.sh). SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include "../include/anx_beacon.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("beacon: line %d: %s\n", __LINE__, #c); bad++; } } while (0)

static const uint8_t ap[6] = { 2, 0, 0, 0, 0, 1 }, other[6] = { 2, 0, 0, 0, 0, 2 };
static uint8_t f[3000];
static size_t make(uint8_t type, const uint8_t *bssid, const char *name, bool he)
{
	size_t n = 36, l = strlen(name);
	memset(f, 0, sizeof f);
	f[0] = type; memcpy(f + 10, bssid, 6); memcpy(f + 16, bssid, 6); f[32] = 100;
	f[n++] = 0; f[n++] = (uint8_t)l; memcpy(f + n, name, l); n += l;
	f[n++] = 3; f[n++] = 1; f[n++] = 6;
	if (he) { f[n++] = 255; f[n++] = 2; f[n++] = 35; f[n++] = 0; }
	return n;
}

int main()
{
	static AnxBeacon b;
	static uint8_t out[AnxBeacon::kAnswer + 1];
	uint32_t l;
	memset(out, 0xee, sizeof out);

	CHECK(!b.answer(out, ap)); CHECK(out[0] == 0xee);                       /* none heard: nothing is made up */
	b.heard(f, make(0x50, ap, "secret", false), ap);                        /* a hidden network's probe response ... */
	CHECK(!b.answer(out, ap));                                              /* ... would call it not hidden */
	b.heard(f, make(0x80, other, "neighbour", false), ap);
	CHECK(!b.answer(out, ap));

	size_t n = make(0x80, ap, "", false);                                   /* its beacon: the name is empty */
	b.heard(f, n, ap);
	CHECK(b.answer(out, ap));
	memcpy(&l, out, 4);
	CHECK(l == n); CHECK(!memcmp(out + 4, f, n)); CHECK(out[4 + 36] == 0 && out[4 + 37] == 0);
	CHECK(out[0x804] == 0); CHECK(out[4 + n] == 0); CHECK(out[0x808] == 0xee);
	b.heard(f, make(0x50, ap, "secret", false), ap);                        /* a later scan's answer changes nothing */
	CHECK(b.answer(out, ap)); CHECK(out[4] == 0x80 && out[4 + 37] == 0);

	CHECK(!b.answer(out, other));                                           /* another network now: not the old beacon */
	n = make(0x80, other, "neighbour", true);
	b.heard(f, n, other);
	CHECK(b.answer(out, other)); CHECK(out[4 + 37] == 9); CHECK(out[0x804] == 1);

	static AnxBeacon c;                                                     /* the lengths macOS takes */
	make(0x80, ap, "", false);
	c.heard(f, 0x24, ap); CHECK(!c.answer(out, ap));
	c.heard(f, 0x801, ap); CHECK(!c.answer(out, ap));
	c.heard(f, 0x800, ap); CHECK(c.answer(out, ap)); CHECK(out[0x808] == 0xee);
	f[36] = 7; f[37] = 255; c.heard(f, 0x40, ap); CHECK(c.answer(out, ap)); /* an element longer than the frame */

	if (!bad) puts("beacon ok");
	return bad != 0;
}
