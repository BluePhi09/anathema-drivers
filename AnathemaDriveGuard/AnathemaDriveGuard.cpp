// AnathemaDriveGuard: volumes on a member drive of a firmware RAID (Intel RST and others, raid_marks.h) aren't mounted by themselves.
// macOS knows nothing of such a RAID. It sees the drives behind it one by one, and each half of a mirror holds whole volumes: macOS
// mounted both, and writes its own files on each at once, so the halves no longer matched (measured, 2026-12-24). This sets
// "autodiskmount" = false on the drive, the property with which macOS's own disk service leaves a disk alone (diskarbitrationd,
// DADisk.c; it looks at all of a volume's parents). And nothing can write to the drive: a volume mounted by hand (Disk Utility,
// "diskutil mount") was writable, and one file on one half is enough to break a mirror (measured, 2026-12-25). So the drive and all
// that lies on it say that they aren't writable, as a write-protected drive does; such a volume can be mounted, to read.
// The drive that macOS started from is exempt: an old mark can stay on a drive that left its RAID long ago. Which drive that is, the
// kernel knows only once it has found the system's volume; the drives seen before wait for that in early[], and no program runs yet.
// A drive that can't be read is treated as if there were no guard. Boot argument andriveguard=0: off.
// SPDX-License-Identifier: MIT
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <pexpert/pexpert.h>
#include "guard.h"

#define LOG(fmt, ...) IOLog("AnathemaDriveGuard: " fmt "\n", ##__VA_ARGS__)
static const char kMount[] = "autodiskmount", kWhose[] = "AnathemaRAIDMember", kBootMedia[] = "boot-uuid-media";
static const char kLocked[] = "AnathemaRAIDReadOnly";

static IOLock *gLock;                         // for early and rootKnown
static OSArray *early;                        // marked drives that may still turn out to be the start drive
static bool rootKnown;
__attribute__((constructor)) static void setUp() { gLock = IOLockAlloc(); early = OSArray::withCapacity(2); }
__attribute__((destructor)) static void tearDown() { OSSafeReleaseNULL(early); if (gLock) IOLockFree(gLock); }

// IOMedia takes this only in init(). Everything asks it there: open() for writing, write(), unmap(), DKIOCISWRITABLE.
struct Writable : IOMedia { static bool IOMedia::*flag() { return &Writable::_isWritable; } };
static void lockOne(IOMedia *m)
{
	if (!m->isWritable()) return;
	m->*Writable::flag() = false;
	m->setProperty(kIOMediaWritableKey, false);
	if (m->isWritable()) LOG("%s can't be made read-only", m->getName());
}

// The mark first, then what is there already. A partition that appears meanwhile is in the tree before its probe() looks for the mark,
// so one of the two finds the other.
struct Watch { IONotifier *notifier; };
static IOReturn changed(void *, void *, UInt32, IOService *, void *, vm_size_t);
static void lockDrive(IOMedia *drive)
{
	OSObject *before = drive->copyProperty(kLocked);
	drive->setProperty(kLocked, kOSBooleanTrue);
	lockOne(drive);
	if (before) before->release();
	else if (Watch *w = IONewZero(Watch, 1)) w->notifier = drive->registerInterest(gIOGeneralInterest, changed, w);
	if (IORegistryIterator *it = IORegistryIterator::iterateOver(drive, gIOServicePlane, kIORegistryIterateRecursively)) {
		if (OSOrderedSet *all = it->iterateAll()) {  // begins again when the tree changes under it
			for (unsigned i = 0; OSObject *o = all->getObject(i); i++) if (IOMedia *m = OSDynamicCast(IOMedia, o)) lockOne(m);
			all->release();
		}
		it->release();
	}
	LOG("%s: nothing can write to it", drive->getName());
}

// A drive that reports other parameters (its size, say) is set up anew by its driver, writable like at first, and hands that on to its
// partitions (IOMedia::init, IOGUIDPartitionScheme::message). Those hear of it before we do. No attached client of ours instead: the
// kernel would then not ask probe() again about a drive whose partitions it reads anew.
static IOReturn changed(void *watch, void *, UInt32 type, IOService *drive, void *, vm_size_t)
{
	Watch *w = (Watch *)watch;
	if (type == kIOMessageMediaParametersHaveChanged) {
		if (IOMedia *m = OSDynamicCast(IOMedia, drive)) lockDrive(m);
	} else if (type == kIOMessageServiceIsTerminated && w->notifier) {
		w->notifier->remove();
		IODelete(w, Watch, 1);
	}
	return kIOReturnSuccess;
}

// takes the guard off every drive that the system's volume lies on
static void spareStartDrive()
{
	OSObject *o = IOService::getResourceService()->copyProperty(kBootMedia);
	if (IORegistryEntry *root = OSDynamicCast(IORegistryEntry, o)) {
		IORegistryIterator *it = IORegistryIterator::iterateOver(root, gIOServicePlane, kIORegistryIterateParents | kIORegistryIterateRecursively);
		OSOrderedSet *all = it ? it->iterateAll() : nullptr;
		for (unsigned i = 0; all && i < all->getCount(); i++) {
			IORegistryEntry *e = OSDynamicCast(IORegistryEntry, all->getObject(i));
			if (!e) continue;
			OSObject *w = e->copyProperty(kWhose);
			if (OSString *s = OSDynamicCast(OSString, w)) {
				e->removeProperty(kMount);
				e->removeProperty(kWhose);
				LOG("%s: macOS started from this drive: its old mark (%s) doesn't count", e->getName(), s->getCStringNoCopy());
			}
			OSSafeReleaseNULL(w);
		}
		OSSafeReleaseNULL(all);
		OSSafeReleaseNULL(it);
	}
	OSSafeReleaseNULL(o);
}

// the start drive is known: is it this one?
static void settle(IOMedia *drive)
{
	spareStartDrive();
	if (OSObject *w = drive->copyProperty(kWhose)) { lockDrive(drive); w->release(); }
}

class AnathemaDriveGuard : public IOService {
	OSDeclareDefaultStructors(AnathemaDriveGuard)
	IOBufferMemoryDescriptor *buf = nullptr;
	IOMedia *media = nullptr;
	uint64_t have = ~0ull, block = 512;         // what buf holds
	enum { BUF = 8192 };
	bool get(uint64_t at, uint8_t *to, uint32_t n)
	{
		const uint64_t from = at / block * block;   // the drive reads whole blocks
		uint64_t len = (at + n + block - 1) / block * block - from;
		if (len > BUF) return false;
		if (have != from || buf->getLength() < len) {
			UInt64 got = 0;
			have = ~0ull;
			buf->setLength((vm_size_t)len);
			if (media->IOStorage::read(this, from, buf, nullptr, &got) != kIOReturnSuccess || got != len) return false;
			have = from;
		}
		memcpy(to, (uint8_t *)buf->getBytesNoCopy() + (at - from), n);
		return true;
	}
public:
	// All in probe(), never in start(): the kernel calls every probe() on a drive before the first start(), the volumes appear out of
	// the partition map's start(), and nothing says which start() comes first. From start() the mark came too late once in 30 drives.
	IOService *probe(IOService *p, SInt32 *) override
	{
		uint32_t on = 1;
		PE_parse_boot_argn("andriveguard", &on, sizeof on);
		media = OSDynamicCast(IOMedia, p);
		if (on && media && !(media->isWhole() && OSDynamicCast(IOBlockStorageDriver, media->getProvider()))) {
			// a partition, or a disk that APFS makes up out of one
			if (OSObject *o = media->copyProperty(kLocked, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents)) { lockOne(media); o->release(); }
			return nullptr;
		}
		// real drives only: not the disks that APFS or a disk image makes up on top of others, nothing a person puts in and takes out
		if (!on || !media || !media->isWhole() || media->isEjectable() || !media->getSize() || !OSDynamicCast(IOBlockStorageDriver, media->getProvider())) return nullptr;
		block = media->getPreferredBlockSize();
		if (block < 512 || block > 4096 || block & (block - 1)) { LOG("%s: blocks of %llu bytes: not looked at", media->getName(), block); return nullptr; }
		if (!(buf = IOBufferMemoryDescriptor::withCapacity(BUF, kIODirectionIn))) return nullptr;
		if (!media->open(this, 0, kIOStorageAccessReader)) { LOG("%s can't be opened: not looked at", media->getName()); return nullptr; }
		bool failed;
		const char *whose = raidMark(media->getSize(), [](void *c, uint64_t at, uint8_t *to, uint32_t n) { return ((AnathemaDriveGuard *)c)->get(at, to, n); }, this, &failed);
		media->close(this);
		if (failed) LOG("%s: parts of it can't be read%s", media->getName(), whose ? "" : ": treated as an ordinary drive");
		if (whose) {
			media->setProperty(kWhose, whose);
			media->setProperty(kMount, kOSBooleanFalse);
			LOG("%s is a member of a RAID (%s): its volumes aren't mounted by themselves", media->getName(), whose);
			IOLockLock(gLock);
			const bool known = rootKnown;
			if (!known) early->setObject(media);     // AnathemaDriveGuardRoot goes on with it
			IOLockUnlock(gLock);
			if (known) settle(media);
		}
		return nullptr;                             // done: nothing of us stays on the drive
	}
	void free() override { OSSafeReleaseNULL(buf); IOService::free(); }
};
OSDefineMetaClassAndStructors(AnathemaDriveGuard, IOService)

// matched when the kernel has found the system's volume, before any program runs
class AnathemaDriveGuardRoot : public IOService {
	OSDeclareDefaultStructors(AnathemaDriveGuardRoot)
public:
	bool start(IOService *p) override {
		if (!IOService::start(p)) return false;
		IOLockLock(gLock);
		rootKnown = true;
		OSArray *a = early;
		early = nullptr;
		IOLockUnlock(gLock);
		for (unsigned i = 0; a && i < a->getCount(); i++) settle((IOMedia *)a->getObject(i));
		OSSafeReleaseNULL(a);
		return true;
	}
};
OSDefineMetaClassAndStructors(AnathemaDriveGuardRoot, IOService)
