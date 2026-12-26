// Host test of guard.h: a crafted member of every maker is found, a damaged one and ordinary drives aren't. The members are made from
// the formats (FreeBSD's sys/geom/raid) with places and numbers of their own, not from raid_marks.h; where there is a blkid, it has to
// call each what this test says it is. None comes from a real controller. SPDX-License-Identifier: MIT
#include "guard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <string>
#include <vector>
static int bad;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)
typedef std::vector<uint8_t> Bytes;
struct Drive { Bytes d; uint64_t broken = ~0ull; };
static bool rd(void *c, uint64_t at, uint8_t *to, uint32_t n)
{
	Drive &v = *(Drive *)c;
	if (at > v.d.size() || n > v.d.size() - at) { bad++; puts("FAIL: a read past the end"); return false; }
	if (v.broken >= at && v.broken < at + n) return false;
	memcpy(to, v.d.data() + at, n);
	return true;
}
enum { SIZE = 32 << 20 };
static Bytes text(const char *s) { return Bytes(s, s + strlen(s)); }
static Bytes sector(std::vector<std::pair<unsigned, Bytes>> w) { Bytes b(512, 0); for (auto &x : w) memcpy(&b[x.first], x.second.data(), x.second.size()); return b; }
static void put(Bytes &b, unsigned at, uint32_t v, unsigned n) { for (unsigned i = 0; i < n; i++) b[at + i] = (uint8_t)(v >> 8 * i); }
static uint32_t words(const Bytes &b, unsigned len, unsigned n) { uint32_t s = 0; for (unsigned i = 0; i < len; i += n) for (unsigned j = 0; j < n; j++) s += (uint32_t)b[i + j] << 8 * j; return s; }

static Bytes silicon(bool blkids)
{
	Bytes b = sector({{262, {0x95, 0x10}}, {266, {2, 0}}, {279, {1, 1}}});   // maker's PCI number, version 2, a mirror
	if (blkids) b[99] = 0x2f;
	put(b, 318, 0u - words(b, 318, 2), 2);
	return b;
}
static Bytes via() { Bytes b = sector({{0, {0x55, 0xaa, 1, 4}}, {8, {0, 0xff, 0x34, 0x12}}}); for (int i = 0; i < 50; i++) b[50] += b[i]; return b; }
static Bytes nvidia() { Bytes b = sector({{0, text("NVIDIA  ")}, {8, {30}}, {16, {100}}}); put(b, 12, 0u - words(b, 120, 4), 4); return b; }
static Bytes jmicron() { Bytes b = sector({{0, {'J', 'M', 1, 0}}}); put(b, 126, 0u - words(b, 126, 2), 2); return b; }

struct Member { const char *whose, *blkid; unsigned fromEnd; uint64_t at; Bytes b; unsigned flip; };   // fromEnd 0: at counts from the start

// blkid's word for the drive, "?" without a blkid
static std::string blkid(const Drive &v)
{
	static const bool there = !system("command -v blkid >/dev/null 2>&1");
	if (!there) return "?";
	const char *t = getenv("TMPDIR");
	const std::string f = std::string(t ? t : "/tmp") + "/anathema-guard-" + std::to_string(getpid());
	FILE *o = fopen(f.c_str(), "wb");
	if (!o || fwrite(v.d.data(), 1, v.d.size(), o) != v.d.size() || fclose(o)) { perror(f.c_str()); exit(1); }
	FILE *p = popen(("blkid -p -o value -s TYPE '" + f + "'").c_str(), "r");
	char s[80] = "";
	if (p) { if (!fgets(s, sizeof s, p)) *s = 0; pclose(p); }
	unlink(f.c_str());
	s[strcspn(s, "\n")] = 0;
	return s;
}

int main()
{
	const char *intel = "Intel Raid ISM Cfg Sig. 1.3.00", *isw = "isw_raid_member", *hpt = "hpt37x_raid_member", *hpt45 = "hpt45x_raid_member";
	const Bytes ddf = {0xde, 0x11, 0xde, 0x11}, ddfLittle = {0x11, 0xde, 0x11, 0xde};
	// blkid "": it doesn't know this place or, for DDF, wants a whole header, which only a real tool writes
	std::vector<Member> all = {
		{"Intel RST", isw, 2, 0, text(intel), 0}, {"Intel RST", "", 16, 0, text(intel), 0},
		{"AMD RAIDXpert2", "", 0, 10485760, sector({{8, text("RAIDCore")}, {0x2c, {0, 0, 3, 0}}}), 8},
		{"DDF", "", 1, 0, ddf, 0}, {"DDF", "", 1, 0, ddfLittle, 0}, {"DDF", "", 8, 0, ddf, 0}, {"DDF", "", 8, 0, ddfLittle, 0}, {"Adaptec", "", 257, 0, ddf, 0},
		{"NVIDIA", "nvidia_raid_member", 2, 0, nvidia(), 0},
		{"LSI MegaRAID", "lsi_mega_raid_member", 1, 0, text("$XIDE$"), 0},
		{"Adaptec HostRAID", "adaptec_raid_member", 1, 0, sector({{0, {0x37, 0xfc, 0x4d, 0x1e}}, {256, text("DPTM")}}), 256},
		{"Silicon Image", "silicon_medley_raid_member", 1, 0, silicon(true), 40}, {"Silicon Image", "", 1, 0, silicon(false), 40},
		{"VIA", "via_raid_member", 1, 0, via(), 11},
		{"JMicron", "jmicron_raid_member", 1, 0, jmicron(), 0},
		{"HighPoint", hpt45, 11, 0, {0xf3, 0x16, 0x78, 0x5a}, 0}, {"HighPoint", hpt45, 11, 0, {0xfd, 0x16, 0x78, 0x5a}, 0},
		{"HighPoint", hpt, 0, 4640, {0xf0, 0x16, 0x78, 0x5a}, 0}, {"HighPoint", hpt, 0, 4640, {0xfd, 0x16, 0x78, 0x5a}, 0},
	};
	for (unsigned s : {63, 255, 256, 16, 399, 591, 675, 735, 911, 974, 991, 951, 3087}) all.push_back({"Promise", "promise_fasttrack_raid_member", s, 0, text("Promise Technology, Inc."), 0});

	bool failed;
	Drive v;
	unsigned judged = 0;
	for (const Member &m : all) {
		v.d.assign(SIZE, 0);
		const uint64_t at = (m.fromEnd ? SIZE - m.fromEnd * 512ull : 0) + m.at;
		memcpy(&v.d[at], m.b.data(), m.b.size());
		if (*m.blkid) { const std::string b = blkid(v); judged += b != "?"; T(b == "?" || b == m.blkid, "%s, %u sectors before the end: blkid says '%s'", m.whose, m.fromEnd, b.c_str()); }
		const char *w = raidMark(SIZE, rd, &v, &failed);
		T(w && !strcmp(w, m.whose) && !failed, "%s, %u sectors before the end: found %s", m.whose, m.fromEnd, w ? w : "nothing");
		v.broken = at + m.flip;
		T(!raidMark(SIZE, rd, &v, &failed) && failed, "%s: unreadable, and nobody says so", m.whose);
		v.broken = ~0ull;
		v.d[at + m.flip] ^= 0x20;
		T(!raidMark(SIZE, rd, &v, &failed) && !failed, "%s: found though damaged", m.whose);
	}

	// ordinary drives
	v.d.assign(SIZE, 0);
	T(!raidMark(SIZE, rd, &v, &failed) && !failed, "an empty drive");
	for (auto &x : v.d) x = (uint8_t)(&x - v.d.data() + 77);
	T(!raidMark(SIZE, rd, &v, &failed) && !failed, "a drive full of something else");
	v.d.assign(SIZE, 0);
	for (uint64_t at : {(uint64_t)0, (uint64_t)SIZE - 512}) memcpy(&v.d[at], sector({{0, {0x55, 0xaa}}, {510, {0x55, 0xaa}}}).data(), 512);
	T(!raidMark(SIZE, rd, &v, &failed), "a sector that begins as VIA's does, without its sum");
	v.d.assign(SIZE, 0xff);
	T(!raidMark(SIZE, rd, &v, &failed), "a drive of ones");

	T(serialListed("WD-1,S/N22", "  S/N22  ") && serialListed("WD-1,S/N22", "WD-1") && serialListed("anraid_dg_7", "ANRAID DG 7   "), "a serial number that is in the list");
	T(!serialListed("WD-1,S/N22", "S/N2") && !serialListed("WD-1,S/N22", "S/N222") && !serialListed("WD-1,S/N22", "WD-1,S/N22") && !serialListed("WD-1", "") && !serialListed("WD-1", "   ")
		&& !serialListed("", "WD-1") && !serialListed(",", "") && !serialListed("1", "WD-1"), "a serial number that isn't in the list");

	for (const RaidMark &m : kRaidMarks) {
		const size_t n = strlen(m.hex);
		T(n && n % 2 == 0 && n / 2 <= MARK_MAX && m.sum <= SUM_MAX && (!m.bits || m.bits == 8 || m.bits == 16), "%s: a mark that raidMark() can't take", m.whose);
		for (size_t i = 0; i < n; i += 2) T(m.hex[i] == '?' ? m.hex[i + 1] == '?' : hexDigit(m.hex[i]) >= 0 && hexDigit(m.hex[i + 1]) >= 0, "%s: not hex", m.whose);
		bool made = false;
		for (const Member &c : all) made |= !strcmp(c.whose, m.whose);
		T(made, "%s: no crafted member in this test", m.whose);
	}
	for (uint64_t s : {0ull, 1ull, 511ull, 512ull, 1024ull, 4096ull, 8192ull, 1580544ull}) { v.d.assign(s, 0); raidMark(s, rd, &v, &failed); }      // tiny drives: no read past the end
	printf("%zu crafted members, %u of them judged by blkid: %s\n", all.size(), judged, bad ? "FAILED" : "ok");
	return bad != 0;
}
