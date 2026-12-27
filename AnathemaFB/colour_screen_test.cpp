// host test of colour_screen.cpp: what is on the card while tables come and go, macOS draws, starts WindowServer anew, sleeps,
// changes the mode or lets go of the driver; without memory, and when xnu does not exchange. The kit ends the test at a hang.
#include "hosttest/colour/colour_kit.h"
#include "colour_screen.cpp"
#include <assert.h>

namespace kit { void (*sync)(); uint64_t now = 1, slow; int failAt, live, refuse; bool keep; unsigned lines; int task, bootArg = -1; void (*drawing)(); IOMemoryMap *fault; bool soon; void broke(const char *w) { printf("BROKE: %s\n", w); exit(1); } }
std::set<IOMemoryMap *> IOMemoryMap::all; int IOMemoryMap::made; IOMemoryMap *IOMemoryMap::last;
std::vector<Mem> IODeviceMemory::cards;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Screen {
	static const uint32_t W = 64, H = 16, S = 80 * 4;
	IOService *owner = new IOService; AnathemaFBColourScreen *c; Mem vram; IODeviceMemory *ap = nullptr; IOMemoryMap *ws = nullptr, *cursor = nullptr;
	IODeviceMemory *range(uint32_t h = H) { auto *d = new IODeviceMemory; d->_length = S * h; d->vram = vram; d->obj = std::make_shared<Obj>(Obj{vram, true, false, part ? 16u << 20 : S * h, d->pager}); IODeviceMemory::cards = { vram }; return d; }
	bool part = false;      // as Apple's boot driver: a part of a longer descriptor, 128 bytes longer than the picture; its video memory is the picture
	uint32_t rows = H;
	Screen(uint32_t h = H, bool part = false, bool shown = true) : c(AnathemaFBColourScreen::make(owner, "test")), vram(std::make_shared<std::vector<uint8_t>>(S * (part ? h : 4 * H))), part(part) { if (c && shown) map(h); }
	void map(uint32_t h = H) { mode(h); open(ws, 1); }
	// a new mode: the kernel maps the aperture anew, WindowServer keeps the mapping it has
	void mode(uint32_t h) { IODeviceMemory *old = ap; rows = h; auto *d = range(part ? h : 4 * H); if (part) d->_length += 128; ap = c->aperture(d, part ? S * h : S * 4 * H, W, h, S); if (old) old->release(); open(cursor, kernel_task); }
	// macOS: the cursor through the aperture, WindowServer through the whole video memory
	IODeviceMemory *video() { auto *d = range(part ? rows : H * 4); d->phase = phase; return c->vram(d); }
	addr64_t phase = 0;     // the picture does not lie at the start of the video memory
	void open(IOMemoryMap *&m, int task) { OSSafeReleaseNULL(m); kit::task = task; IOMemoryDescriptor *d = task ? video() : (ap->retain(), ap); kit::task = kernel_task; m = d->createMappingInTask(task, 0, 0); d->release(); if (m) m->touch(); }
	uint64_t pass()                  // the timer's next call: how long it took (0: no timer runs)
	{
		auto *t = c->timer; if (!t->at) return 0;
		if (kit::now < t->at) kit::now = t->at;
		const uint64_t b = kit::now; t->at = 0; t->fn(c, t); return kit::now - b;
	}
	void run(uint32_t ms) { const uint64_t end = kit::now + ms * 1000000ull; while (c->timer->at && c->timer->at <= end) { if (kit::now < c->timer->at) kit::now = c->timer->at; c->timer->at = 0; c->timer->fn(c, c->timer); } if (kit::now < end) kit::now = end; }
	void draw(IOMemoryMap *m, uint32_t x, uint32_t y, uint32_t v) { if (m) ((uint32_t *)(m->touch() + y * S))[x] = v; }
	IOMemoryDescriptor *left() { return c->aper->plain; }
	bool still() { return !c->timer->at; }
	uint32_t card(uint32_t x, uint32_t y) { return ((uint32_t *)(vram->data() + y * S))[x] & 0xffffff; }
	void table(bool invert) { uint16_t t[768]; for (int i = 0; i < 768; i++) t[i] = (uint16_t)(invert ? 65535 - i % 256 * 257 : i % 256 * 257); c->setTable(3, 256, 16, t); }
	~Screen() { if (c) c->stop(); OSSafeReleaseNULL(ws); OSSafeReleaseNULL(cursor); OSSafeReleaseNULL(ap); OSSafeReleaseNULL(c); owner->release(); }
};

static Screen *drawn; static int asked;
int main()
{
	{
		Screen s;
		s.draw(s.ws, 3, 3, 0x102030);
		CHECK(s.card(3, 3) == 0x102030);
		s.table(false); s.run(1000);
		CHECK(s.still() && !s.owner->shown);                             // nothing between macOS and the card, no timer
		for (int round = 0; round < 3; round++) {                              // on and off and on: old mappings still count
			s.draw(s.ws, 3, 3, 0x102030);
			s.table(true); s.run(1000);
			CHECK(s.owner->shown && s.card(3, 3) == 0xefdfcf);
			s.draw(s.ws, 4, 3, 0xffffff); s.draw(s.cursor, 5, 3, 0x0000ff); s.run(100);
			CHECK(s.card(4, 3) == 0 && s.card(5, 3) == 0xffff00);
			s.open(s.ws, 1); s.draw(s.ws, 6, 3, 0x00ff00); s.run(100);             // WindowServer starts anew meanwhile
			CHECK(s.card(6, 3) == 0xff00ff && s.card(3, 3) == 0xefdfcf);
			s.c->setAwake(false); s.draw(s.ws, 7, 3, 0x010101); s.run(500); CHECK(s.card(7, 3) != 0xfefefe);
			memset(s.vram->data(), 0x55, s.vram->size());                          // the card forgot its picture
			s.c->setAwake(true); s.run(100);
			CHECK(s.card(7, 3) == 0xfefefe && s.card(3, 3) == 0xefdfcf);
			s.table(false); s.run(100); CHECK(s.card(3, 3) == 0x102030);
			s.draw(s.ws, 8, 3, 0x123456); s.run(1000);
			CHECK(!s.owner->shown && s.still() && s.card(8, 3) == 0x123456 && s.card(4, 3) == 0xffffff);
			s.draw(s.ws, 9, 3, 0xabcdef); s.draw(s.cursor, 10, 3, 0xfedcba);
			CHECK(s.card(9, 3) == 0xabcdef && s.card(10, 3) == 0xfedcba);          // straight to the card again
			for (int x = 4; x < 11; x++) s.draw(s.ws, x, 3, 0);
		}
		s.table(true); s.run(1000); s.draw(s.ws, 1, 1, 0x112233);
		s.c->stop(); CHECK(s.card(1, 1) == 0x112233 && !s.owner->shown);       // stopped with the table on: right colours stay
		s.table(true);
	}
	CHECK(!kit::live);
	IOMemoryDescriptor *plain;
	{   // the driver lets go after a table was in use, macOS still draws: its mapping is faulted in again (the pages were taken away)
		Screen s; s.table(true); s.run(1000); s.table(false); s.run(1000);
		s.open(s.ws, 1); plain = s.left(); s.c->stop(); s.ap->release(); s.ap = nullptr;
		for (IOMemoryMap *m : IOMemoryMap::all) m->inTable = false;
		s.draw(s.ws, 1, 1, 0x112233); CHECK(s.card(1, 1) == 0x112233);
	}
	plain->release(); CHECK(!kit::live);                   // left behind on purpose, and nothing else
	{ Screen s(8); s.table(true); s.run(1000); s.mode(16); s.draw(s.ws, 2, 12, 0x010203); s.run(1000); CHECK(s.card(2, 12) == 0xfefdfc);
		s.mode(60); s.draw(s.ws, 3, 59, 0x010203); s.run(1000); CHECK(s.card(3, 59) == 0xfefdfc); s.mode(8); s.table(false); s.run(1000); s.draw(s.ws, 2, 5, 0x778899); s.run(1000); CHECK(s.card(2, 5) == 0x778899); }
	{   // the driver has other memory now: the old one goes back to what macOS mapped it for
		Screen s; s.table(true); s.run(1000); auto *d = s.range(2 * Screen::H); IODeviceMemory *n = s.c->aperture(d, Screen::S * 2 * Screen::H, Screen::W, Screen::H, Screen::S);
		CHECK(n != s.ap); s.draw(s.ws, 6, 6, 0x0a0b0c); CHECK(s.card(6, 6) == 0x0a0b0c); n->release();
	}
	{   // a card on which 4 rows take 50 ms: no call takes long, most of the time is free, and all of it arrives in the end
		Screen s(120, true); s.table(true); s.run(1000); CHECK(!s.still()); kit::slow = 50000000;
		uint64_t busy = 0, t0 = kit::now, most = 0;
		for (int i = 0; i < 60; i++) {
			s.draw(s.ws, 1, 2, 0x010203 + i); if (!i) for (int y = 3; y < 120; y++) s.draw(s.ws, 3, y, 0x010203);
			const uint64_t b = s.pass(); CHECK(b); if (b > most) most = b; busy += b;
		}
		CHECK(most < 500000000); CHECK(busy * 3 < kit::now - t0); CHECK(s.card(3, 119) == 0xfefdfc);
		s.table(false); for (int i = 0; i < 60 && !s.still(); i++) CHECK(s.pass() < 500000000);      // the way back too
		CHECK(s.still() && !s.owner->shown && s.card(3, 119) == 0x010203 && s.card(1, 2) == 0x010203 + 59);
		s.table(true); kit::slow = 0; s.run(1000); CHECK(!s.still()); kit::slow = 50000000;
		const uint64_t t1 = kit::now; s.c->stop(); OSSafeReleaseNULL(s.c); CHECK(kit::now - t1 < 1200000000); kit::slow = 0;    // and the end
	}
	{   // a card that has stopped answering when the table goes: no exchange until it answers again, one try a second
		Screen s(8); drawn = &s; s.table(true); s.run(1000); s.draw(s.ws, 2, 2, 0x102030); s.run(1000);
		kit::sync = [] { asked++; memset(drawn->vram->data(), 0xff, drawn->vram->size()); };
		s.table(false); asked = 0; s.run(5000); CHECK(asked && asked < 7 && s.owner->shown);
		kit::sync = nullptr; s.table(true); s.run(1000); CHECK(s.card(2, 2) == 0xefdfcf);
		s.table(false); s.run(3000); CHECK(s.still() && !s.owner->shown && s.card(2, 2) == 0x102030);
	}
	{ Screen s(8); s.mode(60); s.draw(s.ws, 3, 59, 0x010203); CHECK(s.card(3, 59) == 0x010203); s.table(true); s.run(1000); CHECK(s.card(3, 59) == 0xfefdfc); }     // a larger mode without a table
	for (int n = 1; n <= 3; n++) {      // no memory for the new size: macOS's picture without the table, not a black screen
		Screen s(8); s.table(true); s.run(1000); kit::failAt = n; kit::keep = false; s.mode(16); kit::failAt = 0; s.draw(s.ws, 2, 12, 0x010203); s.run(3000); CHECK(s.card(2, 12) == 0x010203 || s.card(2, 12) == 0xfefdfc);
	}
	CHECK(!kit::live);
	{ Screen s(Screen::H, true); s.draw(s.ws, 3, 3, 0x102030); s.table(true); s.run(1000); CHECK(s.owner->shown && s.card(3, 3) == 0xefdfcf); s.table(false); s.run(1000); CHECK(!s.owner->shown && s.card(3, 3) == 0x102030); }
	{   // drawn at the last moment before the memory is exchanged, both ways
		Screen s; drawn = &s;
		kit::drawing = [] { drawn->draw(drawn->ws, 1, 1, drawn->owner->shown ? 0x445566 : 0x102030); };
		s.table(true); s.run(1000); CHECK(s.card(1, 1) == 0xefdfcf);
		s.table(false); s.run(1000); CHECK(!s.owner->shown && s.card(1, 1) == 0x445566);
		kit::drawing = nullptr;
	}
	for (int who = 0; who < 4; who++) {   // a page fault of WindowServer, or of the kernel's cursor, that began just before the block and ends in the exchange (0, 1) or before it
		Screen s; drawn = &s; static IOMemoryMap *m; m = who & 1 ? s.cursor : s.ws; kit::soon = who > 1; s.draw(m, 1, 1, 0x102030);
		kit::drawing = [] { m->inTable = false; kit::fault = m; };
		s.table(true); s.run(1000); CHECK(s.owner->shown && !kit::fault); s.draw(m, 2, 1, 0x102030); s.run(100); CHECK(s.card(2, 1) == 0xefdfcf);
		s.table(false); s.run(1000); CHECK(!s.owner->shown && !kit::fault); s.draw(m, 3, 1, 0x445566); CHECK(s.card(3, 1) == 0x445566 && s.card(1, 1) == 0x102030);
		kit::drawing = nullptr;
	}
	{   // the kernel asks for the size of the video memory; a picture elsewhere in it: the range as it is
		Screen s; IODeviceMemory *d = s.video(); CHECK(d->_length == Screen::S * Screen::H * 4); d->release();
		kit::task = 1; d = s.video(); CHECK(d == s.ap); d->release();
		s.phase = 4096; d = s.video(); CHECK(d->_length == Screen::S * Screen::H * 4); d->release(); kit::task = kernel_task;
	}
	{
		Screen s(Screen::H, true); kit::task = 1; IODeviceMemory *d = s.video(); kit::task = kernel_task; CHECK(d == s.ap && d->_length == Screen::S * Screen::H); d->release();
	}
	kit::bootArg = 0; CHECK(!AnathemaFBColourScreen::make(nullptr, "test")); kit::bootArg = -1;     // ancolour=0
	// a table before there is a picture, a fade that never stands still, more WindowServers than are remembered
	{ Screen s(Screen::H, false, false); s.table(true); s.run(1000); s.map(); s.draw(s.ws, 1, 1, 0x0f0f0f); s.run(1000); CHECK(s.card(1, 1) == 0xf0f0f0); }     // a table before the screen is on
	{ Screen s(Screen::H, false, false); s.table(true); s.run(1000); s.c->setAwake(true); s.run(1000); s.c->stop(); s.c->stop(); }
	{ Screen s; s.c->stop(); s.table(true); s.run(1000); s.map(); s.draw(s.ws, 1, 1, 0x0f0f0f); s.run(1000); CHECK(s.card(1, 1) == 0xf0f0f0); }
	{ Screen s; for (int i = 0; i < 40; i++) { s.table(true); s.run(50); CHECK(!s.owner->shown); } }
	{ Screen s; for (int i = 0; i < 40; i++) { s.table(true); s.run(700); s.open(s.ws, 1); s.table(false); s.run(700); } }
	CHECK(!kit::live);
	// xnu does not exchange, silently (1) or with an error (2), when it goes on and when it goes off
	for (int how = 1; how <= 2; how++) for (int when = 0; when < 2; when++) {
		{
			Screen s;
			s.draw(s.ws, 1, 1, 0x102030);
			if (when) { s.table(true); s.run(1000); }
			kit::refuse = how; s.table(!when); s.run(3000);
			CHECK(s.card(1, 1) == 0x102030);
			s.draw(s.ws, 2, 1, 0x445566); s.run(100); CHECK(s.card(2, 1) == 0x445566);   // never twice through the table, nothing lost
			kit::refuse = 0; if (when) { s.run(1000); CHECK(!s.owner->shown); s.draw(s.ws, 2, 2, 0x778899); CHECK(s.card(2, 2) == 0x778899); }
		}
		CHECK(!kit::live);
	}
	// no memory, at every place, once and from there on
	int n = 1;
	for (bool hit = true; hit; n++) for (int k = 0; k < 2; k++) {
		{
			kit::failAt = n; kit::keep = k;
			Screen s;
			if (s.c) { s.draw(s.ws, 1, 1, 0x102030); s.table(true); s.run(2000); CHECK(!s.ws || s.card(1, 1) == 0x102030 || s.card(1, 1) == 0xefdfcf); s.table(false); s.run(2000); CHECK(!s.ws || s.card(1, 1) == 0x102030); }
			hit = kit::failAt <= 0; kit::failAt = 0; kit::keep = false;
		}
		CHECK(!kit::live);
	}
	static IOMemoryDescriptor *stay[2];
	for (int how = 1; how <= 2; how++) {   // xnu refuses the way back while the driver goes: the card's pager stays, nothing of another's is destroyed
		Screen s; s.table(true); s.run(1000); stay[how - 1] = s.left();
		kit::refuse = how; s.c->stop(); s.ap->release(); s.ap = nullptr; kit::refuse = 0;
		for (IOMemoryMap *m : IOMemoryMap::all) m->inTable = false;
		s.draw(s.ws, 1, 1, 0x112233);
	}
	CHECK(stay[0]->refs == 1 && stay[1]->refs == 1);
	printf("colour_screen: ok, %d places without memory\n", n - 2);
}
