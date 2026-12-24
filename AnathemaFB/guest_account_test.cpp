// host test for guest_account.h: clang++ -std=gnu++17 -Wall -Wextra -Werror guest_account_test.cpp -o /tmp/t && /tmp/t
#include "guest_account.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } } while (0)

int main()
{
	const uint64_t M = 1 << 20, G = 1ull << 30;
	VGuestAccount server = {&server, 88, 1, 0, nullptr, 0}, a = {&a, 501, 1, 0, &server, 0}, b = {&b, 501, 1, 0, &a, 0}, c = {&c, 502, 1, 0, &b, 0};
	auto room = [&](VGuestAccount &x, uint64_t total, uint64_t len, uint64_t display = 0) {
		return guestRoom(&c, &x, server.bytes + a.bytes + b.bytes + c.bytes + display, total, len);
	};
	CHECK(room(a, G, 512 * M) && !room(a, G, 512 * M + 4096));               // a program: half
	CHECK(room(a, 16 * G, G) && !room(a, 16 * G, G + 4096));                 // and at most 1 GiB
	a.bytes = 512 * M;
	CHECK(!room(a, G, 4096));
	CHECK(room(b, G, 256 * M) && !room(b, G, 256 * M + 4096));               // a user: three quarters
	b.bytes = 256 * M;
	CHECK(!room(b, G, 4096));
	CHECK(!room(c, G, 4096));                                                // a second user shares them
	CHECK(room(server, G, 256 * M) && !room(server, G, 256 * M + 4096));     // the rest is there for WindowServer
	b.bytes = 0;
	CHECK(room(c, G, 256 * M) && !room(c, G, 256 * M + 4096));
	CHECK(room(c, G, 256 * M, 256 * M) && !room(c, G, 256 * M, 256 * M + 4096));   // everything together: the total
	b.bytes = 256 * M;
	server.bytes = 256 * M;
	CHECK(!room(server, G, 4096) && !room(c, G, 4096));
	// WindowServer started again while the pages of the one before are still with the device: no limit for its user
	a.bytes = b.bytes = 0;
	server.bytes = 512 * M;
	VGuestAccount again = {&again, 88, 1, 0, &c, 0};
	CHECK(guestRoom(&again, &again, 512 * M, G, 512 * M) && !guestRoom(&again, &again, 512 * M, G, 512 * M + 4096));
	CHECK(!room(a, G, ~0ull) && !room(server, G, ~0ull - 4095));             // no wrap
	// how many blobs over a program's own memory
	VGuestAccount d = {&d, 501, 1, 0, &c, 0}, e = {&e, 501, 1, 0, &d, 0};
	CHECK(importRoom(&e, &a));
	a.imports = GUEST_IMPORTS_PROGRAM - 1;
	CHECK(importRoom(&e, &a));
	a.imports++;
	CHECK(!importRoom(&e, &a) && importRoom(&e, &b));
	b.imports = d.imports = GUEST_IMPORTS_PROGRAM;
	CHECK(!importRoom(&e, &e) && importRoom(&e, &server) && !importRoom(&e, &c));  // all users together: three quarters
	server.imports = GUEST_IMPORTS_PROGRAM;
	CHECK(!importRoom(&e, &server));                                               // everything together
	// resources the device did not answer for: 1 never gets an answer, 2 and 3 do, and all three are asked for
	struct Held { int res; Held *next; } h3 = {3, nullptr}, h2 = {2, &h3}, h1 = {1, &h2}, *held = &h1;
	int asked = 0;
	for (int round = 0; round < 3; round++) {
		Held *h = held;
		held = h->next;
		asked |= 1 << h->res;
		if (h->res == 1) askLast(&held, h);
	}
	CHECK(asked == 14 && held == &h1 && !h1.next);
	// a page twice
	static VRun r[16384];
	auto runs = [&](uint32_t n, uint64_t step) { for (uint32_t i = 0; i < n; i++) r[i] = {((uint64_t)i * 7919 % n) * step, 4096}; };
	CHECK(!runsOverlap(r, 0) && !runsOverlap(r, 1));
	runs(16384, 4096);
	CHECK(!runsOverlap(r, 16384));
	for (uint32_t i = 1; i < 16384; i++) if (r[i].at < r[i - 1].at) { CHECK(!"in order"); break; }
	runs(16384, 0);
	CHECK(runsOverlap(r, 16384));
	runs(16384, 8192);
	r[5].at = r[16000].at;
	CHECK(runsOverlap(r, 16384));
	runs(16383, 8192);
	r[77].len = 12288;                                                             // reaches into the next one
	CHECK(runsOverlap(r, 16383));
	VRun two[] = {{8192, 4096}, {0, 8192}}, both[] = {{4096, 4096}, {0, 8192}};
	CHECK(!runsOverlap(two, 2) && runsOverlap(both, 2));
	puts(bad ? "guest account: FAILED" : "guest account: ok");
	return bad != 0;
}
