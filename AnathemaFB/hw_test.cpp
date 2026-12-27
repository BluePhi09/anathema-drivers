// Host test of hw_intel.cpp and hw_bochs.cpp themselves, against registers in plain memory and as much of IOKit as they touch.
// idisp's own work is idisp_test's: here it always succeeds. test.sh makes the empty IOKit headers they include.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wformat"

#define CHECK(c) do { if (!(c)) { printf("hw_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef int IOReturn;
typedef uint8_t UInt8;
typedef uint64_t IOPhysicalAddress, IOByteCount;
typedef int IOInterruptState;
typedef struct Thread *thread_t;
typedef int task_t;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported = 1 };
enum { kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigBaseAddress1 = 0x14, kIOPCIConfigBaseAddress2 = 0x18, kIOMapInhibitCache = 1, kIOMapWriteCombineCache = 2,
       kIODirectionOut = 2, kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 16, kIOMemoryIncoherentIOFlush = 1, kIOMemoryMapperNone = 0 };
static const task_t kernel_task = 0;
static void IOLog(const char *, ...) {}
static int asked, refuse;                               // requests for memory: the refuse-th is refused, negative: and all later ones, 0: none
static bool no() { asked++; return refuse && (refuse < 0 ? asked >= -refuse : asked == refuse); }
static void *memory(uint64_t n) { if (no()) return nullptr; void *p = malloc(n); memset(p, 0xa5, n); return p; }
#define IONew(T, n) ((T *)memory(sizeof(T) * (n)))
#define IODelete(p, T, n) free(p)
#define IOMalloc(n) memory(n)
#define IOFree(p, n) free(p)
#define bzero(p, n) memset((void *)(p), 0, n)
#define round_page(x) (((x) + 4095) & ~(uint64_t)4095)
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
static void IODelay(unsigned) {}
static void IOSleep(unsigned) {}
static void OSSynchronizeIO() {}
static uint64_t clockNs;
static uint64_t mach_absolute_time() { return clockNs += 1000; }
static void later(double s) { clockNs += (uint64_t)(s * 1e9); }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static int aThread;
static thread_t current_thread() { return (thread_t)&aThread; }

class OSObject { public: int refs = 1; void release() { if (!--refs) delete this; } virtual ~OSObject() {} };
class IOMemoryDescriptor : public OSObject { public:
	std::vector<uint8_t> b;
	IOReturn prepare(int) { return 0; }
	void complete(int) {}
	uint64_t getLength() { return b.size(); }
	uint64_t readBytes(uint64_t at, void *to, uint64_t n) { CHECK(at + n <= b.size()); memcpy(to, &b[at], n); return n; }
	IOPhysicalAddress getPhysicalSegment(IOByteCount o, void *, int) { return 0x10000000 + o; }
	void performOperation(int, uint64_t, uint64_t) {}
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t, int, uint64_t n, uint64_t) { if (no()) return nullptr; auto *m = new IOBufferMemoryDescriptor; m->b.resize(n); return m; }
	void *getBytesNoCopy() { return b.data(); }
};
struct IOMemoryMap : OSObject { uint64_t getLength() { return 0; } uint64_t getVirtualAddress() { return 0; } };
struct IODeviceMemory : OSObject { uint64_t pa = 0xd0000000, len = 256u << 20; uint64_t getPhysicalAddress() { return pa; } uint64_t getLength() { return len; } };
struct IOPCIDevice { IODeviceMemory mem; IODeviceMemory *getDeviceMemoryWithRegister(int) { return &mem; } void setMemoryEnable(bool) {}
	void setIOEnable(bool) {} uint32_t configRead32(int) { return 0; } IOMemoryMap *mapDeviceMemoryWithRegister(int, int) { return nullptr; } };

struct IOLock {};
static IOLock aLock;
static int locks;
static IOLock *IOLockAlloc() { return no() ? nullptr : (locks++, &aLock); }
static void IOLockFree(IOLock *) { locks--; }
static void IOLockLock(IOLock *) {}
static void IOLockUnlock(IOLock *) {}
struct IOSimpleLock { bool held; };
static IOSimpleLock aSpin;
static void (*otherCPU)();           // runs whenever the registers are free
static IOSimpleLock *IOSimpleLockAlloc() { return no() ? nullptr : (locks++, &aSpin); }
static void IOSimpleLockFree(IOSimpleLock *) { locks--; }
static int IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { CHECK(!l->held); l->held = true; return 0; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, int) { l->held = false; if (otherCPU) otherCPU(); }

#include "hw_intel.cpp"
namespace vga {                      // its register names are Intel's too
#include "hw_bochs.cpp"
}
#include "edid_make.h"
#include "svga_core.h"
#include <new>
struct PE_Video { uint64_t v_baseAddr, v_width, v_height; };
struct IOPlatformExpert { int getConsoleInfo(PE_Video *) { return 1; } };
struct IOService { static IOPlatformExpert *getPlatform() { static IOPlatformExpert p; return &p; } };
#define IOMallocPageable(n, a) malloc(n)
#define IOFreePageable(p, n) free(p)
static const int page_size = 4096;
// a VMware card behind its two ports; away: it answers with ones, as one that has no power yet
static uint32_t cardReg[1024], cardAt;
static bool cardAway;
static void out32(uint16_t p, uint32_t v) { if (p & 1) { if (!cardAway) cardReg[cardAt] = v; } else cardAt = v; }
static uint32_t in32(uint16_t) { return cardAway ? ~0u : cardAt == kSvgaRegStride ? cardReg[kSvgaRegWidth] * 4 : cardReg[cardAt]; }
#define SVGA_TEST_PORTS
namespace vmw {
#include "hw_svga.cpp"
}

static std::vector<uint32_t> regs;
static FBMode offered[2];
static uint32_t offeredN;
static uint32_t &reg(uint32_t a) { return regs[a / 4]; }
static const uint32_t CLOCK = 0x46140;

bool fbMapBar(FBHW *h, uint32_t, IOMemoryMap **, volatile uint8_t **va, IOPhysicalAddress *, uint64_t *len)
{
	*va = (volatile uint8_t *)regs.data();
	*len = regs.size() * 4;
	(void)h;
	return true;
}
void fbClearSurface(FBHW *h, uint64_t bytes) { CHECK(bytes <= h->surfMax); }
bool edidValid(const uint8_t *) { return false; }
uint32_t edidModes(const uint8_t *, uint32_t, FBMode *, uint32_t, FBMode *) { return 0; }
void addStdModes(FBHW *, const FBMode &, bool, uint32_t, uint32_t, uint64_t) {}
// the sockets: what is in each, which of them say what it is, and what the driver did to the output
static bool pipeAtStart = true;
static uint32_t plugged = 2;
static uint8_t monitorIn[4] = {0, 1, 0, 0};      // the EDID's first byte, 0: says nothing
static int sets, setsFail;
static bool lightsUp(IDisp *d) { sets++; return d->on = !(setsFail && setsFail--); }
bool idProbe(IDisp *d)
{
	if (!pipeAtStart) return false;
	d->pipe = d->trans = 0; d->ddi = 1; d->link = kIDDVI; d->pipes = 1; return d->on = true;
}
bool idCanSetModes(const IDisp *) { return true; }
bool idColdStart(IDisp *d) { d->pipe = d->trans = 0; d->ddi = 1; d->link = kIDDVI; d->cold = true; idFindMonitor(d, plugged); return true; }
uint32_t idPlugged(IDisp *) { return plugged; }
const IDPlug *idPlug(const IDisp *) { static const IDPlug p = {}; return &p; }
bool idFindMonitor(IDisp *d, uint32_t at)
{
	for (int p = 1; p <= 3; p++)
		if (at & 1u << p && monitorIn[p]) { d->ddi = p; d->link = kIDDP; d->sink = IDSink{}; d->sink.edidLen = 128; d->sink.edid[0] = monitorIn[p]; return true; }
	return false;
}
void idTake(IDisp *d, const IDisp *f) { CHECK(!d->on); d->ddi = f->ddi; d->link = f->link; d->sink = f->sink; d->cold = true; }
bool idReadSink(IDisp *d)
{
	if (!monitorIn[d->ddi]) return false;
	d->sink.edidLen = 128;
	d->sink.edid[0] = monitorIn[d->ddi];
	return true;
}
uint32_t idEdidModes(const uint8_t *, uint32_t len, FBMode *m, uint32_t) { memcpy((void *)m, offered, sizeof offered); return len ? offeredN : 0; }
static void sockets(uint32_t p, uint8_t b, uint8_t c, uint8_t dd) { plugged = p; monitorIn[1] = b; monitorIn[2] = c; monitorIn[3] = dd; }
bool idModeOK(const IDisp *, const FBMode &) { return true; }
bool idCompute(const IDisp *, const FBMode &, const IDSurface &, IDState *) { return true; }
bool idSetMode(IDisp *d, IDState *) { return lightsUp(d); }
bool idSetPower(IDisp *d, bool on) { if (on == d->on) return true; if (!on) { d->on = false; return true; } return lightsUp(d); }
bool idRestoreFirmware(IDisp *) { return true; }
bool idClockOn(IDisp *d) { return d->io.rd(d->io.ctx, CLOCK) != 0; }
void idIrqEnable(IDisp *, bool, bool) {}
void idIrqDisable(IDisp *) {}
bool idIrqCheck(IDisp *) { return false; }
void idIrqGT(IDisp *, void (*)(void *), void *) {}
uint32_t idIrq(IDisp *, uint64_t) { return 0; }

static FBMode mode(uint32_t w, uint32_t h)
{
	FBMode m = {};
	m.srcW = m.hActive = (uint16_t)w;
	m.srcH = m.vActive = (uint16_t)h;
	m.hBlank = 160;
	m.vBlank = 40;
	m.pclkKHz = (w + 160) * (h + 40) * 60 / 1000;
	return m;
}

static IOPCIDevice pci;
static void firmware(FBHW *h, uint32_t w, uint32_t hh, uint32_t stride)
{
	regs.assign(0x400000 / 4, 0);
	*h = FBHW{};
	h->kind = kFBIntelHSW;
	h->pci = &pci;
	h->deviceID = 0x0412;
	h->flags = kANFBEnable | kANFBModes;
	reg(HTOTAL) = (w + 159) << 16 | (w - 1);
	reg(VTOTAL) = (hh + 39) << 16 | (hh - 1);
	reg(PIPESRC) = (w - 1) << 16 | (hh - 1);
	reg(PLANE_CTL) = ENABLE | 6u << 26;
	reg(PLANE_STRIDE) = stride;
	reg(CLOCK) = 1;
}
static void up(FBHW *h)
{
	sockets(2, 1, 0, 0);
	pipeAtStart = true;
	setsFail = 0;
	firmware(h, 1024, 768, 4096);
	offered[0] = mode(1920, 1080);
	offeredN = 1;
	CHECK(intelProbe(h) && intelStart(h) && intelSetsModes(h) && h->modeCount == 2 && h->hwCursor);
}

static void testStop()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	IOMemoryDescriptor *surface = new IOMemoryDescriptor;
	surface->b.resize(1920 * 1080 * 4);
	AnaScanoutFrame f = {};
	f.md = surface;
	f.w = 1920;
	f.h = 1080;
	f.stride = 1920 * 4;
	CHECK(intelFlipShow(&h, &f) == kIOReturnSuccess && f.seq == 1);
	intelStop(&h);
	CHECK(intelFlipShow(&h, &f) != kIOReturnSuccess);       // the pipe's thread comes late: its screens are gone
	CHECK(!intelFlipMemory(&h) && intelFlipDone(&h, 1));
	intelStop(&h);
	intelFree(&h);
	surface->release();
}

// WindowServer leaves the display pipe while the chip doesn't answer: its clock can't be told, and what is written is lost
static void testSilentHome(bool clockSeen)
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	IOMemoryDescriptor *surface = new IOMemoryDescriptor;
	surface->b.resize(1920 * 1080 * 4);
	AnaScanoutFrame f = {};
	f.md = surface;
	f.w = 1920;
	f.h = 1080;
	f.stride = 1920 * 4;
	const uint32_t home = (uint32_t)h.surfOffset;
	CHECK(intelFlipShow(&h, &f) == kIOReturnSuccess && reg(PLANE_SURF) != home);
	reg(PLANE_SURFLIVE) = reg(PLANE_SURF);
	const std::vector<uint32_t> before = regs;
	if (!clockSeen) reg(CLOCK) = 0;
	intelFlipHome(&h, true);
	intelFlipCheck(&h);
	regs = before;                                          // all of it was lost
	intelFlipCheck(&h);
	CHECK(reg(PLANE_SURF) == home);
	reg(PLANE_SURFLIVE) = home;
	intelFlipCheck(&h);
	reg(PLANE_SURF) = reg(PLANE_SURFLIVE) = 0x123000;       // there once: a later mode set's plane is its own business
	intelFlipCheck(&h);
	CHECK(reg(PLANE_SURF) == 0x123000);
	intelStop(&h);
	intelFree(&h);
	surface->release();
}

static void testBiggerMonitor()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	sockets(2, 7, 0, 0);
	offered[0] = mode(3840, 2160);                          // needs more than the screen memory made for the first one
	offered[1] = mode(1280, 720);
	offeredN = 2;
	CHECK(intelReplug(&h) == 3);
	const uint64_t room = I(&h)->fbBytes;
	bool small = false;
	for (uint32_t i = 0; i < h.modeCount; i++) {
		CHECK((uint64_t)strideFor(h.modes[i]) * h.modes[i].srcH <= room);
		small = small || h.modes[i].srcW == 1280;
	}
	const FBMode &now = h.modes[h.curMode];                 // the size macOS draws in goes on, on the new monitor's own timing
	CHECK(small && now.srcW == 1920 && now.srcH == 1080 && now.hActive == 3840 && I(&h)->d.on);
	intelStop(&h);
	intelFree(&h);
}

// switched on with the monitor off: macOS gets a screen it can open, the output stays off, and the first monitor in any
// socket is lit without anybody asking for a mode
static void testNoMonitor()
{
	FBHW h;
	firmware(&h, 1024, 768, 4096);
	pipeAtStart = false;
	setsFail = 0;
	sockets(0, 0, 0, 0);
	offered[0] = mode(2560, 1440);
	offered[1] = mode(1920, 1080);
	offeredN = 2;
	sets = 0;
	CHECK(intelProbe(&h) && intelStart(&h) && intelSetsModes(&h) && intelNoMonitor(&h) && !h.edidLen && h.modeCount == 1);
	CHECK(intelSetMode(&h, 0) && h.modes[0].srcW == 1920 && intelPower(&h, false) && intelPower(&h, true) && !sets);
	CHECK(h.surfMax >= 2560 * 1440 * 4);                    // room for a larger one
	CHECK(intelSocketsChanged(&h) && intelReplug(&h) == 4 && intelLookAgain(&h) == 2000 && intelNoMonitor(&h));
	plugged = 8;                                            // something is there and says nothing yet
	for (int i = 0; i < 40; i++) CHECK(intelReplug(&h) == 4);
	CHECK(intelLookAgain(&h) == 30000 && !sets);
	monitorIn[3] = 5;
	CHECK(intelReplug(&h) == 3 && !intelNoMonitor(&h) && sets == 1 && I(&h)->d.on && h.ddi == 3 && h.edidLen == 128);
	CHECK(h.modes[h.curMode].srcW == 2560);                 // its own size: nothing was on screen before
	intelStop(&h);
	intelFree(&h);
}

static void testSockets()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	Intel *in = I(&h);
	sets = 0;
	sockets(0, 0, 0, 0);
	CHECK(intelReplug(&h) == 4 && !sets && in->d.on && !intelNoMonitor(&h));     // moving a cable takes a moment: macOS isn't told yet
	sockets(4, 0, 1, 0);                                    // the same monitor, one socket further
	const uint32_t size = h.modes[h.curMode].srcW;
	CHECK(intelReplug(&h) >= 2 && sets == 1 && in->d.on && in->d.ddi == 2 && h.ddi == 2 && h.modes[h.curMode].srcW == size);
	sets = 0;                                               // a second one next to it is none of our business, nor is its event
	sockets(12, 0, 1, 9);
	in->d.plugSeen = 8;
	CHECK(intelReplug(&h) == 2 && !sets && in->d.ddi == 2);
	in->d.plugSeen = 4;                                     // its own cable: DisplayPort has to be trained again
	CHECK(intelReplug(&h) == 2 && sets == 1);
	// the screen goes off, the monitor is pulled, the screen comes on and fails, the monitor comes back
	CHECK(intelPower(&h, false) && !in->d.on);
	sockets(0, 0, 0, 0);
	CHECK(intelReplug(&h) == 4);
	setsFail = 1;
	CHECK(!intelPower(&h, true) && !in->d.on);
	sockets(4, 0, 1, 0);
	CHECK(intelReplug(&h) == 2 && in->d.on);
	// another monitor while the screen is off: it stays off until macOS turns it on
	CHECK(intelPower(&h, false));
	sockets(2, 6, 0, 0);
	CHECK(intelReplug(&h) == 3 && !in->d.on && in->d.ddi == 1);
	CHECK(intelPower(&h, true) && in->d.on);
	intelStop(&h);
	intelFree(&h);
}

// a pulled monitor: macOS is told once, when it is sure, and told again when one comes, whichever
static void testPulled()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	Intel *in = I(&h);
	const uint32_t own = 1u << in->d.ddi, was[4] = {plugged, monitorIn[1], monitorIn[2], monitorIn[3]};
	auto back = [&] { sockets(was[0], was[1], was[2], was[3]); };
	CHECK(plugged & own && !intelNoMonitor(&h));
	later(60);
	intelReplug(&h);                                        // the firmware's link here isn't what the search finds
	CHECK(intelReplug(&h) == 2 && intelSeesUnplug(&h));
	sets = 0;
	sockets(0, 0, 0, 0);
	CHECK(intelSocketsChanged(&h) && intelReplug(&h) == 4 && intelLookAgain(&h) == 1000 && !intelNoMonitor(&h));
	later(1);
	CHECK(intelSocketsChanged(&h) && intelReplug(&h) == 4);
	later(1);
	CHECK(intelReplug(&h) == 1 && intelNoMonitor(&h) && !sets && in->d.on);      // the picture runs on
	CHECK(intelSocketsChanged(&h) && intelReplug(&h) == 4 && intelLookAgain(&h) == 2000);
	back();
	CHECK(intelReplug(&h) == 3 && !intelNoMonitor(&h) && in->d.on);              // the same one, and macOS has to hear of it
	CHECK(intelReplug(&h) == 2);
	// out and in again before anybody was told
	sockets(0, 0, 0, 0);
	CHECK(intelReplug(&h) == 4);
	back();
	CHECK(intelReplug(&h) == 2);
	later(5);
	sockets(0, 0, 0, 0);                                    // the time counts from this one
	CHECK(intelReplug(&h) == 4);
	back();
	CHECK(intelReplug(&h) == 2);
	// it leaves its socket while the screen is off and takes six seconds after it comes on: never gone
	CHECK(intelPower(&h, false));
	sockets(0, 0, 0, 0);
	for (int i = 0; i < 20; i++) { CHECK(intelReplug(&h) == 4 && !intelNoMonitor(&h)); later(30); }
	CHECK(intelPower(&h, true));
	for (int i = 0; i < 6; i++) { CHECK(intelReplug(&h) == 4 && !intelNoMonitor(&h)); later(1); }
	back();
	CHECK(intelReplug(&h) == 2 && in->d.on);
	// really pulled while the screen was off: told after it comes on
	CHECK(intelPower(&h, false));
	sockets(0, 0, 0, 0);
	CHECK(intelReplug(&h) == 4 && intelPower(&h, true) && intelReplug(&h) == 4);
	later(11);
	CHECK(intelReplug(&h) == 1 && intelNoMonitor(&h));
	// macOS turns the output off, and something is plugged in that doesn't talk at once: then the same monitor
	CHECK(intelPower(&h, false));
	sockets(own, 0, 0, 0);
	CHECK(intelReplug(&h) == 4 && intelNoMonitor(&h));
	back();
	CHECK(intelReplug(&h) == 3 && !intelNoMonitor(&h) && !in->d.on && intelPower(&h, true) && in->d.on);
	// another one, after macOS was told
	later(11);
	sockets(0, 0, 0, 0);
	CHECK(intelReplug(&h) == 4);
	later(2);
	CHECK(intelReplug(&h) == 1);
	sockets(8, 0, 0, 9);
	CHECK(intelReplug(&h) == 3 && !intelNoMonitor(&h) && in->d.ddi == 3 && intelSeesUnplug(&h));
	intelStop(&h);
	intelFree(&h);
}

// the firmware's picture runs, but no socket has a monitor: that picture is left alone until one comes
static void testFirmwareAlone()
{
	FBHW h;
	firmware(&h, 1024, 768, 4096);
	pipeAtStart = true;
	setsFail = sets = 0;
	sockets(0, 0, 0, 0);
	offered[0] = mode(1920, 1080);
	offeredN = 0;
	CHECK(intelProbe(&h) && intelStart(&h) && intelSetsModes(&h) && !intelNoMonitor(&h) && h.modeCount == 1 && !sets && I(&h)->d.on);
	later(60);
	CHECK(intelReplug(&h) == 4 && !sets && !intelNoMonitor(&h));      // no socket ever showed one: nothing was pulled
	later(60);
	CHECK(intelReplug(&h) == 4 && !intelNoMonitor(&h) && !intelSeesUnplug(&h));
	plugged = 2;
	CHECK(intelReplug(&h) == 4 && !sets && I(&h)->d.on);
	monitorIn[1] = 3;
	offeredN = 1;
	CHECK(intelReplug(&h) == 3 && sets == 1 && I(&h)->d.on && h.modes[h.curMode].srcW == 1024);      // scaled up until macOS asks
	intelStop(&h);
	intelFree(&h);
}

static bool touched;
static void testClockRace()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	// the display goes off on another CPU as soon as nobody holds the registers: from then on a read of the pipe may hang the PC
	otherCPU = [] {
		if (!reg(CLOCK)) touched = touched || reg(CUR_BASE) || reg(CUR_CTL) || reg(PLANE_SURF) != 0x1000;
		else { reg(CLOCK) = 0; reg(CUR_BASE) = reg(CUR_CTL) = 0; reg(PLANE_SURF) = 0x1000; }
	};
	intelCursorState(&h, 5, 5, true);
	CHECK(!touched);
	reg(CLOCK) = 1;
	FlipPlane p = plane(&h);
	if (planeRuns(&h)) p.set(p.ctx, 0x5000);
	CHECK(!touched);
	otherCPU = nullptr;
	reg(CLOCK) = 1;
	intelStop(&h);
	intelFree(&h);
}

static void testStride()
{
	FBHW h;
	firmware(&h, 1920, 1080, 1024 * 4);                     // rows longer than the distance between them
	CHECK(!intelProbe(&h));
	intelFree(&h);
}

static void bochs(FBHW *h, uint32_t w, uint32_t hh, uint32_t virt)
{
	regs.assign(0x1000 / 4, 0);
	*h = FBHW{};
	h->kind = kFBBochs;
	h->pci = &pci;
	uint16_t *r = (uint16_t *)&regs[0x500 / 4];
	using namespace vga;
	r[ID] = 0xB0C5; r[XRES] = (uint16_t)w; r[YRES] = (uint16_t)hh; r[BPP] = 32; r[vga::ENABLE] = 0x41; r[VIRT_W] = (uint16_t)virt; r[VMEM64K] = 256;
}
static void testBochs()
{
	FBHW h;
	bochs(&h, 1280, 800, 1280);
	CHECK(vga::bochsProbe(&h));
	bochs(&h, 1280, 800, 640);
	CHECK(!vga::bochsProbe(&h));
	bochs(&h, 1280, 65535, 1280);                           // 320 MB of picture in 16 MB
	CHECK(!vga::bochsProbe(&h));
}

// a card that answers only some time after the wake gets its mode then; one that never answers is left alone after ten tries
static void testSvgaWake()
{
	static uint32_t ring[65536 / 4];
	for (uint32_t late : {0u, 200u, 100000u}) {
		FBHW h = FBHW{};
		vmw::Svga s;
		memset(cardReg, 0, sizeof(cardReg));
		cardReg[kSvgaRegMaxWidth] = 2560; cardReg[kSvgaRegMaxHeight] = 1600; cardReg[kSvgaRegVramSize] = 16 << 20;
		cardReg[kSvgaRegMemSize] = sizeof(ring); cardReg[kSvgaRegMemRegs] = 293;
		s.io.port = 0x10; s.io.fifo = ring; s.io.fifoBytes = sizeof(ring); s.lock = &aLock; s.card.vram = 16 << 20;
		h.kind = kFBSvga; h.pci = &pci; h.svga = &s;
		h.modes[0].srcW = 1280; h.modes[0].srcH = 800; h.modeCount = 1;
		CHECK(vmw::svgaWake(&h));
		vmw::svgaSleep(&h);
		cardReg[kSvgaRegEnable] = cardReg[kSvgaRegWidth] = 0;
		cardAway = late;
		CHECK(vmw::svgaWake(&h) == !late);
		bool sent = false;
		for (uint32_t i = 0; i < 1000; i++) { if (i == late) cardAway = false; vmw::svgaRefresh(&h, &sent); }
		CHECK(s.card.up == (late < 1000) && s.card.vram == 16u << 20);
		CHECK(late > 1000 || (cardReg[kSvgaRegWidth] == 1280 && cardReg[kSvgaRegEnable] & 1));
		CHECK(!s.again && !s.wakes);
		cardAway = false;
	}
}

// no memory: each request refused once, alone and with all later ones. The driver may do without its part, the picture must not go
static void testNoMemory()
{
	IOMemoryDescriptor *surface = new IOMemoryDescriptor;
	surface->b.resize(1920 * 1080 * 4);
	int places = 0, unstarted = 0;
	for (int all = 0; all < 2; all++) for (int at = 1;; at++) {
		FBHW h;
		firmware(&h, 1920, 1080, 7680);
		pipeAtStart = true;
		setsFail = 0;
		sockets(2, 7, 0, 0);
		offered[0] = mode(1920, 1080);
		offered[1] = mode(1280, 720);
		offeredN = 2;
		const int before = locks;
		asked = 0;
		refuse = all ? -at : at;
		if (intelProbe(&h) && intelStart(&h)) {
			CHECK(h.modeCount && h.curMode < h.modeCount);
			const bool lit = intelSetMode(&h, h.curMode);
			CHECK(lit || !intelSetsModes(&h));
			AnaScanoutFrame f = {};
			f.md = surface; f.w = 1920; f.h = 1080; f.stride = 7680;
			const bool shown = intelFlipShow(&h, &f) == kIOReturnSuccess;
			CHECK(!shown || f.seq == intelFlipFrames(&h));
			if (intelSetsModes(&h)) {
				sockets(8, 0, 0, 5);                    // the monitor goes into another socket
				intelReplug(&h);
				refuse = 0;                             // there is memory again: the next look finds it
				intelReplug(&h);
				CHECK(I(&h)->d.on && h.ddi == 3);
			}
		} else unstarted++;
		refuse = 0;
		const bool past = asked < at;
		intelStop(&h);
		intelFree(&h);
		CHECK(locks == before);
		if (past) break;
		places++;
	}
	surface->release();
	CHECK(places > 10 && unstarted < places);
	printf("no memory: %d places, %d starts refused\n", places, unstarted);
}

int main(int argc, char **argv)
{
	const int only = argc > 1 ? atoi(argv[1]) : 0;
	if (!only || only == 1) testStop();
	if (!only || only == 2) testBiggerMonitor();
	if (!only || only == 3) testClockRace();
	if (!only || only == 8) testNoMonitor();
	if (!only || only == 9) testSockets();
	if (!only || only == 9) testPulled();
	if (!only || only == 10) testFirmwareAlone();
	if (!only || only == 11) testNoMemory();
	if (!only || only == 4) testStride();
	if (!only || only == 5) testBochs();
	if (!only || only == 6) testSvgaWake();
	if (!only || only == 7) { testSilentHome(true); testSilentHome(false); }
	printf("hw: ok\n");
}
