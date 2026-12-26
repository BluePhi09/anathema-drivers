// cached_map.h on page tables made here: what it changes, and everything it must leave as it is
#include "cached_map.h"
#include <cstdio>
#include <functional>
#include <map>
#include <vector>
using namespace cachedmap;

static int bad;
#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); bad++; } } while (0)

static const uint64_t VA = 0x00007f12345fe000ull, PA = 0x0000008000200000ull, NEW = P | W | U | PCD | 1ull << 63;

struct Fake {
	std::map<uint64_t, uint64_t> mem;               // physical words
	uint64_t next = 0x10000, c3 = 0x1000 | 5, c4 = 0, patv = 0x0007010600070106ull;
	int off = 0, flushed = 0, touched = 0, paused = 0, cased = 0, stops = 0;
	std::function<void()> onTouch = [] {}, onPause = [] {}, beforeCas = [] {};
	std::function<void()> others;                   // what another processor does next, as soon as it can
	bool holds = true;                              // alone() really stops them
	bool readable = true;
	uint64_t cr3() { CHECK(off); return c3; }
	uint64_t cr4() { return c4; }
	uint64_t pat() { return patv; }
	uint64_t read(uint64_t a) { CHECK(off); return mem[a]; }
	bool cas(uint64_t a, uint64_t o, uint64_t n)
	{
		CHECK(off);
		cased++;
		beforeCas();
		if (!holds) run();
		if (mem[a] != o) return false;
		mem[a] = n;
		return true;
	}
	void invlpg(uint64_t) { flushed++; }
	void run() { if (others) { auto o = others; others = nullptr; o(); } }
	template <class F> void alone(const F &f) { CHECK(!off); off++; stops++; f(); off--; run(); }
	bool touch(uint64_t) { CHECK(!off); touched++; onTouch(); return readable; }
	void pause() { CHECK(!off); paused++; onPause(); }

	uint64_t at(uint64_t va, int down = 12)          // the entry's place at that level, tables made on the way
	{
		uint64_t t = c3 & FRAME;
		for (int s = 39; s > down; s -= 9) {
			uint64_t a = t + ((va >> s) & 511) * 8;
			if (!mem[a]) mem[a] = (next += 3 * 4096) | P | W | U;
			t = mem[a] & FRAME;
		}
		return t + ((va >> down) & 511) * 8;
	}
	void map(uint32_t n, uint64_t bits = NEW) { for (uint32_t i = 0; i < n; i++) mem[at(VA + i * 4096ull)] = (PA + i * 4096ull) | bits; }
	uint64_t &e(uint32_t i) { return mem[at(VA + i * 4096ull)]; }
};

int main()
{
	{	// all of it, over two table borders; the neighbours and every other bit stay
		Fake f;
		f.map(1200);
		f.e(1200) = (PA + 1200 * 4096ull) | NEW;
		f.e(5) |= 0x60;
		Result r = make(f, VA, PA, 1200);
		CHECK(!r.why && r.pages == 1200 && f.flushed == 1200 && !f.touched && !f.off);
		for (uint32_t i = 0; i < 1200; i++) CHECK(f.e(i) == (((PA + i * 4096ull) | (NEW & ~(uint64_t)PCD) | (i == 5 ? 0x60 : 0))));
		CHECK(f.e(1200) == ((PA + 1200 * 4096ull) | NEW));
		r = make(f, VA, PA, 1200);                      // again: nothing left to do
		CHECK(!r.why && r.pages == 1200 && f.cased == 1200);
	}
	{	// pages come with the read, one at a time
		Fake f;
		uint32_t have = 0;
		f.onTouch = [&] { f.e(have) = (PA + have * 4096ull) | NEW; have++; };
		Result r = make(f, VA, PA, 40);
		CHECK(!r.why && r.pages == 40 && f.touched == 40);
	}
	{	// can't be read (unmapped meanwhile); comes and goes for ever
		Fake f;
		f.map(10);
		f.e(4) = 0;
		f.readable = false;
		Result r = make(f, VA, PA, 10);
		CHECK(r.why && r.pages == 4 && f.touched == 1 && f.e(4) == 0 && (f.e(5) & PCD));
		f.readable = true;
		r = make(f, VA, PA, 10);
		CHECK(r.why && r.pages == 4 && f.touched < 200 && f.stops < 30);
	}
	// entries that aren't what xnu makes for this mapping: they and all behind them stay
	for (uint64_t odd : {(PA + 3 * 4096ull) | (NEW & ~(uint64_t)W), (PA + 3 * 4096ull) | (NEW & ~(uint64_t)U), (PA + 4 * 4096ull) | NEW,
	                     (PA + 3 * 4096ull) | NEW | PAT, (PA + 3 * 4096ull) | NEW | PWT, (PA + 3 * 4096ull) | (NEW & ~(uint64_t)PCD) | PAT}) {
		Fake f;
		f.map(8);
		f.e(3) = odd;
		Result r = make(f, VA, PA, 8);
		CHECK(r.why && r.pages == 3 && r.entry == odd && f.e(3) == odd && (f.e(4) & PCD));
	}
	for (int level : {30, 21}) {                    // a large page (bit 7 is PAT one level down)
		Fake f;
		uint64_t a = f.at(VA, level), v = (PA & ~((1ull << level) - 1)) | NEW | LARGE;
		f.mem[a] = v;
		Result r = make(f, VA, PA, 8);
		CHECK(r.why && !r.pages && f.mem[a] == v && !f.cased && !f.touched);
	}
	{	// five levels; another meaning of type 0; addresses inside a page
		Fake f;
		f.map(4);
		f.c4 = CR4_LA57;
		CHECK(make(f, VA, PA, 4).why);
		f.c4 = 0;
		f.patv = 0x0007010600070100ull;
		CHECK(make(f, VA, PA, 4).why);
		f.patv = 0x0007010600070106ull;
		CHECK(make(f, VA + 8, PA, 4).why && make(f, VA, PA + 8, 4).why);
		CHECK(!f.cased && (f.e(0) & PCD));
	}
	// The table freed under the walk: another processor enters a 2 MB page in its place, and the page the table was in
	// becomes somebody else's, with a word equal to the entry. With the others stopped that word stays; without
	// (interrupts off here only, as it was first) it is changed, which shows that this test can see it.
	for (bool holds : {true, false}) {
		Fake f;
		f.map(8);
		f.holds = holds;
		f.readable = false;
		uint64_t up = f.at(VA, 21), word = f.at(VA), big = 0x40000000ull | P | W | U | LARGE;
		f.others = [&] { f.mem[up] = big; f.mem[word] = PA | NEW; f.mem[word + 8] = (PA + 4096) | NEW; };
		Result r = make(f, VA, PA, 1024);
		CHECK(r.why && f.mem[up] == big);
		CHECK((f.mem[word] == (PA | NEW)) == holds);
		CHECK((f.mem[word + 8] == ((PA + 4096) | NEW)) == holds);
	}
	{	// pages brought in together: not one stop of all processors per page
		Fake f;
		f.onTouch = [&] { uint32_t i = f.touched - 1; f.e(i) = (PA + i * 4096ull) | NEW; };
		Result r = make(f, VA, PA, 500);
		CHECK(!r.why && r.pages == 500 && f.touched == 500 && f.stops == 4);   // two tables, each: nothing there, then all
	}
	{	// a program that lets only the next page be there at each look: not one stop of all processors per page for that
		Fake f;
		f.onTouch = [&] { f.e(f.cased) = (PA + f.cased * 4096ull) | NEW; };
		Result r = make(f, VA, PA, 4096);
		CHECK(r.why && r.pages > 8 && r.pages == (uint32_t)f.cased && f.stops < 120);
		Fake g;                                         // the same size without that program: all of it
		g.onTouch = [&] { uint32_t i = g.touched - 1; g.e(i) = (PA + i * 4096ull) | NEW; };
		r = make(g, VA, PA, 4096);
		CHECK(!r.why && r.pages == 4096 && g.stops < 20);
	}
	{	// the first page comes, the second can't be read: the first is still done
		Fake f;
		f.onTouch = [&] { if (f.touched == 1) f.e(0) = PA | NEW; else f.readable = false; };
		Result r = make(f, VA, PA, 2);
		CHECK(r.why && r.pages == 1 && f.e(0) == (PA | (NEW & ~(uint64_t)PCD)));
	}
	{	// unmapped between the look and the write: stays unmapped
		Fake f;
		f.map(8);
		f.readable = false;
		f.beforeCas = [&] { if (f.cased == 3) for (int i = 0; i < 8; i++) f.e(i) = 0; };
		Result r = make(f, VA, PA, 8);
		CHECK(r.why && r.pages == 2 && f.flushed == 2);
		for (int i = 0; i < 8; i++) CHECK(!f.e(i));
	}
	{	// somebody else's page there instead
		Fake f;
		f.map(8);
		f.beforeCas = [&] { if (f.cased == 3) f.e(2) = 0x5000 | NEW; };
		Result r = make(f, VA, PA, 8);
		CHECK(r.why && r.pages == 2 && f.e(2) == (0x5000 | NEW));
	}
	{	// the processor sets accessed and dirty in between: kept, and tried again
		Fake f;
		f.map(8);
		f.beforeCas = [&] { if (f.cased == 3) f.e(2) |= 0x60; };
		Result r = make(f, VA, PA, 8);
		CHECK(!r.why && r.pages == 8 && f.e(2) == ((PA + 2 * 4096ull) | (NEW & ~(uint64_t)PCD) | 0x60));
	}
	{	// locked by xnu: waited for with interrupts on; for ever: given up
		Fake f;
		f.map(8);
		f.e(2) |= LOCKED;
		f.onPause = [&] { if (f.paused == 5) f.e(2) &= ~(uint64_t)LOCKED; };
		Result r = make(f, VA, PA, 8);
		CHECK(!r.why && r.pages == 8 && f.paused == 5);
		f.map(8);
		f.e(2) |= LOCKED;
		r = make(f, VA, PA, 8);
		CHECK(r.why && r.pages == 2 && f.e(2) == ((PA + 2 * 4096ull) | NEW | LOCKED));
	}
	printf(bad ? "%d FAILED\n" : "cached_map ok\n", bad);
	return bad != 0;
}
