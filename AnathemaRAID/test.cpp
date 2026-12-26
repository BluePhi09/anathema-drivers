// Host test of imsm.h.  test            built-in checks: good metadata, each reason to refuse, random damage
//                       test WANT NUMBER IMAGE=SERIAL...   an array made by Linux: WANT is what Linux reads of volume NUMBER;
//                                       compares every byte
// c++ -std=gnu++17 -g -fsanitize=address,undefined -o test test.cpp && ./test
// SPDX-License-Identifier: MIT
#include "imsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
using namespace imsm;
typedef std::vector<uint8_t> Bytes;
static int bad, checks;
#define CHECK(x, ...) do { checks++; if (!(x)) { bad++; printf("WRONG line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static void w32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> i * 8); }
static void seal(Bytes &m)
{
	uint32_t s = 0;
	w32(&m[32], 0);
	for (size_t i = 0; i < m.size(); i += 4) s += le32(&m[i]);
	w32(&m[32], s);
}
static const uint64_t SECTORS = 204800;
// n drives "SERIAL-0123456789-i", one volume
static Bytes make(int level, int n, uint32_t strip, uint32_t total, uint32_t dsk)
{
	Bytes m(CONF + n * DISK + VOL + MAP + n * 4);
	memcpy(&m[0], "Intel Raid ISM Cfg Sig. 1.3.00", 30);
	w32(&m[36], (uint32_t)m.size()); w32(&m[40], 0x1234); w32(&m[44], 7); w32(&m[52], 0x80000003);
	m[56] = (uint8_t)n; m[57] = 1;
	for (int i = 0; i < n; i++) {
		uint8_t *d = &m[CONF + i * DISK];
		memcpy(d, "-0123456789-00-", 15);
		d[15] = (uint8_t)('0' + i);
		w32(d + 16, (uint32_t)SECTORS); w32(d + 24, 2);
	}
	uint8_t *q = &m[CONF + n * DISK], *a = q + VOL;
	memcpy(q, "test", 4); w32(q + 16, total); w32(q + 24, 0xc);
	w32(a + 4, dsk); a[12] = (uint8_t)strip; a[13] = (uint8_t)(strip >> 8); a[15] = (uint8_t)level; a[16] = (uint8_t)n; a[17] = level == 1 ? 2 : 1; a[18] = 255;
	for (int i = 0; i < n; i++) w32(a + MAP + i * 4, (uint32_t)(n - 1 - i));
	seal(m);
	return m;
}
static const char *run(const Bytes &m, Array *a, const char *serial = "SERIAL-0123456789-00-0", uint64_t sectors = SECTORS)
{
	Bytes copy(m);                              // its own block, so that the sanitizer sees a read beyond the end
	return parse(copy.data(), (uint32_t)copy.size(), sectors, serial, a);
}
template<class F> static void refused(const char *what, const char *why, Bytes m, F change, bool sealed = true)
{
	Array a;
	change(m);
	if (sealed) seal(m);
	const char *r = run(m, &a);
	CHECK(r && strstr(r, why), "%s: %s", what, r ? r : "accepted");
}

static void builtin()
{
	Array a;
	const Bytes mi = make(1, 2, 128, 192512, 194560), st = make(0, 3, 32, 454656, 153600);
	const uint32_t V = CONF + 2 * DISK, M = V + VOL;
	const char *r = run(mi, &a);
	CHECK(!r, "good mirror refused: %s", r);
	CHECK(a.id == 0x1234 && a.generation == 7 && a.disks == 2 && a.self == 0 && a.vol[0].bytes == 192512u * 512 && a.vol[0].level == 1, "mirror read wrongly");
	r = run(st, &a, "0123456789-00-2");
	CHECK(r, "a serial number that is only alike was taken");
	r = run(st, &a, "x-0123456789-00-2  ");
	CHECK(!r && a.self == 2 && a.vol[0].level == 0, "good stripe: %s", r ? r : "wrong place");
	uint8_t d; uint64_t w, n = place(&a.vol[0], 16384 * 4 + 100, &d, &w);
	CHECK(n == 16284 && d == 1 && w == 16384 + 100, "place: %llu bytes, drive %d at %llu", (unsigned long long)n, d, (unsigned long long)w);
	#define T(x) (const uint8_t *)x "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"
	CHECK(sameSerial(T("WD-WCAV51234567"), "     WD-WCAV51234567"), "blanks in front");
	CHECK(sameSerial(T("S2R5NX0H12345"), "S2R5NX0H12345       "), "blanks behind");
	CHECK(sameSerial(T("5NX0H12345678901"), " S2R5NX0H12345678901 "), "the last 16 characters, counted without the padding");
	CHECK(sameSerial(T("S2R5 0H12345"), "S2R5 0H12345"), "a blank inside that both have");
	CHECK(!sameSerial(T("S2R5NX0H12345"), "S2R5NX0H 12345"), "a blank inside that only the drive has");
	CHECK(!sameSerial(T("S2R5NX0H12345"), "S2R5NX0H123456"), "only the beginning is alike");
	CHECK(!sameSerial(T("S2R5NX0H123456"), "S2R5NX0H12345"), "only the beginning is alike, the other way round");
	CHECK(!sameSerial(T("123"), "123"), "too short to name one drive");
	CHECK(!sameSerial((const uint8_t *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", ""), "empty serial numbers are alike");

	n = place(&a.vol[0], 16384 * 3, &d, &w);
	CHECK(d == 2 && w == 16384 && n == 16384, "the order of the drives comes from the volume's own table");
	const Bytes odd = make(0, 2, 32, 100, 153600);
	r = run(odd, &a);
	CHECK(!r && place(&a.vol[0], 96 * 512, &d, &w) == 4 * 512, "a last piece shorter than a strip: %s", r ? r : "wrong length");
	uint32_t size;
	Bytes head(mi);
	CHECK(marked(head.data(), &size) && size == mi.size(), "size");
	head[36]++;
	CHECK(marked(head.data(), &size) && !size, "a size that isn't whole words");
	head[0] = 'i';
	CHECK(!marked(head.data(), &size), "not the mark");
	Bytes two(mi);                              // the same volume twice, and then the second one behind the first
	two.insert(two.end(), mi.begin() + V, mi.end());
	two[57] = 2; w32(&two[36], (uint32_t)two.size());
	refused("two volumes in the same place", "overlap", two, [](Bytes &) {});
	for (uint32_t at : { V, V + VOL + MAP + 8 }) { w32(&two[at + 16], 1000); w32(&two[at + VOL + 4], 1000); }
	w32(&two[V + VOL + MAP + 8 + VOL], 1000); seal(two);
	r = run(two, &a);
	CHECK(!r && a.volumes == 2 && a.vol[1].offset == 512000, "two volumes: %s", r ? r : "read wrongly");

	refused("drive table of the volume is cut off", "cut off", mi, [](Bytes &m) { m.resize(m.size() - 4); w32(&m[36], (uint32_t)m.size()); });
	refused("spare that is marked as used", "spare", mi, [](Bytes &m) { m[CONF + DISK + 24] = 3; });
	refused("disabled", "spare", mi, [](Bytes &m) { m[CONF + DISK + 24] = 0x82; });
	refused("a drive no volume uses", "unused", make(1, 3, 128, 1000, 1000), [](Bytes &m) { uint8_t *q = &m[CONF + 3 * DISK + VOL]; q[16] = 2; });
	refused("stripe of mirrors", "level", st, [](Bytes &m) { m[CONF + 3 * DISK + VOL + 17] = 2; });
	refused("checksum", "checksum", mi, [](Bytes &m) { m[45] ^= 1; }, false);
	refused("version", "version", mi, [](Bytes &m) { m[26] = '4'; });
	refused("attribute", "attribute", mi, [](Bytes &m) { m[55] |= 0x02; });
	refused("clone and go", "attribute", mi, [](Bytes &m) { m[52] |= 0x20; });
	refused("bad block log", "bad blocks", mi, [](Bytes &m) { m[72] = 8; });
	refused("no drives", "number of drives", mi, [](Bytes &m) { m[56] = 0; });
	refused("9 drives", "number of drives", mi, [](Bytes &m) { m[56] = 9; });
	refused("cut off after the drives", "cut off", mi, [](Bytes &m) { m[56] = 8; });
	refused("second volume isn't there", "cut off", mi, [](Bytes &m) { m[57] = 2; });
	refused("failed drive", "failed", mi, [](Bytes &m) { m[CONF + DISK + 24] = 6; });
	refused("spare", "spare", mi, [](Bytes &m) { m[CONF + DISK + 24] = 1; });
	refused("serial twice", "table", mi, [](Bytes &m) { memcpy(&m[CONF + DISK], &m[CONF], 16); });
	refused("serial not there", "table", mi, [](Bytes &m) { m[CONF + 3] = 'x'; });
	refused("size of the drive", "another size", mi, [](Bytes &m) { m[CONF + 16]++; });
	refused("size of the drive, high", "another size", mi, [](Bytes &m) { m[CONF + 32]++; });
	refused("rebuild", "rebuilt", mi, [=](Bytes &m) { m[V + 88] = 1; });
	refused("rebuild mark on a drive", "rebuilt", mi, [=](Bytes &m) { m[M + MAP + 3] = 1; });
	refused("drive number = number of drives", "isn't there", mi, [=](Bytes &m) { m[M + MAP] = 2; });
	refused("drive twice", "twice", mi, [=](Bytes &m) { m[M + MAP] = m[M + MAP + 4]; });
	refused("dirty", "cleanly", mi, [=](Bytes &m) { m[V + 90] = 1; });
	refused("dirty, state", "cleanly", mi, [=](Bytes &m) { m[V + 24] |= 0x10; });
	refused("bad blocks", "errors", mi, [=](Bytes &m) { m[V + 94] = 1; });
	refused("degraded", "healthy", mi, [=](Bytes &m) { m[M + 14] = 2; });
	refused("RAID5", "level", st, [](Bytes &m) { m[CONF + 3 * DISK + VOL + 15] = 5; });
	refused("RAID1 of three", "level", st, [](Bytes &m) { m[CONF + 3 * DISK + VOL + 15] = 1; m[CONF + 3 * DISK + VOL + 17] = 3; });
	refused("strip 0", "strip", st, [](Bytes &m) { m[CONF + 3 * DISK + VOL + 12] = 0; });
	refused("strip 33", "strip", st, [](Bytes &m) { m[CONF + 3 * DISK + VOL + 12] = 33; });
	refused("mirror larger than its drives", "larger", mi, [=](Bytes &m) { w32(&m[V + 16], 194561); });
	refused("stripe larger than its drives", "larger", st, [](Bytes &m) { w32(&m[CONF + 3 * DISK + 16], 153600 * 3 + 1); });
	refused("volume beyond the drive", "outside", mi, [=](Bytes &m) { w32(&m[M], 204800 - 194560 - 1); });
	refused("volume beyond the drive, high", "outside", mi, [=](Bytes &m) { m[M + 24] = 1; });
	refused("volume of 2^64 sectors", "outside", mi, [=](Bytes &m) { memset(&m[V + 16], 255, 8); });
	refused("size field", "size", mi, [](Bytes &m) { m[36] = 0; m[37] = 0; });

	// random damage under a right checksum: never a read beyond the end, and whatever is accepted stays within its drives
	srand(1);
	int taken = 0, rounds = 300000;
	for (int i = 0; i < rounds; i++) {
		Bytes m = i & 1 ? mi : st;
		for (int k = rand() % 4 + 1; k--;) m[36 + rand() % (m.size() - 36)] = (uint8_t)(rand() % 3 ? rand() : rand() % 9);
		w32(&m[36], (uint32_t)m.size());
		seal(m);
		if (run(m, &a)) continue;
		taken++;
		for (int v = 0; v < a.volumes; v++) for (uint64_t at : { (uint64_t)0, a.vol[v].bytes / 2, a.vol[v].bytes - 1 }) {
			const uint64_t left = place(&a.vol[v], at, &d, &w);
			CHECK(d < a.disks && left && w + left <= (SECTORS - 2) * 512, "damaged metadata leads outside the drive");
		}
	}
	CHECK(taken > 1000, "random damage was never accepted: tests nothing");
	printf("random damage: %d of %d accepted, all inside their drives\n", taken, rounds);
}

static int images(int argc, char **argv)
{
	FILE *want = fopen(argv[1], "rb");
	const int v = atoi(argv[2]);
	std::vector<FILE *> f;
	std::vector<Bytes> meta;
	std::vector<Array> arr;
	for (int i = 3; i < argc; i++) {
		std::string s(argv[i]);
		const size_t e = s.find('=');
		FILE *h = fopen(s.substr(0, e).c_str(), "rb");
		if (!h) { perror(argv[i]); return 2; }
		fseek(h, 0, SEEK_END);
		const uint64_t size = (uint64_t)ftell(h);
		Bytes m(512);
		uint32_t n = 0;
		fseek(h, (long)size - 1024, SEEK_SET);
		if (fread(m.data(), 1, 512, h) != 512 || !marked(m.data(), &n)) { printf("%s: no mark\n", argv[i]); return 1; }
		if (!n) { printf("%s: refused: impossible size\n", argv[i]); return 1; }
		m.resize(512 * (1 + restSectors(n)));
		fseek(h, (long)(size - 512 * (2 + restSectors(n))), SEEK_SET);
		if (restSectors(n) && fread(&m[512], 512, restSectors(n), h) != restSectors(n)) return 2;
		m.resize(n);
		Array a;
		const char *r = parse(m.data(), n, size / 512, s.substr(e + 1).c_str(), &a);
		if (r) { printf("%s: refused: %s\n", argv[i], r); return 1; }
		if (!meta.empty() && m != meta[0]) { printf("%s: refused: says something else than the first drive\n", argv[i]); return 1; }
		meta.push_back(m); arr.push_back(a); f.push_back(h);
	}
	const Array &a = arr[0];
	std::vector<FILE *> at(a.disks);
	for (size_t i = 0; i < f.size(); i++) at[arr[i].self] = f[i];
	for (FILE *h : at) if (!h) { puts("refused: a drive is missing"); return 1; }
	const Volume &o = a.vol[v];
	fseek(want, 0, SEEK_END);
	const uint64_t theirs = (uint64_t)ftell(want);
	fseek(want, 0, SEEK_SET);
	for (uint64_t p = 0; p < o.bytes;) {
		uint8_t d; uint64_t w, n = place(&o, p, &d, &w);
		if (n > 1 << 20) n = 1 << 20;
		Bytes x(n), y(n);
		fseek(at[d], (long)w, SEEK_SET);
		if (fread(x.data(), 1, n, at[d]) != n || fread(y.data(), 1, n, want) != n || x != y) { printf("%s: DIFFERS from Linux in the piece at %llu\n", o.name, (unsigned long long)p); return 1; }
		p += n;
	}
	printf("%s: level %d, %d drives, %llu bytes, all as Linux reads them%s\n", o.name, o.level, o.disks, (unsigned long long)o.bytes, theirs == o.bytes ? "" : " (Linux's volume has another size)");
	return theirs != o.bytes;
}

int main(int argc, char **argv)
{
	if (argc > 3) return images(argc, argv);
	builtin();
	printf("%d checks, %d wrong\n", checks, bad);
	return bad != 0;
}
