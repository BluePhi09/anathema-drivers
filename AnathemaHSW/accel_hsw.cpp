// The AnathemaGPU user client's backend (NVClean/src/accel.h) on hgt. A connection is a client of hgt with an address space of
// its own; memory is system memory; a channel is a place in the client's queue: all channels of a connection run in order.
// An EXEC's pushes are batches at 8-byte aligned addresses, each with its own MI_BATCH_BUFFER_END. SPDX-License-Identifier: MIT
#include "accel_hsw.h"
#ifndef AGPU_LEAVES
#define AGPU_LEAVES
#endif
#include "../NVClean/src/accel.h"

struct nvc_accel_conn { HgtSpace *s; uint32_t gen; bool vm; };
struct nvc_accel_bo { uint64_t n; uint64_t page[1]; };
struct nvc_accel_chan { nvc_accel_conn *c; };

static Hgt *H;
static uint32_t gen;                                    // a stopped engine takes the clients' spaces with it
static uint16_t devId;
static bool stuck;
static void (*notify)(void);
enum { OUT_MAX = HGT_OWN_JOBS, VA_BITS = 31, MAP_PIECE = 8192 };          // jobs one process may have waiting or running

struct Locked { Locked() { hswLock(); } ~Locked() { hswUnlock(); } };
static HgtSpace *space(const nvc_accel_conn *c) { return c && c->s && H && c->gen == gen ? c->s : nullptr; }
static int err(int e)
{
	switch (e) {
	case HGT_OK: return AGPU_OK;
	case HGT_EINVAL: case HGT_EREFUSED: return AGPU_EINVAL;
	case HGT_ENOMEM: return AGPU_ENOMEM;
	case HGT_EFULL: return AGPU_ENOSPC;
	default: return AGPU_ENODEV;
	}
}

void hswAccelUse(Hgt *h, uint16_t device) { if (H && !h) stuck = stuck || H->stuck; H = h; devId = device; gen++; }
void hswAccelDone() { if (notify) notify(); }

int nvc_accel_ready(void) { Locked l; return H && H->up && !H->lost; }
int nvc_accel_mock(void) { return 0; }
// Whose turn it is, for how long, and who pays for it is hgt.cpp's (users, HGT_LOST_*): none of the client's own rules for NVIDIA cards
int nvc_accel_rule(uint32_t) { return 0; }
uint32_t nvc_accel_limit_ms(void) { return HGT_JOB_MS; }
int nvc_accel_time_limit(uint32_t) { return AGPU_OK; }
uint64_t nvc_accel_chan_ctx_size(nvc_accel_chan *) { return 0; }
int nvc_accel_chan_on_card(nvc_accel_chan *) { return 0; }
int nvc_accel_shows_jobs(void) { return 1; }           // never blind: whose time it was is hgt.cpp's to say
int nvc_accel_chan_run(nvc_accel_chan *, int) { return AGPU_EINVAL; }
int nvc_accel_chan_bind(nvc_accel_conn *, nvc_accel_chan *, nvc_accel_bo *) { return AGPU_EINVAL; }
int nvc_accel_chan_timed_out(nvc_accel_chan *) { return 0; }
int nvc_accel_keep_pages(void) { Locked l; return stuck || (H && H->stuck); }
uint64_t nvc_accel_features(void)
{
	return AGPU_FEATURE_SYNC_TIMELINE | AGPU_FEATURE_SYNC_EXPORT | AGPU_FEATURE_SYNC_TRANSFER | AGPU_FEATURE_WAIT_SUBMITTED | AGPU_FEATURE_ASYNC_BIND | AGPU_FEATURE_EXEC | AGPU_FEATURE_USER_MEMORY;
}
int nvc_accel_device_info(nvc_accel_conn *, struct agpu_device_info *o)
{
	*o = agpu_device_info{};
	o->chipset = 0x75; o->platform = AGPU_PLATFORM_IGP; o->vendor_id = 0x8086; o->device_id = devId; o->pci_dev = 2;
	o->gpc_count = 1; o->tpc_count = 2;
	const char *a = "Intel Haswell graphics (GT2)", *b = "HSW GT2";
	for (int i = 0; (o->name[i] = a[i]); i++) {}
	for (int i = 0; (o->chip[i] = b[i]); i++) {}
	return AGPU_OK;
}
int nvc_accel_getparam(nvc_accel_conn *, uint64_t p, uint64_t *v)
{
	switch (p) {
	case AGPU_PARAM_PCI_VENDOR: *v = 0x8086; return AGPU_OK;
	case AGPU_PARAM_PCI_DEVICE: *v = devId; return AGPU_OK;
	case AGPU_PARAM_BUS_TYPE: *v = 2; return AGPU_OK;
	case AGPU_PARAM_CHIPSET_ID: *v = 0x75; return AGPU_OK;
	case AGPU_PARAM_FB_SIZE: case AGPU_PARAM_VRAM_BAR_SIZE: case AGPU_PARAM_VRAM_USED: case AGPU_PARAM_HAS_VMA_TILEMODE: *v = 0; return AGPU_OK;
	case AGPU_PARAM_GRAPH_UNITS: *v = 1 | 2 << 8; return AGPU_OK;
	case AGPU_PARAM_VA_KERNEL_START: *v = 0; return AGPU_OK;
	case AGPU_PARAM_VA_BITS: *v = VA_BITS; return AGPU_OK;
	case AGPU_PARAM_GPFIFO_ENTRIES: *v = OUT_MAX * HGT_JOB_BATCHES; return AGPU_OK;
	default: return AGPU_EINVAL;
	}
}
int nvc_accel_class_list(nvc_accel_conn *, uint32_t, uint32_t *, uint32_t, uint32_t *n) { *n = 0; return AGPU_OK; }
int nvc_accel_zcull_info(nvc_accel_conn *, struct agpu_zcull_info *) { return AGPU_ENOSYS; }

int nvc_accel_open(nvc_accel_conn **out)
{
	Locked l;
	int e;
	if (!H) return AGPU_ENODEV;
	nvc_accel_conn *c = (nvc_accel_conn *)hswAlloc(sizeof *c);
	if (!c) return AGPU_ENOMEM;
	if (!(c->s = hgtOpen(H, &e, hswSelf()))) { hswFree(c, sizeof *c); return err(e); }
	c->gen = gen;
	*out = c;
	return AGPU_OK;
}
// Waits until the jobs up to `job` have ended and nothing of c is in the chip any more, without keeping the lock meanwhile: others go on submitting.
// True for as long as the caller keeps the lock: pages may only go out of its page table then. nullptr: its space is gone. *called: may give up, too
static HgtSpace *quiet(nvc_accel_conn *c, uint64_t job, bool *called = nullptr)
{
	HgtSpace *s;
	while ((s = space(c)) && (s->completed < job || !hgtTryQuiesce(H, s))) {      // hgtTryQuiesce holds back the rest of its jobs: only once these have ended
		const int l = s->leaving ? HSW_STAYS : hswLeaving();
		if (l == HSW_GOES) hgtLeave(H, s);                  // killed in this very call: the user client hears of it only when the call has returned
		else if (l == HSW_CALLED && called) { s->hold = false; *called = true; break; }
		hswUnlock(); hswSleepMs(1); hswLock();
	}
	return s;
}
void nvc_accel_close(nvc_accel_conn *c)
{
	Locked l;
	if (HgtSpace *s = space(c)) hgtLeave(H, s);
	if (HgtSpace *s = quiet(c, 0)) hgtClose(H, s);
	hswFree(c, sizeof *c);
}
void nvc_accel_leave(nvc_accel_conn *c) { Locked l; if (HgtSpace *s = space(c)) hgtLeave(H, s); }
int nvc_accel_vm_init(nvc_accel_conn *c, uint64_t, uint64_t) { Locked l; if (!space(c)) return AGPU_ENODEV; c->vm = true; return AGPU_OK; }     // the kernel needs nothing there

int nvc_accel_bo_vram(nvc_accel_conn *, uint64_t, uint64_t, uint32_t, nvc_accel_bo **) { return AGPU_ENOSPC; }         // there is none: system memory instead
uint64_t nvc_accel_vram_takes(uint64_t) { return 0; }
int nvc_accel_heap_size(nvc_accel_conn *, uint64_t *b) { *b = 1ull << 30; return AGPU_OK; }   // the user client's account for page tables
int nvc_accel_bo_pages(nvc_accel_conn *, const uint64_t *phys, uint64_t n, int cached, nvc_accel_bo **out)
{
	if (!cached || !n || n > HGT_VA_SIZE >> 12) return AGPU_EINVAL;
	for (uint64_t i = 0; i < n; i++) if (phys[i] >> 39 || phys[i] & 0xfff) return AGPU_EINVAL;     // more than an entry can name
	nvc_accel_bo *b = (nvc_accel_bo *)hswAlloc(sizeof *b + (n - 1) * 8);
	if (!b) return AGPU_ENOMEM;
	b->n = n;
	for (uint64_t i = 0; i < n; i++) b->page[i] = phys[i];
	*out = b;
	return AGPU_OK;
}
void nvc_accel_bo_free(nvc_accel_conn *, nvc_accel_bo *b) { if (b) hswFree(b, sizeof *b + (b->n - 1) * 8); }
int nvc_accel_bo_lit(nvc_accel_conn *, nvc_accel_bo **, uint64_t *) { return AGPU_ENOSYS; }
int nvc_accel_mapped(nvc_accel_conn *, uint64_t, uint64_t) { return 0; }
int nvc_accel_bo_at(nvc_accel_conn *, uint64_t, uint64_t, nvc_accel_conn *, nvc_accel_bo **, uint64_t *) { return AGPU_ENOSYS; }

static bool rangeOk(uint64_t va, uint64_t size) { return !((va | size) & 0xfff) && size && va < HGT_VA_SIZE && size <= HGT_VA_SIZE - va; }
int nvc_accel_map(nvc_accel_conn *c, nvc_accel_bo *b, uint64_t off, uint64_t va, uint64_t size, uint32_t kind)
{
	if (kind || !rangeOk(va, size) || off & 0xfff || off >> 12 > b->n || size >> 12 > b->n - (off >> 12)) return AGPU_EINVAL;
	const uint32_t n = (uint32_t)(size >> 12);
	for (uint32_t at = 0, k; at < n; at += k) {             // in pieces: 1 GiB takes some 4 ms, and everybody needs the lock
		k = n - at < MAP_PIECE ? n - at : (uint32_t)MAP_PIECE;
		Locked l;
		HgtSpace *s = space(c);
		if (!s) return AGPU_ENODEV;                         // the driver has stopped: its space is gone, with everything in it
		if (const int e = hgtMap(H, s, va + ((uint64_t)at << 12), b->page + (off >> 12) + at, k)) {
			if (at && (s = quiet(c, 0))) hgtUnmap(H, s, va, at);        // all or nothing: the caller gives the pages back
			return err(e);
		}
	}
	return AGPU_OK;
}
static int unmap(nvc_accel_conn *c, uint64_t va, uint64_t size)
{
	Locked l;
	HgtSpace *s = space(c);
	bool called = false;
	if (!s) return AGPU_OK;                                 // nothing reaches anything any more, or nvc_accel_keep_pages
	if (!rangeOk(va, size)) return AGPU_EINVAL;
	// First every job that was sent before this ends, on the ring or still waiting: one whose program is gone would run what an empty page holds, opcode 0,
	// which by the manual may hang the system. The pages may be given back as soon as this returns
	if (!(s = quiet(c, s->submitted, &called))) return AGPU_OK;
	if (called) return AGPU_EBUSY;                          // a signal: nothing has changed, it may ask again
	int e = hgtUnmap(H, s, va, (uint32_t)(size >> 12));
	hswAccelDone();
	return err(e);
}
int nvc_accel_unmap(nvc_accel_conn *c, uint64_t va, uint64_t size)
{
	const int e = unmap(c, va, size);
	hswWork();                                              // its jobs that came meanwhile were held back
	return e;
}
int nvc_accel_sparse(nvc_accel_conn *, uint64_t, uint64_t, int) { return AGPU_ENOSYS; }

int nvc_accel_chan_alloc(nvc_accel_conn *c, uint32_t runlist, const uint32_t *, const uint32_t *, uint32_t, int, nvc_accel_chan **out)
{
	if (runlist != AGPU_ENGINE_RUNLIST_GR) return AGPU_ENOSYS;
	nvc_accel_chan *ch = (nvc_accel_chan *)hswAlloc(sizeof *ch);
	if (!ch) return AGPU_ENOMEM;
	ch->c = c;
	*out = ch;
	return AGPU_OK;
}
void nvc_accel_chan_free(nvc_accel_conn *, nvc_accel_chan *ch) { hswFree(ch, sizeof *ch); }
static uint32_t jobsFree(const HgtSpace *s)
{
	return s->prog->jobs < OUT_MAX ? OUT_MAX - s->prog->jobs : 0;
}
uint32_t nvc_accel_chan_room(nvc_accel_chan *ch)
{
	Locked l;
	HgtSpace *s = space(ch->c);
	if (s && s->prog->jobs && hswLeaving()) return ~0u;     // the user client waits until there is room: nvc_accel_chan_push turns it away instead
	return s ? jobsFree(s) * HGT_JOB_BATCHES : 0;
}
int nvc_accel_chan_push(nvc_accel_chan *ch, const struct agpu_exec_push *p, uint32_t n, uint64_t *seq)
{
	hswLock();
	HgtSpace *s = space(ch->c);
	int e = s ? HGT_OK : HGT_ELOST;
	bool again = false, begun = false;
	for (uint32_t i = 0; !e && i < n; i++) if (p[i].va & 7 || p[i].va >= HGT_VA_SIZE || p[i].va_len > HGT_VA_SIZE - p[i].va) e = HGT_EINVAL;
	if (!e) *seq = s->submitted;
	for (uint32_t i = 0; !e && i < n;) {
		HgtBatch b[HGT_JOB_BATCHES];
		uint32_t k = 0;
		for (; k < HGT_JOB_BATCHES && i < n; k++, i++) b[k] = HgtBatch{(uint32_t)p[i].va, p[i].va_len};
		for (;;) {
			Hgt *h = H;                                 // stays until its last check has ended, also when the driver stops
			HgtCheck *check;
			if (!(s = space(ch->c))) { e = HGT_ELOST; break; }
			e = hgtCheckBegin(h, s, b, k, &check);
			if (e == HGT_EFULL) if (const int l = hswLeaving()) {               // its end waits for this call. With a handler for the signal it may ask again,
				again = l == HSW_CALLED && !begun;                              // unless a part of it runs already
				e = HGT_ELOST;
				break;
			}
			if (e == HGT_EFULL) { hswUnlock(); hswSleepMs(1); hswLock(); continue; }       // too many jobs, its own or others'; every job ends
			if (e) break;
			hswUnlock();
			hgtCheck(h, check);
			hswLock();
			if ((e = hgtCheckEnd(h, check, seq)) != HGT_EAGAIN) {
				if (!e && i < n) { hswUnlock(); hswWork(); hswLock(); }        // the next one may have to wait for its room
				break;
			}
		}
		begun = true;
	}
	hswUnlock();
	hswWork();
	return again ? AGPU_EBUSY : err(e);
}
uint64_t nvc_accel_chan_completed(nvc_accel_chan *ch) { Locked l; HgtSpace *s = space(ch->c); return s ? s->good : 0; }
int nvc_accel_chan_error(nvc_accel_chan *ch) { Locked l; HgtSpace *s = space(ch->c); return !s || s->dead || s->leaving; }
void nvc_accel_chan_dump(nvc_accel_chan *, const char *) {}     // hgt logged the registers when it stopped the client
void nvc_accel_set_notify(void (*fn)(void)) { notify = fn; }
