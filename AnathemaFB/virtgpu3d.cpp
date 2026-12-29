// AnathemaVirtGPU: virtio-gpu 3D (VIRTIO_GPU_F_VIRGL with CONTEXT_INIT and RESOURCE_BLOB) for user space, so Mesa's
// Venus Vulkan driver can run on the host's GPU (QEMU -device virtio-vga-gl/virtio-gpu-gl-pci,venus=on,blob=on,
// hostmem=...). The device side (queue, requests) is hw_virtio.cpp; this file is what Linux's virtgpu DRM driver gives
// Mesa, behind an IOUserClient (AnathemaVirtGPU.h has the interface):
//   capsets (GET_CAPSET_INFO/GET_CAPSET), one context per connection (CTX_CREATE with the capset in context_init),
//   blob resources in guest memory or host memory (RESOURCE_CREATE_BLOB), host blobs mapped into the host-visible
//   region (RESOURCE_MAP_BLOB) and from there into the client's task, command streams (SUBMIT_3D) on the context's
//   rings, each with a fence (FLAG_FENCE | FLAG_INFO_RING_IDX); a fence completes when the device returns its request,
//   which it does when the host's timeline reaches it. Timeline sync objects (64-bit counters) live here: a submission
//   names the counters its fence sets, and clients wait on them (Mesa's vn_renderer_sync is exactly that).
// Written from the OASIS VIRTIO 1.2 specification (5.7) and Linux's public virtgpu uapi header for the semantics.
// No GPL code.
//
// Robustness against a buggy or hostile client: every handle is checked against the connection's own tables, sizes
// and counts are bounded before anything is allocated, user memory is only read by user_copy.h and
// user_memory.h, the connection's resources, syncs and context are torn down when it closes or its task dies, and a context is only
// destroyed on the host after its fences came back (or 5 s passed: then it is destroyed anyway and its fences are
// left to complete, or never, without touching the connection's memory).
// The client gets the host-visible pages of its host blobs mapped (device memory). xnu cannot take device pages back
// from a task that made its own reference to them (vm_remap, a memory entry), so a range of the host-visible region
// goes to another blob only after the kernel has seen that no such reference exists ("what a client may keep", below).
#include "virtio_gpu.h"
#include "AnathemaVirtGPU.h"
#include "../shared/screen_rights.h"
#include "guest_account.h"
#include "user_copy.h"
#include "v3d_checks.h"
#include "../shared/user_memory.h"
#include "cached_map.h"
#include <IOKit/IOUserClient.h>
#include <pexpert/pexpert.h>
#include <sys/random.h>
#include <sys/systm.h>
#include <sys/kauth.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <kern/task_ref.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach/vm_map.h>

static uint64_t progLogAt;
static bool progLog()
{
	uint64_t t;
	absolutetime_to_nanoseconds(mach_absolute_time(), &t);
	return progMayLog(&progLogAt, t);
}
#define PROG_LOG(...) do { if (progLog()) FB_LOG(__VA_ARGS__); } while (0)    // what a program can cause

extern "C" vm_map_t get_task_map(task_t);     // com.apple.kpi.unsupported, like vm_protect and mach_vm_region
extern "C" unsigned long long ml_phys_read_double_64(addr64_t);
extern "C" void mp_rendezvous_no_intrs(void (*action)(void *), void *arg);   // com.apple.kpi.unsupported, in no public header
extern "C" uint64_t physmap_base;             // where the kernel sees all of physical memory (osfmk/x86_64/pmap.c)

using namespace vgpu;

void vgSetQueueVector(VGPU *g, uint16_t vector);
uint16_t vgQueueVector(VGPU *g);

namespace {
struct ReqCapsetInfo { Hdr h; uint32_t index, pad; } __attribute__((packed));
struct RespCapsetInfo { Hdr h; uint32_t id, maxVer, maxSize, pad; } __attribute__((packed));
struct ReqCapset { Hdr h; uint32_t id, version; } __attribute__((packed));
struct ReqCtxCreate { Hdr h; uint32_t nlen, contextInit; char name[64]; } __attribute__((packed));
struct ReqCtxRes { Hdr h; uint32_t id, pad; } __attribute__((packed));
struct ReqSubmit { Hdr h; uint32_t size, pad; } __attribute__((packed));
struct ReqBlob { Hdr h; uint32_t id, blobMem, blobFlags, nr; uint64_t blobId, size; } __attribute__((packed));
struct ReqMapBlob { Hdr h; uint32_t id, pad; uint64_t offset; } __attribute__((packed));
struct RespMapInfo { Hdr h; uint32_t mapInfo, pad; } __attribute__((packed));
struct ReqResource { Hdr h; uint32_t id, pad; } __attribute__((packed));

// a guest blob's memory entries must fit one request's indirect table: 64 MiB is 16384 pages, 256 KiB of entries
enum { MAX_RES = 65536, MAX_SYNCS = 65536, MAX_GUEST_BLOB = 64u << 20, MAX_HOST_BLOBS = 16384 };
const uint64_t MAX_BLOB = 1ull << 36;
// host blobs of one connection, in all: the host allocates them (Venus: device memory) whether or not they are mapped
const uint64_t MAX_HOST_TOTAL = 16ull << 30;
} // namespace

// ---- device-level 3D state (under g->lock unless said) -------------------------------------------------------

static void accountPut(VGPU *g, VGuestAccount *a);

static void ctxUnref(VCtx *c)
{
	if (!c || --c->refs) return;
	accountPut(c->g, c->account);
	IODelete(c, VCtx, 1);
}

// ---- shared syncs (ANVGPU_SYNC_EXPORT / IMPORT): the device's table of exported syncs, sorted by token ----------
// A table entry holds no reference: the sync leaves the table with its last reference. Under g->lock.
enum { MAX_SHARES = 4096, MAX_EXPORTS_PER_CONNECTION = 256, MAX_BAD_IMPORTS = 64 };

static uint32_t shareFind(VGPU *g, uint64_t lo, uint64_t hi, bool *found)
{
	uint32_t a = 0, b = g->shareCount;
	while (a < b) {
		uint32_t m = (a + b) / 2;
		const VGPU::SyncShare &e = g->shares[m];
		if (e.hi < hi || (e.hi == hi && e.lo < lo)) a = m + 1;
		else b = m;
	}
	*found = a < g->shareCount && g->shares[a].lo == lo && g->shares[a].hi == hi;
	return a;
}

static void shareRemove(VGPU *g, VSync *s)
{
	bool found = false;
	uint32_t i = shareFind(g, s->tokLo, s->tokHi, &found);
	if (!found || g->shares[i].s != s) return;
	memmove(&g->shares[i], &g->shares[i + 1], (g->shareCount - i - 1) * sizeof g->shares[0]);
	g->shareCount--;
}

static void syncUnref(VSync *s)
{
	if (!s || --s->refs) return;
	if (s->exported && s->g) shareRemove(s->g, s);
	IODelete(s, VSync, 1);
}

// ---- the display pipe's blob lookups: host blobs by where they are mapped ------------------------------------------
enum { MAX_BLOBS_AT = 1024 };

static void blobAtAdd(VGPU *g, uint64_t off, uint64_t len, uint32_t res)
{
	IOLockLock(g->lock);
	if (g->blobAt && g->blobAtN < MAX_BLOBS_AT) g->blobAt[g->blobAtN++] = {off, len, res};
	IOLockUnlock(g->lock);
}

// ---- ANVGPU_SURFACE_TWIN ---------------------------------------------------------------------------------------------
int vgTwinLookup(VGPU *g, const VPipeFrame &f, VScanout *s)
{
	int r = TWIN_NONE;
	const uint64_t now = mach_absolute_time();
	IOLockLock(g->lock);
	uint32_t at = 8;
	for (uint32_t i = 0; i < 8; i++) if (g->shownSids[i].sid == f.sid) at = i;
	if (at == 8) at = g->shownNext++ % 8;
	g->shownSids[at].sid = f.sid;
	g->shownSids[at].at = now;
	for (auto &t : g->twins) {
		if (!f.sid || t.sid != f.sid) continue;
		r = t.stale || t.stride < (uint64_t)f.w * 4 || (uint64_t)t.stride * (f.h - 1) + f.w * 4 > t.need ? TWIN_STALE : TWIN_SHOW;
		s->res = t.res;
		s->offset = t.offset;
		s->stride = t.stride;
	}
	IOLockUnlock(g->lock);
	return r;
}

void vgTwinRefused(VGPU *g, uint32_t sid)
{
	IOLockLock(g->lock);
	g->twinsOff = true;
	for (auto &t : g->twins) if (t.sid) t.stale = true;
	IOLockUnlock(g->lock);
	FB_LOG("virtgpu: the device does not scan out surface %u's twin: no twins on this boot", sid);
}

static bool twinsUsable(VGPU *g)
{
	return g->blob && !g->twinsOff && !g->flipsOff && !g->asleep && (g->pipeFlip > 0 || (g->pipeFlip < 0 && g->scanoutShown));
}

// Where [va, va + size) of a task lies in the host-visible region: every page must follow the one before. 0: it does not
static uint64_t hostVisibleAt(VGPU *g, task_t task, uint64_t va, uint64_t size)
{
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(va, size, kIODirectionOut, task);
	if (!md) return 0;
	uint64_t pa = 0;
	if (md->prepare() == kIOReturnSuccess) {
		uint64_t off = 0;
		while (off < size) {
			IOByteCount sl = 0;
			const uint64_t at = md->getPhysicalSegment(off, &sl, kIOMemoryMapperNone);
			if (!at || !sl || (off && at != pa + off)) break;
			if (!off) pa = at;
			off += sl;
		}
		if (off < size || !g->shmLen || pa < g->shmPhys || pa + size > g->shmPhys + g->shmLen) pa = 0;
		md->complete();
	}
	md->release();
	return pa;
}

// A mark left by a server that died or lost an IDLE must not hold the display back for good: 1 s.
static uint64_t busyStale()
{
	static uint64_t t;
	if (!t) nanoseconds_to_absolutetime(1000000000ull, &t);
	return t;
}

bool vgSurfaceBusy(VGPU *g, uint32_t sid, uint64_t *mark)
{
	IOLockLock(g->lock);
	const bool b = g->busy.busy(sid, mark, mach_absolute_time(), busyStale());
	IOLockUnlock(g->lock);
	return b;
}

// seq: the command buffer's submission number (address field), not 0
static IOReturn vgBusy(VGPU *g, uint32_t sid, uint64_t seq, bool start)
{
	if (!seq) return kIOReturnBadArgument;
	IOReturn rc = kIOReturnSuccess;
	IOLockLock(g->lock);
	if (!start) g->busy.remove(sid, seq);
	else if (!g->busy.add(sid, seq, mach_absolute_time(), busyStale()))
		rc = kIOReturnNoResources;    // the caller waits for its GPU instead
	IOLockUnlock(g->lock);
	return rc;
}

static bool vgIsServer(VGPU *g, task_t task)
{
	IOLockLock(g->lock);
	const bool is = task && task == g->server;
	IOLockUnlock(g->lock);
	return is;
}

static IOReturn vgTwin(VGPU *g, task_t task, const anvgpu_surface_twin *t, uint64_t *state)
{
	*state = 0;
	if (!t->surface_id || t->op > ANVGPU_TWIN_IDLE || t->pad) return kIOReturnBadArgument;
	if (!task || task != g->server) return kIOReturnNotPrivileged;
	if (t->op == ANVGPU_TWIN_BUSY || t->op == ANVGPU_TWIN_IDLE) return vgBusy(g, t->surface_id, t->address, t->op == ANVGPU_TWIN_BUSY);
	VScanout s = {};
	if (t->op == ANVGPU_TWIN_SET) {
		if (!t->size || t->size > (64ull << 20) || t->address + t->size < t->address || (t->address & 3) || !t->pitch ||
		    (t->pitch & 3) || t->pitch > t->size)
			return kIOReturnBadArgument;
		VPipeFrame f = {};
		f.need = t->size;
		f.pa = hostVisibleAt(g, task, t->address, t->size);
		if (!f.pa || !vgPipeLookup(g, f, &s)) return kIOReturnNotFound;
	}
	uint64_t age = ~0ull;
	const uint64_t now = mach_absolute_time();
	IOReturn rc = kIOReturnSuccess;
	IOLockLock(g->lock);
	const bool usable = twinsUsable(g);
	for (auto &q : g->shownSids) if (q.sid == t->surface_id) absolutetime_to_nanoseconds(now - q.at, &age);
	const bool shown = age < 10000000000ull;
	VGPU::VTwin *slot = nullptr, *empty = nullptr;
	for (auto &q : g->twins) {
		if (q.sid == t->surface_id) slot = &q;
		else if (!q.sid && !empty) empty = &q;
	}
	if (t->op == ANVGPU_TWIN_CLEAR) {
		if (slot) *slot = {};
		slot = nullptr;
	} else if (t->op == ANVGPU_TWIN_SET && usable) {
		if (!shown) rc = kIOReturnNotReady;
		else if (!slot && !(slot = empty)) rc = kIOReturnNoResources;    // another surface's pages may be stale
		else {
			// the blob may have gone since the lookup
			bool there = false;
			for (uint32_t i = 0; i < g->blobAtN; i++) there |= g->blobAt[i].res == s.res;
			if (there) *slot = {t->surface_id, s.res, t->pitch, s.offset, t->size, false};
			else rc = kIOReturnNotFound;
		}
	}
	if (!rc && usable) *state = (shown ? ANVGPU_TWIN_SHOWN : 0) | (slot && !slot->stale ? ANVGPU_TWIN_IS_SET : 0);
	IOLockUnlock(g->lock);
	if (t->op == ANVGPU_TWIN_SET)
		FB_LOG("virtgpu: surface %u: twin in resource %u at 0x%llx, %u bytes a row -> 0x%x", t->surface_id, s.res, (unsigned long long)s.offset, t->pitch, rc);
	return rc;
}

// a resource going away: no longer found by the pipe, and off any output the pipe flipped it to.
// The lookups run under the output's mode lock, so once this returns no flip to it can start.
static void pipeForget(VGPU *g, uint32_t res)
{
	IOLockLock(g->lock);
	for (uint32_t i = 0; i < g->blobAtN;)
		if (g->blobAt[i].res == res) g->blobAt[i] = g->blobAt[--g->blobAtN];
		else i++;
	for (auto &t : g->twins) if (t.sid && t.res == res) t.stale = true;
	IOLockUnlock(g->lock);
	for (uint32_t i = 0; i < 16; i++)
		if (g->heads[i]) vgScanoutRelease(g, i, res);
}

bool vgPipeLookup(VGPU *g, const VPipeFrame &f, VScanout *s)
{
	bool found = false;
	IOLockLock(g->lock);
	if (f.pa && g->shmLen && f.pa >= g->shmPhys && f.pa + f.need <= g->shmPhys + g->shmLen) {
		uint64_t off = f.pa - g->shmPhys;
		for (uint32_t i = 0; i < g->blobAtN && !found; i++) {
			const VGPU::VBlobAt &a = g->blobAt[i];
			uint32_t at = 0;
			if (!blobOffset(off, f.need, a.off, a.len, &at)) continue;
			s->res = a.res;
			s->offset = at;
			found = true;
		}
	}
	IOLockUnlock(g->lock);
	return found;
}

// The display pipe's own GUEST blobs: a plane-0 IOSurface's pages (its memory descriptor, already wired by the
// accelerator family) as a blob the output can scan out in place. Up to SURF_BLOBS surfaces, each retained (keyed by
// the object, so a reused surface id never matches) with its pages wired again for the blob's life; the least
// recently shown one goes when a new one needs room: RESOURCE_UNREF first, unwired once the device has answered.
static IOBufferMemoryDescriptor *devBuffer(uint64_t len);

// ---- guest pages and the device ----------------------------------------------------------------------------------
// Pages are unwired only when the device cannot reach them any more: it answered that the blob is gone (or never was),
// or it was reset. Without an answer (a host that stands still for more than 2 s) they are held, wired and counted, and
// asked for again later.

// (under g->lock) a program's share, one reference more
static VGuestAccount *accountGet(VGPU *g, const void *program, uint32_t uid)
{
	VGuestAccount *a = g->accounts;
	while (a && (a->program != program || a->uid != uid)) a = a->next;
	if (!a) {
		if (!(a = IONew(VGuestAccount, 1))) return nullptr;
		*a = {program, uid, 0, 0, g->accounts, 0, 0};
		g->accounts = a;
	}
	a->refs++;
	return a;
}

// (under g->lock)
static void accountPut(VGPU *g, VGuestAccount *a)
{
	if (!a || --a->refs) return;
	VGuestAccount **p = &g->accounts;
	while (*p && *p != a) p = &(*p)->next;
	if (*p) *p = a->next;
	IODelete(a, VGuestAccount, 1);
}

// (under g->lock) len bytes less; a: null for the display's surfaces
static void guestUncount(VGPU *g, VGuestAccount *a, uint64_t len, bool import)
{
	g->guestWired -= len;
	if (a) a->bytes -= len;
	if (a && import) a->imports--;
}

// The program's memory, wired, with no page in it twice (guest_account.h counts blobs, so a page may be in one only once).
// One at a time: what is refused is let go before the next is wired.
static IOReturn importWire(VGPU *g, task_t task, uint64_t at, uint64_t span, IOMemoryDescriptor **out)
{
	const uint32_t pages = (uint32_t)(span >> PAGE_SHIFT);
	VRun *r = IONewData(VRun, pages);
	if (!r) return kIOReturnNoMemory;
	IOLockLock(g->importLock);
	IOReturn rc = anaUserMemory(task, at, span, out);
	if (rc == kIOReturnSuccess) {
		uint32_t n = 0;
		uint64_t off = 0;
		while (off < span && n < pages) {
			IOByteCount len = 0;
			const uint64_t pa = (*out)->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
			if (!pa || !len) break;
			if (len > span - off) len = (IOByteCount)(span - off);
			r[n++] = {pa, len};
			off += len;
		}
		if (off < span || runsOverlap(r, n)) {
			(*out)->complete();
			OSSafeReleaseNULL(*out);
			rc = kIOReturnBadArgument;
		}
	}
	IOLockUnlock(g->importLock);
	IOFreeData(r, (vm_size_t)pages * sizeof(VRun)); // IODeleteData's type check only compiles with Apple's clang, not on Linux (portable/)
	return rc;
}

// the host's resource goes; true: the device cannot reach its pages any more
static bool hostLetGo(VGPU *g, uint32_t res)
{
	ReqResource r = {};
	r.h = vgHdr(RES_UNREF);
	r.id = res;
	uint32_t type = 0;
	return vgCommand(g, &r, sizeof r, sizeof(Hdr), OK_NODATA, "unref blob", nullptr, nullptr, 0, &type) ||
	       type == ERR_RESOURCE_ID;
}

// takes over the caller's reference on md, wired, and its bytes in the account
static void holdPages(VGPU *g, IOMemoryDescriptor *md, uint64_t len, uint32_t res, VGuestAccount *a, bool import)
{
	FB_LOG("virtgpu: resource %u: %llu KiB of guest pages kept, the device did not let go of them", res, len >> 10);
	VGPU::VHeld *h = IONew(VGPU::VHeld, 1);
	if (!h) return;                      // they stay wired and counted for good
	IOLockLock(g->lock);
	*h = {md, len, res, a, g->held, import};
	if (a) a->refs++;
	g->held = h;
	IOLockUnlock(g->lock);
}

// (under g->lock)
static void heldFree(VGPU *g, VGPU::VHeld *h)
{
	h->md->complete();
	h->md->release();
	guestUncount(g, h->account, h->len, h->import);
	accountPut(g, h->account);
	IODelete(h, VGPU::VHeld, 1);
}

// asks again for pages the device had not answered for; ends at the first one it still does not answer for, and then asks
// nothing for 2 s (each such question costs the caller as much)
static void askForHeld(VGPU *g)
{
	for (;;) {
		IOLockLock(g->lock);
		uint64_t pause;
		nanoseconds_to_absolutetime(g->heldPause * 1000000000ull, &pause);
		if (g->held) vgReap(g);              // any answer ends "stuck"
		const bool ask = !g->stuck && (!g->heldAsked || mach_absolute_time() - g->heldAsked > pause);
		VGPU::VHeld *h = ask ? g->held : nullptr;
		if (h) g->held = h->next;
		IOLockUnlock(g->lock);
		if (!h) return;
		const uint32_t res = h->res;
		const bool gone = hostLetGo(g, res);
		IOLockLock(g->lock);
		g->heldPause = askAgainIn(g->heldPause, gone);
		if (gone) heldFree(g, h);
		else { askLast(&g->held, h); g->heldAsked = mach_absolute_time(); }
		IOLockUnlock(g->lock);
		if (!gone) return;
		FB_LOG("virtgpu: resource %u: the device let go of its pages now", res);
	}
}

static void surfBlobFree(VGPU *g, VGPU::VSurfBlob &b)
{
	if (hostLetGo(g, b.res)) {
		static int logged;
		if (logged++ < 8) FB_LOG("virtgpu: display pipe: guest blob %u let go, its pages unwired", b.res);
		b.md->complete();
		b.md->release();
		IOLockLock(g->lock);
		guestUncount(g, nullptr, b.len, false);
		IOLockUnlock(g->lock);
	} else
		holdPages(g, b.md, b.len, b.res, nullptr, false);
	b.surface->release();
	b = {};
}

bool vgSurfaceBlob(VGPU *g, const VPipeFrame &f, VScanout *s)
{
	if (!g->blob || g->guestScanoutOff || !f.md || !f.surface) return false;
	if (!(g->pipeFlip > 0 || g->guestBlobOK)) return false;       // the host has not said it can (anapipeflip: tests)
	uint64_t now = mach_absolute_time();
	IOLockLock(g->lock);
	for (uint32_t i = 0; i < SURF_BLOBS; i++)
		if (g->surfBlobs[i].surface == f.surface && g->surfBlobs[i].md == f.md) {
			g->surfBlobs[i].used = now;
			s->res = g->surfBlobs[i].res;
			s->offset = f.mdOffset;
			IOLockUnlock(g->lock);
			return true;
		}
	IOLockUnlock(g->lock);
	uint64_t len = round_page(f.md->getLength());
	if (!len || len > (256ull << 20) || f.mdOffset + f.need > len) return false;
	// room: a free slot, else the least recently used (not what any output shows: never the newest)
	uint32_t slot = SURF_BLOBS;
	VGPU::VSurfBlob old = {};
	IOLockLock(g->lock);
	for (uint32_t i = 0; i < SURF_BLOBS && slot == SURF_BLOBS; i++)
		if (!g->surfBlobs[i].surface) slot = i;
	if (slot == SURF_BLOBS) {
		// all taken: the least recently used of those no output shows and no flip still waits on (never the
		// buffer on screen, nor the one it replaced before the host has taken the flip); none: this frame is copied
		for (uint32_t i = 0; i < SURF_BLOBS; i++) {
			const VGPU::VSurfBlob &c = g->surfBlobs[i];
			if (c.onScreen || c.pendingSeq) continue;
			if (slot == SURF_BLOBS || c.used < g->surfBlobs[slot].used) slot = i;
		}
		if (slot == SURF_BLOBS) { IOLockUnlock(g->lock); return false; }
		old = g->surfBlobs[slot];
		g->surfBlobs[slot] = {};
	}
	bool room = g->guestWired + len <= max_mem / 4;
	if (room) g->guestWired += len;
	IOLockUnlock(g->lock);
	if (old.surface) surfBlobFree(g, old);
	if (!room) return false;
	VGPU::VSurfBlob b = {};
	b.md = f.md;
	b.len = len;
	bool prepared = f.md->prepare(kIODirectionOut) == kIOReturnSuccess, ok = prepared;
	IOBufferMemoryDescriptor *entries = nullptr;
	uint32_t runs = 0, answer = ~0u;
	for (int pass = 0; ok && pass < 2; pass++) {
		MemEntry *m = pass ? (MemEntry *)entries->getBytesNoCopy() : nullptr;
		uint64_t off = 0, rp = 0, rl = 0;
		runs = 0;
		while (off < len) {
			IOByteCount sl = 0;
			uint64_t pa = f.md->getPhysicalSegment(off, &sl, kIOMemoryMapperNone);
			if (!pa || !sl) break;
			// pages in the host-visible region are a host blob already, not guest memory (a surface over a blob that
			// vgPipeLookup no longer knows): the device refused such a list, which turned flips off for the whole boot
			if (g->shmLen && pa >= g->shmPhys && pa < g->shmPhys + g->shmLen) break;
			if (sl > len - off) sl = (IOByteCount)(len - off);
			if (rl && rp + rl == pa && rl + sl < 0x80000000ull) rl += sl;
			else {
				if (rl) { if (m) m[runs] = {rp, (uint32_t)rl, 0}; runs++; }
				rp = pa; rl = sl;
			}
			off += sl;
		}
		if (rl) { if (m) m[runs] = {rp, (uint32_t)rl, 0}; runs++; }
		if (off < len) ok = false;                          // a hole: not all of it is wired memory
		if (ok && !pass) {
			entries = devBuffer((uint64_t)runs * sizeof(MemEntry));
			ok = entries && entries->prepare() == kIOReturnSuccess;
			if (!ok) OSSafeReleaseNULL(entries);
		}
	}
	if (ok) {
		b.res = vgNewResourceId(g);
		ReqBlob rq = {};
		rq.h = vgHdr(RES_CREATE_BLOB);
		rq.id = b.res;
		rq.blobMem = ANVGPU_BLOB_MEM_GUEST;
		rq.nr = runs;
		rq.size = len;
		ok = vgCommand(g, &rq, sizeof rq, sizeof(Hdr), OK_NODATA, "create surface blob", nullptr, entries,
		               (uint64_t)runs * sizeof(MemEntry), &answer);
	}
	if (entries) { entries->complete(); entries->release(); }
	if (!ok && !answer) {
		// no answer: the device may still make the blob, and reach its pages
		f.md->retain();
		holdPages(g, f.md, len, b.res, nullptr, false);
		return false;
	}
	if (!ok) {
		// (a blob the device refused to create holds nothing: the pages can be unwired)
		IOLockLock(g->lock);
		g->guestWired -= len;
		IOLockUnlock(g->lock);
		if (prepared) f.md->complete();
		return false;
	}
	f.md->retain();
	f.surface->retain();
	b.surface = f.surface;
	b.used = now;
	IOLockLock(g->lock);
	slot = placeFor(g->surfBlobs, SURF_BLOBS, slot);         // (another output can have taken it meanwhile)
	if (slot < SURF_BLOBS) g->surfBlobs[slot] = b;
	IOLockUnlock(g->lock);
	if (slot == SURF_BLOBS) { surfBlobFree(g, b); return false; }
	static int logged;
	if (logged++ < 8)
		FB_LOG("virtgpu: display pipe: surface pages as guest blob %u (%llu KiB in %u runs)", b.res, len >> 10, runs);
	s->res = b.res;
	s->offset = f.mdOffset;
	return true;
}

// (under g->lock) which surface blobs the outputs show, and which wait for a flip's answer
void vgSurfaceBlobsFlipped(VGPU *g, uint32_t res, uint64_t seq)
{
	uint64_t now = mach_absolute_time();
	for (uint32_t i = 0; i < SURF_BLOBS; i++) {
		VGPU::VSurfBlob &b = g->surfBlobs[i];
		if (!b.surface) continue;
		if (b.res == res) { b.onScreen = true; b.pendingSeq = 0; b.used = now; }
		else if (b.onScreen) { b.onScreen = false; b.pendingSeq = seq; }
	}
}

void vgSurfaceBlobsFlipDone(VGPU *g, uint64_t seq)
{
	uint64_t now = mach_absolute_time();
	for (uint32_t i = 0; i < SURF_BLOBS; i++) {
		VGPU::VSurfBlob &b = g->surfBlobs[i];
		if (b.surface && b.pendingSeq && b.pendingSeq <= seq) { b.pendingSeq = 0; b.used = now; }
	}
}

void vgSurfaceBlobsOffScreen(VGPU *g)
{
	uint64_t now = mach_absolute_time();
	for (uint32_t i = 0; i < SURF_BLOBS; i++) {
		VGPU::VSurfBlob &b = g->surfBlobs[i];
		if (b.surface && (b.onScreen || b.pendingSeq)) { b.onScreen = false; b.pendingSeq = 0; b.used = now; }
	}
}

// surface blobs no output has shown for a second (and no flip waits on) are let go: RESOURCE_UNREF, then unwired
// (Apple's paravirtual mapper does the same: unwired one second after its last use)
void vgSurfaceBlobCollect(VGPU *g)
{
	askForHeld(g);
	uint64_t second;
	nanoseconds_to_absolutetime(1000000000ull, &second);
	for (;;) {
		VGPU::VSurfBlob b = {};
		IOLockLock(g->lock);
		// read under the lock: with an earlier time, a surface used while this waited for the lock looked 2^64 ticks
		// old and was let go in the middle of its flip (blobs freed and remade while two surfaces took turns)
		uint64_t now = mach_absolute_time();
		for (uint32_t i = 0; i < SURF_BLOBS && !b.surface; i++) {
			VGPU::VSurfBlob &c = g->surfBlobs[i];
			if (c.surface && !c.onScreen && !c.pendingSeq && now - c.used > second) { b = c; c = {}; }
		}
		IOLockUnlock(g->lock);
		if (!b.surface) return;
		surfBlobFree(g, b);
	}
}

// the device would not scan out a surface blob (virtio-vga-gl answers 0x1200 to guest blobs): no more for this boot
void vgSurfaceBlobRefused(VGPU *g, uint32_t res)
{
	VGPU::VSurfBlob b = {};
	IOLockLock(g->lock);
	bool first = !g->guestScanoutOff;
	g->guestScanoutOff = true;
	for (uint32_t i = 0; i < SURF_BLOBS; i++)
		if (g->surfBlobs[i].res == res) { b = g->surfBlobs[i]; g->surfBlobs[i] = {}; }
	IOLockUnlock(g->lock);
	if (first) FB_LOG("virtgpu: the device does not scan out guest blobs: the display pipe copies from now on");
	if (b.surface) surfBlobFree(g, b);
}

static void resUnref(VRes *r)
{
	if (r && !--r->refs) IODelete(r, VRes, 1);
}

static void holesReset(VGPU *g)
{
	g->holeCount = 0;
	if (g->shmLen) g->holes[g->holeCount++] = {0, g->shmLen};
}

// first fit, page aligned; ~0 when the region is full
static uint64_t holeAlloc(VGPU *g, uint64_t len)
{
	for (uint32_t i = 0; i < g->holeCount; i++) {
		if (g->holes[i].len < len) continue;
		uint64_t off = g->holes[i].off;
		g->holes[i].off += len;
		g->holes[i].len -= len;
		if (!g->holes[i].len) {
			memmove(&g->holes[i], &g->holes[i + 1], (g->holeCount - i - 1) * sizeof g->holes[0]);
			g->holeCount--;
		}
		return off;
	}
	return ~0ull;
}

static void holeFree(VGPU *g, uint64_t off, uint64_t len)
{
	uint32_t i = 0;
	while (i < g->holeCount && g->holes[i].off < off) i++;
	bool left = i > 0 && g->holes[i - 1].off + g->holes[i - 1].len == off;
	bool right = i < g->holeCount && off + len == g->holes[i].off;
	if (left && right) {
		g->holes[i - 1].len += len + g->holes[i].len;
		memmove(&g->holes[i], &g->holes[i + 1], (g->holeCount - i - 1) * sizeof g->holes[0]);
		g->holeCount--;
	} else if (left) {
		g->holes[i - 1].len += len;
	} else if (right) {
		g->holes[i].off = off;
		g->holes[i].len += len;
	} else if (g->holeCount < VGPU_MAX_HOLES) {
		memmove(&g->holes[i + 1], &g->holes[i], (g->holeCount - i) * sizeof g->holes[0]);
		g->holes[i] = {off, len};
		g->holeCount++;
	} else {
		FB_LOG("virtgpu: host-visible map full of holes, %llu bytes at 0x%llx lost", len, off);
	}
}

// after every bring-up: capsets, an empty host-visible map, the interrupt vector again
void vg3dDeviceUp(VGPU *g)
{
	g->numCapsets = 0;
	g->numCapsets = askCapsets(*(volatile uint32_t *)(g->devcfg + 12), VGPU_MAX_CAPSETS, [&](uint32_t i, uint32_t at) {
		ReqCapsetInfo rq = {};
		rq.h = vgHdr(GET_CAPSET_INFO);
		rq.index = i;
		RespCapsetInfo rs = {};
		uint32_t type = 0;
		if (!vgCommand(g, &rq, sizeof rq, sizeof rs, OK_CAPSET_INFO, "capset info", &rs, nullptr, 0, &type))
			return type && type != ~0u ? 0 : -1;
		g->capsets[at].id = rs.id;
		g->capsets[at].maxVer = rs.maxVer;
		g->capsets[at].maxSize = rs.maxSize;
		FB_LOG("virtgpu: capset %u: id %u, max version %u, max size %u", i, rs.id, rs.maxVer, rs.maxSize);
		return 1;
	});
	// The map of the region is made once and kept over later bring-ups (S3): the host forgets its mappings, but
	// clients may still have older blobs' pages mapped, and those ranges stay taken until the blobs are destroyed.
	IOLockLock(g->lock);
	if (!g->holes && (g->holes = IONew(VGPU::Hole, VGPU_MAX_HOLES))) holesReset(g);
	if (!g->holes) g->shmLen = 0;
	IOLockUnlock(g->lock);
	if (g->irqMode == VGPU_IRQ_MSI) vgSetQueueVector(g, 0);
}

// (called with g->lock held, by the wake path)
void vg3dDeviceLost(VGPU *g)
{
	g->blobAtN = 0;
	// the display pipe's surface blobs went with the device: their pages are free to unwire (no RESOURCE_UNREF)
	for (uint32_t i = 0; i < SURF_BLOBS; i++) {
		VGPU::VSurfBlob &b = g->surfBlobs[i];
		if (!b.surface) continue;
		b.md->complete();
		g->guestWired -= b.len;
		b.md->release();
		b.surface->release();
		b = {};
	}
	while (VGPU::VHeld *h = g->held) {
		g->held = h->next;
		heldFree(g, h);
	}
}

// a fenced submission came back (or was abandoned): its ring has reached the fence, its syncs go up to their values,
// the resources it kept busy are idle unless a later fence has them
static void fenceDone(VGPU *g, VFence *f, uint32_t respType, bool onQueue)
{
	VCtx *c = f->ctx;
	if (respType != OK_NODATA) {
		c->errors++;
		if (respType) PROG_LOG("virtgpu: context %u ring %u fence %llu: response 0x%x", c->id, f->ring, f->id, respType);
	}
	if (f->ring < 64 && c->ringDone[f->ring] < f->id) c->ringDone[f->ring] = f->id;
	fenceBack(c->account, &g->fenceChains, &g->strandedChains, c->destroyed, onQueue);
	c->fencesDone++;
	if (c->pending) c->pending--;
	for (uint32_t i = 0; i < f->nsig; i++) {
		if (f->sig[i]->value < f->val[i]) f->sig[i]->value = f->val[i];
		syncUnref(f->sig[i]);
	}
	for (uint32_t i = 0; i < f->nbusy; i++) {
		if (f->busy[i]->busyFence == f->id) f->busy[i]->busyFence = 0;
		resUnref(f->busy[i]);
	}
	if (f->sig) IODelete(f->sig, VSync *, f->nsig);
	if (f->val) IODelete(f->val, uint64_t, f->nsig);
	if (f->busy) IODelete(f->busy, VRes *, f->nbusy);
	ctxUnref(c);
	IODelete(f, VFence, 1);
	IOLockWakeup(g->lock, &g->event, false);
}

void vg3dComplete(VGPU *g, VReq *r)
{
	VFence *f = r->fence;
	r->fence = nullptr;
	if (f) fenceDone(g, f, r->respType, true);
}

// a wired kernel copy of a user command stream, for the device to read
// wired kernel memory for the device to read, in as few physical runs as the allocator gives (contiguous first)
static IOBufferMemoryDescriptor *devBuffer(uint64_t len)
{
	IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task, kIODirectionOut | kIOMemoryPhysicallyContiguous, (vm_size_t)len, 0x000FFFFFFFFFF000ULL);
	if (!b) b = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionOut, (vm_size_t)len, PAGE_SIZE);
	return b;
}

static IOBufferMemoryDescriptor *cmdFromUser(task_t task, uint64_t addr, uint32_t len, IOReturn *rc)
{
	IOBufferMemoryDescriptor *b = devBuffer(len);
	if (!b) { *rc = kIOReturnNoMemory; return nullptr; }
	if ((*rc = b->prepare()) != kIOReturnSuccess) { b->release(); return nullptr; }
	if ((*rc = vgFromUser(task, addr, b->getBytesNoCopy(), len)) != kIOReturnSuccess) {
		b->complete();
		b->release();
		return nullptr;
	}
	return b;
}

// ---- what a client may keep of the host-visible region ---------------------------------------------------------
//
// A host blob is mapped into the client's task straight from the host-visible region: device memory, behind a VM
// object of IOKit's device pager. A task can give that object references of its own: vm_remap() of the mapping,
// mach_make_memory_entry() of it (and whatever is mapped from that entry, in this task or another one it is sent to).
// Those keep the pages mapped after our IOMemoryMap is gone (IOKit unmaps only its own range, and the pmap keeps no
// reverse map of device pages, so nothing in xnu can take them back). If the range were then given to another blob,
// the task would read and write another client's memory (anvgpu-remap-test showed exactly that).
//
// So a range goes back to the free list only after the kernel has seen, as the client's mapping goes, that no such
// reference exists (xnu source: vm_map_remap_extract, vm_map_entry_update_is_shared, vm_map_region_top_walk):
//   1. the mapping's maximum protection becomes none (vm_protect): anything made from it from then on can never
//      read or write it (a remap or memory entry inherits at most that);
//   2. every map entry over the mapping is still our object (the object id of a kernel probe mapping of the same
//      descriptor), contiguous, and not shared: xnu marks an entry is_shared whenever a remap or a memory entry is
//      extracted from it and never clears the mark;
//   3. the object holds no more references than those entries plus ours (as counted when the mapping was made):
//      this catches a memory entry made before the original entry was replaced by a mapping of that entry.
//      The VM reports one less while paging is in progress on the object (vm_map_region_top_walk). Read in
//      xnu-12377.121.6: whatever holds paging on an object while the object is unlocked also holds a reference of
//      its own for that time (vm_fault_internal and vm_fault_wire_fast take both under one lock and end the paging
//      first; msync, vm_object_copy_slowly, vm_map_create_upl and the apple-protect, dyld and shared-region pagers
//      reference the object first), except a fault walking down a shadow chain, and a device pager's object is
//      never a shadow (copy strategy none and true_share: any copy of it is a real copy); pageout and the
//      compressor only touch pageable pages, a UPL holds activity, not paging. So the one less only cancels such a
//      short-lived reference: the count can read high (the range just waits) but cannot hide one that keeps a
//      mapping. Since 27.3's kernel is newer than that source, the count is still read several times, at uneven
//      gaps, and must be exact every time (anvgpu-remap-test's hammer case tries to make it read low).
// A range that fails any of this is held back ("kept"). It may go to later host blobs of the same connection (whatever
// kept the old mapping got it from that task, so it can only see that task's own memory again: this is how a
// swapchain whose buffers WindowServer composites as IOSurfaces gets them back after a resize; the old objects stay
// attached to the range), and it returns to the free list once every object it has had has no references but ours
// again: the same exact count, at three checks at least 100 ms apart (reclaimKept), so a reference kept in another
// task holds it back for as long as it exists. A range whose count is unknown stays kept until reboot.
// Boot-arg anvgpustrict=1 trusts none of this: a kept range is never reused, by anyone, until reboot (zero-copy
// display then runs the region out over time and falls back to copying).
// A connection's teardown runs before its task's address space is torn down when the task dies holding the only send
// right (the no-senders notification is synchronous in ipc_space_terminate, which task_terminate_internal calls before
// vm_map_terminate), so a client that just dies still has its mappings checked. Ones that are already gone (the task
// unmapped them itself, exec'd, or shared its connection with another task that outlived it) fail the check.

static bool regionAt(vm_map_t map, mach_vm_address_t at, vm_region_flavor_t flavor, void *info,
                     mach_msg_type_number_t count, mach_vm_address_t *start, mach_vm_size_t *size)
{
	mach_vm_address_t a = at;
	mach_vm_size_t sz = 0;
	mach_port_t name = MACH_PORT_NULL;
	if (mach_vm_region(map, &a, &sz, flavor, (vm_region_info_t)info, &count, &name) != KERN_SUCCESS) return false;
	if (start) *start = a;
	if (size) *size = sz;
	return true;
}

// one page of the descriptor mapped into the kernel: its region names the descriptor's VM object and counts its refs.
// Default cache mode: any other one is written into the object and would change the client's mapping too (IOKit's
// memoryReferenceMap sets it on the named entry; seen as write-combined mapped memory turning uncached, 2x slower).
static IOMemoryMap *probeMap(IOMemoryDescriptor *md, unsigned *objId, int *refs)
{
	IOMemoryMap *p = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly, 0, PAGE_SIZE);
	if (!p) return nullptr;
	vm_region_top_info_data_t t = {};
	if (!regionAt(get_task_map(kernel_task), p->getAddress(), VM_REGION_TOP_INFO, &t, VM_REGION_TOP_INFO_COUNT, nullptr,
	              nullptr)) {
		p->release();
		return nullptr;
	}
	*objId = t.obj_id;
	*refs = t.ref_count;
	return p;
}

static int probeRefs(IOMemoryMap *p)
{
	vm_region_top_info_data_t t = {};
	if (!regionAt(get_task_map(kernel_task), p->getAddress(), VM_REGION_TOP_INFO, &t, VM_REGION_TOP_INFO_COUNT, nullptr,
	              nullptr))
		return -1;
	return t.ref_count;
}

// the object's references now, without the probe (0: unknown). Taken once for a new host blob before any task maps it
// (nobody else can reach the object then, so nothing can make it read high), and again after each mapping is made.
static int refsNow(IOMemoryDescriptor *md)
{
	unsigned id = 0;
	int refs = 0;
	IOMemoryMap *p = probeMap(md, &id, &refs);
	if (!p) return 0;
	p->release();
	return refs - 1;                   // without the probe
}

// Host memory the device calls cached, mapped cached for the calling task: why and how is in cached_map.h.
struct Machine {
	uint64_t cr3() { uint64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
	uint64_t cr4() { uint64_t v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
	uint64_t pat() { uint32_t a, d; __asm__ volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(0x277)); return (uint64_t)d << 32 | a; }
	uint64_t read(uint64_t at) { return ml_phys_read_double_64(at); }
	bool cas(uint64_t at, uint64_t was, uint64_t now)
	{
		return __atomic_compare_exchange_n((volatile uint64_t *)(physmap_base + at), &was, now, false, __ATOMIC_SEQ_CST,
		                                   __ATOMIC_SEQ_CST);
	}
	void invlpg(uint64_t va) { __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory"); }
	// Every processor comes to the action with interrupts off and leaves when all have been through it; the calling
	// thread's does the work. Interrupts must be on and no spin lock held (mapRes holds an IOLock).
	template <class F> void alone(const F &f)
	{
		struct Call { const F &f; thread_t who; } c = {f, current_thread()};
		mp_rendezvous_no_intrs([](void *p) { Call *c = (Call *)p; if (current_thread() == c->who) c->f(); }, &c);
	}
	bool touch(uint64_t va) { uint8_t c; return !copyin(va, &c, 1); }
	void pause() { IODelay(2); }
};

static cachedmap::Result mapCached(task_t task, uint64_t va, uint64_t pa, uint32_t pages)
{
	// (the walk starts at the running task's table)
	if (current_task() != task) return {0, "asked for by another task", 0};
	Machine m;
	return cachedmap::make(m, va, pa, pages);
}

// The client's mapping m of md is about to be released: true when nothing of it can outlive the release (see above).
// It is left without access either way.
static bool mappingPrivate(task_t task, IOMemoryMap *m, IOMemoryDescriptor *md, int refsAtMap, const char **why)
{
	vm_map_t map = task ? get_task_map(task) : nullptr;
	mach_vm_address_t addr = m->getAddress(), end = addr + m->getLength();
	*why = "no reference count from map time";
	if (refsAtMap <= 0) return false;
	*why = "mapping is gone";
	if (!map || vm_protect(map, (vm_address_t)addr, (vm_size_t)(end - addr), TRUE, VM_PROT_NONE) != KERN_SUCCESS)
		return false;
	unsigned obj = 0;
	int refs = 0;
	*why = "no probe";
	IOMemoryMap *probe = probeMap(md, &obj, &refs);
	if (!probe) return false;
	bool ok = true;
	int entries = 0;
	for (mach_vm_address_t a = addr; ok && a < end; entries++) {
		vm_region_basic_info_data_64_t b = {};
		vm_region_top_info_data_t t = {};
		mach_vm_address_t start = 0;
		mach_vm_size_t size = 0;
		if (!regionAt(map, a, VM_REGION_BASIC_INFO_64, &b, VM_REGION_BASIC_INFO_COUNT_64, &start, &size) || start != a ||
		    !size) {
			*why = "hole in the mapping";
			ok = false;
		} else if (b.shared) {
			*why = "shared (remapped or made into a memory entry)";
			ok = false;
		} else if (b.max_protection != VM_PROT_NONE) {
			*why = "protection not lowered";
			ok = false;
		} else if (!regionAt(map, a, VM_REGION_TOP_INFO, &t, VM_REGION_TOP_INFO_COUNT, nullptr, nullptr) ||
		           t.obj_id != obj) {
			*why = "another object in the mapping's place";
			ok = false;
		}
		a = start + size;
	}
	// the mapping's entries, the descriptor's own reference and the probe: any other reference is someone's copy
	int want = refsAtMap - 1 + entries + 1;
	for (int i = 0; ok && i < 3; i++) {
		if (i) IODelay(20);
		int now = probeRefs(probe);
		if (now != want) {
			*why = now > want ? "more references than the mapping's" : "reference count unreadable";
			FB_LOG("virtgpu: host blob mapping: %d references to its object, %d expected", now, want);
			ok = false;
		}
	}
	probe->release();
	return ok;
}

// ---- kept ranges -------------------------------------------------------------------------------------------------

struct VKept {
	VKept *next;
	VKept *older;                    // the range's earlier blobs (reused by their connection), still waited for
	IOMemoryDescriptor *md;          // the old blob's descriptor: its VM object is what may still be mapped somewhere
	uint64_t off, len;               // the range of the region
	int want;                        // the object's references when nothing but ours has it (with a probe; <= 0: never)
	uint64_t owner;                  // the id of the connection whose later blobs may use it (0 once it closed); ids
	                                 // are never reused, so a range can never pass to a later connection
	uint32_t clean;                  // checks in a row that found exactly `want`
	uint64_t checkedAt;              // mach_absolute_time of the last check
};

// Programs' mappings of host blobs over a sleep (virtio_park.h). A held one loses its pages, and who touches it sleeps in
// the page fault until it is let go; that is how IOKit does it for device memory (IOMemoryDescriptor::redirect, which
// IOFramebuffer uses for a card's memory over its power changes). Under g->lock.
void vgHoldMaps(VGPU *g, bool hold)
{
	if (g->mapsHeld == hold) return;
	g->mapsHeld = hold;
	uint32_t n = 0;
	for (VGPU::VHostMap *m = g->hostMaps; m; m = m->next, n++) m->md->redirect(nullptr, hold);
	FB_LOG("virtgpu: %u mapped host blobs %s", n, hold ? "held" : "let go");
}

static bool hostMapAdd(VGPU *g, IOMemoryDescriptor *md)
{
	VGPU::VHostMap *m = IONew(VGPU::VHostMap, 1);
	if (!m) return false;
	IOLockLock(g->lock);
	m->md = md;
	m->next = g->hostMaps;
	g->hostMaps = m;
	if (g->mapsHeld) md->redirect(nullptr, true);
	IOLockUnlock(g->lock);
	return true;
}

// before the descriptor is released or put on the kept list
static void hostMapRemove(VGPU *g, IOMemoryDescriptor *md)
{
	VGPU::VHostMap *gone = nullptr;
	IOLockLock(g->lock);
	for (VGPU::VHostMap **p = &g->hostMaps; *p; p = &(*p)->next) {
		if ((*p)->md != md) continue;
		gone = *p;
		*p = gone->next;
		if (g->mapsHeld) md->redirect(nullptr, false);
		break;
	}
	IOLockUnlock(g->lock);
	if (gone) IODelete(gone, VGPU::VHostMap, 1);
}

static void keptFree(VKept *k)
{
	while (k) {
		VKept *o = k->older;
		OSSafeReleaseNULL(k->md);
		IODelete(k, VKept, 1);
		k = o;
	}
}

// A blob's range goes on the kept list (from destroyRes), with what was waited for on it before (older). Takes md.
static bool strictRanges()
{
	uint32_t v = 0;
	return PE_parse_boot_argn("anvgpustrict", &v, sizeof v) && v == 1;
}

static void keepRange(VGPU *g, IOMemoryDescriptor *md, uint64_t off, uint64_t len, int want, uint64_t owner,
                      VKept *older)
{
	VKept *k = IONew(VKept, 1);
	if (!k) {
		// nothing to hold it with: the range is lost until reboot, which is safe
		OSSafeReleaseNULL(md);
		keptFree(older);
		return;
	}
	bzero(k, sizeof *k);
	k->md = md;
	k->older = older;
	k->off = off;
	k->len = len;
	k->want = want;
	k->owner = owner;
	IOLockLock(g->lock);
	k->next = g->kept;
	g->kept = k;
	g->quarantined += len;
	IOLockUnlock(g->lock);
}

// A kept range of this connection's for a new blob of `len` bytes (whole, not much bigger), taken off the list: the
// new blob carries it, and its range waits for these older objects too when the blob goes. null when there is none.
static VKept *takeKept(VGPU *g, uint64_t owner, uint64_t len)
{
	VKept *got = nullptr;
	if (!owner || strictRanges()) return nullptr;
	IOLockLock(g->lock);
	for (VKept **p = &g->kept; *p; p = &(*p)->next) {
		VKept *k = *p;
		if (k->owner != owner || k->len < len || k->len > 2 * len) continue;
		g->quarantined -= k->len;
		*p = k->next;
		k->next = nullptr;
		got = k;
		break;
	}
	IOLockUnlock(g->lock);
	return got;
}

// one check of one object: exactly the references it has when nobody but us holds it, at six reads 10-220 us apart
// (uneven, so work timed against the checks cannot line up with all of them; see "what a client may keep")
static bool keptExact(VKept *k)
{
	if (k->want <= 0) return false;
	unsigned id = 0;
	int refs = 0;
	IOMemoryMap *p = probeMap(k->md, &id, &refs);
	if (!p) return false;
	bool exact = refs == k->want;
	for (int i = 0; exact && i < 5; i++) {
		IODelay(10 + (uint32_t)((mach_absolute_time() >> 3) & 0x7f) + 20 * i);
		exact = probeRefs(p) == k->want;
	}
	p->release();
	return exact;
}

// The kept ranges whose objects nobody but us references any more go back to the free list (see above). Checks each
// range at most every 100 ms; a range returns after three exact checks in a row of every object it has had.
static void reclaimKept(VGPU *g)
{
	if (strictRanges()) return;
	IOLockLock(g->lock);
	VKept *list = g->kept;
	g->kept = nullptr;
	IOLockUnlock(g->lock);
	uint64_t now = mach_absolute_time(), gap;
	nanoseconds_to_absolutetime(100000000ull, &gap);
	VKept *keep = nullptr, *done = nullptr;
	while (VKept *k = list) {
		list = k->next;
		if (now - k->checkedAt >= gap) {
			k->checkedAt = now;
			k->clean = keptExact(k) ? k->clean + 1 : 0;
			// older objects of the range that are let go of are dropped from the chain
			for (VKept **o = &k->older; *o;) {
				VKept *ok = *o;
				ok->clean = keptExact(ok) ? ok->clean + 1 : 0;
				if (ok->clean >= 3) {
					*o = ok->older;
					ok->older = nullptr;
					keptFree(ok);
				} else {
					o = &ok->older;
				}
			}
		}
		if (k->clean >= 3 && !k->older) { k->next = done; done = k; }
		else { k->next = keep; keep = k; }
	}
	IOLockLock(g->lock);
	while (VKept *k = keep) {
		keep = k->next;
		k->next = g->kept;
		g->kept = k;
	}
	for (VKept *k = done; k; k = k->next) {
		g->quarantined -= k->len;
		holeFree(g, k->off, k->len);
	}
	IOLockUnlock(g->lock);
	while (VKept *k = done) {
		done = k->next;
		FB_LOG("virtgpu: %llu KiB of the host-visible region at 0x%llx are free again (no mapping of them is left)",
		       k->len >> 10, k->off);
		k->next = nullptr;
		keptFree(k);
	}
}

// a connection closed: its kept ranges wait for their references to go like everyone's
static void disownKept(VGPU *g, uint64_t owner)
{
	IOLockLock(g->lock);
	for (VKept *k = g->kept; k; k = k->next)
		if (k->owner == owner) k->owner = 0;
	IOLockUnlock(g->lock);
}

// ---- the service ------------------------------------------------------------------------------------------------

class AnathemaVirtGPU : public IOService {
	OSDeclareDefaultStructors(AnathemaVirtGPU)
public:
	VGPU *g;
	IOWorkLoop *wl;
	IOFilterInterruptEventSource *irq;
	bool setupIrq();
	void stopIrq();
	static bool irqFilter(OSObject *owner, IOFilterInterruptEventSource *src);
	static void irqAction(OSObject *owner, IOInterruptEventSource *src, int count);
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	                       IOUserClient **handler) override;
	void free() override;
};
OSDefineMetaClassAndStructors(AnathemaVirtGPU, IOService)

bool AnathemaVirtGPU::irqFilter(OSObject *owner, IOFilterInterruptEventSource *)
{
	VGPU *g = ((AnathemaVirtGPU *)owner)->g;
	if (g->irqMode == VGPU_IRQ_INTX) {
		// the ISR register clears on read and lowers the line; 0 means another device on a shared line
		if (!g->isr || !(*g->isr & 3)) return false;
	}
	g->irqCount++;
	return true;
}

void AnathemaVirtGPU::irqAction(OSObject *owner, IOInterruptEventSource *, int)
{
	VGPU *g = ((AnathemaVirtGPU *)owner)->g;
	IOLockLock(g->lock);
	vgReap(g);
	IOLockUnlock(g->lock);
}

static bool msixEnabled(IOPCIDevice *pci)
{
	uint8_t p = pci->configRead8(0x34) & 0xfc;
	for (int guard = 0; p && guard < 48; guard++) {
		if (pci->configRead8(p) == 0x11) return pci->configRead16(p + 2) & 0x8000;
		p = pci->configRead8(p + 1) & 0xfc;
	}
	return false;
}

// A message-signalled interrupt where the PCI family offers one (virtio-pci has MSI-X only; the device then needs
// the queue's vector, table entry 0), else the INTx line with the ISR register. Without either, waits poll.
bool AnathemaVirtGPU::setupIrq()
{
	IOPCIDevice *pci = g->pci;
	wl = IOWorkLoop::workLoop();
	if (!wl) return false;
	int msiIndex = -1, type = 0;
	for (int i = 0; pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessaged) { msiIndex = i; break; }
	for (int attempt = 0; attempt < 2; attempt++) {
		bool msi = attempt == 0 && msiIndex >= 0;
		if (attempt == 0 && !msi) continue;
		g->irqMode = msi ? VGPU_IRQ_MSI : VGPU_IRQ_INTX;
		if (msi) vgSetQueueVector(g, 0);
		else vgSetQueueVector(g, 0xffff);
		irq = IOFilterInterruptEventSource::filterInterruptEventSource(this, irqAction, irqFilter, pci, msi ? msiIndex : 0);
		if (!irq || wl->addEventSource(irq) != kIOReturnSuccess) {
			OSSafeReleaseNULL(irq);
			continue;
		}
		irq->enable();
		if (msi && (!msixEnabled(pci) || vgQueueVector(g) != 0)) {
			FB_LOG("virtgpu: MSI-X index %d not usable (enabled %d, vector 0x%x), trying INTx", msiIndex,
			       msixEnabled(pci), vgQueueVector(g));
			irq->disable();
			wl->removeEventSource(irq);
			OSSafeReleaseNULL(irq);
			continue;
		}
		FB_LOG("virtgpu: interrupts: %s (index %d)", msi ? "MSI-X" : "INTx", msi ? msiIndex : 0);
		return true;
	}
	g->irqMode = VGPU_IRQ_POLL;
	vgSetQueueVector(g, 0xffff);
	FB_LOG("virtgpu: no interrupt, waits poll");
	return false;
}

void AnathemaVirtGPU::stopIrq()
{
	if (irq) {
		irq->disable();
		if (wl) wl->removeEventSource(irq);
		OSSafeReleaseNULL(irq);
	}
	if (g) g->irqMode = VGPU_IRQ_POLL;
	OSSafeReleaseNULL(wl);
}

void AnathemaVirtGPU::free()
{
	stopIrq();
	IOService::free();
}

void vg3dPublish(IOService *fb, VGPU *g)
{
	if (!g->virgl || g->service) return;
	AnathemaVirtGPU *s = OSTypeAlloc(AnathemaVirtGPU);
	if (!s) return;
	s->g = g;
	if (!s->init() || !s->attach(fb)) { s->release(); return; }
	if (!s->start(fb)) { s->detach(fb); s->release(); return; }
	s->setupIrq();
	char ids[64] = "";
	for (uint32_t i = 0; i < g->numCapsets; i++) {
		char one[12];
		snprintf(one, sizeof one, "%s%u", i ? "," : "", g->capsets[i].id);
		strlcat(ids, one, sizeof ids);
	}
	s->setProperty("capsets", ids);
	s->setProperty("hostmem", g->shmLen, 64);
	s->setProperty("context-init", g->ctxInit);
	s->setProperty("interrupts", g->irqMode == VGPU_IRQ_MSI ? "MSI-X" : g->irqMode == VGPU_IRQ_INTX ? "INTx" : "polled");
	// Whether the host shows a blob put on the scanout depends on the host's display (QEMU's egl-headless showed
	// Venus blobs black; Anthem's own window shows them): only the VM's launcher knows, and says so per run.
	s->setProperty("AnathemaScanoutShown", g->scanoutShown);
	// the working 3D side AnathemaGA turns the Metal layer on for by default (kAnaGPU3DKey, AnathemaAccel/metal_policy.h)
	s->setProperty("AnathemaGPU3D", true);
	if (!g->blobAt) g->blobAt = IONew(VGPU::VBlobAt, MAX_BLOBS_AT);
	g->service = s;
	s->registerService();
	FB_LOG("virtgpu: 3D published: capsets %s, host-visible %llu MiB, context init %d", ids, g->shmLen >> 20, g->ctxInit);
}

void vg3dUnpublish(VGPU *g)
{
	AnathemaVirtGPU *s = (AnathemaVirtGPU *)g->service;
	if (!s) return;
	g->service = nullptr;
	s->stopIrq();
	s->terminate(kIOServiceSynchronous);
	s->g = nullptr;                    // (a connection's last reference can outlive g)
	s->release();
}

// ---- busy marks without a 3D side -------------------------------------------------------------------------------
// The display of a VM whose GPU is another device (a passed-through card): its pipe holds back frames the display
// server's GPU still draws (AnaBusyMarks.h) as with a 3D side, but there is no AnathemaVirtGPU service to give the marks
// to. This one takes them, and nothing else: ANVGPU_GETPARAM(ANVGPU_PARAM_SURFACE_BUSY) and ANVGPU_SURFACE_TWIN with
// ANVGPU_TWIN_BUSY / IDLE, from the task that has the framebuffer open (the display server) only. VMware's card, whose 3D side
// has a service of its own for programs, publishes one too (hw_svga.cpp).
class AnathemaDisplayMarks : public IOService {
	OSDeclareDefaultStructors(AnathemaDisplayMarks)
public:
	AnaMarksSide side;
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	                       IOUserClient **handler) override;
};
OSDefineMetaClassAndStructors(AnathemaDisplayMarks, IOService)

class AnathemaDisplayMarksUserClient : public IOUserClient {
	OSDeclareDefaultStructors(AnathemaDisplayMarksUserClient)
	AnathemaDisplayMarks *svc;
	task_t task;
	IOLock *lock;                       // a call and the provider's end do not overlap
public:
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
	bool start(IOService *provider) override;
	bool willTerminate(IOService *provider, IOOptionBits options) override;
	IOReturn clientClose() override;
	void free() override;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
	                        OSObject *target, void *reference) override;
};
OSDefineMetaClassAndStructors(AnathemaDisplayMarksUserClient, IOUserClient)

IOReturn AnathemaDisplayMarks::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                             IOUserClient **handler)
{
	if (type != 0) return kIOReturnBadArgument;
	if (isInactive() || !side.isServer(side.card, owningTask)) return kIOReturnNotPrivileged;
	AnathemaDisplayMarksUserClient *c = OSTypeAlloc(AnathemaDisplayMarksUserClient);
	if (!c) return kIOReturnNoMemory;
	if (!c->initWithTask(owningTask, securityID, type, properties) || !c->attach(this)) {
		c->release();
		return kIOReturnError;
	}
	if (!c->start(this)) {
		c->detach(this);
		c->release();
		return kIOReturnError;
	}
	*handler = c;
	return kIOReturnSuccess;
}

bool AnathemaDisplayMarksUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
	task = owningTask;
	if (task) task_reference(task);    // (so no later task has its address)
	lock = IOLockAlloc();
	return lock != nullptr;
}

bool AnathemaDisplayMarksUserClient::start(IOService *provider)
{
	svc = OSDynamicCast(AnathemaDisplayMarks, provider);
	return svc && IOUserClient::start(provider);
}

bool AnathemaDisplayMarksUserClient::willTerminate(IOService *provider, IOOptionBits options)
{
	IOLockLock(lock);
	svc = nullptr;                     // the framebuffer is going, and its card with it
	IOLockUnlock(lock);
	return IOUserClient::willTerminate(provider, options);
}

IOReturn AnathemaDisplayMarksUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                                                        IOExternalMethodDispatch *, OSObject *, void *)
{
	if (selector == ANVGPU_GETPARAM) {
		if (a->scalarInputCount != 1 || a->scalarOutputCount < 1 || a->scalarInput[0] != ANVGPU_PARAM_SURFACE_BUSY)
			return kIOReturnBadArgument;
		a->scalarOutput[0] = 2;
		a->scalarOutputCount = 1;
		return kIOReturnSuccess;
	}
	if (selector != ANVGPU_SURFACE_TWIN) return kIOReturnUnsupported;
	anvgpu_surface_twin t;
	if (!a->structureInput || a->structureInputSize != sizeof t) return kIOReturnBadArgument;
	memcpy(&t, a->structureInput, sizeof t);
	if (!t.surface_id || t.pad || (t.op != ANVGPU_TWIN_BUSY && t.op != ANVGPU_TWIN_IDLE)) return kIOReturnBadArgument;
	IOLockLock(lock);
	const IOReturn rc = !svc ? kIOReturnNotAttached
	                  : !svc->side.isServer(svc->side.card, task) ? kIOReturnNotPrivileged
	                  : svc->side.busy(svc->side.card, t.surface_id, t.address, t.op == ANVGPU_TWIN_BUSY);
	IOLockUnlock(lock);
	if (a->scalarOutputCount) a->scalarOutput[0] = 0;
	return rc;
}

IOReturn AnathemaDisplayMarksUserClient::clientClose()
{
	if (!isInactive()) terminate();
	return kIOReturnSuccess;
}

void AnathemaDisplayMarksUserClient::free()
{
	if (lock) IOLockFree(lock);
	if (task) task_deallocate(task);
	IOUserClient::free();
}

IOService *anaMarksPublish(IOService *fb, const AnaMarksSide &side)
{
	AnathemaDisplayMarks *s = OSTypeAlloc(AnathemaDisplayMarks);
	if (!s) return nullptr;
	s->side = side;
	if (!s->init() || !s->attach(fb)) { s->release(); return nullptr; }
	if (!s->start(fb)) { s->detach(fb); s->release(); return nullptr; }
	s->registerService();
	return s;
}

void vgMarksPublish(IOService *fb, VGPU *g)
{
	if (!g || g->virgl || g->marks) return;       // (with a 3D side AnathemaVirtGPU takes them)
	g->marks = anaMarksPublish(fb, {g, [](void *c, const void *t) { return vgIsServer((VGPU *)c, (task_t)t); },
	                                [](void *c, uint32_t sid, uint64_t seq, bool start) { return vgBusy((VGPU *)c, sid, seq, start); }});
}

void vgMarksUnpublish(VGPU *g)
{
	IOService *s = g ? g->marks : nullptr;
	if (!s) return;
	g->marks = nullptr;
	s->terminate(kIOServiceSynchronous);
	s->release();
}

// sleeps on the device's completion event until done() holds, the deadline passes, the client closes or the thread
// is aborted. Under g->lock. Polls the queue as well (a lost interrupt costs 2 ms, not a hang).
template <typename F> static IOReturn waitUntil(VGPU *g, uint64_t timeoutNs, volatile bool *closing, F done)
{
	uint64_t end = ~0ull;
	if (timeoutNs != ~0ull) {
		uint64_t abs;
		nanoseconds_to_absolutetime(timeoutNs, &abs);
		end = mach_absolute_time() + abs;
		if (end < abs) end = ~0ull;
	}
	for (;;) {
		vgReap(g);
		if (done()) return kIOReturnSuccess;
		if (*closing) return kIOReturnAborted;
		uint64_t now = mach_absolute_time();
		if (now >= end) return kIOReturnTimeout;
		uint64_t step;
		clock_interval_to_deadline(g->irqMode == VGPU_IRQ_POLL ? 200 : 2000, kMicrosecondScale, &step);
		if (step > end) step = end;
		if (IOLockSleepDeadline(g->lock, &g->event, step, THREAD_ABORTSAFE) == THREAD_INTERRUPTED)
			return kIOReturnAborted;
	}
}

// ---- the user client ----------------------------------------------------------------------------------------------

struct ResEntry {
	VRes *res;
	uint32_t blobMem, blobFlags, gen;
	uint64_t size;                   // what the client asked for
	uint64_t span;                   // page rounded
	IOMemoryDescriptor *guest;       // GUEST / HOST3D_GUEST: the guest pages (ours, or the caller's: fromUser)
	bool fromUser;                   // ANVGPU_BLOB_FROM_MEMORY: pages of the caller's task, wired for the blob
	IOMemoryDescriptor *hostMd;      // mapped host blob: the host-visible pages
	IOMemoryMap *map;                // the mapping in the client's task
	uint64_t shmOff;                 // where in the host-visible region (valid when hostMd)
	uint64_t rangeLen;               // host blob: the range of the region it holds (span, or a kept range reused whole)
	VKept *inherited;                // host blob on a kept range of this connection's: what that range still waits for
	int refsBase;                    // host blob: its object's references before any task mapped it (0: unknown)
	int refsAtMap;                   // host blob: its object's references with the client's one mapping (0: unknown)
	bool kept;                       // host blob: a mapping of it may have outlived its release: never reuse the range
};

class AnathemaVirtGPUUserClient : public IOUserClient {
	OSDeclareDefaultStructors(AnathemaVirtGPUUserClient)
	task_t task;
	AnathemaVirtGPU *svc;
	VGPU *g;
	IOLock *lock;                    // the tables below
	VCtx *ctx;
	uint32_t numRings;
	ResEntry **res;                  // handle - 1
	uint32_t resCap;
	VSync **syncs;                   // handle - 1
	uint32_t syncCap;
	uint32_t openedBy;               // the user who did
	VGuestAccount *account;          // its program's guest memory (under g->lock)
	uint64_t hostBytes;              // host blobs of this connection: bytes and count (MAX_HOST_TOTAL, MAX_HOST_BLOBS)
	uint32_t hostCount;
	uint64_t connId;                 // this connection's id (VGPU::nextConn)
	uint32_t active;                 // calls in progress
	VCloseGate gate;
	bool mayShow;                    // WindowServer or root: may take a display output (direct scanout)
	int32_t scanOutput;              // the output showing one of this connection's blobs (-1: none)
	uint32_t scanHandle;             // which blob

	ResEntry *resGet(uint32_t h) { return h && h <= resCap ? res[h - 1] : nullptr; }
	VSync *syncGet(uint32_t h) { return h && h <= syncCap ? syncs[h - 1] : nullptr; }
	template <typename T> bool grow(T **&arr, uint32_t &cap, uint32_t max);
	void releaseMap(ResEntry *e);
	void destroyRes(ResEntry *e);
	void scanoutRelease();
	IOReturn scanout(const anvgpu_scanout *s);
	void teardown();
	void closeAll();                 // (teardown's work, once)
	bool willTerminate(IOService *provider, IOOptionBits options) override;
	bool ctxAlive() { return ctx && ctx->gen == g->generation && !ctx->lost; }

	IOReturn getParam(uint64_t p, uint64_t *v);
	IOReturn getCaps(uint32_t id, uint32_t ver, void *out, uint32_t *size);
	IOReturn contextInit(const anvgpu_ctx_param *p, uint32_t n);
	IOReturn createBlob(const anvgpu_create_blob *a, anvgpu_create_blob_out *out, uint64_t userAt = 0);
	IOReturn blobFromMemory(const anvgpu_blob_from_memory *m, anvgpu_create_blob_out *out);
	void hostUncount(uint64_t span)
	{
		IOLockLock(lock);
		hostCount--;
		hostBytes -= span;
		IOLockUnlock(lock);
	}
	IOReturn mapRes(uint32_t h, uint64_t *addr, uint64_t *size);
	IOReturn unmapRes(uint32_t h);
	IOReturn execbuffer(const anvgpu_execbuffer *e, uint64_t *fence);
	IOReturn waitRes(uint32_t h, uint32_t flags);
	IOReturn resInfo(uint32_t h, uint64_t *out);
	IOReturn resDestroy(uint32_t h);
	IOReturn syncCreate(uint64_t initial, uint64_t *h);
	IOReturn syncDestroy(uint32_t h);
	IOReturn syncSignal(const anvgpu_sync_point *p, uint32_t n);
	IOReturn syncQuery(const uint32_t *h, uint64_t *v, uint32_t n);
	IOReturn syncReset(const uint32_t *h, uint32_t n);
	IOReturn syncWait(const anvgpu_sync_wait *w, const anvgpu_sync_point *p, uint64_t *first);
	IOReturn syncExport(uint32_t h, uint64_t token[2]);
	IOReturn syncImport(uint64_t lo, uint64_t hi, uint64_t *out);
	uint32_t exports;                // syncs this connection exported
	uint32_t badImports;             // imports of unknown tokens (MAX_BAD_IMPORTS, then no more imports)
	IOReturn dispatch(uint32_t selector, IOExternalMethodArguments *a);
	IOReturn metalCPU(bool *turnedOff);

public:
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
	bool start(IOService *provider) override;
	IOReturn clientClose() override;
	void free() override;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
	                        OSObject *target, void *reference) override;
};
OSDefineMetaClassAndStructors(AnathemaVirtGPUUserClient, IOUserClient)

IOReturn AnathemaVirtGPU::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                        IOUserClient **handler)
{
	if (type != 0) return kIOReturnBadArgument;
	// Whoever opens this sends command streams that the host's renderer (virglrenderer) parses: the guest-to-host
	// boundary. Only root, WindowServer's user (_windowserver, 88) and the console user's tasks may: system daemons
	// running as other users get nothing.
	uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (uid != 0 && uid != 88 && IOUserClient::clientHasPrivilege(owningTask, kIOClientPrivilegeLocalUser) != kIOReturnSuccess) {
		static int said;
		if (said++ < 8) FB_LOG("virtgpu: user client refused to uid %u (not root, WindowServer or the console user)", uid);
		return kIOReturnNotPrivileged;
	}
	AnathemaVirtGPUUserClient *c = OSTypeAlloc(AnathemaVirtGPUUserClient);
	if (!c) return kIOReturnNoMemory;
	if (!c->initWithTask(owningTask, securityID, type, properties) || !c->attach(this)) {
		c->release();
		return kIOReturnError;
	}
	if (!c->start(this)) {
		c->detach(this);
		c->release();
		return kIOReturnError;
	}
	*handler = c;
	return kIOReturnSuccess;
}

bool AnathemaVirtGPUUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
	// IOKit's own lock around the calls (xnu IOUserClient.cpp, defaultLocking) makes IOServiceClose wait for a thread that sleeps
	// in SYNC_WAIT, and every later call wait behind the close. The calls lock what they touch, teardown waits for those still out.
	setProperty("IOUserClientDefaultLocking", false);
	task = owningTask;
	if (task) task_reference(task);    // its map is looked at when host blob mappings go (mappingPrivate)
	// the screen is WindowServer's, not the console user's programs'
	mayShow = anaScreenUid(kauth_cred_getuid(kauth_cred_get()));
	scanOutput = -1;
	openedBy = kauth_cred_getuid(kauth_cred_get());
	lock = IOLockAlloc();
	return lock != nullptr;
}

bool AnathemaVirtGPUUserClient::start(IOService *provider)
{
	svc = OSDynamicCast(AnathemaVirtGPU, provider);
	if (!svc || !svc->g || !IOUserClient::start(provider)) return false;
	g = svc->g;
	connId = (uint64_t)OSIncrementAtomic64(&g->nextConn) + 1;
	IOLockLock(g->lock);
	account = accountGet(g, task, openedBy);
	IOLockUnlock(g->lock);
	return account != nullptr;
}

template <typename T> bool AnathemaVirtGPUUserClient::grow(T **&arr, uint32_t &cap, uint32_t max)
{
	if (cap >= max) return false;
	uint32_t n = cap ? cap * 2 : 64;
	if (n > max) n = max;
	T **a = IONew(T *, n);
	if (!a) return false;
	bzero(a, sizeof(T *) * n);
	if (arr) {
		memcpy(a, arr, sizeof(T *) * cap);
		IODelete(arr, T *, cap);
	}
	arr = a;
	cap = n;
	return true;
}

IOReturn AnathemaVirtGPUUserClient::getParam(uint64_t p, uint64_t *v)
{
	switch (p) {
	case ANVGPU_PARAM_3D_FEATURES: *v = g->virgl; break;
	case ANVGPU_PARAM_CAPSET_QUERY_FIX: *v = 1; break;
	case ANVGPU_PARAM_RESOURCE_BLOB: *v = g->blob; break;
	case ANVGPU_PARAM_HOST_VISIBLE: *v = g->shmLen != 0; break;
	case ANVGPU_PARAM_CROSS_DEVICE: *v = 0; break;
	case ANVGPU_PARAM_CONTEXT_INIT: *v = g->ctxInit; break;
	case ANVGPU_PARAM_SUPPORTED_CAPSET_IDS: {
		uint64_t m = 0;
		for (uint32_t i = 0; i < g->numCapsets; i++)
			if (g->capsets[i].id < 64) m |= 1ull << g->capsets[i].id;
		*v = m;
		break;
	}
	case ANVGPU_PARAM_ABI: *v = ANVGPU_ABI; break;
	case ANVGPU_PARAM_HOSTMEM_SIZE: *v = g->shmLen; break;
	case ANVGPU_PARAM_IRQ_MODE: *v = (uint64_t)g->irqMode; break;
	case ANVGPU_PARAM_FENCES_DONE:
		IOLockLock(g->lock);
		*v = ctx ? ctx->fencesDone : 0;
		IOLockUnlock(g->lock);
		break;
	case ANVGPU_PARAM_INTERRUPTS: *v = g->irqCount; break;
	case ANVGPU_PARAM_QUARANTINED:
		IOLockLock(g->lock);
		*v = g->quarantined;
		IOLockUnlock(g->lock);
		break;
	case ANVGPU_PARAM_STRANDED:
		IOLockLock(g->lock);
		*v = g->strandedChains;
		IOLockUnlock(g->lock);
		break;
	case ANVGPU_PARAM_SCREEN_FLUSHES: *v = g->screenFlushes; break;
	case ANVGPU_PARAM_SCANOUT_FLUSHES: *v = g->scanoutFlushes; break;
	case ANVGPU_PARAM_SCANOUT_SHOWN: *v = g->scanoutShown; break;
	case ANVGPU_PARAM_SYNC_SHARE: *v = 1; break;
	case 0x10b: *v = 0; break;                     // the removed IOSurface binding: not there
	case ANVGPU_PARAM_BLOB_FROM_MEMORY: *v = g->blob; break;
	case ANVGPU_PARAM_SURFACE_TWIN: *v = g->blob; break;
	case ANVGPU_PARAM_SURFACE_BUSY: *v = 2; break;     // 2: marks carry the submission number
	case ANVGPU_PARAM_PIPE_FLIPS:
		// the pipe shows surfaces in place on this boot: the host shows blob scanouts and takes guest-memory ones
		// (or the anapipeflip=1 test override), and has not refused one or left one unanswered
		*v = (g->pipeFlip > 0 || (g->pipeFlip < 0 && g->scanoutShown && g->guestBlobOK)) && !g->guestScanoutOff &&
		     !g->flipsOff;
		break;
	default: return kIOReturnBadArgument;
	}
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::getCaps(uint32_t id, uint32_t ver, void *out, uint32_t *size)
{
	uint32_t i = 0;
	while (i < g->numCapsets && g->capsets[i].id != id) i++;
	if (i == g->numCapsets) return kIOReturnNotFound;
	uint32_t maxSize = g->capsets[i].maxSize;
	if (ver > g->capsets[i].maxVer) return kIOReturnBadArgument;
	if (maxSize + sizeof(Hdr) > RESP_MAX) {
		PROG_LOG("virtgpu: capset %u is %u bytes, more than a response page holds", id, maxSize);
		return kIOReturnNoSpace;
	}
	ReqCapset rq = {};
	rq.h = vgHdr(GET_CAPSET);
	rq.id = id;
	rq.version = ver;
	uint8_t *buf = IONew(uint8_t, RESP_MAX);
	if (!buf) return kIOReturnNoMemory;
	bool ok = vgCommand(g, &rq, sizeof rq, (uint32_t)sizeof(Hdr) + maxSize, OK_CAPSET, "capset", buf);
	if (ok) {
		if (*size > maxSize) *size = maxSize;
		memcpy(out, buf + sizeof(Hdr), *size);
	}
	IODelete(buf, uint8_t, RESP_MAX);
	return ok ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn AnathemaVirtGPUUserClient::contextInit(const anvgpu_ctx_param *p, uint32_t n)
{
	if (!g->virgl) return kIOReturnUnsupported;
	uint32_t capset = 0, rings = 0;
	for (uint32_t i = 0; i < n; i++) {
		switch (p[i].param) {
		case ANVGPU_CTX_CAPSET_ID: {
			uint32_t k = 0;
			while (k < g->numCapsets && g->capsets[k].id != p[i].value) k++;
			if (k == g->numCapsets || !g->ctxInit) return kIOReturnBadArgument;
			capset = (uint32_t)p[i].value;
			break;
		}
		case ANVGPU_CTX_NUM_RINGS:
			if (p[i].value > ANVGPU_MAX_RINGS) return kIOReturnBadArgument;
			rings = (uint32_t)p[i].value;
			break;
		case ANVGPU_CTX_POLL_RINGS_MASK:
			break;                   // no events: waits are on sync objects
		default:
			return kIOReturnBadArgument;
		}
	}
	IOLockLock(lock);
	if (ctx) { IOLockUnlock(lock); return kIOReturnExclusiveAccess; }
	VCtx *c = IONew(VCtx, 1);
	if (!c) { IOLockUnlock(lock); return kIOReturnNoMemory; }
	bzero(c, sizeof *c);
	c->refs = 1;
	c->id = (uint32_t)OSIncrementAtomic(&g->nextCtx) + 1;
	c->gen = g->generation;
	c->g = g;
	ReqCtxCreate rq = {};
	rq.h = vgHdr(CTX_CREATE, c->id);
	rq.contextInit = capset & 0xff;
	snprintf(rq.name, sizeof rq.name, "anvgpu-%u", c->id);
	rq.nlen = (uint32_t)strlen(rq.name);
	vgAwake3D(g, 1);
	if (!vgCommand(g, &rq, sizeof rq, sizeof(Hdr), OK_NODATA, "context create")) {
		vgAwake3D(g, -1);
		IODelete(c, VCtx, 1);
		IOLockUnlock(lock);
		return kIOReturnIOError;
	}
	IOLockLock(g->lock);
	c->account = account;
	account->refs++;
	IOLockUnlock(g->lock);
	ctx = c;
	numRings = rings;
	IOLockUnlock(lock);
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::createBlob(const anvgpu_create_blob *a, anvgpu_create_blob_out *out,
                                              uint64_t userAt)
{
	if (!g->blob) return kIOReturnUnsupported;
	bool guest = a->blob_mem == ANVGPU_BLOB_MEM_GUEST || a->blob_mem == ANVGPU_BLOB_MEM_HOST3D_GUEST;
	bool host = a->blob_mem == ANVGPU_BLOB_MEM_HOST3D || a->blob_mem == ANVGPU_BLOB_MEM_HOST3D_GUEST;
	if (!guest && !host) return kIOReturnBadArgument;
	if (a->blob_flags & ~7u) return kIOReturnBadArgument;
	if (!a->size || a->size > MAX_BLOB) return kIOReturnBadArgument;
	if (a->blob_mem == ANVGPU_BLOB_MEM_GUEST && a->blob_id) return kIOReturnBadArgument;
	if (a->cmd_size > ANVGPU_EXEC_MAX_CMD || (a->cmd_size & 3)) return kIOReturnBadArgument;
	if ((host || a->cmd_size) && !ctxAlive()) return kIOReturnNotReady;
	uint64_t span = round_page(a->size);
	if (guest && span > MAX_GUEST_BLOB) return kIOReturnNoResources;
	if (host) {
		IOLockLock(lock);
		bool room = hostCount < MAX_HOST_BLOBS && hostBytes + span <= MAX_HOST_TOTAL;
		if (room) { hostCount++; hostBytes += span; }
		IOLockUnlock(lock);
		if (!room) return kIOReturnNoResources;
	}

	IOReturn rc = kIOReturnSuccess;
	// the command stream that makes the host object (Venus: vkAllocateMemory), queued before the blob
	if (a->cmd_size) {
		IOBufferMemoryDescriptor *cmd = cmdFromUser(task, a->cmd, a->cmd_size, &rc);
		if (!cmd) { if (host) hostUncount(span); return rc; }
		ReqSubmit s = {};
		s.h = vgHdr(SUBMIT_3D, ctx->id);
		s.size = a->cmd_size;
		bool ok = vgCommand(g, &s, sizeof s, sizeof(Hdr), OK_NODATA, "submit (blob)", nullptr, cmd, a->cmd_size);
		cmd->complete();
		cmd->release();
		if (!ok) { if (host) hostUncount(span); return kIOReturnIOError; }
	}

	ResEntry *e = IONew(ResEntry, 1);
	VRes *vr = IONew(VRes, 1);
	if (!e || !vr) {
		if (e) IODelete(e, ResEntry, 1);
		if (vr) IODelete(vr, VRes, 1);
		if (host) hostUncount(span);
		return kIOReturnNoMemory;
	}
	bzero(e, sizeof *e);
	bzero(vr, sizeof *vr);
	vr->refs = 1;
	vr->id = vgNewResourceId(g);
	e->res = vr;
	e->blobMem = a->blob_mem;
	e->blobFlags = a->blob_flags;
	e->size = a->size;
	e->span = span;

	IOBufferMemoryDescriptor *entries = nullptr;
	uint32_t nr = 0;
	if (guest) {
		// wired guest memory: for the whole device at most a quarter of physical memory (guestRoom has the shares)
		askForHeld(g);
		IOLockLock(g->lock);
		bool room = guestRoom(g->accounts, account, g->guestWired, max_mem / 4, span) &&
		            (!userAt || importRoom(g->accounts, account));
		if (room) { account->bytes += span; g->guestWired += span; if (userAt) account->imports++; }
		IOLockUnlock(g->lock);
		if (!room) { guest = false; rc = kIOReturnNoResources; goto fail; }
		if (userAt) {
			// the caller's own pages, wired read-write: pages it has not mapped cannot be named, and a copy-on-write
			// page is copied before it is wired, so the host sees the pages the task sees, for the blob's whole life
			// (unwired only after the device lets go)
			e->fromUser = true;
			rc = importWire(g, task, userAt, span, &e->guest);
			if (rc != kIOReturnSuccess) goto fail;
		} else {
			IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
			    kIODirectionInOut, span, 0x000FFFFFFFFFF000ULL);
			if (!buf || buf->prepare() != kIOReturnSuccess) { OSSafeReleaseNULL(buf); rc = kIOReturnNoMemory; goto fail; }
			bzero(buf->getBytesNoCopy(), span);
			e->guest = buf;
		}
		// the pages as the device's memory entries, runs merged
		uint32_t runs = 0;
		for (int pass = 0; pass < 2; pass++) {
			MemEntry *m = pass ? (MemEntry *)entries->getBytesNoCopy() : nullptr;
			uint64_t off = 0, rp = 0, rl = 0;
			runs = 0;
			while (off < span) {
				IOByteCount len = 0;
				uint64_t pa = e->guest->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
				if (!pa || !len) break;
				if (len > span - off) len = (IOByteCount)(span - off);
				// memory only, never a device's addresses
				for (uint64_t p = trunc_page(pa); !pass && e->fromUser && p < pa + len; p += PAGE_SIZE)
					if (!anaIsRam(p)) { rc = kIOReturnNotPermitted; goto fail; }
				if (rl && rp + rl == pa && rl + len < 0x80000000ull) rl += len;
				else {
					if (rl) { if (m) m[runs] = {rp, (uint32_t)rl, 0}; runs++; }
					rp = pa; rl = len;
				}
				off += len;
			}
			// every page of the blob must be in the list the host gets, or its size and its pages disagree
			if (off < span) { rc = kIOReturnNoMemory; goto fail; }
			if (rl) { if (m) m[runs] = {rp, (uint32_t)rl, 0}; runs++; }
			if (!pass) {
				entries = devBuffer((uint64_t)runs * sizeof(MemEntry));
				if (!entries || entries->prepare() != kIOReturnSuccess) { OSSafeReleaseNULL(entries); rc = kIOReturnNoMemory; goto fail; }
			}
		}
		nr = runs;
	}
	{
		ReqBlob b = {};
		b.h = vgHdr(RES_CREATE_BLOB, host && ctx ? ctx->id : 0);
		b.id = vr->id;
		b.blobMem = a->blob_mem;
		b.blobFlags = a->blob_flags;
		b.nr = nr;
		b.blobId = a->blob_id;
		b.size = a->size;
		uint32_t answer = 0;
		e->gen = g->generation;
		bool ok = vgCommand(g, &b, sizeof b, sizeof(Hdr), OK_NODATA, "create blob", nullptr, entries,
		                    (uint64_t)nr * sizeof(MemEntry), &answer);
		// the device was set up again meanwhile: it may have made the blob before (then it is gone) or after
		if (e->gen != g->generation) { ok = false; answer = 0; }
		if (entries) { entries->complete(); OSSafeReleaseNULL(entries); }
		if (!ok) {
			rc = kIOReturnIOError;
			if (e->guest && !answer) {
				// no answer: the device may still make the blob, and reach its pages
				holdPages(g, e->guest, span, vr->id, account, e->fromUser);
				e->guest = nullptr;
				guest = false;
			}
			goto fail;
		}
	}
	if (ctxAlive()) {
		ReqCtxRes at = {};
		at.h = vgHdr(CTX_ATTACH, ctx->id);
		at.id = vr->id;
		vgCommand(g, &at, sizeof at, sizeof(Hdr), OK_NODATA, "attach resource");
	}
	IOLockLock(lock);
	{
		uint32_t h = 0;
		for (uint32_t i = 0; i < resCap && !h; i++)
			if (!res[i]) h = i + 1;
		if (!h && grow(res, resCap, MAX_RES)) {
			for (uint32_t i = 0; i < resCap && !h; i++)
				if (!res[i]) h = i + 1;
		}
		if (h) {
			res[h - 1] = e;
			out->handle = h;
			out->res_id = vr->id;
		}
		IOLockUnlock(lock);
		if (h) return kIOReturnSuccess;
		rc = kIOReturnNoResources;
		destroyRes(e);               // made on the host: taken down again
		return rc;
	}
fail:
	if (entries) { entries->complete(); entries->release(); }
	if (e->guest) {
		e->guest->complete();
		OSSafeReleaseNULL(e->guest);
	}
	if (guest) {
		IOLockLock(g->lock);
		guestUncount(g, account, span, userAt != 0);
		IOLockUnlock(g->lock);
	}
	if (host) hostUncount(span);
	IOLockLock(g->lock);
	resUnref(vr);
	IOLockUnlock(g->lock);
	IODelete(e, ResEntry, 1);
	return rc;
}

// The client's mapping goes. A host blob's mapping is checked first (mappingPrivate): if it may have been kept, the
// blob's range of the host-visible region is never handed out again.
void AnathemaVirtGPUUserClient::releaseMap(ResEntry *e)
{
	if (!e->map) return;
	if (e->hostMd && !e->kept) {
		const char *why = "";
		if (!mappingPrivate(task, e->map, e->hostMd, e->refsAtMap, &why)) {
			e->kept = true;
			PROG_LOG("virtgpu: resource %u: its mapping may be kept by the task (%s): %llu KiB of the host-visible region "
			       "at 0x%llx are held back", e->res->id, why, e->rangeLen >> 10, e->shmOff);
		}
	}
	OSSafeReleaseNULL(e->map);
}

// the host side of a blob goes away after the client's view of it: user mapping, host-visible mapping, the context's
// attachment, the resource; guest pages are freed only once the device has let go of them
void AnathemaVirtGPUUserClient::destroyRes(ResEntry *e)
{
	bool live = e->gen == g->generation;
	if (live) pipeForget(g, e->res->id);                   // off the display first: nothing may show it after this
	releaseMap(e);
	if (e->hostMd) {
		hostMapRemove(g, e->hostMd);
		// the host's mapping goes first (an older generation's is gone with the device's reset); the range is free
		// again unless a task may still have it mapped
		bool unmapped = !live;
		if (live) {
			ReqResource u = {};
			u.h = vgHdr(RES_UNMAP_BLOB, ctx ? ctx->id : 0);
			u.id = e->res->id;
			unmapped = vgCommand(g, &u, sizeof u, sizeof(Hdr), OK_NODATA, "unmap blob");
		}
		const VRangeNext next = rangeNext(!unmapped, e->kept || e->inherited);
		if (next == RANGE_LOST) {
			keepRange(g, e->hostMd, e->shmOff, e->rangeLen, 0, 0, e->inherited);
			e->hostMd = nullptr;
			e->inherited = nullptr;
		} else if (next == RANGE_WAITS) {
			// its object (or an older one on the range) may still be mapped somewhere: the range waits (keepRange
			// takes the descriptor and the older ones)
			keepRange(g, e->hostMd, e->shmOff, e->rangeLen, e->refsAtMap > 0 ? e->refsAtMap : 0,
			          gate.closing ? 0 : connId, e->inherited);
			e->hostMd = nullptr;
			e->inherited = nullptr;
		} else {
			IOLockLock(g->lock);
			holeFree(g, e->shmOff, e->rangeLen);
			IOLockUnlock(g->lock);
			OSSafeReleaseNULL(e->hostMd);
		}
	}
	if (e->inherited) {
		// mapped on a kept range but never got as far as a descriptor: the range keeps waiting as it was
		IOLockLock(g->lock);
		e->inherited->next = g->kept;
		g->kept = e->inherited;
		g->quarantined += e->inherited->len;
		IOLockUnlock(g->lock);
		e->inherited = nullptr;
	}
	if (live) {
		ReqResource r = {};
		if (ctxAlive()) {
			r.h = vgHdr(CTX_DETACH, ctx->id);
			r.id = e->res->id;
			vgCommand(g, &r, sizeof r, sizeof(Hdr), OK_NODATA, "detach resource");
		}
		if (!hostLetGo(g, e->res->id) && e->guest) {
			// the device may still use the pages: they are kept rather than reused under it
			holdPages(g, e->guest, e->span, e->res->id, account, e->fromUser);
			e->guest = nullptr;
		}
	}
	if (e->guest) {
		e->guest->complete();
		OSSafeReleaseNULL(e->guest);
		IOLockLock(g->lock);
		guestUncount(g, account, e->span, e->fromUser);
		IOLockUnlock(g->lock);
	}
	if (e->blobMem == ANVGPU_BLOB_MEM_HOST3D || e->blobMem == ANVGPU_BLOB_MEM_HOST3D_GUEST) hostUncount(e->span);
	IOLockLock(g->lock);
	resUnref(e->res);
	IOLockUnlock(g->lock);
	IODelete(e, ResEntry, 1);
}

// ANVGPU_BLOB_FROM_MEMORY: a GUEST blob over pages the caller already has (an IOSurface it has mapped, a buffer),
// so the host can use them in place (scan them out, import them into Vulkan). Security: only the caller's own memory
// that it can write itself and that no file or driver stands behind (shared/user_memory.h says why), and only RAM. The
// host gets exactly those pages, which it can reach as guest memory anyway. Wired read-write, so a copy-on-write page
// is resolved first and the host never sees a page the task no longer has; unwired only after the device answers
// RESOURCE_UNREF (or the device is reset). That is as good as the host's word: a host that lets Venus import guest blobs
// (no released QEMU does) must answer only once no Vulkan memory over the pages is left. Caps: 64 MiB a blob, a program's
// share of wired memory and of blobs (guest_account.h), no page twice in a blob.
IOReturn AnathemaVirtGPUUserClient::blobFromMemory(const anvgpu_blob_from_memory *m, anvgpu_create_blob_out *out)
{
	if (!g->blob) return kIOReturnUnsupported;
	if (m->flags || m->pad || !m->size || (m->address & PAGE_MASK) || (m->size & PAGE_MASK)) return kIOReturnBadArgument;
	if (m->size > MAX_GUEST_BLOB) return kIOReturnNoResources;
	if (m->address + m->size < m->address) return kIOReturnBadArgument;
	if (!m->address) return kIOReturnBadArgument;
	anvgpu_create_blob a = {ANVGPU_BLOB_MEM_GUEST, 0, m->size, 0, 0, 0, 0};
	return createBlob(&a, out, m->address);
}

IOReturn AnathemaVirtGPUUserClient::mapRes(uint32_t h, uint64_t *addr, uint64_t *size)
{
	IOLockLock(lock);
	ResEntry *e = resGet(h);
	IOReturn rc = kIOReturnSuccess;
	if (!e) rc = kIOReturnBadArgument;
	else if (!(e->blobFlags & ANVGPU_BLOB_FLAG_MAPPABLE)) rc = kIOReturnNotWritable;
	else if (e->gen != g->generation) rc = kIOReturnNotResponding;
	if (rc || e->map) {
		if (!rc) { *addr = e->map->getAddress(); *size = e->span; }
		IOLockUnlock(lock);
		return rc;
	}
	// (the table lock is held through the device commands: a concurrent destroy of this handle waits for it)
	if (e->blobMem == ANVGPU_BLOB_MEM_GUEST) {
		e->map = e->guest->createMappingInTask(task, 0, kIOMapAnywhere);
	} else {
		if (!e->hostMd) {
			if (!g->shmLen || !ctxAlive()) { IOLockUnlock(lock); return kIOReturnUnsupported; }
			// a range this connection got held back first (a resized swapchain's), then the free list
			uint64_t rangeLen = e->span, off = ~0ull;
			VKept *reuse = takeKept(g, connId, e->span);
			if (reuse) {
				off = reuse->off;
				rangeLen = reuse->len;
			} else {
				reclaimKept(g);
				IOLockLock(g->lock);
				uint64_t left = 0;
				for (uint32_t i = 0; i < g->holeCount; i++) left += g->holes[i].len;
				if (regionRoom(account, left, g->shmLen, e->span)) off = holeAlloc(g, e->span);
				IOLockUnlock(g->lock);
			}
			if (off == ~0ull) { IOLockUnlock(lock); return kIOReturnNoResources; }
			ReqMapBlob m = {};
			m.h = vgHdr(RES_MAP_BLOB, ctx->id);
			m.id = e->res->id;
			m.offset = off;
			RespMapInfo mi = {};
			uint32_t type = 0;
			if (!vgCommand(g, &m, sizeof m, sizeof mi, OK_MAP_INFO, "map blob", &mi, nullptr, 0, &type)) {
				const VRangeNext next = rangeNext(!type, reuse != nullptr);
				if (next == RANGE_LOST) {
					keepRange(g, nullptr, off, rangeLen, 0, 0, reuse);
				} else if (next == RANGE_WAITS) {
					// back on the list as it was
					IOLockLock(g->lock);
					reuse->next = g->kept;
					g->kept = reuse;
					g->quarantined += reuse->len;
					IOLockUnlock(g->lock);
				} else {
					IOLockLock(g->lock);
					holeFree(g, off, rangeLen);
					IOLockUnlock(g->lock);
				}
				IOLockUnlock(lock);
				return kIOReturnIOError;
			}
			e->inherited = reuse;
			e->hostMd = IOMemoryDescriptor::withPhysicalAddress(g->shmPhys + off, e->span, kIODirectionInOut);
			e->shmOff = off;
			e->rangeLen = rangeLen;
			if (e->hostMd && !hostMapAdd(g, e->hostMd)) OSSafeReleaseNULL(e->hostMd);
			if (e->hostMd) blobAtAdd(g, off, e->span, e->res->id);
			if (!e->hostMd) { IOLockUnlock(lock); return kIOReturnNoMemory; }      // unmapped on destroy
			uint32_t cache = mi.mapInfo & MAP_CACHE_MASK;
			e->hostMd->setTag(cache);
			e->refsBase = refsNow(e->hostMd);
		}
		uint32_t cache = (uint32_t)e->hostMd->getTag();
		IOOptionBits opt = kIOMapAnywhere | (cache == MAP_CACHE_WC ? kIOMapWriteCombineCache :
		                                     cache == MAP_CACHE_UNCACHED ? kIOMapInhibitCache : kIOMapCopybackCache);
		e->map = e->hostMd->createMappingInTask(task, 0, opt);
		if (e->map && cache == MAP_CACHE_CACHED) {
			uint32_t all = (uint32_t)(e->span >> PAGE_SHIFT);
			cachedmap::Result c = mapCached(task, e->map->getAddress(), g->shmPhys + e->shmOff, all);
			static uint32_t told;
			if (told < 8 && (c.why || !told)) {
				told++;
				FB_LOG("virtgpu: resource %u: %u of %u pages of cached host memory mapped cached%s%s (entry 0x%llx)", e->res->id,
				       c.pages, all, c.why ? ", the rest stays slow: " : "", c.why ?: "", (unsigned long long)c.entry);
			}
		}
		// What the mapping should add is one reference. Counted from the base, not just measured now: a blob mapped
		// again after a mapping of it was kept (unmap, map) would otherwise count the kept reference as its own, and
		// its range could come back while that is still mapped; and another thread's short-lived reference (msync
		// on where the mapping lands) could make a measurement read high. The lower of the two: reading low only
		// ever holds a range back.
		if (e->map) {
			int now = refsNow(e->hostMd);
			e->refsAtMap = e->refsBase > 0 && now > 0 ? (now < e->refsBase + 1 ? now : e->refsBase + 1) : 0;
			if (e->refsAtMap && now != e->refsBase + 1)
				PROG_LOG("virtgpu: resource %u: %d references after mapping, %d expected", e->res->id, now,
				       e->refsBase + 1);
		}
	}
	if (!e->map) rc = kIOReturnVMError;
	else { *addr = e->map->getAddress(); *size = e->span; }
	IOLockUnlock(lock);
	return rc;
}

IOReturn AnathemaVirtGPUUserClient::unmapRes(uint32_t h)
{
	IOLockLock(lock);
	ResEntry *e = resGet(h);
	if (e) releaseMap(e);
	IOLockUnlock(lock);
	return e ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn AnathemaVirtGPUUserClient::execbuffer(const anvgpu_execbuffer *x, uint64_t *fenceOut)
{
	if (x->flags & ~(uint32_t)ANVGPU_EXEC_RING_IDX) return kIOReturnBadArgument;
	if (x->cmd_size > ANVGPU_EXEC_MAX_CMD || (x->cmd_size & 3)) return kIOReturnBadArgument;
	if (x->num_bos > ANVGPU_EXEC_MAX_BOS || x->num_out_syncs > ANVGPU_EXEC_MAX_SYNCS) return kIOReturnBadArgument;
	uint32_t ring = (x->flags & ANVGPU_EXEC_RING_IDX) ? x->ring_idx : 0;
	IOReturn rc = kIOReturnSuccess;
	uint32_t *bos = nullptr;
	anvgpu_sync_point *pts = nullptr;
	IOBufferMemoryDescriptor *cmd = nullptr;
	VFence *f = nullptr;
	uint8_t inlineCmd[REQ_INLINE];
	bool small = x->cmd_size <= REQ_INLINE - sizeof(ReqSubmit);

	// room on the queue first (and without the table lock: what frees room may be another thread's submission)
	auto room = [&] {
		return ctx->pending < FENCE_MAX_PER_CTX &&
		       fenceRoom(g->accounts, account, g->fenceChains, fenceLimit(g->qsize, g->indirect));
	};
	IOLockLock(g->lock);
	rc = ctx ? waitUntil(g, 5000000000ull, &gate.closing, room) : kIOReturnNotReady;
	IOLockUnlock(g->lock);
	if (rc == kIOReturnTimeout) {
		PROG_LOG("virtgpu: context %u: no room for a fence (%u of its own, %u in all, %u stranded)", ctx->id, ctx->pending,
		       g->fenceChains, g->strandedChains);
		return kIOReturnNoResources;
	}
	if (rc) return rc;
	if (small) rc = vgFromUser(task, x->cmd, inlineCmd, x->cmd_size);
	else cmd = cmdFromUser(task, x->cmd, x->cmd_size, &rc);
	if (rc) return rc;
	if (x->num_bos) {
		bos = IONew(uint32_t, x->num_bos);
		if (!bos) { rc = kIOReturnNoMemory; goto out; }
		if ((rc = vgFromUser(task, x->bos, bos, (uint64_t)x->num_bos * 4))) goto out;
	}
	if (x->num_out_syncs) {
		pts = IONew(anvgpu_sync_point, x->num_out_syncs);
		if (!pts) { rc = kIOReturnNoMemory; goto out; }
		if ((rc = vgFromUser(task, x->out_syncs, pts, (uint64_t)x->num_out_syncs * sizeof *pts))) goto out;
	}
	f = IONew(VFence, 1);
	if (!f) { rc = kIOReturnNoMemory; goto out; }
	bzero(f, sizeof *f);
	if (x->num_out_syncs) {
		f->sig = IONew(VSync *, x->num_out_syncs);
		f->val = IONew(uint64_t, x->num_out_syncs);
		if (!f->sig || !f->val) { rc = kIOReturnNoMemory; goto out; }
		bzero(f->sig, sizeof(VSync *) * x->num_out_syncs);
	}
	if (x->num_bos) {
		f->busy = IONew(VRes *, x->num_bos);
		if (!f->busy) { rc = kIOReturnNoMemory; goto out; }
		bzero(f->busy, sizeof(VRes *) * x->num_bos);
	}

	// the handles, checked and taken under the table lock; the fence is made and queued under the device lock
	IOLockLock(lock);
	if (!ctxAlive()) rc = ctx ? kIOReturnNotResponding : kIOReturnNotReady;
	else if (numRings ? ring >= numRings : ring != 0) rc = kIOReturnBadArgument;
	for (uint32_t i = 0; !rc && i < x->num_out_syncs; i++)
		if (!syncGet(pts[i].handle)) rc = kIOReturnBadArgument;
	for (uint32_t i = 0; !rc && i < x->num_bos; i++)
		if (!resGet(bos[i])) rc = kIOReturnBadArgument;
	if (!rc) {
		IOLockLock(g->lock);
		for (uint32_t i = 0; i < x->num_out_syncs; i++) {
			f->sig[i] = syncGet(pts[i].handle);
			f->sig[i]->refs++;
			f->val[i] = pts[i].value;
		}
		f->nsig = x->num_out_syncs;
		for (uint32_t i = 0; i < x->num_bos; i++) {
			f->busy[i] = resGet(bos[i])->res;
			f->busy[i]->refs++;
		}
		f->nbusy = x->num_bos;
		f->ctx = ctx;
		ctx->refs++;
		f->ring = ring;
		IOLockUnlock(lock);
		// still room? Other threads were let through with this one. And the device awake, before the number is given: a
		// fence is queued in the order of the numbers.
		VReq *r = nullptr;
		do {
			vgAwake(g);
			rc = waitUntil(g, 5000000000ull, &gate.closing, room);
			if (!rc && !r && !(r = vgReqGet(g))) break;
		} while (!rc && (g->parked || !room()));
		f->id = ++g->nextFence;
		*fenceOut = f->id;
		ctx->pending++;
		if (r && !rc) {
			ReqSubmit *s = (ReqSubmit *)r->va;
			bzero(s, sizeof *s);
			s->h = vgHdr(SUBMIT_3D, ctx->id);
			s->h.flags = FLAG_FENCE | (numRings ? FLAG_RING_IDX : 0);
			s->h.fence = f->id;
			s->h.ring = (uint8_t)ring;
			s->size = x->cmd_size;
			if (small) memcpy(r->va + sizeof *s, inlineCmd, x->cmd_size);
			r->reqLen = (uint32_t)sizeof *s + (small ? x->cmd_size : 0);
			r->respLen = sizeof(Hdr);
			if (cmd) { r->extra = cmd; r->extraLen = x->cmd_size; cmd = nullptr; }
			r->kind = K_FENCE;
			r->fence = f;
			for (uint32_t i = 0; i < f->nbusy; i++) f->busy[i]->busyFence = f->id;
		}
		if (r && !rc && ctx->gen == g->generation && vgPost(g, r)) {
			account->fences++;
		} else {
			// not queued. No room: as if it had never been tried, the program may try again. No request page or the
			// device went away: finished as failed, so its syncs still go up.
			if (rc) {
				f->ring = 64;
				for (uint32_t i = 0; i < f->nsig; i++) f->val[i] = 0;
			}
			fenceDone(g, f, 0, false);
			if (r) vgReqPut(g, r);       // (forgets r->fence)
			if (!rc) rc = kIOReturnNotResponding;
		}
		f = nullptr;                 // the request has it now, or it is gone
		IOLockUnlock(g->lock);
	} else {
		IOLockUnlock(lock);
	}
out:
	if (f) {
		if (f->sig) IODelete(f->sig, VSync *, x->num_out_syncs);
		if (f->val) IODelete(f->val, uint64_t, x->num_out_syncs);
		if (f->busy) IODelete(f->busy, VRes *, x->num_bos);
		IODelete(f, VFence, 1);
	}
	if (cmd) { cmd->complete(); cmd->release(); }
	if (bos) IODelete(bos, uint32_t, x->num_bos);
	if (pts) IODelete(pts, anvgpu_sync_point, x->num_out_syncs);
	return rc;
}

IOReturn AnathemaVirtGPUUserClient::waitRes(uint32_t h, uint32_t flags)
{
	IOLockLock(lock);
	ResEntry *e = resGet(h);
	VRes *r = e ? e->res : nullptr;
	if (r) {
		IOLockLock(g->lock);
		r->refs++;
		IOLockUnlock(g->lock);
	}
	IOLockUnlock(lock);
	if (!r) return kIOReturnBadArgument;
	IOLockLock(g->lock);
	IOReturn rc;
	if (flags & ANVGPU_WAIT_NOWAIT) {
		vgReap(g);
		rc = r->busyFence ? kIOReturnBusy : kIOReturnSuccess;
	} else {
		rc = waitUntil(g, 15000000000ull, &gate.closing, [&] { return r->busyFence == 0; });
		if (rc == kIOReturnTimeout) rc = kIOReturnBusy;
	}
	resUnref(r);
	IOLockUnlock(g->lock);
	return rc;
}

IOReturn AnathemaVirtGPUUserClient::resInfo(uint32_t h, uint64_t *out)
{
	IOLockLock(lock);
	ResEntry *e = resGet(h);
	if (e) {
		out[0] = e->res->id;
		out[1] = e->size;
		out[2] = e->blobMem;
		out[3] = e->blobFlags;
	}
	IOLockUnlock(lock);
	return e ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn AnathemaVirtGPUUserClient::resDestroy(uint32_t h)
{
	IOLockLock(lock);
	ResEntry *e = resGet(h);
	if (e && scanOutput >= 0 && scanHandle == h) scanoutRelease();      // the output goes back first
	if (e) res[h - 1] = nullptr;
	IOLockUnlock(lock);
	if (!e) return kIOReturnBadArgument;
	destroyRes(e);
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::syncCreate(uint64_t initial, uint64_t *out)
{
	VSync *s = IONew(VSync, 1);
	if (!s) return kIOReturnNoMemory;
	bzero(s, sizeof *s);
	s->refs = 1;
	s->value = initial;
	IOLockLock(lock);
	uint32_t h = 0;
	for (uint32_t i = 0; i < syncCap && !h; i++)
		if (!syncs[i]) h = i + 1;
	if (!h && grow(syncs, syncCap, MAX_SYNCS)) {
		for (uint32_t i = 0; i < syncCap && !h; i++)
			if (!syncs[i]) h = i + 1;
	}
	if (h) syncs[h - 1] = s;
	IOLockUnlock(lock);
	if (!h) {
		IODelete(s, VSync, 1);
		return kIOReturnNoResources;
	}
	*out = h;
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::syncDestroy(uint32_t h)
{
	IOLockLock(lock);
	VSync *s = syncGet(h);
	if (s) {
		syncs[h - 1] = nullptr;
		IOLockLock(g->lock);
		syncUnref(s);
		IOLockUnlock(g->lock);
	}
	IOLockUnlock(lock);
	return s ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn AnathemaVirtGPUUserClient::syncSignal(const anvgpu_sync_point *p, uint32_t n)
{
	IOLockLock(lock);
	for (uint32_t i = 0; i < n; i++)
		if (!syncGet(p[i].handle)) { IOLockUnlock(lock); return kIOReturnBadArgument; }
	IOLockLock(g->lock);
	for (uint32_t i = 0; i < n; i++) {
		VSync *s = syncGet(p[i].handle);
		if (s->value < p[i].value) s->value = p[i].value;
	}
	IOLockWakeup(g->lock, &g->event, false);
	IOLockUnlock(g->lock);
	IOLockUnlock(lock);
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::syncQuery(const uint32_t *h, uint64_t *v, uint32_t n)
{
	IOLockLock(lock);
	for (uint32_t i = 0; i < n; i++)
		if (!syncGet(h[i])) { IOLockUnlock(lock); return kIOReturnBadArgument; }
	IOLockLock(g->lock);
	vgReap(g);
	for (uint32_t i = 0; i < n; i++) v[i] = syncGet(h[i])->value;
	IOLockUnlock(g->lock);
	IOLockUnlock(lock);
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::syncReset(const uint32_t *h, uint32_t n)
{
	IOLockLock(lock);
	for (uint32_t i = 0; i < n; i++)
		if (!syncGet(h[i])) { IOLockUnlock(lock); return kIOReturnBadArgument; }
	IOLockLock(g->lock);
	// a sync another connection may wait on never goes back
	for (uint32_t i = 0; i < n; i++)
		if (syncGet(h[i])->exported) { IOLockUnlock(g->lock); IOLockUnlock(lock); return kIOReturnNotPermitted; }
	for (uint32_t i = 0; i < n; i++) syncGet(h[i])->value = 0;
	IOLockUnlock(g->lock);
	IOLockUnlock(lock);
	return kIOReturnSuccess;
}

// The token of a sync: made (128 random bits) on its first export and kept; the same for every export after.
IOReturn AnathemaVirtGPUUserClient::syncExport(uint32_t h, uint64_t token[2])
{
	IOLockLock(lock);
	VSync *s = syncGet(h);
	if (!s) { IOLockUnlock(lock); return kIOReturnBadArgument; }
	IOLockLock(g->lock);
	IOReturn rc = kIOReturnSuccess;
	if (!s->exported) {
		if (!g->shares) {
			g->shares = IONew(VGPU::SyncShare, MAX_SHARES);
			g->shareCount = 0;
		}
		if (!g->shares) rc = kIOReturnNoMemory;
		else if (g->shareCount >= MAX_SHARES || exports >= MAX_EXPORTS_PER_CONNECTION) rc = kIOReturnNoResources;
		else {
			bool taken = true;
			uint32_t at = 0;
			for (int tries = 0; taken && tries < 8; tries++) {
				read_random(&s->tokLo, sizeof s->tokLo);
				read_random(&s->tokHi, sizeof s->tokHi);
				at = shareFind(g, s->tokLo, s->tokHi, &taken);
			}
			if (taken) rc = kIOReturnNoResources;
			else {
				memmove(&g->shares[at + 1], &g->shares[at], (g->shareCount - at) * sizeof g->shares[0]);
				g->shares[at] = {s->tokLo, s->tokHi, s};
				g->shareCount++;
				s->exported = true;
				s->g = g;
				exports++;
			}
		}
	}
	if (!rc) {
		token[0] = s->tokLo;
		token[1] = s->tokHi;
	}
	IOLockUnlock(g->lock);
	IOLockUnlock(lock);
	return rc;
}

// a handle in this connection for an exported sync, from its token (any task, any user: the token is the right)
IOReturn AnathemaVirtGPUUserClient::syncImport(uint64_t lo, uint64_t hi, uint64_t *out)
{
	IOLockLock(lock);
	if (badImports >= MAX_BAD_IMPORTS) {
		IOLockUnlock(lock);
		return kIOReturnNotPermitted;
	}
	uint32_t h = 0;
	for (uint32_t i = 0; i < syncCap && !h; i++)
		if (!syncs[i]) h = i + 1;
	if (!h && grow(syncs, syncCap, MAX_SYNCS)) {
		for (uint32_t i = 0; i < syncCap && !h; i++)
			if (!syncs[i]) h = i + 1;
	}
	if (!h) { IOLockUnlock(lock); return kIOReturnNoResources; }
	IOLockLock(g->lock);
	bool found = false;
	uint32_t at = g->shares ? shareFind(g, lo, hi, &found) : 0;
	VSync *s = found ? g->shares[at].s : nullptr;
	if (s) {
		s->refs++;
		syncs[h - 1] = s;
	}
	IOLockUnlock(g->lock);
	if (!s && ++badImports == MAX_BAD_IMPORTS)
		FB_LOG("virtgpu: %u imports of unknown sync tokens on one connection: it imports no more", badImports);
	IOLockUnlock(lock);
	if (!s) {
		IOSleep(1);                  // scanning for tokens is slow as well as hopeless
		return kIOReturnNotFound;
	}
	*out = h;
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::syncWait(const anvgpu_sync_wait *w, const anvgpu_sync_point *p, uint64_t *first)
{
	uint32_t n = w->count;
	if (!n) return kIOReturnSuccess;
	VSync **s = IONew(VSync *, n);
	if (!s) return kIOReturnNoMemory;
	IOReturn rc = kIOReturnSuccess;
	IOLockLock(lock);
	for (uint32_t i = 0; i < n && !rc; i++)
		if (!syncGet(p[i].handle)) rc = kIOReturnBadArgument;
	if (!rc) {
		IOLockLock(g->lock);
		for (uint32_t i = 0; i < n; i++) {
			s[i] = syncGet(p[i].handle);
			s[i]->refs++;
		}
		IOLockUnlock(g->lock);
	}
	IOLockUnlock(lock);
	if (rc) { IODelete(s, VSync *, n); return rc; }
	bool all = w->flags & ANVGPU_SYNC_WAIT_ALL;
	IOLockLock(g->lock);
	rc = waitUntil(g, w->timeout_ns, &gate.closing, [&] {
		for (uint32_t i = 0; i < n; i++) {
			bool ok = s[i]->value >= p[i].value;
			if (ok && !all) { *first = i; return true; }
			if (!ok && all) return false;
		}
		*first = 0;
		return all;
	});
	for (uint32_t i = 0; i < n; i++) syncUnref(s[i]);
	IOLockUnlock(g->lock);
	IODelete(s, VSync *, n);
	return rc;
}

// direct scanout: the output this connection holds goes back to the desktop's framebuffer. Under the table lock.
void AnathemaVirtGPUUserClient::scanoutRelease()
{
	if (scanOutput < 0) return;
	ResEntry *e = resGet(scanHandle);
	if (e && e->gen == g->generation) vgScanoutRelease(g, (uint32_t)scanOutput, e->res->id);
	IOLockLock(g->lock);
	if (g->scanoutOwner[scanOutput] == this) g->scanoutOwner[scanOutput] = nullptr;
	IOLockUnlock(g->lock);
	scanOutput = -1;
	scanHandle = 0;
}

IOReturn AnathemaVirtGPUUserClient::scanout(const anvgpu_scanout *s)
{
	IOLockLock(lock);
	IOReturn rc = kIOReturnSuccess;
	if (!s->handle) {
		if (scanOutput >= 0 && (uint32_t)scanOutput == s->output) scanoutRelease();
		IOLockUnlock(lock);
		return kIOReturnSuccess;
	}
	ResEntry *e = resGet(s->handle);
	uint64_t row = (uint64_t)s->width * 4;
	if (!mayShow) rc = kIOReturnNotPrivileged;
	else if (!e || s->output >= 16 || s->output >= g->scanouts) rc = kIOReturnBadArgument;
	else if (s->format != ANVGPU_FORMAT_B8G8R8A8 && s->format != ANVGPU_FORMAT_B8G8R8X8) rc = kIOReturnBadArgument;
	else if (!s->width || !s->height || s->width > 16384 || s->height > 16384 || s->stride < row || (s->stride & 3) ||
	         s->offset > e->size || (uint64_t)s->stride * (s->height - 1) + row > e->size - s->offset)
		rc = kIOReturnBadArgument;
	else if (e->gen != g->generation) rc = kIOReturnNotResponding;
	if (!rc) {
		IOLockLock(g->lock);
		void *owner = g->scanoutOwner[s->output];
		if (owner && owner != this) rc = kIOReturnExclusiveAccess;
		else g->scanoutOwner[s->output] = this;
		IOLockUnlock(g->lock);
	}
	if (!rc && scanOutput >= 0 && (uint32_t)scanOutput != s->output) scanoutRelease();      // one output at a time
	if (!rc) {
		VScanout v = {e->res->id, s->width, s->height, s->format, s->stride, (uint32_t)s->offset};
		if (s->offset > 0xffffffffull) rc = kIOReturnBadArgument;
		else rc = vgScanoutShow(g, s->output, v);
		if (!rc) {
			scanOutput = (int32_t)s->output;
			scanHandle = s->handle;
		} else {
			IOLockLock(g->lock);
			if (g->scanoutOwner[s->output] == this && scanOutput != (int32_t)s->output) g->scanoutOwner[s->output] = nullptr;
			IOLockUnlock(g->lock);
		}
	}
	IOLockUnlock(lock);
	return rc;
}

// ANVGPU_METAL_CPU: for Metal layers from before AnathemaGA had a switch of its own (AnathemaAccel/metal_switch.h). The Metal layer's gate (tools/m27/metal/runtime/gate.m) found that Venus forwards the host's CPU
// (lavapipe), which nothing here can see. AnathemaGA offers Metal and display pipes by default on this 3D side
// (AnathemaAccel/metal_policy.h); a WindowServer that is then turned away by the gate, with pipes present, never draws
// (seen: 14 restarts, black screen). So they go off for the rest of the boot: the PCI device is marked (AnathemaGA and
// AnathemaFB read the mark), and the accelerator loses the plugin's name and the pipe capabilities and refuses new
// display-pipe clients, so the next WindowServer (and every app) finds no Metal device and no pipes and composites
// in software, as with anametal=0. The WindowServer that asked opened its pipes before it could ask (CoreDisplay
// opens them before it makes a Metal device), so the gate restarts it once.
// *turnedOff says whether this call did it: WindowServer restarts once on it (gate.m), never again.
IOReturn AnathemaVirtGPUUserClient::metalCPU(bool *turnedOff)
{
	*turnedOff = false;
	uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (uid != 0 && uid != 88) return kIOReturnNotPrivileged;
	IOService *pci = getProvider();                                     // AnathemaVirtGPU
	pci = pci ? pci->getProvider() : nullptr;                          // AnathemaFB
	pci = pci ? pci->getProvider() : nullptr;                          // the PCI device
	if (!pci) return kIOReturnNotAttached;
	if (pci->getProperty("AnathemaMetalOff")) return kIOReturnSuccess;
	pci->setProperty("AnathemaMetalOff", true);
	pci->setProperty("AnathemaMetal", false);
	*turnedOff = true;
	int n = 0;
	if (OSIterator *it = pci->getChildIterator(gIOServicePlane)) {
		while (IORegistryEntry *e = OSDynamicCast(IORegistryEntry, it->getNextObject())) {
			if (!e->getProperty("MetalPluginName")) continue;
			e->removeProperty("MetalPluginName");
			e->removeProperty("MetalPluginClassName");
			e->removeProperty("IOAccelDisplayPipeCapabilities");
			n++;
		}
		it->release();
	}
	FB_LOG("virtgpu: the Metal layer has no hardware Vulkan device (uid %u says): Metal and display pipes off, %d accelerator(s)", uid, n);
	return kIOReturnSuccess;
}

IOReturn AnathemaVirtGPUUserClient::dispatch(uint32_t sel, IOExternalMethodArguments *a)
{
	const uint64_t *in = a->scalarInput;
	uint64_t *out = a->scalarOutput;
	uint32_t nin = a->scalarInputCount, nout = a->scalarOutputCount;
	const void *sin = a->structureInput;
	uint32_t sinLen = a->structureInputSize;
	if (a->structureInputDescriptor) return kIOReturnBadArgument;      // every input fits in 4 KiB
	switch (sel) {
	case ANVGPU_GETPARAM:
		if (nin != 1 || nout != 1) return kIOReturnBadArgument;
		return getParam(in[0], &out[0]);
	case ANVGPU_GET_CAPS: {
		if (nin != 2 || a->structureOutputDescriptor || !a->structureOutput) return kIOReturnBadArgument;
		uint32_t size = a->structureOutputSize;
		if (in[0] > 0xffffffffull || in[1] > 0xffffffffull) return kIOReturnBadArgument;
		IOReturn rc = getCaps((uint32_t)in[0], (uint32_t)in[1], a->structureOutput, &size);
		a->structureOutputSize = size;
		return rc;
	}
	case ANVGPU_CONTEXT_INIT:
		if (!sinLen || sinLen % sizeof(anvgpu_ctx_param) || sinLen > 8 * sizeof(anvgpu_ctx_param)) return kIOReturnBadArgument;
		return contextInit((const anvgpu_ctx_param *)sin, sinLen / sizeof(anvgpu_ctx_param));
	case ANVGPU_CREATE_BLOB:
		if (sinLen != sizeof(anvgpu_create_blob) || a->structureOutputSize < sizeof(anvgpu_create_blob_out) ||
		    !a->structureOutput)
			return kIOReturnBadArgument;
		a->structureOutputSize = sizeof(anvgpu_create_blob_out);
		return createBlob((const anvgpu_create_blob *)sin, (anvgpu_create_blob_out *)a->structureOutput);
	case ANVGPU_SURFACE_TWIN:
		if (sinLen != sizeof(anvgpu_surface_twin) || nout != 1) return kIOReturnBadArgument;
		return vgTwin(g, task, (const anvgpu_surface_twin *)sin, &out[0]);
	case ANVGPU_BLOB_FROM_MEMORY:
		if (sinLen != sizeof(anvgpu_blob_from_memory) || a->structureOutputSize < sizeof(anvgpu_create_blob_out) ||
		    !a->structureOutput)
			return kIOReturnBadArgument;
		a->structureOutputSize = sizeof(anvgpu_create_blob_out);
		return blobFromMemory((const anvgpu_blob_from_memory *)sin, (anvgpu_create_blob_out *)a->structureOutput);
	case ANVGPU_METAL_CPU: {
		if (nin || nout > 1) return kIOReturnBadArgument;
		bool now = false;
		IOReturn r = metalCPU(&now);
		if (nout) out[0] = now;
		return r;
	}
	case ANVGPU_MAP:
		if (nin != 1 || nout != 2 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return mapRes((uint32_t)in[0], &out[0], &out[1]);
	case ANVGPU_UNMAP:
		if (nin != 1 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return unmapRes((uint32_t)in[0]);
	case ANVGPU_EXECBUFFER:
		if (sinLen != sizeof(anvgpu_execbuffer) || nout != 1) return kIOReturnBadArgument;
		return execbuffer((const anvgpu_execbuffer *)sin, &out[0]);
	case ANVGPU_WAIT:
		if (nin != 2 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return waitRes((uint32_t)in[0], (uint32_t)in[1]);
	case ANVGPU_RESOURCE_INFO:
		if (nin != 1 || nout != 4 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return resInfo((uint32_t)in[0], out);
	case ANVGPU_RESOURCE_DESTROY:
		if (nin != 1 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return resDestroy((uint32_t)in[0]);
	case ANVGPU_SYNC_CREATE:
		if (nin != 1 || nout != 1) return kIOReturnBadArgument;
		return syncCreate(in[0], &out[0]);
	case ANVGPU_SYNC_DESTROY:
		if (nin != 1 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return syncDestroy((uint32_t)in[0]);
	case ANVGPU_SYNC_SIGNAL:
		if (!sinLen || sinLen % sizeof(anvgpu_sync_point)) return kIOReturnBadArgument;
		return syncSignal((const anvgpu_sync_point *)sin, sinLen / sizeof(anvgpu_sync_point));
	case ANVGPU_SYNC_QUERY:
		if (!sinLen || sinLen % 4 || !a->structureOutput || a->structureOutputSize != sinLen * 2) return kIOReturnBadArgument;
		return syncQuery((const uint32_t *)sin, (uint64_t *)a->structureOutput, sinLen / 4);
	case ANVGPU_SYNC_RESET:
		if (!sinLen || sinLen % 4) return kIOReturnBadArgument;
		return syncReset((const uint32_t *)sin, sinLen / 4);
	case ANVGPU_SYNC_WAIT: {
		if (sinLen < sizeof(anvgpu_sync_wait) || nout != 1) return kIOReturnBadArgument;
		const anvgpu_sync_wait *w = (const anvgpu_sync_wait *)sin;
		if (w->count > ANVGPU_EXEC_MAX_SYNCS || sinLen != sizeof *w + w->count * sizeof(anvgpu_sync_point))
			return kIOReturnBadArgument;
		out[0] = 0;
		return syncWait(w, (const anvgpu_sync_point *)(w + 1), &out[0]);
	}
	case ANVGPU_SCANOUT:
		if (sinLen != sizeof(anvgpu_scanout)) return kIOReturnBadArgument;
		return scanout((const anvgpu_scanout *)sin);
	case ANVGPU_SYNC_EXPORT:
		if (nin != 1 || nout != 2 || in[0] > 0xffffffffull) return kIOReturnBadArgument;
		return syncExport((uint32_t)in[0], out);
	case ANVGPU_SYNC_IMPORT:
		if (nin != 2 || nout != 1) return kIOReturnBadArgument;
		return syncImport(in[0], in[1], &out[0]);
	default:
		return kIOReturnBadArgument;
	}
}

IOReturn AnathemaVirtGPUUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                                   IOExternalMethodDispatch *, OSObject *, void *)
{
	if (selector >= ANVGPU_SELECTOR_COUNT || !g) return kIOReturnBadArgument;
	IOLockLock(lock);
	if (gate.closing) { IOLockUnlock(lock); return kIOReturnNotAttached; }
	active++;
	IOLockUnlock(lock);
	IOReturn rc = dispatch(selector, args);
	IOLockLock(lock);
	if (!--active && gate.closing) IOLockWakeup(lock, &active, false);
	IOLockUnlock(lock);
	return rc;
}

// The connection's objects, in the order the host wants them gone: resources (user mappings, host mappings,
// attachments), syncs, then the context once its fences are back.
void AnathemaVirtGPUUserClient::teardown()
{
	IOLockLock(lock);
	closeOnce(&gate, [&] { IOLockSleep(lock, &gate.closed, THREAD_UNINT); }, [&] { closeAll(); },
	          [&] { IOLockWakeup(lock, &gate.closed, false); });
	IOLockUnlock(lock);
}

// (with the table lock, let go of while the device is asked)
void AnathemaVirtGPUUserClient::closeAll()
{
	IOLockLock(g->lock);
	IOLockWakeup(g->lock, &g->event, false);           // waiters see closing and leave
	IOLockUnlock(g->lock);
	while (active) IOLockSleep(lock, &active, THREAD_UNINT);
	scanoutRelease();
	IOLockUnlock(lock);
	for (uint32_t i = 0; i < resCap; i++) {
		if (!res[i]) continue;
		ResEntry *e = res[i];
		res[i] = nullptr;
		destroyRes(e);
	}
	disownKept(g, connId);
	reclaimKept(g);
	askForHeld(g);
	IOLockLock(g->lock);
	for (uint32_t i = 0; i < syncCap; i++) {
		if (syncs[i]) syncUnref(syncs[i]);
		syncs[i] = nullptr;
	}
	if (ctx) {
		volatile bool never = false;
		IOReturn rc = waitUntil(g, 5000000000ull, &never, [&] { return ctx->pending == 0; });
		if (rc) {
			// the device may never return them (a context the host dropped, a hung GPU): counted, never reused
			ctx->destroyed = true;
			g->strandedChains += ctx->pending;
			PROG_LOG("virtgpu: context %u: %u fences still out at close, %u chains stranded in all", ctx->id,
			       ctx->pending, g->strandedChains);
		}
	}
	VCtx *c = ctx;
	ctx = nullptr;
	IOLockUnlock(g->lock);
	if (c) {
		if (c->gen == g->generation) {
			ReqResource d = {};
			d.h = vgHdr(CTX_DESTROY, c->id);
			vgCommand(g, &d, sizeof(Hdr), sizeof(Hdr), OK_NODATA, "context destroy");
		}
		vgAwake3D(g, -1);
		IOLockLock(g->lock);
		ctxUnref(c);
		IOLockUnlock(g->lock);
	}
	IOLockLock(g->lock);
	accountPut(g, account);
	IOLockUnlock(g->lock);
	account = nullptr;
	IOLockLock(lock);
}

// The framebuffer is going (its device was unplugged), and its VGPU with it: the program can keep its connection for as long as it
// likes, but nothing of it reaches the device from here on.
bool AnathemaVirtGPUUserClient::willTerminate(IOService *provider, IOOptionBits options)
{
	if (g) teardown();
	g = nullptr;
	return IOUserClient::willTerminate(provider, options);
}

IOReturn AnathemaVirtGPUUserClient::clientClose()
{
	if (g) teardown();
	if (!isInactive()) terminate();
	return kIOReturnSuccess;
}

void AnathemaVirtGPUUserClient::free()
{
	if (g && !gate.closing) teardown();
	if (res) IODelete(res, ResEntry *, resCap);
	if (syncs) IODelete(syncs, VSync *, syncCap);
	if (lock) IOLockFree(lock);
	if (task) task_deallocate(task);
	IOUserClient::free();
}
