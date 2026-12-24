// SPDX-License-Identifier: MIT
// See hgt_parse.h. The idea, the checks of MI commands and PIPE_CONTROL and the registers that a client may use are from Linux's i915 as
// OpenBSD carries it (openbsd/src f7752989, sys/dev/pci/drm/i915/i915_cmd_parser.c, MIT, Copyright (c) 2013 Intel Corporation; the
// licence text is in hgt.cpp). Commands and their lengths are from Mesa's genxml (src/intel/genxml/gen70.xml, gen75.xml, MIT,
// Copyright (C) 2016 Intel Corporation). Unlike i915, a batch that isn't approved doesn't run at all, and unknown commands aren't approved.
#include "hgt_parse.h"
#include "hgt_regs.h"

namespace {
// Lengths of the 3DSTATE commands 0x7800 on, 0: not allowed. The length in the command has to be this one: whether the chip believes
// the command or knows better isn't said anywhere, and if the two disagreed it would run operands that nobody checked
const uint8_t kLen78[] = {
	0, 0, 0, 0, 3, 7, 3, 3, 0, 0, 3, 0, 2, 0, 2, 2,
	6, 7, 4, 7, 3, 7, 7, 7, 2, 7, 7, 7, 4, 6, 3, 14,
	8, 2, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
	2, 2, 2, 2, 
};
struct Range { uint16_t a, b; };
const Range kLoad[] = {                 // may be loaded: predicate sources and result, 3DPRIM_*, GPGPU_DISPATCHDIM*, general purpose, SO_WRITE_OFFSET
	{0x2400, 0x241c}, {0x2420, 0x2420}, {0x2430, 0x2440}, {0x2500, 0x2508}, {0x2600, 0x267c}, {0x5280, 0x528c},
};
const Range kStore[] = {                // may only be stored: statistics, timestamp, SO_NUM_PRIMS_WRITTEN, SO_PRIM_STORAGE_NEEDED
	{0x2290, 0x2294}, {0x2300, 0x235c}, {0x5200, 0x521c}, {0x5240, 0x525c},
};
template <unsigned N> bool in(const Range (&t)[N], uint32_t r) { for (const Range &x : t) if (r >= x.a && r <= x.b) return !(r & 3); return false; }
bool loadable(uint32_t r) { return in(kLoad, r); }
bool readable(uint32_t r) { return in(kLoad, r) || in(kStore, r); }
bool address(uint32_t a) { return !(a & 3) && a < 0x7ffffffc; }         // 8 bytes from it are the client's

struct Src { uint32_t va, left; };      // left: dwords until the batch must have ended

int no(HgtParse *p, uint32_t va, uint32_t cmd, const char *why, int e = HP_REFUSED) { p->badVa = va; p->badCmd = cmd; p->why = why; return e; }

bool put(HgtParse *p, uint32_t v)
{
	if (p->at >= p->limit) return false;
	uint32_t c = p->at / HP_CHUNK;
	if (!p->out || c != p->outChunk) { if (!(p->out = p->chunk(p->ctx, c))) return false; p->outChunk = c; }
	p->out[p->at++ % HP_CHUNK] = v;
	return true;
}
// Each dword of the client's is read once, into the kernel's page and from there. A page left and entered again is read again
int get(HgtParse *p, Src *s, uint32_t *v)
{
	if (!s->left || s->va >= 0x80000000u) return no(p, s->va, 0, "batch goes on after its end", HP_REFUSED);
	uint32_t pg = s->va & ~0xfffu;
	if (pg != p->pageVa) {
		p->pageVa = 1;
		if (!p->fetch(p->ctx, pg, p->page)) return no(p, s->va, 0, "nothing mapped", HP_NOMAP);
		p->pageVa = pg;
	}
	*v = p->page[(s->va & 0xfff) / 4];
	s->va += 4; s->left--;
	return HP_OK;
}
bool ring(HgtParse *p, uint32_t v) { if (p->progLen >= HP_PROG_MAX) return false; p->prog[p->progLen++] = v; return true; }

// The piece written so far ends and is given to the ring
int cut(HgtParse *p)
{
	if (p->at == p->start) return HP_OK;
	if (!put(p, MI(OP_BATCH_END, 0)) || (p->at & 1 && !put(p, 0))) return no(p, 0, 0, "copy too long", HP_LONG);
	if (!ring(p, MI(OP_BATCH_START, 0) | MI_BATCH_NON_SECURE) || !ring(p, p->base + p->start * 4)) return no(p, 0, 0, "too many pieces", HP_LONG);
	p->start = p->at;
	return HP_OK;
}

// A place where the job may stop for others. Never in front of the job's first piece or behind its last
int mark(HgtParse *p)
{
	p->due = false; p->draws = p->walks = 0;
	if (p->marks >= HP_MARKS_MAX) return HP_OK;
	if (const int e = cut(p)) return e;
	p->marks++;
	return ring(p, p->walked ? HP_MARK_WALK : HP_MARK) ? HP_OK : no(p, 0, 0, "too many pieces", HP_LONG);
}
void put(HgtParse *p, const uint32_t *d, uint32_t n, bool *full) { for (uint32_t i = 0; i < n; i++) *full = !put(p, d[i]) || *full; }

// Descriptors and constants of dispatches don't outlast a change of program, at least not in a program that has drawn before (HD 4600, 2026-12-23, hgt_vfio midcut and midbig: groups that did nothing, in macOS
// a dispatch that hung). All other state does. So behind each mark they are loaded again, from the same place, unless the program has done so. Not if the address means another place by now
bool again(HgtParse *p)
{
	bool full = false;
	for (HgtParse::Said &x : p->said) {
		if (x.have && x.marks != p->marks && x.base == p->dynamicBase) put(p, x.cmd, 4, &full);
		x.marks = p->marks;
	}
	return !full;
}

// One dispatch as several, with a mark between two of them. Groups are started X first, then Y, then Z, and at a new row X begins at 0, not at its starting number, Y likewise (manual,
// GPGPU_WALKER). So a dimension can only be split if there is one value of each slower one, and the faster ones begin at 0: the slow ones are taken value by value until the parts are small enough
int split(HgtParse *p, const uint32_t *d, bool *done)
{
	*done = false;
	uint32_t from[3], len[3], n[3] = {1, 1, 1};             // X, Y, Z
	uint64_t groups = 1;
	for (int i = 0; i < 3; i++) {
		from[i] = d[3 + 2 * i];
		if (d[4 + 2 * i] <= from[i]) return HP_OK;
		len[i] = d[4 + 2 * i] - from[i];
		groups = groups > ~0ull / len[i] ? ~0ull : groups * len[i];
	}
	const uint32_t threads = ((d[2] & 63) + 1) * ((d[2] >> 8 & 63) + 1) * ((d[2] >> 16 & 63) + 1);
	if ((!p->fine && !p->every && groups < HP_SPLIT_FROM) || p->marks >= HP_MARKS_THIN) return HP_OK;
	uint64_t want = (groups > 1 << 20 ? 1 << 20 : groups) * threads / HP_SPLIT_THREADS, most = p->fine || groups >= HP_SPLIT_MORE * 1024 ? HP_SPLIT_MORE : groups >= HP_SPLIT * 1024 ? groups / 1024 : HP_SPLIT;
	if (want > most) want = most;
	if (p->every) want = groups < 4 ? groups : 4;
	for (int i = 2; i >= 0 && want > 1; i--) {
		if (len[i] == 1) continue;
		if ((i > 0 && from[0]) || (i > 1 && from[1])) return HP_OK;
		n[i] = len[i] < want ? len[i] : (uint32_t)want;
		want = n[i] == len[i] ? (want + n[i] - 1) / n[i] : 1;
	}
	if (n[0] * n[1] * n[2] == 1) return HP_OK;
	static const uint32_t end[2] = {MEDIA_STATE_FLUSH, 0};  // as programs put it behind each dispatch
	uint32_t w[11];
	bool full = false;
	for (int i = 0; i < 11; i++) w[i] = d[i];
	for (uint32_t z = 0; z < n[2]; z++) for (uint32_t y = 0; y < n[1]; y++) for (uint32_t x = 0; x < n[0]; x++) {
		const uint32_t at[3] = {x, y, z};
		if (x | y | z) { put(p, end, 2, &full); if (full) return HP_LONG; if (const int e = mark(p)) return e; if (!again(p)) return HP_LONG; }
		for (int i = 0; i < 3; i++) {
			w[3 + 2 * i] = from[i] + (uint32_t)((uint64_t)len[i] * at[i] / n[i]);
			w[4 + 2 * i] = from[i] + (uint32_t)((uint64_t)len[i] * (at[i] + 1) / n[i]);
		}
		put(p, w, 11, &full);
	}
	p->splits++;
	*done = true;
	return full ? HP_LONG : HP_OK;
}

const char *mathOk(const uint32_t *d, uint32_t n)
{
	auto reg = [](uint32_t r) { return r < 16; };
	for (uint32_t i = 1; i < n; i++) {
		uint32_t op = d[i] >> 20, a = d[i] >> 10 & 0x3ff, b = d[i] & 0x3ff;
		switch (op) {
		case 0: if (d[i]) return "math: operands of a no-op"; break;
		case 0x080: case 0x480: if ((a != 0x20 && a != 0x21) || !(reg(b) || (b >= 0x31 && b <= 0x33))) return "math: load"; break;
		case 0x081: case 0x481: if ((a != 0x20 && a != 0x21) || b) return "math: load of a constant"; break;
		case 0x100: case 0x101: case 0x102: case 0x103: case 0x104: if (a || b) return "math: operands of an operation"; break;
		case 0x180: case 0x580: if (!reg(a) || !(b >= 0x31 && b <= 0x33)) return "math: store"; break;
		default: return "math: unknown operation";
		}
	}
	return nullptr;
}
// Everything a PIPE_CONTROL of a client may say: flushes, invalidations, stalls, and a write into its own memory
const uint32_t PC_OK = 0x3f | 1 << 7 | 1 << 9 | 7 << 10 | 1 << 13 | 3 << 14 | 1 << 16 | 1 << 20;

// Length of a render command, 0: not allowed. low: which of the header's bits below 16 may be set beside the length
uint32_t renderLen(uint32_t h, uint32_t *low)
{
	uint32_t c = h >> 16, n = (h & 0xff) + 2;
	*low = 0xff;
	switch (c) {
	case PIPELINE_SELECT >> 16: *low = 3; return (h & 3) == 1 || (h & 3) == 3 ? 0 : 1;      // not the media pipeline
	case 0x680b: *low = 1; return 1;                        // 3DSTATE_VF_STATISTICS
	case STATE_BASE_ADDRESS >> 16: return 10;
	case MEDIA_VFE_STATE >> 16: return 8;
	case MEDIA_CURBE_LOAD >> 16: case MEDIA_INTERFACE_DESCRIPTOR_LOAD >> 16: return 4;
	case MEDIA_STATE_FLUSH >> 16: return 2;
	case GPGPU_WALKER >> 16: *low |= 0x500; return 11;      // predicated, indirect
	case 0x7b00: *low |= 0x700; return 7;                   // 3DPRIMITIVE: the same and "uav coherency"
	case PIPE_CONTROL >> 16: return n == 4 || n == 5 ? n : 0;
	case 0x7808: return n >= 5 && n <= 1 + 4 * 33 && n % 4 == 1 ? n : 0;       // vertex buffers
	case 0x7809: return n >= 3 && n <= 1 + 2 * 34 && n % 2 == 1 ? n : 0;       // vertex elements
	case 0x780a: *low |= 0xf300; return 3;                  // index buffer: cached how, restart, format
	case 0x780c: *low |= 0x100; return 2;
	case 0x7900: *low |= 0xc000; return 4;
	case 0x7908: return 3;
	case 0x790a: return 3;
	case 0x790d: return 4;
	case 0x7912: case 0x7913: case 0x7914: case 0x7915: case 0x7916: return 2;
	case 0x7917: *low = 0x1ff; n = (h & 0x1ff) + 2; return n >= 3 && n <= 3 + 2 * 128 && n % 2 == 1 ? n : 0;
	case 0x7918: return 4;
	default: return c >= 0x7800 && c - 0x7800 < sizeof kLen78 ? kLen78[c - 0x7800] : 0;
	}
}
} // namespace

void hgtParseBegin(HgtParse *p)
{
	p->at = p->start = p->first;
	p->progLen = p->loads = p->starts = p->marks = p->draws = p->walks = p->splits = 0;
	p->due = p->walked = p->said[0].have = p->said[1].have = false;
	p->dynamicBase = 0;
	p->out = nullptr;
	p->pageVa = 1;
	p->why = nullptr;
	p->badVa = p->badCmd = 0;
}

int hgtParseBatch(HgtParse *p, uint32_t va, uint32_t bytes)
{
	Src stack[HP_DEPTH], s = {va, bytes / 4};
	uint32_t depth = 0, own[260];
	int e;
	if (va & 3 || va >= 0x80000000u) return no(p, va, 0, "address of a batch");
	for (;;) {
		uint32_t from = s.va, h, n = 1, low = 0;
		if ((e = get(p, &s, &h))) return e;
		const uint32_t op = h >> 23;
		bool load = false;
		if (h >> 29 == 0) {
			low = 0xff;
			switch (op) {
			case OP_NOOP: if (h >> 22) return no(p, from, h, "no-op that writes a register"); h = 0; break;
			case OP_BATCH_END: low = 0; break;
			case 0xc: low = 0xdb; break;                    // MI_PREDICATE
			case 0x1a: n = (h & 0x3f) + 2; low = 0x3f; break;       // MI_MATH
			case OP_STORE_DW: n = (h & 0xff) + 2; if (n != 4 && n != 5) return no(p, from, h, "length"); break;
			case OP_LRI: n = (h & 0xff) + 2; if (n < 3 || !(n & 1)) return no(p, from, h, "length"); load = true; break;
			case OP_LRM: case 0x2a: n = 3; load = true; break;
			case OP_SRM: n = 3; low |= 1 << 21; break;      // may be predicated
			case OP_BATCH_START: n = 2; low = 1 << 22 | MI_BATCH_PPGTT | MI_BATCH_NON_SECURE; break;
			default: return no(p, from, h, "command not allowed");
			}
			if (h & 0x7fffff & ~low) return no(p, from, h, "flags not allowed");
		} else if (h >> 29 == 3) {
			if (!(n = renderLen(h, &low))) return no(p, from, h, "command not allowed");
			if (h & 0xffff & ~low) return no(p, from, h, "flags not allowed");
		} else return no(p, from, h, "command not allowed");
		if (n > 1 && op != OP_BATCH_START && n != (h & (h >> 16 == 0x7917 ? 0x1ff : op == 0x1a ? 0x3f : 0xff)) + 2) return no(p, from, h, "length");
		const uint32_t *d = own;                            // the command, in the kernel's memory
		if ((from & 0xfff) + n * 4 <= 4096 && s.left >= n - 1 && h == p->page[(from & 0xfff) / 4]) {       // as a rule it lies in one page: used where it is
			d = p->page + (from & 0xfff) / 4;
			s.va += (n - 1) * 4; s.left -= n - 1;
		} else {
			own[0] = h;
			for (uint32_t i = 1; i < n; i++) if ((e = get(p, &s, &own[i]))) { p->badCmd = h; return e; }
		}

		if (p->due && op != OP_BATCH_END && op != OP_BATCH_START && h >> 16 != MEDIA_STATE_FLUSH >> 16 && h != PIPE_CONTROL && h != PIPE_CONTROL + 1 && (e = mark(p))) return e;
		if (load) {
			if ((e = cut(p))) return e;
			if (op == OP_LRI) { for (uint32_t i = 1; i < n; i += 2) if (!loadable(d[i])) return no(p, from, h, "register not allowed"); }
			else if (!loadable(d[op == OP_LRM ? 1 : 2]) || (op != OP_LRM && !readable(d[1]))) return no(p, from, h, "register not allowed");
			if (op == OP_LRM && !address(d[2])) return no(p, from, h, "address");
			p->loads += n / 2;
			if (p->loads > HP_LOADS_MAX || p->progLen + n > HP_PROG_MAX) return no(p, from, h, "too many register loads", HP_LONG);
			for (uint32_t i = 0; i < n; i++) ring(p, d[i]);
			continue;
		}
		switch (op) {
		case OP_BATCH_END:
			if (!depth) return HP_OK;
			s = stack[--depth];
			continue;
		case OP_BATCH_START:
			if (!(h & MI_BATCH_PPGTT)) return no(p, from, h, "batch outside the client's memory");
			if (d[1] & 3 || d[1] >= 0x80000000u) return no(p, from, h, "address of a batch");
			if (++p->starts > HP_STARTS_MAX) return no(p, from, h, "too many batch starts", HP_LONG);
			if (h & 1 << 22) { if (depth == HP_DEPTH) return no(p, from, h, "batches nested too deep", HP_LONG); stack[depth++] = s; }
			s = Src{d[1], HP_COPY_MAX};
			continue;
		case OP_STORE_DW: if (d[1] || !address(d[2]) || (n == 5 && d[2] & 7)) return no(p, from, h, "address"); break;
		case OP_SRM: if (!readable(d[1])) return no(p, from, h, "register not allowed"); if (!address(d[2])) return no(p, from, h, "address"); break;
		case 0x1a: if (const char *w = mathOk(d, n)) return no(p, from, h, w); break;
		default: break;
		}
		switch (h >> 16) {
		case PIPE_CONTROL >> 16:
			if (d[1] & ~PC_OK) return no(p, from, h, "PIPE_CONTROL: flags not allowed");
			if (d[1] >> 14 & 3 ? (d[2] & 7 || !address(d[2])) : d[2] != 0) return no(p, from, h, "PIPE_CONTROL: address");
			break;
		case GPGPU_WALKER >> 16: if (!(h & 1 << 10) && (!d[4] || !d[6] || !d[8])) return no(p, from, h, "a dispatch of nothing hangs the engine"); if (!p->compute) return no(p, from, h, "a dispatch before MEDIA_VFE_STATE"); break;
		case MEDIA_VFE_STATE >> 16: if (d[2] & 3 << 3) return no(p, from, h, "shaders with access to registers"); if (!(d[2] & 1 << 2)) return no(p, from, h, "the media pipeline, where shaders start others"); p->compute = true; break;
		}
		const bool walk = h >> 16 == GPGPU_WALKER >> 16;
		if (h >> 16 == STATE_BASE_ADDRESS >> 16 && d[3] & 1) p->dynamicBase = d[3];
		if (h >> 16 == MEDIA_VFE_STATE >> 16) p->said[0].have = p->said[1].have = false;
		if (h >> 16 == MEDIA_INTERFACE_DESCRIPTOR_LOAD >> 16 || h >> 16 == MEDIA_CURBE_LOAD >> 16) {
			HgtParse::Said &x = p->said[h >> 16 == MEDIA_CURBE_LOAD >> 16];
			for (int i = 0; i < 4; i++) x.cmd[i] = d[i];
			x.base = p->dynamicBase; x.marks = p->marks; x.have = true;
		}
		if (walk && !again(p)) return no(p, from, h, "copy too long", HP_LONG);
		if (walk) {
			p->walked = true;
			p->due = ++p->walks >= 16 || (p->marks < HP_MARKS_THIN && (!p->coarse || p->every || p->fine));
			bool done;
			if (!(h & 1 << 10) && ((e = split(p, d, &done)) || done)) { if (e) return no(p, from, h, "copy too long", e); p->due = true; continue; }
		} else if (h >> 16 == 0x7b00) p->walked = false, p->due = ++p->draws >= (p->marks < HP_MARKS_THIN ? p->every || p->fine ? 1 : HP_DRAWS : 4 * HP_DRAWS) || p->due;
		if (p->out && p->at / HP_CHUNK == p->outChunk && p->at % HP_CHUNK + n <= HP_CHUNK && p->at + n <= p->limit) {
			uint32_t *o = p->out + p->at % HP_CHUNK;
			for (uint32_t i = 0; i < n; i++) o[i] = d[i];
			p->at += n;
		} else for (uint32_t i = 0; i < n; i++) if (!put(p, d[i])) return no(p, from, h, "copy too long", HP_LONG);
	}
}

int hgtParseEnd(HgtParse *p) { return cut(p); }
