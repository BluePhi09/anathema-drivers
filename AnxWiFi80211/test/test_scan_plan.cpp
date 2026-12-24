/* host test of include/anx_scan_plan.h (run by ../AnathemaWiFi/test/run.sh). SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include "../include/anx_scan_plan.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("scan plan: line %d: %s\n", __LINE__, #c); bad++; } } while (0)

static uint8_t list[10 * 0x38];
static void put(int i, const char *s)
{
	uint8_t *e = list + i * 0x38;
	uint32_t l = (uint32_t)strlen(s);
	memset(e, 0, 0x38); memcpy(e + 4, &l, 4); memcpy(e + 8, s, l);
}
static bool is(const uint8_t *p, uint8_t l, const char *s) { return l == strlen(s) && (!l || !memcmp(p, s, l)); }

int main()
{
	AnxScanPlan p;
	const uint8_t *s;
	uint8_t l;

	l = p.begin((const uint8_t *)"", 0, list, 0, false, 0, &s);             /* nobody named */
	CHECK(l == 0); CHECK(p.following(1000, &s) == 0);

	l = p.begin((const uint8_t *)"home", 4, list, 0, false, 0, &s);        /* one name, the old form */
	CHECK(is(s, l, "home")); CHECK(p.following(1000, &s) == 0);

	put(0, "home");                                                          /* one name, as a list */
	l = p.begin((const uint8_t *)"", 0, list, 1, false, 0, &s);
	CHECK(is(s, l, "home")); CHECK(p.following(1000, &s) == 0);

	put(1, "");                                                              /* auto-join: a known name and "everybody" */
	l = p.begin((const uint8_t *)"", 0, list, 2, false, 0, &s);
	CHECK(l == 0);
	l = p.following(1000, &s); CHECK(is(s, l, "home"));
	CHECK(p.following(2000, &s) == 0);

	l = p.begin((const uint8_t *)"", 0, list, 2, false, 0, &s);            /* the same, and it is in the air */
	p.result((const uint8_t *)"homer", 5); p.result((const uint8_t *)"hom", 3);
	CHECK(!p.heard[0]);
	p.result((const uint8_t *)"home", 4);
	CHECK(p.following(1000, &s) == 0);

	put(0, "a"); put(1, "b"); put(2, "a"); put(3, "c");                      /* several, one twice, one heard */
	l = p.begin((const uint8_t *)"", 0, list, 4, false, 0, &s);
	CHECK(l == 0); p.result((const uint8_t *)"b", 1);
	l = p.following(1000, &s); CHECK(is(s, l, "a"));
	l = p.following(2000, &s); CHECK(is(s, l, "c"));
	CHECK(p.following(3000, &s) == 0);

	l = p.begin((const uint8_t *)"", 0, list, 4, false, 0, &s);            /* slow scans: ends before macOS gives up */
	l = p.following(5000, &s); CHECK(is(s, l, "a"));
	CHECK(p.following(10000, &s) == 0);

	l = p.begin((const uint8_t *)"home", 4, list, 4, true, 0, &s);         /* passive: nobody is called */
	CHECK(l == 0); CHECK(p.following(1000, &s) == 0);

	uint32_t huge = 33; put(0, "x"); memcpy(list + 4, &huge, 4);             /* an impossible length, too many names */
	for (int i = 1; i < 10; i++) { char t[2] = { (char)('0' + i), 0 }; put(i, t); }
	l = p.begin((const uint8_t *)"", 0, list, 4000, false, 0, &s);
	CHECK(l == 0); CHECK(p.n == 9);

	if (!bad) printf("scan plan: all ok\n");
	return bad != 0;
}
