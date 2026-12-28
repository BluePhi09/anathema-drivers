// AnathemaHSW's AnathemaGPU interface: NVClean's user client (NVClean/src/kext/gpuclient.cpp, with its limits, sync objects and
// surface fences, built unchanged under other class names: build.sh) on accel_hsw.cpp.
// For our own test programs only: root, and boot arguments anhsw=1 anhswclient=1, until it is decided otherwise. anhswclient=2, for our test VM: WindowServer's
// user as well.
// SPDX-License-Identifier: MIT
#include <IOKit/IOUserClient.h>
#include <sys/kauth.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include "../NVClean/src/kext/kext.h"           // class NVCleanGPU, here HSWGpuBase
#include "../NVClean/src/kext/scantwin.h"
#include "../NVClean/src/accel.h"
#include "gpu.h"
#include "accel_hsw.h"
#include "desk.h"
#include "../shared/intel_desk.h"
#include "desk_watch.h"

// ---- what NVClean's files ask of its OS layer (mk.h)
void mk_log(const char *f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); IOLog("AnathemaHSW: %s\n", b); }
void mk_trace_error(const char *f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); IOLog("AnathemaHSW: error: %s\n", b); }
uint64_t mk_boot_arg(const char *name, uint64_t def) { uint64_t v = 0; return PE_parse_boot_argn(name, &v, sizeof v) ? v : def; }
int mk_boot_died(void) { return 0; }             // NVClean's: its card hangs the machine while it starts; an engine of ours that does leaves "trying" behind
bool hswByDefault;
uint64_t hswClientLevel(void) { return mk_boot_arg("anhswclient", hswByDefault ? HSW_CLIENT_ALL : 0); }
uint64_t mk_now_ns(void) { uint64_t t; absolutetime_to_nanoseconds(mach_absolute_time(), &t); return t; }
uint64_t mk_memory_size(void) { uint64_t v = 0; size_t n = sizeof v; return sysctlbyname("hw.memsize", &v, &n, nullptr, 0) ? 4ull << 30 : v; }
void mk_wall_time(uint32_t *sec, uint32_t *usec) { clock_sec_t s; clock_usec_t u; clock_get_calendar_microtime(&s, &u); *sec = (uint32_t)s; *usec = (uint32_t)u; }
void mk_random(void *p, size_t n) { read_random(p, (u_int)n); }
void mk_stack_mark(void) {}
uint32_t mk_stack_low(void) { return 0; }
struct ThreadStart { mk_thread_fn *fn; void *arg; };
// Most threads of NVClean's files run as long as the system does. An unload takes their locks from under them (panic in IOLockLock on the
// chip, 2026-12-28), so the module refuses to go once there was one: xnu then keeps it loaded
static volatile bool threadsRan;
extern "C" kern_return_t hswModuleStop(kmod_info_t *, void *) { return threadsRan ? KERN_FAILURE : KERN_SUCCESS; }
static void threadMain(void *p, wait_result_t) { ThreadStart s = *(ThreadStart *)p; IOFree(p, sizeof s); s.fn(s.arg); }
int mk_thread_start(mk_thread_fn *fn, void *arg)
{
	ThreadStart *s = (ThreadStart *)IOMalloc(sizeof *s);
	thread_t t;
	if (!s) return -1;
	*s = ThreadStart{fn, arg};
	if (kernel_thread_start(threadMain, s, &t) != KERN_SUCCESS) { IOFree(s, sizeof *s); return -1; }
	threadsRan = true;
	thread_deallocate(t);
	return 0;
}
// Public xnu, osfmk/x86_64/pmap.h (not in the SDK's headers): is the page in one of the ranges of memory the machine started with?
extern "C" boolean_t pmap_valid_page(ppnum_t);
bool agpu_is_ram(uint64_t phys) { return !(phys >> 39) && pmap_valid_page((ppnum_t)(phys >> 12)); }
// the display is AnathemaFB's: no twins
IOReturn scan_twin(const void *, uint32_t, uint32_t, nvc_accel_conn *, uint64_t, uint64_t, uint32_t, uint64_t *) { return kIOReturnUnsupported; }
void scan_twin_gone(const void *) {}
// but it holds frames back that the chip still draws (AnaBusyMarks.h), and it knows whose marks count
IOReturn scan_busy(const void *task, uint32_t sid, uint64_t seq, bool start)
{
	if (!seq) return kIOReturnBadArgument;
	IOService *fb[kHswScreens];
	const uint32_t n = hswDeskScreens(fb);
	if (!n) return kIOReturnNoResources;
	const IOReturn r = hswDeskMarkAll(n, start, kIOReturnSuccess, kIOReturnNoResources, kIOReturnUnsupported, [&](uint32_t i, bool on) -> int {
		return fb[i]->callPlatformFunction(kIntelDeskMark, false, (void *)task, &sid, &seq, on ? &seq : nullptr);
	});
	for (uint32_t i = 0; i < n; i++) fb[i]->release();
	return r == kIOReturnUnsupported ? kIOReturnNoResources : r;
}
// no list of programs that are kept out: a user's lost time is hgt.cpp's
void program_id(uint8_t id[20], uint64_t *process) { memset(id, 0, 20); *process = 0; }
bool nvc_desktop_card(void) { return false; }           // who may open is hswMayOpen's to say
int mk_desktop_offered(void) { return 1; }

// the PCI device while the desktop is offered on it
static IOPCIDevice *desktopPci;
// both as NVClean's (src/kext/fb.cpp)
static void namesOff(IOPCIDevice *pci)
{
	OSIterator *it = pci->getChildIterator(gIOServicePlane);
	while (IORegistryEntry *e = it ? OSDynamicCast(IORegistryEntry, it->getNextObject()) : nullptr) {
		if (!e->metaCast("AnathemaGA") || e->getProperty("AnathemaMetalApps")) continue;        // metal_switch.h: only for programs
		e->removeProperty("MetalPluginName");
		e->removeProperty("MetalPluginClassName");
		e->removeProperty("IOAccelDisplayPipeCapabilities");
	}
	OSSafeReleaseNULL(it);
}
bool nvc_accel_mark_off(IOPCIDevice *pci, const char *failed)
{
	static volatile UInt32 marked;                  // two may come at once: whoever sets the mark does the rest
	if (!OSCompareAndSwap(0, 1, &marked)) return false;
	if (failed) pci->setProperty("AnathemaMetalOffWhy", failed);
	__sync_synchronize();
	if (pci->getProperty("AnathemaMetalOff")) return true;  // AnathemaGA did it, and may have named the layer again for programs
	namesOff(pci);
	pci->setProperty("AnathemaMetalOff", true);     // AnathemaGA looks at it at every open and at the end of its start
	pci->setProperty("AnathemaMetal", false);
	namesOff(pci);                                  // an AnathemaGA that was starting in between
	return true;
}
IOReturn nvc_metal_off(bool noAnswer, bool *did)
{
	if (!desktopPci) return kIOReturnNotAttached;
	*did = nvc_accel_mark_off(desktopPci, noAnswer ? "the chip did not do a small job for the Metal layer" : nullptr);
	return kIOReturnSuccess;
}

// ---- the service that programs find
OSDefineMetaClassAndStructors(HSWGpuBase, IOService)
bool HSWGpuBase::begin(UpFn, void *, RecordFn) { return up = true; }
void HSWGpuBase::end() { up = false; }
void HSWGpuBase::free() { IOService::free(); }

class AnathemaHSWGPU : public HSWGpuBase {
	OSDeclareDefaultStructors(AnathemaHSWGPU)
public:
	IOReturn newUserClient(task_t task, void *id, UInt32 type, OSDictionary *p, IOUserClient **out) override
	{
		const kauth_cred_t c = kauth_cred_get();
		if (!hswMayOpen(hswClientLevel(), kauth_cred_getuid(c), kauth_cred_getruid(c), kauth_cred_getsvuid(c))) return kIOReturnNotPrivileged;
		return HSWGpuBase::newUserClient(task, id, type, p, out);
	}
};
OSDefineMetaClassAndStructors(AnathemaHSWGPU, HSWGpuBase)

IOService *hswGpuPublish(IOService *owner, bool works)
{
	if (!hswClientLevel()) return nullptr;
	AnathemaHSWGPU *g = OSTypeAlloc(AnathemaHSWGPU);
	if (!g || !gpuclient_init() || !g->init()) { OSSafeReleaseNULL(g); return nullptr; }
	if (!g->attach(owner)) { g->release(); return nullptr; }
	if (!g->start(owner)) { g->detach(owner); g->release(); return nullptr; }
	g->begin(nullptr, nullptr);
	g->setProperty(AGPU_SERVICE_PROPERTY, AGPU_ABI_MAJOR, 32);
	// The desktop's Metal (AnathemaAccel): a working 3D side, only where WindowServer may open it. The mark on the PCI device
	// is what AnathemaAccel's Intel personalities want, and registering the device again is what matches them
	const bool desktop = works && hswClientLevel() >= HSW_CLIENT_DESKTOP;
	if (!works) mk_log("the chip did not pass its own test: no desktop on it in this start");
	if (desktop) g->setProperty("AnathemaGPU3D", true);
	g->registerService();
	if (IOPCIDevice *pci = desktop ? OSDynamicCast(IOPCIDevice, owner->getProvider()) : nullptr) {
		desktopPci = pci;
		pci->setProperty("AnathemaIntelGPU", true);
		pci->registerService();
	}
	if (hswClientLevel() == HSW_CLIENT_DESKTOP) mk_log("user client for our own tests, open to root AND WindowServer's user 88 (anhswclient=2): a relaxed check, for a test VM only. Batches are copied and checked");
	else if (hswClientLevel() == HSW_CLIENT_ALL) mk_log("user client open to every program of who is logged in at the machine (anhswclient=3). Batches are copied and checked, shaders aren't");
	else mk_log("user client for our own tests, root only (anhswclient=1). Batches are copied and checked");
	return g;
}
void hswGpuGone(IOService *g) { desktopPci = nullptr; if (g) { ((AnathemaHSWGPU *)g)->end(); g->terminate(); g->release(); } }
