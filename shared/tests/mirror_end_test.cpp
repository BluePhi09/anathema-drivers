// shared/mirror_end.h: the orders of calls seen in macOS 27.3 (26C62), and the ones that must not ask for anything
#include "../mirror_end.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("mirror_end: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static const uint64_t S = 1000000000ull;

// what the card's outputs find when each looks once: the output that asks, or -1
static int look(MirrorEnd &m, uint64_t now)
{
	int r = -1;
	for (uint32_t o = 0; o < 3; o++)
		if (m.due(o, now)) { CHECK(r == -1); r = (int)o; }
	return r;
}

int main()
{
	{	// on: output 1 gets the main's size, then both are told of the set. off: output 1 gets its own size back
		MirrorEnd m = {};
		m.newMode(1, 10 * S);
		m.inMirror(0);
		m.inMirror(1);
		CHECK(look(m, 60 * S) == -1);
		m.newMode(1, 100 * S);
		CHECK(look(m, 100 * S + S / 2) == -1);         // too early: macOS would undo the change
		CHECK(look(m, 99 * S) == -1);
		CHECK(look(m, 101 * S) == 0);
		CHECK(look(m, 200 * S) == -1);                 // once
		m.newMode(1, 300 * S);                       // not mirrored any more: another resolution is nobody's business
		CHECK(look(m, 400 * S) == -1);
	}
	{	// the main display is output 1
		MirrorEnd m = {};
		m.inMirror(1);
		m.inMirror(0);
		m.newMode(0, S);
		CHECK(look(m, 3 * S) == 1);
	}
	{	// more mode sets: a second after the last one
		MirrorEnd m = {};
		m.inMirror(0);
		m.inMirror(1);
		m.inMirror(2);
		m.newMode(1, 10 * S);
		m.newMode(2, 10 * S + S * 9 / 10);
		CHECK(look(m, 11 * S + S / 2) == -1);
		CHECK(look(m, 12 * S) == 0);
	}
	{	// both got another size: both were drawn in full
		MirrorEnd m = {};
		m.inMirror(0);
		m.inMirror(1);
		m.newMode(0, S);
		m.newMode(1, S);
		CHECK(look(m, 5 * S) == -1);
		CHECK(look(m, 9 * S) == -1);
	}
	{	// off and on again within the second: nothing to ask for, and the end after that still counts
		MirrorEnd m = {};
		m.inMirror(0);
		m.inMirror(1);
		m.newMode(1, 10 * S);
		m.newMode(1, 10 * S + 1);
		m.inMirror(0);
		m.inMirror(1);
		CHECK(look(m, 20 * S) == -1);
		m.newMode(1, 30 * S);
		CHECK(look(m, 31 * S) == 0);
	}
	{	// an output number no card has
		MirrorEnd m = {};
		m.inMirror(16);
		m.newMode(16, S);
		CHECK(!m.state && look(m, 5 * S) == -1);
	}
	printf("mirror_end: ok\n");
}
