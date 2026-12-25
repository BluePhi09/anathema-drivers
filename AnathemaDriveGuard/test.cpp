// Host test of guard.h: every mark is found on a drive's image where it belongs, and nothing else is. SPDX-License-Identifier: MIT
#include "guard.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
static int bad;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)
struct Drive { std::vector<uint8_t> d; uint64_t broken = ~0ull; };
static bool rd(void *c, uint64_t at, uint8_t *to, uint32_t n)
{
	Drive &v = *(Drive *)c;
	if (at > v.d.size() || n > v.d.size() - at) { bad++; puts("FAIL: a read past the end"); return false; }
	if (v.broken >= at && v.broken < at + n) return false;
	memcpy(to, v.d.data() + at, n);
	return true;
}
int main()
{
	enum { SIZE = 32 << 20 };
	bool failed;
	Drive v;
	v.d.assign(SIZE, 0);
	T(!raidMark(SIZE, rd, &v, &failed) && !failed, "an empty drive");
	for (auto &x : v.d) x = (uint8_t)(&x - v.d.data() + 77);
	T(!raidMark(SIZE, rd, &v, &failed) && !failed, "a drive full of something else");
	unsigned n = 0;
	for (const RaidMark &m : kRaidMarks) {
		v.d.assign(SIZE, 0);
		uint32_t len = 0;
		const uint64_t at = (m.fromEnd ? SIZE - m.fromEnd * 512ull : 0) + m.at;
		for (; m.hex[2 * len]; len++) {
			T(m.hex[2 * len + 1], "%s: half a byte", m.whose);
			const bool any = m.hex[2 * len] == '?';
			T(any ? m.hex[2 * len + 1] == '?' : hexDigit(m.hex[2 * len]) >= 0 && hexDigit(m.hex[2 * len + 1]) >= 0, "%s: not hex", m.whose);
			v.d[at + len] = any ? 0xee : (uint8_t)(hexDigit(m.hex[2 * len]) << 4 | hexDigit(m.hex[2 * len + 1]));
		}
		T(len <= MARK_MAX, "%s: longer than the buffer", m.whose);
		const char *w = raidMark(SIZE, rd, &v, &failed);
		T(w && !strcmp(w, m.whose) && !failed, "%s, %u sectors before the end: found %s", m.whose, m.fromEnd, w ? w : "nothing");
		v.broken = at;
		T(!raidMark(SIZE, rd, &v, &failed) && failed, "%s: unreadable, and nobody says so", m.whose);
		v.broken = ~0ull;
		v.d[at] ^= 1;
		T(!raidMark(SIZE, rd, &v, &failed), "%s: found with a wrong first byte", m.whose);
		n++;
	}
	for (uint64_t s : {0ull, 1ull, 511ull, 512ull, 1024ull, 4096ull, 8192ull, 1580544ull}) { v.d.assign(s, 0); raidMark(s, rd, &v, &failed); }      // tiny drives: no read past the end
	printf("%u marks: %s\n", n, bad ? "FAILED" : "ok");
	return bad != 0;
}
