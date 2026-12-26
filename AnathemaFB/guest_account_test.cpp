// host test for guest_account.h: clang++ -std=gnu++17 -Wall -Wextra -Werror guest_account_test.cpp -o /tmp/t && /tmp/t
#include "guest_account.h"
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } } while (0)

int main()
{
	const uint64_t M = 1 << 20, G = 1ull << 30;
	VGuestAccount server = {&server, 88, 1, 0, nullptr, 0, 0}, a = {&a, 501, 1, 0, &server, 0, 0}, b = {&b, 501, 1, 0, &a, 0, 0}, c = {&c, 502, 1, 0, &b, 0, 0};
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
	VGuestAccount again = {&again, 88, 1, 0, &c, 0, 0};
	CHECK(guestRoom(&again, &again, 512 * M, G, 512 * M) && !guestRoom(&again, &again, 512 * M, G, 512 * M + 4096));
	CHECK(!room(a, G, ~0ull) && !room(server, G, ~0ull - 4095));             // no wrap
	// how many blobs over a program's own memory
	VGuestAccount d = {&d, 501, 1, 0, &c, 0, 0}, e = {&e, 501, 1, 0, &d, 0, 0};
	CHECK(importRoom(&e, &a));
	a.imports = GUEST_IMPORTS_PROGRAM - 1;
	CHECK(importRoom(&e, &a));
	a.imports++;
	CHECK(!importRoom(&e, &a) && importRoom(&e, &b));
	b.imports = d.imports = GUEST_IMPORTS_PROGRAM;
	CHECK(!importRoom(&e, &e) && importRoom(&e, &server) && !importRoom(&e, &c));  // all users together: three quarters
	server.imports = GUEST_IMPORTS_PROGRAM;
	CHECK(!importRoom(&e, &server));                                               // everything together
	// fences: never the whole queue, whatever its size (two descriptors each, three without indirect tables)
	for (uint32_t q = 8; q <= 256; q *= 2) CHECK(fenceLimit(q, true) * 2 <= q / 4 * 3 && fenceLimit(q, false) * 3 <= q / 4 * 3 && fenceLimit(q, false));
	const uint32_t most = fenceLimit(256, true);
	uint32_t queued = 0, stranded = 0;
	VGuestAccount *prog[] = {&a, &b, &c, &d};
	for (int i = 0; i < 1000; i++)                                                 // four programs, no answer to any
		if (fenceRoom(&e, prog[i % 4], queued, most)) { prog[i % 4]->fences++; queued++; }
	CHECK(queued == most / 4 * 3 && !fenceRoom(&e, &e, queued, most) && fenceRoom(&e, &server, queued, most));
	while (fenceRoom(&e, &server, queued, most)) { server.fences++; queued++; }
	CHECK(queued == most);
	const uint32_t was = a.fences;
	for (int i = 0; i < 100; i++) fenceBack(&a, &queued, &stranded, false, false); // not taken by the queue: nothing comes back
	CHECK(queued == most && a.fences == was);
	stranded = 1;
	fenceBack(&a, &queued, &stranded, true, true);
	CHECK(queued == most - 1 && a.fences == was - 1 && !stranded);
	a.fences = b.fences = c.fences = d.fences = 0;
	for (queued = 0; fenceRoom(&e, &a, queued, most); queued++) a.fences++;        // one alone: half
	CHECK(a.fences == most / 2 && fenceRoom(&e, &b, queued, most));
	// the host-visible region: a program takes all it can get, the desktop still gets some
	uint64_t left = 256 * M;
	while (regionRoom(&a, left, 256 * M, 4 * M)) left -= 4 * M;
	CHECK(left == 32 * M && regionRoom(&server, left, 256 * M, 32 * M) && !regionRoom(&server, left, 256 * M, 33 * M));
	CHECK(!regionRoom(&a, left, 256 * M, ~0ull) && !regionRoom(&server, left, 256 * M, ~0ull));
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
