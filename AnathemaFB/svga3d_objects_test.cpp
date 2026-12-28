// Host test of svga3d_objects.h and of the limits: a card that reports little, refuses, is silent or gone; memory that runs out.
// SPDX-License-Identifier: MIT
#include "svga3d_objects.h"
#include <stdio.h>
#include <stdlib.h>
#include <set>
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } } while (0)
enum { NEVER = 1 << 30 };
struct Card {
	uint64_t room = 1ull << 40, charged = 0, stranded = 0, sent = 0, finished = 0, bad = 0;
	int failPages = 0, noIds = 0, refuseAt = NEVER, silentAt = NEVER, fullFor = 0, commands = 0, pagesNow = 0; bool dead = false; long naps = 0;
	std::set<uint32_t> ids, defined;
	bool charge(uint64_t b) { if (b > room - charged) return false; charged += b; return true; }
	void uncharge(uint64_t b) { CHECK(b <= charged, "given back twice"); charged -= b; }
	bool pages(uint64_t b, S3Pages *p) { if (failPages) return false; pagesNow++; *p = { nullptr, b }; return true; }
	void unpages(S3Pages *) { pagesNow--; }
	uint32_t id(uint32_t k) { if (noIds) return ~0u; uint32_t i = k * 1000; while (ids.count(i)) i++; ids.insert(i); return i; }
	void unid(uint32_t, uint32_t i) { CHECK(ids.erase(i) == 1, "number %u given back twice", i); CHECK(!defined.count(i), "number %u is still defined on the card", i); }
	bool put(uint32_t what, S3Obj *o, const ansvga_surface_create *, S3Pages *, uint64_t *n)
	{
		if (fullFor) { if (fullFor != NEVER) fullFor--; return false; }
		*n = ++sent;
		const int k = commands++;
		if (k >= silentAt) return true;
		finished = sent;
		if (k == refuseAt) { bad = sent; return true; }
		if (what == S3_DEFINE_MOB || what == S3_DEFINE_SURFACE) defined.insert(o->id);
		if (what == S3_DESTROY_MOB || what == S3_DESTROY_SURFACE) defined.erase(o->id);
		return true;
	}
	uint64_t done() { return finished; }
	bool refused(uint64_t n) { return n == bad; }
	bool gone() { return dead; }
	uint32_t nap() { if (++naps > 100000) { puts("FAIL : a wait without end"); exit(1); } return each; } uint32_t each = 1;
	void strand(uint64_t b) { stranded += b; }
	bool clean() { return !charged && !pagesNow && ids.empty() && defined.empty() && !stranded; }
};
// VMware Workstation 26.0.1 on a UHD 630 (3d/caps-real.txt), with the default graphics memory
struct Caps { uint32_t vb = 16, cb = 15, rt = 8, w = 16384, h = 16384, vol = 2048, three = 1, dx = 1, ctx = 256, surf = 32768;
	uint32_t operator()(uint32_t i) const { switch (i) { case SVGA3D_DEVCAP_3D: return three; case SVGA3D_DEVCAP_DXCONTEXT: return dx; case SVGA3D_DEVCAP_DX_MAX_VERTEXBUFFERS: return vb;
		case SVGA3D_DEVCAP_DX_MAX_CONSTANT_BUFFERS: return cb; case SVGA3D_DEVCAP_MAX_SIMULTANEOUS_RENDER_TARGETS: return rt; case SVGA3D_DEVCAP_MAX_TEXTURE_WIDTH: return w;
		case SVGA3D_DEVCAP_MAX_TEXTURE_HEIGHT: return h; case SVGA3D_DEVCAP_MAX_VOLUME_EXTENT: return vol; case SVGA3D_DEVCAP_MAX_CONTEXT_IDS: return ctx; case SVGA3D_DEVCAP_MAX_SURFACE_IDS: return surf; } return 0; } };
static const S3Report real = { 0x1efff, 1u << 30, 262144, 262144 };
static ansvga_surface_create buf(uint32_t bytes) { ansvga_surface_create c{}; c.format = SVGA3D_BUFFER; c.width = bytes; c.height = c.depth = c.mip_levels = c.array_size = 1; return c; }

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 4096);
	const uint32_t MB = 1u << 20;
	S3Limits l;
	{	// 1. limits come from the report
		CHECK(s3Limits(real, Caps(), &l) && l.vb == 16 && l.cb == 15 && l.rt == 8 && l.tex == 16384 && l.volume == 2048 && l.contexts == 256 && l.surfaces == 32768, "vb %u cb %u", l.vb, l.cb);
		CHECK(s3SurfaceBytes(buf(64 * MB), l) == 64 * MB, "64 MB works on the real card");
		CHECK(!s3SurfaceBytes(buf(128 * MB), l), "128 MB does not");
		S3Report g = real; g.memoryKB = 1048576; s3Limits(g, Caps(), &l);
		CHECK(s3SurfaceBytes(buf(256 * MB), l) && !s3SurfaceBytes(buf(512 * MB), l), "with 1 GB of graphics memory");
		g.mobMax = 32 * MB; s3Limits(g, Caps(), &l); CHECK(l.surface == 32 * MB, "the largest memory object");
		g = real; g.memoryKB = 0; CHECK(s3Limits(g, Caps(), &l) && l.memory == 256ull * MB, "register 51 where 76 is empty");
		Caps c; c.vb = 5; c.cb = 3; c.rt = 2; c.w = 4096; c.vol = 64; s3Limits(real, c, &l);
		CHECK(l.vb == 5 && l.cb == 3 && l.rt == 2 && l.tex == 4096 && l.volume == 64, "a smaller card");
		c = Caps(); c.vb = 1000; c.cb = 1000; c.rt = 1000; c.w = c.h = 1u << 30; s3Limits(real, c, &l);
		CHECK(l.vb == 32 && l.cb == 16 && l.rt == 8 && l.tex == 16384, "a report over our arrays is cut");
		for (uint32_t v : { 0u, ~0u }) {
			c = Caps(); c.vb = v; CHECK(!s3Limits(real, c, &l), "vertex buffers %x", v);
			c = Caps(); c.three = v; CHECK(!s3Limits(real, c, &l), "3d %x", v);
			c = Caps(); c.dx = v; CHECK(!s3Limits(real, c, &l), "dx %x", v);
			g = real; g.mobMax = v; CHECK(!s3Limits(g, Caps(), &l), "register 57 %x", v);
			g = real; g.memoryKB = g.suggestedKB = v; CHECK(!s3Limits(g, Caps(), &l), "graphics memory %x", v);
		}
		g = real; g.caps2 = ~0u; CHECK(!s3Limits(g, Caps(), &l), "a card that is gone");
	}
	s3Limits(real, Caps(), &l);
	S3Obj bo, s; S3Pages p;
	{	// 2. everything that can be refused comes back as its own error and leaves nothing
		Card k; CHECK(s3MakeMob(k, l, 0, &bo, &p) == S3_BAD && k.clean(), "nothing");
		CHECK(s3MakeMob(k, l, 128 * MB, &bo, &p) == S3_TOO_BIG && s3MakeMob(k, l, ~0ull, &bo, &p) == S3_TOO_BIG && k.clean() && !k.sent, "too big reaches nobody");
		k.room = 4096; CHECK(s3MakeMob(k, l, 4097, &bo, &p) == S3_NO_ROOM && k.clean(), "account");
		k = Card(); k.failPages = 1; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_NO_MEMORY && k.clean(), "kernel memory");
		k = Card(); k.noIds = 1; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_NO_ROOM && k.clean(), "numbers");
		k = Card(); k.refuseAt = 0; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_REFUSED && k.clean(), "the card refuses");
		k = Card(); k.fullFor = 3; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_OK && k.naps == 3, "a full queue is waited for");
	}
	{	// 3. a silent, full or gone card: an error in bounded time, and what it may still use is not given to others
		Card k; k.silentAt = 0; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_LOST && k.naps == S3_WAIT_MS, "%ld naps", k.naps);
		CHECK(k.charged == 4096 && k.pagesNow == 1 && k.ids.size() == 1 && k.stranded == 4096, "taken back from a card that may use it");
		k = Card(); k.fullFor = NEVER; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_LOST && k.naps == S3_WAIT_MS, "%ld naps", k.naps);
		struct Busy : Card { uint32_t nap() { naps++; if (!(naps % 1500) && finished < 100) finished = ++sent; if (finished == 100) fullFor = 0; return 1; } } y;      // full for long, but the card works
		y.fullFor = NEVER; CHECK(s3MakeMob(y, l, 4096, &bo, &p) == S3_OK && y.naps == 100 * 1500, "a full queue that moves: %ld naps", y.naps);
		k = Card(); k.dead = true; CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_LOST && !k.naps, "gone: no waiting");
	}
	{	// 3b. BIND refused and the end, too: that's no silent card, and the number stays taken
		struct Twice : Card { bool refused(uint64_t n) { return n == 3 || n == 4; } } t; S3Obj bo, s; S3Pages p;
		s3MakeMob(t, l, MB, &bo, &p); CHECK(s3MakeSurface(t, l, buf(MB), &bo, &s) == S3_REFUSED && t.ids.size() == 2 && t.sent == 4, "end refused: %zu numbers, %llu sent", t.ids.size(), (unsigned long long)t.sent);
	}
	for (int at = 0; at < 2; at++) {	// 4. surfaces: each step refused, each step silent
		Card k; CHECK(s3MakeMob(k, l, MB, &bo, &p) == S3_OK, "memory");
		k.refuseAt = 1 + at; CHECK(s3MakeSurface(k, l, buf(MB), &bo, &s) == S3_REFUSED && k.ids.size() == 1 && k.defined.size() == 1, "step %d refused", at);
		k.refuseAt = NEVER; CHECK(s3MakeSurface(k, l, buf(MB), &bo, &s) == S3_OK && s.bo == &bo && s.bytes == MB, "after a refusal it works");
		k = Card(); s3MakeMob(k, l, MB, &bo, &p); k.silentAt = 1 + at; CHECK(s3MakeSurface(k, l, buf(MB), &bo, &s) == S3_LOST && k.naps == S3_WAIT_MS && k.ids.size() == 2, "step %d silent", at);
		k = Card(); s3MakeMob(k, l, MB, &bo, &p); k.refuseAt = 2; k.silentAt = 3; if (at) CHECK(s3MakeSurface(k, l, buf(MB), &bo, &s) == S3_LOST && k.ids.size() == 2, "refused, then silent");
	}
	{
		Card k; s3MakeMob(k, l, MB, &bo, &p);
		CHECK(s3MakeSurface(k, l, buf(MB + 1), &bo, &s) == S3_BAD, "larger than its memory"); CHECK(s3MakeSurface(k, l, buf(128 * MB), &bo, &s) == S3_TOO_BIG, "too big");
		CHECK(s3MakeSurface(k, l, buf(0), &bo, &s) == S3_BAD, "empty"); CHECK(s3MakeSurface(k, l, buf(4), nullptr, &s) == S3_BAD, "no memory object");
		k.noIds = 1; CHECK(s3MakeSurface(k, l, buf(4), &bo, &s) == S3_NO_ROOM && k.ids.size() == 1, "numbers");
	}
	{	// a long queue that moves is waited for however long it takes; one that stops in the middle isn't
		struct Between { bool bad = false; bool gone() { return false; } bool refused(uint64_t) { return bad; } uint64_t done() { bad = true; return 5; } uint32_t nap() { return 1; } } between; // another program's look records the refusal right before ours
		CHECK(s3Wait(between, 5) == S3_REFUSED, "a refusal seen by another program's look counts as done");
		struct Slow { uint64_t at = 0, stop; long naps = 0; bool gone() { return false; } bool refused(uint64_t) { return false; } uint64_t done() { return at; } uint32_t nap() { if (++naps % 1500 == 0 && at < stop) at++; return 1; } };
		Slow a{0, 32}, b{0, 5};
		CHECK(s3Wait(a, 32) == S3_OK && a.naps == 32 * 1500, "%ld naps", a.naps);
		CHECK(s3Wait(b, 32) == S3_LOST && b.naps == 5 * 1500 + S3_WAIT_MS, "%ld naps", b.naps);
	}
	{	// 10 s by the clock, however long a nap takes on a busy PC; a clock that stands still or leaps ends nothing too late or too early
		for (uint32_t each : { 1u, 2u, 7u, 100u }) for (int full = 0; full < 2; full++) {
			Card k; k.each = each; if (full) k.fullFor = NEVER; else k.silentAt = 0;
			CHECK(s3MakeMob(k, l, 4096, &bo, &p) == S3_LOST && k.naps == (S3_WAIT_MS + each - 1) / each, "naps of %u ms: %ld", each, k.naps);
		}
		CHECK(s3Spent(5, 5) == 1 && s3Spent(9, 5) == 1 && s3Spent(5, 7) == 2 && s3Spent(5, 105) == 100 && s3Spent(5, 60005) == 100 && s3Spent(0, ~0ull) == 100, "what a nap counts");
	}
	printf(fails ? "%d FAILED\n" : "svga3d_objects: all good\n", fails);
	return fails != 0;
}
