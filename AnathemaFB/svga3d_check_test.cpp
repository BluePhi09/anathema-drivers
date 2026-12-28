// Host test of svga3d_check.h: every command let through in a right form and in wrong ones, undo, references, random streams.
// SPDX-License-Identifier: MIT
#include "svga3d_check.h"
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <random>
#include <set>
#include <vector>
typedef std::vector<uint32_t> V;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } } while (0)

struct Host {
	std::map<uint32_t, S3Obj *> h[3];
	std::set<S3Obj *> alive;
	long memory = 0, allocsLeft = -1;
	S3Obj *find(uint32_t k, uint32_t n) { auto i = h[k].find(n); return i == h[k].end() ? nullptr : i->second; }
	void *alloc(size_t n) { if (!allocsLeft) return nullptr; if (allocsLeft > 0) allocsLeft--; memory += (long)n; return calloc(1, n); }
	void release(void *p, size_t n) { memory -= (long)n; free(p); }
	void dead(S3Obj *o) { CHECK(alive.erase(o) == 1, "died twice"); delete o; }
	S3Obj *add(uint32_t k, uint32_t handle, uint32_t id, uint32_t f, uint32_t w, uint32_t hh, uint32_t d, uint32_t m, uint32_t l, uint64_t bytes)
	{
		S3Obj *o = new S3Obj{ 1, k, id, f, w, hh, d, m, l, bytes, 0, nullptr };
		alive.insert(o); h[k][handle] = o; return o;
	}
};
static S3Undo journal[S3_JOURNAL];
static S3Limits card(uint32_t vb = 16, uint32_t cb = 15, uint32_t caps2 = SVGA_CAP2_INTRA_SURFACE_COPY, uint32_t rt = 8)   // VMware Workstation 26 on the real card
{
	S3Limits l{}; l.caps2 = caps2; l.vb = vb; l.cb = cb; l.rt = rt; l.tex = 16384; l.volume = 2048; l.contexts = 256; l.surfaces = 32768; l.memory = 1ull << 28; l.surface = (1ull << 27) - 1;
	return l;
}
enum { BUF = 100, TEX, VOL, BC, SMALL, BO = 200, CTX = 5, X = 0xffffffff };
struct Rig {
	Host host; S3Check<Host> c; S3Ctx x{}; uint64_t n = 0; S3Error e{};
	Rig(const S3Limits &l = card()) : c(host, journal, l)
	{
		x.handle = CTX; x.id = 9;
		S3Obj *bo = host.add(S3_BO, BO, 50, 0, 0, 0, 0, 0, 0, 8192);
		host.add(S3_SURFACE, BUF, 7, SVGA3D_BUFFER, 4096, 1, 1, 1, 1, 4096)->bo = bo; bo->refs++;
		host.add(S3_SURFACE, TEX, 8, SVGA3D_R8G8B8A8_UNORM, 64, 32, 1, 3, 4, 43008);
		host.add(S3_SURFACE, VOL, 10, SVGA3D_R8G8B8A8_UNORM, 16, 16, 8, 2, 1, 9216);
		host.add(S3_SURFACE, BC, 11, SVGA3D_BC1_UNORM, 30, 30, 1, 1, 1, 512);
		host.add(S3_SURFACE, SMALL, 12, SVGA3D_BUFFER, 64, 1, 1, 1, 1, 64);
	}
	void drop(uint32_t k, uint32_t handle) { S3Obj *o = host.h[k][handle]; host.h[k].erase(handle); c.unref(o); }
	~Rig()
	{
		c.end(&x);
		CHECK(host.memory == 0, "%ld bytes left", host.memory);
		for (int k : { 2, 1 }) for (auto &i : host.h[k]) c.unref(i.second);
		CHECK(host.alive.empty(), "%zu objects left", host.alive.size());
		while (!host.alive.empty()) { delete *host.alive.begin(); host.alive.erase(host.alive.begin()); }
	}
	bool raw(V &w, bool ctx = true) { bool r = c.stream(ctx ? &x : nullptr, w.data(), (uint32_t)w.size() * 4, ++n, &e); if (r) c.commit(); return r; }
	bool run(uint32_t cmd, V b, V *out = nullptr)
	{
		b.insert(b.begin(), { cmd, (uint32_t)b.size() * 4 });
		bool r = raw(b); if (out) *out = b; return r;
	}
	std::vector<S3Slot> slots()
	{
		std::vector<S3Slot> v;
		auto a = [&](S3Slot *s, size_t k) { v.insert(v.end(), s, s + k); };
		for (auto &t : x.page) for (S3Slot *p : t) if (p) a(p, S3_PAGE);
		a(x.cb[0], 6 * SVGA3D_DX_MAX_CONSTBUFFERS); a(x.srv[0], 6 * SVGA3D_DX_MAX_SRVIEWS); a(x.shader, 6); a(x.vb, SVGA3D_DX_MAX_VERTEXBUFFERS);
		a(&x.ib, 1); a(x.rtv, SVGA3D_DX_MAX_RENDER_TARGETS); a(&x.dsv, 1); a(x.uav, SVGA3D_DX11_1_MAX_UAVIEWS); a(x.csuav, SVGA3D_DX11_1_MAX_UAVIEWS);
		return v;
	}
	void counts()      // the references are exactly what the slots, handles and surfaces hold
	{
		std::map<S3Obj *, uint32_t> m;
		for (auto &s : slots()) if (s.o && s.o != &c.mark) m[s.o]++;
		for (auto &t : host.h) for (auto &i : t) m[i.second]++;
		for (S3Obj *o : host.alive) if (o->bo) m[o->bo]++;
		for (S3Obj *o : host.alive) CHECK(m[o] == o->refs, "object %u: %u held, %u counted", o->id, m[o], o->refs);
		for (auto &i : m) CHECK(host.alive.count(i.first), "a slot names a dead object");
	}
};
#define C(n) SVGA_3D_CMD_##n
struct Case { uint32_t cmd; V w; uint32_t why; };   // why 0: allowed
static const V Z(uint32_t first, size_t bytes) { V v(bytes / 4); v[0] = first; return v; }
#define ZZ(id, T) Z(id, sizeof(T))
static const uint32_t OBJ = ANSVGA_WHY_OBJECT, ID = ANSVGA_WHY_ID, SLOT = ANSVGA_WHY_SLOT, RANGE = ANSVGA_WHY_RANGE, VALUE = ANSVGA_WHY_VALUE, CMD = ANSVGA_WHY_COMMAND;
enum { RGBA = SVGA3D_R8G8B8A8_UNORM, R32 = SVGA3D_R32_UINT, DBUF = SVGA3D_RESOURCE_BUFFER, D2 = SVGA3D_RESOURCE_TEXTURE2D, D3 = SVGA3D_RESOURCE_TEXTURE3D };
// run in this order in one context; ids 1 are defined by the first lines
static const std::vector<Case> cases = {
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 1, TEX, RGBA, D2, 0, 0, 3, 4 }, 0 }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 2, BUF, R32, DBUF, 0, 1024, 0, 0 }, 0 },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 3, TEX, RGBA, D2, 1, 1, X, X }, 0 },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { ANSVGA_MAX_VIEWS, TEX, RGBA, D2, 0, 0, 1, 1 }, ID },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, 999, RGBA, D2, 0, 0, 1, 1 }, OBJ }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, 0, D2, 0, 0, 1, 1 }, VALUE },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, SVGA3D_FORMAT_MAX, D2, 0, 0, 1, 1 }, VALUE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, SVGA3D_RESOURCE_TYPE_MAX, 0, 0, 1, 1 }, VALUE },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, 0, 0, 0, 1, 1 }, VALUE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, DBUF, 0, 1, 1, 1 }, VALUE },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 3, 0, 1, 1 }, RANGE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 4, 0, 1, 1 }, RANGE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 0, 5, 1, 1 }, RANGE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 1, 0, 3, 1 }, RANGE },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 0, 4, 1, 1 }, RANGE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 0, 3, 1, 2 }, RANGE },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 0, 0, 0, 1 }, RANGE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, TEX, RGBA, D2, 0, 0, 1, 0 }, RANGE },
	{ C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, BUF, R32, DBUF, 1, 1024, 0, 0 }, RANGE }, { C(DX_DEFINE_SHADERRESOURCE_VIEW), { 9, BUF, R32, DBUF, 0x40000000, 1, 0, 0 }, RANGE },
	{ C(DX_DEFINE_RENDERTARGET_VIEW), { 1, TEX, RGBA, D2, 2, 3, 1 }, 0 }, { C(DX_DEFINE_RENDERTARGET_VIEW), { 2, VOL, RGBA, D3, 1, 3, 1 }, 0 },
	{ C(DX_DEFINE_RENDERTARGET_VIEW), { 9, VOL, RGBA, D3, 1, 4, 1 }, RANGE }, { C(DX_DEFINE_DEPTHSTENCIL_VIEW_V2), { 1, TEX, RGBA, D2, 0, 0, 1, 0 }, 0 },
	{ C(DX_DEFINE_DEPTHSTENCIL_VIEW), { 2, TEX, RGBA, D2, 0, 0, 4, 0 }, 0 }, { C(DX_DEFINE_UA_VIEW), { 1, BUF, R32, DBUF, 0, 1024, 0, 0, 0 }, 0 },
	{ C(DX_DEFINE_UA_VIEW), { 9, BUF, R32, DBUF, 1023, 2, 0, 0, 0 }, RANGE },
	{ C(DX_DEFINE_ELEMENTLAYOUT), { 1, 0, 0, RGBA, 0, 0, 0, 15, 0, RGBA, 0, 0, 31 }, 0 }, { C(DX_DEFINE_ELEMENTLAYOUT), { 9, 16, 0, RGBA, 0, 0, 0 }, SLOT },
	{ C(DX_DEFINE_ELEMENTLAYOUT), { 9, 0, 0, RGBA, 0, 0, 32 }, SLOT }, { C(DX_DEFINE_ELEMENTLAYOUT), { 9, 0, 0, 0xffff, 0, 0, 0 }, VALUE },
	{ C(DX_DEFINE_ELEMENTLAYOUT), Z(9, 4 + 33 * 24), SLOT },
	{ C(DX_DEFINE_BLEND_STATE), ZZ(1, SVGA3dCmdDXDefineBlendState), 0 }, { C(DX_DEFINE_DEPTHSTENCIL_STATE), ZZ(1, SVGA3dCmdDXDefineDepthStencilState), 0 },
	{ C(DX_DEFINE_RASTERIZER_STATE), ZZ(1, SVGA3dCmdDXDefineRasterizerState), 0 }, { C(DX_DEFINE_SAMPLER_STATE), ZZ(1, SVGA3dCmdDXDefineSamplerState), 0 },
	{ C(DX_DEFINE_BLEND_STATE), ZZ(ANSVGA_MAX_STATES, SVGA3dCmdDXDefineBlendState), ID },
	{ C(DX_DEFINE_SHADER), { 1, 1, 256 }, 0 }, { C(DX_DEFINE_SHADER), { 9, 0, 256 }, SLOT }, { C(DX_DEFINE_SHADER), { 9, 7, 256 }, SLOT }, { C(DX_DEFINE_SHADER), { 9, 1, 0 }, VALUE },
	{ C(DX_DEFINE_SHADER), { 9, 1, 255 }, VALUE }, { C(DX_DEFINE_SHADER), { 9, 1, SVGA3D_MAX_SHADER_MEMORY_BYTES + 4 }, VALUE },
	{ C(DX_SET_SHADER), { 1, 1 }, 0 }, { C(DX_SET_SHADER), { 1, 2 }, VALUE }, { C(DX_SET_SHADER), { X, 6 }, 0 }, { C(DX_SET_SHADER), { X, 7 }, SLOT }, { C(DX_SET_SHADER), { 9, 1 }, ID },
	{ C(DX_BIND_SHADER), { CTX, 1, BO, 7936 }, 0 }, { C(DX_BIND_SHADER), { CTX, 1, BO, 7940 }, RANGE }, { C(DX_BIND_SHADER), { CTX, 1, BO, 0xffffff00 }, RANGE }, { C(DX_BIND_SHADER), { CTX, 1, BO, 2 }, VALUE },
	{ C(DX_BIND_SHADER), { 9, 1, BO, 0 }, OBJ }, { C(DX_BIND_SHADER), { CTX, 9, BO, 0 }, ID }, { C(DX_BIND_SHADER), { CTX, 1, BUF, 0 }, OBJ },
	{ C(DX_DEFINE_QUERY), { 1, 0, 0 }, 0 }, { C(DX_DEFINE_QUERY), { 9, SVGA3D_QUERYTYPE_MAX, 0 }, VALUE }, { C(DX_BEGIN_QUERY), { 1 }, OBJ }, { C(DX_SET_QUERY_OFFSET), { 1, 8000 }, 0 },
	{ C(DX_BIND_QUERY), { 1, BO }, 0 }, { C(DX_SET_QUERY_OFFSET), { 1, 8188 }, RANGE }, { C(DX_SET_QUERY_OFFSET), { 1, 2 }, VALUE }, { C(DX_SET_QUERY_OFFSET), { 9, 0 }, ID },
	{ C(DX_DEFINE_QUERY), { 2, 0, 0 }, 0 }, { C(DX_SET_QUERY_OFFSET), { 2, 8188 }, 0 }, { C(DX_BIND_QUERY), { 2, BO }, RANGE }, { C(DX_BIND_QUERY), { 9, BO }, ID }, { C(DX_BIND_QUERY), { 1, 9 }, OBJ }, { C(DX_BEGIN_QUERY), { 1 }, 0 }, { C(DX_END_QUERY), { 1 }, 0 }, { C(DX_READBACK_QUERY), { 1 }, 0 }, { C(DX_END_QUERY), { 9 }, ID },
	{ C(UPDATE_GB_IMAGE), { TEX, 3, 2, 0, 0, 0, 16, 8, 1 }, 0 }, { C(UPDATE_GB_IMAGE), { TEX, 4, 2, 0, 0, 0, 1, 1, 1 }, RANGE }, { C(UPDATE_GB_IMAGE), { TEX, 0, 3, 0, 0, 0, 1, 1, 1 }, RANGE },
	{ C(UPDATE_GB_IMAGE), { TEX, 0, 2, 1, 0, 0, 16, 8, 1 }, RANGE }, { C(UPDATE_GB_IMAGE), { TEX, 0, 2, 0, 1, 0, 16, 8, 1 }, RANGE }, { C(UPDATE_GB_IMAGE), { TEX, 0, 2, 0, 0, 1, 16, 8, 1 }, RANGE },
	{ C(UPDATE_GB_IMAGE), { TEX, 0, 2, X, 0, 0, 2, 8, 1 }, RANGE }, { C(UPDATE_GB_IMAGE), { BC, 0, 0, 0, 0, 0, 32, 32, 1 }, 0 }, { C(UPDATE_GB_IMAGE), { BC, 0, 0, 0, 0, 0, 33, 32, 1 }, RANGE },
	{ C(UPDATE_GB_IMAGE), { 9, 0, 0, 0, 0, 0, 1, 1, 1 }, OBJ }, { C(READBACK_GB_IMAGE), { TEX, 3, 2 }, 0 }, { C(READBACK_GB_IMAGE), { TEX, 3, 3 }, RANGE }, { C(INVALIDATE_GB_IMAGE), { TEX, 4, 0 }, RANGE },
	{ C(INVALIDATE_GB_IMAGE), { TEX, 0, 0 }, 0 }, { C(UPDATE_GB_SURFACE), { TEX }, 0 }, { C(READBACK_GB_SURFACE), { BUF }, 0 }, { C(INVALIDATE_GB_SURFACE), { BUF }, 0 }, { C(READBACK_GB_SURFACE), { BO }, OBJ },
	{ C(INTRA_SURFACE_COPY), { TEX, 0, 0, 0, 0, 0, 32, 32, 1, 32, 0, 0 }, 0 }, { C(INTRA_SURFACE_COPY), { TEX, 0, 0, 0, 0, 0, 32, 32, 1, 33, 0, 0 }, RANGE },
	{ C(INTRA_SURFACE_COPY), { TEX, 0, 0, 33, 0, 0, 32, 32, 1, 0, 0, 0 }, RANGE }, { C(INTRA_SURFACE_COPY), { TEX, 4, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0 }, RANGE },
	{ C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 1, BUF, 0, 4096 }, 0 }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 14, 6, BUF, 256, 256 }, 0 }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 15, 1, BUF, 0, 16 }, SLOT },
	{ C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 0, BUF, 0, 16 }, SLOT }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 7, BUF, 0, 16 }, SLOT }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 1, BUF, 16, 4096 }, RANGE },
	{ C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 1, TEX, 0, 16 }, VALUE }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 1, X, 0, 65552 }, VALUE }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 1, 1, X, 0, 0 }, 0 },
	{ C(DX_SET_VS_CONSTANT_BUFFER_OFFSET), { 0, 0 }, 0 }, { C(DX_SET_VS_CONSTANT_BUFFER_OFFSET), { 0, 16 }, RANGE }, { C(DX_SET_VS_CONSTANT_BUFFER_OFFSET), { 15, 0 }, SLOT }, { C(DX_SET_VS_CONSTANT_BUFFER_OFFSET), { 1, 0 }, OBJ },
	{ C(DX_SET_PS_CONSTANT_BUFFER_OFFSET), { 0, 0 }, OBJ }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 2, BUF, 0, 512 }, 0 }, { C(DX_SET_PS_CONSTANT_BUFFER_OFFSET), { 0, 3584 }, 0 }, { C(DX_SET_PS_CONSTANT_BUFFER_OFFSET), { 0, 3585 }, RANGE },
	 { C(DX_SET_GS_CONSTANT_BUFFER_OFFSET), { 0, 0 }, OBJ }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 3, BUF, 0, 768 }, 0 }, { C(DX_SET_GS_CONSTANT_BUFFER_OFFSET), { 0, 3328 }, 0 }, { C(DX_SET_GS_CONSTANT_BUFFER_OFFSET), { 0, 3329 }, RANGE },
	 { C(DX_SET_HS_CONSTANT_BUFFER_OFFSET), { 0, 0 }, OBJ }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 4, BUF, 0, 1024 }, 0 }, { C(DX_SET_HS_CONSTANT_BUFFER_OFFSET), { 0, 3072 }, 0 }, { C(DX_SET_HS_CONSTANT_BUFFER_OFFSET), { 0, 3073 }, RANGE },
	 { C(DX_SET_DS_CONSTANT_BUFFER_OFFSET), { 0, 0 }, OBJ }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 5, BUF, 0, 1280 }, 0 }, { C(DX_SET_DS_CONSTANT_BUFFER_OFFSET), { 0, 2816 }, 0 }, { C(DX_SET_DS_CONSTANT_BUFFER_OFFSET), { 0, 2817 }, RANGE },
	
	{ C(DX_SET_CS_CONSTANT_BUFFER_OFFSET), { 14, 3840 }, 0 }, { C(DX_SET_CS_CONSTANT_BUFFER_OFFSET), { 14, 3841 }, RANGE },
	{ C(DX_SET_SHADER_RESOURCES), { 126, 2, 1, X }, 0 }, { C(DX_SET_SHADER_RESOURCES), { 127, 2, 1, 1 }, SLOT }, { C(DX_SET_SHADER_RESOURCES), { 129, 2 }, SLOT }, { C(DX_SET_SHADER_RESOURCES), { 0, 7, 1 }, SLOT }, { C(DX_SET_SHADER_RESOURCES), { 0, 2, 9 }, ID },
	{ C(DX_SET_SAMPLERS), { 14, 1, 1, X }, 0 }, { C(DX_SET_SAMPLERS), { 15, 1, 1, 1 }, SLOT }, { C(DX_SET_SAMPLERS), { 17, 1 }, SLOT }, { C(DX_SET_SAMPLERS), { 0, 7, 1 }, SLOT }, { C(DX_SET_SAMPLERS), { 0, 1, 9 }, ID },
	{ C(DX_SET_INPUT_LAYOUT), { 1 }, 0 }, { C(DX_SET_INPUT_LAYOUT), { X }, 0 }, { C(DX_SET_INPUT_LAYOUT), { 9 }, ID }, { C(DX_SET_BLEND_STATE), { 1, 0, 0, 0, 0, X }, 0 }, { C(DX_SET_BLEND_STATE), { 9, 0, 0, 0, 0, X }, ID },
	{ C(DX_SET_DEPTHSTENCIL_STATE), { 1, 0 }, 0 }, { C(DX_SET_DEPTHSTENCIL_STATE), { 9, 0 }, ID }, { C(DX_SET_RASTERIZER_STATE), { 1 }, 0 }, { C(DX_SET_RASTERIZER_STATE), { 9 }, ID },
	{ C(DX_SET_TOPOLOGY), { 1 }, 0 }, { C(DX_SET_TOPOLOGY), { SVGA3D_PRIMITIVE_MAX }, VALUE },
	{ C(DX_SET_VERTEX_BUFFERS), { 14, BUF, 16, 0, X, 0, 0 }, 0 }, { C(DX_SET_VERTEX_BUFFERS), { 15, BUF, 16, 0, BUF, 16, 0 }, SLOT }, { C(DX_SET_VERTEX_BUFFERS), { 17 }, SLOT }, { C(DX_SET_VERTEX_BUFFERS), { 0, BUF, 16, 4097 }, RANGE },
	{ C(DX_SET_VERTEX_BUFFERS), { 0, TEX, 16, 0 }, VALUE }, { C(DX_SET_VERTEX_BUFFERS), { 0, 9, 16, 0 }, OBJ },
	{ C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 14, 16, 96, 4000, 0, 0, 0 }, 0 }, { C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 14, 16, 97, 4000 }, RANGE }, { C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 15, 16, 0, 4 }, OBJ }, { C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 15, 16, 4, 0 }, OBJ },
	{ C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 15, 0, 0, 0, 0, 0, 0 }, SLOT }, { C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 17 }, SLOT },
	{ C(DX_SET_INDEX_BUFFER_OFFSET_AND_SIZE), { R32, 0, 0 }, OBJ }, { C(DX_SET_INDEX_BUFFER), { BUF, R32, 0 }, 0 }, { C(DX_SET_INDEX_BUFFER), { BUF, R32, 4097 }, RANGE }, { C(DX_SET_INDEX_BUFFER), { TEX, R32, 0 }, VALUE },
	{ C(DX_SET_INDEX_BUFFER_OFFSET_AND_SIZE), { R32, 96, 4000 }, 0 }, { C(DX_SET_INDEX_BUFFER_OFFSET_AND_SIZE), { R32, 97, 4000 }, RANGE },
	{ C(DX_SET_RENDERTARGETS), { 1, 1, X, 1 }, 0 }, { C(DX_SET_RENDERTARGETS), { X }, 0 }, { C(DX_SET_RENDERTARGETS), { 9 }, ID }, { C(DX_SET_RENDERTARGETS), { X, 9 }, ID }, { C(DX_SET_RENDERTARGETS), { X, 1, 1, 1, 1, 1, 1, 1, 1, 1 }, SLOT },
	{ C(DX_SET_UA_VIEWS), { 0, 1 }, 0 }, { C(DX_SET_UA_VIEWS), { 65, 1 }, SLOT }, { C(DX_SET_UA_VIEWS), { 0, 9 }, ID }, { C(DX_SET_CS_UA_VIEWS), { 63, 1 }, 0 }, { C(DX_SET_CS_UA_VIEWS), { 63, 1, 1 }, SLOT },
	{ C(DX_SET_VIEWPORTS), Z(0, 4 + 16 * 24), 0 }, { C(DX_SET_VIEWPORTS), Z(0, 4 + 17 * 24), SLOT }, { C(DX_SET_SCISSORRECTS), Z(0, 4 + 16 * 16), 0 }, { C(DX_SET_SCISSORRECTS), Z(0, 4 + 17 * 16), SLOT },
	{ C(DX_DRAW), { 3, 0 }, 0 }, { C(DX_DRAW_INDEXED), { 3, 0, 0 }, 0 }, { C(DX_DRAW_INSTANCED), { 3, 1, 0, 0 }, 0 }, { C(DX_DRAW_INDEXED_INSTANCED), { 3, 1, 0, 0, 0 }, 0 }, { C(DX_DRAW_AUTO), { 0 }, 0 },
	{ C(DX_DISPATCH), { 65535, 1, 1 }, 0 }, { C(DX_DISPATCH), { 65536, 1, 1 }, VALUE }, { C(DX_DISPATCH), { 1, 65536, 1 }, VALUE }, { C(DX_DISPATCH), { 1, 1, 65536 }, VALUE },
	{ C(DX_DRAW_INDEXED_INSTANCED_INDIRECT), { BUF, 4076 }, 0 }, { C(DX_DRAW_INDEXED_INSTANCED_INDIRECT), { BUF, 4080 }, RANGE }, { C(DX_DRAW_INSTANCED_INDIRECT), { BUF, 4080 }, 0 }, { C(DX_DRAW_INSTANCED_INDIRECT), { BUF, 4084 }, RANGE },
	{ C(DX_DISPATCH_INDIRECT), { BUF, 4084 }, 0 }, { C(DX_DISPATCH_INDIRECT), { BUF, 4088 }, RANGE }, { C(DX_DISPATCH_INDIRECT), { BUF, 2 }, VALUE }, { C(DX_DISPATCH_INDIRECT), { TEX, 0 }, VALUE },
	{ C(DX_CLEAR_RENDERTARGET_VIEW), { 1, 0, 0, 0, 0 }, 0 }, { C(DX_CLEAR_RENDERTARGET_VIEW), { 9, 0, 0, 0, 0 }, ID }, { C(DX_CLEAR_DEPTHSTENCIL_VIEW), { 1, 1, 0 }, 0 }, { C(DX_CLEAR_DEPTHSTENCIL_VIEW), { 1, 9, 0 }, ID },
	{ C(DX_CLEAR_UA_VIEW_UINT), { 1, 0, 0, 0, 0 }, 0 }, { C(DX_CLEAR_UA_VIEW_UINT), { 9, 0, 0, 0, 0 }, ID }, { C(DX_CLEAR_UA_VIEW_FLOAT), { 1, 0, 0, 0, 0 }, 0 }, { C(DX_CLEAR_UA_VIEW_FLOAT), { 9, 0, 0, 0, 0 }, ID },
	{ C(DX_GENMIPS), { 1 }, 0 }, { C(DX_GENMIPS), { 9 }, ID }, { C(DX_PRED_COPY), { TEX, TEX }, 0 }, { C(DX_PRED_COPY), { TEX, 9 }, OBJ }, { C(DX_PRED_COPY), { 9, TEX }, OBJ },
	{ C(DX_PRED_COPY_REGION), { TEX, 11, VOL, 1, 0, 0, 0, 8, 8, 1, 0, 0, 3 }, 0 }, { C(DX_PRED_COPY_REGION), { TEX, 12, VOL, 1, 0, 0, 0, 8, 8, 1, 0, 0, 3 }, RANGE }, { C(DX_PRED_COPY_REGION), { TEX, 11, VOL, 2, 0, 0, 0, 1, 1, 1, 0, 0, 0 }, RANGE },
	{ C(DX_PRED_COPY_REGION), { TEX, 11, VOL, 1, 0, 0, 0, 8, 8, 1, 0, 0, 4 }, RANGE }, { C(DX_PRED_COPY_REGION), { TEX, 11, VOL, 1, 9, 0, 0, 8, 8, 1, 0, 0, 0 }, RANGE },
	{ C(DX_BUFFER_COPY), { BUF, SMALL, 4032, 0, 64 }, 0 }, { C(DX_BUFFER_COPY), { BUF, SMALL, 4033, 0, 64 }, RANGE }, { C(DX_BUFFER_COPY), { BUF, SMALL, 0, 1, 64 }, RANGE }, { C(DX_BUFFER_COPY), { TEX, SMALL, 0, 0, 4 }, VALUE }, { C(DX_BUFFER_COPY), { BUF, TEX, 0, 0, 4 }, VALUE },
	{ C(DX_RESOLVE_COPY), { TEX, 0, TEX, 3, RGBA }, 0 }, { C(DX_RESOLVE_COPY), { TEX, 12, TEX, 3, RGBA }, RANGE }, { C(DX_RESOLVE_COPY), { TEX, 0, TEX, 12, RGBA }, RANGE }, { C(DX_RESOLVE_COPY), { TEX, 0, TEX, 3, 0 }, VALUE },
	{ C(DX_UPDATE_SUBRESOURCE), { TEX, 5, 0, 0, 0, 16, 8, 1 }, 0 }, { C(DX_UPDATE_SUBRESOURCE), { TEX, 12, 0, 0, 0, 1, 1, 1 }, RANGE }, { C(DX_UPDATE_SUBRESOURCE), { TEX, 5, 0, 0, 0, 17, 8, 1 }, RANGE },
	{ C(DX_READBACK_SUBRESOURCE), { TEX, 11 }, 0 }, { C(DX_READBACK_SUBRESOURCE), { TEX, 12 }, RANGE }, { C(DX_INVALIDATE_SUBRESOURCE), { TEX, 11 }, 0 }, { C(DX_INVALIDATE_SUBRESOURCE), { TEX, 12 }, RANGE },
	{ C(DX_TRANSFER_FROM_BUFFER), { BUF, 2048, 64, 0, TEX, 2, 0, 0, 0, 16, 8, 1 }, 0 }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 3585, 64, 0, TEX, 2, 0, 0, 0, 16, 8, 1 }, RANGE }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, X, X, VOL, 0, 0, 0, 0, 16, 16, 8 }, RANGE },
	{ C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, 64, 1024, VOL, 0, 0, 0, 0, 16, 16, 5 }, RANGE }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, 64, 0, TEX, 12, 0, 0, 0, 1, 1, 1 }, RANGE }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, 64, 0, TEX, 0, 0, 0, 0, 1, 0, 1 }, VALUE }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, 64, 0, TEX, 0, 0, 0, 0, 0, 1, 1 }, VALUE }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, 64, 0, TEX, 0, 0, 0, 0, 1, 1, 0 }, VALUE },
	{ C(DX_TRANSFER_FROM_BUFFER), { TEX, 0, 64, 0, TEX, 0, 0, 0, 0, 1, 1, 1 }, VALUE }, { C(DX_TRANSFER_FROM_BUFFER), { BUF, 0, 0, 0, TEX, 0, 0, 0, 0, 65, 1, 1 }, RANGE },
	{ C(DX_TRANSFER_TO_BUFFER), { TEX, 2, 0, 0, 0, 16, 8, 1, BUF, 3584, 64, 0, 0 }, 0 }, { C(DX_TRANSFER_TO_BUFFER), { TEX, 2, 0, 0, 0, 16, 8, 1, BUF, 3585, 64, 0, 0 }, RANGE },
	{ C(DX_DESTROY_SHADERRESOURCE_VIEW), { 1 }, 0 }, { C(DX_DESTROY_SHADERRESOURCE_VIEW), { 1 }, ID }, { C(DX_DESTROY_RENDERTARGET_VIEW), { 1 }, 0 }, { C(DX_DESTROY_RENDERTARGET_VIEW), { 1 }, ID },
	{ C(DX_DESTROY_DEPTHSTENCIL_VIEW), { 1 }, 0 }, { C(DX_DESTROY_DEPTHSTENCIL_VIEW), { 1 }, ID }, { C(DX_DESTROY_UA_VIEW), { 1 }, 0 }, { C(DX_DESTROY_UA_VIEW), { 1 }, ID }, { C(DX_DESTROY_ELEMENTLAYOUT), { 1 }, 0 }, { C(DX_DESTROY_ELEMENTLAYOUT), { 1 }, ID },
	{ C(DX_DESTROY_BLEND_STATE), { 1 }, 0 }, { C(DX_DESTROY_BLEND_STATE), { 1 }, ID }, { C(DX_DESTROY_DEPTHSTENCIL_STATE), { 1 }, 0 }, { C(DX_DESTROY_DEPTHSTENCIL_STATE), { 1 }, ID }, { C(DX_DESTROY_RASTERIZER_STATE), { 1 }, 0 }, { C(DX_DESTROY_RASTERIZER_STATE), { 1 }, ID },
	{ C(DX_DESTROY_SAMPLER_STATE), { 1 }, 0 }, { C(DX_DESTROY_SAMPLER_STATE), { 1 }, ID }, { C(DX_DESTROY_SHADER), { 1 }, 0 }, { C(DX_DESTROY_SHADER), { 1 }, ID }, { C(DX_DESTROY_QUERY), { 1 }, 0 }, { C(DX_DESTROY_QUERY), { 1 }, ID },
	{ C(DEFINE_GB_MOB64), { 0, 0, 0, 0, 0 }, CMD }, { C(DX_DEFINE_CONTEXT), { 9 }, CMD }, { C(DX_BIND_CONTEXT), { 9, 0, 0 }, CMD }, { C(DX_SET_COTABLE), { 9, 0, 0, 0 }, CMD }, { C(DEFINE_GB_SURFACE_V4), Z(1, 64), CMD }, { C(BIND_GB_SURFACE), { 7, 0 }, CMD },
	{ C(DX_SET_PREDICATION), { 1, 0 }, CMD }, { C(DX_SET_SOTARGETS), { 0 }, CMD }, { C(DESTROY_GB_SURFACE), { 7 }, CMD }, { C(DESTROY_GB_MOB), { 50 }, CMD }, { 0, { 0 }, CMD }, { X, { 0 }, CMD }, { SVGA_CMD_FENCE, { 0 }, CMD },
};

static bool same(const std::vector<S3Slot> &a, const std::vector<S3Slot> &b)
{
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (a[i].o != b[i].o || a[i].a != b[i].a || a[i].b != b[i].b) return false;
	return true;
}
int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 4096);      // the leak checker ends the program without writing out what printf still holds
	{	// 1. every line of the table, each with lengths that are wrong
		Rig r; std::set<uint32_t> good, wrong;
		for (auto &k : cases) {
			if (!k.why) {
				V s;
				if (k.cmd != C(DX_SET_SHADER_RESOURCES) && k.cmd != C(DX_SET_SAMPLERS) && k.cmd != C(DX_SET_RENDERTARGETS) && k.cmd != C(DX_SET_UA_VIEWS) && k.cmd != C(DX_SET_CS_UA_VIEWS)) {
					s = k.w; s.pop_back();
					CHECK(!r.run(k.cmd, s) && r.e.why == ANSVGA_WHY_SIZE, "%u one word short: why %u", k.cmd, r.e.why);
					s = k.w; s.push_back(0);
					CHECK(!r.run(k.cmd, s) && r.e.why == ANSVGA_WHY_SIZE, "%u one word long: why %u", k.cmd, r.e.why);
				}
			}
			const bool ok = r.run(k.cmd, k.w);
			CHECK(ok == !k.why && (ok || (r.e.why == k.why && r.e.cmd == k.cmd && r.e.at == 0)), "line %zu, command %u: %s, why %u, wanted %u", (size_t)(&k - &cases[0]), k.cmd, ok ? "let through" : "refused", r.e.why, k.why);
			(k.why ? wrong : good).insert(k.cmd);
			r.counts();
		}
		int let = 0;
		for (uint32_t cmd = 1000; cmd < 1400; cmd++) { r.run(cmd, {}); if (r.e.why != CMD) { let++; CHECK(good.count(cmd), "%u let through and has no right line", cmd); CHECK(r.e.why == ANSVGA_WHY_SIZE, "%u empty: why %u", cmd, r.e.why); } r.e.why = 0; }
		printf("%d commands let through, %zu with a right line, %zu lines\n", let, good.size(), cases.size());
	}
	{	// 2. handles become the card's numbers, in the copy
		Rig r; V o;
		CHECK(r.run(C(UPDATE_GB_SURFACE), { TEX }, &o) && o[2] == 8, "sid %u", o[2]);
		r.run(C(DX_DEFINE_SHADER), { 1, 1, 64 });
		CHECK(r.run(C(DX_BIND_SHADER), { CTX, 1, BO, 0 }, &o) && o[2] == 9 && o[4] == 50, "cid %u mob %u", o[2], o[4]);
		CHECK(r.run(C(READBACK_GB_SURFACE), { BUF }) && r.host.h[S3_BO][BO]->seq == r.n, "the memory of a surface has the number of the last use");
	}
	{	// 3. the frame of a stream
		Rig r; V a = { C(DX_DRAW), 8, 3, 0, C(DX_DRAW) };
		CHECK(!r.raw(a) && r.e.at == 16 && r.e.why == ANSVGA_WHY_SIZE, "half a head");
		a = { C(DX_DRAW), 0xfffffff8, 3, 0 }; CHECK(!r.raw(a) && r.e.why == ANSVGA_WHY_SIZE, "length over the end");
		a = { C(DX_DRAW), 12, 3, 0 }; CHECK(!r.raw(a) && r.e.why == ANSVGA_WHY_SIZE, "one word over the end");
		a = { C(DX_SET_VIEWPORTS), 6, 0, 0 }; CHECK(!r.raw(a) && r.e.why == ANSVGA_WHY_SIZE, "odd length");
		a = { 0xffff }; CHECK(!r.raw(a) && r.e.why == ANSVGA_WHY_SIZE, "one word");
		a = { 0xffff, 2, 0 }; CHECK(!r.raw(a) && r.e.why == ANSVGA_WHY_SIZE, "odd length, unknown command");
		a = { C(DX_SET_SHADER_RESOURCES), 12, 0, 1 }; CHECK(!r.raw(a) && r.e.why == ANSVGA_WHY_SIZE, "a list over the end");
		a = {}; CHECK(r.raw(a), "empty");
		a = { C(DX_DRAW), 8, 3, 0 }; CHECK(!r.raw(a, false) && r.e.why == OBJ, "a draw without a context");
		a = { C(UPDATE_GB_SURFACE), 4, TEX }; CHECK(r.raw(a, false), "a surface command without a context");
		Rig q(card(16, 15, 0)); CHECK(!q.run(C(INTRA_SURFACE_COPY), { TEX, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0 }) && q.e.why == CMD, "a card without that command");
	}
	{	// 3b. the places are those of the card, not the headers'
		Rig big(card(32, 16)), small(card(4, 2, 0, 3));
		CHECK(big.run(C(DX_SET_VERTEX_BUFFERS), { 31, BUF, 16, 0 }) && big.run(C(DX_SET_SINGLE_CONSTANT_BUFFER), { 15, 1, BUF, 0, 16 }), "a card with more places");
		CHECK(small.run(C(DX_SET_VERTEX_BUFFERS), { 3, BUF, 16, 0 }) && small.run(C(DX_SET_SINGLE_CONSTANT_BUFFER), { 1, 1, BUF, 0, 16 }) && small.run(C(DX_SET_RENDERTARGETS), { X, X, X, X }), "a small card");
		const Case over[] = { { C(DX_SET_VERTEX_BUFFERS), { 4, BUF, 16, 0 }, 0 }, { C(DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE), { 4, 0, 0, 0 }, 0 }, { C(DX_SET_SINGLE_CONSTANT_BUFFER), { 2, 1, BUF, 0, 16 }, 0 },
			{ C(DX_SET_RENDERTARGETS), { X, X, X, X, X }, 0 }, { C(DX_DEFINE_ELEMENTLAYOUT), { 1, 4, 0, RGBA, 0, 0, 0 }, 0 } };
		for (auto &k : over) CHECK(!small.run(k.cmd, k.w) && small.e.why == SLOT, "%u over a small card's places", k.cmd);
	}
	{	// 4. a surface lives as long as a view or a place has it
		Rig r;
		r.run(C(DX_DEFINE_SHADERRESOURCE_VIEW), { 1, TEX, RGBA, D2, 0, 0, 1, 1 });
		r.run(C(DX_SET_SHADER_RESOURCES), { 0, 2, 1 });
		r.run(C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 1, BUF, 0, 256 });
		S3Obj *t = r.host.h[S3_SURFACE][TEX], *b = r.host.h[S3_SURFACE][BUF], *m = r.host.h[S3_BO][BO];
		r.drop(S3_SURFACE, TEX); r.drop(S3_SURFACE, BUF); r.drop(S3_BO, BO);
		CHECK(r.host.alive.count(t) && r.host.alive.count(b) && r.host.alive.count(m), "gone while in use");
		CHECK(!r.run(C(UPDATE_GB_SURFACE), { TEX }) && r.e.why == OBJ, "its handle is gone");
		r.run(C(DX_DESTROY_SHADERRESOURCE_VIEW), { 1 }); CHECK(r.host.alive.count(t), "gone while bound");
		r.run(C(DX_SET_SHADER_RESOURCES), { 0, 2, X }); CHECK(!r.host.alive.count(t), "kept without a holder");
		r.run(C(DX_SET_SINGLE_CONSTANT_BUFFER), { 0, 1, X, 0, 0 }); CHECK(!r.host.alive.count(b) && !r.host.alive.count(m), "buffer or its memory kept");
	}
	{	// 4b. an id defined again: the place keeps the old surface, the id has the new one
		Rig r;
		r.run(C(DX_DEFINE_SHADERRESOURCE_VIEW), { 1, TEX, RGBA, D2, 0, 0, 1, 1 }); r.run(C(DX_SET_SHADER_RESOURCES), { 0, 2, 1 });
		CHECK(r.run(C(DX_DEFINE_SHADERRESOURCE_VIEW), { 1, VOL, RGBA, D3, 0, 0, 1, 1 }), "defined again"); r.counts();
		S3Obj *t = r.host.h[S3_SURFACE][TEX], *v = r.host.h[S3_SURFACE][VOL]; r.drop(S3_SURFACE, TEX); r.drop(S3_SURFACE, VOL);
		CHECK(r.host.alive.count(t) && r.host.alive.count(v), "gone while bound or in a view");
		r.run(C(DX_SET_SHADER_RESOURCES), { 0, 2, 1 }); CHECK(!r.host.alive.count(t) && r.host.alive.count(v), "the old one goes with its place");
	}
	{	// 5. a new code for a shader that is set: the old memory goes, the new one stays
		Rig r; r.host.add(S3_BO, 201, 51, 0, 0, 0, 0, 0, 0, 4096);
		r.run(C(DX_DEFINE_SHADER), { 1, 1, 64 }); r.run(C(DX_BIND_SHADER), { CTX, 1, BO, 0 }); r.run(C(DX_SET_SHADER), { 1, 1 });
		CHECK(r.run(C(DX_BIND_SHADER), { CTX, 1, 201, 0 }), "bind again");
		S3Obj *m = r.host.h[S3_BO][201]; r.drop(S3_BO, 201); r.run(C(DX_DESTROY_SHADER), { 1 });
		CHECK(r.host.alive.count(m), "the set shader's memory is gone"); r.counts();
	}
	{	// 6. limits: the journal and memory
		Rig r; V big;
		for (int i = 0; i < 257; i++) { big.insert(big.end(), { C(DX_SET_SHADER_RESOURCES), 8 + 128 * 4, 0, 1 }); big.insert(big.end(), 128, X); }
		CHECK(!r.raw(big) && r.e.why == ANSVGA_WHY_LIMIT, "too many changes"); r.counts();
		r.host.allocsLeft = 0;
		CHECK(!r.run(C(DX_DEFINE_RASTERIZER_STATE), ZZ(1, SVGA3dCmdDXDefineRasterizerState)) && r.e.why == ANSVGA_WHY_LIMIT, "no memory");
		r.host.allocsLeft = -1;
		CHECK(r.run(C(DX_DEFINE_RASTERIZER_STATE), ZZ(1, SVGA3dCmdDXDefineRasterizerState)) && r.x.need[T_RASTER] == 2, "after it, need %u", r.x.need[T_RASTER]);
	}
	{	// 7. sizes of surfaces
		auto b = [](uint64_t fl, uint32_t f, uint32_t w, uint32_t h, uint32_t d, uint32_t m, uint32_t a, uint32_t s, uint32_t st, uint64_t max = 1u << 30) {
			ansvga_surface_create c{}; c.flags = fl; c.format = f; c.width = w; c.height = h; c.depth = d; c.mip_levels = m; c.array_size = a; c.samples = s; c.byte_stride = st; S3Limits l = card(); l.surface = max; return s3SurfaceBytes(c, l); };
		struct { uint64_t got, want; } t[] = {
			{ b(0, RGBA, 64, 32, 1, 3, 4, 0, 0), 43008 }, { b(0, RGBA, 16, 16, 8, 2, 1, 1, 0), 9216 }, { b(0, SVGA3D_BC1_UNORM, 30, 30, 1, 1, 1, 1, 0), 512 }, { b(0, RGBA, 8, 8, 1, 1, 1, 4, 0), 1024 },
			{ b(0, SVGA3D_BUFFER, 4096, 1, 1, 1, 1, 1, 16), 4096 }, { b(0, SVGA3D_BUFFER, 4096, 2, 1, 1, 1, 1, 0), 0 }, { b(0, SVGA3D_BUFFER, 4096, 1, 1, 1, 1, 1, 6), 0 }, { b(0, SVGA3D_BUFFER, 4096, 1, 1, 1, 1, 1, 2052), 0 },
			{ b(0, SVGA3D_BUFFER, 4096, 1, 1, 1, 1, 1, 0, 4095), 0 }, { b(0, 0, 8, 8, 1, 1, 1, 1, 0), 0 }, { b(0, X, 8, 8, 1, 1, 1, 1, 0), 0 }, { b(0, RGBA, 0, 8, 1, 1, 1, 1, 0), 0 }, { b(0, RGBA, 16385, 8, 1, 1, 1, 1, 0), 0 },
			{ b(0, RGBA, 8, 16385, 1, 1, 1, 1, 0), 0 }, { b(0, RGBA, 8, 8, 2049, 1, 1, 1, 0), 0 }, { b(0, RGBA, 8, 8, 1, 1, 2049, 1, 0), 0 }, { b(0, RGBA, 8, 8, 1, 5, 1, 1, 0), 0 }, { b(0, RGBA, 8, 8, 2, 1, 2, 1, 0), 0 },
			{ b(0, RGBA, 8, 8, 1, 2, 1, 4, 0), 0 }, { b(0, RGBA, 8, 8, 1, 1, 1, 3, 0), 0 }, { b(0, RGBA, 8, 8, 1, 1, 1, 1, 4), 0 }, { b(SVGA3D_SURFACE_CUBEMAP, RGBA, 8, 8, 1, 1, 5, 1, 0), 0 }, { b(SVGA3D_SURFACE_CUBEMAP, RGBA, 8, 8, 1, 1, 6, 1, 0), 1536 },
			{ b(SVGA3D_SURFACE_SCREENTARGET, RGBA, 8, 8, 1, 1, 1, 1, 0), 0 }, { b(1ull << 63, RGBA, 8, 8, 1, 1, 1, 1, 0), 0 }, { b(0, RGBA, 16384, 16384, 2048, 1, 1, 8, 0), 0 }, { b(0, RGBA, 16384, 16384, 1, 1, 1, 1, 0), 1u << 30 }, { b(0, RGBA, 16384, 16384, 1, 2, 1, 1, 0), 0 } };
		CHECK(b(0, SVGA3D_BUFFER, 65536, 1, 1, 1, 1, 1, 0) == 65536 && !b(SVGA3D_SURFACE_CUBEMAP, SVGA3D_BUFFER, 65536, 1, 1, 1, 1, 1, 0), "a buffer with six faces: the card counts six times its bytes");
		for (int i = 0; i < 64; i++) {                    // every flag by its place in VMware's header: these pass, all others are refused
			bool may = false; for (int k : { 0, 1, 2, 3, 4, 5, 6, 7, 15, 18, 19, 20, 21, 22, 23, 24, 25, 26, 30, 32, 33, 34, 36, 37, 38, 39 }) may |= k == i;
			CHECK(!!b(1ull << i, RGBA, 8, 8, 1, 1, 6, 1, 0) == may, "flag %d", i);
		}
		ansvga_surface_create c{}; c.format = RGBA; c.width = c.height = 64; c.depth = 1; c.mip_levels = c.array_size = 1; S3Limits l = card(); l.tex = 63; l.volume = 1;
		CHECK(!s3SurfaceBytes(c, l), "wider than the card's textures"); c.width = 1; CHECK(!s3SurfaceBytes(c, l), "higher"); c.height = 1; c.depth = 2; CHECK(!s3SurfaceBytes(c, l), "deeper"); c.depth = 1; CHECK(s3SurfaceBytes(c, l) == 4, "within");
		for (auto &i : t) CHECK(i.got == i.want, "surface line %zu: %llu, wanted %llu", (size_t)(&i - t), (unsigned long long)i.got, (unsigned long long)i.want);
	}
	{	// 8. random streams out of the table's lines, words changed at random, objects made and dropped between them
		std::mt19937 g(20261227); long let = 0, refused = 0, back = 0;
		const int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 300;
		for (int round = 0; round < rounds; round++) {
			Rig r;
			for (int s = 0; s < 60; s++) {
				V w;
				for (uint32_t k = g() % 8 + 1; k--;) {
					const Case &c = cases[g() % cases.size()]; V b = c.w;
					if (c.why && g() % 4) continue;
					if (!(g() % 12)) b[g() % b.size()] = g() % 3 ? g() % 40 : g();
					w.insert(w.end(), { c.cmd, (uint32_t)b.size() * 4 }); w.insert(w.end(), b.begin(), b.end());
				}
				if (!(g() % 30) && !w.empty()) w[g() % w.size()] = g();
				if (!(g() % 10)) r.host.allocsLeft = g() % 2; else r.host.allocsLeft = -1;
				auto before = r.slots(); auto alive = r.host.alive;
				if (!(g() % 3)) {	// right, but the queue is full: nothing of it stays, and the same stream goes through later
					V copy = w; const long left = r.host.allocsLeft;
					if (r.c.stream(&r.x, copy.data(), (uint32_t)copy.size() * 4, ++r.n, &r.e)) {
						r.c.rollback(); back++;
						auto after = r.slots();
						if (before.size() == after.size()) CHECK(same(before, after), "a stream that was not sent changed a slot");
						CHECK(r.host.alive == alive, "a stream that was not sent ended an object");
						r.counts(); r.c.commit(); r.c.rollback(); r.counts();        // nothing left over for either
						if (left < 0) { V again = w; CHECK(r.c.stream(&r.x, again.data(), (uint32_t)again.size() * 4, ++r.n, &r.e) && again == copy, "not the same the second time"); r.c.rollback(); }
					}
				}
				if (r.raw(w)) let++;
				else {
					refused++;
					CHECK(r.host.alive == alive, "a refused stream ended an object");
					auto after = r.slots();
					if (before.size() == after.size()) CHECK(same(before, after), "a refused stream changed a slot");
				}
				r.counts();
				if (!(g() % 25)) { uint32_t h = BUF + g() % 5; if (r.host.h[S3_SURFACE].count(h)) r.drop(S3_SURFACE, h); }
				if (!(g() % 40) && r.host.h[S3_BO].count(BO)) r.drop(S3_BO, BO);
			}
		}
		printf("random streams: %ld let through, %ld refused, %ld taken back\n", let, refused, back);
		CHECK(let > rounds * 3 && refused > rounds * 3 && back > rounds, "one side is hardly tested");
	}
	printf(fails ? "%d FAILED\n" : "svga3d_check: all good\n", fails);
	return fails != 0;
}
