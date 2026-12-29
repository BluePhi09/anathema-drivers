// AnathemaFB hardware layer: what the IOFramebuffer side (AnathemaFB.cpp) needs from a display engine.
// Three backends: Intel Gen7.5 (Haswell) and Gen9 (Skylake, Kaby Lake, Coffee Lake, Comet Lake) in hw_intel.cpp,
// QEMU's stdvga (Bochs DISPI) in hw_bochs.cpp, which exists so the framework can be exercised in a VM, and
// virtio-gpu in hw_virtio.cpp (VMs: mode changes, later display-change events and more displays).
// Written from Intel's public PRMs, QEMU's documented stdvga interface and the VIRTIO 1.2 specification, except idisp (the
// Intel mode sets), which is ported from MIT-licensed files of Linux's i915 driver as OpenBSD carries them: notice in
// idisp.cpp, list in THIRD_PARTY.md. No GPL code.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>

#define FB_LOG(fmt, ...) IOLog("AnathemaFB: " fmt "\n", ##__VA_ARGS__)

enum FBKind { kFBNone = 0, kFBBochs, kFBIntelHSW, kFBIntelGen9, kFBVirtio, kFBSvga, kFBAmd };

#include "fbmode.h"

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

	// EDID (Intel: up to 4 blocks, the others 2)
	uint8_t edid[512];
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
	bool powerStays;               // Radeon: the chip keeps its power, mode and memory while macOS sleeps (shared/radeon_sleep.h)
	bool powerGoes;                // Radeon: it is off meanwhile (radeonsleep=3). The panel comes back only if the firmware lights it (amdWake)
	void *intel;                   // Intel: the display unit's state (hw_intel.cpp)
	void *virt;                    // virtio: device state, shared by every output (hw_virtio.cpp)
	void *vhead;                   // virtio: this output's state
	IOLock *bochsLock;             // Bochs: the mode registers, between a mode set, sleep and the look every 2 s
	bool bochsUp;                  // not asleep
	uint32_t bochsLost;            // how often the card had lost its mode
	bool bochsDark;                // woke without the card: what its memory still shows is from before the screen was locked
	struct AnaPCIBack *bochsBack;  // its config space as it was while the card ran (shared/pci_back.h), may be missing
	void *svga;                    // VMware: the card's state (hw_svga.cpp)
	void *svga3d;                  // its 3D side (svga3d.cpp), null unless the boot argument turned it on
	void *amd;                     // AMD: the panel (hw_amd.cpp)
	uint32_t defMode;              // index of the mode offered as the default (VMware: the size asked for last)
	uint32_t head;                 // virtio, Intel: the output this framebuffer shows
};

enum { kANFBEnable = 1, kANFBScaled = 2, kANFBNoCursor = 4, kANFBVerbose = 8, kANFBSleep = 16,
       kANFBModes = 32,                // Haswell: real mode sets (idisp); without it the firmware's timing stays
       kANFBGen9Off = 64,              // Gen9: the output goes off while the display sleeps, and is started if the firmware left none
       kANFBGen9Take = 128 };          // Gen9: the firmware's picture gives way to modes of our own (two outputs, hot plug)

// virtio-gpu's 3D side (VIRGL, contexts, blobs, the AnathemaVirtGPU user client): on where the device offers VIRGL;
// boot-arg anvgpu3d=0 drives it as a display only, whatever the host offers (probe_policy.h, fb3DWay)
bool anvgpu3dOn(bool offered);

static inline uint32_t rd32(FBHW *h, uint32_t off) { return *(volatile uint32_t *)(h->mmio + off); }
static inline void wr32(FBHW *h, uint32_t off, uint32_t v) { *(volatile uint32_t *)(h->mmio + off) = v; }
static inline uint16_t rd16(FBHW *h, uint32_t off) { return *(volatile uint16_t *)(h->mmio + off); }
static inline void wr16(FBHW *h, uint32_t off, uint16_t v) { *(volatile uint16_t *)(h->mmio + off) = v; }

// edid.cpp
bool edidValid(const uint8_t *e);
uint32_t edidModes(const uint8_t *e, uint32_t len, FBMode *out, uint32_t max, FBMode *preferred);
void addStdModes(FBHW *h, const FBMode &native, bool scaledOnly, uint32_t maxW, uint32_t maxH, uint64_t maxBytes);

// hw_bochs.cpp
bool bochsProbe(FBHW *h);
bool bochsStart(FBHW *h);
bool bochsSetMode(FBHW *h, uint32_t idx);
bool bochsWake(FBHW *h);
void bochsSleep(FBHW *h);
void bochsLook(FBHW *h);        // every kBochsLookMs, from the refresh timer
bool bochsAnswers(FBHW *h);     // the card is on the bus, with its addresses
void bochsStop(FBHW *h);
enum { kBochsLookMs = 2000 };

// hw_virtio.cpp
bool svgaProbe(FBHW *h);
bool svgaStart(FBHW *h);
bool svgaSetMode(FBHW *h, uint32_t idx);
void svgaSleep(FBHW *h);
bool svgaWake(FBHW *h);
bool svgaAnswers(FBHW *h);      // the card is on the bus, with its addresses
void svgaRefresh(FBHW *h, bool *sent);
bool svgaAskSize(FBHW *h, uint32_t w, uint32_t hh);
bool svgaOwnWatch(FBHW *h, bool on);
struct SvgaStats { uint64_t looks, frames, rects, pixels, us; };
void svgaStats(FBHW *h, SvgaStats *st);
struct AnaScanoutFrame;
IOReturn svgaFlipShow(FBHW *h, AnaScanoutFrame *f);               // the display pipe's frame; on the way to the screen when it returns
class IOService;
void svgaMarksPublish(IOService *fb, FBHW *h);                     // with the 3D side: "AnathemaFBSurfaceBusy" (AnaBusyMarks.h)
uint64_t svgaFrames(FBHW *h);                                      // frames of the display pipe that went to the screen
uint64_t svgaFramesChanged(FBHW *h);                               // of these, the ones that changed something on it
void svgaServer(FBHW *h, const void *task);                        // another WindowServer
bool svgaSurfaceBusy(FBHW *h, uint32_t sid, uint64_t *mark);
IOMemoryDescriptor *svgaFlipMemory(FBHW *h);                       // not retained
void svgaFlipPush(FBHW *h);                                        // the pipe has copied a frame into svgaFlipMemory's
void svgaStop(FBHW *h);
void svgaFree(FBHW *h);

bool virtioProbe(FBHW *h);
uint32_t virtioScanouts(FBHW *h);
bool virtioAttachHead(FBHW *h, FBHW *primary, uint32_t index);
bool virtioStart(FBHW *h);
bool virtioSetMode(FBHW *h, uint32_t idx);
uint32_t virtioStride(uint32_t width);
bool virtioFlush(FBHW *h);
bool virtioNoMonitor(FBHW *h);
const uint8_t *virtioEdidBlock(FBHW *h, uint32_t n);
bool virtioPlugLook(FBHW *h);                                       // from the refresh: ask virtioReplug
enum { kVPlugLater, kVPlugSame, kVPlugOut, kVPlugIn };
int virtioReplug(FBHW *h);                                          // under IOFramebuffer's lock
bool virtioRefresh(FBHW *h, bool *sent = nullptr);      // *sent: the framebuffer had changed and went out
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

// hw_amd.cpp: the firmware's picture on an AMD laptop's panel, and the display pipe's frames there
bool amdProbe(FBHW *h);
bool amdStart(FBHW *h);
void amdStop(FBHW *h);
void amdFree(FBHW *h);
bool amdSleep(FBHW *h, bool dark = false);     // dark: the PC sleeps and the chip's power goes. The answer: the lamp is off
bool amdWake(FBHW *h);
bool amdPower(FBHW *h, bool on);          // display sleep and back
bool amdRest(FBHW *h);                    // sleep with the chip's power on (powerStays)
bool amdRise(FBHW *h, bool lit);          // and back; lit: the display is to be on, too
IOMemoryDescriptor *amdFlipMemory(FBHW *h);                        // not retained; null: AnathemaRadeon gave no screens
IOReturn amdFlipShow(FBHW *h, AnaScanoutFrame *f);
bool amdFlipDone(FBHW *h, uint64_t seq);
void amdFlipPush(FBHW *h);                                         // the pipe has copied a frame into amdFlipMemory's
void amdFlipHome(FBHW *h);
void amdFlipServer(FBHW *h, bool gpu);                             // WindowServer: the display pipe draws, or software
uint32_t amdLook(FBHW *h);                                         // called again after so many ms

// hw_intel.cpp
FBKind intelKind(uint16_t did);
bool intelProbe(FBHW *h);          // reads what the firmware left running; false = leave it to IONDRV
bool intelStart(FBHW *h);          // EDID, mode list, cursor buffer
uint32_t intelHeads(FBHW *h);      // framebuffers this chip needs, known after the first one's intelStart
bool intelAttachHead(FBHW *h, FBHW *primary, uint32_t index);      // h uses primary's mappings and state: primary must outlive it
bool intelSetMode(FBHW *h, uint32_t idx);
bool intelCursorImage(FBHW *h, const uint32_t *argb64x64);
void intelCursorState(FBHW *h, int32_t x, int32_t y, bool visible);
struct AnaRamp;
int intelColour(FBHW *h, const AnaRamp *t, bool all);      // macOS's colour table into the chip, null: none (IntelColour::kTaken...)
void intelStop(FBHW *h);
void intelFree(FBHW *h);
bool intelSetsModes(FBHW *h);      // real mode sets, power and interrupts (Haswell with an external monitor)
bool intelPower(FBHW *h, bool on);
struct PanelIO intelPanelIO(FBHW *h);  // the display registers, for the panel's light (panel_light.h)
bool intelWake(FBHW *h);          // intelPower(on) out of a system sleep
bool intelInterrupts(FBHW *h);    // a vertical blank from the chip; hot plug only with real mode sets
bool intelSwitches(FBHW *h);      // Gen9 with kANFBGen9Off: only the output's power, at the firmware's timing
bool intelDark(FBHW *h);          // it was to come on and didn't, and another try makes sense (a DisplayPort monitor that is slow or off)
void intelIrqEnable(FBHW *h, bool on);
uint32_t intelIrq(FBHW *h);        // interrupt context; kIDEv* (idisp.h)
bool intelIrqOff(FBHW *h);         // it never stopped and was turned off
void intelGTInterrupt(FBHW *h, void (*fn)(void *), void *ctx);
int intelReplug(FBHW *h, bool probe = false);     // probe: only macOS asks, nothing says that a cable was touched
bool intelNoMonitor(FBHW *h);           // started without one, or it was pulled: what macOS draws goes nowhere
bool intelSeesUnplug(FBHW *h);          // a pulled monitor can be noticed here
bool intelMonitorThere(FBHW *h);        // and it isn't pulled, as far as the chip says now
uint32_t intelLookAgain(FBHW *h);       // ms until the next look at the sockets, 0: the interrupt says when
bool intelSocketsChanged(FBHW *h);
// the display pipe's frames, copied into a screen that is not shown and flipped to at the vertical blank (flip.h)
IOMemoryDescriptor *intelFlipMemory(FBHW *h);                      // not retained; null: no pipe here
IOReturn intelFlipShow(FBHW *h, AnaScanoutFrame *f);
bool intelFlipDone(FBHW *h, uint64_t seq);
uint64_t intelFlipFrames(FBHW *h);                                 // shown since the start
void intelCopied(FBHW *h);                                         // the accelerator copied one into software's screen
bool intelFlipAsked(FBHW *h, bool forget);                         // for the pipe's memory, since the last forget
bool intelMark(FBHW *h, uint32_t sid, uint64_t seq, bool start);    // the 3D side draws into a surface (AnaBusyMarks.h). false: no room
bool intelSurfaceBusy(FBHW *h, uint32_t sid, uint64_t *mark);
void intelMarksReset(FBHW *h);                                     // another WindowServer
void intelFlipHome(FBHW *h, bool program);                         // software's screen again
bool intelIrqCheck(FBHW *h);
uint32_t intelDry(FBHW *h);               // frames with a FIFO underrun so far
const uint32_t *intelIrqSaw(FBHW *h);     // the six words it found, for the log
void intelFlipCheck(FBHW *h);                                      // once a second: the plane shows what was asked for

// shared helpers (AnathemaFB.cpp)
bool fbMapBar(FBHW *h, uint32_t barReg, IOMemoryMap **map, volatile uint8_t **va, IOPhysicalAddress *pa, uint64_t *len);
void fbClearSurface(FBHW *h, uint64_t bytes);
