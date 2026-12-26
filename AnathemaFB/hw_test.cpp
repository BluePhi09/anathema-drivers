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
static void IODelay(unsigned) {}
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
bool idProbe(IDisp *d) { d->pipe = d->trans = 0; d->ddi = 1; d->link = kIDDVI; d->pipes = 1; d->on = true; return true; }
bool idCanSetModes(const IDisp *) { return true; }
bool idColdStart(IDisp *) { return false; }
bool idReadSink(IDisp *d) { d->sink.edidLen = 128; d->sink.edid[0]++; return true; }
bool idConnected(IDisp *) { return true; }
uint32_t idEdidModes(const uint8_t *, uint32_t, FBMode *m, uint32_t) { memcpy((void *)m, offered, sizeof offered); return offeredN; }
bool idModeOK(const IDisp *, const FBMode &) { return true; }
bool idCompute(const IDisp *, const FBMode &, const IDSurface &, IDState *) { return true; }
bool idSetMode(IDisp *, IDState *) { return true; }
static int armed, powers;
static bool powerFails;
bool idSetPower(IDisp *d, bool on)
{
	powers++;
	if (!d->g9.armed || d->on == on) return true;
	if (powerFails) return false;
	d->on = on;
	return true;
}
bool idGen9Arm(IDisp *d) { armed++; return d->g9.armed = true; }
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

// Gen9 with its flag: only the output's power, and nothing touches the pipe's registers while it is off
static void testGen9Off()
{
	for (uint32_t flag : {0u, (uint32_t)kANFBGen9Off}) {
		FBHW h;
		firmware(&h, 1920, 1080, 1920 * 4 / 64);
		h.kind = kFBIntelGen9;
		h.deviceID = 0x1912;
		h.flags = kANFBEnable | kANFBScaled | flag;
		reg(PLANE_CTL) = ENABLE | 4u << 24;
		reg(PLANE_SIZE) = 1079u << 16 | 1919;
		armed = powers = 0;
		CHECK(intelProbe(&h) && intelStart(&h) && !intelSetsModes(&h));
		CHECK(armed == !!flag && intelSwitches(&h) == !!flag && !intelDark(&h));
		if (!flag) {
			CHECK(intelPower(&h, false) && intelPower(&h, true) && !powers && I(&h)->d.on);
			intelStop(&h);
			CHECK(!powers);
			intelFree(&h);
			continue;
		}
		CHECK(intelPower(&h, false) && !I(&h)->d.on && intelDark(&h));
		const std::vector<uint32_t> was = regs;
		intelCursorState(&h, 10, 10, true);
		CHECK(regs == was);
		powerFails = true;                                        // the monitor isn't there: no mode set on a dark output
		CHECK(!intelSetMode(&h, 0) && regs == was && intelDark(&h));
		I(&h)->d.g9.onFails = 6;
		CHECK(!intelDark(&h));                                     // no more tries
		I(&h)->d.g9.onFails = 0;
		powerFails = false;
		CHECK(intelSetMode(&h, 0) && I(&h)->d.on && !intelDark(&h));
		CHECK(intelPower(&h, false));
		intelStop(&h);
		CHECK(I(&h)->d.on);
		intelFree(&h);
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
	if (!only || only == 7) testGen9Off();
	printf("hw: ok\n");
}
