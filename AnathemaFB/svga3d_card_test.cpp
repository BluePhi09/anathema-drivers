// Host test of svga3d_card.h against a strict card played here from INTERFACE.md: it walks page lists, knows which page is whose, and
// stops at everything a card would refuse. Memory given back while the card may still use it is a fault of the test.
// SPDX-License-Identifier: MIT
#include "svga3d_card.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>
typedef std::vector<uint32_t> V;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } } while (0)
static void bad(const char *f, ...) { va_list a; va_start(a, f); if (fails++ < 20) { printf("FAIL card: "); vprintf(f, a); puts(""); } va_end(a); }

struct Fake {
	// ---- memory: every page has a made-up address of its own, so a list that is wrong can't work by chance
	struct Block { uint8_t *p; uint64_t bytes, pa; bool together; };
	std::map<uint64_t, Block> at;                        // by address of the first page
	std::map<uint64_t, uint8_t *> page;                  // page number -> memory
	uint64_t nextPa = 0x100000000ull;                    // over 4 GB
	bool kept = false; ~Fake() { for (auto &b : all) { if (!kept) bad("memory left"); free(b->p); delete b; } }
	std::set<Block *> all;
	long blocks = 0, heap = 0, memLeft = -1, allocLeft = -1;
	bool mem(uint64_t bytes, bool together, S3Mem *m)
	{
		*m = {};
		if (!memLeft) return false;
		if (memLeft > 0) memLeft--;
		CHECK(bytes && !(bytes & 4095), "%llu bytes", (unsigned long long)bytes);
		uint8_t *p = (uint8_t *)aligned_alloc(4096, bytes);
		memset(p, 0, bytes);
		Block *b = new Block{ p, bytes, nextPa, together };
		nextPa += bytes * 2 + 4096;
		for (uint64_t o = 0; o < bytes; o += 4096) page[pa(b, o) >> 12] = p + o;
		blocks++; all.insert(b);
		*m = { b, p, bytes };
		return true;
	}
	static uint64_t pa(const Block *b, uint64_t o) { return b->together ? b->pa + o : b->pa + (o & ~4095ull) * 2 + (o & 4095); }
	uint64_t pa(const S3Mem &m, uint64_t o) { return pa((Block *)m.h, o); }
	void unmem(S3Mem *m)
	{
		if (!m->h) return;
		Block *b = (Block *)m->h;
		for (uint64_t o = 0; o < b->bytes; o += 4096) {
			const uint64_t n = pa(b, o) >> 12;
			if (uses(n)) bad("page %llx given back, the card still has it", (unsigned long long)n);
			page.erase(n);
		}
		free(b->p); all.erase(b); delete b; blocks--;
		*m = {};
	}
	void *alloc(uint64_t n) { if (!allocLeft) return nullptr; if (allocLeft > 0) allocLeft--; heap += (long)n; return calloc(1, n); }
	void release(void *p, uint64_t n) { heap -= (long)n; free(p); }
	int unmaps = 0;
	void unmap(void *) { unmaps++; }
	int locked = 0, big = 0;
	void lock() { CHECK(!locked, "lock taken twice"); locked = 1; }
	void unlock() { CHECK(locked, "not locked"); locked = 0; }
	bool tryLock() { if (locked) return false; locked = 1; return true; }
	void bigLock() { CHECK(!big && !locked, "order of the locks"); big = 1; }
	void bigUnlock() { big = 0; }
	uint64_t clock = 100;
	uint64_t seconds() { return clock; }
	uint64_t now = 5000, each = 1;               // ms, and what a nap takes
	uint64_t ms() { return now; }
	void barrier() {}
	int lines = 0; bool loud = false;
	void say(const char *f, ...) { lines++; if (loud) { va_list a; va_start(a, f); vprintf(f, a); puts(""); va_end(a); } }
	void news(const char *f, ...) { lines++; if (loud) { va_list a; va_start(a, f); vprintf(f, a); puts(""); va_end(a); } }

	// ---- the card
	uint32_t vb = 16, caps = 0xfdffc3e2;
	uint32_t cap(uint32_t i) { switch (i) { case SVGA3D_DEVCAP_3D: case SVGA3D_DEVCAP_DXCONTEXT: case SVGA3D_DEVCAP_SM41: case SVGA3D_DEVCAP_SM5: return 1; case SVGA3D_DEVCAP_DX_MAX_VERTEXBUFFERS: return vb;
		case SVGA3D_DEVCAP_DX_MAX_CONSTANT_BUFFERS: return 15; case SVGA3D_DEVCAP_MAX_SIMULTANEOUS_RENDER_TARGETS: return 8; case SVGA3D_DEVCAP_MAX_TEXTURE_WIDTH: return 16384;
		case SVGA3D_DEVCAP_MAX_TEXTURE_HEIGHT: return 16384; case SVGA3D_DEVCAP_MAX_VOLUME_EXTENT: return 2048; case SVGA3D_DEVCAP_MAX_CONTEXT_IDS: return 256; case SVGA3D_DEVCAP_MAX_SURFACE_IDS: return 32768; } return 0; }
	uint32_t rd(uint32_t r) { switch (r) { case SVGA_REG_CAPABILITIES: return caps; case SVGA_REG_CAP2: return 0x1efff; case SVGA_REG_MOB_MAX_SIZE: return 1u << 30; case SVGA_REG_GBOBJECT_MEM_SIZE_KB: return 262144; } return 0; }
	void wr(uint32_t, uint32_t) {}
	struct Mob { std::vector<uint64_t> pages; uint64_t bytes; };
	struct Ctx { bool bound = false; uint32_t mob = ~0u; std::map<uint32_t, uint32_t> table; };       // table: type -> memory object
	std::map<uint32_t, Mob> mob;
	Mob table[6];
	std::map<uint32_t, uint32_t> surface;                // -> memory object, ~0 none
	std::map<uint32_t, Ctx> ctx;
	std::vector<uint64_t> q;                             // headers' addresses, work
	bool started = false, stopped = false;               // stopped: at a refused command
	uint32_t word = 0;                                   // the fence in the ring
	long commands = 0, work = 0, naps = 0, resets = 0, draws = 0;
	// faults
	bool silent = false, noFence = false, deadDevice = false, noReset = false, gone = false;
	std::function<bool(uint32_t cmd)> refuse;            // true: refuse this one
	std::function<bool(uint32_t cmd)> skip;              // true: the card can't fetch this buffer: it says nothing and takes the next one
	bool outside = false;                                // reset() came from outside, the kext hasn't been told
	void resetOutside() { reset(); resets--; outside = true; }
	int slow = 0;                                        // buffers per nap, 0: all at once
	std::mt19937 rnd{1};
	bool uses(uint64_t n)
	{
		auto in = [n](const Mob &m) { for (uint64_t p : m.pages) if (p == n) return true; return false; };
		for (auto &t : table) if (in(t)) return true;
		for (auto &m : mob) if (in(m.second)) return true;
		for (uint64_t h : q) {
			if (h >> 12 == n) return true;
			SVGACBHeader *c = (SVGACBHeader *)host(h);
			if (n >= c->ptr.pa >> 12 && n <= (c->ptr.pa + c->length - 1) >> 12) return true;
		}
		return false;
	}
	uint8_t *host(uint64_t pa) { auto i = page.find(pa >> 12); if (i == page.end()) { bad("the card reads %llx: no memory", (unsigned long long)pa); static uint8_t none[8192]; return none; } return i->second + (pa & 4095); }
	uint32_t fence() { return gone ? ~0u : word; }
	bool reset()
	{
		resets++;
		if (noReset) return false;
		q.clear(); mob.clear(); surface.clear(); ctx.clear(); for (auto &t : table) t = {};
		started = stopped = false; silent = false; word = 0;
		return true;
	}
	void command(uint64_t a)
	{
		if (gone) return;
		const uint32_t c = a & 0x3f; a &= ~0x3full;
		SVGACBHeader *h = (SVGACBHeader *)host(a);
		CHECK((uint32_t)h->status == 0 && !h->offset && !h->mustBeZero[0] && !h->mustBeZero[5], "header");
		if (c == SVGA_CB_CONTEXT_DEVICE) {
			if (deadDevice || silent) return;
			const uint32_t *w = (uint32_t *)host(h->ptr.pa);
			if (w[0] == SVGA_DC_CMD_START_STOP_CONTEXT) {
				CHECK(h->length == 12 && w[2] == 0 && w[1] < 2, "start");
				if (!w[1]) CHECK(q.empty(), "stopped with work under way");
				started = w[1]; stopped = false;
			} else if (w[0] == SVGA_DC_CMD_PREEMPT) {
				CHECK(h->length == 12 && w[1] == 0, "preempt");
				for (uint64_t b : q) ((SVGACBHeader *)host(b))->status = SVGA_CB_STATUS_PREEMPTED;
				q.clear();
			} else bad("device command %u", w[0]);
			h->status = SVGA_CB_STATUS_COMPLETED;
			return;
		}
		if (outside && c == 0 && !started) { h->status = SVGA_CB_STATUS_SUBMISSION_ERROR; return; }
		CHECK(c == 0 && started, "work for a queue that isn't started");
		CHECK(q.size() < 32, "more than 32 buffers in the queue");
		CHECK(h->length && h->length <= 512 << 10 && !(h->length & 3), "length %u", h->length);
		// VMware Workstation 26.0.1 answers CB_HEADER_ERROR to a context number without the flag, 0xffffffff included
		if (!(h->flags & SVGA_CB_FLAG_DX_CONTEXT) && h->dxContext) { bad("context %u without the flag", h->dxContext); h->status = SVGA_CB_STATUS_CB_HEADER_ERROR; return; }
		CHECK(!(h->flags & SVGA_CB_FLAG_DX_CONTEXT) || h->dxContext != ~0u, "flag without a context");
		for (uint32_t o = 0; o < h->length; o += 4096) host(h->ptr.pa + o);
		q.push_back(a);
		if (!slow) run(100);
	}
	void run(int n)
	{
		while (n-- && !q.empty() && !silent && !stopped && started && !gone) {
			SVGACBHeader *h = (SVGACBHeader *)host(q[0]);
			V w(h->length / 4);
			for (uint32_t i = 0; i < w.size(); i++) memcpy(&w[i], host(h->ptr.pa + i * 4), 4);
			uint32_t i = 0;
			bool ok = true;
			bool never = false;
			for (uint32_t j = 0; skip && !never && j + 2 < w.size(); j += 2 + w[j + 1] / 4) never = skip(w[j]);
			if (never) { q.erase(q.begin()); continue; }
			while (i < w.size()) {
				if (w[i] == SVGA_CMD_FENCE && i + 2 == w.size()) { if (!noFence) word = w[i + 1]; i += 2; continue; }
				if (i + 2 > w.size() || i + 2 + w[i + 1] / 4 > w.size()) { ok = false; bad("a command runs over the end"); break; }
				if (!one(h->flags & SVGA_CB_FLAG_DX_CONTEXT ? h->dxContext : ~0u, w[i], &w[i + 2], w[i + 1])) { ok = false; break; }
				i += 2 + w[i + 1] / 4;
			}
			q.erase(q.begin());
			if (ok) h->status = SVGA_CB_STATUS_COMPLETED;
			else { h->errorOffset = i * 4; h->status = SVGA_CB_STATUS_COMMAND_ERROR; stopped = true; }
		}
	}
	bool walk(uint64_t base, uint32_t depth, uint64_t bytes, Mob *m)
	{
		const uint64_t n = (bytes + 4095) >> 12;
		m->bytes = bytes; m->pages.clear();
		if (depth == SVGA3D_MOBFMT_PT64_0) { if (n != 1) return false; m->pages.push_back(base); return page.count(base); }
		std::vector<uint64_t> leaf;
		if (depth == SVGA3D_MOBFMT_PT64_1) leaf.push_back(base);
		else if (depth == SVGA3D_MOBFMT_PT64_2) for (uint64_t i = 0; i < (n + 511) / 512; i++) leaf.push_back(((uint64_t *)host(base << 12))[i]);
		else return false;
		for (uint64_t i = 0; i < n; i++) { if (i / 512 >= leaf.size()) return false; const uint64_t p = ((uint64_t *)host(leaf[i / 512] << 12))[i % 512]; if (!page.count(p)) return false; m->pages.push_back(p); }
		for (uint64_t l : leaf) m->pages.push_back(l);
		if (depth == SVGA3D_MOBFMT_PT64_2) m->pages.push_back(base);
		return true;
	}
	bool no(uint32_t cmd, const char *why) { if (!expected) bad("command %u: %s", cmd, why); return false; }
	bool expected = false;
	#define IS(T) if (len < sizeof(T)) return no(cmd, "length"); T c; memcpy(&c, w, sizeof c)
	bool one(uint32_t cid, uint32_t cmd, const uint32_t *w, uint32_t len)
	{
		commands++;
		if (refuse && refuse(cmd)) { expected |= cmd == SVGA_3D_CMD_DESTROY_GB_SURFACE || cmd == SVGA_3D_CMD_DX_DESTROY_CONTEXT; return false; }      // then what it held can't go either
		switch (cmd) {
		case SVGA_3D_CMD_SET_OTABLE_BASE64: { IS(SVGA3dCmdSetOTableBase64);
			CHECK(c.type != SVGA_OTABLE_SCREENTARGET, "a table of screen targets takes the plain picture off the screen");
			if (c.type > 5) return no(cmd, "type");
			if (!c.sizeInBytes) { table[c.type] = {}; if (c.type == SVGA_OTABLE_MOB) mob.clear(); if (c.type == SVGA_OTABLE_SURFACE) surface.clear(); return true; }
			return walk(c.baseAddress, c.ptDepth, c.sizeInBytes, &table[c.type]) || no(cmd, "pages"); }
		case SVGA_3D_CMD_DEFINE_GB_MOB64: { IS(SVGA3dCmdDefineGBMob64);
			if (mob.count(c.mobid) || (uint64_t)c.mobid * 16 >= table[SVGA_OTABLE_MOB].bytes) return no(cmd, "number");
			Mob m; if (!walk(c.base, c.ptDepth, c.sizeInBytes, &m)) return no(cmd, "pages");
			mob[c.mobid] = m; return true; }
		case SVGA_3D_CMD_DESTROY_GB_MOB: { IS(SVGA3dCmdDestroyGBMob);
			for (auto &s : surface) if (s.second == c.mobid) return no(cmd, "a surface still has it");
			for (auto &x : ctx) { if (x.second.mob == c.mobid) return no(cmd, "a context still has it"); for (auto &t : x.second.table) if (t.second == c.mobid) return no(cmd, "a table of a context"); }
			return mob.erase(c.mobid) || no(cmd, "number"); }
		case SVGA_3D_CMD_DEFINE_GB_SURFACE_V4: { IS(SVGA3dCmdDefineGBSurface_v4); if (!c.arraySize) { bad("a surface without a layer: VMware refuses it"); return false; }
			if (surface.count(c.sid) || (uint64_t)c.sid * 64 >= table[SVGA_OTABLE_SURFACE].bytes) return no(cmd, "number");
			surface[c.sid] = ~0u; return true; }
		case SVGA_3D_CMD_BIND_GB_SURFACE: { IS(SVGA3dCmdBindGBSurface); if (!surface.count(c.sid) || !mob.count(c.mobid)) return no(cmd, "number"); surface[c.sid] = c.mobid; return true; }
		case SVGA_3D_CMD_DESTROY_GB_SURFACE: { IS(SVGA3dCmdDestroyGBSurface); return surface.erase(c.sid) || no(cmd, "number"); }
		case SVGA_3D_CMD_DX_DEFINE_CONTEXT: { IS(SVGA3dCmdDXDefineContext); if (ctx.count(c.cid) || (uint64_t)c.cid * 8 >= table[5].bytes) return no(cmd, "number"); ctx[c.cid]; return true; }
		case SVGA_3D_CMD_DX_BIND_CONTEXT: { IS(SVGA3dCmdDXBindContext); if (!ctx.count(c.cid) || !mob.count(c.mobid) || mob[c.mobid].bytes < 8192) return no(cmd, "number"); ctx[c.cid].bound = true; ctx[c.cid].mob = c.mobid; return true; }
		case SVGA_3D_CMD_DX_DESTROY_CONTEXT: { IS(SVGA3dCmdDXDestroyContext); return ctx.erase(c.cid) || no(cmd, "number"); }
		case SVGA_3D_CMD_DX_SET_COTABLE: { IS(SVGA3dCmdDXSetCOTable);
			if (!ctx.count(c.cid) || !mob.count(c.mobid) || c.type > 11 || c.validSizeInBytes > mob[c.mobid].bytes) return no(cmd, "number");
			if (ctx[c.cid].table.count(c.type) && c.validSizeInBytes != mob[ctx[c.cid].table[c.type]].bytes) return no(cmd, "a table loses its entries");
			if (c.validSizeInBytes && *(uint32_t *)page[mob[c.mobid].pages[0]] != 0x600d) return no(cmd, "the old entries aren't in it");
			ctx[c.cid].table[c.type] = c.mobid; return true; }
		case SVGA_3D_CMD_DX_READBACK_COTABLE: { IS(SVGA3dCmdDXReadbackCOTable); if (!ctx.count(c.cid) || !ctx[c.cid].table.count(c.type)) return no(cmd, "number");
			*(uint32_t *)page[mob[ctx[c.cid].table[c.type]].pages[0]] = 0x600d; return true; }
		}
		// a program's
		work++;
		if (cmd == SVGA_3D_CMD_UPDATE_GB_SURFACE || cmd == SVGA_3D_CMD_READBACK_GB_SURFACE) return (surface.count(w[0]) && mob.count(surface[w[0]])) || no(cmd, "surface");
		if (!ctx.count(cid) || !ctx[cid].bound) return no(cmd, "no context");
		auto room = [&](uint32_t type, uint32_t id, uint32_t entry) { auto t = ctx[cid].table.find(type); return t != ctx[cid].table.end() && ((uint64_t)id + 1) * entry <= mob[t->second].bytes; };
		if (cmd == SVGA_3D_CMD_DX_DEFINE_RENDERTARGET_VIEW) return (surface.count(w[1]) && room(0, w[0], 32)) || no(cmd, "view");
		if (cmd == SVGA_3D_CMD_DX_DEFINE_BLEND_STATE) return room(4, w[0], 128) || no(cmd, "table too small");
		if (cmd == SVGA_3D_CMD_DX_DRAW) { draws++; return true; }
		if (cmd == SVGA_3D_CMD_DX_SET_RENDERTARGETS || cmd == SVGA_3D_CMD_DX_CLEAR_RENDERTARGET_VIEW || cmd == SVGA_3D_CMD_DX_SET_TOPOLOGY || cmd == SVGA_3D_CMD_DX_DESTROY_RENDERTARGET_VIEW) return true;
		return no(cmd, "not known here");
	}
	void nap(uint32_t)
	{
		CHECK(!locked, "a nap with the lock");
		if (++naps > 3000000) { puts("FAIL a wait without end"); exit(1); }
		now += each;
		if (inNap) inNap();
		if (slow) run(slow);
	}
	std::function<void()> inNap;
	bool empty() { return mob.empty() && surface.empty() && ctx.empty() && q.empty() && !table[0].bytes; }
};
typedef S3Card<Fake> Card;
typedef S3Conn<Fake> Conn;
static ansvga_surface_create pic(uint32_t w, uint32_t h) { ansvga_surface_create c{}; c.format = SVGA3D_B8G8R8A8_UNORM; c.width = w; c.height = h; c.depth = c.mip_levels = c.array_size = 1; c.flags = SVGA3D_SURFACE_BIND_RENDER_TARGET; c.bo = ANSVGA_INVALID; return c; }
static void add(V &s, uint32_t cmd, const V &b) { s.push_back(cmd); s.push_back((uint32_t)b.size() * 4); s.insert(s.end(), b.begin(), b.end()); }
static V target(uint32_t view, uint32_t sid) { SVGA3dCmdDXDefineRenderTargetView c{}; c.renderTargetViewId = view; c.sid = sid; c.format = SVGA3D_B8G8R8A8_UNORM; c.resourceDimension = SVGA3D_RESOURCE_TEXTURE2D; c.desc.tex.arraySize = 1; V v(sizeof c / 4); memcpy(v.data(), &c, sizeof c); return v; }
static V blend(uint32_t id) { V v(sizeof(SVGA3dCmdDXDefineBlendState) / 4); v[0] = id; return v; }
static V triangle(uint32_t sid)
{
	V s;
	add(s, SVGA_3D_CMD_DX_DEFINE_RENDERTARGET_VIEW, target(0, sid));
	add(s, SVGA_3D_CMD_DX_SET_RENDERTARGETS, { ANSVGA_INVALID, 0 });
	add(s, SVGA_3D_CMD_DX_CLEAR_RENDERTARGET_VIEW, { 0, 0, 0, 0, 0 });
	add(s, SVGA_3D_CMD_DX_DRAW, { 3, 0 });
	add(s, SVGA_3D_CMD_READBACK_GB_SURFACE, { sid });
	return s;
}
// what a user client does with a call
struct User {
	Conn c; bool on; Fake &f;
	User(Card &card, Fake &o, const void *who) : c(card), on(c.start(who) == S3_OK), f(o) {}
	~User() { c.end(); }
	S3Result why = S3_OK; uint64_t fence = 0;
	int submit(uint32_t cid, const V &s)
	{
		if (!c.enter()) { why = S3_LOST; return Conn::OTHER; }
		const int r = c.submit(cid, (uint32_t)s.size() * 4, [&s](uint32_t *d, uint32_t n) { if (n) memcpy(d, s.data(), n); return true; }, &fence, &why);
		c.leave();
		return r;
	}
	S3Result picture(uint32_t w, uint32_t h, ansvga_surface_created *m) { if (!c.enter()) return S3_LOST; const S3Result r = c.surfaceCreate(pic(w, h), m); c.leave(); return r; }
	S3Result context(uint32_t *h) { if (!c.enter()) return S3_LOST; const S3Result r = c.contextCreate(h); c.leave(); return r; }
	S3Result bo(uint64_t n, uint32_t *h) { uint64_t real; if (!c.enter()) return S3_LOST; const S3Result r = c.boCreate(n, nullptr, h, &real); c.leave(); return r; }
	bool forget(bool surface, uint32_t h) { if (!c.enter()) return false; const bool r = c.forget(surface ? c.surface : c.bo, h); c.leave(); return r; }
	bool endContext(uint32_t h) { if (!c.enter()) return false; const bool r = c.contextDestroy(h); c.leave(); return r; }
	S3Result wait() { return c.fenceWait(fence, [] { return true; }); }
	uint64_t param(uint64_t p) { uint64_t v = ~0ull; c.param(p, &v); return v; }
};
static const uint64_t GB = 1ull << 30;
struct World { Fake f; Card card; World() : card(f) { CHECK(card.look(16 * GB), "look"); }
	void over(const char *what) { card.end(); CHECK(!f.blocks && !f.heap && !card.bytes && !card.connections && !card.accounts, "%s: %ld blocks, %ld bytes, %llu charged, %u open left", what, f.blocks, f.heap, (unsigned long long)card.bytes, card.connections); } };
static bool draws(User &u, const char *what)
{
	uint32_t cid = 0; ansvga_surface_created p{};
	const long before = u.f.draws;
	const bool ok = u.on && u.context(&cid) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(cid, triangle(p.sid)) == Conn::SENT && u.wait() == S3_OK && u.f.draws == before + 1;
	CHECK(ok, "%s: no triangle (on %d, why %d, lost %d, leaked %d)", what, u.on, u.why, u.c.c.lost, u.c.c.leaked);
	return ok;
}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 4096);
	int who1, who2;
	{	// a triangle, and nothing left after it
		World w;
		CHECK(w.card.sm == 50 && w.card.lim.vb == 16, "sm %u", w.card.sm);
		{ User u(w.card, w.f, &who1); draws(u, "first"); CHECK(u.param(ANSVGA_PARAM_OBJECTS) == 3 && !u.param(ANSVGA_PARAM_LOST), "objects"); }
		w.f.run(100);
		CHECK(!w.f.resets, "no reset needed");
		w.over("a triangle"); CHECK(!w.f.resets && !w.f.started && w.f.empty(), "%ld resets", w.f.resets);
	}
	for (uint32_t c : { ~0u, 0u, 0xfdffc3e2u & ~SVGA_CAP_DX }) { Fake f; f.caps = c; Card k(f); CHECK(!k.look(16 * GB) && !f.commands, "caps %x", c); }
	{	// tables grow with what is defined, streams of any size are cut at commands
		World w; w.f.slow = 3;
		User u(w.card, w.f, &who1);
		uint32_t cid; ansvga_surface_created p;
		CHECK(u.context(&cid) == S3_OK && u.picture(300, 300, &p) == S3_OK, "made");
		for (uint32_t id : { 0u, 30u, 31u, 32u, 700u, 4095u }) { V s; add(s, SVGA_3D_CMD_DX_DEFINE_BLEND_STATE, blend(id)); CHECK(u.submit(cid, s) == Conn::SENT, "blend %u: %u", id, u.why); }
		for (uint32_t id : { 0u, 127u, 128u, 16383u }) { V s; add(s, SVGA_3D_CMD_DX_DEFINE_RENDERTARGET_VIEW, target(id, p.sid)); CHECK(u.submit(cid, s) == Conn::SENT, "view %u", id); }
		V s; add(s, SVGA_3D_CMD_DX_DEFINE_BLEND_STATE, blend(4096)); CHECK(u.submit(cid, s) == Conn::REFUSED_STREAM && u.param(ANSVGA_PARAM_REFUSED_WHY) == ANSVGA_WHY_ID, "over the limit");
		s.clear(); while (s.size() * 4 + 16 <= ANSVGA_MAX_STREAM) add(s, SVGA_3D_CMD_DX_DRAW, { 3, 0 });
		const long before = w.f.draws;
		for (int i = 0; i < 5; i++) CHECK(u.submit(cid, s) == Conn::SENT, "the largest stream: %u", u.why);
		CHECK(u.wait() == S3_OK && w.f.draws == before + 5 * (long)(s.size() / 4), "%ld draws", w.f.draws - before);
		CHECK(u.submit(cid, V(ANSVGA_MAX_STREAM / 4 + 1)) == Conn::OTHER && u.submit(9, {}) == Conn::OTHER, "too long, no context");
		CHECK(u.submit(cid, {}) == Conn::SENT && u.submit(ANSVGA_INVALID, {}) == Conn::SENT && u.wait() == S3_OK, "only a fence");
		for (const V &b : { V{ 1 }, V{ SVGA_3D_CMD_DX_DRAW, 400000 }, V{ SVGA_3D_CMD_DX_DRAW, 7, 0, 0 }, V{ SVGA_3D_CMD_DX_DRAW, ~0u, 0 }, V(20000) }) CHECK(u.submit(cid, b) == Conn::REFUSED_STREAM, "odd length");
		CHECK(u.submit(ANSVGA_INVALID, s) == Conn::REFUSED_STREAM, "a draw without a context");
		CHECK(u.c.fenceWait(u.fence + 1, [] { return true; }) == S3_BAD, "a fence that was never given");
		for (int i = 0; i < 300; i++) CHECK(u.submit(cid, {}) == Conn::SENT, "more than 64 under way wait");
		CHECK(u.wait() == S3_OK && u.c.fenceDone() == u.fence, "fences");
		u.c.end(); w.over("large");
	}
	{	// memory: limits, two programs, ends while others go on
		World w; w.f.slow = 2;
		User a(w.card, w.f, &who1), b(w.card, w.f, &who2), a2(w.card, w.f, &who1);
		uint32_t h; ansvga_surface_created p;
		CHECK(a.bo(128 << 20, &h) == S3_TOO_BIG && a.bo(0, &h) == S3_BAD && a.bo(~0ull, &h) == S3_TOO_BIG, "sizes");
		w.card.mostEach = 1 << 20; w.card.mostAll = 3 << 19;
		CHECK(a.bo(600 << 10, &h) == S3_OK && a2.bo(600 << 10, &h) == S3_NO_ROOM && b.bo(600 << 10, &h) == S3_OK && b.bo(400 << 10, &h) == S3_NO_ROOM, "shares");
		CHECK(a.forget(false, 0) && !a.forget(false, 0) && !a.forget(false, 77) && !a.forget(true, 0), "a handle goes once");
		for (int i = 0; i < 100 && w.card.dying.first; i++) { w.f.nap(0); w.card.tend(); }
		CHECK(a2.bo(600 << 10, &h) == S3_OK, "room again");
		w.card.mostEach = w.card.mostAll = GB;
		CHECK(b.picture(100, 100, &p) == S3_OK && b.forget(false, p.bo) && w.f.surface.size() == 1, "a surface keeps its memory");
		CHECK(!b.forget(false, p.bo), "gone"); V s; add(s, SVGA_3D_CMD_UPDATE_GB_SURFACE, { p.sid });
		CHECK(b.submit(ANSVGA_INVALID, s) == Conn::SENT && b.forget(true, p.sid) && b.wait() == S3_OK && b.submit(ANSVGA_INVALID, s) == Conn::REFUSED_STREAM, "used, then given up");
		for (int i = 0; i < 70; i++) CHECK(b.bo(4096 * (uint32_t)(i * 20 + 1), &h) == S3_OK, "%d", i);
		a.c.end(); draws(b, "the other one goes on"); a2.c.end(); b.c.end();
		for (int i = 0; i < 100; i++) { w.f.nap(0); w.card.tend(); }
		CHECK(!w.card.bytes && w.f.mob.empty() && w.f.surface.empty() && w.f.ctx.empty(), "%zu objects left on the card", w.f.mob.size());
		std::vector<User *> many; while (many.size() < 40) many.push_back(new User(w.card, w.f, &who1));
		int on = 0; for (User *u : many) { on += u->on; delete u; } CHECK(on == S3_CONNECTIONS_EACH, "%d open", on);
		w.over("programs"); CHECK(!w.f.resets, "resets");
	}
	{	// no memory at any place: an error, nothing left, and it works afterwards
		for (int kind = 0; kind < 2; kind++) for (long n = 0; n < 90; n++) {
			World w; long &left = kind ? w.f.allocLeft : w.f.memLeft;
			left = n;
			{ User u(w.card, w.f, &who1); uint32_t c; ansvga_surface_created p; if (u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(c, triangle(p.sid)) == Conn::SENT) u.wait();
			  CHECK(!w.card.lost, "kind %d, %ld: no memory is no lost card", kind, n); }
			left = -1; w.f.clock += 10;
			{ User u(w.card, w.f, &who1); draws(u, "after no memory"); }
			w.over("no memory");
		}
	}
	{	// the card refuses each command once: the program learns it, others go on, no page goes back too early
		Fake probe; long total; { Card k(probe); k.look(16 * GB); { User u(k, probe, &who1), v(k, probe, &who2); draws(u, "count"); draws(v, "count"); } k.end(); total = probe.commands; }
		for (int slow = 0; slow < 3; slow++) for (long n = 0; n < total; n++) {
			World w; long k = 0; uint32_t which = 0;
			w.f.slow = slow; w.f.refuse = [&](uint32_t c) { if (k++ == n) { which = c; return true; } return false; };
			{ User u(w.card, w.f, &who1), v(w.card, w.f, &who2);
			  for (User *x : { &u, &v }) { uint32_t c; ansvga_surface_created p; if (x->on && x->context(&c) == S3_OK && x->picture(64, 64, &p) == S3_OK) { x->submit(c, triangle(p.sid)); x->submit(c, {}); x->wait(); } }
			}
			if (k <= n) w.card.end();                                  // one of the last commands
			CHECK(k > n, "command %ld was never sent", n);
			w.f.refuse = nullptr; w.f.clock += 10;
			{ User u(w.card, w.f, &who1); draws(u, "after a refusal"); }
			CHECK(!w.card.leaked && w.f.naps < 10000, "command %u refused: %ld naps", which, w.f.naps);
			w.over("refused");
		}
	}
	{	// a program's command the card refuses: its connection is over, the other one's work is not
		World w; w.f.slow = 1;
		User u(w.card, w.f, &who1), v(w.card, w.f, &who2);
		uint32_t cu = 0, cv = 0; ansvga_surface_created pu, pv;
		CHECK(u.context(&cu) == S3_OK && v.context(&cv) == S3_OK && u.picture(64, 64, &pu) == S3_OK && v.picture(64, 64, &pv) == S3_OK, "made");
		u.submit(cu, triangle(pu.sid)); v.submit(cv, triangle(pv.sid)); u.wait(); v.wait();
		int k = 0; w.f.refuse = [&](uint32_t c) { return c == SVGA_3D_CMD_DX_SET_TOPOLOGY && !k++; };
		V s; add(s, SVGA_3D_CMD_DX_SET_TOPOLOGY, { SVGA3D_PRIMITIVE_TRIANGLELIST });
		const long before = w.f.draws; V d; add(d, SVGA_3D_CMD_DX_DRAW, { 3, 0 });
		CHECK(u.submit(cu, s) == Conn::SENT && u.submit(cu, d) == Conn::SENT && v.submit(cv, d) == Conn::SENT && u.submit(cu, d) == Conn::SENT && v.submit(cv, d) == Conn::SENT, "sent");
		CHECK(v.wait() == S3_OK && u.wait() == S3_LOST && u.param(ANSVGA_PARAM_LOST) == 1 && !v.param(ANSVGA_PARAM_LOST), "who is lost");
		CHECK(w.f.draws == before + 2, "%ld draws: only those of the other one", w.f.draws - before);
		CHECK(u.submit(cu, d) == Conn::OTHER && u.why == S3_LOST && v.submit(cv, d) == Conn::SENT, "after it");
		u.c.end(); v.c.end(); w.over("one refused");
	}
	for (int fault = 0; fault < 4; fault++) for (long n = 0; n < 24; n++) {     // silent, without fences, gone (all ones), device commands unanswered: from the n-th command on
		World w; long k = 0; if (n & 1) w.f.slow = 1;
		w.f.refuse = [&](uint32_t) { if (k++ == n) { if (fault == 0) w.f.silent = true; if (fault == 1) w.f.noFence = true; if (fault == 2) w.f.gone = true; if (fault == 3) { w.f.deadDevice = true; return true; } } return false; };
		{ User u(w.card, w.f, &who1); uint32_t c; ansvga_surface_created p;
		  if (u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(c, triangle(p.sid)) == Conn::SENT) { u.submit(c, {}); u.wait(); }
		  if (u.on && k > n && fault != 3) CHECK(u.param(ANSVGA_PARAM_LOST) == 1, "fault %d at %ld: not lost", fault, n);
		  const bool lost = w.card.lost; const long before = w.f.naps; for (int i = 0; i < 50; i++) { uint32_t h; u.bo(4096, &h); u.submit(0, {}); } CHECK(!lost || w.f.naps == before, "fault %d at %ld: a lost card is waited for again, %ld naps", fault, n, w.f.naps - before); }
		{ User u(w.card, w.f, &who1); }
		CHECK(w.f.naps < 3 * 2 * S3_WAIT_MS + 200, "fault %d at %ld: %ld naps", fault, n, w.f.naps);
		w.f.refuse = nullptr; w.f.noFence = w.f.gone = w.f.deadDevice = w.f.silent = false; w.f.clock += 10;
		{ User u(w.card, w.f, &who1); uint32_t c; if (!u.on || u.context(&c) != S3_OK) { CHECK(fault == 3, "fault %d at %ld", fault, n); w.f.clock += 10; } }     // a start that was never answered is noticed only now
		{ User u(w.card, w.f, &who1); draws(u, "after a fault"); }
		w.over("a fault");
	}
	for (uint64_t each : { 1, 2, 7 }) for (int what = 0; what < 6; what++) {       // a card that has stopped is called lost after 10 s (2 s at the start and end), also where a nap of 1 ms takes longer
		World w; const char *const name[] = { "work", "an object", "a context", "room in the queue", "the start", "the end" }; uint64_t t0, limit = S3_WAIT_MS;
		if (what == 4) w.f.deadDevice = true;
		w.f.each = each; t0 = w.f.now;
		{ User u(w.card, w.f, &who1); uint32_t c = 0, h = 0; ansvga_surface_created p{};
		if (what == 4) { CHECK(!u.on, "a start without an answer"); limit = S3_END_MS; }
		else {
			CHECK(u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(c, triangle(p.sid)) == Conn::SENT && u.wait() == S3_OK, "set up");
			w.f.silent = true; t0 = w.f.now;
			if (what == 0) { CHECK(u.submit(c, triangle(p.sid)) == Conn::SENT, "sent"); t0 = w.f.now; u.wait(); }
			if (what == 1) CHECK(u.bo(4096, &h) == S3_LOST, "an object");
			if (what == 2) CHECK(u.context(&h) == S3_LOST, "a context");
			if (what == 3) { int r = Conn::SENT; for (int i = 0; i < 200 && r == Conn::SENT; i++) { t0 = w.f.now; r = u.submit(c, {}); } CHECK(r != Conn::SENT, "a queue without an end"); }
			if (what == 5) { u.submit(c, {}); t0 = w.f.now; w.card.end(); limit = S3_END_MS; }
		}
		t0 = w.f.now - t0; w.f.silent = w.f.deadDevice = false; }
		const uint64_t took = t0; w.over("a loss");
		CHECK(took >= limit && took <= limit + limit / 10 + 20 * each, "%s, naps of %llu ms: given up after %llu ms, not %llu", name[what], (unsigned long long)each, (unsigned long long)took, (unsigned long long)limit);
	}
	for (uint64_t each : { 1, 7 }) {      // the end waits 2 s for calls that are still under way, then says lost so that they end
		World w; { User u(w.card, w.f, &who1); draws(u, "before the end"); }
		w.f.each = each; w.card.calls = 1; const uint64_t t0 = w.f.now; uint64_t took = 0;
		w.f.inNap = [&] { if (w.card.lost && w.card.calls) { w.card.calls = 0; took = w.f.now - t0; } };
		w.card.end(); w.f.inNap = nullptr;
		CHECK(took >= S3_END_MS && took <= S3_END_MS + 200, "calls under way, naps of %llu ms: lost after %llu ms", (unsigned long long)each, (unsigned long long)took);
		w.over("calls under way");
	}
	if (!getenv("ALONE")) for (uint32_t piece : { 0, 50, 3000, 9000 }) {   // a program that waits in pieces, each with its own end: the card's silence goes on over them
		World w; { User u(w.card, w.f, &who1); uint32_t c = 0; ansvga_surface_created p{}; CHECK(u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(c, triangle(p.sid)) == Conn::SENT && u.wait() == S3_OK, "set up");
		w.f.silent = true; CHECK(u.submit(c, triangle(p.sid)) == Conn::SENT, "sent"); const uint64_t t0 = w.f.now; S3Result r = S3_NO_ROOM;
		while (r == S3_NO_ROOM && w.f.now - t0 < 60000) { const uint64_t from = w.f.now; if (!piece) w.f.now += 5; r = u.c.fenceWait(u.fence, [&] { return w.f.now - from < piece; }); }
		const uint64_t took = w.f.now - t0;
		CHECK(r == S3_LOST && took >= S3_WAIT_MS && took <= S3_WAIT_MS + 200, "waits of %u ms: result %d after %llu ms", piece, (int)r, (unsigned long long)took);
		w.f.silent = false; }
		w.over("waits in pieces");
	}
	{	// six pieces of work, each done after 2/5 of the limit: 2.4 times the limit with something always under way, and the card is a good one
		World w; { User u(w.card, w.f, &who1); uint32_t c = 0; ansvga_surface_created p{}; CHECK(u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(c, triangle(p.sid)) == Conn::SENT && u.wait() == S3_OK, "set up");
		w.f.slow = 1; w.f.silent = true; for (int i = 0; i < 6; i++) CHECK(u.submit(c, triangle(p.sid)) == Conn::SENT, "sent");
		const uint64_t t0 = w.f.now; uint64_t next = t0 + S3_WAIT_MS * 2 / 5; w.f.inNap = [&] { w.f.silent = w.f.now < next; if (!w.f.silent) next += S3_WAIT_MS * 2 / 5; };
		const S3Result r = u.wait(); const uint64_t took = w.f.now - t0;
		CHECK(r == S3_OK && !w.card.lost && took > 2 * S3_WAIT_MS, "a slow card that works: result %d, lost %d after %llu ms", (int)r, w.card.lost, (unsigned long long)took);
		w.f.silent = false; w.f.slow = 0; w.f.inNap = nullptr; }
		w.over("a slow card");
	}
	for (uint64_t each : { 1, 7 }) {      // a context's command that finds every buffer taken, and none comes back
		World w; { User u(w.card, w.f, &who1); draws(u, "before the full queue"); CHECK(w.card.done == w.card.sent && !w.card.queued, "quiet before");
		w.f.each = each; const uint32_t had = w.card.frees; w.card.frees = 0; const uint64_t t0 = w.f.now;
		const S3Result r = u.c.tell(SVGA_3D_CMD_DX_DEFINE_CONTEXT, SVGA3dCmdDXDefineContext{}); const uint64_t took = w.f.now - t0; w.card.frees = had;
		CHECK(r == S3_LOST && w.card.lost && took >= S3_WAIT_MS && took <= S3_WAIT_MS + 200, "no buffer, naps of %llu ms: result %d after %llu ms", (unsigned long long)each, (int)r, (unsigned long long)took); }
		w.over("no buffer");
	}
	{	// the machine stood still for a minute in the middle of a wait: the card gets its time all the same
		World w; { User u(w.card, w.f, &who1); uint32_t c = 0; ansvga_surface_created p{}; CHECK(u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK && u.submit(c, triangle(p.sid)) == Conn::SENT && u.wait() == S3_OK, "set up");
		w.f.silent = true; w.f.slow = 1; int k = 0; w.f.inNap = [&] { if (++k == 20) w.f.now += 60000; if (k == 200) w.f.silent = false; };
		CHECK(u.submit(c, triangle(p.sid)) == Conn::SENT, "sent"); u.wait(); CHECK(!w.card.lost && k >= 200, "a leap of the clock: lost %d after %d naps", w.card.lost, k);
		w.f.inNap = nullptr; }
		w.over("a leap");
	}
	for (int slow = 0; slow < 2; slow++) for (uint32_t which : { SVGA_3D_CMD_SET_OTABLE_BASE64, SVGA_3D_CMD_DEFINE_GB_MOB64, SVGA_3D_CMD_DEFINE_GB_SURFACE_V4, SVGA_3D_CMD_BIND_GB_SURFACE, SVGA_3D_CMD_DX_DEFINE_CONTEXT, SVGA_3D_CMD_DX_BIND_CONTEXT,
	     SVGA_3D_CMD_DX_SET_COTABLE, SVGA_3D_CMD_DX_DESTROY_CONTEXT, SVGA_3D_CMD_DESTROY_GB_SURFACE, SVGA_3D_CMD_DESTROY_GB_MOB }) {      // one buffer never fetched while others go on: a later fence doesn't stand for it
		World w; w.f.slow = slow; int k = 0;
		User v(w.card, w.f, &who2); if (which != SVGA_3D_CMD_SET_OTABLE_BASE64) draws(v, "the other one");
		w.f.skip = [&](uint32_t c) { return c == which && !k++; };
		w.f.inNap = [&] { if (w.f.naps % 7 || w.card.lost || !w.card.ready) return; w.f.lock(); w.card.tick(); w.f.unlock(); };      // another caller's work goes by
		{ User u(w.card, w.f, &who1); uint32_t c; ansvga_surface_created p; if (u.on && u.context(&c) == S3_OK && u.picture(64, 64, &p) == S3_OK) { u.submit(c, triangle(p.sid)); u.wait(); } }
		if (which == SVGA_3D_CMD_SET_OTABLE_BASE64) { v.c.end(); w.card.end(); w.f.clock += 10; User u(w.card, w.f, &who1); w.f.clock += 10; }
		else if (!k) { v.c.end(); w.card.end(); }
		else { v.submit(0, {}); v.wait(); CHECK(w.card.lost, "command %u skipped: not noticed", which); }
		CHECK(k, "command %u was never sent", which);
		w.f.skip = nullptr; w.f.inNap = nullptr; w.f.clock += 10; v.c.end();
		{ User u(w.card, w.f, &who1); draws(u, "after a skipped buffer"); }
		w.over("skipped");
	}
	for (int busy = 0; busy < 2; busy++) {               // the card's 3D is set up anew from outside: the first one after it learns it, the second one works
		World w; User v(w.card, w.f, &who2); if (busy) draws(v, "before the reset"); else { v.c.end(); w.card.tend(); }
		w.f.resetOutside();
		{ User u(w.card, w.f, &who1); uint32_t c; CHECK(!u.on || u.context(&c) == S3_LOST, "reset not noticed"); }
		CHECK(w.card.lost, "reset not noticed"); w.f.outside = false; w.f.clock += 10;
		{ User u(w.card, w.f, &who1); draws(u, "after a reset from outside"); }
		if (busy) v.c.end();
		w.over("reset");
	}
	{	// a context's number the card refuses isn't tried again for ever
		World w; User v(w.card, w.f, &who2); w.f.ctx[0]; w.f.expected = true; uint32_t c;
		CHECK(v.context(&c) == S3_REFUSED, "in use"); w.f.expected = false; draws(v, "with the next number"); v.c.end(); w.f.ctx.erase(0); w.over("number");
	}
	{	// a card that can't be switched off: its memory is never used again, and no 3D any more
		World w; User u(w.card, w.f, &who1); draws(u, "before"); w.f.silent = true; w.f.noReset = true;
		CHECK(u.submit(0, {}) == Conn::SENT && u.wait() == S3_LOST, "silent");
		w.card.end(); CHECK(w.card.leaked && w.f.blocks > 30, "kept %ld", w.f.blocks);
		u.c.end(); w.f.clock += 10; User v(w.card, w.f, &who1); CHECK(!v.on, "no new start"); w.f.table[0] = {}; w.f.kept = true;
	}
	{	// sleep with work under way and objects alive; the old connection is lost, a new one works; the ring's word starts anew
		World w; w.f.slow = 1; User u(w.card, w.f, &who1); draws(u, "before sleep"); for (int i = 0; i < 20; i++) u.submit(0, {});
		uint32_t h; u.bo(1 << 20, &h); u.c.bo.v[h]->map = &h;
		w.card.end(); CHECK(w.f.resets == 1 && !u.c.enter() && u.param(ANSVGA_PARAM_LOST) == 1 && u.wait() == S3_LOST, "asleep");
		w.f.word = 0xfffffff0u; User v(w.card, w.f, &who1); draws(v, "after sleep"); for (int i = 0; i < 40; i++) { v.submit(0, {}); CHECK(v.wait() == S3_OK, "numbers over 2^32"); }
		u.c.end(); CHECK(w.f.unmaps == 1, "the program's view"); draws(v, "the old one closed"); v.c.end(); w.over("sleep");
	}
	{	// the ring's word is written anew by a mode set, or is nonsense: no wrong progress, no loss
		World w; User u(w.card, w.f, &who1); draws(u, "before"); w.f.slow = 1;
		for (uint32_t v : { 0u, ~0u, 0x80000000u, 12345u }) { u.submit(0, {}); w.f.word = v; w.card.tend(); CHECK(w.card.done < w.card.sent, "%x taken for a fence", v); CHECK(u.wait() == S3_OK, "after %x", v); }
		w.f.noFence = true; u.submit(0, {}); int k = 0; w.f.inNap = [&] { if (++k == 20) { w.f.noFence = false; w.f.word = 0; } }; CHECK(u.wait() == S3_OK, "one fence missing"); w.f.inNap = nullptr;
		u.c.end(); w.over("words");
	}
	for (uint32_t seed = 1; seed <= 60; seed++) {      // three programs at random, with refusals, silence and sleep between
		World w; w.f.rnd.seed(seed); w.f.slow = (int)(seed % 3); auto r = [&](uint32_t n) { return (uint32_t)(w.f.rnd() % n); };
		int left = 0; w.f.refuse = [&](uint32_t) { return seed % 4 == 1 && left && !--left; };
		std::unique_ptr<User> u[3];
		for (int i = 0; i < 600; i++) {
			auto &x = u[r(3)]; w.f.clock++;
			if (!x) { x.reset(new User(w.card, w.f, r(2) ? (void *)&who1 : (void *)&who2)); if (!x->on) x.reset(); continue; }
			uint32_t h, s = r(6), c = r(3); ansvga_surface_created p; V v;
			switch (r(14)) {
			case 0: x->context(&h); break; case 1: x->endContext(r(4)); break; case 2: case 3: x->picture(1 + r(200), 1 + r(200), &p); break;
			case 4: x->forget(true, r(6)); break; case 5: x->forget(false, r(8)); break; case 6: x->bo(1 + r(3 << 20), &h); break;
			case 7: x.reset(); break; case 8: left = (int)r(10); break; case 9: x->wait(); break;
			case 10: if (!r(20)) { if (r(2)) w.f.silent = true; else w.card.end(); } break;
			default: for (uint32_t n = r(5); n--;) { add(v, SVGA_3D_CMD_DX_DEFINE_RENDERTARGET_VIEW, target(r(3) ? r(8) : r(600), s)); add(v, SVGA_3D_CMD_DX_DEFINE_BLEND_STATE, blend(r(200))); add(v, SVGA_3D_CMD_DX_SET_RENDERTARGETS, { ANSVGA_INVALID, r(8) }); }
				x->submit(c, v); }
		}
		for (auto &x : u) x.reset();
		CHECK(!w.card.leaked, "seed %u", seed); w.over("random"); if (fails) { printf("seed %u\n", seed); break; }
	}
	printf(fails ? "%d FAILED\n" : "svga3d_card: all good\n", fails);
	return fails != 0;
}
