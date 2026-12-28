/* SPDX-License-Identifier: MIT */
/* btboard.h: who is told the board's name, and on which root */
#include <stdio.h>
#include "../btboard.h"

int main(void)
{
	unsigned bad = 0, n = 0;
#define IS(what, want) do { n++; if ((what) != (want)) bad++, printf("BAD line %d: " #what "\n", __LINE__); } while (0)
	IS(btboard_tell(true, "com.apple.bluetoothd"), true);
	IS(btboard_tell(false, "com.apple.bluetoothd"), false);
	IS(btboard_tell(true, 0), false);
	IS(btboard_tell(false, 0), false);
	static const char *const others[] = { "", "com.apple.bluetooth", "com.apple.bluetoothd2", "com.apple.bluetoothd ", "bluetoothd", "com.apple.mobileassetd", "COM.APPLE.BLUETOOTHD" };
	for (unsigned i = 0; i < sizeof others / sizeof *others; i++) {
		IS(btboard_tell(true, others[i]), false);
		IS(btboard_tell(false, others[i]), false);
	}
	for (int i = 0; i < 4; i++)
		IS(btboard_free(i & 1, i & 2), i == 0);
	IS(strncmp(BTBOARD_NAME, "Mac-", 4), 0);        /* the launcher of the service (btpick.h) wants one like that */
	printf("board: %u checks, %u failed\n", n, bad);
	return bad != 0;
}
