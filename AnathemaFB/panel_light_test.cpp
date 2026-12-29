// panel_light.cpp itself (included below as panel_light.inc without its #includes) with a stand-in for IOKit and a register block
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "panel_pwm.h"
#include "../AnathemaPlatform/panel_call.h"
typedef int IOReturn;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported, kIOReturnNotAttached, kIOReturnBadArgument, kIOReturnNotResponding, kIOServiceSynchronous, kIOServiceRequired = 0x100, kFBIntelHSW = 1, kFBIntelGen9 = 2 };
static int objects, locks, refuse;                     // refuse: the step that fails, 1 the object, 2 its lock, 3 attach
struct IOLock { bool held = false; };
static IOLock *IOLockAlloc() { if (refuse == 2) return nullptr; locks++; return new IOLock; }
static void IOLockFree(IOLock *l) { locks--; delete l; }
static int bad;
#define CHECK(x) do { if (!(x)) { printf("panel_light_test.cpp:%d: %s\n", __LINE__, #x); bad++; } } while (0)
static void IOLockLock(IOLock *l) { CHECK(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { l->held = false; }
static void IOLog(const char *, ...) {}
static uint32_t anlight = 1;
static bool PE_parse_boot_argn(const char *, void *v, int) { *(uint32_t *)v = anlight; return true; }
class IOService {
public:
	int refs = 1; bool registered = false, ended = false; uint64_t place = ~0ull;
	IOService() { objects++; }
	virtual ~IOService() { objects--; }
	virtual void free() { delete this; }
	bool init() { return true; }
	void release() { if (!--refs) free(); }
	virtual IOReturn callPlatformFunction(const char *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
	void setProperty(const char *, uint64_t v, int) { place = v; }
	bool attach(IOService *) { return refuse != 3; }
	void registerService(int) { registered = true; }
	void terminate(int) { ended = true; }
};
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define OSTypeAlloc(T) (refuse == 1 ? nullptr : new T())
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
#define OSDynamicCast(T, x) dynamic_cast<T *>(x)
struct IOPCIAddressSpace { uint32_t bits; };
struct IOPCIBridge : IOService { uint32_t id = 0, asked = 0; uint32_t configRead32(IOPCIAddressSpace s, int) { asked = s.bits; return id; } };
struct IOPCIDevice { IOService *up; int bus = 0; int getBusNumber() { return bus; } int getDeviceNumber() { return 2; } int getFunctionNumber() { return 0; } IOService *getProvider() { return up; } };
struct FBHW { IOPCIDevice *pci; int kind, trans; };
#include "panel_light.inc"

typedef PanelPWM P;
struct Chip { uint32_t ctl1 = 1u << 31, ctl2 = 1000u << 16 | 700, cpu = 1u << 31, data = 0, pp = 1u << 31; int writes = 0; bool gone = false; } chip;
static uint32_t rd(void *, uint32_t r)
{
	if (chip.gone) return ~0u;
	return r == 0xC8250 ? chip.ctl1 : r == 0xC8254 ? chip.ctl2 : r == 0x48250 ? chip.cpu : r == 0x48254 ? chip.data : r == 0xC7200 ? chip.pp : 0;
}
static void wr(void *, uint32_t r, uint32_t v)
{
	chip.writes++;
	if (chip.gone) return;
	(r == 0xC8250 ? chip.ctl1 : r == 0xC8254 ? chip.ctl2 : r == 0x48250 ? chip.cpu : chip.data) = v;
}
static uint32_t duty() { return chip.ctl2 & 0xffff; }
int main()
{
	const PanelIO io{nullptr, rd, wr};
	IOPCIBridge bus; bus.id = 0x9d488086;                 // a Skylake laptop's chipset
	IOService other;
	IOPCIDevice pci{&bus};
	FBHW h{&pci, kFBIntelGen9, 3};
	const int had = objects;
	auto none = [&](const char *what) {
		AnathemaPanelPWM *l = panelLightStart(nullptr, &h, io);
		if (l || objects != had || locks || chip.writes) { printf("not left alone: %s\n", what); bad++; }
	};
	h.trans = 0; none("no eDP"); h.trans = 3;
	pci.bus = 1; none("another bus"); pci.bus = 0;
	anlight = 0; none("anlight=0"); anlight = 1;
	pci.up = &other; none("no bridge"); pci.up = &bus;
	bus.id = 0x9d848086; none("Cannon Point"); bus.id = 0x9d488086;
	for (refuse = 1; refuse <= 3; refuse++) none("a step refused");
	refuse = 0;

	AnathemaPanelPWM *l = panelLightStart(nullptr, &h, io);
	CHECK(l && l->registered && l->place == (2u << 16) && bus.asked == 31u << 11);
	if (!l) return 1;
	uint32_t v = 0;
	auto call = [&](uintptr_t what, uint32_t level = 0) { return l->callPlatformFunction(kPanelLightCall, false, (void *)what, (void *)(uintptr_t)level, &v, nullptr); };
	CHECK(l->callPlatformFunction("Something", false, (void *)(uintptr_t)kPanelLightTake, nullptr, nullptr, nullptr) == kIOReturnUnsupported);
	// nobody has claimed it: nothing is written, whatever comes
	CHECK(call(kPanelLightSet, 10) == kIOReturnUnsupported); panelLightAgain(l); CHECK(!chip.writes);
	CHECK(call(kPanelLightTake) == kIOReturnSuccess && !chip.writes);
	CHECK(call(99) == kIOReturnUnsupported);
	CHECK(l->callPlatformFunction(kPanelLightCall, false, (void *)(uintptr_t)kPanelLightGet, nullptr, nullptr, nullptr) == kIOReturnBadArgument);
	CHECK(call(kPanelLightSet, 50) == kIOReturnSuccess && duty() == P::duty(50, 1000) && chip.ctl2 >> 16 == 1000);
	CHECK(call(kPanelLightGet) == kIOReturnSuccess && v == 50);
	CHECK(call(kPanelLightSet, 0) == kIOReturnSuccess && duty() == P::duty(0, 1000) && duty() >= 50);
	CHECK(call(kPanelLightSet, 5000) == kIOReturnSuccess && duty() == 1000 && call(kPanelLightGet) == kIOReturnSuccess && v == 100);
	// off, and a wake while it is off: lit as it was before
	CHECK(call(kPanelLightSet, 50) == kIOReturnSuccess);
	CHECK(call(kPanelLightSet, kPanelLightOff) == kIOReturnSuccess && duty() == 0);
	CHECK(call(kPanelLightGet) == kIOReturnSuccess && duty() == 0);
	panelLightAgain(l); CHECK(duty() == P::duty(50, 1000) && l->lit);
	// the firmware changed it: that is the level, also after a sleep
	chip.ctl2 = 1000u << 16 | P::duty(80, 1000);
	CHECK(call(kPanelLightGet) == kIOReturnSuccess && v == 80);
	chip.ctl2 = 1000u << 16; panelLightAgain(l); CHECK(duty() == P::duty(80, 1000));
	// silent, then back
	chip.gone = true; CHECK(call(kPanelLightSet, 30) == kIOReturnNotResponding && call(kPanelLightGet) == kIOReturnNotResponding); panelLightAgain(l);
	chip.gone = false; panelLightAgain(l); CHECK(duty() == P::duty(30, 1000));
	// the end: the firmware's value, and somebody who still holds the service reaches no register any more
	AnathemaPanelPWM *held = l; held->refs++;
	panelLightStop(l); CHECK(!l && held->ended && duty() == 700);
	l = held; chip.writes = 0;
	CHECK(call(kPanelLightSet, 10) == kIOReturnNotAttached && call(kPanelLightTake) == kIOReturnNotAttached && call(kPanelLightGet) == kIOReturnNotAttached);
	panelLightAgain(l); CHECK(!chip.writes); held->release(); l = nullptr;
	panelLightStop(l); panelLightAgain(l);
	CHECK(objects == had && !locks);
	// never claimed: the end writes nothing either
	chip.writes = 0; l = panelLightStart(nullptr, &h, io); CHECK(l); panelLightStop(l); CHECK(!chip.writes && objects == had);
	if (!bad) puts("panel_light: ok");
	return bad != 0;
}
