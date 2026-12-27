/* SPDX-License-Identifier: MIT */
/* btid.h: which number a controller is shown under */
#include <stdio.h>
#include "../btid.h"

int main(void)
{
	static const uint32_t t[][2] = {                /* own, shown */
		{ 0x23570604, BTID_SHOWN }, { 0x0bda8771, BTID_SHOWN }, { 0x80870026, BTID_SHOWN }, { 0x0cf3e004, BTID_SHOWN },
		{ 0x0a120001, 0x0a120001 }, { 0x0a12ffff, 0x0a12ffff }, { 0x0a5c21e8, 0x0a5c21e8 },
		{ 0x0b05190e, 0x0b05190e }, { 0x0b05190f, BTID_SHOWN }, { 0x0489e0d8, 0x0489e0d8 }, { 0x0489e0e0, 0x0489e0e0 },
		{ 0x0489e0f1, 0x0489e0f1 }, { 0x0489e0f2, 0x0489e0f2 }, { 0x0489e0f6, 0x0489e0f6 }, { 0x0489e0c8, BTID_SHOWN },
		{ 0x0e8d7922, 0x0e8d7922 }, { 0x0e8d7961, BTID_SHOWN }, { 0x13d33568, 0x13d33568 }, { 0x13d33567, BTID_SHOWN },
	};
	unsigned bad = 0, n = sizeof t / sizeof *t;
	for (unsigned i = 0; i < n; i++)
		if (btid_shown(t[i][0]) != t[i][1])
			bad++, printf("BAD %08x is shown as %08x\n", t[i][0], btid_shown(t[i][0]));
	if (!btid_listed(BTID_SHOWN))
		bad++, printf("BAD the number we show is not on the list\n");
	printf("numbers: %u checks, %u failed\n", n + 1, bad);
	return bad != 0;
}
