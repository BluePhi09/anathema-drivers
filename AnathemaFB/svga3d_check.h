// What a program may send to VMware's 3D card: its objects, the state of its contexts, and the check of every command of a stream.
// No kernel code: svga3d_check_test.cpp runs the same on the build machine. The caller has copied the stream from the program ONCE;
// it is checked and its handles are replaced in that copy, which then goes to the card. A refused stream changes nothing.
// Why bindings and views hold their surface: the card names surfaces by number. A number that goes to another program while an old
// view still has it would show that program's pictures. Names of commands: VMware's headers in svga_include ("GPL-2.0 OR MIT", as MIT).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <string.h>
#include "svga_include/svga_reg.h"
#include "svga_include/svga3d_reg.h"
#include "svga_include/svga3d_surfacedefs.h"
#include "AnathemaSVGA3D.h"

enum S3Kind : uint32_t { S3_BO = 1, S3_SURFACE = 2, S3_MARK = 3 };
struct S3Obj {
	uint32_t refs, kind, id;             // id: the card's number
	uint32_t format, w, h, d, mips, layers;
	uint64_t bytes, seq;                 // seq: the last submit that names it
	S3Obj *bo;                           // a surface's memory
};
struct S3Slot { S3Obj *o; uint32_t a, b; };
enum S3Table { T_SRV, T_RTV, T_DSV, T_UAV, T_LAYOUT, T_BLEND, T_DEPTH, T_RASTER, T_SAMPLER, T_SHADER, T_QUERY, T_COUNT };
enum { S3_PAGE = 256, S3_PAGES = 64, S3_JOURNAL = 32768 };
static inline uint32_t s3Limit(uint32_t t)
{
	return t <= T_UAV ? ANSVGA_MAX_VIEWS : t == T_SHADER ? ANSVGA_MAX_SHADERS : t == T_QUERY ? ANSVGA_MAX_QUERIES : ANSVGA_MAX_STATES;
}
struct S3Ctx {
	uint32_t handle, id;                 // the program's and the card's number
	uint32_t need[T_COUNT];              // entries the card's tables must have
	S3Slot *page[T_COUNT][S3_PAGES];
	S3Slot cb[6][SVGA3D_DX_MAX_CONSTBUFFERS], srv[6][SVGA3D_DX_MAX_SRVIEWS], shader[6];
	S3Slot vb[SVGA3D_DX_MAX_VERTEXBUFFERS], ib, rtv[SVGA3D_DX_MAX_RENDER_TARGETS], dsv, uav[SVGA3D_DX11_1_MAX_UAVIEWS], csuav[SVGA3D_DX11_1_MAX_UAVIEWS];
};
struct S3Undo { S3Slot *s; S3Slot was; };
struct S3Error { uint32_t at, cmd, why; };

// What THIS card allows, as it reports at start (devcaps, registers). The numbers in the headers only size our arrays: they cap a report,
// they never stand in for one. VMware Workstation 26 says 16 vertex buffers and 15 constant buffers, not the headers' 32 and 16.
struct S3Report { uint32_t caps2, mobMax, memoryKB, suggestedKB; };   // registers 59, 57, 76, 51
struct S3Limits { uint32_t caps2, vb, cb, rt, tex, volume, contexts, surfaces; uint64_t surface, memory; };
// cap(i): devcap i. false: the card is gone (all ones) or doesn't say what it can: no 3D.
template <class Cap> static inline bool s3Limits(const S3Report &r, Cap cap, S3Limits *l)
{
	auto top = [&cap](uint32_t i, uint32_t most) { const uint32_t v = cap(i); return v == ~0u ? 0 : v < most ? v : most; };
	*l = {};
	if (r.caps2 == ~0u || !r.mobMax || r.mobMax == ~0u || top(SVGA3D_DEVCAP_3D, 1) != 1 || top(SVGA3D_DEVCAP_DXCONTEXT, 1) != 1) return false;
	const uint32_t kb = r.memoryKB && r.memoryKB != ~0u ? r.memoryKB : r.suggestedKB;
	if (!kb || kb == ~0u) return false;
	const uint32_t w = top(SVGA3D_DEVCAP_MAX_TEXTURE_WIDTH, 16384), h = top(SVGA3D_DEVCAP_MAX_TEXTURE_HEIGHT, 16384);
	l->caps2 = r.caps2;
	l->vb = top(SVGA3D_DEVCAP_DX_MAX_VERTEXBUFFERS, SVGA3D_DX_MAX_VERTEXBUFFERS);
	l->cb = top(SVGA3D_DEVCAP_DX_MAX_CONSTANT_BUFFERS, SVGA3D_DX_MAX_CONSTBUFFERS);
	l->rt = top(SVGA3D_DEVCAP_MAX_SIMULTANEOUS_RENDER_TARGETS, SVGA3D_DX_MAX_RENDER_TARGETS);
	l->tex = w < h ? w : h;
	l->volume = top(SVGA3D_DEVCAP_MAX_VOLUME_EXTENT, 2048);
	l->contexts = top(SVGA3D_DEVCAP_MAX_CONTEXT_IDS, 65536);
	l->surfaces = top(SVGA3D_DEVCAP_MAX_SURFACE_IDS, 65536);
	l->memory = (uint64_t)kb << 10;
	// Measured on the real card: a surface has to be SMALLER than half the graphics memory (256 MB: 64 MB works, 128 MB reads as empty
	// and nothing reports an error; 1 GB: 256 MB works, 512 MB does not). So it is refused here, the card would not say it.
	l->surface = l->memory / 2 - 1 < r.mobMax ? l->memory / 2 - 1 : r.mobMax;
	return l->vb && l->cb && l->rt && l->tex && l->volume && l->contexts && l->surfaces;
}

// Bytes of a surface in memory, 0: not allowed. All sums in 64 bits; the largest result is far below 2^63 (16384^2 * 2048 * 16 * 8 * 2).
static inline const SVGA3dSurfaceDesc *s3Format(uint32_t f)
{
	const uint32_t n = sizeof(g_SVGA3dSurfaceDescs) / sizeof(g_SVGA3dSurfaceDescs[0]);
	return f && f < n && g_SVGA3dSurfaceDescs[f].bytesPerBlock ? &g_SVGA3dSurfaceDescs[f] : nullptr;
}
static inline uint32_t s3Level(uint32_t v, uint32_t mip) { return mip < 32 && v >> mip ? v >> mip : 1; }
static const uint64_t kS3Flags = SVGA3D_SURFACE_CUBEMAP | SVGA3D_SURFACE_HINT_STATIC | SVGA3D_SURFACE_HINT_DYNAMIC | SVGA3D_SURFACE_HINT_INDEXBUFFER |
	SVGA3D_SURFACE_HINT_VERTEXBUFFER | SVGA3D_SURFACE_HINT_TEXTURE | SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_DEPTHSTENCIL |
	SVGA3D_SURFACE_BIND_VERTEX_BUFFER | SVGA3D_SURFACE_BIND_INDEX_BUFFER | SVGA3D_SURFACE_BIND_CONSTANT_BUFFER | SVGA3D_SURFACE_BIND_SHADER_RESOURCE |
	SVGA3D_SURFACE_BIND_RENDER_TARGET | SVGA3D_SURFACE_BIND_DEPTH_STENCIL | SVGA3D_SURFACE_BIND_UAVIEW | SVGA3D_SURFACE_BIND_RAW_VIEWS |
	SVGA3D_SURFACE_BUFFER_STRUCTURED | SVGA3D_SURFACE_DRAWINDIRECT_ARGS | SVGA3D_SURFACE_RESOURCE_CLAMP | SVGA3D_SURFACE_ARRAY |
	SVGA3D_SURFACE_MULTISAMPLE | SVGA3D_SURFACE_1D | SVGA3D_SURFACE_VOLUME | SVGA3D_SURFACE_BIND_STREAM_OUTPUT |
	SVGA3D_SURFACE_TRANSFER_FROM_BUFFER | SVGA3D_SURFACE_TRANSFER_TO_BUFFER;
static inline uint64_t s3SurfaceBytes(const ansvga_surface_create &c, const S3Limits &lim)
{
	const SVGA3dSurfaceDesc *f = s3Format(c.format);
	if (!f || (c.flags & ~kS3Flags) || c.pad || !c.width || !c.height || !c.depth || !c.mip_levels || !c.array_size) return 0;
	const uint32_t samples = c.samples ? c.samples : 1;
	if (samples != 1 && samples != 2 && samples != 4 && samples != 8) return 0;
	if (c.format == SVGA3D_BUFFER) {
		if (c.flags & SVGA3D_SURFACE_CUBEMAP) return 0;       // the card would count six faces
		if (c.height != 1 || c.depth != 1 || c.mip_levels != 1 || c.array_size != 1 || samples != 1 || c.byte_stride > 2048 || (c.byte_stride & 3)) return 0;
		return c.width <= lim.surface ? c.width : 0;
	}
	if (c.width > lim.tex || c.height > lim.tex || c.depth > lim.volume || c.array_size > 2048 || c.mip_levels > 15 || c.byte_stride) return 0;
	if ((c.depth > 1 && c.array_size > 1) || (samples > 1 && c.mip_levels > 1) || ((c.flags & SVGA3D_SURFACE_CUBEMAP) && c.array_size % 6)) return 0;
	const uint32_t most = c.width > c.height ? (c.width > c.depth ? c.width : c.depth) : (c.height > c.depth ? c.height : c.depth);
	if (!(most >> (c.mip_levels - 1))) return 0;
	uint64_t sum = 0;
	for (uint32_t m = 0; m < c.mip_levels; m++) {
		const uint64_t bw = f->blockSize.width, bh = f->blockSize.height, bd = f->blockSize.depth;
		sum += (s3Level(c.width, m) + bw - 1) / bw * ((s3Level(c.height, m) + bh - 1) / bh) * ((s3Level(c.depth, m) + bd - 1) / bd) * f->bytesPerBlock;
	}
	sum *= (uint64_t)c.array_size * samples;
	return sum <= lim.surface ? sum : 0;
}

// seq is set also by a stream that is refused afterwards: wait for the smaller of it and the last number really sent.
// An object that dies was perhaps bound long before the last stream: its card number is free only after the LAST number sent.
// Host: S3Obj *find(kind, handle); void *alloc(bytes) (zeroed, may fail); void release(void *, bytes); void dead(S3Obj *) (refs reached 0)
template <class Host> struct S3Check {
	Host &host;
	S3Ctx *x = nullptr;
	S3Undo *undo;                        // S3_JOURNAL places, one stream at a time
	const S3Limits lim;
	uint32_t undos = 0, why = 0;
	uint64_t seq = 0;
	S3Obj mark;                          // what stands in a slot that is defined and has no object
	S3Check(Host &h, S3Undo *u, const S3Limits &l) : host(h), undo(u), lim(l), mark() { mark.refs = 1; mark.kind = S3_MARK; }

	void ref(S3Obj *o) { if (o && o != &mark) o->refs++; }
	void unref(S3Obj *o)
	{
		while (o && o != &mark && !--o->refs) { S3Obj *bo = o->bo; host.dead(o); o = bo; }
	}
	// what a program wrote where the headers have an enum: read as a number, any value may stand there
	static uint32_t word(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
	bool no(uint32_t w) { why = w; return false; }
	bool set(S3Slot *s, S3Obj *o, uint32_t a = 0, uint32_t b = 0)
	{
		if (undos >= S3_JOURNAL) return no(ANSVGA_WHY_LIMIT);
		undo[undos++] = { s, *s };
		ref(o);
		*s = { o, a, b };
		return true;
	}
	S3Obj *use(uint32_t kind, uint32_t &handle)      // handle -> the card's number, in the copy
	{
		S3Obj *o = host.find(kind, handle);
		if (!o) { no(ANSVGA_WHY_OBJECT); return nullptr; }
		handle = o->id;
		o->seq = seq;
		if (o->bo) o->bo->seq = seq;
		return o;
	}
	bool useOrNone(uint32_t kind, uint32_t &handle, S3Obj **o) { *o = nullptr; return handle == ANSVGA_INVALID || (*o = use(kind, handle)); }
	S3Slot *at(uint32_t t, uint32_t id) { return id < s3Limit(t) && x->page[t][id / S3_PAGE] ? &x->page[t][id / S3_PAGE][id % S3_PAGE] : nullptr; }
	S3Slot *known(uint32_t t, uint32_t id) { S3Slot *s = at(t, id); if (s && s->o) return s; no(ANSVGA_WHY_ID); return nullptr; }
	// an id that exists is replaced, as on the card; places that have the old view keep its surface
	bool define(uint32_t t, uint32_t id, S3Obj *o, uint32_t a = 0, uint32_t b = 0)
	{
		if (id >= s3Limit(t)) return no(ANSVGA_WHY_ID);
		S3Slot *&p = x->page[t][id / S3_PAGE];
		if (!p && !(p = (S3Slot *)host.alloc(S3_PAGE * sizeof(S3Slot)))) return no(ANSVGA_WHY_LIMIT);
		S3Slot *s = &p[id % S3_PAGE];
		if (id >= x->need[t]) x->need[t] = id + 1;
		return set(s, o, a, b);
	}
	bool forget(uint32_t t, uint32_t id) { S3Slot *s = known(t, id); return s && set(s, nullptr); }
	bool idOrNone(uint32_t t, uint32_t id) { return id == ANSVGA_INVALID || known(t, id); }
	// views into places: each place holds the view's surface
	bool views(uint32_t t, S3Slot *place, uint32_t room, uint32_t first, const uint32_t *id, uint32_t n)
	{
		if (first > room || n > room - first) return no(ANSVGA_WHY_SLOT);
		for (uint32_t i = 0; i < n; i++) {
			S3Slot *v = nullptr;
			if (id[i] != ANSVGA_INVALID && !(v = known(t, id[i]))) return false;
			if (v) v->o->seq = seq;
			if (!set(&place[first + i], v ? v->o : nullptr, id[i])) return false;
		}
		return true;
	}
	bool stage(uint32_t type) { return (type >= SVGA3D_SHADERTYPE_VS && type <= SVGA3D_SHADERTYPE_CS) || no(ANSVGA_WHY_SLOT); }
	bool range(const S3Obj *o, uint64_t off, uint64_t len) { return (off <= o->bytes && len <= o->bytes - off) || no(ANSVGA_WHY_RANGE); }
	bool buffer(const S3Obj *o) { return o->format == SVGA3D_BUFFER || no(ANSVGA_WHY_VALUE); }
	bool image(const S3Obj *o, uint32_t mip, uint32_t layer) { return (mip < o->mips && layer < o->layers) || no(ANSVGA_WHY_RANGE); }
	bool sub(const S3Obj *o, uint32_t n) { return image(o, n % o->mips, n / o->mips); }
	bool box(const S3Obj *o, uint32_t mip, uint32_t px, uint32_t py, uint32_t pz, uint32_t w, uint32_t h, uint32_t d)
	{
		const SVGA3dSurfaceDesc *f = s3Format(o->format);
		auto in = [](uint64_t p, uint64_t n, uint64_t size, uint64_t block) { return p + n <= (size + block - 1) / block * block; };
		return (in(px, w, s3Level(o->w, mip), f->blockSize.width) && in(py, h, s3Level(o->h, mip), f->blockSize.height) &&
		        in(pz, d, s3Level(o->d, mip), f->blockSize.depth)) || no(ANSVGA_WHY_RANGE);
	}
	bool elements(const S3Obj *o, uint32_t format, uint32_t first, uint32_t n)
	{
		// a view of a structured buffer counts in strides, which this does not know: there the card itself bounds the view
		const SVGA3dSurfaceDesc *f = s3Format(format);
		const uint64_t size = f ? f->bytesPerBlock : 1;
		return range(o, first * size, n * size);
	}
	bool view(uint32_t t, uint32_t id, uint32_t &sid, uint32_t format, uint32_t dim, uint32_t a, uint32_t b, uint32_t c, uint32_t e)
	{	// buffers: a first, b count; others: a mip, b first layer, c mips, e layers
		if (!format || format >= SVGA3D_FORMAT_MAX || !dim || dim >= SVGA3D_RESOURCE_TYPE_MAX) return no(ANSVGA_WHY_VALUE);
		S3Obj *o = use(S3_SURFACE, sid);
		if (!o) return false;
		const bool buf = dim == SVGA3D_RESOURCE_BUFFER || dim == SVGA3D_RESOURCE_BUFFEREX;
		if (buf != (o->format == SVGA3D_BUFFER)) return no(ANSVGA_WHY_VALUE);
		if (buf) return elements(o, format, a, b) && define(t, id, o);
		const uint32_t layers = o->d > 1 ? s3Level(o->d, a) : o->layers;
		if (c == ~0u && a < o->mips) c = o->mips - a;            // "all from here", as Direct3D has it
		if (e == ~0u && b < layers) e = layers - b;
		if (!c || !e || a >= o->mips || c > o->mips - a || b >= layers || e > layers - b) return no(ANSVGA_WHY_RANGE);
		return define(t, id, o);
	}
	template <class T> T *body(uint32_t *p, uint32_t len) { if (len == sizeof(T)) return (T *)p; no(ANSVGA_WHY_SIZE); return nullptr; }
	// a head and n entries of `unit` bytes behind it
	template <class T> T *open(uint32_t *p, uint32_t len, uint32_t unit, uint32_t *n)
	{
		if (len < sizeof(T) || (len - sizeof(T)) % unit) { no(ANSVGA_WHY_SIZE); return nullptr; }
		*n = (uint32_t)((len - sizeof(T)) / unit);
		return (T *)p;
	}
	bool constOffset(uint32_t st, uint32_t *p, uint32_t len)
	{
		auto *c = body<SVGA3dCmdDXSetConstantBufferOffset>(p, len);
		if (!c) return false;
		if (c->slot >= lim.cb) return no(ANSVGA_WHY_SLOT);
		S3Slot *s = &x->cb[st - 1][c->slot];
		if (!s->o) return no(ANSVGA_WHY_OBJECT);
		s->o->seq = seq;
		return range(s->o, c->offsetInBytes, s->a);
	}
	bool args(uint32_t &sid, uint32_t off, uint32_t len)
	{
		S3Obj *o = use(S3_SURFACE, sid);
		return o && buffer(o) && ((off & 3) ? no(ANSVGA_WHY_VALUE) : range(o, off, len));
	}
	bool query(uint32_t id) { S3Slot *s = known(T_QUERY, id); return s && (s->o->kind == S3_BO ? (s->o->seq = seq, true) : no(ANSVGA_WHY_OBJECT)); }
	static uint32_t queryBytes() { return 4 + sizeof(SVGADXQueryResultUnion); }

	bool command(uint32_t cmd, uint32_t *p, uint32_t len)
	{
		uint32_t n;
		S3Obj *o, *q;
		#define BODY(T) auto *c = body<T>(p, len); if (!c) return false
		#define OPEN(T, unit) auto *c = open<T>(p, len, unit, &n); if (!c) return false
		if (cmd >= SVGA_3D_CMD_DX_MIN && cmd <= SVGA_3D_CMD_DX_MAX && !x) return no(ANSVGA_WHY_OBJECT);
		switch (cmd) {
		case SVGA_3D_CMD_UPDATE_GB_IMAGE: { BODY(SVGA3dCmdUpdateGBImage);
			return (o = use(S3_SURFACE, c->image.sid)) && image(o, c->image.mipmap, c->image.face) &&
			       box(o, c->image.mipmap, c->box.x, c->box.y, c->box.z, c->box.w, c->box.h, c->box.d); }
		case SVGA_3D_CMD_READBACK_GB_IMAGE:
		case SVGA_3D_CMD_INVALIDATE_GB_IMAGE: { BODY(SVGA3dCmdReadbackGBImage);
			return (o = use(S3_SURFACE, c->image.sid)) && image(o, c->image.mipmap, c->image.face); }
		case SVGA_3D_CMD_UPDATE_GB_SURFACE:
		case SVGA_3D_CMD_READBACK_GB_SURFACE:
		case SVGA_3D_CMD_INVALIDATE_GB_SURFACE: { BODY(SVGA3dCmdUpdateGBSurface); return use(S3_SURFACE, c->sid); }
		case SVGA_3D_CMD_INTRA_SURFACE_COPY: { BODY(SVGA3dCmdIntraSurfaceCopy);
			if (!(lim.caps2 & SVGA_CAP2_INTRA_SURFACE_COPY)) return no(ANSVGA_WHY_COMMAND);
			return (o = use(S3_SURFACE, c->surface.sid)) && image(o, c->surface.mipmap, c->surface.face) &&
			       box(o, c->surface.mipmap, c->box.x, c->box.y, c->box.z, c->box.w, c->box.h, c->box.d) &&
			       box(o, c->surface.mipmap, c->box.srcx, c->box.srcy, c->box.srcz, c->box.w, c->box.h, c->box.d); }

		case SVGA_3D_CMD_DX_SET_SINGLE_CONSTANT_BUFFER: { BODY(SVGA3dCmdDXSetSingleConstantBuffer);
			if (!stage(word(&c->type))) return false;
			if (c->slot >= lim.cb) return no(ANSVGA_WHY_SLOT);
			if (!useOrNone(S3_SURFACE, c->sid, &o)) return false;
			if (o && (!buffer(o) || !range(o, c->offsetInBytes, c->sizeInBytes))) return false;
			if (c->sizeInBytes > SVGA3D_DX_MAX_CONSTBUF_BINDING_SIZE) return no(ANSVGA_WHY_VALUE);
			return set(&x->cb[word(&c->type) - 1][c->slot], o, c->sizeInBytes); }
		case SVGA_3D_CMD_DX_SET_VS_CONSTANT_BUFFER_OFFSET: return constOffset(SVGA3D_SHADERTYPE_VS, p, len);
		case SVGA_3D_CMD_DX_SET_PS_CONSTANT_BUFFER_OFFSET: return constOffset(SVGA3D_SHADERTYPE_PS, p, len);
		case SVGA_3D_CMD_DX_SET_GS_CONSTANT_BUFFER_OFFSET: return constOffset(SVGA3D_SHADERTYPE_GS, p, len);
		case SVGA_3D_CMD_DX_SET_HS_CONSTANT_BUFFER_OFFSET: return constOffset(SVGA3D_SHADERTYPE_HS, p, len);
		case SVGA_3D_CMD_DX_SET_DS_CONSTANT_BUFFER_OFFSET: return constOffset(SVGA3D_SHADERTYPE_DS, p, len);
		case SVGA_3D_CMD_DX_SET_CS_CONSTANT_BUFFER_OFFSET: return constOffset(SVGA3D_SHADERTYPE_CS, p, len);
		case SVGA_3D_CMD_DX_SET_SHADER_RESOURCES: { OPEN(SVGA3dCmdDXSetShaderResources, 4);
			return stage(word(&c->type)) && views(T_SRV, x->srv[word(&c->type) - 1], SVGA3D_DX_MAX_SRVIEWS, c->startView, (uint32_t *)(c + 1), n); }
		case SVGA_3D_CMD_DX_SET_SAMPLERS: { OPEN(SVGA3dCmdDXSetSamplers, 4);
			if (!stage(word(&c->type))) return false;
			if (c->startSampler > SVGA3D_DX_MAX_SAMPLERS || n > SVGA3D_DX_MAX_SAMPLERS - c->startSampler) return no(ANSVGA_WHY_SLOT);
			for (uint32_t i = 0; i < n; i++) if (!idOrNone(T_SAMPLER, ((uint32_t *)(c + 1))[i])) return false;
			return true; }
		case SVGA_3D_CMD_DX_SET_SHADER: { BODY(SVGA3dCmdDXSetShader);
			if (!stage(word(&c->type))) return false;
			S3Slot *s = nullptr;
			if (c->shaderId != ANSVGA_INVALID) {
				if (!(s = known(T_SHADER, c->shaderId))) return false;
				if (s->b != word(&c->type)) return no(ANSVGA_WHY_VALUE);
				s->o->seq = seq;
			}
			return set(&x->shader[word(&c->type) - 1], s ? s->o : nullptr, c->shaderId); }
		case SVGA_3D_CMD_DX_SET_INPUT_LAYOUT: { BODY(SVGA3dCmdDXSetInputLayout); return idOrNone(T_LAYOUT, c->elementLayoutId); }
		case SVGA_3D_CMD_DX_SET_BLEND_STATE: { BODY(SVGA3dCmdDXSetBlendState); return idOrNone(T_BLEND, c->blendId); }
		case SVGA_3D_CMD_DX_SET_DEPTHSTENCIL_STATE: { BODY(SVGA3dCmdDXSetDepthStencilState); return idOrNone(T_DEPTH, c->depthStencilId); }
		case SVGA_3D_CMD_DX_SET_RASTERIZER_STATE: { BODY(SVGA3dCmdDXSetRasterizerState); return idOrNone(T_RASTER, c->rasterizerId); }
		case SVGA_3D_CMD_DX_SET_TOPOLOGY: { BODY(SVGA3dCmdDXSetTopology); return word(&c->topology) < SVGA3D_PRIMITIVE_MAX || no(ANSVGA_WHY_VALUE); }
		case SVGA_3D_CMD_DX_SET_VERTEX_BUFFERS: { OPEN(SVGA3dCmdDXSetVertexBuffers, sizeof(SVGA3dVertexBuffer));
			auto *v = (SVGA3dVertexBuffer *)(c + 1);
			if (c->startBuffer > lim.vb || n > lim.vb - c->startBuffer) return no(ANSVGA_WHY_SLOT);
			for (uint32_t i = 0; i < n; i++)
				if (!useOrNone(S3_SURFACE, v[i].sid, &o) || (o && (!buffer(o) || !range(o, v[i].offset, 0))) || !set(&x->vb[c->startBuffer + i], o)) return false;
			return true; }
		case SVGA_3D_CMD_DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE: { OPEN(SVGA3dCmdDXSetVertexBuffersOffsetAndSize, sizeof(SVGA3dVertexBufferOffsetAndSize));
			auto *v = (SVGA3dVertexBufferOffsetAndSize *)(c + 1);
			if (c->startBuffer > lim.vb || n > lim.vb - c->startBuffer) return no(ANSVGA_WHY_SLOT);
			for (uint32_t i = 0; i < n; i++) {
				if (!(o = x->vb[c->startBuffer + i].o)) { if (v[i].offset || v[i].sizeInBytes) return no(ANSVGA_WHY_OBJECT); continue; }
				o->seq = seq;
				if (!range(o, v[i].offset, v[i].sizeInBytes)) return false;
			}
			return true; }
		case SVGA_3D_CMD_DX_SET_INDEX_BUFFER: { BODY(SVGA3dCmdDXSetIndexBuffer);
			return useOrNone(S3_SURFACE, c->sid, &o) && (!o || (buffer(o) && range(o, c->offset, 0))) && set(&x->ib, o); }
		case SVGA_3D_CMD_DX_SET_INDEX_BUFFER_OFFSET_AND_SIZE: { BODY(SVGA3dCmdDXSetIndexBufferOffsetAndSize);
			if (!(o = x->ib.o)) return no(ANSVGA_WHY_OBJECT);
			o->seq = seq;
			return range(o, c->offset, c->sizeInBytes); }
		case SVGA_3D_CMD_DX_SET_RENDERTARGETS: { OPEN(SVGA3dCmdDXSetRenderTargets, 4);
			return views(T_DSV, &x->dsv, 1, 0, (uint32_t *)&c->depthStencilViewId, 1) &&
			       views(T_RTV, x->rtv, lim.rt, 0, (uint32_t *)(c + 1), n); }
		case SVGA_3D_CMD_DX_SET_UA_VIEWS: { OPEN(SVGA3dCmdDXSetUAViews, 4);
			if (c->uavSpliceIndex > SVGA3D_DX11_1_MAX_UAVIEWS) return no(ANSVGA_WHY_SLOT);
			return views(T_UAV, x->uav, SVGA3D_DX11_1_MAX_UAVIEWS, 0, (uint32_t *)(c + 1), n); }
		case SVGA_3D_CMD_DX_SET_CS_UA_VIEWS: { OPEN(SVGA3dCmdDXSetCSUAViews, 4);
			return views(T_UAV, x->csuav, SVGA3D_DX11_1_MAX_UAVIEWS, c->startIndex, (uint32_t *)(c + 1), n); }
		case SVGA_3D_CMD_DX_SET_VIEWPORTS: { OPEN(SVGA3dCmdDXSetViewports, sizeof(SVGA3dViewport)); return n <= SVGA3D_DX_MAX_VIEWPORTS || no(ANSVGA_WHY_SLOT); }
		case SVGA_3D_CMD_DX_SET_SCISSORRECTS: { OPEN(SVGA3dCmdDXSetScissorRects, sizeof(SVGASignedRect)); return n <= SVGA3D_DX_MAX_SCISSORRECTS || no(ANSVGA_WHY_SLOT); }

		case SVGA_3D_CMD_DX_DRAW: { BODY(SVGA3dCmdDXDraw); return true; }
		case SVGA_3D_CMD_DX_DRAW_INDEXED: { BODY(SVGA3dCmdDXDrawIndexed); return true; }
		case SVGA_3D_CMD_DX_DRAW_INSTANCED: { BODY(SVGA3dCmdDXDrawInstanced); return true; }
		case SVGA_3D_CMD_DX_DRAW_INDEXED_INSTANCED: { BODY(SVGA3dCmdDXDrawIndexedInstanced); return true; }
		case SVGA_3D_CMD_DX_DRAW_AUTO: { BODY(SVGA3dCmdDXDrawAuto); return true; }
		case SVGA_3D_CMD_DX_DISPATCH: { BODY(SVGA3dCmdDXDispatch);
			const uint32_t m = SVGA3D_MAX_SHADER_THREAD_GROUPS;
			return (c->threadGroupCountX <= m && c->threadGroupCountY <= m && c->threadGroupCountZ <= m) || no(ANSVGA_WHY_VALUE); }
		case SVGA_3D_CMD_DX_DRAW_INDEXED_INSTANCED_INDIRECT: { BODY(SVGA3dCmdDXDrawIndexedInstancedIndirect); return args(c->argsBufferSid, c->byteOffsetForArgs, 20); }
		case SVGA_3D_CMD_DX_DRAW_INSTANCED_INDIRECT: { BODY(SVGA3dCmdDXDrawInstancedIndirect); return args(c->argsBufferSid, c->byteOffsetForArgs, 16); }
		case SVGA_3D_CMD_DX_DISPATCH_INDIRECT: { BODY(SVGA3dCmdDXDispatchIndirect); return args(c->argsBufferSid, c->byteOffsetForArgs, 12); }
		case SVGA_3D_CMD_DX_CLEAR_RENDERTARGET_VIEW: { BODY(SVGA3dCmdDXClearRenderTargetView); return known(T_RTV, c->renderTargetViewId); }
		case SVGA_3D_CMD_DX_CLEAR_DEPTHSTENCIL_VIEW: { BODY(SVGA3dCmdDXClearDepthStencilView); return known(T_DSV, c->depthStencilViewId); }
		case SVGA_3D_CMD_DX_CLEAR_UA_VIEW_UINT: { BODY(SVGA3dCmdDXClearUAViewUint); return known(T_UAV, c->uaViewId); }
		case SVGA_3D_CMD_DX_CLEAR_UA_VIEW_FLOAT: { BODY(SVGA3dCmdDXClearUAViewFloat); return known(T_UAV, c->uaViewId); }
		case SVGA_3D_CMD_DX_GENMIPS: { BODY(SVGA3dCmdDXGenMips); return known(T_SRV, c->shaderResourceViewId); }

		case SVGA_3D_CMD_DX_PRED_COPY: { BODY(SVGA3dCmdDXPredCopy); return use(S3_SURFACE, c->dstSid) && use(S3_SURFACE, c->srcSid); }
		case SVGA_3D_CMD_DX_PRED_COPY_REGION: { BODY(SVGA3dCmdDXPredCopyRegion);
			const SVGA3dCopyBox b = c->box;
			return (o = use(S3_SURFACE, c->dstSid)) && (q = use(S3_SURFACE, c->srcSid)) && sub(o, c->dstSubResource) && sub(q, c->srcSubResource) &&
			       box(o, c->dstSubResource % o->mips, b.x, b.y, b.z, b.w, b.h, b.d) && box(q, c->srcSubResource % q->mips, b.srcx, b.srcy, b.srcz, b.w, b.h, b.d); }
		case SVGA_3D_CMD_DX_BUFFER_COPY: { BODY(SVGA3dCmdDXBufferCopy);
			return (o = use(S3_SURFACE, c->dest)) && (q = use(S3_SURFACE, c->src)) && buffer(o) && buffer(q) && range(o, c->destX, c->width) && range(q, c->srcX, c->width); }
		case SVGA_3D_CMD_DX_RESOLVE_COPY: { BODY(SVGA3dCmdDXResolveCopy);
			if (!s3Format(word(&c->copyFormat))) return no(ANSVGA_WHY_VALUE);
			return (o = use(S3_SURFACE, c->dstSid)) && (q = use(S3_SURFACE, c->srcSid)) && sub(o, c->dstSubResource) && sub(q, c->srcSubResource); }
		case SVGA_3D_CMD_DX_UPDATE_SUBRESOURCE: { BODY(SVGA3dCmdDXUpdateSubResource);
			return (o = use(S3_SURFACE, c->sid)) && sub(o, c->subResource) && box(o, c->subResource % o->mips, c->box.x, c->box.y, c->box.z, c->box.w, c->box.h, c->box.d); }
		case SVGA_3D_CMD_DX_READBACK_SUBRESOURCE:
		case SVGA_3D_CMD_DX_INVALIDATE_SUBRESOURCE: { BODY(SVGA3dCmdDXReadbackSubResource); return (o = use(S3_SURFACE, c->sid)) && sub(o, c->subResource); }
		case SVGA_3D_CMD_DX_TRANSFER_FROM_BUFFER: { BODY(SVGA3dCmdDXTransferFromBuffer);
			return (q = use(S3_SURFACE, c->srcSid)) && (o = use(S3_SURFACE, c->destSid)) && transfer(q, c->srcOffset, c->srcPitch, c->srcSlicePitch, o, c->destSubResource, c->destBox); }
		case SVGA_3D_CMD_DX_TRANSFER_TO_BUFFER: { BODY(SVGA3dCmdDXTransferToBuffer);
			return (o = use(S3_SURFACE, c->srcSid)) && (q = use(S3_SURFACE, c->destSid)) && transfer(q, c->destOffset, c->destPitch, c->destSlicePitch, o, c->srcSubResource, c->srcBox); }

		case SVGA_3D_CMD_DX_DEFINE_SHADERRESOURCE_VIEW: { BODY(SVGA3dCmdDXDefineShaderResourceView); const auto &d = c->desc.tex;   // buffer: the same first two words
			return view(T_SRV, c->shaderResourceViewId, c->sid, word(&c->format), word(&c->resourceDimension), d.mostDetailedMip, d.firstArraySlice, d.mipLevels, d.arraySize); }
		case SVGA_3D_CMD_DX_DEFINE_RENDERTARGET_VIEW: { BODY(SVGA3dCmdDXDefineRenderTargetView); const auto &d = c->desc.tex;
			return view(T_RTV, c->renderTargetViewId, c->sid, word(&c->format), word(&c->resourceDimension), d.mipSlice, d.firstArraySlice, 1, d.arraySize); }
		case SVGA_3D_CMD_DX_DEFINE_UA_VIEW: { BODY(SVGA3dCmdDXDefineUAView); const auto &d = c->desc.tex;
			return view(T_UAV, c->uaViewId, c->sid, word(&c->format), word(&c->resourceDimension), d.mipSlice, d.firstArraySlice, 1, d.arraySize); }
		case SVGA_3D_CMD_DX_DEFINE_DEPTHSTENCIL_VIEW:
		case SVGA_3D_CMD_DX_DEFINE_DEPTHSTENCIL_VIEW_V2: { BODY(SVGA3dCmdDXDefineDepthStencilView);
			return view(T_DSV, c->depthStencilViewId, c->sid, word(&c->format), word(&c->resourceDimension), c->mipSlice, c->firstArraySlice, 1, c->arraySize); }
		case SVGA_3D_CMD_DX_DEFINE_ELEMENTLAYOUT: { OPEN(SVGA3dCmdDXDefineElementLayout, sizeof(SVGA3dInputElementDesc));
			auto *e = (SVGA3dInputElementDesc *)(c + 1);
			if (n > SVGA3D_DX_MAX_VERTEXINPUTREGISTERS * 2) return no(ANSVGA_WHY_SLOT);
			for (uint32_t i = 0; i < n; i++) {
				if (e[i].inputSlot >= lim.vb || e[i].inputRegister >= SVGA3D_DX_MAX_VERTEXINPUTREGISTERS * 2) return no(ANSVGA_WHY_SLOT);
				if (!s3Format(word(&e[i].format))) return no(ANSVGA_WHY_VALUE);
			}
			return define(T_LAYOUT, c->elementLayoutId, &mark); }
		case SVGA_3D_CMD_DX_DEFINE_BLEND_STATE: { BODY(SVGA3dCmdDXDefineBlendState); return define(T_BLEND, c->blendId, &mark); }
		case SVGA_3D_CMD_DX_DEFINE_DEPTHSTENCIL_STATE: { BODY(SVGA3dCmdDXDefineDepthStencilState); return define(T_DEPTH, c->depthStencilId, &mark); }
		case SVGA_3D_CMD_DX_DEFINE_RASTERIZER_STATE: { BODY(SVGA3dCmdDXDefineRasterizerState); return define(T_RASTER, c->rasterizerId, &mark); }
		case SVGA_3D_CMD_DX_DEFINE_SAMPLER_STATE: { BODY(SVGA3dCmdDXDefineSamplerState); return define(T_SAMPLER, c->samplerId, &mark); }
		case SVGA_3D_CMD_DX_DEFINE_SHADER: { BODY(SVGA3dCmdDXDefineShader);
			if (!stage(word(&c->type))) return false;
			if (!c->sizeInBytes || (c->sizeInBytes & 3) || c->sizeInBytes > SVGA3D_MAX_SHADER_MEMORY_BYTES) return no(ANSVGA_WHY_VALUE);
			return define(T_SHADER, c->shaderId, &mark, c->sizeInBytes, word(&c->type)); }
		case SVGA_3D_CMD_DX_DEFINE_QUERY: { BODY(SVGA3dCmdDXDefineQuery);
			if (word(&c->type) >= SVGA3D_QUERYTYPE_MAX) return no(ANSVGA_WHY_VALUE);
			return define(T_QUERY, c->queryId, &mark); }
		#define FORGET(CMD, T, table, field) case CMD: { BODY(T); return forget(table, c->field); }
		FORGET(SVGA_3D_CMD_DX_DESTROY_SHADERRESOURCE_VIEW, SVGA3dCmdDXDestroyShaderResourceView, T_SRV, shaderResourceViewId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_RENDERTARGET_VIEW, SVGA3dCmdDXDestroyRenderTargetView, T_RTV, renderTargetViewId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_DEPTHSTENCIL_VIEW, SVGA3dCmdDXDestroyDepthStencilView, T_DSV, depthStencilViewId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_UA_VIEW, SVGA3dCmdDXDestroyUAView, T_UAV, uaViewId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_ELEMENTLAYOUT, SVGA3dCmdDXDestroyElementLayout, T_LAYOUT, elementLayoutId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_BLEND_STATE, SVGA3dCmdDXDestroyBlendState, T_BLEND, blendId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_DEPTHSTENCIL_STATE, SVGA3dCmdDXDestroyDepthStencilState, T_DEPTH, depthStencilId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_RASTERIZER_STATE, SVGA3dCmdDXDestroyRasterizerState, T_RASTER, rasterizerId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_SAMPLER_STATE, SVGA3dCmdDXDestroySamplerState, T_SAMPLER, samplerId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_SHADER, SVGA3dCmdDXDestroyShader, T_SHADER, shaderId)
		FORGET(SVGA_3D_CMD_DX_DESTROY_QUERY, SVGA3dCmdDXDestroyQuery, T_QUERY, queryId)
		case SVGA_3D_CMD_DX_BIND_SHADER: { BODY(SVGA3dCmdDXBindShader);
			if (c->cid != x->handle) return no(ANSVGA_WHY_OBJECT);
			c->cid = x->id;
			S3Slot *s = known(T_SHADER, c->shid);
			if (!s || !(o = use(S3_BO, c->mobid)) || !range(o, c->offsetInBytes, s->a)) return false;
			if (c->offsetInBytes & 3) return no(ANSVGA_WHY_VALUE);
			for (uint32_t i = 0; i < 6; i++)               // set already: the place holds the new code, too
				if (x->shader[i].o && x->shader[i].a == c->shid && !set(&x->shader[i], o, c->shid)) return false;
			return set(s, o, s->a, s->b); }
		case SVGA_3D_CMD_DX_BIND_QUERY: { BODY(SVGA3dCmdDXBindQuery);
			S3Slot *s = known(T_QUERY, c->queryId);
			return s && (o = use(S3_BO, c->mobid)) && range(o, s->a, queryBytes()) && set(s, o, s->a); }
		case SVGA_3D_CMD_DX_SET_QUERY_OFFSET: { BODY(SVGA3dCmdDXSetQueryOffset);
			S3Slot *s = known(T_QUERY, c->queryId);
			if (!s) return false;
			if (c->mobOffset & 3) return no(ANSVGA_WHY_VALUE);
			if (s->o->kind == S3_BO && !range(s->o, c->mobOffset, queryBytes())) return false;
			return set(s, s->o, c->mobOffset); }
		case SVGA_3D_CMD_DX_BEGIN_QUERY:
		case SVGA_3D_CMD_DX_END_QUERY:
		case SVGA_3D_CMD_DX_READBACK_QUERY: { BODY(SVGA3dCmdDXBeginQuery); return query(c->queryId); }
		default: return no(ANSVGA_WHY_COMMAND);
		}
		#undef BODY
		#undef OPEN
		#undef FORGET
	}
	bool transfer(S3Obj *buf, uint32_t off, uint32_t pitch, uint32_t slice, S3Obj *pic, uint32_t n, const SVGA3dBox &b)
	{
		if (!buffer(buf) || !sub(pic, n) || !box(pic, n % pic->mips, b.x, b.y, b.z, b.w, b.h, b.d)) return false;
		if (!b.w || !b.h || !b.d) return no(ANSVGA_WHY_VALUE);
		const SVGA3dSurfaceDesc *f = s3Format(pic->format);
		const uint64_t rows = (b.h + (uint64_t)f->blockSize.height - 1) / f->blockSize.height, row = (b.w + (uint64_t)f->blockSize.width - 1) / f->blockSize.width * f->bytesPerBlock;
		return range(buf, off, (uint64_t)slice * (b.d - 1) + (uint64_t)pitch * (rows - 1) + row);
	}

	// ctx may be null: only surface commands then. true: send the copy, then commit(), or rollback() if it can't be sent; false: *e says why, nothing has changed.
	bool stream(S3Ctx *ctx, uint32_t *w, uint32_t bytes, uint64_t number, S3Error *e)
	{
		x = ctx; seq = number; undos = 0; why = 0;
		uint32_t at = 0;
		while (at < bytes) {
			const uint32_t left = bytes - at, cmd = w[at / 4], len = left >= 8 ? w[at / 4 + 1] : 0;
			if (left < 8 || (len & 3) || len > left - 8) no(ANSVGA_WHY_SIZE);
			else if (command(cmd, w + at / 4 + 2, len)) { at += 8 + len; continue; }
			*e = { at, cmd, why };
			rollback();
			return false;
		}
		return true;
	}
	// after stream() said true and the copy could not be queued: as if it had never been looked at (need stays: larger tables do no harm)
	void rollback() { while (undos) { S3Undo &u = undo[--undos]; S3Obj *o = u.s->o; *u.s = u.was; unref(o); } }
	void commit() { for (uint32_t i = 0; i < undos; i++) unref(undo[i].was.o); undos = 0; }

	void end(S3Ctx *c)                                       // the context is gone from the card: let go of everything
	{
		for (uint32_t t = 0; t < T_COUNT; t++)
			for (uint32_t p = 0; p < S3_PAGES; p++) {
				if (!c->page[t][p]) continue;
				for (uint32_t i = 0; i < S3_PAGE; i++) unref(c->page[t][p][i].o);
				host.release(c->page[t][p], S3_PAGE * sizeof(S3Slot));
				c->page[t][p] = nullptr;
			}
		auto all = [this](S3Slot *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) { unref(s[i].o); s[i] = {}; } };
		all(c->cb[0], 6 * SVGA3D_DX_MAX_CONSTBUFFERS); all(c->srv[0], 6 * SVGA3D_DX_MAX_SRVIEWS); all(c->shader, 6); all(c->vb, SVGA3D_DX_MAX_VERTEXBUFFERS);
		all(&c->ib, 1); all(c->rtv, SVGA3D_DX_MAX_RENDER_TARGETS); all(&c->dsv, 1); all(c->uav, SVGA3D_DX11_1_MAX_UAVIEWS); all(c->csuav, SVGA3D_DX11_1_MAX_UAVIEWS);
	}
};
