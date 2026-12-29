// SPDX-License-Identifier: MIT
// The IOService that owns an AMD display-class PCI function and runs drm-kmod's amdgpu on it, on a kernel thread
// of its own. On the chips of shared/radeon_desk.h it starts by itself; radeon=off or anx_off=radeon leave it out.
// Any other AMD chip needs its id in Info.plist and the boot argument radeon=<mode>:
//   selftest        the layer comes up and runs its self-tests (any AMD display function; QEMU's ati-vga will do)
//   <stage>         amdgpu runs on a supported device (Krackan 1002:1114) up to that stage (xkpi_amdgpu.c)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/anx_off.h"
#include "../shared/radeon_desk.h"
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
#include <sys/ioccom.h>
#include <sys/errno.h>
#include "xb/aks.h"
#include "user/AnathemaRadeonUser.h"
#include "radeon_bl.h"
#include "xkpi_sleep.h"
#include "../shared/radeon_sleep.h"
#include "present_pages.h"

extern "C" {
void xb_xnu_init(void);
int xkpi_desk_state(uint64_t *off, uint64_t *room);	// xkpi_amdgpu.c
extern int xkpi_apps_default;	// radeonapps without the boot argument
int xkpi_main(void *dev, const char *mode);	// xkpi_amdgpu.c, on the FreeBSD side
int xb_guarded_call(int (*fn)(void *), void *arg, int *aborted);
int xb_copyin(const void *uaddr, void *kaddr, size_t len);
int xb_copyout(const void *kaddr, void *uaddr, size_t len);
// xkpi_gate.c: 0 or a positive errno
int xkpi_apps_use(uint64_t *v);	// xkpi_apps.c: eight numbers
int xkpi_gate_open(int pid, int system, void **out);
void xkpi_gate_close(void *cookie);
int xkpi_gate_ioctl(void *cookie, unsigned int cmd, void *data);
int xkpi_gate_mmap(void *cookie, void *task, uint64_t offset, uint64_t size, uint64_t fixed, uint64_t *addr);
int xkpi_gate_munmap(void *cookie, uint64_t addr);
// xkpi_present.c: 0 or a positive errno
int xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out);
void xkpi_present_unbind(void *cookie);
int xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to);
void xkpi_thread_release(void);	// lkpi/bsd_thread.c
extern unsigned int xkpi_dcn_base;
}

static volatile bool pcAsleep;	// from setPowerState(0) to the end of setPowerState(1)

// ---- the panel backlight (radeonbl=, radeon_bl.h) ----
// Its own mapping of BAR5, not amdgpu's: the AUX registers are all within it, amdgpu (dc=0) never touches them, and
// the mapping stays after a stage that takes amdgpu down again.
static uint32_t
bl_read(void *c, uint32_t dword)
{
	return OSReadLittleInt32((const volatile void *)c, (uintptr_t)dword * 4);
}

static void
bl_write(void *c, uint32_t dword, uint32_t value)
{
	OSWriteLittleInt32((volatile void *)c, (uintptr_t)dword * 4, value);
}

static void
bl_delay(void *, unsigned us)
{
	IODelay(us);
}

// the platform kext's slider position (AnathemaBacklight); false while there is none
static bool
bl_slider(uint32_t *position)
{
	bool found = false;
	IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively);

	if (!it)
		return false;
	while (IORegistryEntry *e = it->getNextObject()) {
		if (!e->metaCast("AnathemaBacklight"))
			continue;
		OSObject *o = e->copyProperty("AnathemaBrightnessSlider");
		if (OSNumber *n = OSDynamicCast(OSNumber, o)) {
			*position = n->unsigned32BitValue();
			found = true;
		}
		OSSafeReleaseNULL(o);
		break;
	}
	it->release();
	return found;
}

static void
backlight(IOPCIDevice *pci)
{
	char arg[16];
	uint32_t position = 0;

	if (aks_boot_arg("radeonbl", arg, sizeof(arg)) <= 0)
		return;
	const int what = rbl_parse(arg, &position);
	if (what == RBL_NONE) {
		IOLog("AnathemaRadeon: bl: radeonbl=%s is not probe, follow or 0..1024\n", arg);
		return;
	}
	if (!xkpi_dcn_base) {
		IOLog("AnathemaRadeon: bl: the stage did not find the display block\n");
		return;
	}
	pci->setMemoryEnable(true);
	IOMemoryMap *map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
	const uint64_t need = ((uint64_t)xkpi_dcn_base + AUX_REG_CONTROL + AUX_INSTANCES * AUX_STRIDE) * 4;
	if (!map || map->getLength() < need) {
		IOLog("AnathemaRadeon: bl: the registers are not in BAR5\n");
		OSSafeReleaseNULL(map);
		return;
	}
	AuxIo io = {(void *)map->getVirtualAddress(), bl_read, bl_write, bl_delay, xkpi_dcn_base};
	EdpPanel panel;
	if (rbl_probe(&io, &panel, IOLog) == 0 && what == RBL_SET)
		IOLog("AnathemaRadeon: bl: position %u: %d\n", position, rbl_set(&io, &panel, position));
	if (what == RBL_FOLLOW && panel.inst >= 0 && panel.caps.aux_set) {
		IOLog("AnathemaRadeon: bl: following the brightness slider\n");
		uint32_t last = ~0u;
		unsigned logged = 0;
		for (;;) {		// the kext never unloads
			if (!pcAsleep && bl_slider(&position) && position != last) {
				int r = rbl_set(&io, &panel, position);
				if (r >= 0)
					last = position;
				if (logged < 16) {
					logged++;
					IOLog("AnathemaRadeon: bl: slider %u: %d\n", position, r);
				}
			}
			IOSleep(100);
		}
	}
	map->release();
}

static IOLock *presentLock;	// the desktop's frames, below
static IOLock *sleepLock;	// mainDone
static bool mainDone, mainFailed;

class AnathemaRadeon : public IOService {
	OSDeclareDefaultStructors(AnathemaRadeon)
	aks_device device;
	char mode[32];
	bool managed;
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	IOReturn setPowerState(unsigned long state, IOService *device) override;
	void offerDesk();
	static void run(void *self, wait_result_t);
	static int main_trampoline(void *self);
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) override;
	void info(anradeon_info *i);
	bool serializeProperties(OSSerialize *s) const override;
	using IOService::callPlatformFunction;
	IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
};

OSDefineMetaClassAndStructors(AnathemaRadeon, IOService)

// Counted at the moment somebody reads the registry (ioreg), so that a report shows what is held and what was stopped
bool
AnathemaRadeon::serializeProperties(OSSerialize *s) const
{
	uint64_t v[8];
	char t[256];

	xkpi_apps_use(v);
	snprintf(t, sizeof(t), "programs %llu, %llu KB; system %llu, %llu KB; closed with memory left %llu; jobs ended: left behind %llu, "
	    "hung %llu; resets %llu", v[0], v[1] >> 10, v[2], v[3] >> 10, v[4], v[5], v[6], v[7]);
	const_cast<AnathemaRadeon *>(this)->setProperty("AnathemaRadeonUse", t);
	return IOService::serializeProperties(s);
}

IOService *
AnathemaRadeon::probe(IOService *provider, SInt32 *score)
{
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	const bool ours = pci != NULL &&
	    radeonDeskDefault(pci->configRead16(kIOPCIConfigVendorID), pci->configRead16(kIOPCIConfigDeviceID));
	if (aks_boot_arg("radeon", mode, sizeof(mode)) <= 0) {
		if (!ours)
			return NULL;
		strlcpy(mode, "sdma", sizeof(mode));
	}
	if (strcmp(mode, "off") == 0 || anxOff("radeon"))
		return NULL;
	IOService *s = IOService::probe(provider, score);
	uint32_t apps = xkpi_apps_default = ours;
	// WindowServer's open waits from here on, or it would find the desktop's screen before the GPU
	PE_parse_boot_argn("radeonapps", &apps, sizeof(apps));
	if (s != NULL && pci != NULL &&
	    radeonDeskAsked(pci->configRead16(kIOPCIConfigVendorID), pci->configRead16(kIOPCIConfigDeviceID), apps))
		pci->setProperty(kRadeonDeskWait, true);
	return s;
}

bool
AnathemaRadeon::start(IOService *provider)
{
	thread_t t;

	if (!IOService::start(provider)) {
		provider->setProperty(kRadeonDeskWait, false);
		return false;
	}
	device.pci = OSDynamicCast(IOPCIDevice, provider);
	device.workLoop = IOWorkLoop::workLoop();
	device.maps = OSArray::withCapacity(4);
	if (device.pci == NULL || device.workLoop == NULL || device.maps == NULL) {
		IOLog("AnathemaRadeon: no PCI device or work loop\n");
		provider->setProperty(kRadeonDeskWait, false);
		return false;
	}
	device.pci->retain();
	presentLock = IOLockAlloc();
	sleepLock = IOLockAlloc();
	if (presentLock == NULL || sleepLock == NULL) {
		device.pci->setProperty(kRadeonDeskWait, false);
		return false;
	}
	xb_xnu_init();
	IOLog("AnathemaRadeon: radeon=%s, %02x:%02x.%x\n", mode, device.pci->getBusNumber(),
	    device.pci->getDeviceNumber(), device.pci->getFunctionNumber());
	// amdgpu's init takes seconds and may wait on the GPU: not on IOKit's matching thread
	retain();
	if (kernel_thread_start(run, this, &t) != KERN_SUCCESS) {
		device.pci->setProperty(kRadeonDeskWait, false);
		release();
		return false;
	}
	thread_deallocate(t);
	// Above the PCI device in the power tree: at rest before it goes down, looked at when it is back. Without radeonsleep=
	// AnathemaFB keeps the PC awake, and nothing here is asked
	if (radeonSleepsHere(device.pci->configRead16(kIOPCIConfigVendorID), device.pci->configRead16(kIOPCIConfigDeviceID))) {
		static IOPMPowerState states[2] = {{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		    {kIOPMPowerStateVersion1, kIOPMDeviceUsable, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}};
		PMinit();
		provider->joinPMtree(this);
		registerPowerDriver(this, states, 2);
		makeUsable();
		managed = true;
		IOLog("AnathemaRadeon: sleep: the PC may sleep\n");
	}
	registerService();
	return true;
}

// AnathemaFB and AnathemaGA learn what there is (shared/radeon_desk.h)
void
AnathemaRadeon::offerDesk()
{
	IOPCIDevice *pci = device.pci;
	RadeonScreens s = { 0, 0, 3, kRadeonScreensVersion };
	const int have = xkpi_desk_state(&s.off, &s.room);
	if (!radeonPanelChip(pci->configRead16(kIOPCIConfigVendorID), pci->configRead16(kIOPCIConfigDeviceID))) {
		if (have & 2) {		// the screen stays IONDRV's, programs get the 3D side (radeonapps=)
			setProperty("AnathemaGPU3D", true);
			pci->setProperty(kRadeonGPUKey, true);
			pci->registerService();
		}
		return;
	}
	const bool late = pci->getProperty(kIntelDeskLate) != NULL;
	const RadeonOffer offer = radeonDeskOffer(have, late);
	OSData *d = offer.screens ? OSData::withBytes(&s, sizeof(s)) : NULL;
	if (d != NULL)
		pci->setProperty(kRadeonScreensKey, d);
	OSSafeReleaseNULL(d);
	IOLog("AnathemaRadeon: desk: screens %s, programs %s%s\n", have & 1 ? "there" : "none", have & 2 ? "may" : "may not",
	    late ? "; too late, WindowServer is there already: software in this start" : "");
	if (!offer.gpu)
		return;
	setProperty("AnathemaGPU3D", true);
	pci->setProperty(kRadeonGPUKey, true);
	pci->registerService();		// AnathemaAccel's Radeon personalities want the key
	for (int ms = 0; pci->getProperty("AnathemaMetal") == NULL && ms < 15000; ms += 50)
		IOSleep(50);
	IOLog("AnathemaRadeon: desk: accelerator %s\n", pci->getProperty("AnathemaMetal") == kOSBooleanTrue ? "there" : "NOT there");
}

int
AnathemaRadeon::main_trampoline(void *self)
{
	AnathemaRadeon *me = (AnathemaRadeon *)self;

	return xkpi_main(&me->device, me->mode);
}

void
AnathemaRadeon::run(void *self, wait_result_t)
{
	AnathemaRadeon *me = (AnathemaRadeon *)self;
	int aborted, r;

	// a contained panic (BUG, assertion, unimplemented stub) on this thread comes back here
	r = xb_guarded_call(main_trampoline, me, &aborted);
	if (aborted)
		IOLog("AnathemaRadeon: radeon=%s stopped by a contained panic (see the xkpi: PANIC line); reboot before "
		    "using the GPU\n", me->mode);
	IOLog("AnathemaRadeon: radeon=%s finished: %d\n", me->mode, r);
	IOLockLock(sleepLock);
	mainFailed = r != 0 || aborted;
	mainDone = true;
	IOLockWakeup(sleepLock, &mainDone, false);
	IOLockUnlock(sleepLock);
	me->setProperty("Result", (unsigned long long)(long long)r, 32);
	if (r == 0 && !aborted)
		me->offerDesk();
	me->device.pci->setProperty(kRadeonDeskWait, false);
	if (!aborted)
		backlight(me->device.pci);	// radeonbl=follow stays here
	me->release();
}

// shortcut: amdgpu is not torn down at stop (the kext is in the boot collection and never unloads); the
// device stays as amdgpu left it until the next boot
void
AnathemaRadeon::stop(IOService *provider)
{
	if (managed)
		PMstop();
	managed = false;
	IOService::stop(provider);
}

// ---- programs (radeonapps=1) ----

// Who may have the GPU. amdgpu's ioctls are a large surface and the machine has no IOMMU behind them, so not any local process:
//   root; a program with the entitlement below; WindowServer's account (_windowserver, uid 88), which composites on this GPU and
//   carries only Apple's own entitlements. radeonapps=2 drops the check and lets every program in: for test boots only.
#define ANRADEON_ENTITLEMENT "net.summyt.anathema.radeon"
extern "C" uid_t kauth_getuid(void);

extern "C" int proc_selfpid(void);

// root and WindowServer: no limits (xkpi_apps.c)
static bool
client_system(void *securityID)
{
	return IOUserClient::clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess || kauth_getuid() == 88;
}

static bool
client_allowed(task_t task, void *securityID)
{
	uint32_t apps = 0;
	bool ok;

	if (PE_parse_boot_argn("radeonapps", &apps, sizeof(apps)) && apps == 2)
		return true;
	if (client_system(securityID))
		return true;
	OSObject *e = IOUserClient::copyClientEntitlement(task, ANRADEON_ENTITLEMENT);
	ok = e == kOSBooleanTrue;
	OSSafeReleaseNULL(e);
	return ok;
}

// One connection of a program: a drm_file in the kernel's amdgpu (xkpi_gate.c). Calls run on the program's own threads, several at
// a time; closing waits for them, which takes at most ANRADEON_WAIT_NS.
class AnathemaRadeonClient : public IOUserClient {
	OSDeclareDefaultStructors(AnathemaRadeonClient)
	AnathemaRadeon *owner;
	task_t task;
	void *token;
	IORWLock *gate;		// shared: a call is inside; exclusive: the connection opens or closes
	void *cookie;
public:
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
	bool start(IOService *provider) override;
	IOReturn clientClose() override;
	void free() override;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
	    OSObject *target, void *reference) override;
private:
	void shut();
};

OSDefineMetaClassAndStructors(AnathemaRadeonClient, IOUserClient)

// A contained panic (a driver bug, an unimplemented stub) unwinds the call but leaves its locks held: from then on every program
// is turned away, and nothing of amdgpu is entered again, not even to clean up.
static volatile bool gateDead;

struct gate_call {
	enum { OPEN, CLOSE, IOCTL, MMAP, MUNMAP, BIND, UNBIND, COPY } what;
	void *cookie, *data, *task;
	unsigned int cmd;
	uint64_t offset, size, addr;
	uint32_t row, w, h;
	int pid, system;
};

static int
gate_body(void *p)
{
	gate_call *c = (gate_call *)p;

	if (gateDead)		// it may have happened while this call waited for the PC to wake
		return EIO;
	switch (c->what) {
	case gate_call::OPEN: return xkpi_gate_open(c->pid, c->system, &c->cookie);
	case gate_call::CLOSE: xkpi_gate_close(c->cookie); return 0;
	case gate_call::IOCTL: return xkpi_gate_ioctl(c->cookie, c->cmd, c->data);
	case gate_call::MMAP: return xkpi_gate_mmap(c->cookie, c->task, c->offset, c->size, c->addr, &c->addr);
	case gate_call::MUNMAP: return xkpi_gate_munmap(c->cookie, c->addr);
	case gate_call::BIND: return xkpi_present_bind((const uint64_t *)c->data, (uint32_t)c->size, &c->cookie);
	case gate_call::UNBIND: xkpi_present_unbind(c->cookie); return 0;
	case gate_call::COPY: return xkpi_present_copy(c->cookie, c->offset, c->row, c->w, c->h, c->addr);
	}
	return EINVAL;
}

// While the PC sleeps a program's call waits. The desktop's frames don't: AnathemaFB copies them itself then (ENXIO)
static int
gate_awake(void *p)
{
	const gate_call *c = (const gate_call *)p;

	return xkpi_awake_call(gate_body, p, c->what != gate_call::BIND && c->what != gate_call::UNBIND && c->what != gate_call::COPY);
}

static int
gate_enter(gate_call *c)
{
	int aborted, r;

	if (gateDead)
		return EIO;
	r = xb_guarded_call(gate_awake, c, &aborted);
	if (aborted) {
		gateDead = true;
		IOLog("AnathemaRadeon: a program's call %d (%#x) ended in a contained panic: no program gets in any more, "
		    "reboot\n", (int)c->what, c->cmd);
		return EIO;	// the thread's records stay: something may still point to them
	}
	xkpi_thread_release();
	return r;
}

// ---- the PC's sleep (xkpi_sleep.c) ----

static int
sleep_body(void *up)
{
	return up != NULL ? xkpi_wake() : xkpi_pc_sleeps(radeonSleepsOff());
}

IOReturn
AnathemaRadeon::setPowerState(unsigned long state, IOService *)
{
	const bool down = state == 0;
	int aborted, r;

	if (sleepLock == NULL || down == pcAsleep)
		return kIOPMAckImplied;
	if (down) {
		uint64_t until;

		// amdgpu's start takes some seconds and cannot stop halfway
		clock_interval_to_deadline(25, kSecondScale, &until);
		IOLockLock(sleepLock);
		while (!mainDone && IOLockSleepDeadline(sleepLock, &mainDone, *(AbsoluteTime *)&until, THREAD_UNINT) != THREAD_TIMED_OUT)
			;
		const bool ready = mainDone && !mainFailed;
		IOLockUnlock(sleepLock);
		if (!ready || gateDead) {
			IOLog("AnathemaRadeon: sleep: the driver %s, nothing to bring to rest\n", gateDead || mainFailed ? "has failed" : "still starts");
			return kIOPMAckImplied;
		}
		pcAsleep = true;
	}
	r = gateDead ? EIO : xb_guarded_call(sleep_body, down ? NULL : this, &aborted);
	if (!gateDead && aborted) {
		gateDead = true;
		IOLog("AnathemaRadeon: sleep: ended in a contained panic: no program gets in any more, reboot\n");
		xkpi_awake_open();	// who waits is turned away now
	} else if (!gateDead)
		xkpi_thread_release();
	if (!down)
		pcAsleep = false;
	IOLog("AnathemaRadeon: sleep: %s: %d\n", down ? "down" : "up", r);
	return kIOPMAckImplied;
}

// ---- the desktop's frames (xkpi_present.c) ----

// WindowServer takes turns with a few surfaces: each stays wired and entered in GART until another one needs its place. The
// descriptor is retained, so its address cannot come to mean another surface.
static struct present_source {
	IOMemoryDescriptor *md;
	void *cookie;
	uint64_t used;
	uint64_t first, pages;	// the part of it in GART, in pages
} sources[6];
static bool presentDead;

static int
present_source_for(IOMemoryDescriptor *md, uint64_t off, uint64_t need, present_source **out)
{
	static uint64_t turn;
	present_source *s = &sources[0];
	const uint64_t len = md->getLength(), first = off / PAGE_SIZE;

	// only the frame's own pages: what else the surface's memory holds (it may be longer) does not matter
	const uint32_t n = present_page_count(len, off, need, PAGE_SIZE);
	if (!n) {
		IOLog("AnathemaRadeon: present: a frame of %llu bytes at %llu is not within the surface's %llu\n", need, off, len);
		return EINVAL;
	}

	for (unsigned i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
		if (sources[i].md == md && sources[i].first == first && sources[i].pages == n) {
			sources[i].used = ++turn;
			*out = &sources[i];
			return 0;
		}
		if (sources[i].used < s->used)
			s = &sources[i];
	}
	if (s->md != NULL) {	// its last copy is over: every copy is waited for
		gate_call c = {};
		c.what = gate_call::UNBIND;
		c.cookie = s->cookie;
		int r = gate_enter(&c);
		if (r != 0)
			return r;
		s->md->complete(kIODirectionOut);
		s->md->release();
		s->md = NULL;
		s->used = 0;
	}
	IOReturn wired = md->prepare(kIODirectionOut);
	if (wired != kIOReturnSuccess) {
		IOLog("AnathemaRadeon: present: the surface cannot be wired: 0x%x\n", wired);
		return ENOMEM;
	}
	uint64_t *phys = (uint64_t *)IOMallocData(n * sizeof(*phys));
	int r = phys != NULL ? 0 : ENOMEM;
	for (uint32_t i = 0; r == 0 && i < n; i++) {
		IOByteCount run = 0;
		phys[i] = md->getPhysicalSegment((IOByteCount)(first + i) * PAGE_SIZE, &run, kIOMemoryMapperNone);
		if (!present_page_valid(len, first + i, PAGE_SIZE, phys[i], run)) {
			IOLog("AnathemaRadeon: present: page %u of %u: %#llx, %llu bytes in a row\n", i, n, phys[i],
			    (uint64_t)run);
			r = EINVAL;	// not whole pages
		}
	}
	gate_call c = {};
	if (r == 0) {
		c.what = gate_call::BIND;
		c.data = phys;
		c.size = n;
		r = gate_enter(&c);
		static unsigned logged;
		if (r != 0 ? r != ENXIO : logged++ < 6)
			IOLog("AnathemaRadeon: present: %u pages of a %llu byte surface entered in GART: %d\n", n, len, r);
	}
	if (phys != NULL)
		IOFreeData(phys, n * sizeof(*phys));
	if (r != 0) {
		if (!gateDead)	// after a contained panic the pages may be in GART: they stay wired
			md->complete(kIODirectionOut);
		return r;
	}
	md->retain();
	s->md = md;
	s->cookie = c.cookie;
	s->first = first;
	s->pages = n;
	s->used = ++turn;
	*out = s;
	return 0;
}

// "AnathemaRadeonPresent"(descriptor, offset of the first pixel, screen's offset in VRAM << 32 | bytes per row, height << 32 | width):
// a whole frame from a surface into one of the hidden screens, done when it returns success. Anything else: the caller copies the frame itself.
IOReturn
AnathemaRadeon::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
	if (name == NULL || !name->isEqualTo("AnathemaRadeonPresent"))
		return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
	if (p1 == NULL || presentLock == NULL || presentDead)
		return kIOReturnUnsupported;
	IOLockLock(presentLock);
	present_source *s = NULL;
	const uint64_t off = (uint64_t)p2, need = (uint64_t)(uint32_t)(uintptr_t)p3 * ((uintptr_t)p4 >> 32);
	int r = presentDead ? EIO : present_source_for((IOMemoryDescriptor *)p1, off, need, &s);
	if (r == 0) {
		gate_call c = {};
		c.what = gate_call::COPY;
		c.cookie = s->cookie;
		c.offset = off - s->first * PAGE_SIZE;
		c.row = (uint32_t)(uintptr_t)p3;
		c.addr = (uintptr_t)p3 >> 32;
		c.w = (uint32_t)(uintptr_t)p4;
		c.h = (uint32_t)((uintptr_t)p4 >> 32);
		r = gate_enter(&c);
		if (r != 0)
			IOLog("AnathemaRadeon: present: copy of %ux%u, %u bytes/row, at %llu: %d\n", c.w, c.h, c.row, c.offset, r);
	}
	// ENXIO: not up yet (or not asked for); EINVAL: not a frame of the panel's layout. The rest does not get better.
	if (r != 0 && r != ENXIO && r != EINVAL) {
		presentDead = true;
		IOLog("AnathemaRadeon: present: failed (%d), the processor copies from now on\n", r);
	}
	IOLockUnlock(presentLock);
	return r == 0 ? kIOReturnSuccess : r == ENXIO ? kIOReturnNotReady : r == EINVAL ? kIOReturnBadArgument : kIOReturnError;
}

void
AnathemaRadeon::info(anradeon_info *i)
{
	uint32_t id = device.pci->configRead32(0), sub = device.pci->configRead32(0x2c);

	bzero(i, sizeof(*i));
	i->abi = ANRADEON_ABI;
	i->vendor = (uint16_t)id;
	i->device = (uint16_t)(id >> 16);
	i->subvendor = (uint16_t)sub;
	i->subdevice = (uint16_t)(sub >> 16);
	i->revision = device.pci->configRead8(8);
	i->bus = device.pci->getBusNumber();
	i->slot = device.pci->getDeviceNumber();
	i->func = device.pci->getFunctionNumber();
}

IOReturn
AnathemaRadeon::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
	AnathemaRadeonClient *c;

	if (type != 0)
		return kIOReturnBadArgument;
	if (!client_allowed(owningTask, securityID))
		return kIOReturnNotPrivileged;
	c = OSTypeAlloc(AnathemaRadeonClient);
	if (c == NULL)
		return kIOReturnNoMemory;
	if (!c->initWithTask(owningTask, securityID, type, properties) || !c->attach(this)) {
		c->release();
		return kIOReturnError;
	}
	if (!c->start(this)) {		// the gate is shut: no radeonapps=1, or the stage did not finish
		c->detach(this);
		c->release();
		return kIOReturnNotReady;
	}
	*handler = c;
	return kIOReturnSuccess;
}

bool
AnathemaRadeonClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties))
		return false;
	token = securityID;
	task = owningTask;	// alive while it has the connection: its death closes it first
	gate = IORWLockAlloc();
	return gate != NULL;
}

bool
AnathemaRadeonClient::start(IOService *provider)
{
	gate_call c = {};

	owner = OSDynamicCast(AnathemaRadeon, provider);
	if (owner == NULL || !IOUserClient::start(provider))
		return false;
	c.what = gate_call::OPEN;
	c.pid = proc_selfpid();		// IOServiceOpen runs in the program that will use it
	c.system = client_system(token);
	if (gate_enter(&c) != 0) {
		IOUserClient::stop(provider);
		return false;
	}
	cookie = c.cookie;
	return true;
}

void
AnathemaRadeonClient::shut()
{
	gate_call c = {};

	IORWLockWrite(gate);
	c.what = gate_call::CLOSE;
	c.cookie = cookie;
	cookie = NULL;
	if (c.cookie != NULL)
		gate_enter(&c);
	IORWLockUnlock(gate);
}

// the program closed the connection, or died (clientDied calls this)
IOReturn
AnathemaRadeonClient::clientClose()
{
	shut();
	if (!isInactive())
		terminate();
	return kIOReturnSuccess;
}

void
AnathemaRadeonClient::free()
{
	if (gate != NULL) {
		shut();
		IORWLockFree(gate);
	}
	IOUserClient::free();
}

IOReturn
AnathemaRadeonClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *)
{
	gate_call c = {};
	uint64_t small[32];	// 256 bytes: every amdgpu command fits, so the allocation below is the exception
	size_t len = 0;
	int r;

	if (selector == ANRADEON_INFO) {
		anradeon_info i;

		if (a->structureOutput == NULL || a->structureOutputSize < sizeof(i))
			return kIOReturnBadArgument;
		owner->info(&i);
		memcpy(a->structureOutput, &i, sizeof(i));
		a->structureOutputSize = sizeof(i);
		return kIOReturnSuccess;
	}
	if (a->scalarOutputCount < (selector == ANRADEON_MMAP ? 2 : 1))
		return kIOReturnBadArgument;
	switch (selector) {
	case ANRADEON_IOCTL:
		if (a->scalarInputCount != 2 || a->scalarInput[0] > 0xffffffffULL)
			return kIOReturnBadArgument;
		c.what = gate_call::IOCTL;
		c.cmd = (unsigned int)a->scalarInput[0];
		len = IOCPARM_LEN(c.cmd);
		c.data = len <= sizeof(small) ? small : IOMallocZero(len);
		if (c.data == NULL)
			return kIOReturnNoMemory;
		if (len <= sizeof(small))
			bzero(small, sizeof(small));
		break;
	case ANRADEON_MMAP:
		if (a->scalarInputCount != 3)
			return kIOReturnBadArgument;
		c.what = gate_call::MMAP;
		c.task = task;
		c.offset = a->scalarInput[0];
		c.size = a->scalarInput[1];
		c.addr = a->scalarInput[2];
		break;
	case ANRADEON_MUNMAP:
		if (a->scalarInputCount != 1)
			return kIOReturnBadArgument;
		c.what = gate_call::MUNMAP;
		c.addr = a->scalarInput[0];
		break;
	default:
		return kIOReturnUnsupported;
	}
	r = 0;
	if (c.what == gate_call::IOCTL && (c.cmd & IOC_IN) && len != 0)
		r = xb_copyin((const void *)a->scalarInput[1], c.data, len);
	if (r == 0) {
		IORWLockRead(gate);
		c.cookie = cookie;
		r = c.cookie != NULL ? gate_enter(&c) : ENXIO;
		IORWLockUnlock(gate);
		// also after an error, as drm_ioctl does: some commands say in the argument what went wrong
		if (c.what == gate_call::IOCTL && (c.cmd & IOC_OUT) && len != 0 &&
		    xb_copyout(c.data, (void *)a->scalarInput[1], len) != 0)
			r = EFAULT;
	}
	if (c.data != NULL && c.data != small)
		IOFree(c.data, len);
	a->scalarOutput[0] = (uint64_t)r;
	a->scalarOutputCount = 1;
	if (c.what == gate_call::MMAP) {
		a->scalarOutput[1] = r == 0 ? c.addr : 0;
		a->scalarOutputCount = 2;
	}
	return kIOReturnSuccess;
}
