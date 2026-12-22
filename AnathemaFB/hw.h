// AnathemaFB hardware layer: what the IOFramebuffer side (AnathemaFB.cpp) needs from a display engine.
// Three backends: Intel Gen7.5 (Haswell) and Gen9 (Skylake, Kaby Lake, Coffee Lake, Comet Lake) in hw_intel.cpp,
// QEMU's stdvga (Bochs DISPI) in hw_bochs.cpp, which exists so the framework can be exercised in a VM, and
// virtio-gpu in hw_virtio.cpp (VMs: mode changes, later display-change events and more displays).
// Written from Intel's public PRMs, QEMU's documented stdvga interface and the VIRTIO 1.2 specification. No GPL code.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>

#define FB_LOG(fmt, ...) IOLog("AnathemaFB: " fmt "\n", ##__VA_ARGS__)

enum FBKind { kFBNone = 0, kFBBochs, kFBIntelHSW, kFBIntelGen9, kFBVirtio, kFBGop };

// a display mode: the timing the link runs at, plus the source size scanned out of memory. For a scaled mode
// (src smaller than active) the pipe's panel fitter / scaler stretches the source to the native timing.
struct FBMode {
	uint32_t srcW, srcH;           // framebuffer size
	uint32_t pclkKHz;              // pixel clock of the timing
	uint16_t hActive, hBlank, hSyncOff, hSyncW;
	uint16_t vActive, vBlank, vSyncOff, vSyncW;
	uint8_t  hSyncPos, vSyncPos;   // sync polarity, 1 = positive
	uint8_t  scaled;               // 1: src != active, needs the pipe scaler
	uint8_t  preferred;            // 1: EDID preferred / boot mode
	uint32_t refreshMilliHz() const {
		uint64_t t = (uint64_t)(hActive + hBlank) * (vActive + vBlank);
		return t ? (uint32_t)((uint64_t)pclkKHz * 1000000ULL / t) : 60000;
	}
};

#define FB_MAX_MODES 40
#define FB_CURSOR_DIM 64

struct FBHW {
	FBKind kind;
	IOPCIDevice *pci;
	uint16_t deviceID;

	// MMIO registers (Intel: GTTMMADR / BAR0, Bochs: the MMIO BAR / BAR2)
	IOMemoryMap *mmioMap;
	volatile uint8_t *mmio;
	uint64_t mmioLen;

	// CPU-visible window the scanout surface lives in (Intel: GMADR / BAR2, Bochs: VRAM / BAR0)
	IOPhysicalAddress apertureBase;
	uint64_t apertureLen;
	IOMemoryMap *apertureMap;      // mapped on demand (clearing the screen on a mode change)

	// scanout surface inside the aperture: offset, and how many bytes from there we may use
	uint64_t surfOffset;
	uint64_t surfMax;
	uint32_t stride;               // bytes per row of the current mode

	// current output
	int pipe;                      // Intel: 0..2 (A..C)
	int trans;                     // Intel: transcoder 0..2, or 3 for EDP
	int ddi;                       // Intel: DDI port 0..4 (A..E)
	int ddiMode;                   // Intel: TRANS_DDI_FUNC_CTL mode field (0 HDMI, 1 DVI, 2 DP SST, 3 DP MST, 4 FDI)
	FBMode native;                 // the timing the firmware left running (Intel) / the boot mode

	// EDID (up to 2 blocks)
	uint8_t edid[256];
	uint32_t edidLen;

	// modes offered, index + 1 = IODisplayModeID
	FBMode modes[FB_MAX_MODES];
	uint32_t modeCount;
	uint32_t curMode;              // index

	// hardware cursor (Intel): 64x64 ARGB buffer bound into the GGTT
	bool hwCursor;
	IOBufferMemoryDescriptor *curBuf;
	volatile uint32_t *curPixels;
	uint32_t curGGTT;              // graphics address of the buffer
	bool curVisible;

	uint32_t flags;                // anfb boot-arg bits
	void *virt;                    // virtio: device state, shared by every output (hw_virtio.cpp)
	void *vhead;                   // virtio: this output's state
	uint32_t head;                 // virtio: the output (scanout) this framebuffer shows
};

enum { kANFBEnable = 1, kANFBScaled = 2, kANFBNoCursor = 4, kANFBVerbose = 8, kANFBSleep = 16 };

// virtio-gpu's 3D side (VIRGL, contexts, blobs, the AnathemaVirtGPU user client): on where the device offers VIRGL;
// boot-arg anvgpu3d=0 drives it as a display only, whatever the host offers (probe_policy.h, fb3DWay)
bool anvgpu3dOn(bool offered);

static inline uint32_t rd32(FBHW *h, uint32_t off) { return *(volatile uint32_t *)(h->mmio + off); }
static inline void wr32(FBHW *h, uint32_t off, uint32_t v) { *(volatile uint32_t *)(h->mmio + off) = v; }
static inline uint16_t rd16(FBHW *h, uint32_t off) { return *(volatile uint16_t *)(h->mmio + off); }
static inline void wr16(FBHW *h, uint32_t off, uint16_t v) { *(volatile uint16_t *)(h->mmio + off) = v; }

// edid.cpp
bool edidValid(const uint8_t *e);
bool edidMake(const FBMode &m, uint32_t mmW, uint32_t mmH, uint8_t *e);   // 128 bytes for a screen nothing else describes
uint32_t edidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max, FBMode *preferred);
void addStdModes(FBHW *h, const FBMode &native, bool scaledOnly, uint32_t maxW, uint32_t maxH, uint64_t maxBytes);

// hw_bochs.cpp
bool bochsProbe(FBHW *h);
bool bochsStart(FBHW *h);
bool bochsSetMode(FBHW *h, uint32_t idx);
bool bochsWake(FBHW *h);

// hw_gop.cpp
bool gopProbe(FBHW *h);           // the firmware's screen as it is: one mode, no registers

// hw_virtio.cpp
bool virtioProbe(FBHW *h);
uint32_t virtioScanouts(FBHW *h);
bool virtioAttachHead(FBHW *h, FBHW *primary, uint32_t index);
bool virtioStart(FBHW *h);
bool virtioSetMode(FBHW *h, uint32_t idx);
uint32_t virtioStride(uint32_t width);
bool virtioFlush(FBHW *h);
bool virtioRefresh(FBHW *h);
bool virtioOwnsConsole(FBHW *h, uint64_t consoleBase);
IOMemoryDescriptor *virtioScanoutMemory(FBHW *h);                 // the output's framebuffer pages (not retained)
void virtioServer(FBHW *h, const void *task);                      // the task that has the framebuffer open
bool virtioSurfaceBusy(FBHW *h, uint32_t sid, uint64_t *mark);      // "AnathemaFBSurfaceBusy" (ANVGPU_TWIN_BUSY marks, AnaBusyMarks.h)
IOReturn virtioPipeShow(FBHW *h, void *frame);                     // a VPipeFrame from the display pipe: flip to it
void virtioPipeCopy(FBHW *h);
bool virtioPipeDone(FBHW *h, uint64_t seq);                         // the host has taken that flip
void virtioCollect(FBHW *h);                                        // surface blobs idle for 1 s let go
void virtioPipeRelease(FBHW *h);                                    // the pipe stopped: the framebuffer again
void virtioHostVisible(FBHW *h, uint64_t *base, uint64_t *len);     // the host-visible region (physical)
bool virtioCursorImage(FBHW *h, const uint32_t *argb64x64, uint32_t hotX, uint32_t hotY);   // spin-lock safe
void virtioCursorHide(FBHW *h);                                                          // spin-lock safe
void virtioCursorState(FBHW *h, int32_t x, int32_t y, bool visible);                     // spin-lock safe
void virtioStop(FBHW *h);
void virtioSleep(FBHW *h);
bool virtioWake(FBHW *h);
void virtioFree(FBHW *h);

// hw_intel.cpp
FBKind intelKind(uint16_t did);
bool intelProbe(FBHW *h);          // reads what the firmware left running; false = leave it to IONDRV
bool intelStart(FBHW *h);          // EDID, mode list, cursor buffer
bool intelSetMode(FBHW *h, uint32_t idx);
bool intelCursorImage(FBHW *h, const uint32_t *argb64x64);
void intelCursorState(FBHW *h, int32_t x, int32_t y, bool visible);
void intelStop(FBHW *h);

// shared helpers (AnathemaFB.cpp)
bool fbMapBar(FBHW *h, uint32_t barReg, IOMemoryMap **map, volatile uint8_t **va, IOPhysicalAddress *pa, uint64_t *len);
void fbClearSurface(FBHW *h, uint64_t bytes);
