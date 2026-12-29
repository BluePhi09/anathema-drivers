// VMware's 3D card as the kext drives it: start and end, the queue of command buffers, the tables of a context, what a program (a
// connection) has, and giving memory back only when the card can't use it any more. No kernel code: svga3d_card_test.cpp plays the card.
// One lock for all of it; nobody naps or waits for the card with it. Every wait counts the ms without news from the card, so none is endless.
// The words of the contract: INTERFACE.md of the job. Commands and structures: VMware's headers in svga_include.
// SPDX-License-Identifier: MIT
#pragma once
#include "svga3d_objects.h"
#include "svga_include/svga3d_cmd.h"
#include "svga_include/svga3d_dx.h"

struct S3Mem { void *h, *va; uint64_t bytes; };
// Os:
//   uint32_t rd(reg), void wr(reg, v), void command(uint64_t)        registers; command: high word, then low word, nothing between them
//   uint32_t fence()                                                  ring word 6
//   bool mem(bytes, contiguous, S3Mem *), void unmem(S3Mem *), uint64_t pa(const S3Mem &, offset)   wired, zeroed
//   void *alloc(bytes) (zeroed), void release(p, bytes), void unmap(void *)
//   void lock(), unlock(); bool tryLock(); void bigLock(), bigUnlock()
//   void nap(round)                                                   short at first, a millisecond later
//   bool reset()                                                      the card off and on again: true when it surely let go of all memory
//   uint64_t ms(); uint64_t seconds(); void barrier(); void say(format, ...)
enum { S3_BUFFERS = SVGA_CB_MAX_QUEUED_PER_CONTEXT, S3_CHUNK = 32768, S3_ROOM = S3_CHUNK - 8, S3_MOBS = 65536, S3_UNDER_WAY = 64, S3_CONTEXT = 4,
       S3_CONNECTIONS = 256, S3_CONNECTIONS_EACH = 32 };

struct S3Account { const void *program; uint32_t refs, connections; uint64_t bytes; S3Account *next; };
// everything the card has a number for; lives until the card has carried out its DESTROY
struct S3Thing : S3Obj {
	S3Mem mem, table;            // its pages, and the list of them for the card
	S3Account *account;
	uint64_t after;              // the submit that destroys it, 0: not sent yet
	uint32_t gen;                // of the card's start it belongs to
	void *map;                   // in the program
	S3Thing *next;
};
struct S3List {
	S3Thing *first = nullptr, *last = nullptr;
	void add(S3Thing *t) { t->next = nullptr; (last ? last->next : first) = t; last = t; }
	S3Thing *take() { S3Thing *t = first; if (t && !(first = t->next)) last = nullptr; return t; }
	void all(S3List &o) { while (S3Thing *t = o.take()) add(t); }
};
struct S3Ids {
	uint32_t *bits = nullptr, n = 0, at = 0;
	uint32_t take()
	{
		for (uint32_t i = 0; i < n / 32; i++) {
			const uint32_t w = (at + i) % (n / 32);
			if (bits[w] == ~0u) continue;
			const uint32_t b = (uint32_t)__builtin_ctz(~bits[w]);
			bits[w] |= 1u << b;
			at = w;
			return w * 32 + b;
		}
		return ~0u;
	}
	void give(uint32_t id) { if (id < n) bits[id / 32] &= ~(1u << (id % 32)); }
};

struct S3TableKind { uint32_t type, entry; };
static inline S3TableKind s3TableKind(uint32_t t)
{
	static const S3TableKind k[T_COUNT] = {
		{ SVGA_COTABLE_SRVIEW, sizeof(SVGACOTableDXSRViewEntry) }, { SVGA_COTABLE_RTVIEW, sizeof(SVGACOTableDXRTViewEntry) },
		{ SVGA_COTABLE_DSVIEW, sizeof(SVGACOTableDXDSViewEntry) }, { SVGA_COTABLE_UAVIEW, sizeof(SVGACOTableDXUAViewEntry) },
		{ SVGA_COTABLE_ELEMENTLAYOUT, sizeof(SVGACOTableDXElementLayoutEntry) }, { SVGA_COTABLE_BLENDSTATE, sizeof(SVGACOTableDXBlendStateEntry) },
		{ SVGA_COTABLE_DEPTHSTENCIL, sizeof(SVGACOTableDXDepthStencilEntry) }, { SVGA_COTABLE_RASTERIZERSTATE, sizeof(SVGACOTableDXRasterizerStateEntry) },
		{ SVGA_COTABLE_SAMPLER, sizeof(SVGACOTableDXSamplerEntry) }, { SVGA_COTABLE_DXSHADER, sizeof(SVGACOTableDXShaderEntry) },
		{ SVGA_COTABLE_DXQUERY, sizeof(SVGACOTableDXQueryEntry) } };
	return k[t];
}
struct S3Context { S3Ctx x; S3Thing *self, *memory, *co[T_COUNT]; uint32_t have[T_COUNT]; };

template <class Os> struct S3Conn;
template <class Os> struct S3Card {
	typedef S3Conn<Os> Conn;
	struct Buffer { S3Mem data; uint64_t number; Conn *owner; bool held; };
	enum State { RUN, PREEMPTING, STARTING };
	Os &os;
	S3Limits lim;
	uint32_t caps = 0, caps2 = 0, sm = 0;
	uint64_t mostAll = 0, mostEach = 0;          // bytes in memory objects: all programs, one program
	// all below under the lock
	bool ready = false, lost = false, leaked = false;
	uint32_t gen = 0, calls = 0, connections = 0;
	uint64_t sent = 0, done = 0, bytes = 0, tried = 0;
	State state = RUN;
	S3Mem headers = {}, device = {};             // S3_BUFFERS headers; one device command: header, then its words
	S3Mem ot[5][2] = {};
	Buffer buf[S3_BUFFERS] = {};
	uint8_t free[S3_BUFFERS], queue[S3_BUFFERS];
	uint32_t frees = 0, queued = 0, refusedAt = 0, stalls = 0, quiet = 0;
	uint64_t looked = 0;
	uint64_t reached = 0;                                // by the card's fence; done: and every buffer up to it was reported finished
	uint64_t refusals[256] = {};
	S3Ids mobs, surfaces, contexts;
	S3Undo *undo = nullptr;
	S3List dying, stuck;                         // stuck: the card may use them until it is reset
	S3Account *accounts = nullptr;
	explicit S3Card(Os &o) : os(o), lim() {}

	SVGACBHeader *header(uint32_t i) { return (SVGACBHeader *)headers.va + i; }

	// ---- what the card can do; reads registers only. false: no 3D on it
	bool look(uint64_t ram)
	{
		caps = os.rd(SVGA_REG_CAPABILITIES);
		const uint32_t want = SVGA_CAP_COMMAND_BUFFERS | SVGA_CAP_CMD_BUFFERS_2 | SVGA_CAP_GBOBJECTS | SVGA_CAP_DX | SVGA_CAP_CAP2_REGISTER;
		if (caps == ~0u || (caps & want) != want) return false;
		caps2 = os.rd(SVGA_REG_CAP2);
		const S3Report r = { caps2, os.rd(SVGA_REG_MOB_MAX_SIZE), os.rd(SVGA_REG_GBOBJECT_MEM_SIZE_KB), os.rd(SVGA_REG_SUGGESTED_GBOBJECT_MEM_SIZE_KB) };
		if (!s3Limits(r, [this](uint32_t i) { return cap(i); }, &lim)) return false;
		sm = 40;
		if (cap(SVGA3D_DEVCAP_SM41) == 1) sm = 41;
		if (sm == 41 && (caps2 & SVGA_CAP2_DX2) && (caps2 & SVGA_CAP2_DX3) && cap(SVGA3D_DEVCAP_SM5) == 1) sm = 50;
		if (sm == 50 && cap(SVGA3D_DEVCAP_GL43) == 1) sm = 51;
		mostAll = ram / 4;
		mostEach = mostAll / 2 < 1ull << 30 ? mostAll / 2 : 1ull << 30;
		return true;
	}
	uint32_t cap(uint32_t i) { return os.cap(i); }

	// ---- pages for the card
	// The list of an object's pages: none for one page, one page of page numbers up to 2 MiB, two levels up to 1 GiB.
	bool list(const S3Mem &m, S3Mem *t)
	{
		*t = {};
		const uint64_t n = (m.bytes + 4095) >> 12, leaves = (n + 511) / 512;
		if (!n || leaves > 512) return false;
		if (n == 1) return true;
		if (!os.mem((leaves + (leaves > 1)) << 12, false, t)) return false;
		uint64_t *w = (uint64_t *)t->va;
		for (uint64_t i = 0; i < n; i++) w[i] = os.pa(m, i << 12) >> 12;
		if (leaves > 1) for (uint64_t i = 0; i < leaves; i++) w[leaves * 512 + i] = os.pa(*t, i << 12) >> 12;
		return true;
	}
	SVGAMobFormat format(const S3Mem &m) { return m.bytes <= 4096 ? SVGA3D_MOBFMT_PT64_0 : m.bytes <= 2u << 20 ? SVGA3D_MOBFMT_PT64_1 : SVGA3D_MOBFMT_PT64_2; }
	uint64_t root(const S3Mem &m, const S3Mem &t) { return (!t.va ? os.pa(m, 0) : os.pa(t, t.bytes - 4096)) >> 12; }

	// ---- the queue (lock held)
	void issue(uint32_t i)
	{
		Buffer &b = buf[i];
		if ((b.held = state != RUN)) return;
		header(i)->status = SVGA_CB_STATUS_NONE;
		os.barrier();
		os.command(os.pa(headers, i * sizeof(SVGACBHeader)) | SVGA_CB_CONTEXT_0);
	}
	uint32_t *start(uint32_t *i) { if (!frees) return nullptr; *i = free[--frees]; return (uint32_t *)buf[*i].data.va; }
	uint64_t finish(uint32_t i, uint32_t length, uint32_t cid, Conn *owner)
	{
		Buffer &b = buf[i];
		uint32_t *w = (uint32_t *)b.data.va + length / 4;
		b.number = ++sent;
		b.owner = owner;
		w[0] = SVGA_CMD_FENCE;
		w[1] = (uint32_t)b.number;
		SVGACBHeader *h = header(i);
		memset((void *)h, 0, sizeof *h);
		h->id = b.number;
		h->flags = cid == SVGA3D_INVALID_ID ? SVGA_CB_FLAG_NONE : SVGA_CB_FLAG_DX_CONTEXT;
		h->length = length + 8;
		h->ptr.pa = os.pa(b.data, 0);
		h->dxContext = cid == SVGA3D_INVALID_ID ? 0 : cid;      // without the flag it must be 0: VMware refuses the header otherwise (CB_HEADER_ERROR)
		queue[queued++] = (uint8_t)i;
		issue(i);
		return b.number;
	}
	template <class T> static uint32_t *say(uint32_t *w, uint32_t cmd, const T &body)
	{
		w[0] = cmd; w[1] = sizeof(T);
		memcpy(w + 2, &body, sizeof(T));
		return w + 2 + sizeof(T) / 4;
	}
	template <class T> bool one(uint32_t cmd, const T &body, uint64_t *number)
	{
		uint32_t i, *w = lost || !headers.va ? nullptr : start(&i);
		if (!w) return false;
		say(w, cmd, body);
		*number = finish(i, 8 + sizeof(T), SVGA3D_INVALID_ID, nullptr);
		return true;
	}
	void toDevice(uint32_t cmd, uint32_t a, uint32_t b, uint32_t words)
	{
		SVGACBHeader *h = (SVGACBHeader *)device.va;
		uint32_t *w = (uint32_t *)device.va + 64;
		w[0] = cmd; w[1] = a; w[2] = b;
		memset((void *)h, 0, sizeof *h);
		h->flags = SVGA_CB_FLAG_NO_IRQ;
		h->length = words * 4;
		h->ptr.pa = os.pa(device, 256);
		os.barrier();
		os.command(os.pa(device, 0) | SVGA_CB_CONTEXT_DEVICE);
	}
	void isLost(const char *why)
	{
		if (!lost) os.news("svga3d: the card is lost for 3D: %s (sent %llu, done %llu, %u waiting, state %u, first %u, card's number %u)", why, (unsigned long long)sent, (unsigned long long)done, queued, (unsigned)state,
		                   queued ? (unsigned)header(queue[0])->status : 99u, os.fence());
		lost = true;
	}
	bool wasRefused(uint64_t number) const { for (uint64_t r : refusals) if (r == number) return true; return false; }
	void drop(uint32_t place)
	{
		free[frees++] = queue[place];
		memmove(queue + place, queue + place + 1, --queued - place);
	}
	// The card stops at a command it refuses. That buffer is given up, a program's connection with it; the others are taken back and given again.
	void refused(uint32_t place)
	{
		Buffer &b = buf[queue[place]];
		const SVGACBHeader *h = header(queue[place]);
		uint32_t cmd = h->errorOffset < h->length && !(h->errorOffset & 3) ? ((uint32_t *)b.data.va)[h->errorOffset / 4] : 0;
		os.say("svga3d: refused, status %u, command %u at %u of %u, %s", (unsigned)h->status, cmd, h->errorOffset, h->length, b.owner ? "a program's" : "our own");
		if (b.owner) b.owner->broken = true;
		else {
			refusals[refusedAt++ % 256] = b.number;
			S3List keep;                             // things whose DESTROY did not run
			while (S3Thing *t = dying.take()) { if (t->after == b.number) stuck.add(t); else keep.add(t); }
			dying = keep;
		}
		drop(place);
		state = PREEMPTING;
		toDevice(SVGA_DC_CMD_PREEMPT, SVGA_CB_CONTEXT_0, 0, 3);
	}
	// what the card has done since; never waits
	void poll()
	{
		if (lost || !headers.va) return;
		const uint64_t was = done;
		// a number that isn't one of ours (all ones, a ring set up anew, nonsense) changes nothing
		const int32_t step = (int32_t)(os.fence() - (uint32_t)done);
		if (step > 0 && (uint64_t)step <= sent - done) reached = done + (uint32_t)step;
		if (state != RUN) {
			const uint32_t st = (uint32_t)((SVGACBHeader *)device.va)->status;
			if (st == SVGA_CB_STATUS_NONE) return;
			if (st != SVGA_CB_STATUS_COMPLETED) return isLost("it can't be started again after a refusal");
			if (state == PREEMPTING) { state = STARTING; return toDevice(SVGA_DC_CMD_START_STOP_CONTEXT, 1, SVGA_CB_CONTEXT_0, 3); }
			state = RUN;
			for (uint32_t i = 0; i < queued;) {
				Buffer &b = buf[queue[i]];
				const bool back = b.held || header(queue[i])->status == SVGA_CB_STATUS_PREEMPTED;
				if (back && b.owner && b.owner->broken) { drop(i); continue; }
				if (back) issue(queue[i]);
				i++;
			}
			tick();                                  // the refused one's number is reached, too
		}
		while (queued && !buf[queue[0]].held) {
			const uint32_t st = (uint32_t)header(queue[0])->status;
			if (st == SVGA_CB_STATUS_NONE) break;
			if (st == SVGA_CB_STATUS_COMPLETED) { drop(0); continue; }
			// anything but a bad command: the queue isn't as we left it (set up anew behind our back), nothing of ours may be there any more
			if (st != SVGA_CB_STATUS_COMMAND_ERROR) return isLost("its queue was set up anew, or it can't read ours");
			refused(0);
			break;
		}
		// A later fence doesn't stand for a buffer the card never fetched: what that one should have ended is still in use.
		const uint64_t most = queued ? buf[queue[0]].number - 1 : sent;
		if (reached > done) done = reached < most ? reached : most;
		if (done != was) stalls = 0;
		// The card's silence, whoever looks: a program that waits in short pieces starts each wait anew and would never see the loss.
		// A long gap between two looks counts for little: the whole machine may have stood still.
		const uint64_t now = os.ms(), gap = now - looked;
		looked = now;
		if (done != was || done == sent) quiet = 0;
		else if ((quiet += gap < S3_NAP_MOST ? (uint32_t)gap : (uint32_t)S3_NAP_MOST) >= S3_WAIT_MS) isLost("no answer");
	}
	void tick() { uint32_t i; if (start(&i)) finish(i, 0, SVGA3D_INVALID_ID, nullptr); }   // a fence alone
	// without the lock
	uint32_t nap(uint32_t round)                         // the ms it took
	{
		const uint64_t from = os.ms();
		os.nap(round);
		const uint32_t took = s3Spent(from, os.ms());
		os.lock();
		poll();
		// all done, but the last fence never came (a ring set up anew at that moment): ask once more
		if (!lost && done != sent && !queued && (stalls += took) >= 500) { stalls = 0; tick(); }
		os.unlock();
		return took;
	}

	// ---- giving back
	void dead(S3Obj *o) { S3Thing *t = (S3Thing *)o; t->after = 0; dying.add(t); }
	void uncharge(S3Account *a, uint64_t n) { if (a) a->bytes -= n; bytes -= n; }
	void leave(S3Account *a)
	{
		if (!a || --a->refs) return;
		for (S3Account **p = &accounts; *p; p = &(*p)->next) if (*p == a) { *p = a->next; break; }
		os.release(a, sizeof *a);
	}
	void letGo(S3Thing *t, S3List *out) { if (t->kind == S3_BO) uncharge(t->account, t->bytes); leave(t->account); t->account = nullptr; out->add(t); }
	void reap(S3List *out)
	{
		S3List rest;
		while (S3Thing *t = dying.take()) {
			if (t->gen != gen) letGo(t, out);        // the card was reset since
			else if (t->after && done >= t->after) {
				(t->kind == S3_BO ? mobs : t->kind == S3_SURFACE ? surfaces : contexts).give(t->id);
				letGo(t, out);
			} else rest.add(t);
		}
		dying = rest;
		uint32_t i, *w = nullptr, *begin = nullptr;
		if (lost || !headers.va) return;
		for (S3Thing *t = dying.first; t; t = t->next) {
			if (t->after) continue;
			if (!w && !(w = begin = start(&i))) return;
			if (t->kind == S3_BO) { SVGA3dCmdDestroyGBMob c = { t->id }; w = say(w, SVGA_3D_CMD_DESTROY_GB_MOB, c); }
			else if (t->kind == S3_SURFACE) { SVGA3dCmdDestroyGBSurface c = { t->id }; w = say(w, SVGA_3D_CMD_DESTROY_GB_SURFACE, c); }
			else { SVGA3dCmdDXDestroyContext c = { t->id }; w = say(w, SVGA_3D_CMD_DX_DESTROY_CONTEXT, c); }
			t->after = sent + 1;
			if ((w - begin) * 4 + 64 > S3_ROOM) break;
		}
		if (w) finish(i, (uint32_t)(w - begin) * 4, SVGA3D_INVALID_ID, nullptr);
	}
	void free_(S3List *l)                                // without the lock
	{
		while (S3Thing *t = l->take()) {
			if (!leaked) { os.unmem(&t->mem); os.unmem(&t->table); }      // a card that could not be stopped may write there for ever
			os.release(t, sizeof *t);
		}
	}
	// from a timer: nobody may be calling us while the last things of a closed program wait
	void tend()
	{
		if (!os.tryLock()) return;
		S3List out;
		poll(); reap(&out);
		os.unlock();
		free_(&out);
	}

	// ---- start and end
	bool waitDevice()
	{
		for (uint32_t i = 0, still = 0; still < S3_END_MS; i++) {
			const uint32_t st = (uint32_t)((SVGACBHeader *)device.va)->status;
			if (st != SVGA_CB_STATUS_NONE) return st == SVGA_CB_STATUS_COMPLETED;
			const uint64_t from = os.ms();
			os.nap(i);
			still += s3Spent(from, os.ms());
		}
		return false;
	}
	bool ids(S3Ids *s, uint32_t n) { s->at = 0; s->n = n & ~31u; return (s->bits = (uint32_t *)os.alloc(s->n / 8)) != nullptr; }
	void release()
	{
		S3Ids *const every[] = { &mobs, &surfaces, &contexts };
		for (S3Ids *s : every) { if (s->bits) os.release(s->bits, s->n / 8); *s = {}; }
		if (undo) os.release(undo, S3_JOURNAL * sizeof(S3Undo));
		undo = nullptr;
		if (leaked) { headers = device = {}; for (auto &b : buf) b = {}; for (auto &t : ot) t[0] = t[1] = {}; return; }
		os.unmem(&headers); os.unmem(&device);
		for (auto &b : buf) { os.unmem(&b.data); b = {}; }
		for (auto &t : ot) { os.unmem(&t[0]); os.unmem(&t[1]); }
	}
	S3Result bring()                                     // big lock held, nobody uses the card's 3D
	{
		// No table of screen targets: with it VMware Workstation 26 takes the plain picture (picture memory and UPDATE) off the screen until a reset,
		// and nothing but a screen target is shown from then on. Ours is the plain picture.
		static const struct { SVGAOTableType type; uint32_t entry; } kind[5] = {
			{ SVGA_OTABLE_MOB, sizeof(SVGAOTableMobEntry) }, { SVGA_OTABLE_SURFACE, sizeof(SVGAOTableSurfaceEntry) }, { SVGA_OTABLE_CONTEXT, sizeof(SVGAOTableContextEntry) },
			{ SVGA_OTABLE_SHADER, sizeof(SVGAOTableShaderEntry) }, { SVGA_OTABLE_DXCONTEXT, sizeof(SVGAOTableDXContextEntry) } };
		const uint32_t nSurfaces = lim.surfaces < 32768 ? lim.surfaces : 32768u, nContexts = lim.contexts < 256 ? lim.contexts : 256;
		const uint32_t n[5] = { S3_MOBS, nSurfaces, 1, 1, nContexts };
		bool ok = os.mem(4096, true, &headers) && os.mem(4096, true, &device) && ids(&mobs, S3_MOBS) && ids(&surfaces, nSurfaces) && ids(&contexts, nContexts) &&
		          (undo = (S3Undo *)os.alloc(S3_JOURNAL * sizeof(S3Undo)));
		frees = queued = 0;
		for (uint32_t i = 0; ok && i < S3_BUFFERS; i++) { ok = os.mem(S3_CHUNK, true, &buf[i].data); free[frees++] = (uint8_t)i; }
		for (uint32_t i = 0; ok && i < 5; i++) ok = os.mem(((uint64_t)n[i] * kind[i].entry + 4095) & ~4095ull, false, &ot[i][0]) && list(ot[i][0], &ot[i][1]);
		if (!ok) { leaked = false; release(); return S3_NO_MEMORY; }
		done = sent;
		state = RUN;
		lost = false;
		refusedAt = stalls = quiet = 0;
		memset(refusals, 0xff, sizeof refusals);
		// the ring word may still have an old number: ours go on from there, a jump can't be taken for progress
		sent = done = reached = (sent & ~0xffffffffull) + os.fence() + (1ull << 32);
		toDevice(SVGA_DC_CMD_START_STOP_CONTEXT, 1, SVGA_CB_CONTEXT_0, 3);
		if (!waitDevice()) { isLost("the queue doesn't start"); return S3_LOST; }
		uint64_t number = 0;
		os.lock();
		for (uint32_t i = 0; i < 5; i++) {
			SVGA3dCmdSetOTableBase64 c = {};
			c.type = kind[i].type;
			c.baseAddress = root(ot[i][0], ot[i][1]);
			c.sizeInBytes = (uint32_t)ot[i][0].bytes;
			c.ptDepth = format(ot[i][0]);
			one(SVGA_3D_CMD_SET_OTABLE_BASE64, c, &number);
		}
		os.unlock();
		const S3Result r = settle(number);
		for (uint32_t i = 0; r == S3_OK && i < 256; i++) if (refusals[i] != ~0ull) return S3_REFUSED;
		return r;
	}
	struct Look {                                        // for s3Wait
		S3Card &c; uint32_t naps = 0;
		uint64_t done() { c.os.lock(); c.poll(); const uint64_t d = c.done; c.os.unlock(); return d; }
		bool refused(uint64_t n) { c.os.lock(); const bool r = c.wasRefused(n); c.os.unlock(); return r; }
		bool gone() { return __atomic_load_n(&c.lost, __ATOMIC_RELAXED); }
		uint32_t nap() { return c.nap(naps++); }
	};
	S3Result settle(uint64_t number, uint32_t ms = S3_END_MS)
	{
		Look l{*this};
		const S3Result r = s3Wait(l, number, ms);
		if (r == S3_LOST) silent();
		return r;
	}
	void silent() { os.lock(); isLost("no answer"); os.unlock(); }

	// Everything off the card, its memory given back. Programs' connections stay, but are lost. For sleep, unload, and before a new start.
	void down()                                          // big lock held
	{
		os.lock();
		ready = false;
		const bool was = headers.va != nullptr;
		os.unlock();
		if (!was) return;
		for (uint32_t i = 0, still = 0;; i++) {          // calls end by themselves: each one's wait does
			os.lock();
			const uint32_t n = calls;
			if (n && still >= S3_END_MS) isLost("calls still wait");
			os.unlock();
			if (!n) break;
			const uint64_t from = os.ms();
			os.nap(i);
			still += s3Spent(from, os.ms());
		}
		// what closed programs left, then the tables, then the queue
		const uint32_t bad = refusedAt;
		for (uint32_t i = 0; dying.first && !lost && i < 64; i++) {
			S3List out;
			os.lock(); poll(); reap(&out); const uint64_t n = sent; os.unlock();
			free_(&out);
			settle(n);
		}
		bool quiet = !lost && settle(sent) == S3_OK;
		if (quiet) {
			uint64_t number = 0;
			os.lock();
			for (uint32_t i = 5; i--;) {
				SVGA3dCmdSetOTableBase64 c = {};
				c.type = (SVGAOTableType)(i == 4 ? (uint32_t)SVGA_OTABLE_DXCONTEXT : i);
				c.ptDepth = SVGA3D_MOBFMT_INVALID;
				one(SVGA_3D_CMD_SET_OTABLE_BASE64, c, &number);
			}
			os.unlock();
			quiet = settle(number) == S3_OK && state == RUN && refusedAt == bad;
			if (quiet) { toDevice(SVGA_DC_CMD_START_STOP_CONTEXT, 0, SVGA_CB_CONTEXT_0, 3); quiet = waitDevice(); }
		}
		// objects of programs that are still open: nobody has seen whether the real card forgets them with its tables, so it is switched off
		for (uint32_t i = 0; i < mobs.n / 32; i++) if (mobs.bits[i]) quiet = false;
		leaked = !quiet && !os.reset();
		if (leaked) os.say("svga3d: the card can't be stopped: its memory stays taken for good");
		S3List out;
		os.lock();
		gen++;                                           // from here on nothing old is known to the card
		S3List gone; gone.all(dying); gone.all(stuck);
		while (S3Thing *t = gone.take()) letGo(t, &out);
		done = sent;
		os.unlock();
		free_(&out);
		release();
	}
	// for a program that opens: the 3D side starts with the first one, and again after a sleep or a loss
	S3Result ensure()
	{
		os.bigLock();
		S3Result r = S3_OK;
		if (!ready || lost) {
			const uint64_t now = os.seconds();
			if (leaked || (tried && now - tried < 5)) r = S3_LOST;
			else {
				down();
				r = leaked ? S3_LOST : bring();
				if (r != S3_OK) { tried = now ? now : 1; os.say("svga3d: no start (%u)", (unsigned)r); down(); }
				else { tried = 0; os.lock(); ready = true; os.unlock(); }
			}
		}
		os.bigUnlock();
		return r;
	}
	void end() { os.bigLock(); down(); os.bigUnlock(); }
	void gone(const char *why) { os.lock(); if (headers.va) isLost(why); os.unlock(); }
};

// Host of svga3d_objects.h for one object being made
template <class Os> struct S3Make {
	S3Card<Os> &c;
	S3Account *a;
	S3Thing *t;
	S3Mem given = {};                                    // pages of the program, wired already
	uint32_t naps = 0;
	bool charge(uint64_t n)
	{
		c.os.lock();
		const bool ok = c.bytes <= c.mostAll && n <= c.mostAll - c.bytes && a->bytes <= c.mostEach && n <= c.mostEach - a->bytes;
		if (ok) { c.bytes += n; a->bytes += n; }
		c.os.unlock();
		return ok;
	}
	void uncharge(uint64_t n) { c.os.lock(); c.uncharge(a, n); c.os.unlock(); }
	bool pages(uint64_t n, S3Pages *p)
	{
		*p = { nullptr, n };
		if (given.h) { t->mem = given; given = {}; }
		else if (!c.os.mem(n, false, &t->mem)) return false;
		if (c.list(t->mem, &t->table)) return true;
		c.os.unmem(&t->mem);
		return false;
	}
	void unpages(S3Pages *) { c.os.unmem(&t->mem); c.os.unmem(&t->table); }
	uint32_t id(uint32_t k) { c.os.lock(); const uint32_t i = (k == S3_BO ? c.mobs : k == S3_SURFACE ? c.surfaces : c.contexts).take(); c.os.unlock(); return i; }
	void unid(uint32_t k, uint32_t i) { c.os.lock(); (k == S3_BO ? c.mobs : k == S3_SURFACE ? c.surfaces : c.contexts).give(i); c.os.unlock(); }
	bool put(uint32_t what, S3Obj *o, const ansvga_surface_create *s, S3Pages *, uint64_t *number)
	{
		bool ok = false;
		c.os.lock();
		if (what == S3_DEFINE_MOB) {
			SVGA3dCmdDefineGBMob64 m = {};
			m.mobid = o->id; m.ptDepth = c.format(t->mem); m.base = c.root(t->mem, t->table); m.sizeInBytes = (uint32_t)o->bytes;
			ok = c.one(SVGA_3D_CMD_DEFINE_GB_MOB64, m, number);
		} else if (what == S3_DEFINE_SURFACE) {
			SVGA3dCmdDefineGBSurface_v4 m = {};
			m.sid = o->id;
			m.surfaceFlags = s->flags;
			m.format = (SVGA3dSurfaceFormat)s->format;
			m.numMipLevels = s->mip_levels;
			m.multisampleCount = s->samples > 1 ? s->samples : 0;
			m.multisamplePattern = s->samples > 1 ? SVGA3D_MS_PATTERN_STANDARD : SVGA3D_MS_PATTERN_NONE;
			m.qualityLevel = s->samples > 1 ? SVGA3D_MS_QUALITY_FULL : SVGA3D_MS_QUALITY_NONE;
			m.autogenFilter = SVGA3D_TEX_FILTER_NONE;
			m.size.width = s->width; m.size.height = s->height; m.size.depth = s->depth;
			m.arraySize = s->array_size;                 // 1 for what is no array: VMware refuses 0 in this command
			m.bufferByteStride = s->byte_stride;
			ok = c.one(SVGA_3D_CMD_DEFINE_GB_SURFACE_V4, m, number);
		} else if (what == S3_BIND_SURFACE) { SVGA3dCmdBindGBSurface m = { o->id, o->bo->id }; ok = c.one(SVGA_3D_CMD_BIND_GB_SURFACE, m, number); }
		else if (what == S3_DESTROY_SURFACE) { SVGA3dCmdDestroyGBSurface m = { o->id }; ok = c.one(SVGA_3D_CMD_DESTROY_GB_SURFACE, m, number); }
		else if (what == S3_DESTROY_MOB) { SVGA3dCmdDestroyGBMob m = { o->id }; ok = c.one(SVGA_3D_CMD_DESTROY_GB_MOB, m, number); }
		c.os.unlock();
		return ok;
	}
	uint64_t done() { typename S3Card<Os>::Look l{c}; return l.done(); }
	bool refused(uint64_t n) { typename S3Card<Os>::Look l{c}; return l.refused(n); }
	bool gone() { return __atomic_load_n(&c.lost, __ATOMIC_RELAXED); }
	uint32_t nap() { return c.nap(naps++); }
	void strand(uint64_t) {}                             // keep() below puts the thing where the reset finds it
};

// What one open connection has. order: one call at a time that makes, ends or submits; it may nap with it (at most until the card counts as lost).
template <class Os> struct S3Conn {
	S3Card<Os> &c;
	S3Account *account = nullptr;
	uint32_t gen = 0;
	bool open = false, broken = false, closing = false;
	S3Check<S3Conn> check;
	struct Names { S3Thing **v; uint32_t n, low, used; } bo = {}, surface = {};
	S3Context *ctx[ANSVGA_MAX_CONTEXTS] = {};
	uint64_t number[S3_UNDER_WAY] = {}, last = 0, seen = 0;     // fences: the submit each stands for
	S3Error error = {};
	uint32_t *copy = nullptr, room = 0;
	S3Conn(S3Card<Os> &card) : c(card), check(*this, nullptr, card.lim) {}

	// host of S3Check (lock held)
	S3Obj *find(uint32_t kind, uint32_t h) { Names &n = kind == S3_BO ? bo : surface; return h < n.n ? n.v[h] : nullptr; }
	void *alloc(uint64_t n) { return c.os.alloc(n); }
	void release(void *p, uint64_t n) { c.os.release(p, n); }
	void dead(S3Obj *o) { c.dead(o); }

	S3Result start(const void *program)
	{
		const S3Result r = c.ensure();
		if (r != S3_OK) return r;
		S3Account *fresh = (S3Account *)c.os.alloc(sizeof(S3Account));
		if (!fresh) return S3_NO_MEMORY;
		c.os.lock();
		S3Account *a = c.accounts;
		while (a && a->program != program) a = a->next;
		if (!a) { a = fresh; fresh = nullptr; a->program = program; a->next = c.accounts; c.accounts = a; }
		const bool ok = c.ready && !c.lost && c.connections < S3_CONNECTIONS && a->connections < S3_CONNECTIONS_EACH;
		a->refs++;
		if (ok) { account = a; a->connections++; c.connections++; gen = c.gen; open = true; }
		else c.leave(a);
		c.os.unlock();
		if (fresh) c.os.release(fresh, sizeof *fresh);
		return ok ? S3_OK : S3_NO_ROOM;
	}
	bool isLost() const { return broken || c.lost || !c.ready || gen != c.gen; }
	bool enter()
	{
		c.os.lock();
		const bool ok = open && !closing && !isLost();
		if (ok) c.calls++;
		c.os.unlock();
		return ok;
	}
	void leave()
	{
		S3List out;
		c.os.lock();
		c.poll(); c.reap(&out);
		c.calls--;
		c.os.unlock();
		c.free_(&out);
	}
	// the caller has seen to it that no call is under way. Never waits for the card.
	void end()
	{
		if (!open) return;
		open = false;
		for (uint32_t i = 0; i < bo.n; i++) if (bo.v[i] && bo.v[i]->map) { c.os.unmap(bo.v[i]->map); bo.v[i]->map = nullptr; }
		S3List out;
		c.os.lock();
		for (uint32_t i = 0; i < c.queued; i++) if (c.buf[c.queue[i]].owner == this) c.buf[c.queue[i]].owner = nullptr;
		for (auto &x : ctx) if (x) { endContext(x); }
		Names *const names[] = { &surface, &bo };
		for (Names *n : names) for (uint32_t i = 0; i < n->n; i++) if (n->v[i]) check.unref(n->v[i]);
		c.poll(); c.reap(&out);
		c.connections--;
		account->connections--;
		c.leave(account);
		c.os.unlock();
		c.free_(&out);
		for (auto &x : ctx) if (x) { c.os.release(x, sizeof *x); x = nullptr; }
		for (Names *n : names) { if (n->v) c.os.release(n->v, n->n * sizeof(S3Thing *)); *n = {}; }
		if (copy) c.os.release(copy, room);
		copy = nullptr;
	}

	// ---- objects
	S3Thing *thing()
	{
		S3Thing *t = (S3Thing *)c.os.alloc(sizeof(S3Thing));
		if (!t) return nullptr;
		c.os.lock(); t->gen = c.gen; t->account = account; account->refs++; c.os.unlock();
		return t;
	}
	// one that was not made. A silent card may have it all the same: then it stays until the card is reset.
	void unmade(S3Thing *t, S3Result r)
	{
		if (r == S3_LOST) c.silent();
		c.os.lock();
		if (r == S3_LOST && t->id != ~0u) { if (t->gen == c.gen) c.stuck.add(t); else c.dying.add(t); t = nullptr; }
		else c.leave(t->account);
		c.os.unlock();
		if (t) c.os.release(t, sizeof *t);
	}
	S3Result name(Names &n, uint32_t most, S3Thing *t, uint32_t *handle)       // places are found or made before the thing is
	{
		c.os.lock();
		uint32_t i = n.low;
		while (i < n.n && n.v[i]) i++;
		if (i == n.n) {
			const uint32_t want = n.n ? n.n * 2 : 64;
			S3Thing **v = n.n >= most ? nullptr : (S3Thing **)c.os.alloc(want * sizeof *v);
			if (!v) { c.os.unlock(); return n.n >= most ? S3_NO_ROOM : S3_NO_MEMORY; }
			if (n.v) { memcpy(v, n.v, n.n * sizeof *v); c.os.release(n.v, n.n * sizeof *v); }
			n.v = v; n.n = want;
		}
		n.v[i] = t; n.low = i + 1; n.used++;
		*handle = i;
		c.os.unlock();
		return S3_OK;
	}
	S3Result memory(uint64_t n, const S3Mem *given, S3Thing **out)
	{
		S3Thing *t = thing();
		S3Mem mine = given ? *given : S3Mem{};
		if (!t) { c.os.unmem(&mine); return S3_NO_MEMORY; }
		S3Make<Os> m{c, account, t, mine};
		S3Pages p;
		t->id = ~0u;
		const S3Result r = s3MakeMob(m, c.lim, n, t, &p);
		c.os.unmem(&m.given);                        // refused before it was looked at
		if (r != S3_OK) { unmade(t, r); return r; }
		*out = t;
		return r;
	}
	S3Result boCreate(uint64_t n, const S3Mem *given, uint32_t *handle, uint64_t *real)
	{
		S3Thing *t;
		S3Result r = memory(n, given, &t);
		if (r != S3_OK) return r;
		*real = t->bytes;
		if ((r = name(bo, ANSVGA_MAX_BOS, t, handle)) != S3_OK) { c.os.lock(); check.unref(t); c.os.unlock(); }
		return r;
	}
	bool forget(Names &n, uint32_t h)
	{
		c.os.lock();
		S3Thing *t = h < n.n ? n.v[h] : nullptr;
		void *map = nullptr;
		if (t) { map = t->map; t->map = nullptr; n.v[h] = nullptr; if (h < n.low) n.low = h; n.used--; }
		c.os.unlock();
		if (map) c.os.unmap(map);                    // the program's view first, the pages may go after that
		c.os.lock();
		if (t) check.unref(t);
		c.os.unlock();
		return t != nullptr;
	}
	S3Result surfaceCreate(const ansvga_surface_create &s, ansvga_surface_created *made)
	{
		S3Limits any = c.lim; any.surface = ~0ull;
		const uint64_t n = s3SurfaceBytes(s, any);
		if (!n) return S3_BAD;
		if (n > c.lim.surface) return S3_TOO_BIG;
		*made = { ANSVGA_INVALID, s.bo, n };
		S3Result r;
		if (s.bo == ANSVGA_INVALID) { uint64_t real; if ((r = boCreate(n, nullptr, &made->bo, &real)) != S3_OK) return r; }
		S3Thing *t = thing();
		if (!t) { if (s.bo == ANSVGA_INVALID) forget(bo, made->bo); return S3_NO_MEMORY; }
		S3Make<Os> m{c, account, t};
		c.os.lock(); S3Obj *mem = find(S3_BO, made->bo); c.os.unlock();
		t->id = ~0u;
		r = s3MakeSurface(m, c.lim, s, mem, t);
		if (r == S3_OK) {
			c.os.lock(); mem->refs++; c.os.unlock();
			if ((r = name(surface, ANSVGA_MAX_SURFACES, t, &made->sid)) != S3_OK) { c.os.lock(); check.unref(t); c.os.unlock(); }
		} else unmade(t, r);
		if (r != S3_OK && s.bo == ANSVGA_INVALID) forget(bo, made->bo);
		return r;
	}

	// ---- contexts
	template <class T> S3Result tell(uint32_t cmd, const T &body)
	{
		uint64_t n = 0;
		S3Make<Os> m{c, account, nullptr};
		for (uint32_t still = 0;;) {
			c.os.lock();
			const bool ok = c.one(cmd, body, &n);
			c.os.unlock();
			if (ok) break;
			if (m.gone() || still >= S3_WAIT_MS) { c.silent(); return S3_LOST; }
			still += m.nap();
		}
		return c.settle(n, S3_WAIT_MS);
	}
	void endContext(S3Context *x)                        // lock held. The context first, then what it used
	{
		if (x->self) c.dead(x->self);
		if (x->memory) check.unref(x->memory);
		for (auto &t : x->co) if (t) check.unref(t);
		check.end(&x->x);
		x->self = x->memory = nullptr;
	}
	S3Result contextCreate(uint32_t *handle)
	{
		uint32_t h = 0;
		while (h < ANSVGA_MAX_CONTEXTS && ctx[h]) h++;
		if (h == ANSVGA_MAX_CONTEXTS) return S3_NO_ROOM;
		S3Context *x = (S3Context *)c.os.alloc(sizeof(S3Context));
		S3Thing *self = x ? thing() : nullptr;
		S3Result r = S3_NO_MEMORY;
		if (self) {
			S3Make<Os> m{c, account, self};
			*(S3Obj *)self = {};
			self->refs = 1; self->kind = S3_CONTEXT;
			self->id = m.id(S3_CONTEXT);
			r = self->id == ~0u ? S3_NO_ROOM : memory(sizeof(SVGADXContextMobFormat), nullptr, &x->memory);
			if (r != S3_OK && self->id != ~0u) m.unid(S3_CONTEXT, self->id);
			if (r == S3_OK) {
				SVGA3dCmdDXDefineContext d = { self->id };
				SVGA3dCmdDXBindContext b = {};
				b.cid = self->id; b.mobid = x->memory->id;
				r = tell(SVGA_3D_CMD_DX_DEFINE_CONTEXT, d);
				// refused: a number the card holds to be in use isn't given out again before the next start, else every program would run into it
				if (r == S3_OK && (r = tell(SVGA_3D_CMD_DX_BIND_CONTEXT, b)) == S3_REFUSED) { c.os.lock(); c.dead(self); c.os.unlock(); self = nullptr; }
				if (r != S3_OK) { c.os.lock(); if (r == S3_LOST) c.stuck.add((S3Thing *)x->memory); else check.unref(x->memory); c.os.unlock(); }
			} else if (r == S3_LOST) self->id = ~0u;             // never told to the card
			if (r != S3_OK && self) unmade(self, r);
		}
		if (r != S3_OK) { if (x) c.os.release(x, sizeof *x); return r; }
		x->self = self;
		x->x.handle = h; x->x.id = self->id;
		c.os.lock(); ctx[h] = x; c.os.unlock();
		*handle = h;
		return S3_OK;
	}
	bool contextDestroy(uint32_t h)
	{
		if (h >= ANSVGA_MAX_CONTEXTS || !ctx[h]) return false;
		c.os.lock();
		S3Context *x = ctx[h];
		ctx[h] = nullptr;
		endContext(x);
		c.os.unlock();
		c.os.release(x, sizeof *x);
		return true;
	}
	static bool shortOf(const S3Context *x, uint32_t t) { return x->x.need[t] > x->have[t]; }
	S3Result grow(S3Context *x)
	{
		for (uint32_t t = 0; t < T_COUNT; t++) {
			if (!shortOf(x, t)) continue;
			const S3TableKind k = s3TableKind(t);
			uint32_t n = x->have[t] * 2 > x->x.need[t] ? x->have[t] * 2 : x->x.need[t];
			if (n > s3Limit(t)) n = s3Limit(t);
			S3Thing *bigger, *old = x->co[t];
			S3Result r = memory((uint64_t)n * k.entry, nullptr, &bigger);
			if (r != S3_OK) return r;
			SVGA3dCmdDXSetCOTable s = {};
			s.cid = x->x.id; s.mobid = bigger->id; s.type = (SVGACOTableType)k.type;
			if (old) {
				SVGA3dCmdDXReadbackCOTable rb = {};
				rb.cid = x->x.id; rb.type = s.type;
				r = tell(SVGA_3D_CMD_DX_READBACK_COTABLE, rb);
				if (r == S3_OK) memcpy(bigger->mem.va, old->mem.va, old->bytes);
				s.validSizeInBytes = x->have[t] * k.entry;
			}
			if (r == S3_OK) r = tell(SVGA_3D_CMD_DX_SET_COTABLE, s);
			c.os.lock();
			if (r == S3_OK) {
				x->co[t] = bigger;
				x->have[t] = (uint32_t)(bigger->bytes / k.entry);
				if (x->have[t] > s3Limit(t)) x->have[t] = s3Limit(t);
				if (old) check.unref(old);
			} else if (r == S3_LOST) c.stuck.add(bigger);
			else check.unref(bigger);
			c.os.unlock();
			if (r != S3_OK) return r;
		}
		return S3_OK;
	}

	// ---- submit
	// bytes from `at` that go into one buffer; whole commands. 0: one doesn't fit (the check refuses such a length anyway)
	static uint32_t part(const uint32_t *w, uint32_t bytes, uint32_t at)
	{
		uint32_t n = 0;
		while (at + n < bytes) {
			const uint32_t left = bytes - at - n, len = left >= 8 ? w[(at + n) / 4 + 1] : ~0u;
			if (len > left - 8 || (len & 3) || len > S3_ROOM - 8) return 0;
			if (n + 8 + len > S3_ROOM) break;
			n += 8 + len;
		}
		return n;
	}
	uint64_t reached() { while (seen < last && c.done >= number[(seen + 1) % S3_UNDER_WAY]) seen++; return seen; }   // lock held
	enum Sent { SENT, BUSY, FAULT, REFUSED_STREAM, OTHER };
	// from(dst, bytes): copies the stream from the program, once for each look at it
	template <class From> Sent submit(uint32_t cid, uint32_t bytes, From from, uint64_t *fence, S3Result *why)
	{
		*why = S3_BAD;
		if ((bytes & 3) || bytes > ANSVGA_MAX_STREAM) return OTHER;
		S3Context *x = nullptr;
		if (cid != ANSVGA_INVALID && (cid >= ANSVGA_MAX_CONTEXTS || !(x = ctx[cid]))) return OTHER;
		if (bytes > room) {
			uint32_t want = 16384;
			while (want < bytes) want *= 2;
			uint32_t *p = (uint32_t *)c.os.alloc(want);
			if (!p) { *why = S3_NO_MEMORY; return OTHER; }
			if (copy) c.os.release(copy, room);
			copy = p; room = want;
		}
		S3Make<Os> m{c, account, nullptr};
		for (uint32_t round = 0; round < 4; round++) {           // again when a table had to grow; a program that changes its stream meanwhile gets BUSY
			if (bytes && !from(copy, bytes)) return FAULT;
			uint32_t parts = 0;
			for (uint32_t at = 0, n; at < bytes; at += n, parts++) if (!(n = part(copy, bytes, at))) { parts = 0; break; }
			if (!parts) parts = 1;                           // empty, or a length the check will refuse
			c.os.lock();
			uint64_t was = c.done;
			for (uint32_t still = 0; c.frees < parts || last - reached() >= S3_UNDER_WAY;) {
				if (c.done != was) { was = c.done; still = 0; }
				const bool gone = isLost();
				c.os.unlock();
				if (gone) { *why = S3_LOST; return OTHER; }
				if (still >= S3_WAIT_MS) return BUSY;
				still += m.nap();
				c.os.lock();
			}
			if (isLost()) { c.os.unlock(); *why = S3_LOST; return OTHER; }
			check.undo = c.undo;
			if (!check.stream(x ? &x->x : nullptr, copy, bytes, c.sent + parts, &error)) { c.os.unlock(); return REFUSED_STREAM; }
			bool small = false;
			for (uint32_t t = 0; x && t < T_COUNT; t++) small |= shortOf(x, t);
			if (small) {
				check.rollback();
				c.os.unlock();
				*why = grow(x);
				if (*why != S3_OK) return OTHER;
				continue;
			}
			uint32_t at = 0;
			do {
				uint32_t i = 0, n = part(copy, bytes, at), *w = c.start(&i);
				if (n) memcpy(w, (uint8_t *)copy + at, n);
				number[(last + 1) % S3_UNDER_WAY] = c.finish(i, n, x ? x->x.id : SVGA3D_INVALID_ID, this);
				at += n;
			} while (at < bytes);
			*fence = ++last;
			check.commit();
			c.os.unlock();
			return SENT;
		}
		return BUSY;
	}
	// ---- waiting. nap(round): false when the time is over. Ends at the latest when the card counts as lost.
	template <class More> S3Result until(uint64_t n, More more)
	{
		uint64_t was = 0;
		for (uint32_t i = 0, still = 0;; i++) {
			c.os.lock();
			c.poll();
			const uint64_t d = c.done;
			const bool gone = isLost() || closing;
			c.os.unlock();
			if (d >= n && !gone) return S3_OK;
			if (gone) return S3_LOST;
			if (d != was) { was = d; still = 0; }
			if (still >= S3_WAIT_MS) { c.silent(); return S3_LOST; }
			if (!more()) return S3_NO_ROOM;              // the time is over
			still += c.nap(i);
		}
	}
	template <class More> S3Result boWait(uint32_t h, More more)
	{
		c.os.lock();
		S3Obj *o = find(S3_BO, h);
		const uint64_t n = !o ? 0 : o->seq < c.sent ? o->seq : c.sent;
		c.os.unlock();
		return o ? until(n, more) : S3_BAD;
	}
	template <class More> S3Result fenceWait(uint64_t f, More more)
	{
		c.os.lock();
		const bool ok = f <= last;
		const uint64_t n = !ok || f <= reached() ? 0 : number[f % S3_UNDER_WAY];
		c.os.unlock();
		return ok ? until(n, more) : S3_BAD;         // a lost connection's fences are lost, too: what it drew is not there
	}
	uint64_t fenceDone() { c.os.lock(); c.poll(); const uint64_t f = reached(); c.os.unlock(); return f; }
	bool param(uint64_t p, uint64_t *v)
	{
		uint64_t n = 0;
		switch (p) {
		case ANSVGA_PARAM_ABI: *v = ANSVGA_ABI; return true;
		case ANSVGA_PARAM_HW_CAPS: *v = c.caps; return true;
		case ANSVGA_PARAM_HW_CAPS2: *v = c.caps2; return true;
		case ANSVGA_PARAM_MAX_BO: *v = c.lim.surface; return true;
		case ANSVGA_PARAM_MAX_MEMORY: *v = c.mostEach; return true;
		case ANSVGA_PARAM_MAX_STREAM: *v = ANSVGA_MAX_STREAM; return true;
		case ANSVGA_PARAM_SM: *v = c.sm; return true;
		case ANSVGA_PARAM_LOST: c.os.lock(); c.poll(); *v = isLost(); c.os.unlock(); return true;
		case ANSVGA_PARAM_REFUSED_AT: *v = error.at; return true;
		case ANSVGA_PARAM_REFUSED_CMD: *v = error.cmd; return true;
		case ANSVGA_PARAM_REFUSED_WHY: *v = error.why; return true;
		case ANSVGA_PARAM_OBJECTS:
			c.os.lock();
			n = bo.used + surface.used;
			for (auto &x : ctx) n += x != nullptr;
			for (S3Thing *t = c.dying.first; t; t = t->next) n += t->account == account;
			c.os.unlock();
			*v = n;
			return true;
		}
		return false;
	}
};
