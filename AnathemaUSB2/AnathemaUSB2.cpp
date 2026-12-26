// SPDX-License-Identifier: MIT
// Memory below 4 GB for Apple's AppleUSBEHCI on PCs.
//
// 27.3's kernel has no pool of low pages any more (shared/dma_low.h), and Macs hide that behind their IOMMU: AppleUSBEHCI
// gets its lists and descriptors from anywhere and writes the lower halves of their addresses into the controller, which
// then reads and writes foreign memory. Five imports of AppleUSBEHCI (two allocators; prepare, complete and
// createCopyBuffer of its DMA commands) are bound to the functions below, for that kext only: crates/anathema-kc/src/rebind.rs
// and tools/kcbuild.py have the rule, and leave AppleUSBEHCI out of the collection when it doesn't fit.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMapper.h>
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"

// anx_off=usb2: no memory at all, so Apple's driver gives up at its start and leaves the controller alone
static bool off;

// Whoever gets NULL lets that one transfer fail. One line in all for each reason: a machine short of memory gets here with every transfer.
static IOBufferMemoryDescriptor *checked(IOBufferMemoryDescriptor *md, vm_size_t capacity, const char *who)
{
	static uint32_t saidNone, saidHigh;
	if (off) { OSSafeReleaseNULL(md); return NULL; }
	if (!md) {
		if (!__atomic_exchange_n(&saidNone, 1, __ATOMIC_RELAXED))
			IOLog("AnathemaUSB2: %s: no %llu bytes in a row below 4 GB\n", who, (uint64_t)capacity);
		return NULL;
	}
	IOByteCount seg = 0;
	addr64_t pa = md->getPhysicalSegment(0, &seg, kIOMemoryMapperNone);
	if (seg < capacity || !anaDmaIsBelow(ANA_DMA_4G, pa, capacity)) {
		if (!__atomic_exchange_n(&saidHigh, 1, __ATOMIC_RELAXED))
			IOLog("AnathemaUSB2: %s: %llu bytes at 0x%llx, not below 4 GB\n", who, (uint64_t)capacity, pa);
		OSSafeReleaseNULL(md);
	}
	return md;
}

#define KEEP 64
static struct { IOBufferMemoryDescriptor *md; } kept[KEEP];
static IOLock *keptLock;

static bool keep(IOBufferMemoryDescriptor *md)
{
	bool done = false;
	IOLockLock(keptLock);
	for (int i = 0; i < KEEP && !done; i++)
		if (!kept[i].md) kept[i].md = md, done = true;
	IOLockUnlock(keptLock);
	return done;
}

// A camera's raw 720p picture is one transfer of 2.1 MB. Some minutes after the start no such piece is left below 4 GB
// (seen with 4 GB: 4 MB in a row not found, the stream was given up for good), so a few are put aside when Apple's driver
// asks for its first list: early, and only on a PC that has such a controller.
#define BIG (4ULL << 20)
#define BIGS 4
static uint32_t aside;
static void putAside()
{
	if (off || __atomic_exchange_n(&aside, 1, __ATOMIC_RELAXED)) return;
	for (int i = 0; i < BIGS; i++) {
		IOBufferMemoryDescriptor *md = checked(anaDmaBelow(ANA_DMA_4G, BIG), BIG, "put aside");
		if (!md) return;
		if (!keep(md)) md->release();
	}
}

// what the linker binds in place of IOBufferMemoryDescriptor::inTaskWithPhysicalMask
class IOBufferMemoryDescriptorLow {
public:
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t task, IOOptionBits options, mach_vm_size_t capacity,
	    mach_vm_address_t mask) __asm__("_AnathemaUSB2_inTaskWithPhysicalMask");
};
IOBufferMemoryDescriptor *IOBufferMemoryDescriptorLow::inTaskWithPhysicalMask(task_t task, IOOptionBits options,
    mach_vm_size_t capacity, mach_vm_address_t mask)
{
	putAside();
	mach_vm_size_t bytes = capacity < 2 * PAGE_SIZE ? 2 * PAGE_SIZE : capacity;
	IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(task, options | kIOMemoryPhysicallyContiguous,
	    bytes, mask & 0xFFFFFFFFULL & ~(uint64_t)PAGE_MASK);
	if (md) md->setLength(capacity);
	return checked(md, capacity, "mask");
}

// The class is Apple's; only the public initialiser of its superclass is used on a fresh object. It is all that is left
// of it without an IOMMU.
class AppleUSBHostDMABufferMemoryDescriptor : public IOBufferMemoryDescriptor {
public:
	static IOBufferMemoryDescriptor *inTaskWithOptionsLo(task_t task, IOOptionBits options, vm_size_t capacity,
	    vm_offset_t alignment, unsigned int spec, IOMapper *mapper)
	    __asm__("_AnathemaUSB2_buffer_inTaskWithOptions");
	static bool initLow(IOBufferMemoryDescriptor *md, task_t task, IOOptionBits options, vm_size_t bytes, vm_offset_t alignment)
	{
		return static_cast<AppleUSBHostDMABufferMemoryDescriptor *>(md)->initWithPhysicalMask(task, options, bytes, alignment,
		    0xFFFFFFFFULL & ~(uint64_t)PAGE_MASK);
	}
};
IOBufferMemoryDescriptor *AppleUSBHostDMABufferMemoryDescriptor::inTaskWithOptionsLo(task_t task, IOOptionBits options,
    vm_size_t capacity, vm_offset_t alignment, unsigned int spec, IOMapper *mapper)
{
	putAside();
	OSObject *o = OSMetaClass::allocClassWithName("AppleUSBHostDMABufferMemoryDescriptor");
	IOBufferMemoryDescriptor *md = OSDynamicCast(IOBufferMemoryDescriptor, o);
	if (!md) {
		OSSafeReleaseNULL(o);
		return NULL;
	}
	vm_size_t bytes = capacity < 2 * PAGE_SIZE ? 2 * PAGE_SIZE : capacity;
	if (!initLow(md, task, options | kIOMemoryPhysicallyContiguous, bytes, alignment)) {
		md->release();
		return checked(NULL, capacity, "options");
	}
	md->setLength(capacity);
	return checked(md, capacity, "options");
}

// Data. Pages above 4 GB go through a copy; IODMACommand makes it from KMA_LOMEM pages, which are not low either. So a
// command whose memory reaches above 4 GB is told to copy everything (synchronize(kForceDoubleBuffer), public), and the
// buffer for that comes from here: AppleUSBEHCI's own command classes inherit both functions through imports.
// Buffers are kept and used again: a paging transfer must not have to look for contiguous memory.
static IOBufferMemoryDescriptor *takeKept(IODirection direction, uint64_t length)
{
	int best = -1;
	for (int i = 0; i < KEEP; i++) {
		IOBufferMemoryDescriptor *md = kept[i].md;
		// ours is the only reference left: the command that had it has let go
		if (md && md->getRetainCount() == 1 && md->getCapacity() >= length &&
		    (best < 0 || md->getCapacity() < kept[best].md->getCapacity())) best = i;
	}
	if (best < 0) return NULL;
	kept[best].md->retain();
	kept[best].md->setLength(length);
	kept[best].md->setDirection(direction);
	return kept[best].md;
}

extern "C" IOBufferMemoryDescriptor *copyBuffer(IODMACommand *, IODirection direction, UInt64 length)
    __asm__("_AnathemaUSB2_createCopyBuffer");
extern "C" IOBufferMemoryDescriptor *copyBuffer(IODMACommand *, IODirection direction, UInt64 length)
{
	if (off || !length || length > (32ULL << 20)) return NULL;
	IOLockLock(keptLock);
	IOBufferMemoryDescriptor *md = takeKept(direction, length);
	IOLockUnlock(keptLock);
	if (!md) {
		// not under the lock: looking for contiguous memory can wait for pages to be written out, over this controller too
		uint64_t bytes = 2 * PAGE_SIZE;
		while (bytes < length && bytes < (1 << 20)) bytes *= 2;
		if (bytes < length) bytes = (length + 0xFFFF) & ~0xFFFFULL;    // large ones are hard to find: ask for no more than needed
		md = checked(anaDmaBelow(ANA_DMA_4G, bytes), bytes, "copy buffer");
		if (md) {
			md->setLength(length);
			md->setDirection(direction);
			md->retain();
			if (!keep(md)) md->release();
		}
	}
	// a short read hands the whole buffer back: nothing of the last transfer may be in it
	if (md && direction != kIODirectionOut) bzero(md->getBytesNoCopy(), length);
	return md;
}

extern "C" {
IOReturn applePrepare(IODMACommand *, UInt64 offset, UInt64 length, bool flush, bool sync)
    __asm__("__ZN22AppleUSBHostDMACommand7prepareEyybb");
IOReturn appleComplete(IODMACommand *, bool invalidate, bool sync) __asm__("__ZN22AppleUSBHostDMACommand8completeEbb");
IOReturn lowPrepare(IODMACommand *, UInt64 offset, UInt64 length, bool flush, bool sync) __asm__("_AnathemaUSB2_prepare");
IOReturn lowComplete(IODMACommand *, bool invalidate, bool sync) __asm__("_AnathemaUSB2_complete");
}

// commands that are being switched to a full copy: synchronize() calls complete() and prepare() again
static IODMACommand *switching[16];
static bool isSwitching(IODMACommand *c)
{
	for (auto &s : switching)
		if (__atomic_load_n(&s, __ATOMIC_ACQUIRE) == c) return true;
	return false;
}

static bool reachesAbove(const IOMemoryDescriptor *m, uint64_t offset, uint64_t length)
{
	IOMemoryDescriptor *md = const_cast<IOMemoryDescriptor *>(m);
	uint64_t end = length ? offset + length : md->getLength();
	while (offset < end) {
		IOByteCount seg = 0;
		addr64_t pa = md->getPhysicalSegment(offset, &seg, kIOMemoryMapperNone);
		if (!pa || !seg) return false;
		if (seg > end - offset) seg = end - offset;
		if (!anaDmaIsBelow(ANA_DMA_4G, pa, seg)) return true;
		offset += seg;
	}
	return false;
}

// synchronize(kForceDoubleBuffer) answers "success" without a copy when the command's specification has no address limit:
// prepare() then never looks at the pages. The limit is looked at when the memory is set, so both are set again.
class IODMACommandLow : public IODMACommand {
public:
	static bool copies(IODMACommand *c) { return c->getIOMemoryDescriptor() != c->getMemoryDescriptor(); }
	static IOReturn limit(IODMACommand *c, UInt64 offset, UInt64 length, const char **step)
	{
		IODMACommandLow *l = static_cast<IODMACommandLow *>(c);
		SegmentOptions o = {};
		o.fStructSize = sizeof(o);
		o.fNumAddressBits = 32;
		o.fMaxSegmentSize = l->fMaxSegmentSize;
		o.fMaxTransferSize = l->fMaxTransferSize;
		o.fAlignment = l->fAlignMask + 1;
		o.fAlignmentLength = l->fAlignMaskLength + 1;
		o.fAlignmentInternalSegments = l->fAlignMaskInternalSegments + 1;
		IOMemoryDescriptor *md = const_cast<IOMemoryDescriptor *>(c->getMemoryDescriptor());
		md->retain();
		// the public way to a new specification; what it prepares is given up at once
		IOReturn ret = c->IODMACommand::prepareWithSpecification(l->fOutSeg, &o, l->fMappingOptions & ~kIterateOnly, NULL,
		    offset, length, false, false);
		if (ret == kIOReturnSuccess) *step = "limit complete", ret = c->IODMACommand::complete(false, false);
		if (ret == kIOReturnSuccess) *step = "limit clear", ret = c->IODMACommand::clearMemoryDescriptor(false);
		if (ret == kIOReturnSuccess) *step = "limit set", ret = c->IODMACommand::setMemoryDescriptor(md, false);
		md->release();
		return ret;
	}
};

// AppleUSBEHCI gives a stream up for good after one of these: say which step it was, once per start
static IOReturn refusedAt(const char *step, IOReturn ret, uint64_t offset, uint64_t length, uint64_t whole)
{
	static uint32_t said;
	if (ret != kIOReturnSuccess && !__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
		IOLog("AnathemaUSB2: transfer refused at %s: 0x%x, %llu bytes from %llu of %llu\n", step, ret, length, offset, whole);
	return ret;
}

IOReturn lowPrepare(IODMACommand *c, UInt64 offset, UInt64 length, bool flush, bool sync)
{
	const char *step = "copy";
	IOReturn ret = applePrepare(c, offset, length, flush, sync);
	const IOMemoryDescriptor *md = c->getMemoryDescriptor();
	if (ret != kIOReturnSuccess || isSwitching(c) || !md || !reachesAbove(md, offset, length)) return ret;
	for (auto &s : switching) {
		IODMACommand *none = NULL;
		if (!__atomic_compare_exchange_n(&s, &none, c, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
		ret = c->synchronize(IODMACommand::kForceDoubleBuffer);
		if (ret == kIOReturnSuccess && !IODMACommandLow::copies(c)) {
			appleComplete(c, false, false);
			step = "limit prepare";
			ret = IODMACommandLow::limit(c, offset, length, &step);
			if (ret == kIOReturnSuccess) step = "prepare again", ret = applePrepare(c, offset, length, flush, sync);
			if (ret == kIOReturnSuccess && !IODMACommandLow::copies(c)) step = "copy again", ret = c->synchronize(IODMACommand::kForceDoubleBuffer);
			// never let the controller have half an address: it would write into foreign memory
			if (ret == kIOReturnSuccess && !IODMACommandLow::copies(c)) {
				appleComplete(c, false, false);
				step = "no copy made";
				ret = kIOReturnNoResources;
			}
		}
		__atomic_store_n(&s, (IODMACommand *)NULL, __ATOMIC_RELEASE);
		return refusedAt(step, ret, offset, length, md->getLength());
	}
	appleComplete(c, false, false);
	return refusedAt("no free place", kIOReturnNoResources, offset, length, md->getLength());
}

IOReturn lowComplete(IODMACommand *c, bool invalidate, bool sync)
{
	// nothing was transferred yet: the first copy's pages hold whatever was in them
	return appleComplete(c, invalidate, sync && !isSwitching(c));
}

extern "C" kern_return_t usb2_start(kmod_info_t *, void *)
{
	keptLock = IOLockAlloc();
	if (!keptLock) return KERN_RESOURCE_SHORTAGE;
	off = anxOff("usb2");
	aside = 0;
	if (off) return KERN_SUCCESS;
	// so that a full, scattered memory later on does not stop a root disk behind such a controller
	static const uint32_t early[] = { 8192, 8192, 8192, 8192, 65536, 65536, 131072, 131072, 1 << 20, 1 << 20 };
	for (unsigned i = 0; i < sizeof(early) / sizeof(early[0]); i++) kept[i].md = checked(anaDmaBelow(ANA_DMA_4G, early[i]), early[i], "start");
	return KERN_SUCCESS;
}

extern "C" kern_return_t usb2_stop(kmod_info_t *, void *)
{
	return KERN_FAILURE; // AppleUSBEHCI's classes point into this kext
}
