// AnathemaDriveGuard: volumes on a member drive of a firmware RAID (Intel RST and others, raid_marks.h) aren't mounted by themselves.
// macOS knows nothing of such a RAID. It sees the drives behind it one by one, and each half of a mirror holds whole volumes: macOS
// mounted both, and writes its own files on each at once, so the halves no longer matched (measured, 2026-12-24). This sets
// "autodiskmount" = false on the drive, the property with which macOS's own disk service leaves a disk alone (diskarbitrationd,
// DADisk.c; it looks at all of a volume's parents). Nothing else is touched: the drive is there, and whoever wants a volume of it can
// mount it in Disk Utility or with "diskutil mount".
// The drive that macOS started from is exempt: an old mark can stay on a drive that left its RAID long ago. A drive that can't be
// read is treated as if there were no guard. Boot argument andriveguard=0: off.
// SPDX-License-Identifier: MIT
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <pexpert/pexpert.h>
#include "guard.h"

#define LOG(fmt, ...) IOLog("AnathemaDriveGuard: " fmt "\n", ##__VA_ARGS__)
static const char kMount[] = "autodiskmount", kWhose[] = "AnathemaRAIDMember", kBootMedia[] = "boot-uuid-media";

// takes the guard off every drive that the system's volume lies on
static void spareStartDrive()
{
	OSObject *o = IOService::getResourceService()->copyProperty(kBootMedia);
	if (IORegistryEntry *root = OSDynamicCast(IORegistryEntry, o)) {
		IORegistryIterator *it = IORegistryIterator::iterateOver(root, gIOServicePlane, kIORegistryIterateParents | kIORegistryIterateRecursively);
		while (IORegistryEntry *e = it ? it->getNextObject() : nullptr) {
			OSObject *w = e->copyProperty(kWhose);
			if (OSString *s = OSDynamicCast(OSString, w)) {
				e->removeProperty(kMount);
				e->removeProperty(kWhose);
				LOG("%s: macOS started from this drive: its old mark (%s) doesn't count", e->getName(), s->getCStringNoCopy());
			}
			OSSafeReleaseNULL(w);
		}
		OSSafeReleaseNULL(it);
	}
	OSSafeReleaseNULL(o);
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
			spareStartDrive();                      // if that is known already; else AnathemaDriveGuardRoot does it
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
	bool start(IOService *p) override { if (!IOService::start(p)) return false; spareStartDrive(); return true; }
};
OSDefineMetaClassAndStructors(AnathemaDriveGuardRoot, IOService)
