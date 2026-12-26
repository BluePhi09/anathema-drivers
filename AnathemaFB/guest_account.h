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
	uint32_t fences;                 // its fenced submissions on the queue
};

// root's or WindowServer's
static inline bool systemsOwn(const VGuestAccount *a) { return a->uid == 0 || a->uid == 88; }

// Room for len more? wired: everything wired for the device, the display's surfaces among it; total: the device's limit.
// A program may have half of that and at most 1 GiB. The programs of all users may have three quarters together, so that the
// last quarter stays for WindowServer and root, however many accounts are logged in.
static inline bool guestRoom(const VGuestAccount *all, const VGuestAccount *a, uint64_t wired, uint64_t total, uint64_t len)
{
	const uint64_t program = total / 2 < (1ull << 30) ? total / 2 : 1ull << 30;
	if (len > total || wired > total - len || a->bytes + len > program) return false;
	if (systemsOwn(a)) return true;
	uint64_t users = len;
	for (const VGuestAccount *i = all; i; i = i->next)
		if (!systemsOwn(i)) users += i->bytes;
	return users <= total / 4 * 3;
}

// Room for one blob more over a program's own memory? The number of all together is limited, with the same shares as the bytes.
enum { GUEST_IMPORTS = 16384, GUEST_IMPORTS_PROGRAM = 4096 };
static inline bool importRoom(const VGuestAccount *all, const VGuestAccount *a)
{
	uint32_t n = 0, users = 0;
	for (const VGuestAccount *i = all; i; i = i->next) {
		n += i->imports;
		if (!systemsOwn(i)) users += i->imports;
	}
	if (n >= GUEST_IMPORTS || a->imports >= GUEST_IMPORTS_PROGRAM) return false;
	return systemsOwn(a) || users < GUEST_IMPORTS / 4 * 3;
}

// Fenced submissions on the device's queue. One stays there until its fence is reached, or for good when the host never answers it (a
// hung GPU, a context the host's renderer dropped), so they may fill three quarters of the queue at most: the rest is the display's.
// A request holds one descriptor with indirect tables (vgPost), without them two, one of 64 KiB and more usually three.
static inline uint32_t fenceLimit(uint32_t queueSize, bool indirect)
{
	return queueSize / 4 * 3 / (indirect ? 1 : 3);
}

// Room for one more? A program may have half of the limit, the programs of all users three quarters of it together.
static inline bool fenceRoom(const VGuestAccount *all, const VGuestAccount *a, uint32_t queued, uint32_t limit)
{
	if (queued >= limit) return false;
	if (systemsOwn(a)) return true;
	uint32_t users = 0;
	for (const VGuestAccount *i = all; i; i = i->next)
		if (!systemsOwn(i)) users += i->fences;
	return a->fences < limit / 2 && users < limit / 4 * 3;
}

// One is through. onQueue: it was on the queue (vgPost counts it in queued); one the queue did not take was never counted.
static inline void fenceBack(VGuestAccount *a, uint32_t *queued, uint32_t *stranded, bool closed, bool onQueue)
{
	if (!onQueue) return;
	if (a->fences) a->fences--;
	if (*queued) --*queued;
	if (closed && *stranded) --*stranded;
}

// May len bytes of the host-visible region's free ones go to this program? The last eighth stays for WindowServer and root: one
// program (a game with many buffers) can use up the rest, and the desktop is drawn from there, too.
static inline bool regionRoom(const VGuestAccount *a, uint64_t free, uint64_t total, uint64_t len)
{
	return len <= free && (systemsOwn(a) || free - len >= total / 8);
}

// Puts a resource the device did not answer for behind the others that wait: the next question is about another one, so that
// one that is never answered holds back none of them.
template <class T> static inline void askLast(T **list, T *h)
{
	while (*list) list = &(*list)->next;
	h->next = nullptr;
	*list = h;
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
