// desk.cpp: may this start draw the desktop on the chip, and how did it go? The record is NVClean's (accelkeep.cpp, accelstate.h), in
// /private/var/db/anathema-hsw.accel: a start that hung or lost its power is followed by a plain one, two of them turn it off.
// The chip's engine is not touched before the record says "trying" on the disk, nor at all in a plain start.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include <sys/systm.h>
#include <sys/vnode.h>
#include "../NVClean/src/mk.h"
#include "../NVClean/src/kext/kext.h"
#include "../shared/intel_desk.h"
#include "desk.h"
#include "desk_watch.h"
#include "hgt.h"

static IOPCIDevice *pci;
static const volatile bool *stopAsked;          // the kext is going
static volatile bool kept, watching, watchEnd;

// ANA_DESK_FLAG=OFFSET: for the owner's one start on an installed 0.1.2 only, never in a release. That system's collection can't show
// what CoreDisplay hands to a display pipe, so its shared cache gets a CoreDisplay that asks this byte of the commpage whether to do so:
// it is 0 in every start but one of this build's, whatever happened to the start before.
#ifdef ANA_DESK_FLAG
extern "C" char *commPagePtr64;
static void pipeFlag(bool on) { if (commPagePtr64) commPagePtr64[ANA_DESK_FLAG] = on; }
#else
static void pipeFlag(bool) {}
#endif

static void nameAccelerator();
static bool late() { return pci->getProperty(kIntelDeskLate) != nullptr; }

// Once the Data volume can be written. WindowServer waits for us meanwhile, and only so long (AnathemaFB); before it asks, nobody does
vfs_context_t persist_context(void)
{
	vfs_context_t c = vfs_context_create(nullptr);
	for (uint32_t ms = 0; c; ms += 250) {
		vnode_t v = nullptr;
		const int e = vnode_open("/private/var/db/" ACCEL_NAME ".accel", O_CREAT | FREAD | FWRITE, 0644, 0, &v, c);
		if (!e) { vnode_close(v, FREAD | FWRITE, c); mk_log("desktop: the disk can be written after %u ms", ms); return c; }
		const bool hopeless = e == ENOSPC || e == EDQUOT || e == EISDIR || e == EINVAL || e == ELOOP || e == EIO;
		if (hopeless || late() || *stopAsked) { mk_log("desktop: no record can be kept (%d after %u ms)", e, ms); break; }
		IOSleep(250);
	}
	if (c) vfs_context_rele(c);
	return nullptr;
}

bool hswDeskMay(IOPCIDevice *device, const volatile bool *stop)
{
	char why[128] = {}, id[32];
	int card = kCardStart;
	pci = device; stopAsked = stop;
	const bool force = mk_boot_arg("anhswdesk", 0) == 1;           // tries it whatever the record says, which is then forgotten
	snprintf(id, sizeof id, "8086:%04x/%04x:%04x", pci->configRead16(kIOPCIConfigDeviceID), pci->configRead16(kIOPCIConfigSubSystemVendorID), pci->configRead16(kIOPCIConfigSubSystemID));
	const int use = persist_accel_start(true, force, id, &card, why, sizeof why);
	kept = use == kAccelUse;
	if (late() || *stopAsked) {
		if (kept) persist_accel_server(false, false);           // not tried after all
		mk_log("desktop: decided too late, WindowServer is there already: software in this start");
		return kept = false;
	}
	if (use == kAccelUse || force) nameAccelerator(), pipeFlag(true);
	if (use == kAccelUse || force) { mk_log("desktop: tried on the chip%s", force ? " (anhswdesk=1, no record)" : ""); return true; }
	if (use == kAccelNoRecord) mk_log("desktop: no record of it can be kept on the disk: software in this start");
	else if (use == kAccelRests) mk_log("desktop: %s: software in this start, the next one tries once more", why);
	else mk_log("desktop: it failed twice (%s): off until the driver is updated or /private/var/db/" ACCEL_NAME ".accel is deleted", why);
	return false;
}

// slow: no picture in time, and nothing against the chip
static void failed(const char *why, bool slow = false)
{
	nvc_accel_mark_off(pci, slow ? nullptr : why);
	pipeFlag(false);
	mk_log("desktop: %s: software from WindowServer's next start on", why);
	if (kept && slow) persist_accel_slow(why);
	else if (kept) persist_accel_result(false, why);
}

void hswDeskFailed(const char *why)             // before it was offered
{
	failed(why);
	kept = false;
	pci->setProperty(kIntelDeskWait, false);
}

uint32_t hswDeskScreens(IOService *fb[kHswScreens])
{
	uint32_t n = 0;
	if (!pci) return 0;
	OSIterator *it = pci->getChildIterator(gIOServicePlane);
	while (OSObject *o = it && n < kHswScreens ? it->getNextObject() : nullptr)
		if (o->metaCast("AnathemaFB")) { fb[n] = OSDynamicCast(IOService, o); fb[n++]->retain(); }
	OSSafeReleaseNULL(it);
	return n;
}

// The accelerator's name on the framebuffer before it is there, as NVClean does (fb.cpp nameAccelerator): WindowServer that finds the
// framebuffer without it takes the display for one without an accelerator, and draws in software for good
static void nameAccelerator()
{
	char path[512];
	int len = sizeof path - 12;
	IOService *fb[kHswScreens];
	const uint32_t n = hswDeskScreens(fb);
	const bool named = n && pci->getPath(path, &len, gIOServicePlane);
	if (named) strlcat(path, "/AnathemaGA", sizeof path);
	for (uint32_t i = 0; i < n; i++) {
		if (named) {
			fb[i]->setProperty("IOAccelTypes", path);
			if (n == 1 || !fb[i]->getProperty("IOAccelIndex")) fb[i]->setProperty("IOAccelIndex", 0ull, 32);       // several: AnathemaFB has numbered them
			fb[i]->setProperty("IOAccelRevision", 2ull, 32);
		}
		fb[i]->release();
	}
	if (n > 1) mk_log("desktop: %u screens on the chip", n);
}

// how many screens answered; 0: there is none yet, -1: they don't know the question
static int ask(IntelDesk *now)
{
	IOService *fb[kHswScreens];
	const uint32_t n = hswDeskScreens(fb);
	int r = n ? -1 : 0;
	for (uint32_t i = 0; i < n; i++) {
		IntelDesk one = {};
		if (fb[i]->callPlatformFunction(kIntelDeskAsk, false, &one, nullptr, nullptr, nullptr) == kIOReturnSuccess) hswDeskAdd(now, one), r = r < 0 ? 1 : r + 1;
		fb[i]->release();
	}
	return r;
}

static void watch(void *)
{
	HswDesk d = {};
	// AnathemaAccel starts on the chip now; WindowServer is let through when it is there
	uint32_t ms = 0;
	while (!pci->getProperty("AnathemaMetal") && ms < 15000 && !watchEnd) { IOSleep(50); ms += 50; }
	if (pci->getProperty("AnathemaMetal")) pci->waitQuiet(5000000000ull);
	else nvc_accel_mark_off(pci, nullptr);          // no accelerator of ours (no Metal wanted, another framebuffer): nothing against the chip
	mk_log("desktop: accelerator %s after %u ms", pci->getProperty("AnathemaMetal") == kOSBooleanTrue ? "there" : "NOT there", ms);
	pci->setProperty(kIntelDeskWait, false);
	while (!watchEnd) {
		IOSleep(d.good ? 1000 : 200);
		if (pci->getProperty("AnathemaMetalOff")) {     // the engine, AnathemaGA or the Metal layer gave it up; without a reason it was never tried
			char why[128] = {};
			OSObject *p = pci->copyProperty("AnathemaMetalOffWhy");
			if (OSString *t = OSDynamicCast(OSString, p)) strlcpy(why, t->getCStringNoCopy(), sizeof why);
			OSSafeReleaseNULL(p);
			if (why[0]) failed(why);
			else if (kept) persist_accel_server(false, false);
			break;
		}
		IntelDesk now = {};
		const int asked = ask(&now);
		if (!asked) continue;
		if (asked < 0) break;
		hswDeskSame(&now, d, asked);
		const uint64_t t = mk_now_ns(), first = d.first;
		const AccelJobs jobs = accelJobsUnpack(nvc_server_jobs());
		const HswDeskSays s = hswDeskLook(&d, now, t, jobs, HGT_JOB_ALONE_MS);     // no job may take longer, not even one that nobody waits for
		if (!first && d.first) mk_log("desktop: first picture %llu ms after WindowServer's open", (d.first - d.seen) / 1000000);
		if (s == kDeskPlain) mk_log("desktop: WindowServer draws in software (the shared cache or com.apple.CoreDisplay.plist)");
		if (s == kDeskGood) mk_log("desktop: good");
		if (s == kDeskStuck || s == kDeskTooSlow) {
			accel_no_picture_log(s == kDeskStuck ? kAccelStuck : kAccelTooSlow, t - d.from, accelPictureLimitNs(d.firstOpen, kDeskFirstPictureNs), d.firstOpen, jobs);
			if (s == kDeskStuck) failed("no picture came from the chip");
			else failed("no picture came in time, the PC is slow", true);
			proc_t p = proc_find(now.pid);
			if (!p) break;
			char name[MAXCOMLEN + 1] = {};
			proc_name(now.pid, name, sizeof name);
			proc_rele(p);
			if (!strcmp(name, "WindowServer")) proc_signal(now.pid, SIGKILL);       // macOS starts another, which finds a plain display
			break;
		}
		if (!kept) continue;
		if (s == kDeskThere) persist_accel_server(true, false);
		if (s == kDeskGone || s == kDeskPlain) persist_accel_server(false, false);
		if (s == kDeskGoneAfterSome) persist_accel_server(false, true);
		if (s == kDeskGood) persist_accel_result(true, "");
	}
	watching = false;
}

void hswDeskOffered()
{
	watching = true;
	if (mk_thread_start(watch, nullptr)) { watching = false; hswDeskFailed("no thread to watch over it"); }
}

void hswDeskEnd()
{
	watchEnd = true;
	while (watching) IOSleep(10);
	watchEnd = false;
}
