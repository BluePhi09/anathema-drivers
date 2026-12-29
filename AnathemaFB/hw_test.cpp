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
enum { kIOReturnSuccess = 0, kIOReturnUnsupported = 1, kIOReturnBadArgument = 2, kIOReturnNoResources = 3 };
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
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
static uint64_t delayed;                    // microseconds waited with the processor held
static void IODelay(unsigned us) { delayed += us; }
static void IOSleep(unsigned) {}
static void OSSynchronizeIO() {}
static uint64_t clockNs;
static uint64_t mach_absolute_time() { return clockNs += 1000; }
static void later(double s) { clockNs += (uint64_t)(s * 1e9); }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static int aThread;
static thread_t current_thread() { return (thread_t)&aThread; }

class OSObject { public: int refs = 1; void retain() { refs++; } void release() { if (!--refs) delete this; } virtual ~OSObject() {} };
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
	static IOBufferMemoryDescriptor *withOptions(int, uint64_t n, uint64_t) { return inTaskWithPhysicalMask(0, 0, n, 0); }
	void *getBytesNoCopy() { return b.data(); }
};
struct IOMemoryMap : OSObject { uint64_t getLength() { return 0; } uint64_t getVirtualAddress() { return 0; } };
typedef uint32_t IOOptionBits;
struct IOWorkLoop { template <class F> void runAction(F, OSObject *, void *) {} };
enum { kIOMessageSystemWillPowerOff = 1, kIOMessageSystemWillRestart = 2, kIOPCIConfigVendorID = 0, kIOPCIConfigCommand = 4, kIOPCIConfigSubSystemVendorID = 0x2c,
       kIOPCIMSICapability = 5, kIOPCIPCIExpressCapability = 0x10, kIOPCIMSIXCapability = 0x11 };
static uint32_t cfg[64];                   // the card's config space, and whether anything answers there
static bool cfgGone;
static int cfgUsed;
struct IODeviceMemory : OSObject { uint64_t pa = 0xd0000000, len = 256u << 20; uint64_t getPhysicalAddress() { return pa; } uint64_t getLength() { return len; } };
struct IOPCIAddressSpace { uint32_t bits; };
struct IOPCIDevice {
	IOPCIAddressSpace space = {}; bool isInactive() { return false; }       // (shared/pci_quiet.h: a card taken out in order)
	uint16_t configRead16(IOPCIAddressSpace, uint8_t at) { return configRead16(at); }
	void configWrite16(IOPCIAddressSpace, uint8_t at, uint16_t v) { configWrite16(at, v); }
	IODeviceMemory mem; IODeviceMemory *getDeviceMemoryWithRegister(int) { return &mem; } 
	void bit(uint32_t b, bool on) { if (!cfgGone) cfg[1] = on ? cfg[1] | b : cfg[1] & ~b; }
	void setMemoryEnable(bool on) { bit(2, on); }
	void setIOEnable(bool on) { bit(1, on); }
	void setBusMasterEnable(bool on) { bit(4, on); }
	uint32_t configRead32(int at) { cfgUsed++; return cfgGone ? ~0u : cfg[at / 4]; }
	uint16_t configRead16(int at) { return (uint16_t)(configRead32(at & ~3) >> (at & 2) * 8); }
	void configWrite32(int at, uint32_t v) { if (!cfgGone) cfg[at / 4] = v; }
	void configWrite16(int at, uint16_t v) { const int s = (at & 2) * 8; configWrite32(at, (cfg[at / 4] & ~(0xffffu << s)) | (uint32_t)v << s); }
	void configWrite8(int at, uint8_t v) { const int s = (at & 3) * 8; configWrite32(at, (cfg[at / 4] & ~(0xffu << s)) | (uint32_t)v << s); }
	uint32_t findPCICapability(uint8_t, uint8_t *) { return 0; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int, int = 0) { return nullptr; } };

struct IOLock { bool held; };
static IOLock aLock;                       // the SVGA tests' own
static int locks;
static IOLock *IOLockAlloc() { return no() ? nullptr : (locks++, new IOLock{false}); }
static void IOLockFree(IOLock *l) { CHECK(!l->held); locks--; delete l; }
static uint32_t held;                      // locks held now, all together
// one thread: taking a held one would wait for ever. (The Bochs tests make their card without one)
static void IOLockLock(IOLock *l) { held++; if (l) { CHECK(!l->held); l->held = true; } }
static void IOLockUnlock(IOLock *l) { held--; if (l) { CHECK(l->held); l->held = false; } }
struct IOSimpleLock { bool held; };
static IOSimpleLock aSpin;
static void (*otherCPU)();           // runs whenever the registers are free
static IOSimpleLock *IOSimpleLockAlloc() { return no() ? nullptr : (locks++, &aSpin); }
static void IOSimpleLockFree(IOSimpleLock *) { locks--; }
static int IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { CHECK(!l->held); l->held = true; return 0; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, int) { l->held = false; if (otherCPU) otherCPU(); }

#include "../shared/pci_back.h"
#include "hw_intel.cpp"
namespace vga {                      // its register names are Intel's too
static void cardWrite(FBHW *h, uint32_t off, uint16_t v);
static void (*bus)();                // before each read: is the card there again?
static uint16_t cardRead(FBHW *h, uint32_t off) { if (bus) bus(); return rd16(h, off); }
#define wr16 cardWrite
#define rd16 cardRead
#include "hw_bochs.cpp"
#undef wr16
#undef rd16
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
#include "svga3d.h"
// the 3D side is another file with its own test; here: when it is called, and never with the port pair's lock held
static uint32_t s3dGones, s3dTends, s3dSleeps, s3dLocked;
void s3dUnpublish(FBHW *) { s3dLocked += held; }
#include "AnaBusyMarks.h"
static uint32_t marksArg = 1;                         // what the boot argument says
static bool PE_parse_boot_argn(const char *, void *to, int n) { memcpy(to, &marksArg, n); return true; }
enum { kIOServiceSynchronous = 2 };
static AnaMarksSide taken;                            // what a marks service would call
IOService *anaMarksPublish(IOService *, const AnaMarksSide &side) { taken = side; return (IOService *)&taken; }
void s3dTend(FBHW *) { s3dTends++; s3dLocked += held; }
void s3dGone(FBHW *) { s3dGones++; s3dLocked += held; }
void s3dSleep(FBHW *) { s3dSleeps++; s3dLocked += held; }
#include <new>
struct PE_Video { uint64_t v_baseAddr, v_width, v_height; };
struct IOPlatformExpert { int getConsoleInfo(PE_Video *) { return 1; } };
class IOService { public: void terminate(int) {} void release() {} static IOPlatformExpert *getPlatform() { static IOPlatformExpert p; return &p; } };
#define IOMallocPageable(n, a) malloc(n)
#define IOFreePageable(p, n) free(p)
enum { page_size = 4096 };
// a VMware card behind its two ports; away: it answers with ones, as one that has no power yet
static uint32_t cardReg[1024], cardAt;
static bool cardAway, needsAddresses;       // the second: it answers once its config space is filled in again
static bool away() { return cardAway && !(needsAddresses && cfg[4] == 0xc0000008 && (cfg[1] & 1)); }
static bool staysOn;                         // it takes no "off"
static void out32(uint16_t p, uint32_t v) { if (p & 1) { if (!away() && !(staysOn && cardAt == kSvgaRegEnable && !v)) cardReg[cardAt] = v; } else cardAt = v; }
static uint32_t in32(uint16_t) { return away() ? ~0u : cardAt == kSvgaRegStride ? cardReg[kSvgaRegWidth] * 4 : cardReg[cardAt]; }
#define SVGA_TEST_PORTS
namespace vmw {
#include "hw_svga.cpp"
}

static std::vector<uint32_t> regs;
static FBMode offered[128];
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
static uint32_t setSizes[4];                     // the PIPESRC of the last sets, the newest first
static bool lightsUp(IDisp *d) { sets++; return d->on = !(setsFail && setsFail--); }
static int pipesLit = 1, others;                 // by the firmware; 1: the others can be ours, 0: they stay
bool idProbe(IDisp *d)
{
	if (!pipeAtStart) return false;
	d->pipe = d->trans = 0; d->ddi = 1; d->link = kIDDVI; d->pipes = pipesLit; return d->on = true;
}
bool idCanSetModes(const IDisp *d) { return d->cold || d->pipes == 1; }
bool idFwOnly(IDisp *d, IDisp *work) { CHECK(work && d->on && d->sink.edidLen && !d->out[0]); if (others) d->pipes = 1; return others; }
static int leaves;                               // while everything is off: 1 the monitor is pulled, 2 it says nothing any more
bool idColdStart(IDisp *d) { if (leaves) monitorIn[1] = 0; if (leaves == 1) plugged = 0; d->on = false; d->sink = IDSink{}; d->pipe = d->trans = 0; d->ddi = 1; d->link = kIDDVI; d->cold = true; idFindMonitor(d, plugged); return true; }
static bool answers = true;
bool idAnswers(IDisp *) { return answers; }
static bool linkLost;
bool idLinkLost(IDisp *) { return linkLost; }
uint32_t idPlugged(IDisp *) { return plugged; }
static uint32_t joins = 1;                  // further outputs the chip lets in
bool idJoin(IDisp *d, IDisp *lead)
{
	CHECK(lead->gen == kIDHaswell ? lead->on || lead->cold : lead->cold && !lead->on);
	uint32_t n = 1;
	while (n < kIDOuts && lead->out[n]) n++;
	if (n == kIDOuts || n > joins) return false;
	*d = IDisp{};
	d->io = lead->io; d->gen = lead->gen; d->lead = lead; d->num = n; d->pipe = d->trans = (int)n; d->ddi = 1; d->link = kIDDVI; d->cold = true;
	lead->out[0] = lead;
	lead->out[n] = d;
	return true;
}
uint32_t idTaken(const IDisp *d)
{
	uint32_t m = 0;
	for (const IDisp *o : idChip(d)->out) if (o && o->num != d->num && (o->on || o->sink.edidLen)) m |= 1u << o->ddi;
	return m;
}
void idDrop(IDisp *d) { d->sink = IDSink{}; }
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
uint32_t idEdidModes(const uint8_t *, uint32_t len, FBMode *m, uint32_t, IDEdidWork *) { memcpy((void *)m, offered, sizeof offered); return len ? offeredN : 0; }
static void sockets(uint32_t p, uint8_t b, uint8_t c, uint8_t dd) { plugged = p; monitorIn[1] = b; monitorIn[2] = c; monitorIn[3] = dd; }
bool idModeOK(const IDisp *, const FBMode &) { return true; }
bool idCompute(const IDisp *, const FBMode &m, const IDSurface &, IDState *s) { *s = IDState{}; s->pipesrc = (uint32_t)m.srcW << 16 | m.srcH; s->pclkKHz = m.pclkKHz; return true; }
static int armed, powers;
static bool powerFails;
bool idSetPower(IDisp *d, bool on)
{
	powers++;
	if (on == d->on || (d->gen == kIDGen9 && !d->g9.armed && !d->cold)) return true;
	if (d->g9.armed) return !powerFails && ((d->on = on), true);
	if (!on) { d->on = false; return true; }
	if (d->asleep && !idResume(d)) return false;
	return lightsUp(d);
}
static bool keeps = true, comesBack = true;
static int kept, returned;
bool idFwKeep(IDisp *d, IDisp *was) { kept++; if (!keeps) return false; CHECK(d->on && !d->cold); *was = *d; return idReadSink(d); }
bool idFwBack(IDisp *d, const IDisp *was) { returned++; *d = *was; return d->on = comesBack; }
bool idGen9Arm(IDisp *d) { armed++; return d->g9.armed = true; }
static int resumeFails;
bool idResume(IDisp *d) { return !(d->asleep = resumeFails && resumeFails--); }
static void (*halfway)();          // while an output is set up: its clock runs already
bool idSetMode(IDisp *d, IDState *s)
{
	if (halfway) { const bool was = d->on; d->on = true; halfway(); d->on = was; }
	for (int i = 3; i; i--) setSizes[i] = setSizes[i - 1];
	setSizes[0] = s->pipesrc;
	if (d->asleep && !idResume(d)) return false;
	if (!lightsUp(d)) return false;
	d->cur = *s;
	return true;
}
bool idRestoreFirmware(IDisp *) { return true; }
bool idClockOn(IDisp *d) { return d->io.rd(d->io.ctx, CLOCK) != 0; }
static int irqsOn;
void idIrqEnable(IDisp *, bool, bool) { irqsOn++; }
void idIrqDisable(IDisp *) { irqsOn--; }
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

// a WindowServer that starts while the screen is off: the plane has no clock and must not be asked
static void testFlipWhileOff()
{
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0) && intelPower(&h, false) && !I(&h)->d.on);
	const uint32_t at = 0x70184 + (uint32_t)h.pipe * 0x1000, was = reg(at);
	reg(at) = 64;                                           // what a dead register may answer
	CHECK(intelFlipMemory(&h));
	reg(at) = was;
	intelStop(&h);
	intelFree(&h);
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
	CHECK(intelMonitorThere(&h));
	in->d.irqHpd = kIDSockets;                              // the interrupt works: looked at all the same, an edge may be lost
	CHECK(intelLookAgain(&h) == 2000);
	in->d.irqHpd = 0;
	answers = false;                                        // the chip is gone
	CHECK(!intelMonitorThere(&h));
	answers = true;
	sets = 0;
	sockets(0, 0, 0, 0);
	CHECK(intelSocketsChanged(&h) && intelReplug(&h) == 4 && intelLookAgain(&h) == 1000 && !intelNoMonitor(&h));
	later(1);
	CHECK(intelSocketsChanged(&h) && intelReplug(&h) == 4);
	later(1);
	CHECK(intelMonitorThere(&h));                           // not sure yet
	CHECK(intelReplug(&h) == 1 && intelNoMonitor(&h) && !sets && in->d.on);      // the picture runs on
	CHECK(!intelMonitorThere(&h));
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
	// pulled while WindowServer starts over and over (the 3D driver gave up) and turns the output on every five seconds: told all the same
	back();
	CHECK(intelReplug(&h) == 3 && intelMonitorThere(&h));
	later(11);
	CHECK(intelReplug(&h) == 2);
	sockets(0, 0, 0, 0);
	{
		int s = 0;
		for (; s < 60 && !intelNoMonitor(&h); s++) {
			if (s % 5 == 0) CHECK(intelPower(&h, false) && intelPower(&h, true));
			intelReplug(&h);
			later(1);
		}
		CHECK(s > 10 && s <= 26 && !intelMonitorThere(&h));
	}
	// the next time a monitor that wakes slowly has its ten seconds again
	back();
	CHECK(intelReplug(&h) == 3 && intelPower(&h, false));
	sockets(0, 0, 0, 0);
	CHECK(intelReplug(&h) == 4);
	later(30);
	CHECK(intelPower(&h, true));
	for (int i = 0; i < 6; i++) { CHECK(intelReplug(&h) == 4 && !intelNoMonitor(&h)); later(1); }
	later(5);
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
	CHECK(!intelMonitorThere(&h));                          // and nobody may count on hearing of it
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
static void off(FBHW *a, FBHW *b);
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
			CHECK(r[XRES] == 1280 && r[YRES] == 800 && r[VIRT_W] == virt && (r[vga::ENABLE] & 0x41) == 0x41 && cleared == asleep);      // the desktop is not shown on a locked screen
		}
		vga::bochsStop(&h);
	}
}

// config space as macOS sets it up, and as it is after the card had no power
static void config(uint32_t id, bool addresses)
{
	memset(cfg, 0, sizeof(cfg));
	cfg[0] = id; cfg[0x2c / 4] = 0x11001af4;
	if (addresses) { cfg[1] = 7; cfg[4] = 0xc0000008; cfg[5] = 0xd0000008; cfg[6] = 0xe0000000; }
}

// The card is off the bus, asleep or not, and comes back without addresses, which nobody but the driver writes back.
static void testBochsAddresses()
{
	using namespace vga;
	for (bool asleep : {true, false}) for (bool late : {false, true}) {
		FBHW h;
		config(0x11111234, true);
		bochs(&h, 1280, 800, 1280);
		uint16_t *r = (uint16_t *)&regs[0x500 / 4];
		CHECK(vga::bochsProbe(&h) && vga::bochsStart(&h) && vga::bochsAnswers(&h));
		cfgUsed = 0;
		vga::bochsLook(&h);
		CHECK(!cfgUsed);                                    // all is well: nothing in config space
		if (asleep) vga::bochsSleep(&h);
		regs.assign(0x1000 / 4, 0xffffffff);
		cfgGone = true;
		cfgUsed = 0;
		if (asleep) { vga::bochsLook(&h); CHECK(!cfgUsed); }     // nor while the machine sleeps
		if (late) {
			if (asleep) CHECK(!vga::bochsWake(&h));
			CHECK(!vga::bochsAnswers(&h));
			vga::bochsLook(&h);
			CHECK(!vga::bochsAnswers(&h));
		}
		cfgGone = false;
		cleared = 0;
		config(0x11111234, false);
		// the registers are there once the addresses are
		struct Bus { static void on() { if (cfg[6] == 0xe0000000 && (cfg[1] & 2) && regs[0x500 / 4] == ~0u) {
			regs.assign(0x1000 / 4, 0); uint16_t *q = (uint16_t *)&regs[0x500 / 4]; q[ID] = 0xB0C5; q[VMEM64K] = 256; } } };
		bus = Bus::on;
		if (asleep && !late) CHECK(vga::bochsWake(&h)); else vga::bochsLook(&h);
		bus = nullptr;
		CHECK(cfg[4] == 0xc0000008 && cfg[6] == 0xe0000000 && (cfg[1] & 3) == 3);
		CHECK(vga::bochsAnswers(&h) && r[XRES] == 1280 && (r[vga::ENABLE] & 0x41) == 0x41);
		CHECK(cleared == (asleep && late));                 // no desktop on a locked screen, no black one on a running desktop
		// another card in its place gets nothing
		regs.assign(0x1000 / 4, 0xffffffff);
		config(0x22222222, false);
		vga::bochsLook(&h);
		CHECK(!cfg[4] && !cfg[6] && !cfg[1]);
		vga::bochsStop(&h);
	}
}

static void testSvgaAddresses()
{
	static uint32_t ring[65536 / 4];
	for (bool asleep : {true, false}) for (uint32_t late : {0u, 200u, 5000u}) {
		FBHW h = FBHW{};
		vmw::Svga s;
		config(0x040515ad, true);
		memset(cardReg, 0, sizeof(cardReg));
		cardReg[kSvgaRegMaxWidth] = 2560; cardReg[kSvgaRegMaxHeight] = 1600; cardReg[kSvgaRegVramSize] = 16 << 20;
		cardReg[kSvgaRegMemSize] = sizeof(ring); cardReg[kSvgaRegMemRegs] = 293;
		s.io.port = 0x10; s.io.fifo = ring; s.io.fifoBytes = sizeof(ring); s.lock = &aLock; s.card.vram = 16 << 20;
		h.kind = kFBSvga; h.pci = &pci; h.svga = &s; h.native.srcW = 640; h.native.srcH = 480; h.surfMax = 16 << 20;
		CHECK(vmw::svgaStart(&h) && vmw::svgaAnswers(&h));
		bool sent = false;
		static uint8_t picture[640 * 480 * 4];
		memset(picture, 0x55, sizeof(picture));
		s.vram = picture;
		// the 3D side switches it off and on: the same picture stands there again, and it hears whether the card was off
		const uint32_t gones = s3dGones, sleeps = s3dSleeps;
		CHECK(vmw::svgaReset(&h) && s.card.up && cardReg[kSvgaRegEnable] & 1 && cardReg[kSvgaRegWidth] == 640 && picture[0] == 0x55);
		staysOn = true;
		CHECK(!vmw::svgaReset(&h) && s.card.up);
		staysOn = false;
		if (asleep) vmw::svgaSleep(&h);
		CHECK(s3dSleeps == sleeps + asleep);
		cardReg[kSvgaRegEnable] = cardReg[kSvgaRegWidth] = 0;
		cardAway = cfgGone = true;
		cfgUsed = 0;
		if (asleep) { for (int i = 0; i < 100; i++) vmw::svgaRefresh(&h, &sent); CHECK(!cfgUsed); }
		if (late) {
			if (asleep) CHECK(!vmw::svgaWake(&h) && !vmw::svgaAnswers(&h));
			for (uint32_t i = 0; i < late; i++) vmw::svgaRefresh(&h, &sent);
			CHECK(!s.card.up);
		}
		cfgGone = false;
		config(0x040515ad, false);
		needsAddresses = true;
		if (asleep && !late) CHECK(vmw::svgaWake(&h));
		for (uint32_t i = 0; i < 130; i++) vmw::svgaRefresh(&h, &sent);        // about 2 s
		needsAddresses = cardAway = false;
		CHECK(s3dGones == gones + !asleep && s3dTends && !s3dLocked && !held);
		CHECK(cfg[4] == 0xc0000008 && cfg[5] == 0xd0000008 && (cfg[1] & 7) == 7);
		CHECK(s.card.up && cardReg[kSvgaRegWidth] == 640 && cardReg[kSvgaRegEnable] & 1 && !s.wakes && !s.away);
		CHECK(picture[0] == (asleep && late ? 0 : 0x55) && picture[sizeof(picture) - 1] == picture[0]);
		if (s.shadow) free(s.shadow);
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
		// the chip's vertical blank, but nobody who goes round the sockets: the firmware's output stays where it is
		const int irqs = irqsOn;
		intelIrqEnable(&h, true);
		CHECK(irqsOn == irqs + !!flag && intelInterrupts(&h) == !!flag && !intelLookAgain(&h));
		intelIrqEnable(&h, false);
		CHECK(irqsOn == irqs);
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

// Gen9 with nothing on screen (handed to a VM): started from nothing with the same flag, without it left alone
static void testGen9Cold()
{
	pipeAtStart = false;
	for (uint32_t flag : {0u, (uint32_t)kANFBGen9Off, (uint32_t)kANFBModes})
		for (bool monitor : {true, false}) {
			FBHW h;
			firmware(&h, 1920, 1080, 1920 * 4 / 64);
			h.kind = kFBIntelGen9;
			h.deviceID = 0x1912;
			h.flags = kANFBEnable | flag;
			sockets(monitor ? 2 : 0, monitor, 0, 0);
			offered[0] = mode(1440, 900);
			offeredN = 1;
			armed = powers = sets = 0;
			CHECK(intelProbe(&h) == !!flag);
			if (!flag) { intelFree(&h); continue; }
			CHECK(intelStart(&h) && intelSetsModes(&h) && !armed && I(&h)->d.cold);
			CHECK(monitor == I(&h)->d.on && sets == monitor);
			if (monitor) CHECK(intelPower(&h, false) && !I(&h)->d.on && intelPower(&h, true) && I(&h)->d.on);
			intelStop(&h);
			intelFree(&h);
		}
	pipeAtStart = true;
	sockets(2, 1, 0, 0);
}

// Gen9 that shows the firmware's picture: modes of our own in its place, or that picture again
static void shows(FBHW *h, uint32_t flags)
{
	firmware(h, 1920, 1080, 1920 * 4 / 64);
	h->kind = kFBIntelGen9;
	h->deviceID = 0x1912;
	h->flags = kANFBEnable | kANFBScaled | flags;
	reg(PLANE_CTL) = ENABLE | 4u << 24;
	reg(PLANE_SIZE) = 1079u << 16 | 1919;
	pipeAtStart = true;
	offered[0] = mode(2560, 1440);
	offeredN = 1;
	armed = powers = sets = setsFail = kept = returned = leaves = 0;
	keeps = comesBack = true;
}
static bool sameMode(const FBMode &a, const FBMode &b) { return a.srcW == b.srcW && a.srcH == b.srcH && a.pclkKHz == b.pclkKHz && a.hActive == b.hActive; }
static void testTake()
{
	const uint32_t take = kANFBGen9Off | kANFBGen9Take;
	FBHW h, b;
	// taken over: every mode, and the second monitor
	for (bool second : {true, false}) {
		sockets(second ? 0b1010 : 2, 1, 0, second ? 5 : 0);
		shows(&h, take);
		b = FBHW{};
		CHECK(intelProbe(&h) && I(&h)->d.on && intelStart(&h) && kept == 1 && !returned && !armed);
		CHECK(intelSetsModes(&h) && I(&h)->d.on && I(&h)->d.cold && h.modes[h.curMode].srcW == 2560 && intelHeads(&h) == 2);
		CHECK(intelAttachHead(&b, &h, 1) && intelStart(&b) && kept == 1 && I(&b)->d.on == second && intelNoMonitor(&b) == !second);
		CHECK(intelPower(&h, false) && !I(&h)->d.on && intelPower(&h, true) && I(&h)->d.on);
		off(&h, &b);
	}
	// not taken, or given back: exactly today's driver
	enum { kNoFlag, kRefused, kNoMode, kNoModeFits, kSilent, kWays };
	for (int way = 0; way < kWays; way++) {
		sockets(way == kSilent ? 2 : 0b1010, 1, 0, way == kSilent ? 0 : 5);      // (with a second one the start goes on there)
		shows(&h, way == kNoFlag ? (uint32_t)kANFBGen9Off : take);
		CHECK(intelProbe(&h));
		const FBMode native = h.native;
		const uint64_t at = h.surfOffset, max = h.surfMax;
		const uint32_t stride = h.stride;
		if (way == kRefused) keeps = false;
		if (way == kNoMode) setsFail = 1000;
		if (way == kNoModeFits) offeredN = 0;
		if (way == kSilent) leaves = 2;
		const bool started = intelStart(&h);
		CHECK(started && kept == (way != kNoFlag) && returned == (way == kNoMode || way == kSilent) && (way == kNoMode ? sets > 0 : !sets));
		CHECK(I(&h)->d.on && !I(&h)->d.cold && !intelSetsModes(&h) && !intelNoMonitor(&h) && intelHeads(&h) == 1 && !intelAttachHead(&b, &h, 1) && armed == 1);
		CHECK(sameMode(h.native, native) && h.surfOffset == at && h.surfMax == max && h.stride == stride && h.modeCount && !h.curMode && sameMode(h.modes[0], native));
		setsFail = 0;
		CHECK(intelPower(&h, false) && !I(&h)->d.on && intelPower(&h, true) && I(&h)->d.on);
		intelStop(&h);
		intelFree(&h);
		CHECK(!locks);
	}
	// pulled meanwhile: no picture to go back to; macOS starts without a monitor and takes the next one
	sockets(2, 1, 0, 0);
	shows(&h, take);
	leaves = 1;
	CHECK(intelProbe(&h) && intelStart(&h) && !returned && intelNoMonitor(&h) && intelSetsModes(&h) && !I(&h)->d.on);
	leaves = 0;
	sockets(4, 0, 7, 0);
	CHECK(intelReplug(&h) == 3 && I(&h)->d.on && h.ddi == 2);
	intelStop(&h);
	intelFree(&h);
	// neither: the start says so, and nothing stays behind
	sockets(2, 1, 0, 0);
	shows(&h, take);
	setsFail = 1000;
	comesBack = false;
	CHECK(intelProbe(&h) && !intelStart(&h) && returned == 1);
	intelFree(&h);
	CHECK(!locks);
	// every piece of memory refused once: a picture all the same
	bool all = false;
	int gaveUp = 0;
	for (int i = 1; !all; i++) {
		sockets(0b1010, 1, 0, 5);
		shows(&h, take);
		b = FBHW{};
		asked = 0;
		refuse = i;
		if (intelProbe(&h)) {
			if (intelStart(&h)) {
				CHECK(I(&h)->d.on);
				if (intelHeads(&h) == 2 && intelAttachHead(&b, &h, 1)) { if (intelStart(&b)) intelStop(&b); intelFree(&b); }
				CHECK(I(&h)->d.on);
				intelStop(&h);
			} else gaveUp++;
		}
		all = asked < i;
		refuse = 0;
		intelFree(&h);
		CHECK(!locks);
	}
	CHECK(!gaveUp);
	shows(&h, 0);
	sockets(2, 1, 0, 0);
}

// Gen9 as every installation starts it (anfb=5): one output at the firmware's timing, however many monitors are plugged in, and not one
// register written. So the data buffer keeps the firmware's share too: parts for several outputs come with a mode of ours only
static void testGen9Installed()
{
	for (uint16_t id : {0x1902, 0x1912, 0x1916, 0x191b, 0x5902, 0x5912, 0x5916, 0x591b, 0x3e92, 0x3e9b, 0x9bc5, 0x87c0})
		for (bool lit : {true, false}) {
			FBHW h, b = {};
			sockets(0b1110, 1, 5, 7);
			shows(&h, 0);
			CHECK(intelKind(id) == kFBIntelGen9);
			h.deviceID = id;
			h.flags = 5;
			pipeAtStart = lit;
			const std::vector<uint32_t> was = regs;
			CHECK(intelProbe(&h) == lit);                             // nothing on screen: left alone
			if (lit) {
				const FBMode native = h.native;
				CHECK(intelStart(&h) && intelHeads(&h) == 1 && !intelAttachHead(&b, &h, 1) && !intelAttachHead(&b, &h, 2));
				CHECK(h.modeCount == 1 && !h.curMode && sameMode(h.modes[0], native) && native.srcW == 1920 && native.srcH == 1080);
				CHECK(!intelSetsModes(&h) && !intelSwitches(&h) && !intelInterrupts(&h) && !h.hwCursor && !I(&h)->d.cold);
				CHECK(intelPower(&h, false) && intelPower(&h, true) && I(&h)->d.on);
				intelStop(&h);
			}
			CHECK(regs == was && !sets && !armed && !powers && !kept);
			intelFree(&h);
			CHECK(!locks);
		}
	pipeAtStart = true;
	sockets(2, 1, 0, 0);
}

// WindowServer's marks: the pipe's frame waits for the drawing given to the card before it, and one that went to the screen too early
// is shown again when the drawing is done
struct Marks { AnaMarksSide side; };
static void testSvgaMarks()
{
	FBHW h = {};
	IOPCIDevice pci;
	vmw::Svga s;
	std::vector<uint8_t> screen(4096 * 64);
	IOLock ports = {}, marks = {};
	s.lock = &ports; s.markLock = &marks;
	s.vram = screen.data();
	s.card.width = 64; s.card.height = 16; s.card.stride = 256; s.card.up = s.watching = true;
	h.kind = kFBSvga; h.pci = &pci; h.svga = &s;
	int task = 0, other = 0;
	uint64_t mark = 0;
	vmw::svgaMarksPublish(nullptr, &h);
	CHECK(!s.markService && !vmw::svgaSurfaceBusy(&h, 7, &mark));         // no 3D side: nothing to wait for
	h.svga3d = &s;
	marksArg = 0;
	vmw::svgaMarksPublish(nullptr, &h);
	CHECK(!s.markService);                                                  // ansvgamarks=0
	marksArg = 1;
	vmw::svgaMarksPublish(nullptr, &h);
	CHECK(s.markService && !taken.isServer(taken.card, nullptr) && !taken.isServer(taken.card, &task));
	vmw::svgaServer(&h, &task);
	CHECK(taken.isServer(taken.card, &task) && !taken.isServer(taken.card, &other));
	IOMemoryDescriptor a, b;
	a.b.assign(4096, 0x11); b.b.assign(4096, 0x77);
	AnaScanoutFrame fa = {}, fb = {};
	fa.md = &a; fa.sid = 7; fa.w = 64; fa.h = 16; fa.stride = 256; fa.format = 'BGRA';
	fb = fa; fb.md = &b; fb.sid = 8;
	CHECK(taken.busy(taken.card, 7, 0, true) == kIOReturnBadArgument);
	// only surfaces the display has asked about (AnaBusyMarks.h): refused, WindowServer waits by itself
	auto asked = [&](uint32_t sid) { uint64_t m = 0; return !vmw::svgaSurfaceBusy(&h, sid, &m) && !m; };
	CHECK(taken.busy(taken.card, 7, 1, true) == kIOReturnNoResources);
	CHECK(asked(7) && asked(8) && asked(9)); mark = 0;
	CHECK(taken.busy(taken.card, 7, 1, true) == kIOReturnSuccess && vmw::svgaSurfaceBusy(&h, 7, &mark) && mark == 1);
	CHECK(taken.busy(taken.card, 7, 2, true) == kIOReturnSuccess);           // the next frame's drawing doesn't hold this one
	taken.busy(taken.card, 7, 1, false);
	CHECK(!vmw::svgaSurfaceBusy(&h, 7, &mark));
	taken.busy(taken.card, 7, 2, false);
	// shown before its drawing was done: the pixels that come later get to the screen
	taken.busy(taken.card, 7, 3, true); mark = 0;
	CHECK(vmw::svgaSurfaceBusy(&h, 7, &mark) && mark == 3);
	CHECK(vmw::svgaFlipShow(&h, &fa) == kIOReturnSuccess && screen[0] == 0x11);
	memset(a.b.data(), 0x22, 4096);
	taken.busy(taken.card, 7, 3, false);
	CHECK(screen[0] == 0x22 && !s.lateFrame.md);
	// not when a newer frame is there already
	taken.busy(taken.card, 7, 4, true); mark = 0;
	CHECK(vmw::svgaSurfaceBusy(&h, 7, &mark) && vmw::svgaFlipShow(&h, &fa) == kIOReturnSuccess);
	mark = 0;
	CHECK(!vmw::svgaSurfaceBusy(&h, 8, &mark) && vmw::svgaFlipShow(&h, &fb) == kIOReturnSuccess && screen[0] == 0x77);
	taken.busy(taken.card, 7, 4, false);
	CHECK(screen[0] == 0x77);
	// a newer frame that still waits: the older one's end doesn't show it, its own end before it is shown shows nothing
	taken.busy(taken.card, 7, 5, true); mark = 0;
	CHECK(vmw::svgaSurfaceBusy(&h, 7, &mark) && vmw::svgaFlipShow(&h, &fa) == kIOReturnSuccess && screen[0] == 0x22);
	taken.busy(taken.card, 8, 6, true); mark = 0;
	CHECK(vmw::svgaSurfaceBusy(&h, 8, &mark));
	memset(a.b.data(), 0x33, 4096);
	taken.busy(taken.card, 8, 6, false);
	CHECK(screen[0] == 0x22);
	// all places taken: WindowServer waits by itself
	for (uint64_t i = 0; i < AnaBusyMarks::kN; i++) taken.busy(taken.card, 9, 100 + i, true);
	CHECK(taken.busy(taken.card, 9, 999, true) == kIOReturnNoResources);
	vmw::svgaServer(&h, &other);
	CHECK(!s.lateFrame.md && taken.busy(taken.card, 9, 1, true) == kIOReturnNoResources);       // another server: nothing shown yet
	CHECK(asked(9) && taken.busy(taken.card, 9, 1, true) == kIOReturnSuccess && !held);
	s.markService = nullptr;
	free(s.band);                                                           // svgaFree does it in the kext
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

static FBMode rate(uint32_t w, uint32_t h, uint32_t mHz)
{
	FBMode m = mode(w, h);
	m.pclkKHz = (uint32_t)(((uint64_t)(w + 160) * (h + 40) * mHz + 999999) / 1000000);
	return m;
}

// a switch that fails: the mode before it is back, not the firmware's; and that one only if nothing else comes up
static void testLastGood()
{
	FBHW h;
	up(&h);
	sockets(2, 1, 0, 0);
	offered[0] = rate(2560, 1440, 59940);
	offered[1] = rate(1920, 1080, 60000);
	offered[2] = rate(1280, 720, 60000);
	offeredN = 3;
	monitorIn[1] = 8;
	CHECK(intelReplug(&h) == 3);
	uint32_t at[3] = {};
	for (uint32_t i = 0; i < h.modeCount; i++) for (int k = 0; k < 3; k++) if (h.modes[i].hActive == offered[k].hActive && h.modes[i].srcW == offered[k].srcW) at[k] = i;
	I(&h)->d.cold = false;                                  // as with the firmware's picture
	CHECK(intelSetMode(&h, at[1]) && h.curMode == at[1]);
	sets = 0;
	setsFail = 1;
	CHECK(!intelSetMode(&h, at[0]) && sets == 2 && h.curMode == at[1] && I(&h)->d.on && I(&h)->ours && setSizes[0] == (1920u << 16 | 1080) && setSizes[1] == (2560u << 16 | 1440));
	CHECK(h.surfMax == I(&h)->fbBytes && h.stride == 1920 * 4);
	sets = 0;
	setsFail = 2;
	CHECK(!intelSetMode(&h, at[2]) && sets == 2 && h.curMode == I(&h)->fwMode && !I(&h)->ours);
	setsFail = 0;
	CHECK(intelSetMode(&h, at[2]) && h.curMode == at[2]);
	intelStop(&h);
	intelFree(&h);
}

// 59.94 beside 60: the firmware's mode is recognized as the one it is, and another monitor goes on at the nearest rate
static void testNearRates()
{
	FBHW h;
	for (uint32_t fw : {59940u, 60000u}) {
		sockets(2, 1, 0, 0);
		pipeAtStart = true;
		firmware(&h, 1920, 1080, 7680);
		offered[0] = rate(1920, 1080, 60000);
		offered[1] = rate(1920, 1080, 59940);
		offered[2] = rate(1920, 1080, 120000);
		offered[3] = rate(1920, 1080, 119880);
		offeredN = 4;
		CHECK(intelProbe(&h));
		I(&h)->d.fwMode = rate(1920, 1080, fw);
		CHECK(intelStart(&h) && h.modeCount == 4 && I(&h)->fwMode == (fw == 60000 ? 0u : 1u));
		CHECK(intelSetMode(&h, 3));
		offered[1] = rate(1920, 1080, 119880);
		offered[2] = rate(1920, 1080, 59940);
		offered[3] = rate(1920, 1080, 120000);
		monitorIn[1] = 9;
		CHECK(intelReplug(&h) == 3 && h.modes[h.curMode].refreshMilliHz() / 10 == 11988);
		intelStop(&h);
		intelFree(&h);
	}
}

// more modes than there is room for: the small ones go, never the preferred one or the firmware's
static void testManyModes()
{
	FBHW h;
	sockets(2, 1, 0, 0);
	pipeAtStart = true;
	firmware(&h, 648, 480, 2624);
	offeredN = 0;
	offered[offeredN++] = rate(640, 480, 60000);            // the preferred one is the smallest
	offered[offeredN++] = rate(648, 480, 60000);            // the firmware's the second
	for (uint32_t i = 0; i < 100; i++) offered[offeredN++] = rate(800 + 8 * i, 600, 60000);
	CHECK(intelProbe(&h) && intelStart(&h));
	CHECK(h.modeCount == FB_MAX_MODES - 1 && h.modes[0].hActive == 640 && I(&h)->fwMode == 1 && h.modes[1].hActive == 648);
	uint32_t least = 9999, most = 0;
	for (uint32_t i = 2; i < h.modeCount; i++) { least = h.modes[i].hActive < least ? h.modes[i].hActive : least; most = h.modes[i].hActive > most ? h.modes[i].hActive : most; }
	CHECK(most == 800 + 8 * 99 && least == 800 + 8 * (100 - (FB_MAX_MODES - 3)));
	intelStop(&h);
	intelFree(&h);
	// the firmware's further down, and the small ones last: they don't push a larger one out
	firmware(&h, 700, 600, 2816);
	offeredN = 0;
	offered[offeredN++] = rate(1920, 1080, 60000);
	for (uint32_t i = 0; i < 100; i++) { offered[offeredN++] = rate(i == 5 ? 700 : 1600 - 8 * i, 600, 60000); }
	CHECK(intelProbe(&h) && intelStart(&h) && I(&h)->fwMode == 6 && h.modes[6].hActive == 700);
	least = 9999;
	for (uint32_t i = 0; i < h.modeCount; i++) if (i != 6) least = h.modes[i].hActive < least ? h.modes[i].hActive : least;
	CHECK(h.modeCount == FB_MAX_MODES - 1 && least == 1600 - 8 * (FB_MAX_MODES - 3));
	offered[offeredN++] = rate(2048, 1080, 60000);
	offered[offeredN++] = rate(2056, 1080, 60000);
	for (uint32_t i = 0; i < 60; i++) offered[offeredN < 127 ? offeredN++ : 126] = rate(2064 + 8 * i, 1080, 60000);
	intelStop(&h);
	intelFree(&h);
	firmware(&h, 700, 600, 2816);
	CHECK(intelProbe(&h) && intelStart(&h) && I(&h)->fwMode == 6 && h.modes[6].hActive == 700 && h.modes[0].hActive == 1920);
	intelStop(&h);
	intelFree(&h);
	offeredN = 102;
	// none is the firmware's: its own one has the last place
	firmware(&h, 1000, 700, 4032);
	CHECK(intelProbe(&h) && intelStart(&h) && h.modeCount == FB_MAX_MODES && I(&h)->fwMode == FB_MAX_MODES - 1 && h.modes[FB_MAX_MODES - 1].hActive == 1000);
	intelStop(&h);
	intelFree(&h);
}

// "looks like" sizes for a large monitor: entries of their own behind the monitor's, which all stay as they are
static void testSharp()
{
	struct { uint32_t w, h, n; uint32_t src[4]; } T[] = {
		{3840, 2160, 3, {3840, 3360, 3200, 0}}, {2880, 1800, 1, {2880, 0, 0, 0}}, {2560, 1440, 0, {}}, {3440, 1440, 0, {}}, {1920, 1080, 0, {}}};
	for (auto &t : T) {
		FBHW h;
		sockets(2, 1, 0, 0);
		pipeAtStart = true;
		firmware(&h, t.w, t.h, t.w * 4);
		offered[0] = rate(t.w, t.h, 30000);
		offered[1] = rate(t.w, t.h, 60000);
		offered[2] = rate(1280, 720, 60000);
		offered[3] = rate(4096, 2160, 24000);           // cinema's size: larger, and nothing is made from it
		offeredN = 4;
		CHECK(intelProbe(&h));
		I(&h)->d.fwMode = offered[1];
		CHECK(intelStart(&h) && I(&h)->fwMode == 1 && !h.modes[h.curMode].sharp && h.modeCount == 4 + t.n);
		for (uint32_t i = 0; i < 4; i++) CHECK(!h.modes[i].sharp && !h.modes[i].scaled && h.modes[i].srcW == offered[i].srcW);
		for (uint32_t i = 0; i < t.n; i++) {
			const FBMode &m = h.modes[4 + i];
			CHECK(m.sharp && !m.preferred && m.srcW == t.src[i] && m.srcH == (t.src[i] * t.h + t.w / 2) / t.w && m.hActive == t.w && m.vActive == t.h);
			CHECK(m.scaled == (i > 0) && m.refreshMilliHz() / 10 == 6000 && !(m.srcW & 7) && !(m.srcH & 1));
			CHECK(intelSetMode(&h, 4 + i) && h.stride >= m.srcW * 4);
		}
		intelStop(&h);
		intelFree(&h);
	}
}

// Metal's screens: three while the monitor's modes leave room for them, two for 4K, none that is smaller than a mode
static void testFlipRoom()
{
	static const struct { uint32_t w, h; int n; } t[] = {{1920, 1080, 3}, {3440, 1440, 3}, {3840, 2160, 2}, {4096, 2304, 2}};
	for (auto &x : t) {
		FBHW h;
		sockets(2, 1, 0, 0);
		pipeAtStart = true;
		firmware(&h, 1024, 768, 4096);
		offered[0] = rate(x.w, x.h, 30000);
		offeredN = 1;
		CHECK(intelProbe(&h) && intelStart(&h) && intelSetMode(&h, 0));
		CHECK(intelFlipMemory(&h) && I(&h)->flip.n == x.n && I(&h)->flipBytes >= (uint64_t)strideFor(h.modes[0]) * x.h);
		intelStop(&h);
		intelFree(&h);
	}
}

// macOS's colour table: with the output on, never while it is off, without a clock, or half set up; and the cursor goes through it too.
// (One value in every entry: these registers don't know which entry was asked for. The table itself: intel_colour_test.cpp.)
static FBHW *coloured; static int half;
static void testColour()
{
	static AnaRamp t;
	const uint16_t full[2] = {65535, 65535};
	CHECK(t.set(1, 2, 16, full));
	FBHW h;
	up(&h);
	CHECK(intelSetMode(&h, 0));
	const uint32_t MODE = 0x4A480, DATA = 0x4A404, G = 1u << 30;
	CHECK(intelColour(&h, nullptr, true) == IntelColour::kTaken && !reg(DATA) && !(reg(PLANE_CTL) & G));
	intelCursorState(&h, 5, 5, true); CHECK(reg(CUR_CTL) == 0x27);
	const uint32_t surf = reg(PLANE_SURF);
	CHECK(intelColour(&h, &t, true) == IntelColour::kTaken && reg(DATA) == 0x3fffffff && reg(MODE) == 1 && reg(PLANE_CTL) & G && reg(PLANE_SURF) == surf);
	CHECK(reg(CUR_CTL) == (0x27 | 1u << 26));
	intelCursorState(&h, 6, 6, true); CHECK(reg(CUR_CTL) == (0x27 | 1u << 26)); intelCursorState(&h, 6, 6, false); CHECK(!reg(CUR_CTL));
	reg(CLOCK) = 0; reg(DATA) = 7; CHECK(intelColour(&h, &t, true) == IntelColour::kLater && reg(DATA) == 7); reg(CLOCK) = 1;
	coloured = &h; half = -1; halfway = [] { half = intelColour(coloured, &t, true); };
	CHECK(intelSetMode(&h, 1));
	CHECK(half == IntelColour::kLater && reg(DATA) == 7);
	half = -1; linkLost = true;                                          // nor while a lost link is trained again
	CHECK(intelReplug(&h, true) == 2); linkLost = false; halfway = nullptr;
	CHECK(half == IntelColour::kLater && reg(DATA) == 7);
	intelPower(&h, false); CHECK(intelColour(&h, &t, true) == IntelColour::kLater && reg(DATA) == 7);
	intelPower(&h, true); CHECK(intelColour(&h, &t, true) == IntelColour::kTaken && reg(DATA) == 0x3fffffff);
	CHECK(intelColour(&h, nullptr, true) == IntelColour::kTaken && !(reg(PLANE_CTL) & G) && reg(MODE) == 0);
	CHECK(!reg(CUR_CTL) && intelColour(&h, &t, true) == IntelColour::kTaken && !reg(CUR_CTL));      // no cursor on: none switched on
	CHECK(intelColour(&h, nullptr, true) == IntelColour::kTaken && !(reg(PLANE_CTL) & G) && reg(MODE) == 0);
	intelStop(&h); intelFree(&h);
	CHECK(intelColour(&h, &t, true) == IntelColour::kNever);
}

static void socketsAre(uint32_t p, uint8_t b, uint8_t c, uint8_t dd) { sockets(p, b, c, dd); setsFail = 0; }
static void gen9Cold(FBHW *h)
{
	firmware(h, 1024, 768, 4096);
	h->kind = kFBIntelGen9;
	pipeAtStart = false;
	offered[0] = mode(2560, 1440);
	offered[1] = mode(1920, 1080);
	offeredN = 2;
}
static bool two(FBHW *a, FBHW *b)
{
	gen9Cold(a);
	*b = FBHW{};
	return intelProbe(a) && intelStart(a) && intelHeads(a) == 2 && intelAttachHead(b, a, 1) && intelStart(b);
}
// three: each has its own screen, socket and events; one that gets no place leaves two
static void testThree()
{
	FBHW h[3], x = {};
	CHECK(!locks);
	joins = 2;
	socketsAre(0b1110, 1, 5, 7);
	gen9Cold(&h[0]);
	CHECK(intelProbe(&h[0]) && intelStart(&h[0]) && intelHeads(&h[0]) == 3);
	for (uint32_t i = 1; i < 3; i++) { h[i] = FBHW{}; CHECK(intelAttachHead(&h[i], &h[0], i) && intelStart(&h[i]) && h[i].head == i); }
	CHECK(!intelAttachHead(&x, &h[0], 3) && !intelAttachHead(&x, &h[0], 0) && intelHeads(&h[2]) == 3);
	for (int i = 0; i < 3; i++) {
		CHECK(h[i].ddi == i + 1 && h[i].edid[0] == (i ? 3 + 2 * i : 1) && I(&h[i])->d.on && h[i].surfOffset + h[i].surfMax < h[i].apertureLen);
		for (int k = 0; k < i; k++) CHECK(h[i].surfOffset + h[i].surfMax < h[k].surfOffset || h[k].surfOffset + h[k].surfMax < h[i].surfOffset);
	}
	I(&h[0])->d.plugSeen = 8;                      // the third one's socket: every output looks, only that one's link is trained
	sets = 0;
	CHECK(intelReplug(&h[0]) == 2 && intelReplug(&h[1]) == 2 && !sets && intelReplug(&h[2]) == 2 && sets == 1);
	for (auto &o : h) CHECK(!I(&o)->plugSeen);
	I(&h[0])->d.plugSeen = 2;                      // the first one's: the third one hears that it wasn't its own
	sets = 0;
	CHECK(intelReplug(&h[0]) == 2 && sets == 1 && intelReplug(&h[1]) == 2 && intelReplug(&h[2]) == 2 && sets == 1);
	// the third one's monitor is pulled and comes back while the others show
	socketsAre(0b0110, 1, 5, 0);
	later(20);
	CHECK(intelReplug(&h[2]) == 4);
	later(2);
	CHECK(intelReplug(&h[2]) == 1 && intelReplug(&h[0]) == 2 && intelReplug(&h[1]) == 2);
	socketsAre(0b1110, 1, 5, 7);
	CHECK(intelReplug(&h[0]) == 2 && intelReplug(&h[1]) == 2 && intelReplug(&h[2]) == 3 && h[2].ddi == 3);
	for (int i = 2; i >= 0; i--) { intelStop(&h[i]); intelFree(&h[i]); }
	CHECK(!locks);
	joins = 1;
}

// Haswell: beside the firmware's picture, three screens, three cursors and the display pipe's in one aperture
static void testHaswellThree()
{
	FBHW h[3], x = {};
	uint32_t was[512];
	CHECK(!locks);
	joins = 2;
	halfway = nullptr;
	pipeAtStart = true;
	setsFail = 0;
	offered[0] = mode(1920, 1080);
	offeredN = 1;
	for (int flags : {0, (int)kANFBModes}) for (int lit : {1, 2, 3}) for (int give : {0, 1}) {
		if (lit == 1 && give) continue;
		pipesLit = lit; others = give;
		sockets(0b1110, 1, 5, 7);
		firmware(&h[0], 1024, 768, 4096);
		h[0].flags = kANFBEnable | flags;
		const bool ours = flags && (lit == 1 || give);
		CHECK(intelProbe(&h[0]) && intelStart(&h[0]) && I(&h[0])->d.on && intelSetsModes(&h[0]) == ours && intelHeads(&h[0]) == (ours ? 3 : 1));
		intelStop(&h[0]); intelFree(&h[0]);
		CHECK(!locks);
	}
	pipesLit = 1; others = 0;
	pci.mem.len = 128u << 20;
	sockets(0b1110, 1, 5, 7);
	firmware(&h[0], 1024, 768, 4096);
	CHECK(intelProbe(&h[0]) && intelStart(&h[0]) && intelHeads(&h[0]) == 1);
	intelStop(&h[0]); intelFree(&h[0]);
	pci.mem.len = 256u << 20;

	firmware(&h[0], 1024, 768, 4096);
	sets = 0;
	for (uint32_t i = 0; i < 512; i++) was[i] = reg(0x200000 + (65536 - 512 + i) * 4) = 0x1000 + i;
	CHECK(intelProbe(&h[0]) && intelStart(&h[0]) && !sets && I(&h[0])->d.on && !I(&h[0])->ours);         // the picture still stands
	for (uint32_t i = 1; i < 3; i++) { h[i] = FBHW{}; CHECK(intelAttachHead(&h[i], &h[0], i) && intelStart(&h[i]) && I(&h[i])->d.on && h[i].hwCursor && h[i].ddi == (int)i + 1); }
	CHECK(!intelAttachHead(&x, &h[0], 3) && intelSetMode(&h[0], 1) && I(&h[0])->ours);
	{	// Metal: every output has memory for its pipe, with a monitor or without. Only the first flips, the others' frames are copied into what they show
		IOMemoryDescriptor surface;
		surface.b.resize(1920 * 1080 * 4);
		AnaScanoutFrame f = {};
		f.md = &surface; f.w = 1920; f.h = 1080; f.stride = 1920 * 4;
		for (FBHW &o : h) CHECK(intelFlipMemory(&o));
		CHECK(I(&h[0])->flip.n);
		for (int i = 1; i < 3; i++) CHECK(intelFlipMemory(&h[i]) == I(&h[i])->fb && h[i].surfOffset == I(&h[i])->fbGGTT && !I(&h[i])->flip.n && intelFlipShow(&h[i], &f) != kIOReturnSuccess);
	}
	CHECK(h[0].surfOffset == 128u << 20 && h[0].curGGTT == (256u << 20) - 64 * 4096);
	// nobody's place reaches into another's, with what the display engine reads ahead
	CHECK(intelFlipMemory(&h[0]) == I(&h[0])->flipMem[0]);
	struct { uint64_t from, to; } at[16];
	int n = 0;
	at[n++] = {I(&h[0])->fwSurf, I(&h[0])->fwSurf + I(&h[0])->fwMax};
	for (auto &o : h) {
		at[n++] = {o.surfOffset - SCREEN_GUARD * 4096, o.surfOffset + o.surfMax + SCREEN_GUARD * 4096};
		at[n++] = {o.curGGTT - CUR_GUARD * 4096, o.curGGTT + (CUR_PAGES + CUR_GUARD) * 4096};
		for (int i = 0; i < I(&o)->flip.n; i++) at[n++] = {I(&o)->flip.addr[i] - SCREEN_GUARD * 4096, I(&o)->flip.addr[i] + I(&o)->flipBytes + SCREEN_GUARD * 4096};
	}
	CHECK(n >= 9);
	for (int i = 0; i < n; i++) { CHECK(at[i].to <= 256u << 20); for (int k = 0; k < i; k++) CHECK(at[i].to <= at[k].from || at[k].to <= at[i].from); }
	// a frame that was copied is a picture on the later outputs, which have no other; the first one counts what it flips, as ever
	{ const uint64_t f0 = intelFlipFrames(&h[0]); for (auto &o : h) intelCopied(&o); CHECK(intelFlipFrames(&h[0]) == f0 && intelFlipFrames(&h[1]) == 1 && intelFlipFrames(&h[2]) == 1); }
	// each its own cursor, on its own pipe
	for (auto &o : h) intelCursorState(&o, 5, 6, true);
	for (uint32_t i = 0; i < 3; i++) CHECK(reg(CUR_BASE + 0x1000 * i) == h[i].curGGTT && reg(CUR_CTL + 0x1000 * i) & 0x27);
	// the third one's monitor is pulled, the others show on
	sockets(0b0110, 1, 5, 0);
	later(20);
	(void)intelReplug(&h[2]);
	CHECK(I(&h[0])->d.on && I(&h[1])->d.on && h[1].hwCursor);
	// away in any order: the cursors' entries are back as they were
	for (int i : {1, 0, 2}) { intelStop(&h[i]); }
	for (uint32_t i = 0; i < 512; i++) CHECK(reg(0x200000 + (65536 - 512 + i) * 4) == was[i]);
	intelFree(&h[2]); intelFree(&h[1]); intelFree(&h[0]);
	CHECK(!locks);
	joins = 1;
}

static void off(FBHW *a, FBHW *b) { intelStop(b); intelFree(b); intelStop(a); intelFree(a); CHECK(!locks && !b->intel); }

// two framebuffers on one Gen9 chip
static void testTwo()
{
	FBHW a, b, x = {};
	CHECK(!locks);
	socketsAre(0b1010, 1, 0, 5);
	CHECK(two(&a, &b) && a.ddi == 1 && b.ddi == 3 && a.edid[0] == 1 && b.edid[0] == 5 && I(&a)->d.on && I(&b)->d.on && a.head == 0 && b.head == 1);
	CHECK(a.surfOffset + a.surfMax < b.surfOffset && b.surfOffset + b.surfMax < b.apertureLen && b.apertureBase == a.apertureBase);
	CHECK(!intelAttachHead(&x, &a, 2) && !intelAttachHead(&x, &b, 0) && intelHeads(&b) == 2);
	// an event of the second one's socket: both look, the first one's link isn't trained anew
	I(&a)->d.plugSeen = 8;
	sets = 0;
	CHECK(intelReplug(&a) == 2 && !sets && intelReplug(&b) == 2 && sets == 1);
	CHECK(!I(&a)->d.plugSeen && !I(&a)->plugSeen && !I(&b)->plugSeen && !intelSocketsChanged(&a) && !intelSocketsChanged(&b));
	// one of the first one's: the second doesn't flicker for it
	I(&a)->d.plugSeen = 2;
	sets = 0;
	CHECK(intelReplug(&a) == 2 && sets == 1 && intelReplug(&b) == 2 && sets == 1);
	// macOS asks and nothing has changed: no mode, no flicker. Only a link that the monitor has lost is trained again
	sets = powers = 0;
	CHECK(intelReplug(&a, true) == 2 && intelReplug(&b, true) == 2 && !sets && !powers && I(&a)->d.on && I(&b)->d.on);
	linkLost = true;
	CHECK(intelReplug(&b, true) == 2 && sets == 1);
	linkLost = false;
	// another monitor in the same socket, and no interrupt told: no look of our own sees that
	socketsAre(0b1010, 1, 0, 7);
	CHECK(!intelSocketsChanged(&b) && intelReplug(&a, true) == 2 && intelReplug(&b, true) == 3 && b.edid[0] == 7 && I(&b)->d.on);
	socketsAre(0b1010, 1, 0, 5);
	CHECK(intelReplug(&b, true) == 3 && b.edid[0] == 5);
	// pulled, and back in another socket, while the first one shows
	socketsAre(0b0010, 1, 0, 0);
	later(20);
	CHECK(intelReplug(&b) == 4 && intelReplug(&a) == 2);
	later(2);
	CHECK(intelReplug(&b) == 1 && intelNoMonitor(&b) && !intelNoMonitor(&a));
	socketsAre(0b0110, 1, 5, 0);
	CHECK(intelReplug(&a) == 2 && a.ddi == 1 && intelReplug(&b) == 3 && b.ddi == 2 && !intelNoMonitor(&b) && I(&a)->d.on && I(&b)->d.on);
	// each asleep and awake alone, a mode of each
	CHECK(intelPower(&a, false) && !I(&a)->d.on && I(&b)->d.on && intelPower(&a, true) && intelSetMode(&b, 1) && b.modes[b.curMode].srcW == 1920 &&
	      a.modes[a.curMode].srcW == 2560 && intelPower(&b, false) && I(&a)->d.on && intelWake(&b) && I(&b)->d.on);
	// each its own colour table, the other pipe's planes and table stay as they are
	{
		static AnaRamp t;
		const uint16_t full[2] = {65535, 65535};
		const uint32_t MODE = 0x4A480, DATA = 0x4A404, G = 1u << 30;
		CHECK(t.set(1, 2, 16, full));
		reg(DATA) = 7;
		const uint32_t mode0 = reg(MODE), plane0 = reg(PLANE_CTL), was = reg(MODE + 0x800);
		CHECK(intelColour(&b, nullptr, true) == IntelColour::kTaken && reg(MODE + 0x800) == was);      // never touched: nothing to undo
		CHECK(intelColour(&b, &t, true) == IntelColour::kTaken && reg(DATA + 0x800) == 0x3fffffff && reg(MODE + 0x800) == 1 && reg(PLANE_CTL + 0x1000) & G);
		CHECK(reg(DATA) == 7 && reg(MODE) == mode0 && reg(PLANE_CTL) == plane0 && !I(&a)->colour.on);
		CHECK(intelColour(&b, nullptr, true) == IntelColour::kTaken && !(reg(PLANE_CTL + 0x1000) & G) && reg(MODE + 0x800) == was && reg(PLANE_CTL) == plane0);
	}
	off(&a, &b);

	// the chip answers only some seconds after waking: the looks that come anyway bring both back, and end if it never does
	for (int fails : {1, 9, 1000}) {
		socketsAre(0b1010, 1, 0, 5);
		CHECK(two(&a, &b) && intelPower(&a, false) && intelPower(&b, false));
		resumeFails = fails;
		(void)intelWake(&a);
		(void)intelWake(&b);
		CHECK(fails == 1 ? I(&a)->d.on && I(&b)->d.on : !I(&a)->d.on && !I(&b)->d.on);
		for (int i = 0; i < 8; i++) for (FBHW *h : {&a, &b}) if (intelSocketsChanged(h)) (void)intelReplug(h);
		CHECK((I(&a)->d.on && I(&b)->d.on) == (fails < 1000) && !intelSocketsChanged(&a) == (fails < 1000));
		for (int i = 0; i < 40; i++) for (FBHW *h : {&a, &b}) if (intelSocketsChanged(h)) (void)intelReplug(h);
		CHECK(!intelSocketsChanged(&a) && !intelSocketsChanged(&b));
		resumeFails = 0;                                // display off and on: another chance
		CHECK(intelPower(&a, false) && intelPower(&a, true) && I(&a)->d.on && intelPower(&b, false) && intelPower(&b, true) && I(&b)->d.on);
		off(&a, &b);
	}

	// started with one monitor or none; the ones that come go to whoever has none, but a known one to its own output
	socketsAre(0, 0, 0, 0);
	CHECK(two(&a, &b) && intelNoMonitor(&a) && intelNoMonitor(&b) && b.modeCount == 1 && b.modes[0].srcW == 1920 && !I(&b)->d.on);
	socketsAre(0b0100, 0, 7, 0);
	CHECK(intelReplug(&a) == 3 && a.ddi == 2 && intelReplug(&b) == 4 && intelNoMonitor(&b));
	socketsAre(0, 0, 0, 0);
	later(20);
	(void)intelReplug(&a);
	later(2);
	CHECK(intelReplug(&a) == 1);
	socketsAre(0b0010, 7, 0, 0);
	CHECK(intelReplug(&b) == 4 && intelNoMonitor(&b) && intelReplug(&a) == 3 && a.ddi == 1);
	socketsAre(0b1010, 7, 0, 7);                            // a second one that says the same as the first
	CHECK(intelReplug(&b) == 3 && b.ddi == 3 && I(&b)->d.on && I(&a)->d.on);
	off(&a, &b);

	// the second one's monitor takes no mode: the first shows, macOS has both framebuffers, a later look tries again
	socketsAre(0b1010, 1, 0, 5);
	gen9Cold(&a);
	b = FBHW{};
	CHECK(intelProbe(&a) && intelStart(&a) && intelAttachHead(&b, &a, 1));
	setsFail = 2;
	CHECK(intelStart(&b) && intelNoMonitor(&b) && I(&a)->d.on && !I(&b)->d.on && b.modeCount == 1);
	CHECK(intelReplug(&b) == 3 && !intelNoMonitor(&b) && I(&b)->d.on);
	off(&a, &b);

	// a small aperture: one, as before
	gen9Cold(&a);
	socketsAre(2, 1, 0, 0);
	pci.mem.len = 128u << 20;                               // a small aperture
	CHECK(intelProbe(&a) && intelStart(&a) && intelHeads(&a) == 1);
	pci.mem.len = 256u << 20;
	intelStop(&a);
	intelFree(&a);
	CHECK(!locks);

	// every piece of memory refused once
	bool all = false;
	for (int i = 1; !all; i++) {
		socketsAre(0b1010, 1, 0, 5);
		asked = 0;
		refuse = i;
		gen9Cold(&a);
		b = FBHW{};
		if (intelProbe(&a) && intelStart(&a)) {
			const bool second = intelHeads(&a) == 2 && intelAttachHead(&b, &a, 1);
			if (second) { if (intelStart(&b)) intelStop(&b); intelFree(&b); }
			CHECK(I(&a)->d.on);
			intelStop(&a);
		}
		all = asked < i;
		refuse = 0;
		intelFree(&a);
		CHECK(!locks);
	}
}

int main(int argc, char **argv)
{
	const int only = argc > 1 ? atoi(argv[1]) : 0;
	if (!only || only == 22) testTwo();
	if (!only || only == 25) testThree();
	if (!only || only == 26) testHaswellThree();
	if (!only || only == 23) testTake();
	if (!only || only == 1) testFlipWhileOff();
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
	if (!only || only == 12) { testSvgaMarks(); testSvgaBusy(); }
	if (!only || only == 13) testBochsAddresses();
	if (!only || only == 14) testSvgaAddresses();
	if (!only || only == 7) { testSilentHome(true); testSilentHome(false); }
	if (!only || only == 15) testGen9Off();
	if (!only || only == 16) testGen9Cold();
	if (!only || only == 27) testGen9Installed();
	if (!only || only == 17) testLastGood();
	if (!only || only == 18) testNearRates();
	if (!only || only == 19) testManyModes();
	if (!only || only == 21) testSharp();
	if (!only || only == 20) testFlipRoom();
	if (!only || only == 24) testColour();
	printf("hw: ok\n");
}
