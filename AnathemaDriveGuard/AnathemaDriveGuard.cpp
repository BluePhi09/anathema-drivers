// AnathemaDriveGuard: volumes on a member drive of a firmware RAID (Intel RST and others, raid_marks.h) aren't mounted by themselves.
// macOS knows nothing of such a RAID. It sees the drives behind it one by one, and each half of a mirror holds whole volumes: macOS
// mounted both, and writes its own files on each at once, so the halves no longer matched (measured, 2026-12-24). This sets
// "autodiskmount" = false on the drive, the property with which macOS's own disk service leaves a disk alone (diskarbitrationd,
// DADisk.c; it looks at all of a volume's parents). And nothing can write to the drive: a volume mounted by hand (Disk Utility,
// "diskutil mount") was writable, and one file on one half is enough to break a mirror (measured, 2026-12-25). So the drive and all
// that lies on it say that they aren't writable, as a write-protected drive does; such a volume can be mounted, to read.
// The drive that macOS started from is exempt: an old mark can stay on a drive that left its RAID long ago. Which drive that is, the
// kernel knows only once it has found the system's volume; the drives seen before wait for that in early[], and no program runs yet.
// A drive that can't be read well enough to say whether it has a mark is treated as if it had one, unless it was found fine before;
// so is one in a dock that calls itself removable. USB sticks and external drives without a mark stay as they are.
// Why a drive is read-only, and what to do about it: ioreg -w0 -rd1 -k AnathemaReadOnlyBecause | grep Because
// Boot argument andriveguard=SERIAL (or several, with commas between them): not for these drives. andriveguard=0: off, for every drive.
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
static const char kLocked[] = "AnathemaRAIDReadOnly", kFine[] = "AnathemaRAIDNoMark", kUnread[] = "unknown: it can't be read", kBecause[] = "AnathemaReadOnlyBecause";
static char gArgument[256];                   // andriveguard, read in probe()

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

// the drive's serial number, "" if it has none. An adapter for USB hides the drive's own and has one itself
static void serialOf(IOMedia *drive, char *to, size_t n)
{
	const int up = kIORegistryIterateRecursively | kIORegistryIterateParents;
	OSObject *o = drive->copyProperty(kIOPropertyDeviceCharacteristicsKey, gIOServicePlane, up);
	OSDictionary *d = OSDynamicCast(OSDictionary, o);
	OSString *s = d ? OSDynamicCast(OSString, d->getObject(kIOPropertyProductSerialNumberKey)) : nullptr;
	OSObject *usb = s && s->getLength() ? nullptr : drive->copyProperty("USB Serial Number", gIOServicePlane, up);
	if (usb) s = OSDynamicCast(OSString, usb);
	snprintf(to, n, "%s", s ? s->getCStringNoCopy() : "");
	OSSafeReleaseNULL(usb);
	OSSafeReleaseNULL(o);
}

// for the user, in ioreg
static void explain(IOMedia *drive)
{
	char serial[128], say[512];
	serialOf(drive, serial, sizeof serial);
	char *s = serial, *end;
	while (*s == ' ') s++;
	for (end = s + strlen(s); end > s && end[-1] == ' ';) *--end = 0;
	for (char *c = s; *c; c++) if (*c == ' ') *c = '_';
	OSObject *w = drive->copyProperty(kWhose);
	OSString *whose = OSDynamicCast(OSString, w);
	if (whose && whose->isEqualTo(kUnread))
		snprintf(say, sizeof say, "It could not be read well enough to see whether it belongs to a RAID. Plug it in again or restart. If it isn't in a RAID, the boot argument andriveguard=%s makes it an ordinary drive", *s ? s : "0");
	else
		snprintf(say, sizeof say, "It carries the mark of a RAID (%s), which macOS would damage. If it isn't in a RAID any more, the boot argument andriveguard=%s makes it an ordinary drive", whose ? whose->getCStringNoCopy() : "", *s ? s : "0");
	OSSafeReleaseNULL(w);
	drive->setProperty(kBecause, say);
	LOG("%s is read-only. %s", drive->getName(), say);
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
	else {
		explain(drive);
		if (Watch *w = IONewZero(Watch, 1)) w->notifier = drive->registerInterest(gIOGeneralInterest, changed, w);
	}
	if (IORegistryIterator *it = IORegistryIterator::iterateOver(drive, gIOServicePlane, kIORegistryIterateRecursively)) {
		if (OSOrderedSet *all = it->iterateAll()) {  // begins again when the tree changes under it
			for (unsigned i = 0; OSObject *o = all->getObject(i); i++) if (IOMedia *m = OSDynamicCast(IOMedia, o)) lockOne(m);
			all->release();
		}
		it->release();
	}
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

// CDs, whose driver says so itself, and disk images, which are files on a drive that was looked at. Nobody's RAID
static bool neverMember(IOMedia *m)
{
	if (m->isEjectable() && !m->isWritable()) return true;
	bool file = false;
	OSObject *o = m->copyProperty(kIOPropertyProtocolCharacteristicsKey, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents);
	if (OSDictionary *d = OSDynamicCast(OSDictionary, o))
		if (OSString *s = OSDynamicCast(OSString, d->getObject(kIOPropertyPhysicalInterconnectLocationKey)))
			file = s->isEqualTo(kIOPropertyInterconnectFileKey) || s->isEqualTo(kIOPropertyInterconnectRAMKey);
	OSSafeReleaseNULL(o);
	return file;
}

class AnathemaDriveGuard : public IOService {
	OSDeclareDefaultStructors(AnathemaDriveGuard)
	IOBufferMemoryDescriptor *buf = nullptr;
	IOMedia *media = nullptr;
	uint64_t have = ~0ull, block = 512;         // what buf holds
	uint64_t dead = ~0ull;                      // the place that couldn't be read. Nothing more is asked then: a broken drive takes long for each answer
	enum { BUF = 8192, TRIES = 3 };
	bool readBlocks(uint64_t from)
	{
		uint64_t end;
		clock_interval_to_deadline(2, kSecondScale, &end);
		for (int i = 0; i < TRIES; i++) {
			UInt64 got = 0;
			if (i) IOSleep(50);
			if (media->IOStorage::read(this, from, buf, nullptr, &got) == kIOReturnSuccess && got == buf->getLength()) return true;
			if (mach_absolute_time() > end) break;
		}
		dead = from;
		return false;
	}
	bool get(uint64_t at, uint8_t *to, uint32_t n)
	{
		const uint64_t from = at / block * block;   // the drive reads whole blocks
		uint64_t len = (at + n + block - 1) / block * block - from;
		if (len > BUF) return false;
		if (have != from || buf->getLength() < len) {
			have = ~0ull;
			buf->setLength((vm_size_t)len);
			if (dead != ~0ull || !readBlocks(from)) return false;
			have = from;
		}
		memcpy(to, (uint8_t *)buf->getBytesNoCopy() + (at - from), n);
		return true;
	}
	// whose mark the drive has; kUnread: nobody can say; nullptr: none
	const char *look()
	{
		block = media->getPreferredBlockSize();
		if (block < 512 || block > 4096 || block & (block - 1)) { LOG("%s: blocks of %llu bytes", media->getName(), block); return kUnread; }
		if (!(buf = IOBufferMemoryDescriptor::withCapacity(BUF, kIODirectionIn))) return kUnread;
		bool open = false, failed = false;
		for (int i = 0; i < TRIES && !open; i++) { if (i) IOSleep(50); open = media->open(this, 0, kIOStorageAccessReader); }
		if (!open) return kUnread;
		auto read = [](void *c, uint64_t at, uint8_t *to, uint32_t n) { return ((AnathemaDriveGuard *)c)->get(at, to, n); };
		const uint64_t size = media->getSize();
		const char *whose = raidMark(size, read, this, &failed);
		if (!whose && failed && size > 2 * block && dead == size - block) {
			// some USB sticks and card readers count one block too many: then the drive ends before it
			dead = ~0ull;
			whose = raidMark(size - block, read, this, &failed);
		}
		media->close(this);
		if (!whose && failed) LOG("%s can't be read at byte %llu", media->getName(), dead);
		return whose ? whose : failed ? kUnread : nullptr;
	}
public:
	// All in probe(), never in start(): the kernel calls every probe() on a drive before the first start(), the volumes appear out of
	// the partition map's start(), and nothing says which start() comes first. From start() the mark came too late once in 30 drives.
	IOService *probe(IOService *p, SInt32 *) override
	{
		if (!PE_parse_boot_arg_str("andriveguard", gArgument, sizeof gArgument)) gArgument[0] = 0;
		media = OSDynamicCast(IOMedia, p);
		if (media && !(media->isWhole() && OSDynamicCast(IOBlockStorageDriver, media->getProvider()))) {
			// a partition, or a disk that APFS makes up out of one
			if (OSObject *o = media->copyProperty(kLocked, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents)) { lockOne(media); o->release(); }
			return nullptr;
		}
		if (!strcmp(gArgument, "0") || !media || !media->getSize() || neverMember(media)) return nullptr;
		const char *whose = look();
		if (!whose) media->setProperty(kFine, true);
		else if (whose == kUnread) {
			// it was fine, and is only busy, or just being erased
			if (OSObject *o = media->copyProperty(kFine)) { o->release(); return nullptr; }
		}
		if (whose && gArgument[0]) {
			char serial[128];
			serialOf(media, serial, sizeof serial);
			if (serialListed(gArgument, serial)) { LOG("%s: andriveguard names it: its mark (%s) doesn't count", media->getName(), whose); return nullptr; }
		}
		if (whose) {
			media->setProperty(kWhose, whose);
			media->setProperty(kMount, kOSBooleanFalse);
			LOG("%s: member of a RAID (%s): its volumes aren't mounted by themselves", media->getName(), whose);
			if (!gLock) return nullptr;
			IOLockLock(gLock);
			const bool known = rootKnown;
			// AnathemaDriveGuardRoot goes on with it. Locked now it could be the start drive, which wouldn't start then.
			if (!known && !(early && early->setObject(media))) LOG("%s: no memory: not mounted by itself, but it can be written to", media->getName());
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
		if (!gLock) return true;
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
