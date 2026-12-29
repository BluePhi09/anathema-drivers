// SPDX-License-Identifier: MIT
/* AnathemaBTFirmware: gives Intel's, Realtek's, MediaTek's and Qualcomm's USB Bluetooth controllers their firmware, then gets out of the way.
 *
 * It takes the whole device (IOUSBHostDevice) before any other driver, asks the chip what it is (btfw.h) and
 *  - lets go at once when the chip runs already or there is nothing we could give it: start() returns false and the next
 *    driver gets the device as if we had never been there;
 *  - else holds it, waits for the files on the Data volume (shared/fw_file.h), loads them and has the device enumerated
 *    anew. It comes back as a standard Bluetooth controller, which start() then lets go.
 * The bytes on the wire are btfw*.c, tested on the host; here is only what IOKit wants.
 *
 * It also takes a finished adapter away from the service before a sleep in which the port would lose it (btsleep.h), and
 * ends an idle service once that leaves an adapter unopened (btwatch.h). While an adapter is in, the service, and nobody
 * else, is told the name of a board with USB Bluetooth (btboard.h).
 *
 * Who closes: the thread that loads, or didTerminate() when the device goes away. Closing makes every transfer return, so
 * nobody waits for anybody; the thread keeps this object, the device and the pipes alive until it has ended. */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
/* RootDomain.h (pulled in by IOUSBHostDevice.h) uses these without declaring them in this SDK; as in AnathemaAXEN */
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/vm.h>              /* current_proc */
#include <sys/vnode.h>
#include "../shared/anx_off.h"
#include "../shared/fw_file.h"
#include "btboard.h"
#include "btfw.h"
#include "btid.h"
#include "btname.h"
#include "btsleep.h"
#include "btswitch.h"
#include "btwatch.h"

#define LOG(fmt, ...) IOLog("AnathemaBTFirmware: " fmt "\n", ##__VA_ARGS__)

enum { kBuf = 1024, kIo = 4096, kIn = 512, kVendorIntel = 0x8087, kVendorRealtek = 0x0bda, kVendorMediaTek = 0x0e8d };

/* on the device object: it lives exactly as long as the chip keeps what we gave it */
static const char kReady[] = "AnathemaBTReady";
/* on it too: the service will be told a board's name for it. The launcher of the service (r273/btstub) looks here */
static const char kBoard[] = "AnathemaBTBoard";

/* the host family has two numbers for it: IOReturn.h's, and kIOUSBTransactionTimeout of USB.h */
static bool timedOut(IOReturn r) { return r == kIOReturnTimeout || r == (IOReturn)0xe0004051; }

static uint64_t nowMs()
{
	uint64_t t, ns;
	clock_get_uptime(&t);
	absolutetime_to_nanoseconds(t, &ns);
	return ns / 1000000;
}

/* What happened at a port before the device was enumerated anew: the object that knew it is gone by then. */
struct Past {
	uint32_t location, ids;
	uint64_t at;                    /* 0: free */
	uint8_t loads, failures;        /* in a row, without the chip running afterwards */
};
static Past gPast[16];
static IOLock *gPastLock;
static unsigned gWorkers;       /* threads in this kext's code, under gPastLock */
enum { kPastMs = 60000, kTries = 3, kLeaveMs = 3000 };

static Past past(uint32_t location, uint32_t ids)
{
	Past p = { location, ids, 0, 0, 0 };
	IOLockLock(gPastLock);
	for (auto &x : gPast)
		if (x.at && x.location == location && x.ids == ids && nowMs() - x.at < kPastMs)
			p = x;
	IOLockUnlock(gPastLock);
	return p;
}

static void remember(const Past &p)         /* at 0: forget */
{
	Past *to = &gPast[0];
	IOLockLock(gPastLock);
	for (auto &x : gPast)
		if (x.location == p.location && x.ids == p.ids) {
			to = &x;
			break;
		} else if (x.at < to->at)
			to = &x;
	*to = p;
	IOLockUnlock(gPastLock);
}

static void addWorker(int n)
{
	IOLockLock(gPastLock);
	gWorkers += n;
	IOLockWakeup(gPastLock, &gWorkers, false);
	IOLockUnlock(gPastLock);
}

/* ---- sleep (btsleep.h) ---- */

/* all under gPastLock */
static struct btsleep gSleep;
static IOUSBHostDevice *gOut;           /* the adapter the service has, retained: one at a time, the service takes one */
static bool gGuard, gPull, gPulling;    /* the thread below runs; it shall take gOut away; it is at it */
static void *gAck;                      /* macOS waits for that with the sleep */
static bool gSleeping, gWatching;       /* neither was switched off */
static uint64_t gUp;                    /* the last sleep ended then, 0: none yet */
static bool gDown;                      /* macOS is going down */
enum { kAckMs = 5000, kPullMs = 2500, kGuardMs = 60000 };

/* told twice: with everyone (`last` null), when a sleep can still be called off, and with the priority clients, when it can't */
static IOReturn sleepHeard(void *last, void *, UInt32 type, IOService *, void *arg, vm_size_t)
{
	if (type == kIOMessageSystemWillPowerOff || type == kIOMessageSystemWillRestart) {
		IOLockLock(gPastLock);
		gDown = true;
		IOLockUnlock(gPastLock);
	}
	if (type != kIOMessageSystemWillSleep && type != kIOMessageSystemWillNotSleep && type != kIOMessageSystemHasPoweredOn)
		return kIOReturnUnsupported;
	IOLockLock(gPastLock);
	bool there = gOut && !gOut->isInactive();
	if (type != kIOMessageSystemWillSleep) {
		btsleep_up(&gSleep, type == kIOMessageSystemHasPoweredOn, there);
		gUp = nowMs();
	}
	else if (gGuard)
		btsleep_down(&gSleep, there && gSleeping, nowMs());
	if (type == kIOMessageSystemWillSleep && gGuard && last && arg) {
		if (btsleep_take(&gSleep, true, nowMs()))
			gPull = true;
		if (gPull || gPulling) {
			auto *note = (IOPowerStateChangeNotification *)arg;
			gAck = note->powerRef;
			note->returnValue = kAckMs * 1000;      /* at most: macOS sleeps without our answer then */
		}
	}
	IOLockWakeup(gPastLock, &gSleep, false);
	IOLockUnlock(gPastLock);
	return kIOReturnSuccess;
}

static bool holds()
{
	IOLockLock(gPastLock);
	bool h = btsleep_holds(&gSleep, nowMs());
	IOLockUnlock(gPastLock);
	return h;
}

/* for the service it is as if the adapter were pulled out. What comes back finds holds() */
static void takeAway(IOUSBHostDevice *d)
{
	uint64_t t = nowMs();
	IOReturn e = d->reset();
	if (e != kIOReturnSuccess && e != kIOReturnNoDevice) {
		LOG("the adapter could not be taken away before the sleep: %x", e);
		IOLockLock(gPastLock);
		btsleep_failed(&gSleep);
		IOLockUnlock(gPastLock);
		return;
	}
	while (!d->isInactive() && nowMs() - t < kPullMs)
		IOSleep(20);
	LOG("adapter %s before the sleep, %llu ms", d->isInactive() ? "taken away" : "still there", nowMs() - t);
}

/* ---- an adapter nobody uses (btwatch.h) ---- */

static struct btwatch gWatch;           /* under gPastLock, about gOut */
static uint64_t gCame;                  /* gOut came then */

static int servicePid()                 /* it keeps a client open there, with or without an adapter; 0: it doesn't run */
{
	int pid = 0;
	OSDictionary *m = IOService::serviceMatching("IOBluetoothHCIController");
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	while (OSObject *o = it && !pid ? it->getNextObject() : nullptr) {
		auto *s = OSDynamicCast(IOService, o);
		OSIterator *in = s ? s->getClientIterator() : nullptr;
		while (OSObject *c = in && !pid ? in->getNextObject() : nullptr) {
			auto *e = OSDynamicCast(IORegistryEntry, c);
			OSObject *by = e ? e->copyProperty("IOUserClientCreator") : nullptr;
			OSString *t = OSDynamicCast(OSString, by);
			if (t)
				pid = btname_service(t->getCStringNoCopy());
			OSSafeReleaseNULL(by);
		}
		OSSafeReleaseNULL(in);
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(m);
	return pid;
}

extern "C" vnode_t proc_getexecutablevnode(proc_t p);   /* XNU bsd/kern/kern_proc.c: with an iocount, for vnode_put() */

/* ends the service `pid`, and only that: a name anybody can take, so it must run Apple's file on the sealed system volume,
 * have been started by launchd, and be no other than the one that has the Bluetooth driver open (servicePid()). A normal
 * SIGTERM; launchd starts it again. The reference keeps the number from going to another process meanwhile */
static bool endService(int pid)
{
	char path[64] = "";
	int len = sizeof path;
	proc_t p = pid > 1 ? proc_find(pid) : nullptr;
	if (!p)
		return false;
	vnode_t v = proc_getexecutablevnode(p);
	bool is = v && !vn_getpath(v, path, &len) && !strcmp(path, "/usr/sbin/bluetoothd") && proc_ppid(p) == 1 && servicePid() == pid;
	if (v)
		vnode_put(v);
	if (is)
		proc_signal(pid, SIGTERM);
	else
		LOG("process %d (%s) is not the Bluetooth service, left alone", pid, path);
	proc_rele(p);
	return is;
}

/* btswitch.h. A file that is there and can't be read is no yes */
static enum btswitch userSwitch()
{
	vfs_context_t c = vfs_context_create(nullptr);
	if (!c)
		return BTSWITCH_UNKNOWN;
	vnode_t v = nullptr;
	int e = vnode_open(BTSWITCH_FILE, FREAD | O_NOFOLLOW | O_NONBLOCK, 0, 0, &v, c);
	enum btswitch is = e == ENOENT ? BTSWITCH_UNSET : BTSWITCH_UNKNOWN;
	auto *b = e ? nullptr : (uint8_t *)IOMallocData(BTSWITCH_MAX);
	if (b && vnode_vtype(v) == VREG) {
		int left = 0;
		e = vn_rdwr(UIO_READ, v, (caddr_t)b, BTSWITCH_MAX, 0, UIO_SYSSPACE, 0, vfs_context_ucred(c), &left, vfs_context_proc(c));
		if (!e && left > 0 && left <= BTSWITCH_MAX)     /* 0: longer than we read */
			is = btswitch_read(b, BTSWITCH_MAX - left);
	}
	if (b)
		IOFreeData(b, BTSWITCH_MAX);
	if (v)
		vnode_close(v, FREAD, c);
	vfs_context_rele(c);
	return is;
}

static uint64_t serviceAge(int pid)
{
	struct timeval then = {}, t;
	proc_t p = pid > 1 ? proc_find(pid) : nullptr;
	if (!p)
		return 0;
	int e = proc_starttime(p, &then);
	proc_rele(p);
	microtime(&t);
	return e || t.tv_sec <= then.tv_sec ? 0 : (uint64_t)(t.tv_sec - then.tv_sec) * 1000;
}

/* who has the device to himself: "pid N, NAME" for a program */
static bool openedBy(IOUSBHostDevice *d, bool service)
{
	OSObject *o = d->copyProperty(kUSBHostPropertyExclusiveOwner);
	OSString *t = OSDynamicCast(OSString, o);
	bool is = t && (service ? btname_service(t->getCStringNoCopy()) != 0 : strncmp(t->getCStringNoCopy(), "AnathemaBT", 10) != 0);
	OSSafeReleaseNULL(o);
	return is;
}

static bool usesAnother(IOUSBHostDevice *d)
{
	bool is = false;
	OSDictionary *m = IOService::serviceMatching("IOUSBHostDevice");
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	while (OSObject *o = it && !is ? it->getNextObject() : nullptr) {
		auto *e = OSDynamicCast(IOUSBHostDevice, o);
		is = e && e != d && openedBy(e, true);
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(m);
	return is;
}

static void watch(IOUSBHostDevice *d)
{
	int pid = servicePid();
	bool open = openedBy(d, false), other = !open && usesAnother(d);
	uint64_t age = serviceAge(pid);
	IOLockLock(gPastLock);
	auto look = [&] {               /* under the lock: sleep and shutdown are told under it */
		if (gOut != d || d->isInactive())
			return BTWATCH_WAIT;
		bool calm = !gDown && !gSleep.asleep && btwatch_calm(nowMs(), gUp, gCame);
		return btwatch_look(&gWatch, nowMs(), open, other, !calm, pid, age);
	};
	enum btwatch_next n = look();
	bool tried = gWatch.tried, was = gWatch.off;
	uint64_t ms = nowMs() - gWatch.last;
	IOLockUnlock(gPastLock);
	if (n == BTWATCH_USED && tried)
		LOG("the adapter is used, %llu ms after the Bluetooth service was ended", ms);
	else if (n == BTWATCH_UNUSED)
		LOG("the adapter is still not used, left as it is");
	if (n != BTWATCH_ASK)
		return;
	enum btswitch sw = userSwitch();
	open = openedBy(d, false), other = !open && usesAnother(d);     /* reading may have taken its time */
	IOLockLock(gPastLock);
	bool end = look() == BTWATCH_ASK && btwatch_may(&gWatch, nowMs(), sw == BTSWITCH_ON || sw == BTSWITCH_UNSET);
	bool off = gWatch.off;
	IOLockUnlock(gPastLock);
	if (off && !was)
		LOG("nobody uses the adapter: %s, left alone", sw == BTSWITCH_OFF ? "Bluetooth is switched off" : "can't tell whether Bluetooth is switched off");
	if (end && endService(pid))
		LOG("nobody uses the adapter: Apple's Bluetooth service (pid %d, runs for %llu s) is ended once, launchd starts it again", pid, age / 1000);
}

/* ---- the board's name, for the service only (btboard.h) ---- */

extern "C" int csproc_get_platform_binary(proc_t p);    /* XNU bsd/sys/codesign.h; com.apple.kpi.private */
extern "C" const char *cs_identity_get(proc_t p);

static bool serviceAsks()
{
	proc_t p = current_proc();
	return btboard_tell(csproc_get_platform_binary(p) != 0, cs_identity_get(p));
}

class AnathemaBTBoard : public OSDictionary {
	OSDeclareDefaultStructors(AnathemaBTBoard)
public:
	static AnathemaBTBoard *make();
	void free() override;
	using OSDictionary::getObject;
	OSObject *getObject(const OSSymbol *key) const override;

private:
	const OSSymbol *key;
	OSData *name;                   /* goes with this object: who asks us holds us until he has a hold of the answer */
};
OSDefineMetaClassAndStructors(AnathemaBTBoard, OSDictionary)

AnathemaBTBoard *AnathemaBTBoard::make()
{
	auto *b = new AnathemaBTBoard;
	if (b && b->initWithCapacity(1)) {
		b->key = OSSymbol::withCStringNoCopy(BTBOARD_KEY);
		b->name = OSData::withBytes(BTBOARD_NAME, sizeof BTBOARD_NAME);
		if (b->key && b->name)
			return b;
	}
	OSSafeReleaseNULL(b);
	return nullptr;
}

void AnathemaBTBoard::free()
{
	OSSafeReleaseNULL(key);
	OSSafeReleaseNULL(name);
	OSDictionary::free();
}

OSObject *AnathemaBTBoard::getObject(const OSSymbol *k) const
{
	if (!k || k != key)
		return OSDictionary::getObject(k);
	return serviceAsks() ? name : nullptr;
}

/* in the place of the root's own name (btboard.h): its bytes, for the service the other name. A list, a single question and the
 * kernel's own readers all take the bytes from here; a kernel thread has no signed name and gets the root's own */
class AnathemaBTBoardOver : public OSData {
	OSDeclareDefaultStructors(AnathemaBTBoardOver)
public:
	static AnathemaBTBoardOver *make(const OSData *own);
	using OSData::getBytesNoCopy;
	const void *getBytesNoCopy() const override;
};
OSDefineMetaClassAndStructors(AnathemaBTBoardOver, OSData)

static const char kBoardName[] = BTBOARD_NAME;

AnathemaBTBoardOver *AnathemaBTBoardOver::make(const OSData *own)
{
	auto *b = new AnathemaBTBoardOver;
	if (b && !b->initWithData(own))
		OSSafeReleaseNULL(b);
	return b;
}

const void *AnathemaBTBoardOver::getBytesNoCopy() const
{
	return serviceAsks() ? kBoardName : OSData::getBytesNoCopy();
}

/* gBoardLock is taken before gPastLock, never inside it */
static IOLock *gBoardLock;
static OSObject *gBoard;                /* ours on the root */
static OSData *gOwnName;                /* the root's own name, when ours is in its place */

/* before the service may look at `d`. true: the name is there */
static bool boardOn(IOUSBHostDevice *d)
{
	if (!gBoardLock || anxOff("btboard"))
		return false;
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	if (!root)
		return false;
	IOLockLock(gBoardLock);
	if (!gBoard) {
		OSObject *name = root->copyProperty(BTBOARD_KEY), *in = root->copyProperty(BTBOARD_IN);
		OSData *own = OSDynamicCast(OSData, name);
		enum btboard_way way = btboard_way(name, own ? own->getLength() : 0, in);
		if (way == BTBOARD_LEAVE)
			LOG("the PC has %s already, left as it is", name ? "a board name" : "a " BTBOARD_IN);
		else {
			gBoard = way == BTBOARD_OVER ? (OSObject *)AnathemaBTBoardOver::make(own) : AnathemaBTBoard::make();
			if (gBoard && !root->setProperty(way == BTBOARD_OVER ? BTBOARD_KEY : BTBOARD_IN, gBoard))
				OSSafeReleaseNULL(gBoard);
			if (gBoard && way == BTBOARD_OVER) {
				own->retain();
				gOwnName = own;
			}
			if (gBoard)
				LOG("the Bluetooth service, and nobody else, is told the board name " BTBOARD_NAME "%s", gOwnName ? ", all others the PC's own" : "");
		}
		OSSafeReleaseNULL(name);
		OSSafeReleaseNULL(in);
	}
	bool is = gBoard != nullptr;
	if (is)
		d->setProperty(kBoard, kOSBooleanTrue);
	IOLockUnlock(gBoardLock);
	root->release();
	return is;
}

/* true: the name is still there. It goes with the last adapter, or `now` */
static bool boardStays(bool now)
{
	if (!gBoardLock)
		return false;
	IOLockLock(gBoardLock);
	bool any = false;
	OSDictionary *m = gBoard ? IOService::serviceMatching("IOUSBHostDevice") : nullptr;
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	while (OSObject *o = it ? it->getNextObject() : nullptr) {
		auto *d = OSDynamicCast(IOUSBHostDevice, o);
		if (!d || d->isInactive() || d->getProperty(kBoard) != kOSBooleanTrue)
			continue;
		any = true;
		if (now)
			d->removeProperty(kBoard);
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(m);
	if (gBoard && (now || !any)) {
		IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
		bool gone = root != nullptr;
		if (root && gOwnName) {
			OSObject *is = root->copyProperty(BTBOARD_KEY);
			gone = is != gBoard || root->setProperty(BTBOARD_KEY, gOwnName);
			OSSafeReleaseNULL(is);
		} else if (root)
			root->removeProperty(BTBOARD_IN);
		if (gone) {
			OSSafeReleaseNULL(gOwnName);
			OSSafeReleaseNULL(gBoard);
			LOG("no adapter: the board name is gone");
		}
		OSSafeReleaseNULL(root);
	}
	bool stays = gBoard != nullptr;
	IOLockUnlock(gBoardLock);
	return stays;
}

/* runs while the service has an adapter, and a minute longer; the kext stays loaded that long */
static void guard(void *, wait_result_t)
{
	IONotifier *n = registerSleepWakeInterest(sleepHeard, nullptr), *l = registerPrioritySleepWakeInterest(sleepHeard, &gSleep);
	uint64_t none = 0;
	bool named = true;              /* perhaps */
	IOLockLock(gPastLock);
	while (n && l) {
		IOUSBHostDevice *d = gOut;
		if (!gPull && btsleep_take(&gSleep, false, nowMs()))
			gPull = true;
		if (gPull || (d && d->isInactive())) {
			bool pull = gPulling = gPull;
			gPull = false;
			gOut = nullptr;
			IOLockUnlock(gPastLock);
			if (pull && d)
				takeAway(d);
			IOLockLock(gPastLock);
			void *ack = gAck;
			gAck = nullptr;
			gPulling = false;
			IOLockUnlock(gPastLock);
			if (ack)
				acknowledgeSleepWakeNotification(ack);
			OSSafeReleaseNULL(d);
			IOLockLock(gPastLock);
			continue;
		}
		if (gOut && gWatching && !gWatch.over) {
			d->retain();
			IOLockUnlock(gPastLock);
			watch(d);
			d->release();
			IOLockLock(gPastLock);
			if (gPull || gOut != d || d->isInactive())
				continue;
		}
		if (gOut || gSleep.asleep) {
			none = 0;
			named = true;
		}
		else if (!none)
			none = nowMs();
		else if (named && nowMs() - none >= BTBOARD_GONE_MS) {
			IOLockUnlock(gPastLock);
			named = boardStays(false);
			IOLockLock(gPastLock);
			if (named)              /* a second adapter */
				none = 0;
			continue;
		}
		else if (nowMs() - none > kGuardMs)
			break;
		uint64_t end;
		clock_interval_to_deadline(gSleep.pending ? 200 : gOut && gWatching && !gWatch.over ? 1000 : gOut ? 30000 : 5000, kMillisecondScale, &end);
		IOLockSleepDeadline(gPastLock, &gSleep, end, THREAD_UNINT);
	}
	gGuard = false;                 /* from here sleepHeard() asks for nothing */
	IOUSBHostDevice *d = gOut;
	gOut = nullptr;
	IOLockUnlock(gPastLock);
	if (n)
		n->remove();
	if (l)
		l->remove();
	if (!n || !l) {
		LOG("not told of sleep, Bluetooth may be dead after one");
		boardStays(true);       /* nobody would take it away with the adapter */
	}
	OSSafeReleaseNULL(d);
	OSKextReleaseKextWithLoadTag(OSKextGetCurrentLoadTag());
	addWorker(-1);
}

/* before the service may look at it. `ours`: we handed it over. One whose own number the service knows is never in our hands,
 * but pulled and plugged in it is overlooked just the same: it is only watched, a sleep stays as it is for it, and it never
 * takes the place of another adapter (nor its own a second time: matching may ask more than once) */
static void given(IOUSBHostDevice *d, bool ours)
{
	bool sleep = ours && !anxOff("btsleep"), look = !anxOff("btwatch");
	if (!boardOn(d) && !sleep && !look)
		return;
	d->retain();
	IOLockLock(gPastLock);
	if (!ours && gOut && !gOut->isInactive()) {
		IOLockUnlock(gPastLock);
		d->release();
		return;
	}
	gSleeping = sleep;
	gWatching = look;
	btwatch_new(&gWatch);
	gCame = nowMs();
	if (ours)
		btsleep_given(&gSleep);
	IOUSBHostDevice *old = gOut;
	gOut = d;
	bool first = !gGuard;
	gGuard = true;
	IOLockWakeup(gPastLock, &gSleep, false);
	IOLockUnlock(gPastLock);
	OSSafeReleaseNULL(old);
	if (!first)
		return;
	OSKextRetainKextWithLoadTag(OSKextGetCurrentLoadTag());
	addWorker(1);
	thread_t t;
	if (kernel_thread_start(guard, nullptr, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
		return;
	}
	IOLockLock(gPastLock);
	gGuard = false;
	old = gOut;
	gOut = nullptr;
	IOLockUnlock(gPastLock);
	OSSafeReleaseNULL(old);
	boardStays(true);
	addWorker(-1);
	OSKextReleaseKextWithLoadTag(OSKextGetCurrentLoadTag());
}

class AnathemaBTFirmware : public IOService {
	OSDeclareDefaultStructors(AnathemaBTFirmware)
public:
	bool init(OSDictionary *d) override;
	void free() override;
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;
	bool finalize(IOOptionBits options) override;
	void stop(IOService *provider) override;

private:
	IOUSBHostDevice *dev;
	IOUSBHostInterface *intf;
	IOUSBHostPipe *evtPipe, *inPipe, *outPipe;
	IOBufferMemoryDescriptor *evtBuf, *ioBuf;
	IOLock *lock;
	bool devOpen, intfOpen, gone;
	bool held;                      /* only kept from the service until the machine is awake */
	bool loading, unloaded;         /* unloaded: by hand, in the middle of a load */
	IOOptionBits later;
	/* the read of the interrupt endpoint: it stays posted until something comes */
	bool posted, arrived;
	IOReturn evtStatus;
	uint32_t evtLen, evtMax;
	uint32_t location, ids;
	struct btfw core;

	bool take(IOUSBHostDevice *d);
	void letGo();
	bool endLoad();
	void giveBack();
	void showAs();
	void nameAs();
	void quiet();
	bool haveFiles();
	void work();
	bool hold(IOUSBHostDevice *d);
	void number(uint32_t to);
	void holdWork();
	static void worker(void *me, wait_result_t);
	static void eventDone(void *owner, void *, IOReturn status, uint32_t bytes);

	static int opControl(void *, const uint8_t *, uint32_t, uint32_t);
	static int opEvent(void *, uint8_t *, uint32_t, uint32_t);
	static int opOut(void *, const uint8_t *, uint32_t, uint32_t);
	static int opIn(void *, uint8_t *, uint32_t, uint32_t);
	static int opSetup(void *, uint8_t, uint8_t, uint16_t, uint16_t, uint8_t *, uint32_t, uint32_t);
	static uint64_t opNow(void *) { return nowMs(); }
	static void opSleep(void *, uint32_t ms) { IOSleep(ms); }
	static bool opKnown(void *, const char *n) { return anx_fw_pin_index(n) >= 0; }
	static bool opFile(void *, const char *n, const uint8_t **d, size_t *l) { return anx_fw_get(n, d, l); }
	static void *opAlloc(size_t n) { return IOMallocData(n); }
	static void opRelease(void *p, size_t n) { IOFreeData(p, n); }
	static void opSay(void *, const char *t) { LOG("%s", t); }
	static const struct btfw_ops ops;
};

#define super IOService
OSDefineMetaClassAndStructors(AnathemaBTFirmware, IOService)

const struct btfw_ops AnathemaBTFirmware::ops = { opControl, opEvent, opOut, opIn, opSetup, opNow, opSleep, opKnown, opFile, opAlloc, opRelease, opSay };

/* ---- transfers ---- */

int AnathemaBTFirmware::opControl(void *c, const uint8_t *d, uint32_t n, uint32_t ms)
{
	auto *me = (AnathemaBTFirmware *)c;
	StandardUSB::DeviceRequest q = {};
	q.bmRequestType = 0x20;         /* class, device, out: a command (Core specification, part B, 2.2.2) */
	q.wLength = OSSwapHostToLittleInt16((uint16_t)n);
	uint32_t done = 0;
	if (n > kBuf || me->gone)
		return -1;
	memcpy(me->ioBuf->getBytesNoCopy(), d, n);
	/* through the interface: the device keeps a reference to whoever asks it directly until it is unplugged, and we could
	 * not be unloaded (26C62) */
	IOReturn r = me->intf->deviceRequest(q, me->ioBuf, done, ms);
	return r == kIOReturnSuccess && done == n ? (int)n : timedOut(r) ? BTFW_TIMEOUT : -1;
}

void AnathemaBTFirmware::eventDone(void *owner, void *, IOReturn status, uint32_t bytes)
{
	auto *me = (AnathemaBTFirmware *)owner;
	IOLockLock(me->lock);
	me->evtStatus = status;
	me->evtLen = bytes;
	me->posted = false;
	me->arrived = true;
	IOLockWakeup(me->lock, &me->arrived, false);
	IOLockUnlock(me->lock);
}

int AnathemaBTFirmware::opEvent(void *c, uint8_t *buf, uint32_t size, uint32_t ms)
{
	auto *me = (AnathemaBTFirmware *)c;
	uint64_t end;
	clock_interval_to_deadline(ms, kMillisecondScale, &end);
	IOLockLock(me->lock);
	if (!me->posted && !me->arrived && !me->gone) {
		IOUSBHostCompletion done = { me, eventDone, nullptr };
		me->posted = true;
		IOLockUnlock(me->lock);         /* the completion may come before io() is back */
		IOReturn r = me->evtPipe->io(me->evtBuf, me->evtMax, &done, 0);
		IOLockLock(me->lock);
		if (r != kIOReturnSuccess) {
			me->posted = false;
			IOLockUnlock(me->lock);
			return -1;
		}
	}
	while (!me->arrived && !me->gone)
		if (IOLockSleepDeadline(me->lock, &me->arrived, end, THREAD_UNINT) == THREAD_TIMED_OUT)
			break;
	int n = BTFW_TIMEOUT;
	if (me->arrived) {
		me->arrived = false;
		n = me->evtStatus != kIOReturnSuccess || me->evtLen > size ? -1 : (int)me->evtLen;
		if (n > 0)
			memcpy(buf, me->evtBuf->getBytesNoCopy(), (size_t)n);
	} else if (me->gone)
		n = -1;
	IOLockUnlock(me->lock);
	return n;
}

int AnathemaBTFirmware::opOut(void *c, const uint8_t *d, uint32_t n, uint32_t ms)
{
	auto *me = (AnathemaBTFirmware *)c;
	uint32_t done = 0;
	if (n > kIo || me->gone || !me->outPipe)
		return -1;
	memcpy(me->ioBuf->getBytesNoCopy(), d, n);
	IOReturn r = me->outPipe->io(me->ioBuf, n, done, ms);
	return r == kIOReturnSuccess ? (int)done : -1;
}

int AnathemaBTFirmware::opIn(void *c, uint8_t *buf, uint32_t size, uint32_t ms)
{
	auto *me = (AnathemaBTFirmware *)c;
	uint32_t done = 0;
	if (me->gone || !me->inPipe)
		return -1;
	/* a whole number of packets, or a longer answer than asked for would be an error on the bus */
	IOReturn r = me->inPipe->io(me->ioBuf, kIn, done, ms);
	if (r != kIOReturnSuccess || done > size)
		return timedOut(r) ? BTFW_TIMEOUT : -1;
	memcpy(buf, me->ioBuf->getBytesNoCopy(), done);
	return (int)done;
}

int AnathemaBTFirmware::opSetup(void *c, uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint8_t *buf, uint32_t n, uint32_t ms)
{
	auto *me = (AnathemaBTFirmware *)c;
	StandardUSB::DeviceRequest q = {};
	q.bmRequestType = type;
	q.bRequest = request;
	q.wValue = OSSwapHostToLittleInt16(value);
	q.wIndex = OSSwapHostToLittleInt16(index);
	q.wLength = OSSwapHostToLittleInt16((uint16_t)n);
	uint32_t done = 0;
	if (n > kBuf || me->gone)
		return -1;
	if (n && !(type & 0x80))
		memcpy(me->ioBuf->getBytesNoCopy(), buf, n);
	/* a request without data gets no buffer; through the interface as in opControl() */
	IOReturn r = me->intf->deviceRequest(q, n ? me->ioBuf : (IOMemoryDescriptor *)nullptr, done, ms);
	if (r != kIOReturnSuccess && !me->gone)
		LOG("request %02x %02x %04x %04x: %x", type, request, value, index, r);
	if (r != kIOReturnSuccess || done > n)
		return timedOut(r) ? BTFW_TIMEOUT : -1;
	if (type & 0x80)
		memcpy(buf, me->ioBuf->getBytesNoCopy(), done);
	return (int)done;
}

/* ---- the device ---- */

bool AnathemaBTFirmware::init(OSDictionary *d)
{
	if (!super::init(d))
		return false;
	IOLock **const locks[] = { &gPastLock, &gBoardLock };
	for (auto to : locks)
		if (!*to) {
			IOLock *l = IOLockAlloc();
			if (l && !OSCompareAndSwapPtr(nullptr, l, to))
				IOLockFree(l);
		}
	lock = IOLockAlloc();
	return lock && gPastLock && gBoardLock;
}

void AnathemaBTFirmware::free()
{
	OSSafeReleaseNULL(evtPipe);
	OSSafeReleaseNULL(inPipe);
	OSSafeReleaseNULL(outPipe);
	OSSafeReleaseNULL(intf);
	OSSafeReleaseNULL(dev);
	OSSafeReleaseNULL(evtBuf);
	OSSafeReleaseNULL(ioBuf);
	if (lock)
		IOLockFree(lock);
	super::free();
}

/* for a device that says of itself only "see my interfaces": is the first one Bluetooth's? MediaTek also makes phones */
static bool bluetoothFirst(IOUSBHostDevice *d)
{
	auto *c = (const uint8_t *)d->getConfigurationDescriptor(0);
	uint32_t len = c ? c[2] | c[3] << 8 : 0;
	for (uint32_t i = 0; i + 9 <= len && c[i] >= 2; i += c[i])
		if (c[i + 1] == 4)
			return c[i] >= 9 && c[i + 5] == 0xe0 && c[i + 6] == 1 && c[i + 7] == 1;
	return false;
}

IOService *AnathemaBTFirmware::probe(IOService *provider, SInt32 *score)
{
	auto *d = OSDynamicCast(IOUSBHostDevice, provider);
	const StandardUSB::DeviceDescriptor *dd = d ? d->getDeviceDescriptor() : nullptr;
	if (!dd || !super::probe(provider, score))
		return nullptr;
	/* the personalities for a class are there for Realtek's and MediaTek's own ids, the others have one each */
	uint16_t vendor = OSSwapLittleToHostInt16(dd->idVendor);
	if (getProperty("AnathemaOwnIdsOnly") && vendor != kVendorRealtek && vendor != kVendorMediaTek) {
		if (btid_untouched(vendor) && !d->getProperty(kReady) && !anxOff("btfirmware"))
			given(d, false);
		return nullptr;
	}
	if (getProperty("AnathemaLookInside") && vendor != kVendorMediaTek)
		return nullptr;         /* this personality is offered every device with several functions, webcams too */
	if (getProperty("AnathemaLookInside") && !bluetoothFirst(d)) {
		LOG("%04x:%04x is not a Bluetooth controller first of all, left alone", vendor, OSSwapLittleToHostInt16(dd->idProduct));
		return nullptr;
	}
	if (d->getProperty(kReady))
		return nullptr;         /* we are through with it: the next driver's */
	return anxOff("btfirmware") ? nullptr : this;
}

/* opens the device and its first interface; false: closed again */
bool AnathemaBTFirmware::take(IOUSBHostDevice *d)
{
	const StandardUSB::ConfigurationDescriptor *cd;
	const StandardUSB::EndpointDescriptor *ep;
	OSIterator *it = nullptr;
	evtBuf = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kBuf, PAGE_SIZE);
	ioBuf = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kIo, PAGE_SIZE);
	if (!evtBuf || !ioBuf) {
		LOG("no memory for the transfers");
		return false;
	}
	d->retain();
	dev = d;
	if (!d->open(this)) {
		LOG("the device is taken already");
		return false;
	}
	devOpen = true;
	/* without `matchInterfaces` no other driver sees the interfaces while they are ours */
	cd = d->getConfigurationDescriptor(0);
	if (!cd || d->setConfiguration(cd->bConfigurationValue, false) != kIOReturnSuccess)
		goto no;
	it = d->getChildIterator(gIOServicePlane);
	while (OSObject *o = it ? it->getNextObject() : nullptr) {
		auto *i = OSDynamicCast(IOUSBHostInterface, o);
		const StandardUSB::InterfaceDescriptor *id = i ? i->getInterfaceDescriptor() : nullptr;
		if (id && id->bInterfaceNumber == 0) {
			i->retain();
			intf = i;
			break;
		}
	}
	OSSafeReleaseNULL(it);
	if (!intf || !intf->open(this))
		goto no;
	intfOpen = true;
	evtPipe = intf->copyPipe(0x81);
	inPipe = intf->copyPipe(0x82);
	outPipe = intf->copyPipe(0x02);
	ep = evtPipe ? evtPipe->getEndpointDescriptor() : nullptr;
	if (!ep)
		goto no;
	/* one packet a read: an event may end with a full one, and nothing would tell the end */
	evtMax = OSSwapLittleToHostInt16(ep->wMaxPacketSize) & 0x7ff;
	if (evtMax && evtMax <= kBuf)
		return true;
no:
	LOG("the device has no first interface as Bluetooth controllers have it");
	giveBack();
	return false;
}

/* from any thread, more than once. Every transfer returns */
void AnathemaBTFirmware::letGo()
{
	IOLockLock(lock);
	bool i = intfOpen, d = devOpen;
	gone = true;
	intfOpen = devOpen = false;
	IOLockWakeup(lock, &arrived, false);
	IOLockUnlock(lock);
	if (i)
		intf->close(this);
	if (d)
		dev->close(this);
}

/* start() does not want it: the next driver gets the device as it came. Interfaces of the configuration we chose would
 * stay for ever without being offered to anybody (26C62). Something keeps a reference to this object until the device is
 * gone, so what is big goes here and not in free() */
void AnathemaBTFirmware::giveBack()
{
	IOLockLock(lock);
	bool i = intfOpen;
	intfOpen = false;
	IOLockUnlock(lock);
	if (i)
		intf->close(this);
	OSSafeReleaseNULL(evtPipe);
	OSSafeReleaseNULL(inPipe);
	OSSafeReleaseNULL(outPipe);
	OSSafeReleaseNULL(intf);
	if (devOpen)
		dev->setConfiguration(0, false);
	OSSafeReleaseNULL(evtBuf);
	OSSafeReleaseNULL(ioBuf);
	letGo();
}

/* before giveBack(): from then on Apple's service may look. It reads the node's properties, not the descriptor; we, and
 * the pipes, go by the descriptor. The properties end with the node, so every plugging in and every reset comes through
 * here again */
void AnathemaBTFirmware::showAs()
{
	uint32_t to = btid_shown(ids);
	if (to == ids || anxOff("btid"))
		return;
	/* both or neither: half of it would be a controller nobody makes. A new value for a name the node has takes no memory */
	OSNumber *v = OSNumber::withNumber(to >> 16, 16), *p = OSNumber::withNumber(to & 0xffff, 16);
	bool ok = v && p && dev->setProperty("AnathemaBTOwnId", ids, 32);
	if (ok) {
		dev->setProperty("idVendor", v);
		dev->setProperty("idProduct", p);
	}
	OSSafeReleaseNULL(v);
	OSSafeReleaseNULL(p);
	if (!ok) {
		LOG("%04x:%04x keeps its own number: no memory", ids >> 16, ids & 0xffff);
		return;
	}
	LOG("%04x:%04x is shown to macOS as %04x:%04x", ids >> 16, ids & 0xffff, to >> 16, to & 0xffff);
}

/* ---- the name, on test machines (btname.h) ---- */

static const char *const kNames[2] = { "USB Product Name", "kUSBProductString" }, *const kOwn[2] = { "AnathemaBTOwnName", "AnathemaBTOwnName2" };
static IOUSBHostDevice *gNamed;         /* under gPastLock: one adapter at a time, the service takes one */

static bool inVM()
{
	uint32_t a = 1, b, c = 0, d;
	__asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	return c >> 31;                 /* no real processor sets it */
}

static bool stored(unsigned i)          /* only whether it is there; nothing here writes one */
{
	IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane);
	OSObject *v = o ? o->copyProperty(btname_values[i]) : nullptr;
	bool is = v != nullptr;
	OSSafeReleaseNULL(v);
	OSSafeReleaseNULL(o);
	return is;
}

static void namesBack(IOUSBHostDevice *d)
{
	OSObject *own[2] = { d->copyProperty(kOwn[0]), d->copyProperty(kOwn[1]) };      /* they stay readable there */
	for (unsigned i = 0; i < 2; i++)
		if (own[i])
			d->setProperty(kNames[i], own[i]);
	OSIterator *it = d->getChildIterator(gIOServicePlane);
	/* interfaces made meanwhile took the name over from the device. After the device: one made just now has the right one */
	while (OSObject *o = it ? it->getNextObject() : nullptr) {
		auto *n = OSDynamicCast(IOUSBHostInterface, o);
		for (unsigned i = 0; n && i < 2; i++) {
			OSObject *is = n->copyProperty(kNames[i]);
			OSString *t = OSDynamicCast(OSString, is);
			if (own[i] && t && t->isEqualTo(BTNAME_SHOWN))
				n->setProperty(kNames[i], own[i]);
			OSSafeReleaseNULL(is);
		}
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(own[0]);
	OSSafeReleaseNULL(own[1]);
}

static void nameWatch(void *p, wait_result_t)
{
	auto *d = (IOUSBHostDevice *)p;
	uint64_t t = nowMs(), last = t, ran = 0, ms = 0;
	enum btname_next n;
	while ((n = btname_next(d->isInactive(), stored(0), stored(1), ran)) == BTNAME_WAIT) {
		IOSleep(500);
		ms = nowMs();
		ran = btname_ran(ran, servicePid() != 0, ms - last);
		last = ms;
	}
	ms = nowMs() - t;
	if (n != BTNAME_LEFT)
		namesBack(d);
	LOG("%s after %llu ms (service seen for %llu ms)", n == BTNAME_BACK_WRITTEN ? "own name again, the service has written its values" :
	    n == BTNAME_BACK_LATE ? "own name again, the service has written nothing" : "adapter gone under its other name", ms, ran);
	IOLockLock(gPastLock);
	if (gNamed == d)
		gNamed = nullptr;
	IOLockUnlock(gPastLock);
	d->release();
	OSKextReleaseKextWithLoadTag(OSKextGetCurrentLoadTag());
	addWorker(-1);                  /* btfwStop() waits for this one too */
}

/* beside showAs(), before the service may look */
void AnathemaBTFirmware::nameAs()
{
	if (!btname_wanted(inVM(), anxOff("btname"), stored(0), stored(1)))
		return;
	IOLockLock(gPastLock);
	bool mine = !gNamed || gNamed->isInactive();
	if (mine)
		gNamed = dev;
	IOLockUnlock(gPastLock);
	if (!mine)
		return;
	/* the kext stays until the names are back: without an object of ours macOS would unload it after a minute */
	OSKextRetainKextWithLoadTag(OSKextGetCurrentLoadTag());
	addWorker(1);
	dev->retain();
	for (unsigned i = 0; i < 2; i++)
		if (OSObject *own = dev->copyProperty(kNames[i])) {
			if (dev->setProperty(kOwn[i], own))             /* else it could not be put back */
				dev->setProperty(kNames[i], BTNAME_SHOWN);
			own->release();
		}
	LOG("test machine without the service's stored values: named \"%s\" until it has written them", BTNAME_SHOWN);
	thread_t t;
	if (kernel_thread_start(nameWatch, dev, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
		return;
	}
	namesBack(dev);
	IOLockLock(gPastLock);
	gNamed = nullptr;
	IOLockUnlock(gPastLock);
	dev->release();
	addWorker(-1);
	OSKextReleaseKextWithLoadTag(OSKextGetCurrentLoadTag());
}

/* nobody writes into our memory any more, and no completion comes */
void AnathemaBTFirmware::quiet()
{
	IOLockLock(lock);
	while (posted) {
		IOLockUnlock(lock);
		evtPipe->abort(IOUSBHostIOSource::kAbortSynchronous);          /* no client named: only control endpoints may, here it would abort nothing */
		IOLockLock(lock);
		uint64_t end;
		clock_interval_to_deadline(100, kMillisecondScale, &end);
		if (posted)
			IOLockSleepDeadline(lock, &arrived, end, THREAD_UNINT);
	}
	arrived = false;
	IOLockUnlock(lock);
}

bool AnathemaBTFirmware::haveFiles()
{
	const uint8_t *d;
	size_t l;
	for (unsigned i = 0; i < core.nfiles; i++)
		if (!anx_fw_get(core.files[i], &d, &l))
			return false;
	return true;
}

/* what the node says; the descriptor keeps the truth */
void AnathemaBTFirmware::number(uint32_t to)
{
	dev->setProperty("idVendor", to >> 16, 16);
	dev->setProperty("idProduct", to & 0xffff, 16);
}

/* the adapter came back in a sleep before which we took it away. Nothing is asked of it yet, and the node says a number
 * nobody drives. false: goes the usual way */
bool AnathemaBTFirmware::hold(IOUSBHostDevice *d)
{
	if (!d->open(this))
		return false;
	d->retain();
	dev = d;
	devOpen = held = true;
	number(0xffffffff);
	setProperty("AnathemaBTState", "waiting for the machine to wake");
	retain();                       /* the thread's, as in start() */
	addWorker(1);
	thread_t t;
	if (kernel_thread_start(worker, this, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
		return true;
	}
	addWorker(-1);
	number(ids);
	d->close(this);
	devOpen = held = false;
	dev = nullptr;
	d->release();
	release();
	return false;
}

void AnathemaBTFirmware::holdWork()
{
	uint64_t t = nowMs();
	IOLockLock(lock);
	while (!gone && holds()) {
		uint64_t end;
		clock_interval_to_deadline(250, kMillisecondScale, &end);
		IOLockSleepDeadline(lock, &arrived, end, THREAD_UNINT);
	}
	bool off = gone;
	loading = !off;                 /* an unload by hand waits for the few lines below */
	IOLockUnlock(lock);
	if (dev->isInactive())
		return;
	number(ids);
	if (off) {                      /* stopped by hand: whoever is left may have it */
		dev->registerService();
		return;
	}
	LOG("%04x:%04x held for %llu ms, the machine is awake", ids >> 16, ids & 0xffff, nowMs() - t);
	letGo();
	/* offered anew: start() looks at it from the beginning */
	if (!endLoad() && terminate(kIOServiceSynchronous))
		dev->registerService();
}

bool AnathemaBTFirmware::start(IOService *provider)
{
	auto *d = OSDynamicCast(IOUSBHostDevice, provider);
	const StandardUSB::DeviceDescriptor *dd = d ? d->getDeviceDescriptor() : nullptr;
	if (!dd || !super::start(provider))
		return false;
	uint16_t vendor = OSSwapLittleToHostInt16(dd->idVendor), product = OSSwapLittleToHostInt16(dd->idProduct);
	ids = (uint32_t)vendor << 16 | product;
	if (OSNumber *n = OSDynamicCast(OSNumber, provider->getProperty("locationID")))
		location = n->unsigned32BitValue();
	if (holds() && hold(d))
		return true;
	enum btfw_state st = BTFW_FAILED;
	if (take(d)) {
		btfw_init(&core, &ops, this, vendor == kVendorIntel ? BTFW_INTEL : getProperty("AnathemaQualcomm") ? BTFW_QUALCOMM :
		    getProperty("AnathemaMediaTek") || vendor == kVendorMediaTek ? BTFW_MEDIATEK : BTFW_REALTEK, product);
		core.release = OSSwapLittleToHostInt16(dd->bcdDevice);
		st = btfw_identify(&core);
		if (st == BTFW_RUNNING && !anxOff("btsettle") && btfw_settle(&core))
			LOG("no answer to a reset, handed over as it is");
		quiet();
	}
	Past p = past(location, ids);
	const char *why = nullptr;
	bool bootloader = core.maker == BTFW_MEDIATEK || core.maker == BTFW_QUALCOMM || (core.maker == BTFW_INTEL && !core.reset_first);       /* no Bluetooth at all without its firmware */
	switch (st) {
	case BTFW_RUNNING:
		why = p.loads ? "runs with its new firmware" : "needs nothing from us";
		break;
	case BTFW_FAILED:
		why = "does not answer";
		break;
	case BTFW_REFUSED:
		setProperty("AnathemaBTState", "no firmware for it");
		LOG("%04x:%04x stays off: no driver could do anything with it", vendor, product);
		break;
	case BTFW_NEEDS:
		if (p.loads && !bootloader)
			why = "works, and looks the same after its firmware was loaded";
		else if (p.loads + p.failures >= kTries && !bootloader)
			why = "does not take its firmware, left as it is";
		else if (p.loads + p.failures >= kTries) {
			setProperty("AnathemaBTState", "does not take its firmware");
			LOG("%04x:%04x does not take %s, stays off", vendor, product, core.files[0]);
			st = BTFW_REFUSED;
		}
		break;
	}
	if (why) {
		LOG("%04x:%04x %s", vendor, product, why);
		if (st != BTFW_FAILED) {
			remember({ location, ids, 0, 0, 0 });
			showAs();
			nameAs();
			given(dev, true);
		}
		giveBack();
		super::stop(provider);
		return false;
	}
	if (st == BTFW_REFUSED)
		return true;
	setProperty("AnathemaBTState", "waiting for its firmware");
	setProperty("AnathemaBTFirmware", core.files[0]);
	LOG("%04x:%04x wants %s%s%s", vendor, product, core.files[0], core.nfiles > 1 ? " and " : "", core.nfiles > 1 ? core.files[1] : "");
	char files[2][sizeof core.files[0]];                    /* the thread asks the chip again and writes core's */
	memcpy(files, core.files, sizeof files);
	const char *names[2] = { files[0], files[1] };
	unsigned count = core.nfiles;
	retain();                       /* the thread's; the object keeps the kext loaded */
	addWorker(1);
	thread_t t;
	if (kernel_thread_start(worker, this, &t) != KERN_SUCCESS) {
		addWorker(-1);
		release();
		LOG("no thread to load it with, given back");
		giveBack();
		super::stop(provider);
		return false;
	}
	thread_deallocate(t);
	/* last: the thread that waits for the files holds this object until stop(), which a start() that failed doesn't get */
	if (anx_fw_need(names, count) || anxFwAwait(this, "AnathemaBTFirmware"))
		return true;
	/* no memory for that thread: nobody would ever bring the files. Unless they have just come for another adapter */
	IOLockLock(lock);
	bool busy = loading;
	if (!busy)
		gone = true;
	IOLockUnlock(lock);
	if (busy)
		return true;
	LOG("nobody to wait for its firmware, given back");
	giveBack();
	super::stop(provider);
	return false;
}

void AnathemaBTFirmware::worker(void *me, wait_result_t)
{
	if (((AnathemaBTFirmware *)me)->held)
		((AnathemaBTFirmware *)me)->holdWork();
	else
		((AnathemaBTFirmware *)me)->work();
	if (((AnathemaBTFirmware *)me)->endLoad()) {
		((AnathemaBTFirmware *)me)->letGo();
		((AnathemaBTFirmware *)me)->super::finalize(((AnathemaBTFirmware *)me)->later);
	}
	/* once the last object is gone the kext may be unloaded, with this thread still in it: btfwStop() waits for it. Holding
	 * the kext instead, macOS would not even ask a driver that waits for its file to stop (26C62) */
	((AnathemaBTFirmware *)me)->release();
	addWorker(-1);
	/* returning ends the thread in the kernel's code, not in ours */
}

/* from the kext's stop routine, when no object is left */
extern "C" void btfwStop(void)
{
	if (!gPastLock)
		return;
	IOLockLock(gPastLock);
	while (gWorkers)
		IOLockSleep(gPastLock, &gWorkers, THREAD_UNINT);
	IOLockUnlock(gPastLock);
	IOSleep(100);                   /* the last thread has a few instructions of ours left after its unlock */
	IOLockFree(gPastLock);
	gPastLock = nullptr;
	if (gBoardLock)
		IOLockFree(gBoardLock);
	gBoardLock = nullptr;
}

bool AnathemaBTFirmware::endLoad()
{
	IOLockLock(lock);
	loading = false;
	bool u = unloaded;
	IOLockUnlock(lock);
	return u;
}

/* The kext unloaded by hand: macOS comes here without didTerminate(), and from here stops, closes and detaches at once
 * (26C62). In the middle of a load that waits for its end, a few seconds: cut off, the chip keeps half a firmware and takes
 * the next driver's questions for more of it, and a reset is refused by then ("not ready"). The unload is refused until then */
bool AnathemaBTFirmware::finalize(IOOptionBits options)
{
	IOLockLock(lock);
	unloaded = loading && !dev->isInactive();
	later = options;
	bool wait = unloaded;
	IOLockUnlock(lock);
	return wait ? true : super::finalize(options);
}

void AnathemaBTFirmware::work()
{
	IOLockLock(lock);
	while (!gone && !haveFiles()) {
		uint64_t end;
		clock_interval_to_deadline(500, kMillisecondScale, &end);
		IOLockSleepDeadline(lock, &arrived, end, THREAD_UNINT);
	}
	bool off = gone;
	loading = !off;
	IOLockUnlock(lock);
	if (off)
		return;
	setProperty("AnathemaBTState", "loading its firmware");
	uint64_t t = nowMs();
	Past p = past(location, ids);
	/* days may lie between start() and the files, with sleep in between: ask again */
	enum btfw_state st = btfw_identify(&core);
	int r = st == BTFW_NEEDS ? btfw_load(&core) : -1;
	quiet();
	bool leaves = !r && core.maker == BTFW_QUALCOMM;        /* the bus by itself, now or in a moment */
	if (gone && !leaves)
		return;                 /* unplugged, or asleep: whoever comes next starts from the beginning */
	if (r == BTFW_NOT_NEEDED || (!r && core.maker == BTFW_MEDIATEK)) {
		/* MediaTek: a reset might switch it off again, and its own driver elsewhere sends none: hand it over as it is */
		if (!r)
			LOG("%s loaded in %llu ms", core.files[0], nowMs() - t);
		remember({ location, ids, 0, 0, 0 });
		dev->setProperty(kReady, kOSBooleanTrue);
		showAs();
		nameAs();
		given(dev, true);
		giveBack();
		if (!endLoad() && terminate(kIOServiceSynchronous))
			dev->registerService();
		return;
	}
	if (!r) {
		p.loads++;
		LOG("%s loaded in %llu ms, the device starts anew", core.files[0], nowMs() - t);
	} else if (st != BTFW_RUNNING) {
		p.failures++;
		LOG("%s could not be loaded (try %u), the device starts anew", core.files[0], p.failures);
	}
	p.at = nowMs();
	remember(p);
	if (leaves) {
		/* looked at as well: once the kext was unloaded, nobody tells us that the device went */
		IOLockLock(lock);
		for (uint64_t t0 = nowMs(); !gone && !dev->isInactive() && nowMs() - t0 < kLeaveMs;) {
			uint64_t end;
			clock_interval_to_deadline(100, kMillisecondScale, &end);
			IOLockSleepDeadline(lock, &arrived, end, THREAD_UNINT);
		}
		off = gone || dev->isInactive();
		IOLockUnlock(lock);
		if (off)
			return;
		LOG("%04x:%04x did not leave by itself", ids >> 16, ids & 0xffff);
	}
	/* while the device is open: closed first, it answers "not ready" (26C62). The reset ends the device object, and with
	 * it us; didTerminate() closes */
	IOReturn e = dev->reset();
	if (e == kIOReturnSuccess || e == kIOReturnNoDevice)
		return;                 /* no device: this object of it is gone already, as it should be */
	LOG("the device could not be reset: %x", e);
	letGo();
	/* somebody else may want it as it is; one that is gone takes no notice of this */
	if (!endLoad() && terminate(kIOServiceSynchronous))
		dev->registerService();
}

bool AnathemaBTFirmware::didTerminate(IOService *provider, IOOptionBits options, bool *defer)
{
	letGo();                        /* stop() is only called once nobody has the device open */
	return super::didTerminate(provider, options, defer);
}

void AnathemaBTFirmware::stop(IOService *provider)
{
	letGo();
	anxFwGone(this);                /* the thread waiting for our files holds us: the kext could not be unloaded */
	super::stop(provider);
}
