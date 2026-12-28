// SPDX-License-Identifier: MIT
// AnathemaPVSCSI's portable part against a made-up controller that forgives nothing: every address it is given must be
// memory lent to it at that moment, and memory given back is out of bounds from then on.
#include "../src/pvscsi.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <deque>
#include <functional>
#include <string>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include <unistd.h>

static const char *gTest = "";
#define CHECK(x, ...) do { if (!(x)) { printf("FAIL %s: %s:%d: %s  ", gTest, __FILE__, __LINE__, #x); printf("" __VA_ARGS__); puts(""); fflush(stdout); _exit(1); } } while (0)

enum { BLOCK = 512, BLOCKS = 8192, TARGETS = 8 };
static const uint64_t PA = 0x234500000000ULL;       // above 4 GB: a cut-off address is noticed
static const uint32_t ARENA = 8 << 20;

struct Device {
	std::recursive_mutex m;
	uint8_t *mem;                                   // ARENA bytes, at PA for the device
	std::map<uint64_t, uint64_t> lent;              // address -> length, data buffers only; rings and slots are always lent
	uint64_t fixed;
	uint32_t cmd = 0, status = 0, intr = 0, mask = 0;
	std::vector<uint32_t> data;
	uint64_t statePPN = 0, reqP[32], cmpP[32], msgP[16];
	uint32_t reqN = 0, cmpN = 0, msgN = 0, reqCons = 0, cmpProd = 0, msgProd = 0;
	bool msgProbe = false, master = false;
	std::deque<pvscsi_ring_req_desc> work;
	std::vector<uint64_t> lost;                     // contexts it has swallowed
	std::vector<uint8_t> cache[TARGETS], medium[TARGETS];
	std::mt19937 rnd{1};
	// faults
	int badTries = 0;       // so many times it takes the rings wrongly
	bool noMessages = false, badRings = false, deafAbort = false, deafDevice = false, deafBus = false, late = false, answersAtReset = false;
	int ones = 0;                                   // so many reads give ones; -1: pulled out
	uint32_t maxTargets = TARGETS;
	int swallow = 0;
	uint16_t host = 0, scsi = 0; int64_t moved = -1; uint32_t faults = 0; uint32_t senseLen = 18; uint8_t code = 0x70, key = 3;
	uint64_t resets = 0, kicks = 0, rwKicks = 0, syncs = 0, badAfterReset = 0;

	Device() { mem = (uint8_t *)aligned_alloc(4096, ARENA); memset(mem, 0xa5, ARENA); for (int i = 0; i < TARGETS; i++) { cache[i].assign(BLOCKS * BLOCK, 0); medium[i] = cache[i]; } }
	~Device() { free(mem); }
	void *at(uint64_t pa, uint64_t n)
	{
		CHECK(pa >= PA && pa + n <= PA + ARENA, "address %llx", (unsigned long long)pa);
		if (pa + n <= PA + fixed) return mem + (pa - PA);
		auto i = lent.upper_bound(pa);
		CHECK(i != lent.begin(), "memory not lent: %llx", (unsigned long long)pa); --i;
		CHECK(pa + n <= i->first + i->second, "memory not lent: %llx+%llx", (unsigned long long)pa, (unsigned long long)n);
		return mem + (pa - PA);
	}
	pvscsi_rings_state *state() { return (pvscsi_rings_state *)at(statePPN * 4096, 4096); }
	void drop() { statePPN = 0; reqN = cmpN = msgN = 0; work.clear(); lost.clear(); intr = 0; }
	void raise(uint32_t b) { intr |= b; }

	uint32_t read(uint32_t r)
	{
		std::lock_guard<std::recursive_mutex> g(m);
		if (ones) { if (ones > 0) ones--; return ~0u; }
		if (r == PVSCSI_REG_OFFSET_COMMAND_STATUS) return status;
		if (r == PVSCSI_REG_OFFSET_INTR_STATUS) return intr;
		CHECK(0, "read of register %x", r);
		return 0;
	}
	void write(uint32_t r, uint32_t v)
	{
		std::lock_guard<std::recursive_mutex> g(m);
		if (ones) return;
		switch (r) {
		case PVSCSI_REG_OFFSET_INTR_STATUS: intr &= ~v; return;
		case PVSCSI_REG_OFFSET_INTR_MASK: CHECK(!(v & ~15u)); CHECK(!v || statePPN, "interrupts without rings"); mask = v; return;
		case PVSCSI_REG_OFFSET_KICK_RW_IO: rwKicks++;  /* fall through */
		case PVSCSI_REG_OFFSET_KICK_NON_RW_IO: kicks++; fetch(r == PVSCSI_REG_OFFSET_KICK_RW_IO); return;
		case PVSCSI_REG_OFFSET_COMMAND: cmd = v; data.clear(); status = 0; if (v == PVSCSI_CMD_SETUP_MSG_RING && noMessages) status = ~0u; run(); return;
		case PVSCSI_REG_OFFSET_COMMAND_DATA: CHECK(data.size() * 4 < need(), "too much data for command %u", cmd); data.push_back(v); run(); return;
		}
		CHECK(0, "write to register %x", r);
	}
	uint32_t need()
	{
		switch (cmd) {
		case PVSCSI_CMD_SETUP_RINGS: return sizeof(pvscsi_cmd_desc_setup_rings);
		case PVSCSI_CMD_SETUP_MSG_RING: return noMessages ? 0 : sizeof(pvscsi_cmd_desc_setup_msg_ring);
		case PVSCSI_CMD_ABORT_CMD: return sizeof(pvscsi_cmd_desc_abort_cmd);
		case PVSCSI_CMD_RESET_DEVICE: return sizeof(pvscsi_cmd_desc_reset_device);
		}
		return 0;
	}
	void run()
	{
		if (data.size() * 4 != need()) return;
		switch (cmd) {
		case PVSCSI_CMD_ADAPTER_RESET:
			resets++;
			if (answersAtReset && statePPN) while (!work.empty()) finish(0);
			drop();
			break;
		case PVSCSI_CMD_SETUP_RINGS: {
			auto *c = (pvscsi_cmd_desc_setup_rings *)data.data();
			CHECK(master, "rings without bus mastering"); CHECK(!statePPN, "rings set twice without a reset"); CHECK(!mask, "interrupts on while the rings are set");
			CHECK(c->req_ring_num_pages >= 1 && c->req_ring_num_pages <= 32 && c->cmp_ring_num_pages >= 1 && c->cmp_ring_num_pages <= 32);
			std::map<uint64_t, int> seen; seen[c->rings_state_ppn]++;
			for (uint32_t i = 0; i < 32; i++) {
				if (i < c->req_ring_num_pages) { reqP[i] = c->req_ring_ppns[i]; seen[reqP[i]]++; at(reqP[i] * 4096, 4096); } else CHECK(!c->req_ring_ppns[i]);
				if (i < c->cmp_ring_num_pages) { cmpP[i] = c->cmp_ring_ppns[i]; seen[cmpP[i]]++; at(cmpP[i] * 4096, 4096); } else CHECK(!c->cmp_ring_ppns[i]);
			}
			CHECK(seen.size() == 1 + c->req_ring_num_pages + c->cmp_ring_num_pages, "a page used twice");
			statePPN = c->rings_state_ppn; at(statePPN * 4096, 4096);
			reqN = c->req_ring_num_pages * 32; cmpN = c->cmp_ring_num_pages * 128; reqCons = cmpProd = msgProd = 0;
			auto *s = state();
			CHECK(!s->req_prod_idx && !s->cmp_cons_idx && !s->cmp_prod_idx && !s->msg_cons_idx && !s->msg_prod_idx, "the ring state isn't clean");
			s->req_num_entries_log2 = badRings || (badTries && badTries--) ? 5 : __builtin_ctz(reqN); s->cmp_num_entries_log2 = __builtin_ctz(cmpN);
			break; }
		case PVSCSI_CMD_SETUP_MSG_RING: {
			if (noMessages) return;
			auto *c = (pvscsi_cmd_desc_setup_msg_ring *)data.data();
			CHECK(statePPN && c->num_pages >= 1 && c->num_pages <= 16);
			for (uint32_t i = 0; i < c->num_pages; i++) { msgP[i] = c->ring_ppns[i]; at(msgP[i] * 4096, 4096); }
			msgN = c->num_pages * 32; state()->msg_num_entries_log2 = __builtin_ctz(msgN);
			break; }
		case PVSCSI_CMD_GET_MAX_TARGETS: status = maxTargets; break;
		case PVSCSI_CMD_ABORT_CMD: {
			auto *c = (pvscsi_cmd_desc_abort_cmd *)data.data();
			if (deafAbort) break;
			end(BTSTAT_ABORTQUEUE, [&](const pvscsi_ring_req_desc &r) { return r.context == c->context && r.target == c->target; }); break; }
		case PVSCSI_CMD_RESET_DEVICE: {
			auto *c = (pvscsi_cmd_desc_reset_device *)data.data();
			if (deafDevice) break;
			end(BTSTAT_SENTRST, [&](const pvscsi_ring_req_desc &r) { return r.target == c->target; }); break; }
		case PVSCSI_CMD_RESET_BUS: if (!deafBus) end(BTSTAT_BUSRESET, [&](const pvscsi_ring_req_desc &) { return true; }); break;
		default: CHECK(0, "command %u", cmd);
		}
	}
	std::vector<pvscsi_ring_req_desc> held;             // swallowed ones: known, never answered by themselves
	template <class F> void end(uint16_t hs, F f)
	{
		for (auto *q : {&work}) for (size_t i = 0; i < q->size();) if (f((*q)[i])) { complete((*q)[i].context, 0, 0, hs, 0); q->erase(q->begin() + i); } else i++;
		for (size_t i = 0; i < held.size();) if (f(held[i])) { complete(held[i].context, 0, 0, hs, 0); held.erase(held.begin() + i); } else i++;
	}
	void fetch(bool rw)
	{
		CHECK(statePPN, "bell without rings"); CHECK(master);
		uint32_t prod = __atomic_load_n(&state()->req_prod_idx, __ATOMIC_ACQUIRE);
		CHECK(prod - reqCons <= reqN, "request ring overrun");
		CHECK(prod != reqCons, "bell for nothing");
		while (reqCons != prod) {
			auto *e = (pvscsi_ring_req_desc *)at(reqP[reqCons % reqN / 32] * 4096 + reqCons % 32 * 128, 128);
			pvscsi_ring_req_desc r = *e; reqCons++; state()->req_cons_idx = reqCons;
			CHECK(r.context, "context 0"); for (auto &w : work) CHECK(w.context != r.context, "context used twice"); for (auto &w : held) CHECK(w.context != r.context, "context used twice");
			uint32_t dir = r.flags & 0x1c; CHECK(dir == 4 || dir == 8 || dir == 16, "direction %x", r.flags); CHECK(!(r.flags & ~0x1du));
			CHECK((dir == 4) == !r.data_len); CHECK(r.cdb_len >= 6 && r.cdb_len <= 16); CHECK(!r.bus); CHECK(r.tag >= 0x20 && r.tag <= 0x22);
			CHECK(!r.lun[0] && !r.lun[2]); for (int i = r.cdb_len; i < 16; i++) CHECK(!r.cdb[i], "rest of an older command"); for (auto u : r.unused) CHECK(!u);
			CHECK(r.sense_len && r.sense_len <= 256); at(r.sense_addr, r.sense_len);
			bool isrw = r.cdb[0] == 0x28 || r.cdb[0] == 0x2a; CHECK(isrw == rw, "wrong bell for %02x", r.cdb[0]);
			if (swallow > 0) { swallow--; held.push_back(r); } else work.push_back(r);
		}
	}
	template <class F> void pieces(const pvscsi_ring_req_desc &r, F f)
	{
		uint64_t left = r.data_len;
		if (!(r.flags & PVSCSI_FLAG_CMD_WITH_SG_LIST)) { if (left) f((uint8_t *)at(r.data_addr, left), left); return; }
		for (int i = 0; left; i++) {
			CHECK(i < 128, "list longer than 128");
			auto *s = (pvscsi_sg_element *)at(r.data_addr + i * 16, 16);
			CHECK(!s->flags && s->length && s->length <= left, "piece %d: %x flags %x", i, s->length, s->flags); f((uint8_t *)at(s->addr, s->length), s->length); left -= s->length;
		}
	}
	void complete(uint64_t ctx, uint64_t moved, uint32_t sense, uint16_t hs, uint16_t ss)
	{
		CHECK(statePPN, "answer without rings");
		uint32_t cons = __atomic_load_n(&state()->cmp_cons_idx, __ATOMIC_ACQUIRE);
		CHECK(cmpProd - cons < cmpN, "completion ring full");
		pvscsi_ring_cmp_desc c{}; c.context = ctx; c.data_len = moved; c.sense_len = sense; c.host_status = hs; c.scsi_status = ss;
		memcpy(at(cmpP[cmpProd % cmpN / 128] * 4096 + cmpProd % 128 * 32, 32), &c, 32);
		__atomic_store_n(&state()->cmp_prod_idx, ++cmpProd, __ATOMIC_RELEASE); raise(1);
	}
	// carries out one waiting command, any of them
	bool finish(int which = -1)
	{
		std::lock_guard<std::recursive_mutex> g(m);
		if (work.empty() || ones < 0) return false;
		size_t i = which >= 0 ? (size_t)which : rnd() % work.size();
		pvscsi_ring_req_desc r = work[i]; work.erase(work.begin() + i);
		if (r.target >= TARGETS || r.lun[1]) { complete(r.context, 0, 0, BTSTAT_SELTIMEO, 0); return true; }
		if (faults) { faults--; if (scsi == 2 || host == 0x12) { auto *s = (uint8_t *)at(r.sense_addr, r.sense_len); memset(s, 0, r.sense_len); s[0] = code; if (code != 0x70 && code != 0xf0) s[1] = key; if ((code & 0x7e) != 0x72) s[2] = key; s[12] = 0x11; } complete(r.context, moved < 0 ? 0 : moved, senseLen, host, scsi); return true; }
		uint32_t lba = r.cdb[2] << 24 | r.cdb[3] << 16 | r.cdb[4] << 8 | r.cdb[5], n = r.cdb[7] << 8 | r.cdb[8];
		uint8_t *d = cache[r.target].data() + (uint64_t)lba * BLOCK;
		switch (r.cdb[0]) {
		case 0x28: CHECK(r.data_len == n * BLOCK && lba + n <= BLOCKS && (r.flags & 8)); pieces(r, [&](uint8_t *p, uint64_t l) { memcpy(p, d, l); d += l; }); break;
		case 0x2a: CHECK(r.data_len == n * BLOCK && lba + n <= BLOCKS && (r.flags & 16)); pieces(r, [&](uint8_t *p, uint64_t l) { memcpy(d, p, l); d += l; }); break;
		case 0x35: medium[r.target] = cache[r.target]; syncs++; break;
		case 0x00: break;
		default: CHECK(0, "opcode %02x", r.cdb[0]);
		}
		complete(r.context, moved < 0 ? r.data_len : moved, 0, 0, 0);
		return true;
	}
	void message(uint32_t type, uint32_t target)
	{
		std::lock_guard<std::recursive_mutex> g(m);
		CHECK(msgN); CHECK(msgProd - state()->msg_cons_idx < msgN, "message ring full"); pvscsi_ring_msg_dev_status_changed e{}; e.type = type; e.target = target;
		memcpy(at(msgP[msgProd % msgN / 32] * 4096 + msgProd % 32 * 128, 128), &e, 128); state()->msg_prod_idx = ++msgProd; raise(4);
	}
};

struct Job { int id; bool write; uint32_t target, lba, n; std::vector<std::pair<uint32_t, uint32_t>> parts; uint32_t buf, bytes; int slot; bool back; PvDone d; uint8_t sense[256]; int times = 0; };

struct Rig {
	Device dev;
	Pvscsi pv;
	std::recursive_mutex m;
	std::vector<std::pair<uint32_t, bool>> events;
	std::vector<std::string> logs;
	std::function<void(Job *)> back;
	std::function<void()> onSleep;
	uint32_t slept = 0, lost = 0, down = 0;
	std::vector<uint32_t> hung;
	int held = 0;
	__attribute__((format(printf, 2, 3))) static void say(void *c, const char *f, ...)
	{
		char b[200]; va_list a; va_start(a, f); vsnprintf(b, 200, f, a); va_end(a); ((Rig *)c)->logs.push_back(b);
	}
	Rig()
	{
		dev.fixed = PV_RINGS_BYTES + ((PV_SLOTS_BYTES + 4095) & ~4095);
		PvOS os{};
		os.ctx = this;
		os.read = [](void *c, uint32_t r) { return ((Rig *)c)->dev.read(r); };
		os.write = [](void *c, uint32_t r, uint32_t v) { ((Rig *)c)->dev.write(r, v); };
		os.lock = [](void *c) { ((Rig *)c)->m.lock(); CHECK(((Rig *)c)->held++ == 0, "lock taken twice"); };
		os.unlock = [](void *c) { ((Rig *)c)->held--; ((Rig *)c)->m.unlock(); };
		os.sleepMs = [](void *c, uint32_t) { Rig *r = (Rig *)c; r->slept++; if (r->onSleep) r->onSleep(); };
		os.done = [](void *c, const PvDone &d) {
			Rig *r = (Rig *)c; Job *j = (Job *)d.owner; CHECK(j, "nobody's command"); CHECK(!j->back, "given back twice"); CHECK(d.slot == j->slot);
			CHECK(!r->lost || !r->dev.master, "memory given back that a lost controller may still reach");
			j->d = d; memcpy(j->sense, d.sense ? d.sense : (const uint8_t *)"", d.sense ? d.senseLen : 0); j->times++;
			r->lend(j, false); r->pv.release(d.slot); __atomic_store_n(&j->back, true, __ATOMIC_RELEASE);
			if (r->back) r->back(j); };
		os.changed = [](void *c, uint32_t t, bool a) { ((Rig *)c)->events.push_back({t, a}); };
		os.master = [](void *c, bool on) { ((Rig *)c)->dev.master = on && !((Rig *)c)->dev.ones; };
		os.lost = [](void *c) { Rig *r = (Rig *)c; r->lost++; CHECK(!r->pv.up()); };
		os.down = [](void *c) { Rig *r = (Rig *)c; r->down++; CHECK(r->held == 1 && !r->pv.up() && !r->dev.master); };
		os.hung = [](void *c, uint32_t t) { CHECK(!((Rig *)c)->held); ((Rig *)c)->hung.push_back(t); };
		os.log = say;
		pv.init(os, dev.mem, PA, dev.mem + PV_RINGS_BYTES, PA + PV_RINGS_BYTES);
	}
	void up() { dev.master = true; CHECK(pv.start()); pv.enableInterrupts(); }
	void lend(Job *j, bool on) { std::lock_guard<std::recursive_mutex> g(dev.m); for (auto &p : j->parts) if (on) dev.lent[PA + p.first] = p.second; else dev.lent.erase(PA + p.first); }
	uint8_t *mem(uint32_t o) { return dev.mem + o; }
	bool send(Job *j, uint8_t op = 0)
	{
		j->back = false; j->times = 0;
		int s = pv.take(j); if (s < 0) return false;
		j->slot = s; lend(j, true);
		PvCmd c{}; c.target = j->target; c.tag = 0x20; c.cdbLen = 10; c.cdb[0] = op ? op : j->write ? 0x2a : 0x28;
		c.bytes = j->bytes; c.flags = !j->bytes ? 4 : j->write ? 16 : 8;
		if (c.bytes) { c.cdb[2] = j->lba >> 24; c.cdb[3] = j->lba >> 16; c.cdb[4] = j->lba >> 8; c.cdb[5] = j->lba; c.cdb[7] = j->n >> 8; c.cdb[8] = j->n; }
		for (auto &p : j->parts) { auto &e = pv.sg(s)[c.segments++]; e.addr = PA + p.first; e.length = p.second; e.flags = 0; }
		if (!pv.post(s, c)) { lend(j, false); pv.release(s); return false; }
		return true;
	}
	void all() { while (dev.finish()); pv.service(); }
};

static Job rw(Rig &r, bool write, uint32_t target, uint32_t lba, uint32_t n, uint32_t place, int pieces = 1)
{
	Job j{}; j.write = write; j.target = target; j.lba = lba; j.n = n; j.bytes = n * BLOCK; j.buf = r.dev.fixed + 8192 + place;
	uint32_t o = 0; for (int i = 0; i < pieces; i++) { uint32_t l = i == pieces - 1 ? j.bytes - o : j.bytes / pieces; j.parts.push_back({j.buf + o, l}); o += l; }
	return j;
}
static Job plain(uint32_t target) { Job j{}; j.target = target; return j; }
static bool good(const Job &j) { return j.back && j.d.what == PV_DONE && j.d.scsi == 0; }
static uint8_t pat(uint32_t seed, uint32_t i) { return (uint8_t)((seed * 2654435761u + i) * 2246822519u >> 24); }

static void basics()
{
	Rig r; r.up();
	CHECK(r.dev.mask == 15); CHECK(r.pv.maxTargets() == TARGETS);
	Job w = rw(r, true, 1, 100, 64, 0, 17), q = rw(r, false, 1, 100, 64, 65536);
	for (uint32_t i = 0; i < w.bytes; i++) r.mem(w.buf)[i] = pat(7, i);
	CHECK(r.send(&w)); CHECK(!w.back); CHECK(r.pv.service() == 0); CHECK(!w.back, "given back before the disk had it"); CHECK(r.pv.busy() == 1);
	r.all(); CHECK(good(w) && w.d.moved == w.bytes); CHECK(!r.pv.busy()); CHECK(r.dev.lent.empty());
	CHECK(r.send(&q)); r.all(); CHECK(good(q)); CHECK(!memcmp(r.mem(q.buf), r.mem(w.buf), w.bytes));
}
static void starting()
{
	{ Rig r; r.dev.badRings = true; r.dev.master = true; CHECK(!r.pv.start()); CHECK(!r.dev.statePPN, "rings left with a controller we don't use"); CHECK(r.pv.take(nullptr) < 0); }
	{ Rig r; r.dev.noMessages = true; r.dev.maxTargets = ~0u; r.up(); CHECK(r.dev.mask == 3); CHECK(r.pv.maxTargets() == 16); Job j = plain(0); CHECK(r.send(&j, 0x00 + 0x35)); r.all(); CHECK(good(j)); }
	{ Rig r; r.dev.maxTargets = 65; r.up(); CHECK(r.pv.maxTargets() == 65); }
	{ Rig r; r.up(); Job j = rw(r, false, 0, 0, 8, 0); CHECK(r.send(&j)); r.pv.stop(); CHECK(j.back && j.d.what == PV_LOST && j.d.moved == 0); CHECK(!r.dev.statePPN && !r.dev.mask); CHECK(!r.pv.up());
	  Job k = plain(0); CHECK(!r.send(&k, 0x35), "sent after stop");
	  r.up(); int s = r.pv.take(&k); r.pv.stop(); PvCmd c{}; c.cdbLen = 10; c.cdb[0] = 0x35; c.tag = 0x20; c.flags = 4; CHECK(!r.pv.post(s, c), "sent after stop, with a slot from before"); r.pv.release(s); r.up(); CHECK(r.send(&k, 0x35)); r.all(); CHECK(good(k)); }
}
static void answers()
{
	struct { uint16_t host, scsi; int64_t moved; PvWhat what; uint64_t got; } t[] = {
		{0, 0, -1, PV_DONE, 4096}, {0x0a, 0, 4096, PV_DONE, 4096}, {0x0b, 0, 4096, PV_DONE, 4096}, {0, 0, 1024, PV_DONE, 1024}, {0x0c, 0, 512, PV_DONE, 512}, {0x0c, 0, 0, PV_DONE, 0},
		{0, 2, 0, PV_DONE, 0}, {0x0c, 2, 512, PV_DONE, 512}, {0, 8, 0, PV_RETRY, 0}, {0, 0x28, 0, PV_RETRY, 0}, {0, 0x18, 0, PV_DONE, 0}, {0x11, 0, 0, PV_NO_DEVICE, 0}, {0x12, 0, 4096, PV_ERROR, 0},
		{0x26, 0, 0, PV_RETRY, 0}, {0x30, 0, 0, PV_RETRY, 0}, {0x21, 0, 0, PV_RETRY, 0}, {0x22, 0, 0, PV_RETRY, 0}, {0x23, 0, 0, PV_RETRY, 0}, {0x25, 0, 0, PV_RETRY, 0},
		{0x34, 0, 4096, PV_ERROR, 0}, {0x20, 0, 4096, PV_ERROR, 0}, {0x99, 0, 4096, PV_ERROR, 0}, {0, 0, 1 << 20, PV_DONE, 4096}};
	for (auto &x : t) {
		Rig r; r.up(); Job j = rw(r, false, 0, 0, 8, 0); CHECK(r.send(&j));
		r.dev.faults = 1; r.dev.host = x.host; r.dev.scsi = x.scsi; r.dev.moved = x.moved; r.all();
		CHECK(j.back && j.d.what == x.what && j.d.moved == x.got, "host %x scsi %x moved %lld: %d %llu", x.host, x.scsi, (long long)x.moved, j.d.what, (unsigned long long)j.d.moved);
		if (x.scsi == 2) CHECK(j.d.scsi == 2 && j.d.senseLen == 18 && j.sense[2] == 3 && j.sense[12] == 0x11); else CHECK(!j.d.senseLen);
	}
	Rig r; r.up(); Job j = rw(r, false, 0, 0, 8, 0); CHECK(r.send(&j)); r.dev.faults = 1; r.dev.scsi = 2; r.dev.senseLen = 0xffffff; r.all(); CHECK(j.d.senseLen <= PV_SENSE);
	// "data error" from the controller because the disk refused: the disk's reason counts, if there is a real one
	struct { uint8_t code, key; uint32_t len; uint16_t scsi; bool told; } u[] = {{0x70, 5, 18, 2, true}, {0xf0, 6, 18, 2, true}, {0x72, 6, 8, 2, true}, {0x73, 3, 18, 2, true}, {0x70, 0, 18, 2, false}, {0x70, 1, 18, 2, false},
		{0x72, 1, 18, 2, false}, {0, 5, 18, 2, false}, {0x70, 5, 0, 2, false}, {0x70, 5, 18, 0, false}};
	for (auto &x : u) {
		Rig q; q.up(); Job k = rw(q, false, 0, 0, 8, 0); CHECK(q.send(&k)); q.dev.faults = 1; q.dev.host = 0x12; q.dev.scsi = x.scsi; q.dev.code = x.code; q.dev.key = x.key; q.dev.senseLen = x.len; q.dev.moved = 4096; q.all();
		CHECK(k.back && !good(k) && k.d.what == (x.told ? PV_DONE : PV_ERROR) && k.d.moved == 0 && k.d.senseLen == (x.told ? x.len : 0), "sense %x key %d: %d", x.code, x.key, k.d.what);
	}
	Job a = plain(TARGETS + 1); CHECK(r.send(&a, 0x35)); r.all(); CHECK(a.d.what == PV_NO_DEVICE);
}
static void limits()
{
	Rig r; r.up(); std::vector<Job> v(PV_SLOTS + 1);
	for (auto &j : v) j = plain(0);
	for (int i = 0; i < PV_SLOTS; i++) CHECK(r.send(&v[i], 0x35), "%d", i);
	CHECK(!r.send(&v[PV_SLOTS], 0x35)); r.all(); for (int i = 0; i < PV_SLOTS; i++) CHECK(good(v[i]) && v[i].times == 1);
	Job big = rw(r, true, 0, 0, 256, 0, 128); CHECK(r.send(&big)); r.all(); CHECK(good(big));
	for (int i = 0; i < 300; i++) { Job l = plain(0); l.slot = r.pv.take(&l); PvCmd c{}; c.cdbLen = i < 256 ? 16 : 10; c.tag = 0x20; c.flags = 4; memset(c.cdb, 0xee, c.cdbLen); c.cdb[0] = 0x35; CHECK(r.pv.post(l.slot, c)); r.all(); CHECK(good(l)); }
	int s = r.pv.take(&big); PvCmd c{}; c.cdbLen = 10; c.flags = 16; c.bytes = 512; c.segments = 129; CHECK(!r.pv.post(s, c)); c.segments = 0; CHECK(!r.pv.post(s, c), "data without memory"); c.segments = 1; c.cdbLen = 17; CHECK(!r.pv.post(s, c)); r.pv.release(s); r.pv.release(s);
	std::vector<int> all; for (int i; (i = r.pv.take(&big)) >= 0;) all.push_back(i);
	CHECK(all.size() == PV_SLOTS, "%zu slots", all.size()); std::sort(all.begin(), all.end()); for (int i = 0; i < PV_SLOTS; i++) CHECK(all[i] == i);
}
// a controller that answers what it wasn't asked
static void strange()
{
	Rig r; r.up(); Job a = rw(r, false, 0, 0, 8, 0), b = rw(r, false, 0, 8, 8, 8192);
	CHECK(r.send(&a)); uint64_t old = r.dev.work[0].context; r.all(); CHECK(good(a));
	CHECK(r.send(&b)); CHECK(b.slot == a.slot, "the test wants the same slot");
	{ std::lock_guard<std::recursive_mutex> g(r.dev.m); r.dev.complete(old, 4096, 0, 0, 0); r.dev.complete(0, 0, 0, 0, 0); r.dev.complete(~0ull, 0, 0, 0, 0); r.dev.complete(PV_SLOTS + 1, 0, 0, 0, 0); r.dev.complete(77, 0, 0, 0, 0); }
	CHECK(r.pv.service() == 0); CHECK(!b.back, "an old answer taken for a new one"); CHECK(r.pv.count.strange == 5);
	r.all(); CHECK(good(b));
	Job c = rw(r, true, 0, 0, 8, 0); CHECK(r.send(&c)); r.dev.state()->cmp_prod_idx = 5000; r.pv.service();
	CHECK(c.back && c.d.what == PV_LOST); CHECK(r.pv.count.resets == 1); CHECK(r.dev.mask == 15);
	Job d = plain(0); CHECK(r.send(&d, 0x35)); r.all(); CHECK(good(d));
}
static void recovery()
{
	for (int deaf = 0; deaf < 4; deaf++) for (int others = 0; others < 2; others++) {
		Rig r; r.up(); r.dev.deafAbort = deaf > 0; r.dev.deafDevice = deaf > 1; r.dev.deafBus = deaf > 2;
		Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, false, 2, 0, 8, 8192), c = rw(r, false, 1, 0, 8, 16384);
		r.dev.swallow = 1; CHECK(r.send(&a)); if (others) { CHECK(r.send(&b)); CHECK(r.send(&c)); }
		CHECK(r.pv.recover(a.slot, &a)); CHECK(a.back && a.d.what == PV_TIMED_OUT && a.d.moved == 0, "deaf %d: %d", deaf, a.d.what);
		CHECK(r.pv.count.aborts == 1 && r.pv.count.deviceResets == (deaf > 0) && r.pv.count.busResets == (deaf > 1) && r.pv.count.resets == (deaf > 2));
		if (others) { r.all(); CHECK(b.back && c.back); CHECK(b.d.what == (deaf < 2 ? PV_DONE : deaf == 2 ? PV_RETRY : PV_LOST), "%d", b.d.what); CHECK(c.d.what == (deaf < 1 ? PV_DONE : deaf < 3 ? PV_RETRY : PV_LOST)); }
		r.dev.held.clear(); Job n = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&n)); r.all(); CHECK(good(n)); CHECK(r.dev.mask == 15);
	}
	{ Rig r; r.up(); Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.dev.finish(); CHECK(!r.pv.recover(a.slot, &a)); CHECK(good(a)); CHECK(r.pv.count.aborts == 0); // only the interrupt was missing
	  Job b = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&b)); CHECK(!r.pv.recover(b.slot, &a), "somebody else's command taken back"); r.all(); }
	{ Rig r; r.up(); r.dev.deafAbort = true; Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.onSleep = [&] { if (r.slept == 300) r.dev.finish(); }; CHECK(r.pv.recover(a.slot, &a)); CHECK(good(a) && a.d.moved == 4096, "done after all, and not said so"); CHECK(!r.pv.count.deviceResets); }
	{ Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = true; r.dev.swallow = 1; Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, true, 1, 8, 8, 8192); CHECK(r.send(&a)); CHECK(r.send(&b));
	  r.dev.answersAtReset = true; CHECK(r.pv.recover(a.slot, &a)); CHECK(a.d.what == PV_TIMED_OUT && good(b), "answered before the reset"); }
	{ // whoever gets a command back in a reset sends it again at once
	  Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = true; r.dev.swallow = 1; Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, true, 1, 8, 8, 8192), c = b; CHECK(r.send(&a)); CHECK(r.send(&b)); bool again = false;
	  r.back = [&](Job *j) { if (j == &b) { again = r.send(&c); } }; CHECK(r.pv.recover(a.slot, &a)); CHECK(again, "refused right after the reset"); r.back = nullptr; r.dev.held.clear(); r.all(); CHECK(good(c)); }
}
static void flushing()
{
	Rig r; r.up(); r.onSleep = [&] { r.dev.finish(); };
	CHECK(r.pv.flush(100)); CHECK(!r.dev.syncs, "a flush for nothing");
	Job w = rw(r, true, 2, 5, 8, 0); memset(r.mem(w.buf), 0x5a, w.bytes); CHECK(r.send(&w)); r.all(); CHECK(r.dev.medium[2][5 * BLOCK] == 0);
	CHECK(r.pv.flush(100)); CHECK(r.dev.syncs == 1 && r.dev.medium[2][5 * BLOCK] == 0x5a); CHECK(r.pv.flush(100)); CHECK(r.dev.syncs == 1);
	// a write finished after the flush was sent isn't covered by it
	Job s = plain(2); CHECK(r.send(&w)); CHECK(r.send(&s, 0x35)); r.dev.finish(0); r.dev.finish(0); r.pv.service(); CHECK(good(w) && good(s)); CHECK(r.pv.flush(100)); CHECK(r.dev.syncs == 3, "%llu", (unsigned long long)r.dev.syncs);
	// one that failed doesn't count
	CHECK(r.send(&w)); r.all(); r.dev.faults = 1; r.dev.scsi = 2; CHECK(!r.pv.flush(100)); r.dev.scsi = 0; CHECK(r.pv.flush(100)); CHECK(r.dev.syncs == 4);
	CHECK(r.send(&w)); r.all(); r.dev.swallow = 1; CHECK(!r.pv.flush(50)); CHECK(!r.pv.busy()); CHECK(r.pv.flush(50));
	for (int i = 0; i < 2 * PV_SLOTS; i++) { CHECK(r.send(&w)); r.all(); CHECK(r.pv.flush(100), "%d", i); }
	CHECK(r.send(&w)); CHECK(!r.pv.waitIdle(0)); CHECK(r.pv.waitIdle(100)); CHECK(good(w));
}
// pulled out, or without power: registers read as ones and nothing is ever answered again
// before sleep: many disks that hang take no longer than one, and hold no other disk's flush up
static void flushingMany()
{
	for (int deaf = 0; deaf < 2; deaf++) {
		Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = deaf; Job w[8];
		for (uint32_t i = 0; i < 8; i++) { w[i] = rw(r, true, i, 0, 8, 65536 * i); CHECK(r.send(&w[i])); }
		r.all(); for (auto &x : w) CHECK(good(x));
		r.dev.swallow = 7; r.slept = 0; r.onSleep = [&] { r.dev.finish(); };
		CHECK(!r.pv.flush(1000)); CHECK(!r.pv.busy()); CHECK(r.slept < (deaf ? 7000 : 2000), "%u ms for seven disks that hang", r.slept);
		CHECK(r.dev.medium[7] == r.dev.cache[7], "the eighth disk's data left in its cache");
		int left = 0; for (int i = 0; i < 7; i++) left += r.dev.medium[i] != r.dev.cache[i];
		if (deaf) CHECK(left == 1, "%d disks lost their flush to the reset for one", left);
	}
}
static void pulled()
{
	const PvWhat gone = PV_NO_DEVICE;
	{ Rig r; r.up(); Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, false, 2, 0, 8, 8192), c = rw(r, true, 1, 8, 8, 16384); CHECK(r.send(&a)); CHECK(r.send(&b)); CHECK(r.send(&c));
	  r.dev.finish(0); r.dev.ones = -1;     // the first one was answered before
	  CHECK(r.pv.lose()); CHECK(good(a) && b.back && c.back && b.d.what == gone && c.d.what == gone && !b.d.moved); CHECK(r.lost == 1 && !r.pv.up() && !r.pv.busy()); CHECK(!r.pv.lose()); CHECK(!r.send(&b)); CHECK(!r.pv.count.resets); }
	{ Rig r; r.up(); Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); for (int n = 1; n < 3; n++) { r.dev.ones = n; CHECK(!r.pv.lose(), "one bad read"); r.dev.ones = 0; } r.all(); CHECK(good(a)); }
	{ Rig r; r.up(); Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.dev.ones = -1; CHECK(r.pv.recover(a.slot, &a)); CHECK(a.back && a.d.what == gone && !r.slept && !r.pv.count.aborts, "%u", r.slept); }
	{ Rig r; r.up(); r.dev.deafAbort = true; r.dev.swallow = 1; Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.onSleep = [&] { if (r.slept == 5) r.dev.ones = -1; }; CHECK(r.pv.recover(a.slot, &a)); CHECK(a.back && r.slept < 10 && !r.pv.count.deviceResets, "%u", r.slept); }
	{ Rig r; r.up(); Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.dev.ones = -1; CHECK(r.pv.waitIdle(10000)); CHECK(a.back && !r.slept, "%u", r.slept); }
	{ Rig r; r.up(); Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, true, 2, 0, 8, 8192); CHECK(r.send(&a)); CHECK(r.send(&b)); r.all(); r.dev.ones = -1; CHECK(!r.pv.flush(10000), "a flush nobody carried out"); CHECK(!r.slept && r.lost == 1); }
	{ // alive, but it takes no rings any more after the reset: tried for a while, then given up
	  Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = true; r.dev.swallow = 1; Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, true, 2, 0, 8, 8192); CHECK(r.send(&a)); CHECK(r.send(&b)); r.dev.badRings = true;
	  CHECK(r.pv.recover(a.slot, &a)); int n = 0; while (r.pv.trying()) { CHECK(!a.back && !b.back && !r.lost && !r.dev.master && n < 100); CHECK(!r.pv.revive()); n++; }
	  CHECK(n == PV_TRIES, "%d", n); CHECK(a.back && b.back && a.d.what == gone && b.d.what == gone); CHECK(r.lost == 1 && r.down == 1 && !r.pv.up() && !r.pv.busy()); CHECK(!r.pv.revive()); CHECK(!r.send(&b));
	  r.dev.badRings = false; r.dev.held.clear(); r.lost = 0; CHECK(r.pv.bringUp(0)); r.pv.enableInterrupts(); CHECK(r.send(&b)); r.all(); CHECK(good(b), "doesn't come back"); }
}
// It takes no rings for a long time after a reset, as when it can't reach the memory: nobody may lose the start disk to that.
static void outage()
{
	for (int start = 0; start < 2; start++) {
		Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = true; r.dev.swallow = 1; if (start) r.pv.keep();
		Job a = rw(r, true, 1, 0, 8, 0), b = rw(r, true, 2, 0, 8, 8192), c = rw(r, true, 1, 8, 8, 16384), n; CHECK(r.send(&a)); CHECK(r.send(&b)); r.dev.badRings = true;
		CHECK(r.pv.recover(a.slot, &a)); CHECK(r.pv.trying() && !r.pv.up() && !r.lost, "given up at once"); r.dev.held.clear();
		CHECK(r.send(&c), "refused while the controller is tried"); CHECK(r.pv.busy() == 3 && r.dev.kicks == 2, "sent to a dead controller"); size_t said = r.logs.size();
		for (int i = 0; i < (start ? 5000 : PV_TRIES - 1); i++) { CHECK(!r.pv.revive()); CHECK(!a.back && !b.back && !c.back, "given back while it's down"); CHECK(!r.pv.service()); }
		CHECK(r.logs.size() <= said + 3, "%zu lines", r.logs.size() - said); CHECK(!r.pv.recover(c.slot, &c));
		r.dev.badRings = false; r.back = [&](Job *j) { if (j == &c) { n = c; CHECK(r.send(&n), "refused right after the start"); } };
		CHECK(r.pv.revive()); r.back = nullptr; CHECK(r.pv.up() && !r.pv.trying() && !r.lost); CHECK(r.dev.mask == 15, "no interrupts");
		CHECK(a.back && a.d.what == PV_TIMED_OUT && b.back && b.d.what == PV_LOST && c.back && c.d.what == PV_LOST); r.all(); CHECK(good(n)); CHECK(!r.pv.busy() && r.pv.revive());
	}
	auto down = [](Rig &r, Job &a) { r.up(); Job w = rw(r, true, 2, 0, 8, 8192); CHECK(r.send(&w)); r.all(); CHECK(good(w)); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = true; r.dev.swallow = 1; a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.dev.badRings = true; CHECK(r.pv.recover(a.slot, &a)); CHECK(r.pv.trying()); };
	{ Rig r; Job a; down(r, a); r.dev.ones = -1; CHECK(!r.pv.revive()); CHECK(a.back && a.d.what == PV_NO_DEVICE && r.lost == 1 && !r.pv.trying(), "pulled out meanwhile"); }
	{ // what lies in the rings of a controller that didn't start is no answer
	  Rig r; Job a; down(r, a); auto *e = (pvscsi_ring_cmp_desc *)(r.dev.mem + (1 + PV_RING_PAGES) * 4096); e->context = r.dev.held.at(0).context; e->data_len = a.bytes; ((pvscsi_rings_state *)r.dev.mem)->cmp_prod_idx = 1;
	  r.pv.stop(); CHECK(a.back && a.d.what == PV_TIMED_OUT, "taken for done"); }
	{ Rig r; Job a; down(r, a); r.pv.stop(); CHECK(a.back && !r.pv.trying() && !r.pv.busy() && !r.lost, "kept over a stop"); CHECK(!r.pv.revive()); }
	{ Rig r; Job a; down(r, a); r.onSleep = [&] { if (r.slept == 6500) r.dev.badRings = false; }; r.slept = 5000; CHECK(r.pv.waitIdle(10000)); CHECK(a.back && r.pv.up(), "sleep came before it was back"); }
	{ Rig r; Job a; down(r, a); uint32_t was = r.slept; CHECK(!r.pv.flush(1000)); CHECK(r.pv.trying() && r.slept == was, "waited for a flush that can't be sent"); r.dev.badRings = false; CHECK(!r.pv.up()); r.onSleep = [&] { r.dev.finish(); }; CHECK(r.pv.flush(1000), "not tried before the flush"); CHECK(a.back); }
}
// after sleep: late, refusing once, or not there at all
static void waking()
{
	{ Rig r; r.up(); r.pv.stop(); r.dev.master = false; r.dev.ones = -1; r.onSleep = [&] { if (r.slept == 150) r.dev.ones = 0; }; CHECK(r.pv.bringUp(3000)); CHECK(r.slept == 150, "%u", r.slept);
	  r.pv.enableInterrupts(); Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.all(); CHECK(good(a)); }
	{ Rig r; r.up(); r.pv.stop(); r.dev.badRings = true; r.onSleep = [&] { r.dev.badRings = false; }; CHECK(r.pv.bringUp(3000)); CHECK(r.slept == 1); }
	for (int bad = 1; bad <= 2; bad++) {
		Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = true; r.dev.swallow = 1; Job a = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&a)); r.dev.badTries = bad;
		CHECK(r.pv.recover(a.slot, &a)); CHECK(a.back && r.pv.up() && !r.lost, "given up after %d bad tries", bad); Job b = rw(r, true, 1, 0, 8, 0); CHECK(r.send(&b)); r.all(); CHECK(good(b));
	}
	{ Rig r; r.up(); r.pv.stop(); r.dev.ones = -1; CHECK(!r.pv.bringUp(3000)); CHECK(r.slept == 300 && !r.pv.up() && !r.dev.master); r.pv.stop(); }
	{ Rig r; r.up(); r.pv.stop(); r.dev.badRings = true; CHECK(!r.pv.bringUp(3000)); CHECK(!r.pv.up() && !r.dev.master); }
}
// one disk of several says nothing any more: after some rounds of time-outs it is given up, the others stay
static void hanging()
{
	for (int deaf = 0; deaf < 2; deaf++) {
		Rig r; r.up(); r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = deaf;
		Job w = rw(r, true, 1, 0, 8, 65536); CHECK(r.send(&w)); r.all();       // something to flush
		for (int round = 1; round <= 2 * PV_HUNG; round++) {        // the second half: said once only
			CHECK(r.hung.empty() == (round <= PV_HUNG), "given up in round %d", round);
			Job a[3], n = rw(r, true, 2, 0, 8, 40960); r.dev.swallow = 3; for (int i = 0; i < 3; i++) { a[i] = rw(r, true, 1, i * 8, 8, i * 8192); CHECK(r.send(&a[i])); }
			CHECK(r.send(&n)); r.all(); CHECK(good(n));
			for (auto &j : a) { r.pv.recover(j.slot, &j); CHECK(j.back && j.d.what != PV_DONE); }
			r.dev.held.clear();
			if (round == 2) { CHECK(r.send(&n)); r.all(); CHECK(good(n)); }     // an answer of another disk changes nothing
		}
		CHECK(r.hung == std::vector<uint32_t>{1}, "%zu", r.hung.size()); r.dev.swallow = 1; r.slept = 0; r.dev.deafAbort = r.dev.deafDevice = r.dev.deafBus = false; r.onSleep = [&] { r.dev.finish(); };
		CHECK(!r.pv.flush(1000)); CHECK(r.slept < 150, "%u ms for a disk given up", r.slept); CHECK(r.hung.size() == 1, "given up twice"); r.dev.held.clear();
		CHECK(r.pv.flush(1000)); CHECK(r.dev.medium[1] == r.dev.cache[1]);
	}
	Rig r; r.up();                                  // slow, but it answers now and then
	for (int i = 0; i < 4 * PV_HUNG; i++) {
		Job a = rw(r, true, 1, 0, 8, 0); r.dev.swallow = 1; CHECK(r.send(&a)); CHECK(r.pv.recover(a.slot, &a)); if (i % 3 == 2) { CHECK(r.send(&a)); r.all(); CHECK(good(a)); }
	}
	CHECK(r.hung.empty());
}
static void hotplug()
{
	Rig r; r.up(); r.dev.message(0, 2); r.dev.message(1, 2); r.dev.message(0, 3); r.dev.message(7, 1); r.dev.message(0, 900); r.pv.service();
	std::vector<std::pair<uint32_t, bool>> want{{2, true}, {2, false}, {3, true}}; CHECK(r.events == want);
	for (int i = 0; i < 100; i++) { r.dev.message(0, 1); r.pv.service(); } CHECK(r.events.size() == 103);
	// messages lost: every place is looked at, and the next message counts again
	r.events.clear(); r.dev.msgProd += 5000; r.dev.state()->msg_prod_idx = r.dev.msgProd; r.pv.service(); CHECK(r.events.size() == r.pv.maxTargets(), "%zu", r.events.size()); CHECK(r.dev.state()->msg_cons_idx == r.dev.msgProd);
	for (uint32_t i = 0; i < r.events.size(); i++) CHECK(r.events[i].first == i && r.events[i].second);
	r.events.clear(); r.pv.service(); CHECK(r.events.empty()); r.dev.message(1, 4); r.pv.service(); CHECK(r.events.size() == 1 && r.events[0].first == 4 && !r.events[0].second, "deaf for good");
}
// thousands of commands in any order, with faults, checked against a disk of our own
static void random(uint32_t seed)
{
	Rig r; r.dev.rnd.seed(seed); std::mt19937 rnd(seed); r.up(); r.onSleep = [&] { if (rnd() % 3) r.dev.finish(); };
	std::vector<uint8_t> shadow[TARGETS]; for (auto &s : shadow) s.assign(BLOCKS * BLOCK, 0);
	const int N = 100; std::vector<Job> job(N); std::vector<bool> use(N); uint32_t done = 0;
	auto check = [&](int i) {
		Job &j = job[i]; use[i] = false; done++;
		uint8_t *sh = shadow[j.target].data() + (uint64_t)j.lba * BLOCK;
		if (good(j) && j.d.moved == j.bytes) { if (j.write) memcpy(sh, r.mem(j.buf), j.bytes); else CHECK(!memcmp(sh, r.mem(j.buf), j.bytes), "wrong data, seed %u", seed); }
		else if (j.write) memcpy(sh, r.dev.cache[j.target].data() + (uint64_t)j.lba * BLOCK, j.bytes);       // may or may not be there
	};
	for (int step = 0; step < 20000; step++) {
		int i = rnd() % N;
		if (!use[i]) {              // each job has blocks and memory of its own
			uint32_t n = 1 + rnd() % 64; job[i] = rw(r, rnd() & 1, rnd() % TARGETS, i * 80 + rnd() % 16, n, i * 32768, 1 + rnd() % (n < 20 ? n : 20));
			if (job[i].write) for (uint32_t k = 0; k < job[i].bytes; k++) r.mem(job[i].buf)[k] = pat(step, k);
			if (rnd() % 300 == 0) { r.dev.swallow = 1; r.dev.deafAbort = rnd() & 1; r.dev.deafDevice = rnd() & 1; r.dev.deafBus = rnd() & 1; }
			if (rnd() % 100 == 0) { r.dev.faults = 1; static const uint16_t h[] = {0x26, 0x11, 0x20, 0, 0x0c}; r.dev.host = h[rnd() % 5]; r.dev.scsi = r.dev.host ? 0 : 2; r.dev.moved = 0; }
			CHECK(r.send(&job[i])); use[i] = true;
			if (r.dev.swallow == 0 && !r.dev.held.empty()) { r.pv.recover(job[i].slot, &job[i]); r.dev.held.clear(); }
		}
		r.dev.moved = r.dev.faults ? 0 : -1;
		if (rnd() % 2) r.dev.finish();
		if (rnd() % 4 == 0) r.pv.service();
		for (int k = 0; k < N; k++) if (use[k] && job[k].back) check(k);
	}
	r.dev.faults = 0; r.dev.moved = -1; r.all(); for (int k = 0; k < N; k++) if (use[k]) { CHECK(job[k].back, "never came back"); check(k); }
	for (int t = 0; t < TARGETS; t++) CHECK(shadow[t] == r.dev.cache[t]);
	CHECK(done > 5000 && !r.pv.busy() && r.pv.count.strange == 0);
}
// senders on threads of their own, the device on another, commands taken back in between
static void threads()
{
	Rig r; r.up(); bool stop = false; const int T = 4, EACH = 3000; int left = T;
	r.onSleep = [] { usleep(50); };
	std::vector<std::thread> v;
	for (int t = 0; t < T; t++) v.emplace_back([&, t] {
		// on a busy machine all may be sent before the first bad index: go on until the driver has seen one
		for (int i = 0; i < EACH || (i < 100 * EACH && !__atomic_load_n(&r.pv.count.resets, __ATOMIC_ACQUIRE)); i++) {
			bool w = !(i & 1); static thread_local Job j; j = rw(r, w, t % TARGETS, t * 100 + i / 2 % 50, 8, t * 65536 + (w ? 0 : 16384), 1 + i % 7);
			if (w) for (uint32_t k = 0; k < j.bytes; k++) r.mem(j.buf)[k] = pat(i + t, k);
			for (;;) { while (!r.send(&j)) usleep(20); while (!__atomic_load_n(&j.back, __ATOMIC_ACQUIRE)) usleep(5); if (good(j)) break; }
			if (!w) CHECK(!memcmp(r.mem(j.buf), r.mem(j.buf - 16384), j.bytes), "thread %d, %d", t, i);
		}
		__atomic_fetch_sub(&left, 1, __ATOMIC_ACQ_REL); });
	std::thread dev([&] { while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) if (!r.dev.finish()) usleep(5); });
	int n = 0; while (__atomic_load_n(&left, __ATOMIC_ACQUIRE)) { r.pv.service(); if (++n % 500 == 0) { std::lock_guard<std::recursive_mutex> g(r.m), h(r.dev.m); r.dev.state()->cmp_prod_idx = r.dev.cmpProd + 5000; } usleep(10); }
	for (auto &t : v) t.join();
	__atomic_store_n(&stop, true, __ATOMIC_RELEASE); dev.join(); CHECK(!r.pv.busy()); CHECK(r.pv.count.resets > 0);
}

static void memoryBar()
{
	const uint32_t qemu[6] = { 0xfebf0000 }, vmware[6] = { 0x4001, 0xfd3f8004 }, high[6] = { 0x4001, 4, 8 }, ports[6] = { 0x4001 }, none[6] = {}, unset[6] = { 1, 4, 0, 0xfd000000 };
	CHECK(pvMemoryBar(qemu) == 0); CHECK(pvMemoryBar(vmware) == 1); CHECK(pvMemoryBar(high) == 1); CHECK(pvMemoryBar(unset) == 3);
	CHECK(pvMemoryBar(ports) == -1); CHECK(pvMemoryBar(none) == -1);
}

int main(int, char **)
{
	alarm(100);
#define RUN(f) do { gTest = #f; f; } while (0)
	RUN(memoryBar()); RUN(basics()); RUN(starting()); RUN(answers()); RUN(limits()); RUN(strange()); RUN(recovery()); RUN(flushing()); RUN(flushingMany()); RUN(pulled()); RUN(outage()); RUN(waking()); RUN(hanging()); RUN(hotplug());
	for (uint32_t s = 1; s <= 6; s++) RUN(random(s));
	RUN(threads());
	puts("AnathemaPVSCSI: all tests passed"); return 0;
}
