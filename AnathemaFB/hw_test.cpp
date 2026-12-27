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
#define IONew(T, n) ((T *)malloc(sizeof(T) * (n)))
#define IODelete(p, T, n) free(p)
#define IOMalloc(n) malloc(n)
#define IOFree(p, n) free(p)
#define bzero(p, n) memset((void *)(p), 0, n)
#define round_page(x) (((x) + 4095) & ~(uint64_t)4095)
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
static uint64_t delayed;                    // microseconds waited with the processor held
static void IODelay(unsigned us) { delayed += us; }
static void IOSleep(unsigned) {}
static void OSSynchronizeIO() {}
static uint64_t mach_absolute_time() { static uint64_t t; return t += 1000; }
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
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t, int, uint64_t n, uint64_t) { auto *m = new IOBufferMemoryDescriptor; m->b.resize(n); return m; }
	void *getBytesNoCopy() { return b.data(); }
};
struct IOMemoryMap : OSObject { uint64_t getLength() { return 0; } uint64_t getVirtualAddress() { return 0; } };
struct IODeviceMemory : OSObject { uint64_t pa = 0xd0000000, len = 256u << 20; uint64_t getPhysicalAddress() { return pa; } uint64_t getLength() { return len; } };
struct IOPCIDevice { IODeviceMemory mem; IODeviceMemory *getDeviceMemoryWithRegister(int) { return &mem; } void setMemoryEnable(bool) {}
	void setIOEnable(bool) {} uint32_t configRead32(int) { return 0; } IOMemoryMap *mapDeviceMemoryWithRegister(int, int) { return nullptr; } };

struct IOLock {};
static IOLock aLock;
static IOLock *IOLockAlloc() { return &aLock; }
static void IOLockFree(IOLock *) {}
static void IOLockLock(IOLock *) {}
static void IOLockUnlock(IOLock *) {}
struct IOSimpleLock { bool held; };
static IOSimpleLock aSpin;
static void (*otherCPU)();           // runs whenever the registers are free
static IOSimpleLock *IOSimpleLockAlloc() { return &aSpin; }
static void IOSimpleLockFree(IOSimpleLock *) {}
static int IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { CHECK(!l->held); l->held = true; return 0; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, int) { l->held = false; if (otherCPU) otherCPU(); }

#include "hw_intel.cpp"
namespace vga {                      // its register names are Intel's too
static void cardWrite(FBHW *h, uint32_t off, uint16_t v);
#define wr16 cardWrite
#include "hw_bochs.cpp"
#undef wr16
// the card fits a mode into its memory when it is switched on, and clears the picture unless told not to
static uint32_t cleared;
static void cardWrite(FBHW *h, uint32_t off, uint16_t v)
{
	uint16_t *r = (uint16_t *)&h->mmio[DISPI];
	r[(off - DISPI) / 2] = v;
	if (off != DISPI + ENABLE * 2 || !(v & EN_ON)) return;
	const uint32_t rows = r[VIRT_W] ? r[VMEM64K] * 65536u / (r[VIRT_W] * 4u) : 0;
	if (r[YRES] > rows) r[YRES] = (uint16_t)rows;
	if (!(v & EN_NOCLEAR)) cleared++;
}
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
bool idProbe(IDisp *d) { d->pipe = d->trans = 0; d->ddi = 1; d->link = kIDDVI; d->pipes = 1; d->on = true; return true; }
bool idCanSetModes(const IDisp *) { return true; }
bool idColdStart(IDisp *) { return false; }
bool idReadSink(IDisp *d) { d->sink.edidLen = 128; d->sink.edid[0]++; return true; }
bool idConnected(IDisp *) { return true; }
uint32_t idEdidModes(const uint8_t *, uint32_t, FBMode *m, uint32_t) { memcpy((void *)m, offered, sizeof offered); return offeredN; }
bool idModeOK(const IDisp *, const FBMode &) { return true; }
bool idCompute(const IDisp *, const FBMode &, const IDSurface &, IDState *) { return true; }
bool idSetMode(IDisp *, IDState *) { return true; }
bool idSetPower(IDisp *, bool) { return true; }
bool idRestoreFirmware(IDisp *) { return true; }
bool idClockOn(IDisp *d) { return d->io.rd(d->io.ctx, CLOCK) != 0; }
void idIrqEnable(IDisp *, bool, bool) {}
void idIrqDisable(IDisp *) {}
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

static void testBiggerMonitor()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	offered[0] = mode(2560, 1600);                          // needs more than the screen memory made for the first one
	offered[1] = mode(1280, 720);
	offeredN = 2;
	CHECK(intelReplug(&h) == 3);
	const uint64_t room = I(&h)->fbBytes;
	bool small = false;
	for (uint32_t i = 0; i < h.modeCount; i++) {
		CHECK((uint64_t)strideFor(h.modes[i]) * h.modes[i].srcH <= room);
		small = small || h.modes[i].srcW == 1280;
	}
	CHECK(small && h.modes[h.curMode].srcW == 1920);        // what runs is still said to run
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

	// a refused mode: the old one is back with its row length, and its picture was never cleared
	using namespace vga;
	for (uint32_t virt : {1280u, 1344u}) {
		bochs(&h, 1280, 800, virt);
		CHECK(vga::bochsProbe(&h) && h.stride == virt * 4);
		h.modes[0] = h.native; h.modeCount = 3;
		h.modes[1].srcW = 4096; h.modes[1].srcH = 2160;
		h.modes[2].srcW = 1024; h.modes[2].srcH = 768;
		cleared = 0;
		const uint16_t *r = (const uint16_t *)&regs[0x500 / 4];
		CHECK(!vga::bochsSetMode(&h, 1));
		CHECK(!cleared && h.curMode == 0 && h.stride == virt * 4);
		CHECK(r[XRES] == 1280 && r[YRES] == 800 && r[VIRT_W] == virt && (r[vga::ENABLE] & 0x41) == 0x41);
		CHECK(vga::bochsSetMode(&h, 2) && cleared == 1 && h.curMode == 2 && h.stride == 4096 && r[XRES] == 1024);
		CHECK(vga::bochsWake(&h) && cleared == 1);

		// after a sleep the row length stays the one macOS draws with, also in the firmware's mode
		bochs(&h, 1280, 800, virt);
		CHECK(vga::bochsProbe(&h) && vga::bochsStart(&h));
		regs[0x500 / 4 + vga::ENABLE / 2] = 0;
		vga::bochsSleep(&h);
		vga::bochsLook(&h);
		CHECK(!r[XRES] || !(r[vga::ENABLE] & 1));           // nothing is touched while it sleeps
		CHECK(vga::bochsWake(&h) && r[VIRT_W] == virt && h.stride == virt * 4 && (r[vga::ENABLE] & 0x41) == 0x41);
		// a card without power at the wake, and one that lost its registers while running: the next look brings the picture back
		for (bool asleep : {true, false}) {
			cleared = 0;
			if (asleep) vga::bochsSleep(&h);
			regs.assign(0x1000 / 4, 0xffffffff);
			if (asleep) vga::bochsWake(&h);
			vga::bochsLook(&h);
			CHECK(h.curMode == 0 && h.stride == virt * 4);
			regs.assign(0x1000 / 4, 0);
			((uint16_t *)r)[ID] = 0xB0C5; ((uint16_t *)r)[VMEM64K] = 256;
			vga::bochsLook(&h);
			CHECK(r[XRES] == 1280 && r[YRES] == 800 && r[VIRT_W] == virt && (r[vga::ENABLE] & 0x41) == 0x41 && !cleared);
		}
	}
}

// a card that answers only some time after the wake gets its mode then; one that never answers is asked on, seldom
static void testSvgaWake()
{
	static uint32_t ring[65536 / 4];
	for (uint32_t late : {0u, 200u, 5000u, 100000u}) {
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
		for (uint32_t i = 0; i < 10000; i++) { if (i == late) cardAway = false; vmw::svgaRefresh(&h, &sent); }
		CHECK(s.card.up == (late < 10000) && s.card.vram == 16u << 20);
		CHECK(late > 10000 || (cardReg[kSvgaRegWidth] == 1280 && cardReg[kSvgaRegEnable] & 1));
		CHECK(late > 10000 ? s.again && s.again <= 3600 : !s.again && !s.wakes);
		cardAway = false;
	}
}

// A card that takes no command any more and is busy for ever: no look at the picture holds the lock for long, and the picture
// is back soon after the card works again, however long that took.
static void testSvgaBusy()
{
	static uint32_t ring[65536 / 4];
	for (uint32_t back : {20000u, 400000u}) {
		FBHW h = FBHW{};
		vmw::Svga s;
		memset(cardReg, 0, sizeof(cardReg));
		cardReg[kSvgaRegMaxWidth] = 2560; cardReg[kSvgaRegMaxHeight] = 1600; cardReg[kSvgaRegVramSize] = 16 << 20;
		cardReg[kSvgaRegMemSize] = sizeof(ring); cardReg[kSvgaRegMemRegs] = 293; cardReg[kSvgaRegBusy] = 1;
		s.io.port = 0x10; s.io.fifo = ring; s.io.fifoBytes = sizeof(ring); s.lock = &aLock; s.card.vram = 16 << 20;
		h.kind = kFBSvga; h.pci = &pci; h.svga = &s;
		h.modes[0].srcW = 1280; h.modes[0].srcH = 800; h.modeCount = 1;
		CHECK(vmw::svgaSetMode(&h, 0));                     // no shadow here: the whole screen at every look
		uint64_t longest = 0, all = 0;
		uint32_t sentLate = 0;
		for (uint32_t i = 0; i < back + 10000; i++) {
			if (i >= back) { cardReg[kSvgaRegBusy] = 0; if (s.card.up) ring[kSvgaFifoStop] = ring[kSvgaFifoNext]; }
			bool sent = false;
			delayed = 0;
			vmw::svgaRefresh(&h, &sent);
			if (delayed > longest) longest = delayed;
			all += delayed;
			if (i >= back + 3700) sentLate += sent;
		}
		CHECK(longest && longest <= 20000 && all / (back + 10000) < 100);
		CHECK(sentLate == 10000 - 3700);
	}
}

int main(int argc, char **argv)
{
	const int only = argc > 1 ? atoi(argv[1]) : 0;
	if (!only || only == 1) testStop();
	if (!only || only == 2) testBiggerMonitor();
	if (!only || only == 3) testClockRace();
	if (!only || only == 4) testStride();
	if (!only || only == 5) testBochs();
	if (!only || only == 6) testSvgaWake();
	if (!only || only == 7) testSvgaBusy();
	printf("hw: ok\n");
}
