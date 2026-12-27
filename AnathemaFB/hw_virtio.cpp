// virtio-gpu backend (QEMU -device virtio-vga or virtio-gpu-pci, 1af4:1050; their -gl variants for 3D), one
// framebuffer per output. It exists so a VM gets what the firmware framebuffer cannot give: mode changes, more than one
// display, and later display-change events (the guest follows the host window size). The 3D side (contexts, blobs,
// fences, the user client Mesa's Venus driver talks to) is in virtgpu3d.cpp and shares the device and its queue.
// Written from the OASIS VIRTIO 1.2 specification: 4.1 (PCI transport), 2.7 (split virtqueues), 5.7 (GPU device).
// No GPL code.
//
// Two levels of state. VGPU (virtio_gpu.h) is the device: register windows, the control queue, the request pool, the
// lock; the framebuffer on output 0 sets it up and every framebuffer shares it (reference counted). VHead is one
// output (scanout): its framebuffer memory (guest RAM, one physically contiguous block that IOFramebuffer hands out as
// the aperture), the host resource on it, and a lock held through a mode change.
//
// With blob resources (VIRTIO_GPU_F_RESOURCE_BLOB; QEMU: virtio-vga,blob=true, guest RAM in a memfd backend and
// /dev/udmabuf on the host) the host scans out of guest memory directly: one blob per output over its framebuffer,
// a mode change is one SET_SCANOUT_BLOB with the row length, and a refresh is a flush with no copy. Without them (or
// when the host cannot scan a guest blob out, as QEMU's virgl device), each mode is a 2D resource backed by the same
// memory, and every refresh copies the frame to the host first.
//
// The host only sees what is flushed. WindowServer writes straight into the aperture (no display-pipe transaction
// runs), so AnathemaFB refreshes on a timer: each output keeps a shadow of what the host was last shown, compares
// the framebuffer with it in bands of rows, and flushes only the rows that changed (nothing at all when idle). The
// display pipe (AnathemaGA) also calls "AnathemaFBFlush" after a frame it copies in.
//
// The queue. Every request is one page from a pool (the request at its start, the response after REQ_INLINE) plus,
// for long requests (3D command streams, memory entries), more device-readable memory chained after it. Chains take
// descriptors from a free list; a request waits for descriptors when the queue is full. Completions are reaped from
// the used ring by whoever looks first: the interrupt's action (when the 3D side has set one up), or a waiter, which
// sleeps on a short deadline as well, so a lost interrupt costs time, never a hang. Flushes and 2D transfers are
// queued without waiting; setup and mode changes wait for their own command. Nothing spins a vCPU on a refresh.
#include "virtio_gpu.h"
#include "probe_policy.h"
#include "virtio_park.h"
#include "../shared/pci_back.h"
#include "../shared/edid_modes.h"
#include <pexpert/pexpert.h>
// The SDK's IOPMAssertionTypes.h is empty but for its licence, and RootDomain.h needs these names. The widths are those in
// the kernel's own symbols (createPMAssertion(y, j, ...), setPMAssertionLevel(y, j)); on is 255 as in the public IOPMLib.h
typedef uint64_t IOPMDriverAssertionType, IOPMDriverAssertionID;
typedef uint32_t IOPMDriverAssertionLevel;
enum : uint32_t { kIOPMDriverAssertionLevelOff = 0, kIOPMDriverAssertionLevelOn = 255 };
enum : uint64_t { kIOPMUndefinedDriverAssertionID = 0 };
#include <IOKit/pwr_mgt/RootDomain.h>

bool anvgpu3dOn(bool offered)
{
	uint32_t v = 0;
	bool hasArg = PE_parse_boot_argn("anvgpu3d", &v, sizeof(v));
	FB3DWay way = fb3DWay(hasArg, v, offered);
	switch (way) {
	case kFB3DDefault: FB_LOG("virtio: 3D on by default (the device offers VIRGL; anvgpu3d=0 turns it off)"); break;
	case kFB3DArg: FB_LOG("virtio: 3D on (anvgpu3d=%u)", v); break;
	case kFB3DOff: FB_LOG("virtio: 3D off by anvgpu3d=0: display only"); break;
	case kFB3DNone: FB_LOG("virtio: the device offers no VIRGL: display only"); break;
	}
	return fb3DOn(way);
}
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <kern/thread_call.h>

using namespace vgpu;

namespace {
enum { CAP_COMMON = 1, CAP_NOTIFY = 2, CAP_ISR = 3, CAP_DEVICE = 4, CAP_SHM = 8 };
// virtio_pci_common_cfg
enum {
	C_DFSEL = 0x00, C_DF = 0x04, C_GFSEL = 0x08, C_GF = 0x0c, C_MSIX = 0x10, C_NUMQ = 0x12, C_STATUS = 0x14,
	C_QSEL = 0x16, C_QSIZE = 0x18, C_QMSIX = 0x1a, C_QEN = 0x1c, C_QNOFF = 0x1e, C_QDESC = 0x20, C_QDRV = 0x28,
	C_QDEV = 0x30,
};
enum { ST_ACK = 1, ST_DRIVER = 2, ST_DRIVER_OK = 4, ST_FEATURES_OK = 8 };
enum { FMT_B8G8R8A8 = 1, FMT_B8G8R8X8 = 2 };     // IOFramebuffer's 32-bit pixels (little-endian ARGB, xRGB)
enum { QMAX = 256 };
enum { D_NEXT = 1, D_WRITE = 2, D_INDIRECT = 4 };
enum { F_INDIRECT_DESC = 28 };
enum { BAND = 16 };            // rows compared (and flushed) together
enum { MAX_HEADS = 16 };
enum { POOL_MAX = 512 };       // request pages (2 MiB): the queue holds at most QMAX chains anyway

struct Desc { uint64_t addr; uint32_t len; uint16_t flags, next; } __attribute__((packed));
struct RespDisplayInfo { Hdr h; VGPU::DisplayOne pm[16]; } __attribute__((packed));
struct ReqCreate2D { Hdr h; uint32_t id, format, width, height; } __attribute__((packed));
struct ReqAttach { Hdr h; uint32_t id, nr; uint64_t addr; uint32_t len, pad; } __attribute__((packed));
struct ReqResource { Hdr h; uint32_t id, pad; } __attribute__((packed));
struct ReqScanout { Hdr h; Rect r; uint32_t scanout, id; } __attribute__((packed));
struct ReqXfer { Hdr h; Rect r; uint64_t offset; uint32_t id, pad; } __attribute__((packed));
struct ReqFlush { Hdr h; Rect r; uint32_t id, pad; } __attribute__((packed));
struct ReqEdid { Hdr h; uint32_t scanout, pad; } __attribute__((packed));
struct RespEdid { Hdr h; uint32_t size, pad; uint8_t edid[1024]; } __attribute__((packed));
struct ReqCreateBlob {
	Hdr h; uint32_t id, blobMem, blobFlags, nr; uint64_t blobId, size;
	uint64_t addr; uint32_t len, pad;      // the one memory entry
} __attribute__((packed));
struct ReqScanoutBlob {
	Hdr h; Rect r; uint32_t scanout, id, width, height, format, pad, strides[4], offsets[4];
} __attribute__((packed));
struct ReqCursor { Hdr h; uint32_t scanout, x, y, pad, id, hotX, hotY, pad2; } __attribute__((packed));
enum { CURSOR_DIM = 64, CQ_SLOTS = 16, CQ_REQ = 2048, CQ_RESP = 3072 };   // cursor queue page layout
} // namespace

struct VHead {
	uint32_t sends;                 // times the refresh sent changed rows
	uint32_t index;                  // the scanout
	bool away;                       // no monitor here (monitorAway)
	uint32_t plugSeen;               // the last of the host's display changes this output has looked at (VGPU::plugGen)
	uint32_t rawLen;                 // the EDID as the host gave it, whole: the modes come from it
	uint8_t raw[1024];
	IOBufferMemoryDescriptor *fbmem;
	uint8_t *fbva;
	uint64_t fbpa, fbLen;
	IOLock *modeLock;                // held through a mode change; the refresh skips a frame meanwhile
	uint32_t blobRes;                // blob: the one resource over fbmem
	uint32_t res;                    // the resource on the scanout (blob: blobRes)
	uint32_t resW, resH;             // what a refresh covers: 2D, the resource (row length in pixels); blob, the mode
	uint32_t modeW, modeH, stride;   // the mode on the scanout
	uint8_t *shadow;                 // what the host was last shown (stride * modeH bytes)
	uint64_t shadowLen;
	bool fullNext;                   // the next refresh sends the whole frame (after a mode change)
	uint64_t pipeAt;                 // the display pipe's last frame (mach_absolute_time), for the outside-writer check
	bool pipeCopying;                // the pipe is writing its next frame into the framebuffer (until its flush)
	uint32_t outsideWrites;          // refresh ticks that found the framebuffer changed while the pipe was presenting
	bool shadowStale;                // the pipe sent frames without updating the shadow
	bool pipeShown;                  // what is shown is the display pipe's flip (a blob), not a client's or ours
	uint64_t flipSeqDone;            // the last of the pipe's flips the host has answered (complete, under g->lock)
	uint64_t flipAt;                 // when the pipe's last flip was sent, and how often it was asked after since
	uint32_t flipLooks;              //   (under g->lock; vgPipeDone gives up on both)
	uint32_t pipeRefused[4], pipeRefusedNext;   // blobs the device would not scan out (the pipe copies those)
	uint32_t pipeSample;             // a sample of the pipe's last frame (64 pixels), for the outside-writer check
	VScanout shown;                  // direct scanout: a client's blob on the scanout instead (res 0: none)
	uint64_t shownAt;                // when it was last flushed (mach_absolute_time)
	VScanout taken[16];              // what the device accepted for this output since the last mode change or release
	uint32_t takenNext;
	// hardware cursor (5.7.6.6): a 64x64 ARGB resource the device draws over the scanout. IOFramebuffer hands the
	// image and the moves over while holding a spin lock, so the image only lands in `stage` there; a thread call
	// uploads it (control queue, waited for) and points the cursor at it. Under g->cursorLock: stage..visible.
	uint32_t *stage;                 // the image IOFramebuffer gave last (64x64)
	uint32_t stageHotX, stageHotY;
	bool stagePending;               // stage has not reached the device yet
	uint32_t hotX, hotY;             // of the image the device has
	int32_t curX, curY;              // the image's top left, as IOFramebuffer gives it
	bool visible, shownOnDevice;     // what IOFramebuffer wants; whether the device shows a cursor now
	bool refused;                    // the last image was refused: the plane stays hidden until one is taken
	uint32_t cursorRes;              // the device's resource (0: none yet, or the device was reset)
	IOBufferMemoryDescriptor *cursorMem;
	uint8_t *cursorVa;
	uint64_t cursorPa;
	thread_call_t cursorCall;
	thread_call_t hideCall;          // a hide that waits a moment (see cursorShow)
	uint32_t wakes;                  // tries left for a device that did not come back after a sleep or went away (under g->wakeLock); 1 stays
	uint64_t wokeAt;                 // the last try
	VGPU *g;
};

static uint8_t c8(VGPU *g, int o) { return *(volatile uint8_t *)(g->common + o); }
static uint16_t c16(VGPU *g, int o) { return *(volatile uint16_t *)(g->common + o); }
static uint32_t c32(VGPU *g, int o) { return *(volatile uint32_t *)(g->common + o); }
static void w8(VGPU *g, int o, uint8_t v) { *(volatile uint8_t *)(g->common + o) = v; }
static void w16(VGPU *g, int o, uint16_t v) { *(volatile uint16_t *)(g->common + o) = v; }
static void w32(VGPU *g, int o, uint32_t v) { *(volatile uint32_t *)(g->common + o) = v; }
static void w64(VGPU *g, int o, uint64_t v) { w32(g, o, (uint32_t)v); w32(g, o + 4, (uint32_t)(v >> 32)); }

IOBufferMemoryDescriptor *vgDmaAlloc(uint64_t len, uint8_t **va, uint64_t *pa)
{
	IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous, (vm_size_t)len, 0x000FFFFFFFFFF000ULL);
	if (!m) return nullptr;
	if (m->prepare() != kIOReturnSuccess) { m->release(); return nullptr; }
	*va = (uint8_t *)m->getBytesNoCopy();
	*pa = m->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
	bzero(*va, (size_t)len);
	return m;
}

void vgDmaFree(IOBufferMemoryDescriptor *&m)
{
	if (!m) return;
	m->complete();
	m->release();
	m = nullptr;
}

// need: how many bytes of the window this driver uses; room: what the BAR has from its start
static bool mapCap(VGPU *g, uint8_t bar, uint32_t off, uint32_t need, volatile uint8_t **out, uint64_t *room = nullptr)
{
	if (bar > 5) return false;
	if (!g->bar[bar]) {
		g->bar[bar] = g->pci->mapDeviceMemoryWithRegister((UInt8)(kIOPCIConfigBaseAddress0 + bar * 4), kIOMapInhibitCache);
		if (!g->bar[bar]) return false;
	}
	uint64_t len = g->bar[bar]->getLength();
	if (off > len || need > len - off) return false;
	if (room) *room = len - off;
	*out = (volatile uint8_t *)g->bar[bar]->getVirtualAddress() + off;
	return true;
}

// A BAR's physical range. The PCI family has no range for a 64-bit BAR above 4 GiB (the host-visible region: 4 GiB at
// 0x8_0000_0000 under OVMF, as QEMU's "info pci" shows): the device's "assigned-addresses" has no entry for its
// register (0x20) but one for the register of its upper half (0x24, address 0x8, size 4), and IODeviceMemory has
// nothing of it, so getDeviceMemoryWithRegister has nothing for it. The firmware's assignment stands (the family
// does not move it: "info pci" shows the same address while macOS runs), so then the BAR registers are the truth and
// the capability's own length bounds the use (the BAR is not sized again: that would mean writing to it).
static bool barRange(VGPU *g, uint8_t bar, uint64_t *base, uint64_t *len)
{
	*base = *len = 0;
	if (IODeviceMemory *b = g->pci->getDeviceMemoryWithRegister((UInt8)(kIOPCIConfigBaseAddress0 + bar * 4))) {
		*base = b->getPhysicalAddress();
		*len = b->getLength();
		return true;
	}
	uint32_t lo = g->pci->configRead32((UInt8)(kIOPCIConfigBaseAddress0 + bar * 4));
	if ((lo & 1) || (lo & 6) != 4 || bar >= 5) return false;            // only a 64-bit memory BAR gets here
	uint64_t addr = (lo & ~0xfull) | (uint64_t)g->pci->configRead32((UInt8)(kIOPCIConfigBaseAddress0 + bar * 4 + 4)) << 32;
	if (addr < (1ull << 32) || !(g->pci->configRead16(kIOPCIConfigCommand) & kIOPCICommandMemorySpace)) return false;
	FB_LOG("virtio: BAR %u: 64-bit at 0x%llx, from its registers (the PCI family has no range for it)", bar, addr);
	*base = addr;
	*len = ~0ull;
	return true;
}

// a region the device names is inside its BAR, on whole pages and within what a page table can name (52 bits). Its
// offset and length are 64 bits the host writes: a sum that wraps would be memory before the BAR, and programs map this
static bool regionInside(uint64_t base, uint64_t blen, uint64_t o, uint64_t len)
{
	const uint64_t top = 1ull << 52;
	return len && len <= blen && o <= blen - len && base < top && o < top - base && len <= top - base - o &&
	       !((base + o) & (PAGE_SIZE - 1));
}

// the vendor capabilities (ID 0x09) name the BAR and offset of each register window; walked by hand from the
// capability pointer, in whatever order the device links them. The shared memory one (type 8, 64-bit offset and
// length) is the host-visible region 3D blobs are mapped into; it is never mapped into the kernel.
struct ParkIO {
	VGPU *g;
	uint8_t cfg8(int o) { return g->pci->configRead8((IOByteCount)o); }
	uint16_t cfg16(int o) { return g->pci->configRead16((IOByteCount)o); }
	void setCfg16(int o, uint16_t v) { g->pci->configWrite16((IOByteCount)o, v); }
	void busOn() { g->pci->setMemoryEnable(true); g->pci->setBusMasterEnable(true); }
	uint8_t status() { return c8(g, C_STATUS); }
	void setStatus(uint8_t v) { w8(g, C_STATUS, v); }
	bool queueOn(int q) { w16(g, C_QSEL, (uint16_t)q); return c16(g, C_QEN) == 1; }
	uint64_t queueAt(int q) { w16(g, C_QSEL, (uint16_t)q); return c32(g, C_QDESC) | (uint64_t)c32(g, C_QDESC + 4) << 32; }
	void ms(uint32_t n) { IOSleep(n); }
	void programs(bool go) { vgHoldMaps(g, !go); }           // (under g->lock)
};

static bool findCaps(VGPU *g)
{
	uint8_t p = g->pci->configRead8(0x34) & 0xfc;
	for (int guard = 0; p && guard < 48; guard++) {
		uint8_t id = g->pci->configRead8(p), next = g->pci->configRead8(p + 1);
		if (id == 0x09) {
			uint8_t type = g->pci->configRead8(p + 3), bar = g->pci->configRead8(p + 4);
			uint32_t off = g->pci->configRead32(p + 8);
			if (type == CAP_COMMON && !g->common) { if (mapCap(g, bar, off, 0x38, &g->common)) g->regBar = (uint8_t)(kIOPCIConfigBaseAddress0 + bar * 4); }
			else if (type == CAP_DEVICE && !g->devcfg) mapCap(g, bar, off, 16, &g->devcfg);
			else if (type == CAP_ISR && !g->isr) mapCap(g, bar, off, 1, &g->isr);
			else if (type == CAP_NOTIFY && !g->notify && mapCap(g, bar, off, 2, &g->notify, &g->notifyRoom))
				g->notifyMul = g->pci->configRead32(p + 16);
			else if (type == CAP_SHM && g->pci->configRead8(p + 5) == SHM_HOST_VISIBLE && bar <= 5 && !g->shmLen) {
				uint64_t o = off | ((uint64_t)g->pci->configRead32(p + 16) << 32);
				uint64_t len = g->pci->configRead32(p + 12) | ((uint64_t)g->pci->configRead32(p + 20) << 32);
				uint64_t base = 0, blen = 0;
				if (barRange(g, bar, &base, &blen) && regionInside(base, blen, o, len)) {
					g->shmPhys = base + o;
					g->shmLen = len;
				} else {
					FB_LOG("virtio: host-visible region (BAR %u, 0x%llx bytes at 0x%llx) is not inside its BAR (%s)", bar,
					       len, o, blen ? "too small, or not on whole pages" : "not assigned");
				}
			}
		}
		p = next & 0xfc;
	}
	return g->common && g->notify && g->devcfg;
}

// The device lets go of the queues and of all guest memory once its status reads 0 (4.1.4.3.2). All ones: it is not there.
static bool resetDevice(VGPU *g)
{
	w8(g, C_STATUS, 0);
	for (int i = 0; i < 1000; i++) {
		uint8_t s = c8(g, C_STATUS);
		if (!s) return true;
		if (s == 0xff) return false;
		if (i < 100) IODelay(10);
		else IOSleep(1);
	}
	return false;
}

// before memory the device was given is freed: reset, and no bus mastering even if the reset went unanswered
static void deviceOff(VGPU *g)
{
	if (!g->common) return;
	resetDevice(g);
	g->pci->setBusMasterEnable(false);
}

// ---- the queue -------------------------------------------------------------------------------------------------

static Desc *descs(VGPU *g) { return (Desc *)g->qva; }
static volatile uint16_t *avail(VGPU *g) { return (volatile uint16_t *)(g->qva + g->availOff); }
static volatile uint16_t *usedIdx(VGPU *g) { return (volatile uint16_t *)(g->qva + g->usedOff + 2); }
static volatile uint32_t *usedRing(VGPU *g) { return (volatile uint32_t *)(g->qva + g->usedOff + 4); }

static void resetQueueState(VGPU *g)
{
	bzero(g->qva, (size_t)g->qmem->getLength());
	Desc *d = descs(g);
	for (uint16_t i = 0; i < g->qsize; i++) d[i].next = (uint16_t)(i + 1);
	g->freeHead = 0;
	g->numFree = g->qsize;
	g->availIdx = g->usedIdx = 0;
}

// where the selected queue's doorbell is. The device names it, and a device that is gone names all ones: a write there
// would fault outside the BAR.
static bool doorbell(VGPU *g, uint32_t *off)
{
	uint64_t o = (uint64_t)c16(g, C_QNOFF) * g->notifyMul;
	if (o + 2 > g->notifyRoom) return false;
	*off = (uint32_t)o;
	return true;
}

static bool setupControlQueue(VGPU *g)
{
	w16(g, C_QSEL, 0);
	uint16_t n = c16(g, C_QSIZE);
	if (n < 16) return false;
	uint16_t q = n < QMAX ? n : QMAX;
	while (q & (q - 1)) q &= (uint16_t)(q - 1);     // a power of two (split queues)
	if (g->qmem && q != g->qsize) return false;    // kept over a sleep, sized for the first one
	g->qsize = q;
	w16(g, C_QSIZE, g->qsize);
	g->availOff = 16u * q;
	g->usedOff = (uint32_t)round_page(g->availOff + 6 + 2u * q);
	uint64_t len = round_page(g->usedOff + 6 + 8u * q);
	if (!g->qmem) g->qmem = vgDmaAlloc(len, &g->qva, &g->qpa);      // kept over a system sleep
	if (!g->qmem) return false;
	if (!g->inflight) g->inflight = IONew(VReq *, QMAX);
	if (!g->inflight) return false;
	IOLockLock(g->lock);                                     // (after a wake: threads look for answers meanwhile)
	bzero(g->inflight, sizeof(VReq *) * QMAX);
	resetQueueState(g);
	IOLockUnlock(g->lock);
	w64(g, C_QDESC, g->qpa);
	w64(g, C_QDRV, g->qpa + g->availOff);
	w64(g, C_QDEV, g->qpa + g->usedOff);
	w16(g, C_QMSIX, 0xffff);
	if (!doorbell(g, &g->notifyOff)) return false;
	w16(g, C_QEN, 1);
	return true;
}

// The cursor queue (1): one page holds descriptors, rings and CQ_SLOTS request/response pairs; slot i always uses
// descriptors 2i (request) and 2i+1 (response). No interrupt: answers are reaped when the next request goes in. Not
// having one only costs the hardware cursor.
static bool setupCursorQueue(VGPU *g)
{
	g->cqOK = false;
	w16(g, C_QSEL, 1);
	uint16_t n = c16(g, C_QSIZE);
	if (n < 4) return false;
	uint16_t q = n < 2 * CQ_SLOTS ? n : 2 * CQ_SLOTS;
	while (q & (q - 1)) q &= (uint16_t)(q - 1);
	if (g->cqmem && q != g->cqSize) return false;
	g->cqSize = q;
	g->cqSlots = (uint16_t)(q / 2);
	w16(g, C_QSIZE, q);
	if (!g->cqmem) g->cqmem = vgDmaAlloc(PAGE_SIZE, &g->cqva, &g->cqpa);
	if (!g->cqmem) return false;
	if (!g->cursorLock) g->cursorLock = IOSimpleLockAlloc();
	if (!g->cursorLock) return false;
	bzero(g->cqva, PAGE_SIZE);
	Desc *d = (Desc *)g->cqva;
	for (uint16_t i = 0; i < g->cqSlots; i++) {
		d[2 * i].addr = g->cqpa + CQ_REQ + i * 64u;
		d[2 * i].len = sizeof(ReqCursor);
		d[2 * i].flags = D_NEXT;
		d[2 * i].next = (uint16_t)(2 * i + 1);
		d[2 * i + 1].addr = g->cqpa + CQ_RESP + i * 32u;
		d[2 * i + 1].len = sizeof(Hdr);
		d[2 * i + 1].flags = D_WRITE;
	}
	g->cqAvail = g->cqUsed = g->cqNext = 0;
	g->cqBusy = 0;
	uint32_t availOff = 16u * q, usedOff = (availOff + 6 + 2u * q + 3) & ~3u;
	w64(g, C_QDESC, g->cqpa);
	w64(g, C_QDRV, g->cqpa + availOff);
	w64(g, C_QDEV, g->cqpa + usedOff);
	w16(g, C_QMSIX, 0xffff);
	if (!doorbell(g, &g->cqNotifyOff)) return false;
	w16(g, C_QEN, 1);
	g->cqOK = true;
	return true;
}

// one cursor command, not waited for; false when the queue is full (the device has not caught up) or missing.
// Under g->cursorLock.
static bool cursorPost(VGPU *g, uint32_t type, uint32_t scanout, int32_t x, int32_t y, uint32_t res, uint32_t hotX,
                       uint32_t hotY)
{
	if (!g->cqOK || g->asleep || g->stopped) return false;
	uint16_t q = g->cqSize;
	uint32_t availOff = 16u * q, usedOff = (availOff + 6 + 2u * q + 3) & ~3u;
	volatile uint16_t *a = (volatile uint16_t *)(g->cqva + availOff);
	volatile uint16_t *u = (volatile uint16_t *)(g->cqva + usedOff);
	volatile uint32_t *ur = (volatile uint32_t *)(g->cqva + usedOff + 4);
	while (g->cqUsed != u[1]) {
		__sync_synchronize();
		uint32_t id = ur[2 * (g->cqUsed % q)];
		g->cqUsed++;
		if (id / 2 < g->cqSlots) g->cqBusy &= ~(1u << (id / 2));
	}
	uint16_t slot = (uint16_t)(g->cqNext % g->cqSlots);
	if (g->cqBusy & (1u << slot)) return false;
	g->cqNext++;
	ReqCursor *r = (ReqCursor *)(g->cqva + CQ_REQ + slot * 64u);
	bzero(r, sizeof *r);
	r->h.type = type;
	r->scanout = scanout;
	r->x = (uint32_t)x;
	r->y = (uint32_t)y;
	r->id = res;
	r->hotX = hotX;
	r->hotY = hotY;
	g->cqBusy |= 1u << slot;
	a[2 + g->cqAvail % q] = (uint16_t)(2 * slot);
	__sync_synchronize();
	a[1] = ++g->cqAvail;
	__sync_synchronize();
	*(volatile uint16_t *)(g->notify + g->cqNotifyOff) = 1;
	return true;
}

vgpu::Hdr vgHdr(uint32_t type, uint32_t ctx)
{
	Hdr h = {};
	h.type = type;
	h.ctx = ctx;
	return h;
}

uint32_t vgNewResourceId(VGPU *g) { return (uint32_t)OSIncrementAtomic(&g->nextRes) + 1; }

static void sleepShort(VGPU *g, uint32_t us)
{
	uint64_t dl;
	clock_interval_to_deadline(us, kMicrosecondScale, &dl);
	IOLockSleepDeadline(g->lock, &g->event, dl, THREAD_UNINT);
}

VReq *vgReqGet(VGPU *g)
{
	uint64_t end;
	clock_interval_to_deadline(2000, kMillisecondScale, &end);
	for (;;) {
		if (VReq *r = g->freeReqs) {
			g->freeReqs = r->nextFree;
			r->nextFree = nullptr;
			r->done = false;
			r->respType = 0;
			r->kind = K_SYNC;
			r->extra = nullptr;
			r->extraLen = 0;
			r->fence = nullptr;
			r->flipHead = nullptr;
			r->flipSeq = 0;
			r->reqLen = r->respLen = 0;
			return r;
		}
		if (g->reqCount < POOL_MAX) {
			VReq *r = IONew(VReq, 1);
			if (r) {
				bzero(r, sizeof *r);
				r->mem = vgDmaAlloc(PAGE_SIZE, &r->va, &r->pa);
				if (r->mem) {
					g->reqCount++;
					r->nextFree = g->freeReqs;
					g->freeReqs = r;
					continue;
				}
				IODelete(r, VReq, 1);
			}
		}
		vgReap(g);
		if (g->freeReqs) continue;
		if (g->silent || mach_absolute_time() >= end) {          // no memory, and nothing comes back
			g->silent = true;
			return nullptr;
		}
		sleepShort(g, 1000);
	}
}

void vgReqPut(VGPU *g, VReq *r)
{
	OSSafeReleaseNULL(r->extra);
	r->fence = nullptr;
	r->nextFree = g->freeReqs;
	g->freeReqs = r;
	IOLockWakeup(g->lock, &g->event, false);
}

// the extra memory's physical runs (merged where they touch); count only when d is null
static uint32_t extraRuns(VReq *r, Desc *d, uint16_t *ids)
{
	uint32_t n = 0;
	uint64_t off = 0, runPa = 0, runLen = 0;
	while (off < r->extraLen) {
		IOByteCount len = 0;
		uint64_t pa = r->extra->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
		if (!pa || !len) return ~0u;
		if (len > r->extraLen - off) len = (IOByteCount)(r->extraLen - off);
		if (runLen && runPa + runLen == pa && runLen + len <= 0x80000000ull) {
			runLen += len;
		} else {
			if (runLen) {
				if (d) { d[ids[n]].addr = runPa; d[ids[n]].len = (uint32_t)runLen; }
				n++;
			}
			runPa = pa;
			runLen = len;
		}
		off += len;
	}
	if (runLen) {
		if (d) { d[ids[n]].addr = runPa; d[ids[n]].len = (uint32_t)runLen; }
		n++;
	}
	return n;
}

// The device rests with its state (S3): what there is to send goes out after the wake. Under g->lock, which is let go
// meanwhile; the generation has changed if the state was lost after all.
void vgAwake(VGPU *g)
{
	while (g->parked && !g->stopped) sleepShort(g, 10000);
}

// Nothing is sent: stopped, or asleep. A device that rests with its state, or is about to, is not off: a 3D submission
// refused then would be lost, although the program's context lives on.
static bool vgOff(const VGPU *g) { return g->stopped || (g->asleep && !g->parking && !g->parked); }

// A request and its response take two descriptors; a long one (more device-readable runs after the request) goes in
// an indirect table in its own page where the device offers that, so every request holds at most two descriptors of
// the queue. Waits for free descriptors when the queue is full.
bool vgPost(VGPU *g, VReq *r)
{
	if (vgOff(g)) return false;
	uint32_t runs = r->extra ? extraRuns(r, nullptr, nullptr) : 0;
	uint32_t total = runs + 2;
	// (a 3D submission may stay queued for as long as its work runs: one descriptor, so that fenceLimit counts requests)
	bool ind = g->indirect && (runs || r->kind == K_FENCE);
	if (runs == ~0u || (ind ? total > IND_MAX : total > g->qsize)) {
		FB_LOG("virtio: a request of %llu bytes needs %u descriptors, more than the queue takes", r->extraLen, total);
		return false;
	}
	uint32_t need = ind ? 1 : total;
	uint32_t gen = g->generation;
	vgAwake(g);
	if (gen != g->generation || vgOff(g)) return false;
	// Bounded: a host that answers nothing would otherwise hold whoever draws (WindowServer) here for good. The
	// display and control side waits as long as for an answer (2 s), then not at all until the device answers
	// something again (stuck); a 3D submission, which is lost if it fails, gets a minute.
	uint64_t end;
	clock_interval_to_deadline(r->kind == K_FENCE ? 60000 : 2000, kMillisecondScale, &end);
	while (g->numFree < need) {
		vgReap(g);
		if (g->numFree >= need) break;
		if ((g->stuck && r->kind != K_FENCE) || mach_absolute_time() >= end) {
			if (!g->stuck) FB_LOG("virtio: the queue is full and the host answers nothing");
			g->stuck = true;
			return false;
		}
		sleepShort(g, 1000);
		if (gen != g->generation || vgOff(g)) return false;
		vgAwake(g);
		if (gen != g->generation || vgOff(g)) return false;
	}
	Desc *d = descs(g);
	uint16_t ids[QMAX];
	for (uint32_t i = 0; i < need; i++) {
		ids[i] = g->freeHead;
		g->freeHead = d[g->freeHead].next;
	}
	g->numFree = (uint16_t)(g->numFree - need);
	r->ndesc = (uint16_t)need;
	Desc *chain = d;
	uint16_t tids[IND_MAX];
	uint16_t *cid = ids;
	if (ind) {
		// the chain lives in the request page; the queue's one descriptor points at it
		chain = (Desc *)(r->va + IND_OFF);
		for (uint32_t i = 0; i < total; i++) tids[i] = (uint16_t)i;
		cid = tids;
		d[ids[0]].addr = r->pa + IND_OFF;
		d[ids[0]].len = total * (uint32_t)sizeof(Desc);
		d[ids[0]].flags = D_INDIRECT;
		d[ids[0]].next = 0;
	}
	chain[cid[0]].addr = r->pa;
	chain[cid[0]].len = r->reqLen;
	if (runs) extraRuns(r, chain, cid + 1);
	chain[cid[total - 1]].addr = r->pa + RESP_OFF;
	chain[cid[total - 1]].len = r->respLen;
	for (uint32_t i = 0; i < total; i++) {
		bool last = i == total - 1;
		chain[cid[i]].flags = (uint16_t)(last ? D_WRITE : D_NEXT);
		chain[cid[i]].next = last ? 0 : cid[i + 1];
	}
	g->inflight[ids[0]] = r;
	if (r->kind == K_FENCE) g->fenceChains++;
	// Fences without a ring (display flips, contexts without rings) share the device's one timeline, so they are
	// numbered here, in queue order. The numbers stay below 2^32: older virtio-vga-gl builds carried out a fenced
	// command with a larger one but never answered it (seen black-box).
	Hdr *rh = (Hdr *)r->va;
	if ((rh->flags & (FLAG_FENCE | FLAG_RING_IDX)) == FLAG_FENCE) {
		if (!++g->timelineFence) g->timelineFence = 1;
		rh->fence = g->timelineFence;
		if (r->flipHead && g->testLostFence) rh->fence |= 1ull << 32;
	}
	volatile uint16_t *a = avail(g);
	a[2 + g->availIdx % g->qsize] = ids[0];
	__sync_synchronize();
	a[1] = ++g->availIdx;
	__sync_synchronize();
	*(volatile uint16_t *)(g->notify + g->notifyOff) = 0;
	return true;
}

static void complete(VGPU *g, VReq *r)
{
	if (r->kind == K_FENCE) {
		vg3dComplete(g, r);
		vgReqPut(g, r);
	} else if (r->kind == K_ASYNC) {
		if (r->flipSeq) {
			// a flip's fenced flush answered: the host shows the new buffer and no longer reads the previous one
			VHead *v = r->flipHead;                  // (null: the output is gone, virtioFree)
			if (v && r->flipSeq > v->flipSeqDone) v->flipSeqDone = r->flipSeq;
			vgSurfaceBlobsFlipDone(g, r->flipSeq);
			r->flipHead = nullptr;
			r->flipSeq = 0;
		}
		vgReqPut(g, r);
	} else {
		r->done = true;
	}
}

void vgReap(VGPU *g)
{
	if (!g->qva) return;
	bool any = false;
	Desc *d = descs(g);
	while (g->usedIdx != *usedIdx(g)) {
		__sync_synchronize();
		uint32_t id = usedRing(g)[2 * (g->usedIdx % g->qsize)];
		g->usedIdx++;
		if (id >= g->qsize || !g->inflight[id]) continue;
		VReq *r = g->inflight[id];
		g->inflight[id] = nullptr;
		uint16_t i = (uint16_t)id, n = 1;
		while ((d[i].flags & D_NEXT) && n < g->qsize) { i = d[i].next; n++; }
		d[i].next = g->freeHead;
		g->freeHead = (uint16_t)id;
		g->numFree = (uint16_t)(g->numFree + n);
		r->respType = ((Hdr *)(r->va + RESP_OFF))->type;
		complete(g, r);
		any = true;
	}
	if (any) {
		g->stuck = g->silent = false;
		IOLockWakeup(g->lock, &g->event, false);
	}
}

bool vgWait(VGPU *g, VReq *r, uint32_t ms)
{
	// A mode change waits for several commands in a row, holding the output's lock: only the first one waits the whole
	// time for a host that says nothing, those after it 250 ms until it says something again.
	uint64_t end, brief;
	clock_interval_to_deadline(ms, kMillisecondScale, &end);
	clock_interval_to_deadline(ms < 250 ? ms : 250, kMillisecondScale, &brief);
	while (!r->done) {
		vgReap(g);
		if (r->done) break;
		if (mach_absolute_time() >= (g->silent ? brief : end)) {
			r->kind = K_ASYNC;           // orphaned: reaped and freed whenever the device answers
			g->silent = true;
			return false;
		}
		sleepShort(g, g->irqMode == VGPU_IRQ_POLL ? 50 : 2000);
	}
	return true;
}

// The device forgot everything (reset for S3, or never answered): every chain on the queue is finished here, as if
// it failed. Waiters see respType 0, fences complete (their contexts are marked lost by the 3D side).
static void abandonAll(VGPU *g)
{
	if (!g->inflight) return;
	for (uint32_t i = 0; i < QMAX; i++) {
		VReq *r = g->inflight[i];
		if (!r) continue;
		g->inflight[i] = nullptr;
		r->respType = 0;
		complete(g, r);
	}
	IOLockWakeup(g->lock, &g->event, false);
}

bool vgCommand(VGPU *g, const void *req, uint32_t reqLen, uint32_t respLen, uint32_t want, const char *what,
               void *out, IOBufferMemoryDescriptor *extra, uint64_t extraLen, uint32_t *gotType)
{
	if (reqLen > REQ_INLINE || respLen > RESP_MAX) return false;
	IOLockLock(g->lock);
	bool quiet = g->silent || g->asleep || g->stopped;       // said already
	VReq *r = vgReqGet(g);
	if (!r) {
		IOLockUnlock(g->lock);
		if (gotType) *gotType = ~0u;
		if (!quiet) FB_LOG("virtio: %s not queued: no memory", what);
		return false;
	}
	memcpy(r->va, req, reqLen);
	bzero(r->va + RESP_OFF, respLen);
	r->reqLen = reqLen;
	r->respLen = respLen;
	if (extra) { extra->retain(); r->extra = extra; r->extraLen = extraLen; }
	bool posted = vgPost(g, r), done = posted && vgWait(g, r, 2000);
	uint32_t type = done ? r->respType : 0;
	if (done && type == want && out) memcpy(out, r->va + RESP_OFF, respLen);
	if (done || !posted) vgReqPut(g, r);
	IOLockUnlock(g->lock);
	if (gotType) *gotType = posted ? type : ~0u;
	if (!done || type != want) {
		if (done || !quiet) FB_LOG("virtio: %s %s (response 0x%x)", what, done ? "refused" : posted ? "timed out" : "not queued", type);
		return false;
	}
	return true;
}

// queued and not waited for (flush, transfer). A response is still required by the device; nobody reads it.
static bool submitFlip(VGPU *g, const void *req, uint32_t reqLen, VHead *v, uint64_t seq);
static bool submit(VGPU *g, const void *req, uint32_t reqLen) { return submitFlip(g, req, reqLen, nullptr, 0); }

// queued, not waited for; a flip's flush (v set) is fenced and reports its answer to v (complete)
static bool submitFlip(VGPU *g, const void *req, uint32_t reqLen, VHead *v, uint64_t seq)
{
	if (reqLen > REQ_INLINE) return false;
	IOLockLock(g->lock);
	vgReap(g);
	VReq *r = vgReqGet(g);
	if (!r) { IOLockUnlock(g->lock); return false; }
	memcpy(r->va, req, reqLen);
	r->reqLen = reqLen;
	r->respLen = sizeof(Hdr);
	r->kind = K_ASYNC;
	r->flipHead = v;
	r->flipSeq = seq;
	if (v) ((Hdr *)r->va)->flags |= FLAG_FENCE;             // (numbered by vgPost)
	bool ok = vgPost(g, r);
	if (!ok) vgReqPut(g, r);
	IOLockUnlock(g->lock);
	return ok;                       // (vgPost says it once when the host answers nothing)
}

static bool command(VGPU *g, const void *req, uint32_t reqLen, uint32_t respLen, uint32_t want, const char *what,
                    void *out = nullptr)
{
	return vgCommand(g, req, reqLen, respLen, want, what, out);
}

static bool displayInfo(VGPU *g)
{
	Hdr rq = vgHdr(GET_DISPLAY_INFO);
	RespDisplayInfo *r = IONew(RespDisplayInfo, 1);
	if (!r) return false;
	bool ok = command(g, &rq, sizeof rq, sizeof(RespDisplayInfo), OK_DISPLAY_INFO, "display info", r);
	if (ok) memcpy(g->display, r->pm, sizeof g->display);
	IODelete(r, RespDisplayInfo, 1);
	return ok;
}

// A timing for a size and a rate, where only those two count (the host shows a window). 1920x1080 is the CTA-861 one.
static void syntheticTiming(FBMode &m, uint32_t w, uint32_t h, uint32_t milliHz = 60000)
{
	m = FBMode{};
	m.srcW = m.hActive = (uint16_t)w;
	m.srcH = m.vActive = (uint16_t)h;
	if (w == 1920 && h == 1080) {
		m.hBlank = 280; m.hSyncOff = 88; m.hSyncW = 44;
		m.vBlank = 45; m.vSyncOff = 4; m.vSyncW = 5;
		m.hSyncPos = m.vSyncPos = 1;
	} else {
		m.hBlank = (uint16_t)(w / 5); m.hSyncOff = (uint16_t)(w / 40); m.hSyncW = (uint16_t)(w / 20);
		m.vBlank = (uint16_t)(h / 25 + 3); m.vSyncOff = 3; m.vSyncW = 5;
	}
	m.pclkKHz = (uint32_t)((uint64_t)(w + m.hBlank) * (h + m.vBlank) * milliHz / 1000000);
}

// Rows are padded to 256 bytes: WindowServer rounds the row length up whatever the framebuffer reports (at 1234
// pixels wide it wrote longer rows than 1234 * 4 and the picture sheared). A 2D host resource has no stride of its
// own, so it is as wide as the padded row and the scanout shows only the mode's part; a blob scanout takes the
// row length directly.
uint32_t virtioStride(uint32_t width) { return (width * 4 + 255) & ~255u; }

static bool hostSilent(VGPU *g);
static VHead *headOf(FBHW *h) { return (VHead *)h->vhead; }
static void cursorUpload(thread_call_param_t p0, thread_call_param_t);
static void cursorHideLater(thread_call_param_t p0, thread_call_param_t);

static bool headAlloc(FBHW *h, uint32_t index)
{
	VHead *v = IONew(VHead, 1);
	if (!v) return false;
	bzero(v, sizeof *v);
	v->index = index;
	v->modeLock = IOLockAlloc();
	h->vhead = v;
	h->head = index;
	VGPU *g = (VGPU *)h->virt;
	if (g && index < 16) g->heads[index] = v;
	return v->modeLock != nullptr;
}

// reset, features and the control queue. 3D (VIRGL, CONTEXT_INIT) is taken where offered unless anvgpu3d=0; after a
// wake (again) only if it was taken at the first bring-up, so the decision and its log line are made once.
// quiet: a later try, whose failure was said before.
static bool bringUp(VGPU *g, bool again, bool quiet = false)
{
	if (!resetDevice(g)) { if (!quiet) FB_LOG("virtio: the device does not answer (status %02x)", c8(g, C_STATUS)); return false; }
	w8(g, C_STATUS, ST_ACK);
	w8(g, C_STATUS, ST_ACK | ST_DRIVER);
	w32(g, C_DFSEL, 0); uint32_t f0 = c32(g, C_DF);
	w32(g, C_DFSEL, 1); uint32_t f1 = c32(g, C_DF);
	if (!(f1 & 1)) { if (!quiet) FB_LOG("virtio: not a virtio 1.0 device (features %08x:%08x)", f1, f0); return false; }
	g->edid = f0 & (1u << F_EDID);
	g->blob = f0 & (1u << F_BLOB);
	// whether the host's display shows blob scanouts (the VM's launcher says so: anfb_scanout=1), and whether the
	// display pipe flips (anapipeflip overrides): read here, on plain 2D devices too (no 3D service there)
	uint32_t shown = 0, flip = 0;
	g->scanoutShown = PE_parse_boot_argn("anfb_scanout", &shown, sizeof shown) && shown == 1;
	g->pipeFlip = PE_parse_boot_argn("anapipeflip", &flip, sizeof flip) ? (flip ? 1 : 0) : -1;
	// and whether it scans out guest-memory blobs (Anthem's fw_cfg opt/anthem/guestblob, only where its QEMU and the
	// host's udmabuf can): without it the display pipe never tries to show an IOSurface in place
	uint32_t gb = 0;
	g->guestBlobOK = PE_parse_boot_argn("anfb_guestblob", &gb, sizeof gb) && gb == 1;
	// test only: number the flips' fences past 2^32, which older GL devices leave unanswered (vgPipeDone's time limit)
	uint32_t lost = 0;
	g->testLostFence = PE_parse_boot_argn("anfb_lostfence", &lost, sizeof lost) && lost == 1;
	bool offered = f0 & (1u << F_VIRGL);
	g->virgl = again ? g->virgl && offered : anvgpu3dOn(offered);
	g->indirect = f0 & (1u << F_INDIRECT_DESC);
	g->ctxInit = g->virgl && (f0 & (1u << F_CONTEXT_INIT));
	uint32_t take = (g->edid ? (1u << F_EDID) : 0) | (g->blob ? (1u << F_BLOB) : 0) |
	                (g->virgl ? (1u << F_VIRGL) : 0) | (g->ctxInit ? (1u << F_CONTEXT_INIT) : 0) |
	                (g->indirect ? (1u << F_INDIRECT_DESC) : 0);
	w32(g, C_GFSEL, 0); w32(g, C_GF, take);
	w32(g, C_GFSEL, 1); w32(g, C_GF, 1);                      // VIRTIO_F_VERSION_1
	w8(g, C_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK);
	if (!(c8(g, C_STATUS) & ST_FEATURES_OK)) { FB_LOG("virtio: features refused"); return false; }
	if (!setupControlQueue(g)) { FB_LOG("virtio: no control queue"); return false; }
	if (!setupCursorQueue(g)) FB_LOG("virtio: no cursor queue: software cursor");
	w8(g, C_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK);
	return true;
}

// the interrupt (3D side, which sets it up): the queue's vector, or none (INTx, or polling)
void vgSetQueueVector(VGPU *g, uint16_t vector)
{
	w16(g, C_MSIX, 0xffff);
	w16(g, C_QSEL, 0);
	w16(g, C_QMSIX, vector);
}

uint16_t vgQueueVector(VGPU *g)
{
	w16(g, C_QSEL, 0);
	return c16(g, C_QMSIX);
}

// output 0: sets the device up (reset, features, control queue, display info)
bool virtioProbe(FBHW *h)
{
	VGPU *g = IONew(VGPU, 1);
	if (!g) return false;
	bzero(g, sizeof *g);
	g->pci = h->pci;
	g->refs = 1;
	h->virt = g;
	if (!headAlloc(h, 0)) return false;
	h->pci->setMemoryEnable(true);
	h->pci->setBusMasterEnable(true);
	g->lock = IOLockAlloc();
	g->wakeLock = IOLockAlloc();
	g->importLock = IOLockAlloc();
	g->awakeLock = IOLockAlloc();
	if (!g->lock || !g->wakeLock || !g->importLock || !g->awakeLock) return false;
	if (!findCaps(g)) { FB_LOG("virtio: no common/notify/device capability"); return false; }
	ParkIO io = {g};
	g->pmcsr = parkOffered(io);
	if (g->pmcsr) FB_LOG("virtio: the device can keep its state over a sleep");
	if (!bringUp(g, false)) return false;
	g->scanouts = *(volatile uint32_t *)(g->devcfg + 8);
	if (g->scanouts > MAX_HEADS) g->scanouts = MAX_HEADS;
	if (!displayInfo(g)) return false;
	g->back = IONew(AnaPCIBack, 1);
	if (g->back) { g->back->saved = false; anaPCIBack(g->back, g->pci, g->regBar, true); }
	if (g->virgl) vg3dDeviceUp(g);
	FB_LOG("virtio: %u scanouts, edid %d, blob %d, virgl %d, context init %d, %u capsets, host-visible %llu MiB, "
	       "queue %u%s, scanout 0 %ux%u (%s)", g->scanouts, g->edid, g->blob, g->virgl, g->ctxInit, g->numCapsets,
	       g->shmLen >> 20, g->qsize, g->indirect ? " (indirect)" : "", g->display[0].r.w, g->display[0].r.h,
	       g->display[0].enabled ? "enabled" : "disabled");
	return true;
}

static bool setMode(FBHW *h, uint32_t idx, bool clear);

uint32_t virtioScanouts(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	return g ? g->scanouts : 0;
}

// outputs 1..n-1: a framebuffer made by output 0's, sharing its device
bool virtioAttachHead(FBHW *h, FBHW *primary, uint32_t index)
{
	VGPU *g = (VGPU *)primary->virt;
	if (!g || index >= g->scanouts) return false;
	h->kind = kFBVirtio;
	h->pci = primary->pci;
	h->deviceID = primary->deviceID;
	h->flags = primary->flags;
	h->virt = g;
	g->refs++;
	return headAlloc(h, index);
}

// QEMU's own EDID ("RHT") with the 75 Hz it writes where its window did not say a rate?
static bool saidNothing(const uint8_t *edid)
{
	AnMode m[1];
	AnEdidInfo info;
	if (edid[8] != 0x49 || edid[9] != 0x14 || !anEdidModes(edid, 128, m, 1, &info)) return false;
	const uint32_t rate = anMilliHz(&m[0].t);
	return rate > 74800 && rate < 75200;
}

// the output's EDID, with its serial number set to the output index: QEMU gives every output the same EDID, and
// macOS tells displays apart (and keeps their arrangement) by vendor, product and serial
static void readEdid(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	h->edidLen = v->rawLen = 0;
	if (!g->edid) return;
	ReqEdid rq = {};
	rq.h = vgHdr(GET_EDID);
	rq.scanout = h->head;
	RespEdid *r = IONew(RespEdid, 1);
	if (!r) return;
	if (command(g, &rq, sizeof rq, sizeof(RespEdid), OK_EDID, "edid", r)) {
		uint32_t n = r->size < sizeof h->edid ? r->size : sizeof h->edid;
		memcpy(h->edid, r->edid, n);
		v->rawLen = r->size < sizeof v->raw ? r->size : (uint32_t)sizeof v->raw;
		memcpy(v->raw, r->edid, v->rawLen);
		if (edidValid(h->edid)) {
			h->edidLen = n >= 256 && h->edid[126] ? 256 : 128;
			uint32_t serial = 0x414e0000u | h->head;          // "AN" + output
			memcpy(h->edid + 12, &serial, 4);
			// macOS makes modes of the EDID's own timings too: QEMU's 75 Hz (see makeModes) is written down as 60 there
			if (saidNothing(v->raw)) {        // (raw: its checksum still holds)
				uint8_t *d = h->edid + 54;
				const uint32_t across = (d[2] | (d[4] & 0xf0u) << 4) + (d[3] | (d[4] & 15u) << 8), down = (d[5] | (d[7] & 0xf0u) << 4) + (d[6] | (d[7] & 15u) << 8);
				const uint32_t clock = across * down * 60 / 10000;        // tens of kHz
				d[0] = (uint8_t)clock; d[1] = (uint8_t)(clock >> 8);
			}
			uint8_t sum = 0;
			for (int i = 0; i < 127; i++) sum += h->edid[i];
			h->edid[127] = (uint8_t)(0x100 - sum);
		}
	}
	IODelete(r, RespEdid, 1);
}

// one resource over the output's framebuffer memory, for every mode (where the device has blobs)
static void createBlob(VGPU *g, VHead *v)
{
	v->blobRes = v->res = 0;
	if (!g->blob) return;
	ReqCreateBlob b = {};
	b.h = vgHdr(RES_CREATE_BLOB); b.id = vgNewResourceId(g);
	b.blobMem = BLOB_MEM_GUEST; b.nr = 1; b.size = v->fbLen; b.addr = v->fbpa; b.len = (uint32_t)v->fbLen;
	if (command(g, &b, sizeof b, sizeof(Hdr), OK_NODATA, "create blob")) v->blobRes = v->res = b.id;
}

// The modes of the monitor on this output; false: not one fits into `room` bytes (0: any size, the framebuffer is made after this).
// The rates are the monitor's, from its EDID: the host says there how often its screen shows a picture, and macOS paces frames by it.
// One exception: QEMU writes 75 Hz where its window did not say (VNC, no window). That is nobody's rate, and on a 60 Hz host it gives
// uneven frames, so 60 is offered instead. Not both: macOS starts with 75 where it finds the two, whatever we call the default.
static bool makeModes(FBHW *h, uint64_t room)
{
	VHead *v = headOf(h);
	enum { N = 96 };
	AnMode *e = IONew(AnMode, N);
	if (!e) return false;
	AnEdidInfo info;
	const int n = h->edidLen ? anEdidModes(v->raw, v->rawLen, e, N, &info) : 0;
	const uint32_t rate = n ? anMilliHz(&e[0].t) : 0;
	const bool unsaid = !n || saidNothing(v->raw);
	const auto fits = [&](uint32_t w, uint32_t hh) { return !room || (uint64_t)virtioStride(w) * hh <= room; };
	// mode 1 (the default): the host's preferred size from the EDID. QEMU builds that EDID from its window, which is
	// still the firmware's 640x480 VGA screen when this runs (xres/yres only seed it), so anything smaller than
	// 1024x768 means "not chosen yet" and the default is 1920x1080. The window then grows to the mode the guest sets.
	uint32_t w = 1920, hh = 1080;
	if (n && (uint32_t)e[0].t.h * e[0].t.v >= 1024u * 768 && e[0].t.h <= 3840 && e[0].t.v <= 2160) { w = e[0].t.h; hh = e[0].t.v; }
	// a monitor larger than the memory this output was started with: the largest of its sizes that fits
	if (!fits(w, hh)) {
		w = hh = 0;
		for (int i = 0; i < n; i++)
			if (fits(e[i].t.h, e[i].t.v) && (uint32_t)e[i].t.h * e[i].t.v > w * hh) { w = e[i].t.h; hh = e[i].t.v; }
		if (!w && fits(1024, 768)) { w = 1024; hh = 768; }
	}
	const bool ok = w != 0;
	if (ok) {
		h->modeCount = 0;
		const auto add = [&](uint32_t aw, uint32_t ah, uint32_t mHz) {
			if (h->modeCount >= FB_MAX_MODES || mHz < 23000 || mHz > 500000) return;
			for (uint32_t i = 0; i < h->modeCount; i++) {
				const uint32_t o = h->modes[i].refreshMilliHz();
				if (h->modes[i].srcW == aw && h->modes[i].srcH == ah && (o > mHz ? o - mHz : mHz - o) <= 30) return;
			}
			syntheticTiming(h->modes[h->modeCount++], aw, ah, mHz);
		};
		add(w, hh, unsaid ? 60000 : rate);
		add(w, hh, 60000);
		h->native = h->modes[0];
		h->native.preferred = h->modes[0].preferred = 1;
		// nothing larger than the default (a VM window shows a bigger mode scaled down; WindowServer picked 3840x2160 when it was offered)
		for (int i = 0; i < n; i++)
			if (e[i].t.h <= w && e[i].t.v <= hh && !(unsaid && !i)) add(e[i].t.h, e[i].t.v, anMilliHz(&e[i].t));
		addStdModes(h, h->native, false, w, hh, room ? room : (uint64_t)virtioStride(w) * hh);
	}
	IODelete(e, AnMode, N);
	return ok;
}

// Is there no monitor on this output? The host says so for each one (QEMU: a window that was closed, or never opened). An output that
// would leave macOS without any screen counts as there: output 0 while no other has a monitor.
static bool monitorAway(VGPU *g, uint32_t i)
{
	if (i >= 16 || g->display[i].enabled) return false;
	if (i) return true;
	for (uint32_t k = 1; k < g->scanouts && k < 16; k++) if (g->heads[k] && g->display[k].enabled) return true;
	return false;
}
// a block of the monitor's EDID beyond the two that FBHW keeps (macOS asks for as many as byte 126 says), or null
const uint8_t *virtioEdidBlock(FBHW *h, uint32_t n) { VHead *v = headOf(h); return v && h->edidLen && n < v->rawLen / 128 ? v->raw + n * 128 : nullptr; }
bool virtioNoMonitor(FBHW *h) { VHead *v = headOf(h); return v && v->away; }

// from the refresh of every output: has the host said that its displays changed, and has this output not looked yet? Output 0 asks
// the device, four times a second (its event has no interrupt of its own that we take, only this bit).
bool virtioPlugLook(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v || g->asleep || g->stopped || hostSilent(g)) return false;
	if (v->index == 0 && g->scanouts > 1) {
		uint64_t ns = 0;
		const uint64_t now = mach_absolute_time();
		absolutetime_to_nanoseconds(now - g->plugAt, &ns);
		if (ns >= 250000000ull) {
			g->plugAt = now;
			const uint32_t ev = *(volatile uint32_t *)g->devcfg;
			if (ev != ~0u && (ev & 1)) {
				*(volatile uint32_t *)(g->devcfg + 4) = 1;       // before the question: what changes after it says so again
				if (displayInfo(g)) g->plugGen++;
				else g->plugMissed = true;
			} else if (g->plugMissed && displayInfo(g)) { g->plugMissed = false; g->plugGen++; }
		}
	}
	return v->plugSeen != g->plugGen;
}

// under IOFramebuffer's lock. What became of this output's monitor
int virtioReplug(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (g->asleep || g->stopped) return kVPlugLater;
	v->plugSeen = g->plugGen;
	const bool away = monitorAway(g, v->index);
	uint8_t was[10];
	memcpy(was, v->raw + 8, sizeof was);
	if (away) {
		if (v->away) return kVPlugSame;
		v->away = true;
		return kVPlugOut;
	}
	const uint32_t hadLen = h->edidLen;
	struct Kept { uint8_t edid[sizeof h->edid], raw[sizeof v->raw]; uint32_t rawLen; };
	Kept *old = IONew(Kept, 1);                 // (nothing may be lost when the host doesn't answer, or answers nonsense)
	if (!old) return kVPlugSame;
	memcpy(old->edid, h->edid, sizeof h->edid);
	memcpy(old->raw, v->raw, sizeof v->raw);
	old->rawLen = v->rawLen;
	readEdid(h);
	const bool same = !v->away && (!h->edidLen || !memcmp(was, v->raw + 8, sizeof was));
	// the same monitor still there: its window was resized. The mode is macOS's choice, the host shows it scaled
	const bool made = !same && h->edidLen && makeModes(h, v->fbLen);
	if (!made) {                                // all of it: macOS asks for the EDID in blocks, and they are of one monitor
		memcpy(h->edid, old->edid, sizeof h->edid); h->edidLen = hadLen;
		memcpy(v->raw, old->raw, sizeof v->raw); v->rawLen = old->rawLen;
	}
	IODelete(old, Kept, 1);
	if (same) return kVPlugSame;
	v->away = false;
	if (made) {
		// the mode that runs, under its new number; one the new monitor does not have ends here
		uint32_t at = 0;
		while (at < h->modeCount && (h->modes[at].srcW != v->modeW || h->modes[at].srcH != v->modeH)) at++;
		if (at < h->modeCount) h->curMode = at;
		else setMode(h, 0, true);
	}
	v->fullNext = true;
	return kVPlugIn;
}

// modes, framebuffer memory and (blob) the output's resource, then the first mode on the scanout
bool virtioStart(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	readEdid(h);
	if (!makeModes(h, 0)) return false;
	// The framebuffer: as large as the default mode, the largest one offered. An output beside the first may get its monitor, or another
	// one, while macOS runs, and its memory can't grow then: room for 3840x2160, if there is that much in one piece.
	const uint64_t least = round_page((uint64_t)virtioStride(h->native.srcW) * h->native.srcH);
	uint64_t len = least;
	if (v->index && len < 3840ull * 2160 * 4) len = round_page(3840ull * 2160 * 4);
	v->plugSeen = g->plugGen;
	v->away = monitorAway(g, v->index);
	if (len > least && !(v->fbmem = vgDmaAlloc(len, &v->fbva, &v->fbpa))) len = least;
	if (!v->fbmem) v->fbmem = vgDmaAlloc(len, &v->fbva, &v->fbpa);
	if (!v->fbmem) {
		FB_LOG("virtio: output %u: no contiguous framebuffer memory (%llu KiB)", v->index, len >> 10);
		return false;
	}
	v->fbLen = len;
	v->shadow = (uint8_t *)IOMallocPageable((vm_size_t)len, PAGE_SIZE);
	v->shadowLen = v->shadow ? len : 0;
	h->apertureBase = v->fbpa;
	h->apertureLen = h->surfMax = v->fbLen;
	h->surfOffset = 0;
	h->stride = virtioStride(h->native.srcW);
	createBlob(g, v);
	h->curMode = (uint32_t)-1;
	if (!virtioSetMode(h, 0)) return false;
	FB_LOG("virtio: output %u: EDID %u bytes, %u modes, %s, framebuffer %llu KiB at 0x%llx%s", v->index, h->edidLen,
	       h->modeCount, v->blobRes ? "blob" : "2D", v->fbLen >> 10, (unsigned long long)v->fbpa, v->away ? ", no monitor" : "");
	// the pointer on the device's cursor plane, so WindowServer stops drawing it into the framebuffer (and every
	// pointer move stops being a framebuffer update); anfb bit 4 keeps the software cursor
	v->g = g;
	h->hwCursor = false;
	const char *why = "anfb bit 4";
	if (!(h->flags & kANFBNoCursor)) {
		why = "no cursor queue";
		if (g->cqOK) {
			why = "no memory";
			v->stage = (uint32_t *)IOMalloc(CURSOR_DIM * CURSOR_DIM * 4);
			v->cursorCall = thread_call_allocate(cursorUpload, v);
			v->hideCall = thread_call_allocate(cursorHideLater, v);
			h->hwCursor = v->stage && v->cursorCall && v->hideCall;
		}
	}
	if (h->hwCursor) FB_LOG("virtio: output %u: hardware cursor (cursor queue, %u slots)", v->index, g->cqSlots);
	else FB_LOG("virtio: output %u: software cursor (%s)", v->index, why);
	return true;
}

// Blob: the same blob, scanned out at the new size and row length. 2D: a new resource of the padded width backed by
// the framebuffer memory goes on the scanout first, then the old one is released (the refresh takes the resource
// id under the mode lock, so it never flushes a released resource).
bool virtioSetMode(FBHW *h, uint32_t idx) { return setMode(h, idx, true); }

static bool setMode(FBHW *h, uint32_t idx, bool clear)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	const FBMode &m = h->modes[idx];
	uint32_t stride = virtioStride(m.srcW);
	uint64_t bytes = (uint64_t)stride * m.srcH;
	if (bytes > v->fbLen) return false;
	IOLockLock(v->modeLock);
	bool ok = false;
	v->shown.res = 0;                                        // a client's direct scanout ends with a mode change
	v->pipeShown = false;
	bzero(v->pipeRefused, sizeof v->pipeRefused);
	bzero(v->taken, sizeof v->taken);
	if (clear) bzero(v->fbva, (size_t)bytes);
	if (v->blobRes) {
		ReqScanoutBlob s = {};
		s.h = vgHdr(SET_SCANOUT_BLOB); s.r.w = m.srcW; s.r.h = m.srcH; s.scanout = v->index; s.id = v->blobRes;
		s.width = m.srcW; s.height = m.srcH; s.format = FMT_B8G8R8X8; s.strides[0] = stride;
		uint32_t got = 0;
		if ((ok = vgCommand(g, &s, sizeof s, sizeof(Hdr), OK_NODATA, "set scanout blob", nullptr, nullptr, 0, &got))) {
			v->resW = m.srcW;
			v->resH = m.srcH;
		} else if (got && got != ~0u) {                   // (no answer is no refusal)
			// the device refuses to scan this blob out (seen: virtio-vga-gl answers ERR_UNSPEC where virtio-vga
			// takes the same request): from here on the output is a 2D resource over the same memory
			ReqResource r = {};
			r.h = vgHdr(RES_UNREF); r.id = v->blobRes;
			command(g, &r, sizeof r, sizeof(Hdr), OK_NODATA, "unref blob");
			FB_LOG("virtio: output %u: no blob scanout, 2D resources from now on", v->index);
			v->blobRes = v->res = 0;
		}
	}
	if (!v->blobRes) do {
		uint32_t id = vgNewResourceId(g), old = v->res;
		ReqCreate2D c = {};
		c.h = vgHdr(RES_CREATE_2D); c.id = id; c.format = FMT_B8G8R8X8; c.width = stride / 4; c.height = m.srcH;
		if (!command(g, &c, sizeof c, sizeof(Hdr), OK_NODATA, "create resource")) break;
		ReqAttach a = {};
		a.h = vgHdr(RES_ATTACH); a.id = id; a.nr = 1; a.addr = v->fbpa; a.len = (uint32_t)round_page(bytes);
		if (!command(g, &a, sizeof a, sizeof(Hdr), OK_NODATA, "attach backing")) break;
		ReqScanout s = {};
		s.h = vgHdr(SET_SCANOUT); s.r.w = m.srcW; s.r.h = m.srcH; s.scanout = v->index; s.id = id;
		if (!command(g, &s, sizeof s, sizeof(Hdr), OK_NODATA, "set scanout")) break;
		v->res = id; v->resW = stride / 4; v->resH = m.srcH;
		if (old) {
			ReqResource r = {};
			r.h = vgHdr(RES_DETACH); r.id = old;
			command(g, &r, sizeof r, sizeof(Hdr), OK_NODATA, "detach backing");
			r.h = vgHdr(RES_UNREF);
			command(g, &r, sizeof r, sizeof(Hdr), OK_NODATA, "unref resource");
		}
		ok = true;
	} while (0);
	if (ok) {
		h->stride = stride;
		h->curMode = idx;
		v->modeW = m.srcW; v->modeH = m.srcH; v->stride = stride;
		v->fullNext = true;
	}
	IOLockUnlock(v->modeLock);
	if (ok) virtioRefresh(h);
	return ok;
}

// rows y0..y1 of the output to the host, queued: 2D copies them into the host resource first, a blob is read in place
static bool sendRows(VGPU *g, VHead *v, uint32_t res, uint32_t y0, uint32_t y1)
{
	if (!v->blobRes) {
		ReqXfer x = {};
		x.h = vgHdr(XFER_TO_HOST_2D); x.r.y = y0; x.r.w = v->modeW; x.r.h = y1 - y0;
		x.offset = (uint64_t)y0 * v->stride; x.id = res;
		if (!submit(g, &x, sizeof x)) return false;
	}
	ReqFlush f = {};
	f.h = vgHdr(RES_FLUSH); f.r.y = y0; f.r.w = v->modeW; f.r.h = y1 - y0; f.id = res;
	return submit(g, &f, sizeof f);
}

// the whole output: the display pipe calls it after a frame it copied in
static uint32_t frameSample(const uint8_t *fb, uint32_t stride, uint32_t w, uint32_t h)
{
	uint32_t sum = 0;
	for (uint32_t gy = 0; gy < 8; gy++)
		for (uint32_t gx = 0; gx < 8; gx++)
			sum = sum * 31 + *(const uint32_t *)(fb + (size_t)(h * (2 * gy + 1) / 16) * stride + (size_t)(w * (2 * gx + 1) / 16) * 4);
	return sum;
}

// The host has stopped answering, and still has not: no use in sending it more. One frame every half second goes out all
// the same: what went unanswered may have been a single command, and only an answer to something ends the silence.
static bool hostSilent(VGPU *g)
{
	if (!g->silent && !g->stuck) return false;
	IOLockLock(g->lock);
	vgReap(g);
	bool still = g->silent || g->stuck;
	uint64_t ns = 0, now = mach_absolute_time();
	absolutetime_to_nanoseconds(now - g->triedAt, &ns);
	if (still && ns >= 500000000ull) { g->triedAt = now; still = false; }
	IOLockUnlock(g->lock);
	return still;
}

static bool ownScanout(VGPU *g, VHead *v);

// the whole output: the display pipe calls it after a frame it copied in. The pipe changed the whole frame, so
// there is nothing to compare and the shadow is not kept up to date (an 8 MB copy a frame at 1080p); the refresh
// timer stays out of the way while the pipe presents and catches up once it stops (shadowStale).
bool virtioFlush(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v || !v->res || g->asleep || g->stopped) return false;
	if (hostSilent(g)) { v->fullNext = true; return false; }
	IOLockLock(v->modeLock);
	bool ok = true;
	if (v->pipeShown) {
		// the pipe flipped to a blob before and copies this frame: the output's own resource goes back on
		v->pipeShown = false;
		v->shown.res = 0;
		ownScanout(g, v);
		IOLockLock(g->lock);
		vgSurfaceBlobsOffScreen(g);
		IOLockUnlock(g->lock);
	}
	if (!v->shown.res && v->modeH) {
		v->pipeAt = mach_absolute_time();
		v->shadowStale = true;
		v->pipeSample = frameSample(v->fbva, v->stride, v->modeW, v->modeH);
		v->pipeCopying = false;
		ok = sendRows(g, v, v->res, 0, v->modeH);
		if (ok) OSIncrementAtomic64((volatile SInt64 *)&g->screenFlushes);
	}
	IOLockUnlock(v->modeLock);
	return ok;
}

// the refresh timer: the bands of rows that differ from the shadow go to the host as one span (none when idle)
static bool ownScanout(VGPU *g, VHead *v);
static bool refreshHead(VGPU *g, VHead *v);

static void wakeAgain(FBHW *h);
static void lookLost(VGPU *g);

bool virtioRefresh(FBHW *h, bool *sent)
{
	VHead *v = headOf(h);
	const uint32_t before = v ? v->sends : 0;
	if (v && !v->wakes) lookLost((VGPU *)h->virt);
	if (v && v->wakes) wakeAgain(h);
	const bool ok = refreshHead((VGPU *)h->virt, v);
	if (sent) *sent = v && v->sends != before;
	return ok;
}

static bool refreshHead(VGPU *g, VHead *v)
{
	if (!g || !v || !v->res || g->asleep || g->stopped) return false;
	if (hostSilent(g)) { v->fullNext = true; return true; }  // the picture stands still; whole again when it answers
	if (!IOLockTryLock(v->modeLock)) return true;            // a mode change is running: the next tick shows it
	uint32_t res = v->res, mh = v->modeH, stride = v->stride;
	if (v->shadowStale && mh && stride) {
		uint64_t since = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - v->pipeAt, &since);
		if (since < 1000000000ull) {
			// the pipe presents: it sends every frame whole. Whatever else writes the framebuffer in between is not shown
			// (the host only sees transfers), but say so. The pipe's own next copy does not count: it says when it begins
			// (looked at after the sample as well, so one that began meanwhile is seen; its end needs the mode lock held
			// here). Without that, slow boots logged 16 and more "outside" writes that were the pipe's own.
			bool changed = !v->pipeCopying && frameSample(v->fbva, stride, v->modeW, mh) != v->pipeSample;
			__sync_synchronize();
			if (changed && !v->pipeCopying) {
				uint32_t n = ++v->outsideWrites;
				if (n <= 5 || (n & (n - 1)) == 0)
					FB_LOG("virtio: output %u: framebuffer changed outside the display pipe (%u times so far)",
					       v->index, n);
			}
			IOLockUnlock(v->modeLock);
			return true;
		}
		v->shadowStale = false;
		v->fullNext = true;
	}
	bool full = v->fullNext || !v->shadow;
	v->fullNext = false;
	uint32_t y0 = ~0u, y1 = 0;
	if (mh && stride) {
		if (full) {
			y0 = 0; y1 = mh;
			if (v->shadow) memcpy(v->shadow, v->fbva, (size_t)stride * mh);
		} else {
			for (uint32_t y = 0; y < mh; y += BAND) {
				uint32_t rows = mh - y < BAND ? mh - y : BAND;
				size_t off = (size_t)y * stride, len = (size_t)rows * stride;
				if (memcmp(v->fbva + off, v->shadow + off, len) == 0) continue;
				memcpy(v->shadow + off, v->fbva + off, len);
				if (y0 == ~0u) y0 = y;
				y1 = y + rows;
			}
		}
	}
	bool ok = true;
	if (v->pipeShown) {
		// the display pipe shows a blob: it owns the output until it copies again, stops, or the mode changes
		IOLockUnlock(v->modeLock);
		return true;
	}
	if (v->shown.res) {
		// A client's blob is on the scanout: the desktop's changes stay in the shadow. If the desktop changes while
		// the client has not presented for half a second (it stopped, hung, or left full screen without saying so),
		// the output goes back to the framebuffer, whole.
		uint64_t idle = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - v->shownAt, &idle);
		if (y0 == ~0u || idle < 500000000ull) {
			IOLockUnlock(v->modeLock);
			return true;
		}
		FB_LOG("virtio: output %u: direct scanout of resource %u idle while the desktop changed: back to the "
		       "framebuffer", v->index, v->shown.res);
		v->shown.res = 0;
		bzero(v->taken, sizeof v->taken);
		ok = ownScanout(g, v);
		y0 = 0;
		y1 = mh;
	}
	if (ok && y0 != ~0u) {
		ok = sendRows(g, v, res, y0, y1);
		if (ok) {
			OSIncrementAtomic64((volatile SInt64 *)&g->screenFlushes);
			v->sends++;
		} else
			v->fullNext = true;                         // these rows are in the shadow but never went out
	}
	IOLockUnlock(v->modeLock);
	return ok;
}

// The output's own resource on its scanout again (after a client's direct scanout), for the current mode. Under the
// mode lock.
static bool ownScanout(VGPU *g, VHead *v)
{
	if (v->blobRes) {
		ReqScanoutBlob s = {};
		s.h = vgHdr(SET_SCANOUT_BLOB); s.r.w = v->modeW; s.r.h = v->modeH; s.scanout = v->index; s.id = v->blobRes;
		s.width = v->modeW; s.height = v->modeH; s.format = FMT_B8G8R8X8; s.strides[0] = v->stride;
		return command(g, &s, sizeof s, sizeof(Hdr), OK_NODATA, "set scanout blob");
	}
	ReqScanout s = {};
	s.h = vgHdr(SET_SCANOUT); s.r.w = v->modeW; s.r.h = v->modeH; s.scanout = v->index; s.id = v->res;
	return command(g, &s, sizeof s, sizeof(Hdr), OK_NODATA, "set scanout");
}

static IOReturn scanoutSet(VGPU *g, VHead *v, uint32_t index, const VScanout &s, uint64_t flipSeq = 0);

IOReturn vgScanoutShow(VGPU *g, uint32_t index, const VScanout &s)
{
	VHead *v = index < 16 ? g->heads[index] : nullptr;
	if (!v || !s.res) return kIOReturnBadArgument;
	if (g->asleep) return kIOReturnNotReady;
	IOLockLock(v->modeLock);
	v->pipeShown = false;                                    // a client's direct scanout replaces the pipe's flip
	IOReturn rc = scanoutSet(g, v, index, s);
	IOLockUnlock(v->modeLock);
	return rc;
}

// set the scanout to a blob (waited for the first time a setting is used, queued after) and flush it. Under the
// output's mode lock.
static IOReturn scanoutSet(VGPU *g, VHead *v, uint32_t index, const VScanout &s, uint64_t flipSeq)
{
	IOReturn rc = kIOReturnSuccess;
	if (memcmp(&v->shown, &s, sizeof s)) {
		ReqScanoutBlob b = {};
		b.h = vgHdr(SET_SCANOUT_BLOB); b.r.w = s.width; b.r.h = s.height; b.scanout = index; b.id = s.res;
		b.width = s.width; b.height = s.height; b.format = s.format; b.strides[0] = s.stride; b.offsets[0] = s.offset;
		// A swapchain turns over a few buffers, so the scanout changes every frame, and waiting for the device's
		// answer each time held the client for a round trip to the host per frame. A setting the device has taken
		// before for this output (same resource, size, format and layout, no mode change or release since) is only
		// queued, like the flush after it; the first use of each is still waited for, so a refusal is still seen.
		bool known = false;
		// (16: as many buffers as a swapchain may turn over; with fewer slots than buffers every one would miss)
		for (uint32_t i = 0; i < 16 && !known; i++) known = !memcmp(&v->taken[i], &s, sizeof s);
		uint32_t got = 0;
		if (known) {
			if (submit(g, &b, sizeof b)) v->shown = s;
			else rc = kIOReturnNotResponding;
		} else if (vgCommand(g, &b, sizeof b, sizeof(Hdr), OK_NODATA, "set scanout blob (client)", nullptr, nullptr, 0,
		                     &got)) {
			v->shown = s;
			v->taken[v->takenNext++ % 16] = s;
		} else {
			// refused: the output keeps (or gets back) its own resource
			if (v->shown.res) ownScanout(g, v);
			v->shown.res = 0;
			v->fullNext = true;
			rc = got && got != ~0u ? kIOReturnUnsupported : kIOReturnNotResponding;
		}
	}
	if (!rc) {
		ReqFlush f = {};
		f.h = vgHdr(RES_FLUSH); f.r.w = s.width; f.r.h = s.height; f.id = s.res;
		if (!submitFlip(g, &f, sizeof f, flipSeq ? v : nullptr, flipSeq)) rc = kIOReturnNotResponding;
		else OSIncrementAtomic64((volatile SInt64 *)&g->scanoutFlushes);
		v->shownAt = mach_absolute_time();
	}
	return rc;
}

// The display pipe's frame is a blob (an IOSurface bound to one, or made over its mapping): show it with no copy.
// Anything else (not a blob, a size other than the mode's, refused by the device, a host display that does not show
// blob scanouts, a client's direct scanout on this output) is kIOReturnUnsupported and the pipe copies instead.
IOReturn vgPipeShow(VGPU *g, uint32_t index, VPipeFrame &f)
{
	VHead *v = index < 16 ? g->heads[index] : nullptr;
	if (!v) return kIOReturnBadArgument;
	if (g->asleep || hostSilent(g)) return kIOReturnNotReady;
	VScanout tw = {};
	const int twin = vgTwinLookup(g, f, &tw);
	// the pages do not hold the picture: the last one stays on the screen until the display server has written them
	if (twin == TWIN_STALE || (g->flipsOff && twin == TWIN_SHOW)) { f.seq = 0; return kIOReturnSuccess; }
	if (g->flipsOff || !(g->pipeFlip > 0 || (g->pipeFlip < 0 && g->scanoutShown))) return kIOReturnUnsupported;
	IOLockLock(v->modeLock);
	IOReturn rc = kIOReturnUnsupported;
	VScanout s = {};
	s.width = f.w;
	s.height = f.h;
	s.format = FMT_B8G8R8X8;
	s.stride = f.stride;
	bool refused = false, guestBlob = false;
	bool fits = !g->scanoutOwner[index] && f.w == v->modeW && f.h == v->modeH;
	const bool useTwin = fits && twin == TWIN_SHOW;
	if (useTwin) { s.res = tw.res; s.offset = tw.offset; s.stride = tw.stride; }
	bool found = useTwin || (fits && vgPipeLookup(g, f, &s));
	if (fits && !found) found = guestBlob = vgSurfaceBlob(g, f, &s);     // the surface's own pages, in place
	if (found) {
		for (uint32_t i = 0; i < 4; i++) refused |= v->pipeRefused[i] == s.res;
		if (!refused) {
			IOLockLock(g->lock);
			uint64_t seq = ++g->flipSeq;                          // our own count, not the number on the wire
			IOLockUnlock(g->lock);
			rc = scanoutSet(g, v, index, s, seq);
			if (rc == kIOReturnSuccess) {
				// the new buffer stays wired while shown; the one it replaces until this flip's flush is answered
				IOLockLock(g->lock);
				vgSurfaceBlobsFlipped(g, s.res, seq);
				v->flipAt = mach_absolute_time();
				v->flipLooks = 0;
				IOLockUnlock(g->lock);
				f.seq = seq;
				v->pipeShown = true;
				v->pipeAt = mach_absolute_time();
			} else if (rc == kIOReturnUnsupported && useTwin) {
				vgTwinRefused(g, f.sid);
				f.seq = 0;
				rc = kIOReturnSuccess;           // nothing new shown: the pages are stale
			} else if (rc == kIOReturnUnsupported && guestBlob) {
				vgSurfaceBlobRefused(g, s.res);
			} else if (rc == kIOReturnUnsupported) {
				v->pipeRefused[v->pipeRefusedNext++ % 4] = s.res;
				FB_LOG("virtio: output %u: the device does not scan out resource %u: the display pipe copies it",
				       v->index, s.res);
			}
		}
	}
	IOLockUnlock(v->modeLock);
	return rc;
}

void vgPipeRelease(VGPU *g, uint32_t index)
{
	VHead *v = index < 16 ? g->heads[index] : nullptr;
	if (!v) return;
	IOLockLock(v->modeLock);
	bool was = v->pipeShown;
	if (was) {
		v->pipeShown = false;
		v->shown.res = 0;
		if (!g->asleep) ownScanout(g, v);
		v->fullNext = true;
		v->shadowStale = false;
		IOLockLock(g->lock);
		vgSurfaceBlobsOffScreen(g);
		IOLockUnlock(g->lock);
	}
	IOLockUnlock(v->modeLock);
	if (was) refreshHead(g, v);
}

void virtioServer(FBHW *h, const void *task)
{
	if (!h->virt) return;
	VGPU *g = (VGPU *)h->virt;
	IOLockLock(g->lock);
	g->busy.reset();      // a new server: the old one's marks mean nothing
	g->server = task;
	IOLockUnlock(g->lock);
}

bool virtioSurfaceBusy(FBHW *h, uint32_t sid, uint64_t *mark)
{
	return h->virt && vgSurfaceBusy((VGPU *)h->virt, sid, mark);
}

IOReturn virtioPipeShow(FBHW *h, void *frame)
{
	VHead *v = headOf(h);
	return v && h->virt ? vgPipeShow((VGPU *)h->virt, v->index, *(VPipeFrame *)frame) : kIOReturnUnsupported;
}

// Has the host taken flip `seq`? A host that does not answer a flip's fenced flush within 400 ms gets no more flips on
// this boot: the transaction completes (WindowServer must never hang on the host) and the pipe copies from then on.
// The time runs from the flip itself: the accelerator family asks again every few ms, so a count the asker keeps can
// be started over for ever. And it takes 100 looks as well, so a VM that was paused with a flip on its way (its clock
// jumps when it goes on) gives the host time to answer first.
bool vgPipeDone(VGPU *g, uint32_t index, uint64_t seq)
{
	VHead *v = index < 16 ? g->heads[index] : nullptr;
	if (!v) return true;
	uint64_t ns = 0;
	bool late = false;
	IOLockLock(g->lock);
	vgReap(g);                                               // (no interrupt on a 2D device: answers are looked for)
	bool done = v->flipSeqDone >= seq || g->asleep;
	if (!done) {
		absolutetime_to_nanoseconds(mach_absolute_time() - v->flipAt, &ns);
		if (++v->flipLooks >= 100 && ns >= 400000000ull) {
			done = true;
			late = !g->flipsOff;
			g->flipsOff = true;
		}
	}
	IOLockUnlock(g->lock);
	if (late)
		FB_LOG("virtio: output %u: no answer from the host to display flip %llu in %llu ms: no more in-place flips on "
		       "this boot, the display pipe copies", index, seq, ns / 1000000);
	return done;
}

// the pipe is about to copy a frame into the framebuffer (its flush ends that)
void virtioPipeCopy(FBHW *h)
{
	if (VHead *v = headOf(h)) v->pipeCopying = true;
	__sync_synchronize();
}

bool virtioPipeDone(FBHW *h, uint64_t seq)
{
	VHead *v = headOf(h);
	return !v || !h->virt || vgPipeDone((VGPU *)h->virt, v->index, seq);
}

void virtioCollect(FBHW *h)
{
	if (h->virt) vgSurfaceBlobCollect((VGPU *)h->virt);
}

void virtioPipeRelease(FBHW *h)
{
	VHead *v = headOf(h);
	if (v && h->virt) vgPipeRelease((VGPU *)h->virt, v->index);
}

void virtioHostVisible(FBHW *h, uint64_t *base, uint64_t *len)
{
	VGPU *g = (VGPU *)h->virt;
	*base = g ? g->shmPhys : 0;
	*len = g ? g->shmLen : 0;
}

void vgScanoutRelease(VGPU *g, uint32_t index, uint32_t res)
{
	VHead *v = index < 16 ? g->heads[index] : nullptr;
	if (!v) return;
	IOLockLock(v->modeLock);
	if (v->shown.res && v->shown.res == res) {
		v->shown.res = 0;
		v->pipeShown = false;
		bzero(v->taken, sizeof v->taken);
		if (!g->asleep) ownScanout(g, v);
		v->fullNext = true;
	}
	IOLockUnlock(v->modeLock);
	refreshHead(g, v);
}

// ---- hardware cursor ----------------------------------------------------------------------------------------------

// where the device should draw it: the pointer's spot and the image's hot spot (the image's top left is the first
// minus the second); a hidden cursor is an update to resource 0. Under g->cursorLock.
static void cursorShow(VGPU *g, VHead *v, bool image)
{
	if (!v->cursorRes) return;
	if (v->refused) {
		if (v->shownOnDevice && cursorPost(g, UPDATE_CURSOR, v->index, 0, 0, 0, 0, 0)) v->shownOnDevice = false;
		return;
	}
	if (!v->visible) {
		// IOFramebuffer hides and shows the cursor around every switch between its cursor frames (some cursors
		// go round 30 frames, 25 times a second): a hide that is undone within 30 ms never reaches the device
		if (v->shownOnDevice && v->hideCall) {
			uint64_t deadline;
			clock_interval_to_deadline(30, kMillisecondScale, &deadline);
			thread_call_enter_delayed(v->hideCall, deadline);
		}
		return;
	}
	int32_t x = v->curX + (int32_t)v->hotX, y = v->curY + (int32_t)v->hotY;
	if (image || !v->shownOnDevice) {
		if (cursorPost(g, UPDATE_CURSOR, v->index, x, y, v->cursorRes, v->hotX, v->hotY)) v->shownOnDevice = true;
	} else {
		// the spec says a move's other fields are ignored, but QEMU's display (seen black-box from Anthem's window)
		// takes resource 0 in a move as "hidden": a move names the resource and hot spot too
		cursorPost(g, MOVE_CURSOR, v->index, x, y, v->cursorRes, v->hotX, v->hotY);
	}
}

// thread call: the staged image to the device (resource made on first use and after a reset), then shown
static void cursorUpload(thread_call_param_t p0, thread_call_param_t)
{
	VHead *v = (VHead *)p0;
	VGPU *g = v->g;
	if (!g || g->asleep) return;
	if (!v->cursorMem) v->cursorMem = vgDmaAlloc(CURSOR_DIM * CURSOR_DIM * 4, &v->cursorVa, &v->cursorPa);
	if (!v->cursorMem) return;
	if (!v->cursorRes) {
		uint32_t id = vgNewResourceId(g);
		ReqCreate2D c = {};
		c.h = vgHdr(RES_CREATE_2D); c.id = id; c.format = FMT_B8G8R8A8; c.width = CURSOR_DIM; c.height = CURSOR_DIM;
		if (!command(g, &c, sizeof c, sizeof(Hdr), OK_NODATA, "create cursor resource")) return;
		ReqAttach a = {};
		a.h = vgHdr(RES_ATTACH); a.id = id; a.nr = 1; a.addr = v->cursorPa; a.len = CURSOR_DIM * CURSOR_DIM * 4;
		if (!command(g, &a, sizeof a, sizeof(Hdr), OK_NODATA, "attach cursor backing")) return;
		IOSimpleLockLock(g->cursorLock);
		v->cursorRes = id;
		v->shownOnDevice = false;
		IOSimpleLockUnlock(g->cursorLock);
	}
	uint32_t hx, hy;
	IOSimpleLockLock(g->cursorLock);
	memcpy(v->cursorVa, v->stage, CURSOR_DIM * CURSOR_DIM * 4);
	hx = v->stageHotX;
	hy = v->stageHotY;
	v->stagePending = false;
	IOSimpleLockUnlock(g->cursorLock);
	// the spec wants the image in the resource, processed, before the cursor uses it: the transfer is waited for
	ReqXfer x = {};
	x.h = vgHdr(XFER_TO_HOST_2D); x.r.w = CURSOR_DIM; x.r.h = CURSOR_DIM; x.id = v->cursorRes;
	if (!command(g, &x, sizeof x, sizeof(Hdr), OK_NODATA, "cursor image")) return;
	IOSimpleLockLock(g->cursorLock);
	v->hotX = hx;
	v->hotY = hy;
	cursorShow(g, v, true);
	IOSimpleLockUnlock(g->cursorLock);
}

static void cursorHideLater(thread_call_param_t p0, thread_call_param_t)
{
	VHead *v = (VHead *)p0;
	VGPU *g = v->g;
	if (!g || !g->cursorLock) return;
	IOSimpleLockLock(g->cursorLock);
	if (!v->visible && v->shownOnDevice && cursorPost(g, UPDATE_CURSOR, v->index, 0, 0, 0, 0, 0))
		v->shownOnDevice = false;
	IOSimpleLockUnlock(g->cursorLock);
}

bool virtioCursorImage(FBHW *h, const uint32_t *argb, uint32_t hotX, uint32_t hotY)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v || !v->stage || !v->cursorCall || !g->cqOK || hotX >= CURSOR_DIM || hotY >= CURSOR_DIM) return false;
	IOSimpleLockLock(g->cursorLock);
	v->refused = false;
	// IOFramebuffer hands the same picture over again whenever it switches between its cursor frames: that one is
	// on the device already, only shown again
	bool same = v->stagePending ? hotX == v->stageHotX && hotY == v->stageHotY &&
	                                  !memcmp(v->stage, argb, CURSOR_DIM * CURSOR_DIM * 4)
	                            : v->cursorRes && v->cursorVa && hotX == v->hotX && hotY == v->hotY &&
	                                  !memcmp(v->cursorVa, argb, CURSOR_DIM * CURSOR_DIM * 4);
	if (same) {
		if (!v->stagePending) cursorShow(g, v, false);
		IOSimpleLockUnlock(g->cursorLock);
		return true;
	}
	memcpy(v->stage, argb, CURSOR_DIM * CURSOR_DIM * 4);
	v->stageHotX = hotX;
	v->stageHotY = hotY;
	v->stagePending = true;
	IOSimpleLockUnlock(g->cursorLock);
	thread_call_enter(v->cursorCall);
	return true;
}

void virtioCursorHide(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v || !g->cursorLock) return;
	IOSimpleLockLock(g->cursorLock);
	v->refused = true;
	cursorShow(g, v, false);
	IOSimpleLockUnlock(g->cursorLock);
}

void virtioCursorState(FBHW *h, int32_t x, int32_t y, bool visible)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v || !g->cursorLock) return;
	IOSimpleLockLock(g->cursorLock);
	v->curX = x;
	v->curY = y;
	v->visible = visible;
	cursorShow(g, v, false);
	IOSimpleLockUnlock(g->cursorLock);
}

IOMemoryDescriptor *virtioScanoutMemory(FBHW *h)
{
	VHead *v = headOf(h);
	return v ? v->fbmem : nullptr;
}

// the BAR the firmware console draws into: virtio-vga's VGA memory (BAR0) on output 0; virtio-gpu-pci has none
bool virtioOwnsConsole(FBHW *h, uint64_t consoleBase)
{
	if (h->head != 0) return false;
	if (h->pci->configRead8(kIOPCIConfigClassCode + 2) != 0x03 || h->pci->configRead8(kIOPCIConfigClassCode + 1) != 0x00)
		return false;
	IODeviceMemory *b0 = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	return b0 && consoleBase >= b0->getPhysicalAddress() && consoleBase < b0->getPhysicalAddress() + b0->getLength();
}

// output 0 resets the device (every output goes dark); another output only leaves its scanout
void virtioStop(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !g->common) return;
	if (h->head == 0) {
		IOLockLock(g->lock);
		bool again = g->stopped;
		g->stopped = true;                               // (vgPost: nothing more is queued)
		IOLockUnlock(g->lock);
		if (again) return;
		deviceOff(g);
		IOLockLock(g->lock);
		abandonAll(g);
		g->generation++;
		vg3dDeviceLost(g);                               // the surfaces' pages it was shown are unwired
		IOLockUnlock(g->lock);
	} else if (v) {
		ReqScanout s = {};
		s.h = vgHdr(SET_SCANOUT); s.scanout = v->index; s.id = 0;
		command(g, &s, sizeof s, sizeof(Hdr), OK_NODATA, "disable scanout");
	}
}

// Everything on the queues answered, the device goes to rest with its state. Work that takes longer than 5 s, or a device
// that doesn't offer it: the sleep is as before, and the state is lost.
static void park(VGPU *g)
{
	if (!g->pmcsr) return;
	IOLockLock(g->lock);
	uint64_t end;
	clock_interval_to_deadline(5000, kMillisecondScale, &end);
	g->parked = true;                                        // nothing new from here on
	g->parking = false;
	for (;;) {
		vgReap(g);
		uint32_t cq = 0;
		if (g->cqOK) {
			IOSimpleLockLock(g->cursorLock);
			uint32_t usedOff = (16u * g->cqSize + 6 + 2u * g->cqSize + 3) & ~3u;
			cq = (uint16_t)(g->cqAvail - *(volatile uint16_t *)(g->cqva + usedOff + 2));
			IOSimpleLockUnlock(g->cursorLock);
		}
		if (g->numFree == g->qsize && !cq) break;
		if (mach_absolute_time() >= end) {
			FB_LOG("virtio: sleep: %u descriptors still with the host after 5 s: its state will be lost", g->qsize - g->numFree);
			g->parked = false;
			break;
		}
		sleepShort(g, 1000);
	}
	ParkIO io = {g};
	if (g->parked && !parkDown(io, g->pmcsr)) {
		FB_LOG("virtio: sleep: the device does not go to D3: its state will be lost");
		g->parked = false;
	}
	IOLockWakeup(g->lock, &g->event, false);
	IOLockUnlock(g->lock);
}

// true: it woke with its state, and everything that waited goes on. False: it has to be set up from the start
static bool unpark(VGPU *g)
{
	if (!g->parked) return false;
	ParkIO io = {g};
	uint64_t queues[2] = {g->qpa, g->cqOK ? g->cqpa : 0};
	IOLockLock(g->lock);
	bool kept = parkUp(io, g->pmcsr, queues, 2);
	IOLockUnlock(g->lock);
	if (!kept) {
		FB_LOG("virtio: wake: the device promised to keep its state and has not (status 0x%x)", c8(g, C_STATUS));
		g->pmcsr = 0;                                    // no second try with the programs' 3D: they keep the machine awake
		vgAwake3D(g, 0);
		return false;
	}
	if (g->irqMode == VGPU_IRQ_MSI) vgSetQueueVector(g, 0);
	IOLockLock(g->lock);
	g->asleep = g->parked = false;                           // (together: who waited must not find it asleep)
	vgReap(g);
	IOLockWakeup(g->lock, &g->event, false);
	IOLockUnlock(g->lock);
	FB_LOG("virtio: wake: the device kept its state, 3D contexts go on");
	return true;
}

// A 3D context comes (1) or is gone (-1), or the device's promise has changed (0): sleep is refused while a sleep would
// take contexts away. The assertion holds against every kind of sleep but the ones for heat and an empty battery.
struct AwakeIO {
	VGPU *g;
	bool prevent(bool on)
	{
		IOPMrootDomain *rd = IOService::getPMRootDomain();
		const IOPMDriverAssertionLevel level = on ? kIOPMDriverAssertionLevelOn : kIOPMDriverAssertionLevelOff;
		if (!rd) return false;
		if (g->awakeId) return rd->setPMAssertionLevel(g->awakeId, level) == kIOReturnSuccess;
		g->awakeId = rd->createPMAssertion(kIOPMDriverAssertionCPUBit, level, g->pci, "net.anathema.fb.virtio-3d-lost-in-sleep");
		return g->awakeId != kIOPMUndefinedDriverAssertionID;
	}
	void say()
	{
		FB_LOG("virtio: no sleep while a program uses 3D: this virtual graphics card would lose the program's state (QEMU: "
		       "x-pcie-pm-no-soft-reset=on behind a pcie-root-port keeps it)");
	}
};

void vgAwake3D(VGPU *g, int change)
{
	AwakeIO io = {g};
	IOLockLock(g->awakeLock);
	if (change > 0) awakeTake(io, g->awake, g->pmcsr != 0);
	else if (change < 0) awakeDrop(io, g->awake, g->pmcsr != 0);
	else awakeSettle(io, g->awake, g->pmcsr != 0);
	IOLockUnlock(g->awakeLock);
}

// S3, each output in turn: nothing is sent from here on
void virtioSleep(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v) return;
	IOLockLock(g->wakeLock);
	const bool first = !g->asleep;
	IOLockLock(g->lock);
	g->asleep = true;
	g->parking = first && g->pmcsr;
	IOLockUnlock(g->lock);
	v->wakes = 0;
	// a refresh that had begun is through; one that waits for a resting device holds this lock until the wake
	if (!g->parked) {
		IOLockLock(v->modeLock);
		IOLockUnlock(v->modeLock);
	}
	if (first) park(g);
	IOLockUnlock(g->wakeLock);
}

// Unless the device kept its state (unpark), the host has forgotten everything: the first output to wake sets the device up, each one makes its resource again.
// The picture is still in our memory and goes out whole.
static bool wakeHead(FBHW *h, bool retry)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (!g || !v) return false;
	IOLockLock(g->wakeLock);
	bool ok = !g->stopped;
	if (retry && (!ok || !v->wakes)) { IOLockUnlock(g->wakeLock); return false; }     // asleep again, or stopped
	// macOS sets no mode after a wake, so without another try the screen stayed black until the next sleep
	v->wakes = retry ? v->wakes - 1 : ok ? 10 : 0;
	v->wokeAt = mach_absolute_time();
	if (ok && g->asleep && !(g->keptState = unpark(g))) {
		g->pci->setMemoryEnable(true);
		// (not at the wake itself: macOS is still giving out the addresses then)
		// The status is not asked first: an address that nothing answers at reads zeros as well as ones (QEMU after a wake).
		// anaPCIBack() itself writes only if the card is the same one and has no address.
		if (retry && g->back && anaPCIBack(g->back, g->pci, g->regBar, false))
			FB_LOG("virtio: the device had lost its addresses, written back");
		resetDevice(g);                                  // before the pages of what was on the queue are used again
		g->pci->setBusMasterEnable(true);
		IOLockLock(g->lock);
		abandonAll(g);
		g->generation++;
		vg3dDeviceLost(g);
		if (!retry) FB_LOG("virtio: every 3D context is gone: the device forgot them");
		g->parked = false;                               // who waited finds a new generation and gives up
		IOLockUnlock(g->lock);
		ok = bringUp(g, true, retry);
		IOLockLock(g->lock);
		g->asleep = !ok;                                 // still true: nothing is sent, so nobody waits for an answer
		g->stuck = g->silent = false;
		IOLockUnlock(g->lock);
		if (ok && !retry && g->back) {                   // the addresses may be others after a sleep
			anaPCIBackForget(g->back);
			anaPCIBack(g->back, g->pci, g->regBar, true);
		}
		if (ok) { v->wakes = 10; g->plugMissed = true; }  // for the mode below; a monitor may have come or gone meanwhile
		else if (!v->wakes) v->wakes = 1;                // never the end: nobody else would bring the picture back
		if (ok && g->virgl) vg3dDeviceUp(g);
		// whether it is up or not: their contexts are gone, and nobody may wait for the memory for good
		IOLockLock(g->lock);
		vgHoldMaps(g, false);
		IOLockUnlock(g->lock);
	}
	const uint32_t left = v->wakes;
	IOLockUnlock(g->wakeLock);
	if (!ok) return false;
	if (!g->keptState) createBlob(g, v);
	// a device that was set up again forgot the cursor resource too: the image goes up again
	if (g->cursorLock && v->stage) {
		IOSimpleLockLock(g->cursorLock);
		bool had = v->stagePending;
		if (!g->keptState) {
			had = had || v->cursorRes != 0;
			v->cursorRes = 0;
			v->shownOnDevice = false;
		}
		if (had) v->stagePending = true;
		IOSimpleLockUnlock(g->cursorLock);
		if (had && v->cursorCall) thread_call_enter(v->cursorCall);
	}
	ok = setMode(h, h->curMode, false);
	IOLockLock(g->wakeLock);
	if (ok && v->wakes == left) v->wakes = 0;                // (else it went to sleep meanwhile)
	IOLockUnlock(g->wakeLock);
	return ok;
}

bool virtioWake(FBHW *h) { return wakeHead(h, false); }

// from the refresh: once a second, ten times, then every five seconds for as long as the device is away
static void wakeAgain(FBHW *h)
{
	VHead *v = headOf(h);
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - v->wokeAt, &ns);
	const uint32_t before = v->wakes;
	if (ns < (before > 1 ? 1000000000ull : 5000000000ull)) return;
	if (wakeHead(h, true)) FB_LOG("virtio: output %u: the device is back", v->index);
	else if (before == 2 && v->wakes == 1) FB_LOG("virtio: output %u: the device did not come back, still asked", v->index);
}

// from the refresh, once a second: a device that lost its power or was reset while the machine ran has forgotten everything, answers
// nothing and says nothing. Its status byte tells: ours has DRIVER_OK, a reset one is 0, one that is not there reads all ones.
static bool statusLost(VGPU *g) { const uint8_t s = c8(g, C_STATUS); return s == 0xff || !(s & ST_DRIVER_OK); }

static void lookLost(VGPU *g)
{
	if (!g || g->asleep || g->stopped) return;
	uint64_t ns = 0;
	const uint64_t now = mach_absolute_time();
	absolutetime_to_nanoseconds(now - g->lookedAt, &ns);
	if (ns < 1000000000ull || !IOLockTryLock(g->wakeLock)) return;   // (taken: it goes to sleep or is being set up)
	g->lookedAt = now;
	if (!g->asleep && !g->stopped && statusLost(g) && statusLost(g)) {
		if (g->losses++ < 8) FB_LOG("virtio: the device is gone or was reset (status %02x), asked again every second", c8(g, C_STATUS));
		IOLockLock(g->lock);
		g->asleep = true;                                // nothing is sent, nobody waits for an answer
		IOLockUnlock(g->lock);
		for (VHead *v : g->heads) if (v) { v->wakes = 10; v->wokeAt = now; }
	}
	IOLockUnlock(g->wakeLock);
}

void virtioFree(FBHW *h)
{
	VGPU *g = (VGPU *)h->virt;
	VHead *v = headOf(h);
	if (g && g->refs == 1 && !g->stopped) deviceOff(g);      // a start that failed has no stop
	if (v) {
		if (g && v->index < 16 && g->heads[v->index] == v) g->heads[v->index] = nullptr;
		if (g && g->lock && g->inflight) {
			// a flip the host has not answered yet still names this output
			IOLockLock(g->lock);
			for (uint32_t i = 0; i < QMAX; i++)
				if (g->inflight[i] && g->inflight[i]->flipHead == v) g->inflight[i]->flipHead = nullptr;
			IOLockUnlock(g->lock);
		}
		if (v->cursorCall) {
			thread_call_cancel_wait(v->cursorCall);
			thread_call_free(v->cursorCall);
		}
		if (v->hideCall) {
			thread_call_cancel_wait(v->hideCall);
			thread_call_free(v->hideCall);
		}
		if (v->stage) IOFree(v->stage, CURSOR_DIM * CURSOR_DIM * 4);
		vgDmaFree(v->cursorMem);
		vgDmaFree(v->fbmem);
		if (v->shadow) IOFreePageable(v->shadow, (vm_size_t)v->shadowLen);
		if (v->modeLock) IOLockFree(v->modeLock);
		IODelete(v, VHead, 1);
		h->vhead = nullptr;
	}
	if (!g) return;
	h->virt = nullptr;
	if (--g->refs) return;
	for (int i = 0; i < 6; i++) OSSafeReleaseNULL(g->bar[i]);
	if (g->lock) {
		IOLockLock(g->lock);
		abandonAll(g);
		while (VReq *r = g->freeReqs) {
			g->freeReqs = r->nextFree;
			vgDmaFree(r->mem);
			IODelete(r, VReq, 1);
		}
		IOLockUnlock(g->lock);
	}
	if (g->inflight) IODelete(g->inflight, VReq *, QMAX);
	if (g->holes) IODelete(g->holes, VGPU::Hole, VGPU_MAX_HOLES);
	vgDmaFree(g->qmem);
	vgDmaFree(g->cqmem);
	if (g->cursorLock) IOSimpleLockFree(g->cursorLock);
	if (g->lock) IOLockFree(g->lock);
	if (g->wakeLock) IOLockFree(g->wakeLock);
	if (g->importLock) IOLockFree(g->importLock);
	if (g->awakeId) IOService::getPMRootDomain()->releasePMAssertion(g->awakeId);
	if (g->awakeLock) IOLockFree(g->awakeLock);
	if (g->shares) IODelete(g->shares, VGPU::SyncShare, 4096);
	if (g->blobAt) IODelete(g->blobAt, VGPU::VBlobAt, 1024);
	if (g->back) IODelete(g->back, AnaPCIBack, 1);
	IODelete(g, VGPU, 1);
}
