// Whose guest memory is wired for the device, and how much of it one may have (AnathemaVirtGPU, virtgpu3d.cpp). Plain
// arithmetic, checked on the build machine by guest_account_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

struct VGuestAccount {               // one program: all its connections together
	const void *program;             // its task; alone, as a program that has ended can still have pages with the device
	uint32_t uid;
	uint32_t refs;                   // connections, and pages the device has not let go of
	uint64_t bytes;
	VGuestAccount *next;
	uint32_t imports;                // blobs over the program's own memory
};

// Room for len more? wired: everything wired for the device, the display's surfaces among it; total: the device's limit.
// A program may have half of that and at most 1 GiB. The programs of one user may have three quarters together, so that the
// last quarter stays for WindowServer and root, whatever the others do.
static inline bool guestRoom(const VGuestAccount *all, const VGuestAccount *a, uint64_t wired, uint64_t total, uint64_t len)
{
	const uint64_t program = total / 2 < (1ull << 30) ? total / 2 : 1ull << 30;
	if (len > total || wired > total - len || a->bytes + len > program) return false;
	if (a->uid == 0 || a->uid == 88) return true;
	uint64_t user = len;
	for (const VGuestAccount *i = all; i; i = i->next)
		if (i->uid == a->uid) user += i->bytes;
	return user <= total / 4 * 3;
}

// Room for one blob more over a program's own memory? xnu counts the wirings of a page in 16 bits and panics when they run
// over, and every blob may be over the same page: so all together stay far below 65536. The same shares as for the bytes.
enum { GUEST_IMPORTS = 16384, GUEST_IMPORTS_PROGRAM = 4096 };
static inline bool importRoom(const VGuestAccount *all, const VGuestAccount *a)
{
	uint32_t n = 0, user = 0;
	for (const VGuestAccount *i = all; i; i = i->next) {
		n += i->imports;
		if (i->uid == a->uid) user += i->imports;
	}
	if (n >= GUEST_IMPORTS || a->imports >= GUEST_IMPORTS_PROGRAM) return false;
	return a->uid == 0 || a->uid == 88 || user < GUEST_IMPORTS / 4 * 3;
}

// Is a page in there twice (one page mapped at many addresses)? Puts the runs in order (heap sort: no recursion, no worst case).
struct VRun { uint64_t at, len; };
static inline bool runsOverlap(VRun *r, uint32_t n)
{
	for (uint32_t top = n / 2, end = n; end > 1;) {
		VRun v;
		if (top) v = r[--top];
		else { v = r[--end]; r[end] = r[0]; }
		uint32_t i = top;
		for (uint32_t c; (c = 2 * i + 1) < end; i = c) {
			if (c + 1 < end && r[c + 1].at > r[c].at) c++;
			if (r[c].at <= v.at) break;
			r[i] = r[c];
		}
		r[i] = v;
	}
	for (uint32_t i = 1; i < n; i++)
		if (r[i].at < r[i - 1].at + r[i - 1].len) return true;
	return false;
}
