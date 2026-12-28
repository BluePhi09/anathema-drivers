// Making and ending memory objects and surfaces on VMware's 3D card, and waiting for the card. Every way out is an error code for the
// program: too big for this card, no room in its account, no kernel memory, refused by the card, card silent. No wait is without end.
// No kernel code: svga3d_objects_test.cpp runs the same on the build machine.
// SPDX-License-Identifier: MIT
#pragma once
#include "svga3d_check.h"

enum S3Result : uint32_t { S3_OK, S3_BAD, S3_TOO_BIG, S3_NO_ROOM, S3_NO_MEMORY, S3_REFUSED, S3_LOST };
struct S3Pages { void *p; uint64_t bytes; };
// Host:
//   bool charge(uint64_t bytes), void uncharge(uint64_t bytes)      the program's and everybody's account
//   bool pages(uint64_t bytes, S3Pages *), void unpages(S3Pages *)  wired, zeroed memory; may fail
//   uint32_t id(uint32_t kind), void unid(uint32_t kind, uint32_t)  the card's numbers; ~0: none left
//   bool put(uint32_t what, S3Obj *, const ansvga_surface_create *, S3Pages *, uint64_t *number)   queue one command; false: queue full
//   uint64_t done(), bool refused(uint64_t number), bool gone()     what the card says (never waits)
//   void nap()                                                      about a millisecond, no lock held
//   void strand(uint64_t bytes)                                     the card may still use it: never given back
enum S3What : uint32_t { S3_DEFINE_MOB, S3_DEFINE_SURFACE, S3_BIND_SURFACE, S3_DESTROY_SURFACE, S3_DESTROY_MOB };
// Without any news from the card: a long queue that moves is no silent card. Work may take long (the host builds shaders at the first draw, or is busy itself);
// VMware Workstation 26 on an Intel UHD 630 was seen busy with ONE buffer of WindowServer for 8 to 10 s and more (its renderer at 100 % of a processor), then it answered.
// for a sleep, an unload and the card's own switches nobody waits that long.
enum { S3_WAIT_MS = 60000, S3_END_MS = 2000, S3_NAP_MOST = 100 };

// The ms a nap counts, from a clock: on a busy PC a nap of 1 ms takes longer, and 10000 of them took 20 s. At least 1, so a clock that
// stands still can't make a wait endless; at most S3_NAP_MOST, so a machine that was stopped for a minute doesn't cost a good card its life.
static inline uint32_t s3Spent(uint64_t from, uint64_t to) { return to <= from ? 1 : to - from > S3_NAP_MOST ? (uint32_t)S3_NAP_MOST : (uint32_t)(to - from); }

// ms: without news from the card. Host's nap() says how many it took.
template <class Host> static inline S3Result s3Wait(Host &h, uint64_t number, uint32_t ms = S3_WAIT_MS)
{
	uint64_t was = 0;
	for (uint32_t still = 0;;) {
		if (h.gone()) return S3_LOST;
		// done first: another program's look may record the refusal between the two questions, and a refused number is passed, too
		const uint64_t now = h.done();
		if (h.refused(number)) return S3_REFUSED;
		if (now >= number) return S3_OK;
		if (now != was) { was = now; still = 0; }
		if (still >= ms) return S3_LOST;
		still += h.nap();
	}
}
template <class Host> static inline S3Result s3Send(Host &h, uint32_t what, S3Obj *o, const ansvga_surface_create *c, S3Pages *p)
{
	uint64_t number = 0, was = 0;
	for (uint32_t still = 0; !h.put(what, o, c, p, &number);) {
		const uint64_t now = h.done();
		if (now != was) { was = now; still = 0; }
		if (h.gone() || still >= S3_WAIT_MS) return S3_LOST;
		still += h.nap();
	}
	return s3Wait(h, number);
}

// Memory with its object on the card. On anything but S3_OK nothing is left, except what a silent card may still use (strand).
template <class Host> static inline S3Result s3MakeMob(Host &h, const S3Limits &lim, uint64_t bytes, S3Obj *o, S3Pages *p)
{
	if (!bytes) return S3_BAD;
	if (bytes > lim.surface) return S3_TOO_BIG;           // before rounding: a sum near 2^64 can't come round to a small one
	bytes = (bytes + 4095) & ~4095ull;
	if (!h.charge(bytes)) return S3_NO_ROOM;
	if (!h.pages(bytes, p)) { h.uncharge(bytes); return S3_NO_MEMORY; }
	S3Result r = S3_NO_ROOM;
	*o = {}; o->refs = 1; o->kind = S3_BO; o->bytes = bytes; o->id = h.id(S3_BO);
	if (o->id != ~0u) {
		r = s3Send(h, S3_DEFINE_MOB, o, nullptr, p);
		if (r == S3_OK) return r;
		if (r == S3_LOST) { h.strand(bytes); return r; }  // the number and the pages stay taken
		h.unid(S3_BO, o->id);
	}
	h.unpages(p); h.uncharge(bytes);
	return r;
}
// A surface on memory that is there. The caller takes the reference on bo when it gets S3_OK.
template <class Host> static inline S3Result s3MakeSurface(Host &h, const S3Limits &lim, const ansvga_surface_create &c, S3Obj *bo, S3Obj *o)
{
	S3Limits any = lim; any.surface = ~0ull;
	const uint64_t bytes = s3SurfaceBytes(c, any);
	if (!bytes) return S3_BAD;
	if (bytes > lim.surface) return S3_TOO_BIG;
	if (!bo || bo->kind != S3_BO || bytes > bo->bytes) return S3_BAD;
	*o = { 1, S3_SURFACE, h.id(S3_SURFACE), c.format, c.width, c.height, c.depth, c.mip_levels, c.array_size, bytes, 0, bo };
	if (o->id == ~0u) return S3_NO_ROOM;
	S3Result r = s3Send(h, S3_DEFINE_SURFACE, o, &c, nullptr);
	if (r == S3_OK) {
		r = s3Send(h, S3_BIND_SURFACE, o, &c, nullptr);
		if (r == S3_OK) return r;
		if (r == S3_REFUSED) {
			const S3Result e = s3Send(h, S3_DESTROY_SURFACE, o, nullptr, nullptr);
			if (e == S3_REFUSED) return r;               // nobody knows what the card has there: the number stays taken until the next start. Not lost: other programs work on
			if (e == S3_LOST) r = e;
		}
	}
	if (r != S3_LOST) h.unid(S3_SURFACE, o->id);
	return r;
}
