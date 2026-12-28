/* SPDX-License-Identifier: MIT */
/* Apple's Bluetooth service (26C62) takes its way to the controller from the board name on the device tree's root: USB only for
 * the boards of some Macs. A PC has none, so it looks for a built-in PCIe controller only. The name on the root itself would make
 * every program take the PC for that Mac, and Apple's update servers would be told so. So only the service is told, when it asks.
 *
 * A single property asked for from user space (xnu, IOCopyPropertyCompatible) is looked up in the entry first and then, when it
 * isn't there, in the entry's dictionary "IOUserServiceProperties". Ours is empty and stays so in every list; its getObject()
 * answers this one question by who asks. The kernel's own readers never look there. */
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

/* a root with a name of its own (a user's Mac identity) or with such a dictionary already is left as it is */
static inline bool btboard_free(bool name, bool dictionary) { return !name && !dictionary; }
