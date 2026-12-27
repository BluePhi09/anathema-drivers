// virtio-gpu device state shared by the 2D framebuffer side (hw_virtio.cpp) and the 3D side (virtgpu3d.cpp).
// Written from the OASIS VIRTIO 1.2 specification: 4.1 (PCI transport), 2.7 (split virtqueues), 5.7 (GPU device).
// No GPL code.
#pragma once
#include "hw.h"
#include "AnaBusyMarks.h"
#include "virtio_awake.h"
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOFilterInterruptEventSource.h>

namespace vgpu {
// command and response types (5.7.6.7)
enum : uint32_t {
	GET_DISPLAY_INFO = 0x0100, RES_CREATE_2D = 0x0101, RES_UNREF = 0x0102, SET_SCANOUT = 0x0103,
	RES_FLUSH = 0x0104, XFER_TO_HOST_2D = 0x0105, RES_ATTACH = 0x0106, RES_DETACH = 0x0107,
	GET_CAPSET_INFO = 0x0108, GET_CAPSET = 0x0109, GET_EDID = 0x010a, RES_CREATE_BLOB = 0x010c,
	SET_SCANOUT_BLOB = 0x010d,
	CTX_CREATE = 0x0200, CTX_DESTROY = 0x0201, CTX_ATTACH = 0x0202, CTX_DETACH = 0x0203, SUBMIT_3D = 0x0207,
	RES_MAP_BLOB = 0x0208, RES_UNMAP_BLOB = 0x0209,
	UPDATE_CURSOR = 0x0300, MOVE_CURSOR = 0x0301,
	OK_NODATA = 0x1100, OK_DISPLAY_INFO = 0x1101, OK_CAPSET_INFO = 0x1102, OK_CAPSET = 0x1103, OK_EDID = 0x1104,
	OK_MAP_INFO = 0x1106,
	ERR_UNSPEC = 0x1200, ERR_RESOURCE_ID = 0x1203,
};
enum { FLAG_FENCE = 1, FLAG_RING_IDX = 2 };
// device features (5.7.3)
enum { F_VIRGL = 0, F_EDID = 1, F_BLOB = 3, F_CONTEXT_INIT = 4 };
enum { BLOB_MEM_GUEST = 1, BLOB_MEM_HOST3D = 2, BLOB_MEM_HOST3D_GUEST = 3 };
enum { MAP_CACHE_MASK = 0x0f, MAP_CACHE_NONE = 0, MAP_CACHE_CACHED = 1, MAP_CACHE_UNCACHED = 2, MAP_CACHE_WC = 3 };
enum { SHM_HOST_VISIBLE = 1 };

struct Hdr { uint32_t type, flags; uint64_t fence; uint32_t ctx; uint8_t ring, pad[3]; } __attribute__((packed));
struct Rect { uint32_t x, y, w, h; } __attribute__((packed));
struct MemEntry { uint64_t addr; uint32_t len, pad; } __attribute__((packed));
} // namespace vgpu

struct VReq;
struct VCtx;
struct VHead;
struct VKept;
struct VSync;

enum { VGPU_MAX_CAPSETS = 16, VGPU_MAX_HOLES = 1024 };
enum { VGPU_IRQ_POLL = 0, VGPU_IRQ_INTX = 1, VGPU_IRQ_MSI = 2 };

struct VGPU {
	IOPCIDevice *pci;
	IOMemoryMap *bar[6];
	volatile uint8_t *common, *notify, *devcfg, *isr;
	uint32_t notifyMul;
	uint64_t notifyRoom;             // bytes of the BAR from notify on
	uint32_t notifyOff;              // the control queue's doorbell, from notify (checked against notifyRoom)
	bool edid, blob, virgl, ctxInit, indirect;
	uint32_t scanouts;

	// the control queue: descriptors at 0, the driver ring after them, the device ring on the next page boundary
	IOBufferMemoryDescriptor *qmem;
	uint8_t *qva;
	uint64_t qpa;
	uint16_t qsize, availIdx, usedIdx, freeHead, numFree;
	uint32_t availOff, usedOff;
	VReq **inflight;                 // by the head descriptor of each chain on the queue
	VReq *freeReqs;                  // request pages ready for use
	uint32_t reqCount;               // request pages allocated (each one page)
	IOLock *lock;                    // the queue, the request pool, contexts, fences, sync values, the hostmem map
	uint32_t event;                  // its address: what waiters sleep on (anything completed, descriptors freed)
	uint32_t generation;             // bumped each time the device is set up again (S3): older contexts are gone

	// interrupts: the used ring is reaped by the interrupt's action; waiters also poll on a short deadline
	IOWorkLoop *wl;
	IOFilterInterruptEventSource *irq;
	int irqMode;
	uint64_t irqCount;

	volatile SInt32 nextRes;
	uint32_t refs;                   // framebuffers sharing this device
	bool asleep;                     // S3: the device is off until the first output wakes it (written under lock too)
	bool stopped;                    // output 0 stopped: the device is reset for good (under lock)
	uint8_t pmcsr;                   // the power register of a device that keeps its state over a sleep (virtio_park.h), or 0
	bool parking;                    // asleep, but on its way to rest with its state: what is sent still goes out (under lock)
	bool parked;                     // it rests with its state: whoever has something to send waits (under lock)
	bool keptState;                  // the last wake found the state still there
	struct AnaPCIBack *back;         // its config space as it was while it ran (shared/pci_back.h)
	uint8_t regBar;                  // the config register of the BAR with the common registers
	uint64_t lookedAt;               // when its status was last looked at, and how often it was lost (under wakeLock)
	uint32_t losses;
	struct VHostMap { IOMemoryDescriptor *md; VHostMap *next; } *hostMaps;   // host blobs programs may have mapped (under lock)
	bool mapsHeld;                   // their mappings are held: the device's memory is not there (under lock; virtio_park.h)
	IOLock *wakeLock;
	IOLock *awakeLock;               // for the two below; taken last, the kernel is called with it held
	AwakeHold awake;                 // 3D contexts, and whether they keep the machine awake (virtio_awake.h)
	uint64_t awakeId;                // the kernel's assertion against sleep, 0 before the first
	struct DisplayOne { vgpu::Rect r; uint32_t enabled, flags; } __attribute__((packed)) display[16];
	uint64_t plugAt;                 // output 0's last look for a display change, and how many there were
	volatile uint32_t plugGen;
	bool plugMissed;                 // one was seen, but the question about it had no answer
	VHead *heads[16];                // the outputs that have a framebuffer, by scanout index
	void *scanoutOwner[16];          // the 3D connection showing its own blob on that output (direct scanout)

	// 3D
	uint32_t numCapsets;
	struct { uint32_t id, maxVer, maxSize; } capsets[VGPU_MAX_CAPSETS];
	uint64_t shmPhys, shmLen;        // the host-visible region (shared memory id 1), 0 when there is none
	uint64_t nextFence;
	uint32_t timelineFence;          // the last fence number used on the device's own timeline (no ring; vgPost)
	bool testLostFence;              // boot-arg anfb_lostfence=1 (a test)
	uint32_t fenceChains;            // chains on the queue for fenced submissions (fenceLimit)
	uint32_t strandedChains;         // of those, ones whose context is closed (the host may never answer them)
	volatile SInt32 nextCtx;
	volatile SInt64 nextConn;        // connection ids (kept ranges are owned by id, never by a reusable pointer)
	struct Hole { uint64_t off, len; } *holes;   // free parts of the host-visible region, sorted, merged
	uint32_t holeCount;
	uint64_t quarantined;            // bytes of the region held back (VKept): a task may still map them
	VKept *kept;                     // those ranges (virtgpu3d.cpp)
	void *service;                   // the AnathemaVirtGPU nub, when published
	// what the screen side does (ANVGPU_PARAM_*_FLUSHES): desktop refreshes sent to the host, direct-scanout flushes
	volatile uint64_t screenFlushes, scanoutFlushes;
	// the cursor queue (5.7.6.10): a few fixed request slots, no interrupt, reaped as it goes; under cursorLock (a
	// spin lock: IOFramebuffer moves the cursor holding its own spin lock)
	IOBufferMemoryDescriptor *cqmem;
	uint8_t *cqva;
	uint64_t cqpa;
	uint16_t cqSize, cqSlots, cqAvail, cqUsed, cqNext;
	uint32_t cqNotifyOff;
	uint32_t cqBusy;                 // slots the device has not answered yet
	bool cqOK;
	IOSimpleLock *cursorLock;
	struct SyncShare { uint64_t lo, hi; VSync *s; } *shares;   // exported syncs, sorted by token (under lock)
	uint32_t shareCount;
	bool scanoutShown;               // the host's display shows direct-scanout blobs (boot-arg anfb_scanout=1, which
	                                 // the loader sets from Anthem's fw_cfg entry opt/anthem/scanout)
	int32_t pipeFlip;                // the display pipe shows blob-backed IOSurfaces by scanout: 1 yes, 0 no (copies),
	                                 // -1 where scanoutShown (boot-arg anapipeflip overrides)
	struct VBlobAt { uint64_t off, len; uint32_t res; } *blobAt;  // host blobs mapped in the host-visible region
	uint32_t blobAtN;                //   (under lock)
	uint64_t guestWired;             // guest blob pages wired for the device (under lock)
	struct VGuestAccount *accounts;  // which programs they are for (under lock; guest_account.h)
	// guest pages of blobs the device has not answered for (under lock): wired and counted until it does, or is reset
	struct VHeld { IOMemoryDescriptor *md; uint64_t len; uint32_t res; VGuestAccount *account; VHeld *next; bool import; } *held;
	IOLock *importLock;              // one program's memory is wired and looked at at a time (no other lock is held then)
	uint64_t heldAsked;              // when it last left that question unanswered
	uint32_t heldPause;              // seconds from then to the next question (askAgainIn)
	struct VSurfBlob { OSObject *surface; IOMemoryDescriptor *md; uint32_t res; uint64_t len, used;
	                   bool onScreen; uint64_t pendingSeq; } surfBlobs[8];
	                 // onScreen: what an output shows; pendingSeq: was shown, until that flip's flush is answered
	                                 // the display pipe's IOSurfaces as guest blobs (under lock; vgSurfaceBlob)
	bool guestScanoutOff;            // the device refused to scan out a guest blob: the pipe copies
	uint64_t flipSeq;                // display flips sent (each one's flush is fenced)
	// ANVGPU_SURFACE_TWIN, under lock: surfaces the host takes from a host blob (res, from offset, stride bytes a row).
	// stale: the twin is over, but the surface's pages do not hold the picture yet. shownSids: what the pipe showed lately
	struct VTwin { uint32_t sid, res, stride; uint64_t offset, need; bool stale; } twins[4];
	struct { uint32_t sid; uint64_t at; } shownSids[8];
	uint32_t shownNext;
	bool twinsOff;                   // the host refused one: none on this boot
	AnaBusyMarks busy;               // ANVGPU_TWIN_BUSY marks (under lock)
	const void *volatile server;     // the task that has the framebuffer open
	IOService *marks;                // AnathemaDisplayMarks, without a 3D side
	bool flipsOff;                   // the host left a flip unanswered (vgPipeDone): the pipe copies on this boot
	bool stuck;                      // the queue is full and nothing comes back (vgPost; cleared by any answer)
	bool silent;                     // a command was waited for in vain: the next ones wait less (cleared by any answer)
	uint64_t triedAt;                // when a frame was last sent into that silence
	bool guestBlobOK;                // the host scans out guest-memory blobs (boot-arg anfb_guestblob=1, from Anthem)
};
enum { SURF_BLOBS = 8 };

// the queue (hw_virtio.cpp). A request page: the request, an indirect descriptor table (long requests), the response.
enum { REQ_INLINE = 768, IND_OFF = 768, IND_MAX = 80, RESP_OFF = 2048, RESP_MAX = 2048 };
// Fenced 3D submissions may hold this many chains at once (the rest of the queue stays for the display and control),
// and one context this many. A fenced request comes back only when its timeline reaches it (VIRTIO 1.2 5.7.6.7), and
// some never do: a fence on a ring no Venus queue was bound to makes the host's renderer drop the whole context
// (virglrenderer's vkr_context_submit_fence refuses the ring, the render server's context loop ends), and from then
// on every fenced request of that context stays on the queue, also after CTX_DESTROY (anvgpu-ring-test: the first
// connection's request was still out when the second connection closed). Such chains are counted, never reused.
enum { FENCE_MAX_PER_CTX = 64 };
enum { K_SYNC = 0, K_ASYNC = 1, K_FENCE = 2 };

struct VFence {
	VCtx *ctx;
	uint32_t ring;
	uint64_t id;
	uint32_t nsig;
	struct VSync **sig;
	uint64_t *val;
	struct VRes **busy;              // resources whose last fence this is (released here)
	uint32_t nbusy;
};

struct VReq {
	VReq *nextFree;
	IOBufferMemoryDescriptor *mem;   // one page: the request at 0 (up to REQ_INLINE bytes), the response at RESP_OFF
	uint8_t *va;
	uint64_t pa;
	uint32_t reqLen, respLen;
	IOBufferMemoryDescriptor *extra; // more device-readable data after the request (command streams, memory entries)
	uint64_t extraLen;
	uint8_t kind;
	bool done;
	uint16_t ndesc;                  // ring descriptors the chain took
	uint32_t respType;
	VFence *fence;
	struct VHead *flipHead;          // a display flip's fenced flush: its answer means the host has taken it
	uint64_t flipSeq;
};

struct VCtx {
	uint32_t id, refs, gen;
	uint32_t pending;                // fenced submissions on the queue
	bool lost, destroyed;
	uint64_t ringDone[64];
	uint64_t fencesDone, errors;
	struct VGPU *g;
	struct VGuestAccount *account;   // its program's, kept until the last fence is back
};

struct VSync {
	uint32_t refs;
	uint64_t value;
	bool exported;                   // has a token in g->shares (ANVGPU_SYNC_EXPORT): never goes back
	uint64_t tokLo, tokHi;
	struct VGPU *g;                  // whose share table holds it (when exported)
};

struct VRes {
	uint32_t refs;                   // the handle, and each fence that keeps it busy
	uint32_t id;                     // device resource id
	uint32_t ring;
	uint64_t busyFence;              // the last fence whose submission named it (0: idle)
	VCtx *busyCtx;
};

// queue primitives, under g->lock unless said
VReq *vgReqGet(VGPU *g);                                                  // waits for a free page; nullptr: none in 2 s
void vgReqPut(VGPU *g, VReq *r);
bool vgPost(VGPU *g, VReq *r);                                            // waits for free descriptors
void vgAwake(VGPU *g);                            // waits while the device rests with its state (S3)
bool vgWait(VGPU *g, VReq *r, uint32_t ms);                               // false: timed out (r is then orphaned)
void vgReap(VGPU *g);
// one command, waited for (takes the lock itself); the response is copied to out (respLen bytes). gotType: the response's
// type, 0: none (the device may still carry it out), ~0: it was not queued
bool vgCommand(VGPU *g, const void *req, uint32_t reqLen, uint32_t respLen, uint32_t want, const char *what,
               void *out = nullptr, IOBufferMemoryDescriptor *extra = nullptr, uint64_t extraLen = 0,
               uint32_t *gotType = nullptr);
vgpu::Hdr vgHdr(uint32_t type, uint32_t ctx = 0);
uint32_t vgNewResourceId(VGPU *g);
IOBufferMemoryDescriptor *vgDmaAlloc(uint64_t len, uint8_t **va, uint64_t *pa);
void vgDmaFree(IOBufferMemoryDescriptor *&m);

// direct scanout (hw_virtio.cpp): an output shows a 3D client's blob resource instead of its framebuffer. show
// sets the scanout when anything changed and flushes; release gives the output back to its framebuffer (if res is
// still what it shows). Both take the output's mode lock and wait for their commands.
struct VScanout { uint32_t res, width, height, format, stride, offset; };
IOReturn vgScanoutShow(VGPU *g, uint32_t index, const VScanout &s);
void vgScanoutRelease(VGPU *g, uint32_t index, uint32_t res);
// the display pipe (AnathemaGA) showing a plane-0 IOSurface whose pixels are a blob: by its binding (sid, surface) or
// by where its pages are (pa, contiguous for need bytes). vgPipeLookup (virtgpu3d.cpp) fills res and offset of s,
// under g->lock, called with the output's mode lock held.
struct VPipeFrame { uint64_t pa, need; uint32_t sid, w, h, stride, format; OSObject *surface;
                    IOMemoryDescriptor *md; uint64_t mdOffset; uint64_t seq; };   // seq (out): the flip's number   // md: the surface's pages, mdOffset: its base offset
bool vgSurfaceBlob(VGPU *g, const VPipeFrame &f, VScanout *s);           // the surface's pages as a guest blob
void vgSurfaceBlobRefused(VGPU *g, uint32_t res);
bool vgPipeLookup(VGPU *g, const VPipeFrame &f, VScanout *s);
enum { TWIN_NONE, TWIN_SHOW, TWIN_STALE };
int vgTwinLookup(VGPU *g, const VPipeFrame &f, VScanout *s);          // TWIN_*; notes that the surface is shown
void vgTwinRefused(VGPU *g, uint32_t sid);
void vgMarksPublish(IOService *fb, VGPU *g);                       // the service that takes busy marks where there is no 3D side
void vgMarksUnpublish(VGPU *g);
bool vgSurfaceBusy(VGPU *g, uint32_t sid, uint64_t *mark);          // the server's GPU still draws into it (AnathemaFBSurfaceBusy)
IOReturn vgPipeShow(VGPU *g, uint32_t index, VPipeFrame &f);
bool vgPipeDone(VGPU *g, uint32_t index, uint64_t seq);              // the host has taken flip seq
void vgSurfaceBlobsOffScreen(VGPU *g);                                // (under lock) no output shows them
void vgSurfaceBlobsFlipped(VGPU *g, uint32_t res, uint64_t seq);      // (under lock) res is now shown
void vgSurfaceBlobsFlipDone(VGPU *g, uint64_t seq);                   // (under lock)
void vgSurfaceBlobCollect(VGPU *g);                                   // unpin surfaces idle for 1 s
void vgPipeRelease(VGPU *g, uint32_t index);

// the 3D side (virtgpu3d.cpp)
void vg3dDeviceUp(VGPU *g);                                               // capsets, after every bring-up
void vg3dComplete(VGPU *g, VReq *r);                                      // a fenced request is done (under lock)
void vg3dPublish(IOService *fb, VGPU *g);                                 // the user-visible service
void vg3dUnpublish(VGPU *g);
void vg3dDeviceLost(VGPU *g);                                             // S3: every context is gone
void vgAwake3D(VGPU *g, int change);                                      // a 3D context comes (1) or is gone (-1): may the machine sleep?
void vgHoldMaps(VGPU *g, bool hold);                                      // programs that touch a mapped host blob wait, over a sleep (under g->lock)
