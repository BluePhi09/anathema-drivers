/* SPDX-License-Identifier: MIT */
/* Apple's Bluetooth service (26C62) takes its way to the controller from the board name on the device tree's root: USB only for
 * the boards of some Macs. A PC has none, so it looks for a built-in PCIe controller only. The name on the root itself would make
 * every program take the PC for that Mac, and Apple's update servers would be told so. So only the service is told, when it asks.
 *
 * A single property asked for from user space (xnu, IOCopyPropertyCompatible) is looked up in the entry first and then, when it
 * isn't there, in the entry's dictionary "IOUserServiceProperties". Ours is empty and stays so in every list; its getObject()
 * answers this one question by who asks. The kernel's own readers never look there.
 *
 * A PC with a Mac identity of its user's choice (the installer's tick) has a name on the root. It is found first, so there our
 * object takes its place: the same bytes for every reader, only the pointer handed out for them depends on who asks. The
 * loader's own object comes back with the last adapter, and is all there is before we run or when we never do. */
#pragma once
#include <stdbool.h>
#include <string.h>

#define BTBOARD_KEY  "board-id"
#define BTBOARD_IN   "IOUserServiceProperties"
#define BTBOARD_NAME "Mac-F60DEB81FF30ACF6"     /* one of the boards the service knows with a USB controller */
enum { BTBOARD_GONE_MS = 4000 };                /* that long without an adapter: the name goes; one plugged in again keeps it */

/* `platform`: macOS holds the program for a part of itself (its trust list); `id`: the name it is signed with, null if none.
 * One of them alone is not enough: anybody can sign his program with that name */
static inline bool btboard_tell(bool platform, const char *id) { return platform && id && !strcmp(id, "com.apple.bluetoothd"); }

/* what the root allows. `name`: it has one; `len`: how long, 0 when it isn't plain data; `dictionary`: it has BTBOARD_IN.
 * In the place of a name only one of the same length goes: length and bytes are two questions, the answers must always fit */
enum btboard_way { BTBOARD_LEAVE, BTBOARD_ADD, BTBOARD_OVER };
static inline enum btboard_way btboard_way(bool name, unsigned len, bool dictionary)
{
	if (name)
		return len == sizeof BTBOARD_NAME ? BTBOARD_OVER : BTBOARD_LEAVE;
	return dictionary ? BTBOARD_LEAVE : BTBOARD_ADD;
}
