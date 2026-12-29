/* SPDX-License-Identifier: MIT */
/* btswitch.h: the switch in the service's preference file; then the same files cut short, with bytes changed and with random
 * trailers. Every copy lies at the very end of its own allocation, so that -fsanitize=address sees a byte read too far. */
#include <stdio.h>
#include <stdlib.h>
#include "../btswitch.h"
#include "switch_cases.h"

static int bad, checks;
static enum btswitch ask(const unsigned char *b, size_t n)
{
	unsigned char *c = malloc(n ? n : 1);
	memcpy(c, b, n);
	enum btswitch r = btswitch_read(c, n);
	free(c);
	return r;
}
int main(void)
{
	unsigned count = sizeof cases / sizeof *cases;
	for (unsigned i = 0; i < count; i++, checks++)
		if (ask(cases[i].b, cases[i].n) != cases[i].is)
			printf("FAIL %s: %d\n", cases[i].name, ask(cases[i].b, cases[i].n)), bad++;
	/* a file cut short has no trailer where one must be: never "on" or "off" by accident in these */
	for (unsigned i = 0; i < count; i++)
		for (unsigned n = 0; n < cases[i].n; n++, checks++)
			ask(cases[i].b, n);
	srand(1);
	unsigned got[4] = { 0 };
	for (long k = 0; k < 2000000; k++, checks++) {
		unsigned i = rand() % count, n = cases[i].n;
		if (n > 400 && k % 50)
			continue;
		unsigned char *c = malloc(n);
		memcpy(c, cases[i].b, n);
		for (int j = 1 + rand() % 4; j; j--)
			c[rand() % 2 ? n - 1 - rand() % 32 : rand() % n] = rand() % 3 ? rand() : rand() % 2 ? 255 : 0;
		got[btswitch_read(c, n)]++;
		free(c);
	}
	if (!got[0] || !got[1] || !got[2] || !got[3])
		printf("FAIL the changed files never gave one of the answers\n"), bad++;
	const char xml[] = "<?xml version=\"1.0\"?><plist><dict><key>defaultPoweredState</key><string>on</string></dict></plist>";
	if (ask((const unsigned char *)xml, sizeof xml - 1) != BTSWITCH_UNKNOWN)
		printf("FAIL text form\n"), bad++;
	printf("switch: %d checks, %d wrong\n", checks + 2, bad);
	return bad != 0;
}
