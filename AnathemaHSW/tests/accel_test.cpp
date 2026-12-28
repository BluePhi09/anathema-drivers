// The user client's backend (accel_hsw.cpp) on the simulated chip: address checks, a full queue, a client that hangs, pages after
// an unmap, an engine that goes away under open connections. SPDX-License-Identifier: MIT
#define HGT_TESTS
#include "sim.h"
#define AGPU_LEAVES
#include "../accel_hsw.h"
#include "../../NVClean/src/accel.h"
#include <memory>
static int fails, notified, locked, locks, works;
#define CHECK(c) do { if (!(c)) { printf("FAIL accel:%d %s\n", __LINE__, #c); fails++; } } while (0)
static Sim *sim; static Hgt *h; static bool pump = true;
void hswLock() { locks++; if (locked++) { printf("FAIL: the lock is taken twice\n"); abort(); } }
void hswUnlock() { locked--; }
void hswWork() { works++; if (pump && h) { hswLock(); hgtPump(h); hswUnlock(); } }
static void (*meanwhile)(); void hswSleepMs(uint32_t) { if (meanwhile) meanwhile(); hswLock(); hgtPump(h); sim->t += 1000000; hswUnlock(); }
static HgtOwner self; HgtOwner hswSelf() { return self; }
static int leavingNow; int hswLeaving() { return leavingNow; }
static int asked, refuse, blocks;                        // requests for memory: the refuse-th is refused, negative: and all later ones, 0: none
static bool no() { asked++; return refuse && (refuse < 0 ? asked >= -refuse : asked == refuse); }
void *hswAlloc(size_t n) { if (no()) return nullptr; blocks++; return calloc(1, n); }
void hswFree(void *p, size_t) { blocks -= p != nullptr; free(p); }

struct Prog {                                           // what a program has: a connection, a channel, a page of commands and one of data
	nvc_accel_conn *c = nullptr; nvc_accel_chan *ch = nullptr; nvc_accel_bo *b = nullptr; HgtMem m{}; uint64_t seq = 0; HgtOps o;
	Prog() : o(sim->ops()) { o.alloc(o.ctx, 2, &m); CHECK(!nvc_accel_open(&c) && !nvc_accel_vm_init(c, 0, 0) && !nvc_accel_bo_pages(c, m.bus, 2, 1, &b) && !nvc_accel_map(c, b, 0, 0x10000, 8192, 0) && !nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, nullptr, nullptr, 0, 0, &ch)); }
	~Prog() { if (ch) nvc_accel_chan_free(c, ch); nvc_accel_unmap(c, 0x10000, 8192); nvc_accel_bo_free(c, b); nvc_accel_close(c); o.free(o.ctx, &m); }
	uint32_t *p() { return (uint32_t *)m.cpu; }
	int store(uint32_t v, uint32_t n = 1) { const uint32_t d[] = {MI(OP_STORE_DW, 2), 0, 0x11000, v, MI(OP_BATCH_END, 0), 0}; memcpy(p(), d, sizeof d); std::vector<agpu_exec_push> x(n, {0x10000, sizeof d, 0}); return nvc_accel_chan_push(ch, x.data(), n, &seq); }
	void wait() { for (int i = 0; i < 100000 && nvc_accel_chan_completed(ch) < seq && !nvc_accel_chan_error(ch); i++) hswSleepMs(1); }
};
// no memory: each request refused once, alone and with all later ones, from the engine's start to a program's end. Whoever gets no memory
// is told, the others' jobs go on, and nothing is left behind
static void noMemory()
{
	int places = 0;
	for (int all = 0; all < 2; all++) for (int at = 1;; at++) {
		std::unique_ptr<Sim> s(new Sim()); sim = s.get();
		std::unique_ptr<Hgt> hp(new Hgt());
		static bool (*real)(void *, uint32_t, HgtMem *);
		HgtOps o = s->ops(); real = o.alloc;
		o.alloc = [](void *x, uint32_t n, HgtMem *m) { return !no() && real(x, n, m); };
		const int had = blocks; bool past = false;
		asked = 0; refuse = all ? -at : at;
		if (!hgtStart(hp.get(), &o, (uint64_t)BORDER << 12)) {
			h = hp.get(); hswAccelUse(h, 0x412);
			{ refuse = 0; const int upTo = asked; Prog other; CHECK(!other.store(40)); other.wait(); asked = upTo; refuse = all ? -at : at;       // a program that draws already
			nvc_accel_conn *c = nullptr; nvc_accel_bo *b = nullptr; nvc_accel_chan *ch = nullptr; HgtMem m{}; CHECK(real(sim->ops().ctx, 2, &m));
			const bool ok = !nvc_accel_open(&c) && !nvc_accel_vm_init(c, 0, 0) && !nvc_accel_bo_pages(c, m.bus, 2, 1, &b) && !nvc_accel_map(c, b, 0, 0x10000, 8192, 0) && !nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, nullptr, nullptr, 0, 0, &ch);
			CHECK(ok || (refuse && asked >= at));
			CHECK(!other.store(41)); other.wait(); CHECK(other.p()[1024] == 41);
			past = asked < at; refuse = 0;
			if (ch) nvc_accel_chan_free(c, ch);
			if (c) { nvc_accel_unmap(c, 0x10000, 8192); if (b) nvc_accel_bo_free(c, b); nvc_accel_close(c); }
			sim->ops().free(sim->ops().ctx, &m);
			Prog later; CHECK(!later.store(42)); later.wait(); CHECK(later.p()[1024] == 42); }                        // there is memory again
			hswLock(); hswAccelUse(nullptr, 0); hgtStop(h); hswUnlock(); h = nullptr;
		} else { refuse = 0; hgtStop(hp.get()); }
		if (s->allocs || s->violations || locked || blocks != had) { printf("FAIL accel: place %d%s: %d buffers, %d blocks left, %d violations, lock %d\n", at, all ? " and later" : "", s->allocs, blocks - had, s->violations, locked); fails++; }
		if (past) break;
		places++;
	}
	CHECK(places > 20); printf("accel: no memory: %d places\n", places);
	sim = nullptr;
}
int main()
{
	noMemory();
	std::unique_ptr<Sim> s(new Sim()); sim = s.get();
	std::unique_ptr<Hgt> hp(new Hgt()); h = hp.get();
	nvc_accel_conn *none;
	CHECK(nvc_accel_open(&none) == AGPU_ENODEV && !nvc_accel_ready());
	HgtOps o = s->ops(); CHECK(!hgtStart(h, &o, (uint64_t)BORDER << 12));
	hswAccelUse(h, 0x412); nvc_accel_set_notify([] { notified++; });
	{
		Prog a, b;
		CHECK(!a.store(7) && !b.store(8)); a.wait(); b.wait();
		CHECK(a.p()[1024] == 7 && b.p()[1024] == 8);
		CHECK(!a.store(9, 512)); a.wait(); CHECK(a.p()[1024] == 9 && nvc_accel_chan_completed(a.ch) == a.seq);
		// a call puts its job on the ring itself only if the engine is its client's: a change takes 0.1 ms under the lock, that is for the worker, which is told at once
		{ pump = false; const HgtSpace *had = h->cur; CHECK(had && had->idx && hgtIdle(h)); Prog &own = a, &other = b;        // a had the last job above
		  works = 0; CHECK(!own.store(31) && h->cur == had && h->issued != h->done && works); own.wait(); works = 0; CHECK(!other.store(32) && h->cur == had && h->issued == h->done && h->put != h->done && works == 1); pump = true; hswWork(); other.wait(); CHECK(own.p()[1024] == 31 && other.p()[1024] == 32); }
		// a full queue: 512 pushes from each of six, while nothing is looked at in between
		{ std::vector<std::unique_ptr<Prog>> v; for (int i = 0; i < 6; i++) v.emplace_back(new Prog());
		  pump = false; for (int i = 0; i < 6; i++) for (int k = 0; k < 3; k++) CHECK(!v[i]->store(100 + i, 512));
		  pump = true; for (int i = 0; i < 6; i++) { v[i]->wait(); CHECK(v[i]->p()[1024] == 100u + i); } }
		// turned away while it ends: it doesn't wait. With only a signal it may ask again, unless a part runs already; with room it isn't turned away
		{ agpu_exec_push x = {0x10000, 24, 0}; uint64_t q; memset(h->copyUsed, 1, sizeof h->copyUsed);
		  leavingNow = HSW_GOES; CHECK(nvc_accel_chan_push(a.ch, &x, 1, &q) == AGPU_ENODEV); leavingNow = HSW_CALLED; CHECK(nvc_accel_chan_push(a.ch, &x, 1, &q) == AGPU_EBUSY); memset(h->copyUsed, 0, sizeof h->copyUsed);
		  CHECK(!a.store(21)); a.wait(); CHECK(a.p()[1024] == 21);
		  std::vector<agpu_exec_push> two(32, x); pump = false; memset(h->copyUsed, 1, sizeof h->copyUsed); memset(h->copyUsed + 512, 0, 8);      // room for the first of two jobs
		  CHECK(nvc_accel_chan_push(a.ch, two.data(), 32, &q) == AGPU_ENODEV && h->put - h->done == 1 && nvc_accel_chan_room(a.ch) == ~0u);
		  leavingNow = 0; CHECK(nvc_accel_chan_room(a.ch) == 63 * 16); memset(h->copyUsed, 0, 512); memset(h->copyUsed + 520, 0, sizeof h->copyUsed - 520);
		  pump = true; a.seq = q; a.wait(); CHECK(!nvc_accel_chan_error(a.ch) && !a.store(23)); a.wait(); CHECK(a.p()[1024] == 23); }
		CHECK(nvc_accel_chan_push(a.ch, nullptr, 0, &a.seq) == 0 && nvc_accel_chan_completed(a.ch) == a.seq);
		// refused: odd and high addresses, kinds, more than the buffer, pages an entry can't name
		agpu_exec_push bad[] = {{0x10004, 24, 0}, {1ull << 31, 24, 0}, {(1ull << 31) - 8, 24, 0}, {0x100010000ull, 24, 0}};
		uint64_t q; for (auto &x : bad) CHECK(nvc_accel_chan_push(a.ch, &x, 1, &q) == AGPU_EINVAL);
		CHECK(nvc_accel_map(a.c, a.b, 0, 0x20000, 8192, 1) == AGPU_EINVAL && nvc_accel_map(a.c, a.b, 4096, 0x20000, 8192, 0) == AGPU_EINVAL && nvc_accel_map(a.c, a.b, 0, (1ull << 31) - 4096, 8192, 0) == AGPU_EINVAL
		      && nvc_accel_map(a.c, a.b, 0, 0x100000000ull, 4096, 0) == AGPU_EINVAL);
		uint64_t high = 1ull << 39; nvc_accel_bo *x; CHECK(nvc_accel_bo_pages(a.c, &high, 1, 1, &x) == AGPU_EINVAL);
		// a client that hangs: its last job never counts as finished, the other goes on
		b.p()[0] = MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT; b.p()[1] = 0x10000;
		agpu_exec_push loop = {0x10000, 8, 0}; uint64_t before = b.seq; CHECK(nvc_accel_chan_push(b.ch, &loop, 1, &b.seq) == AGPU_EINVAL && b.seq == before && !nvc_accel_chan_error(b.ch));     // the parser won't have it
		h->unchecked = true; CHECK(!nvc_accel_chan_push(b.ch, &loop, 1, &b.seq) && b.seq == before + 1); h->unchecked = false;
		CHECK(!a.store(11)); a.wait(); b.wait();
		CHECK(a.p()[1024] == 11 && nvc_accel_chan_error(b.ch) && !nvc_accel_chan_error(a.ch) && nvc_accel_chan_completed(b.ch) == before);
		// killed while its shader turns for ever: stopped soon, before anything waits for it (its buffers are unmapped first), and that's no hang of its own
		{ self = {90, 501, {9}}; Prog k; self = {}; CHECK(!nvc_accel_map(k.c, k.b, 0, 0x30000, 8192, 0)); spinPage(k.p() + 1024, 0); uint32_t n = (uint32_t)(copyGroups(k.p(), 0x11000, 0, 140) - k.p()); k.p()[n] = MI(OP_BATCH_END, 0); k.p()[n + 1] = 0; agpu_exec_push x = {0x10000, (n + 2) * 4, 0}; CHECK(!nvc_accel_chan_push(k.ch, &x, 1, &k.seq));
		  hswSleepMs(5); CHECK(h->cur && h->cur->prog && h->issued != h->done); const uint64_t t0 = s->t, hangs = h->st.hangs; nvc_accel_leave(k.c); CHECK(nvc_accel_chan_push(k.ch, &x, 1, &q) == AGPU_ENODEV && nvc_accel_chan_error(k.ch));
		  CHECK(!nvc_accel_unmap(k.c, 0x30000, 8192) && s->t - t0 < 3100000000 && h->st.hangs == hangs + 1); for (HgtUser &u : h->user) CHECK(u.uid != 501 || !u.lost); }        // and nobody else waited
		// an unmap waits for the jobs sent before it, also for those that aren't on the ring yet. A signal ends the wait with nothing changed; a kill drops them
		{ Prog k; spinPage(k.p() + 1024, 20000); uint32_t *e = copyGroups(k.p(), 0x11000, 0, 140); *e++ = MI(OP_BATCH_END, 0); *e++ = 0; agpu_exec_push x = {0x10000, (uint32_t)((char *)e - (char *)k.p()), 0}; const int bad = s->violations;
		  auto send = [&] { for (int i = 0; i < 6; i++) CHECK(!nvc_accel_chan_push(k.ch, &x, 1, &k.seq)); }; send();
		  leavingNow = HSW_CALLED; CHECK(nvc_accel_unmap(k.c, 0x10000, 8192) == AGPU_EBUSY && nvc_accel_chan_completed(k.ch) < k.seq); leavingNow = 0;
		  // the same while it waits only for one that was sent after the unmap: that one goes on
		  static Prog *kk; static agpu_exec_push xx; static uint64_t old; kk = &k; xx = x; old = k.seq; meanwhile = [] { if (kk->seq == old) CHECK(!nvc_accel_chan_push(kk->ch, &xx, 1, &kk->seq)); if (nvc_accel_chan_completed(kk->ch) >= old) leavingNow = HSW_CALLED; };
		  CHECK(nvc_accel_unmap(k.c, 0x10000, 8192) == AGPU_EBUSY); meanwhile = nullptr; leavingNow = 0; k.wait(); CHECK(nvc_accel_chan_completed(k.ch) == old + 1); send();
		  const uint64_t t0 = s->t; CHECK(!nvc_accel_unmap(k.c, 0x10000, 8192) && nvc_accel_chan_completed(k.ch) == k.seq && s->t - t0 > 100000000 && s->violations == bad);
		  CHECK(!nvc_accel_map(k.c, k.b, 0, 0x10000, 8192, 0)); send(); const uint64_t t1 = s->t; leavingNow = HSW_GOES; CHECK(!nvc_accel_unmap(k.c, 0x10000, 8192) && s->t - t1 < 60000000 && s->violations == bad && nvc_accel_chan_error(k.ch)); leavingNow = 0; }
		// 160 MB in one go: the lock is let go in between; and when the memory for tables runs out on the way, nothing of it stays mapped
		{ std::vector<uint64_t> bus(40960, a.m.bus[1]); nvc_accel_bo *big; CHECK(!nvc_accel_bo_pages(a.c, bus.data(), bus.size(), 1, &big)); static int left; static bool (*real)(void *, uint32_t, HgtMem *); real = h->ops.alloc; left = 20;
		  auto put = [&](uint32_t v) { const uint32_t d[] = {MI(OP_STORE_DW, 2), 0, 0x10000000, v, MI(OP_BATCH_END, 0), 0}; memcpy(a.p(), d, sizeof d); agpu_exec_push x = {0x10000, sizeof d, 0}; CHECK(!nvc_accel_chan_push(a.ch, &x, 1, &a.seq)); a.wait(); return a.p()[1024]; };
		  h->ops.alloc = [](void *x, uint32_t n, HgtMem *m) { return left-- > 0 && real(x, n, m); }; a.p()[1024] = 5; CHECK(nvc_accel_map(a.c, big, 0, 0x10000000, 40960 * 4096ull, 0) == AGPU_ENOMEM); h->ops.alloc = real; CHECK(put(77) == 5);
		  locks = 0; CHECK(!nvc_accel_map(a.c, big, 0, 0x10000000, 40960 * 4096ull, 0) && locks == 5 && put(78) == 78); CHECK(!nvc_accel_unmap(a.c, 0x10000000, 40960 * 4096ull)); nvc_accel_bo_free(a.c, big); }
		// who may open it: root; at level 2 also WindowServer, as user 88 altogether or as macOS starts it (effective 88, real and saved 0); a half-way mixture, an ordinary user and any other level: no. At level 3 all
		{ const uint32_t ids[] = {0, 88, 89, 501}; for (uint64_t level : {0ull, 1ull, 2ull, 3ull, 4ull, 1ull << 32}) for (uint32_t uid : ids) for (uint32_t real : ids) for (uint32_t saved : ids) {
			const bool desk = (uid == 88 && real == 88 && saved == 88) || (uid == 88 && real == 0 && saved == 0); CHECK(hswMayOpen(level, uid, real, saved) == (level && (uid == 0 || level == 3 || (level == 2 && desk)))); CHECK(hswUserId(uid, real, saved) == (desk ? 88 : real)); } }
		CHECK(hswMayOpen(2, 88, 0, 0) && !hswMayOpen(1, 88, 0, 0) && !hswMayOpen(2, 88, 0, 501) && !hswMayOpen(2, 88, 0, 88) && !hswMayOpen(2, 88, 88, 0) && !hswMayOpen(2, 88, 88, 501) && hswMayOpen(2, 88, 88, 88) && !hswMayOpen(2, 88, 501, 0) && !hswMayOpen(2, 88, 501, 501) && !hswMayOpen(2, 501, 0, 0) && !hswMayOpen(0, 0, 0, 0));
		CHECK(hswUserId(88, 0, 0) == 88 && hswUserId(88, 501, 0) == 501 && hswUserId(0, 88, 0) == 88 && hswUserId(0, 0, 0) == 0 && hswUserId(0, 501, 0) == 501 && hswUserId(88, 0, 501) == 0);
		// the driver stops while both are connected
		hswLock(); hswAccelUse(nullptr, 0); hgtStop(h); hswUnlock(); h = nullptr;
		CHECK(a.store(12) == AGPU_ENODEV && nvc_accel_chan_error(a.ch) && !nvc_accel_keep_pages());
	}
	CHECK(!s->allocs && !s->violations && !locked);
	printf("%s\n", fails ? "accel: FAILED" : "accel: all passed");
	return fails != 0;
}
