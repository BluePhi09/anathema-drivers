// AnathemaRAID: a RAID of the PC's firmware (Intel RST) appears as one drive. READ ONLY: this file holds no code that writes.
// macOS knows nothing of such a RAID and sees its drives one by one. For each member drive an AnathemaRAIDMember takes the place of the
// partition map (same match category, higher score), so nothing is read from half an array. When all members are there and say the
// same, an AnathemaRAIDArray on top of them publishes one IOMedia per volume of the array; partition maps, file systems and /dev/diskN come
// from macOS as with any drive. What isn't a whole, healthy array (imsm.h says what that is) is let go after WAIT_MS: the single drives are
// there as without this kext, and AnathemaDriveGuard keeps their volumes from being mounted. Property on the drive: AnathemaRAIDRefused = why.
// Boot argument anraid=0: off.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <kern/thread_call.h>
#include <libkern/OSAtomic.h>
#include <pexpert/pexpert.h>
#include "imsm.h"

#define LOG(fmt, ...) IOLog("AnathemaRAID: " fmt "\n", ##__VA_ARGS__)
static const char kRefused[] = "AnathemaRAIDRefused", kMount[] = "autodiskmount";
enum { WAIT_MS = 8000, SCORE = 50000 };       // the partition maps' scores are 5000 at most

class AnathemaRAIDArray;

class AnathemaRAIDMember : public IOService {
	OSDeclareDefaultStructors(AnathemaRAIDMember)
	AnathemaRAIDArray *joined = nullptr;
	volatile UInt32 held = 0;                   // the drive is open for us
	friend class AnathemaRAIDArray;
	const char *examine();
public:
	IOMedia *media = nullptr;
	uint8_t *meta = nullptr;                    // META_MAX bytes, of which metaSize count
	uint32_t metaSize = 0;
	imsm::Array array;
	void letGo();
	IOService *probe(IOService *p, SInt32 *score) override;
	bool start(IOService *p) override;
	bool didTerminate(IOService *p, IOOptionBits options, bool *defer) override;
	void stop(IOService *p) override { letGo(); IOService::stop(p); }
	void free() override;
};
OSDefineMetaClassAndStructors(AnathemaRAIDMember, IOService)

class AnathemaRAIDArray : public IOStorage {
	OSDeclareDefaultStructors(AnathemaRAIDArray)
	enum State { WAITING, UP, REFUSED };
	State state = WAITING;                      // these five under gLock
	bool published = false;                     // from then on member[] stays as it is until free(): requests may be on their way
	const char *why = nullptr;
	AnathemaRAIDMember *member[imsm::MAX_DISKS] = {}, *odd = nullptr;     // odd: came in addition and doesn't fit
	uint32_t count = 0;
	thread_call_t later = nullptr;
	OSSet *clients = nullptr;
	IOMedia *volume[imsm::MAX_VOLUMES] = {};
	struct Request;
	static void part(void *target, void *parameter, IOReturn status, UInt64 done);
	static void wake(thread_call_param_t self, thread_call_param_t) { ((AnathemaRAIDArray *)self)->decide(); }
	void decide();
	void decideIn(uint32_t ms);
	void refuse(const char *w) { if (state != REFUSED) { state = REFUSED; why = w; } }
	bool publish();
public:
	imsm::Array array;
	uint8_t *meta = nullptr;
	uint32_t metaSize = 0;
	static bool join(AnathemaRAIDMember *m);
	static void leave(AnathemaRAIDMember *m);
	void free() override;
	bool requestTerminate(IOService *, IOOptionBits) override { return true; }     // one member gone is enough
	bool handleOpen(IOService *c, IOOptionBits, void *) override { return !isInactive() && (clients->containsObject(c) || clients->setObject(c)); }
	bool handleIsOpen(const IOService *c) const override { return c ? clients->containsObject(c) : clients->getCount() != 0; }
	void handleClose(IOService *c, IOOptionBits) override;
	void read(IOService *, UInt64, IOMemoryDescriptor *, IOStorageAttributes *, IOStorageCompletion *) override;
	void write(IOService *, UInt64, IOMemoryDescriptor *, IOStorageAttributes *, IOStorageCompletion *c) override { if (c) complete(c, kIOReturnNotWritable); }
	IOReturn synchronize(IOService *, UInt64, UInt64, IOStorageSynchronizeOptions) override { return kIOReturnSuccess; }
	IOReturn unmap(IOService *, IOStorageExtent *, UInt32, IOStorageUnmapOptions) override { return kIOReturnUnsupported; }
};
OSDefineMetaClassAndStructors(AnathemaRAIDArray, IOStorage)

static IOLock *gLock;                         // the list of arrays and who is in them; never held while another object is called
static OSArray *gArrays;
__attribute__((constructor)) static void setUp() { gLock = IOLockAlloc(); gArrays = OSArray::withCapacity(2); }
__attribute__((destructor)) static void tearDown() { OSSafeReleaseNULL(gArrays); if (gLock) IOLockFree(gLock); }

// ---- one drive

const char *AnathemaRAIDMember::examine()     // nullptr: a member of an array we can take; "": no member at all
{
	const uint64_t size = media->getSize();
	IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::withCapacity(imsm::META_MAX, kIODirectionIn);
	if (!b) return "no memory";
	auto get = [&](uint64_t at, uint32_t n) {
		UInt64 got = 0;
		b->setLength(n);
		return media->IOStorage::read(this, at, b, nullptr, &got) == kIOReturnSuccess && got == n;
	};
	const char *r = "";
	if (get(size - 2 * imsm::SECTOR, imsm::SECTOR) && imsm::marked((uint8_t *)b->getBytesNoCopy(), &metaSize)) {
		const uint32_t rest = metaSize ? imsm::restSectors(metaSize) : 0;
		if (!metaSize) r = "metadata of an impossible size";
		else if (!(meta = (uint8_t *)IOMalloc(imsm::META_MAX))) r = "no memory";
		else {
			bzero(meta, imsm::META_MAX);
			memcpy(meta, b->getBytesNoCopy(), imsm::SECTOR);
			if (rest && !get(size - (2 + rest) * (uint64_t)imsm::SECTOR, rest * imsm::SECTOR)) r = "its metadata can't be read";
			else {
				if (rest) memcpy(meta + imsm::SECTOR, b->getBytesNoCopy(), rest * imsm::SECTOR);
				OSObject *o = media->copyProperty(kIOPropertyDeviceCharacteristicsKey, gIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents);
				OSDictionary *d = OSDynamicCast(OSDictionary, o);
				OSString *s = d ? OSDynamicCast(OSString, d->getObject(kIOPropertyProductSerialNumberKey)) : nullptr;
				r = s ? imsm::parse(meta, metaSize, size / imsm::SECTOR, s->getCStringNoCopy(), &array) : "the drive tells no serial number";
				OSSafeReleaseNULL(o);
			}
		}
	}
	b->release();
	return r;
}

IOService *AnathemaRAIDMember::probe(IOService *p, SInt32 *score)
{
	uint32_t on = 1;
	PE_parse_boot_argn("anraid", &on, sizeof on);
	media = OSDynamicCast(IOMedia, p);
	// real drives only, as in AnathemaDriveGuard; the mark's place is known for blocks of 512 bytes
	if (!on || !gLock || !gArrays || !media || !media->isWhole() || media->isEjectable() || !OSDynamicCast(IOBlockStorageDriver, media->getProvider())) return nullptr;
	if (media->getPreferredBlockSize() != imsm::SECTOR || media->getSize() < 1 << 20 || media->getSize() % imsm::SECTOR) return nullptr;
	if (OSObject *o = media->copyProperty(kRefused)) { o->release(); return nullptr; }
	if (!media->open(this, 0, kIOStorageAccessReader)) return nullptr;
	const char *r = examine();
	media->close(this);
	if (r) {
		if (*r) { media->setProperty(kRefused, r); LOG("%s is left as it is: %s", media->getName(), r); }
		return nullptr;
	}
	*score = SCORE;
	return this;
}

bool AnathemaRAIDMember::start(IOService *p)
{
	if (!IOService::start(p)) return false;
	// "Writer" only keeps every other program from writing to half of the array
	if (!media->open(this, 0, media->isWritable() ? kIOStorageAccessReaderWriter : kIOStorageAccessReader)) { LOG("%s is in use", media->getName()); return false; }
	held = 1;
	if (!AnathemaRAIDArray::join(this)) { letGo(); return false; }
	return true;
}

void AnathemaRAIDMember::letGo()
{
	if (OSCompareAndSwap(1, 0, &held)) media->close(this);
	AnathemaRAIDArray::leave(this);
}

bool AnathemaRAIDMember::didTerminate(IOService *p, IOOptionBits options, bool *defer)
{
	// IOKit calls stop() only once the drive is closed. A volume that is still open closes it later (AnathemaRAIDArray::handleClose).
	IOLockLock(gLock);
	AnathemaRAIDArray *a = joined;
	if (a) a->retain();
	IOLockUnlock(gLock);
	if (!a || !a->isOpen()) letGo();
	OSSafeReleaseNULL(a);
	return IOService::didTerminate(p, options, defer);
}

void AnathemaRAIDMember::free()
{
	if (meta) IOFree(meta, imsm::META_MAX);
	IOService::free();
}

// ---- the array

bool AnathemaRAIDArray::join(AnathemaRAIDMember *m)
{
	AnathemaRAIDArray *a = nullptr;
	bool fresh = false;
	IOLockLock(gLock);
	for (unsigned i = 0; i < gArrays->getCount() && !a; i++) {
		AnathemaRAIDArray *x = (AnathemaRAIDArray *)gArrays->getObject(i);
		if (x->array.id == m->array.id && x->state != REFUSED) a = x;
	}
	if (!a) {
		a = OSTypeAlloc(AnathemaRAIDArray);
		if (a && (!a->init() || !(a->clients = OSSet::withCapacity(1)) || !(a->later = thread_call_allocate(wake, a)) || !(a->meta = (uint8_t *)IOMalloc(imsm::META_MAX)) || !gArrays->setObject(a))) OSSafeReleaseNULL(a);
		if (!a) { IOLockUnlock(gLock); return false; }
		a->array = m->array;
		a->metaSize = m->metaSize;
		memcpy(a->meta, m->meta, imsm::META_MAX);
		a->release();                               // the list holds it
		fresh = true;
	}
	bool now = false;
	if (a->state == UP) {
		// a drive with the same number beside a whole array: a copy, or a member that was away. Not this array's business any more
		IOLockUnlock(gLock);
		m->media->setProperty(kRefused, "its array is complete without it");
		LOG("%s is left as it is: its array is complete without it", m->media->getName());
		return false;
	}
	m->retain();
	m->joined = a;
	if (a->member[m->array.self]) {
		if (a->odd) { m->joined = nullptr; m->release(); IOLockUnlock(gLock); return false; }
		a->odd = m;
		a->refuse("two drives say that they are the same member");
	} else {
		a->member[m->array.self] = m;
		a->count++;
		if (a->metaSize != m->metaSize || memcmp(a->meta, m->meta, a->metaSize)) a->refuse("its drives don't say the same (one was away for a while)");
	}
	now = a->state == REFUSED || a->count == a->array.disks;
	a->retain();
	IOLockUnlock(gLock);
	LOG("%s is drive %u of %u of the array %08x", m->media->getName(), m->array.self + 1, m->array.disks, m->array.id);
	if (now) a->decideIn(20); else if (fresh) a->decideIn(WAIT_MS);
	a->release();
	return true;
}

void AnathemaRAIDArray::decideIn(uint32_t ms)
{
	uint64_t t;
	clock_interval_to_deadline(ms, kMillisecondScale, &t);
	retain();                                   // for the call; one that was waiting already is replaced and gives its hold back
	if (thread_call_enter_delayed(later, t)) release();
}

// On a thread of its own: publish the array, or give its drives back to macOS.
void AnathemaRAIDArray::decide()
{
	AnathemaRAIDMember *back[imsm::MAX_DISKS + 1] = {};
	unsigned n = 0;
	IOLockLock(gLock);
	if (state == UP) { IOLockUnlock(gLock); release(); return; }
	if (state == WAITING && count < array.disks) refuse("a drive of the array is missing");
	const bool good = state == WAITING;
	if (good) { state = UP; published = true; }
	IOLockUnlock(gLock);
	if (good && !publish()) {
		terminate(kIOServiceSynchronous);
		IOLockLock(gLock);
		state = REFUSED;
		why = "the array could not be set up";
		IOLockUnlock(gLock);
	} else if (good) { release(); return; }
	IOLockLock(gLock);
	for (AnathemaRAIDMember *m : member) if (m && m->joined) { m->retain(); back[n++] = m; }
	if (odd) { odd->retain(); back[n++] = odd; }
	IOLockUnlock(gLock);
	for (unsigned i = 0; i < n; i++) {
		IOMedia *d = back[i]->media;
		d->retain();
		LOG("%s is left as it is: %s", d->getName(), why);
		d->setProperty(kRefused, why);                // probe() heeds it: the partition map gets the drive now
		back[i]->letGo();
		back[i]->terminate(kIOServiceSynchronous);
		if (!d->isInactive()) d->registerService();
		d->release();
		back[i]->release();
	}
	release();
}

bool AnathemaRAIDArray::publish()
{
	for (unsigned i = 0; i < array.disks; i++) if (!attach(member[i])) return false;
	if (!start(member[0])) return false;
	OSDictionary *d = OSDictionary::withCapacity(3);
	OSString *vendor = OSString::withCString("Intel RST"), *product = OSString::withCString(array.vol[0].level ? "RAID1 (read only)" : "RAID0 (read only)");
	if (d && vendor && product) {
		d->setObject(kIOPropertyVendorNameKey, vendor);
		d->setObject(kIOPropertyProductNameKey, product);
		setProperty(kIOPropertyDeviceCharacteristicsKey, d);
	}
	OSSafeReleaseNULL(vendor); OSSafeReleaseNULL(product); OSSafeReleaseNULL(d);
	for (unsigned v = 0; v < array.volumes; v++) {
		IOMedia *m = OSTypeAlloc(IOMedia);
		if (m && !m->init(0, array.vol[v].bytes, imsm::SECTOR, 0, true, false)) OSSafeReleaseNULL(m);
		if (!m) return false;
		char where[4] = { (char)('0' + v), 0 };
		m->setName(array.vol[v].name[0] ? array.vol[v].name : "RAID");
		m->setLocation(where);
		m->setProperty(kMount, kOSBooleanTrue);         // the members carry "false" from AnathemaDriveGuard, and it is looked for upwards
		if (!m->attach(this)) { m->release(); return false; }
		volume[v] = m;
		LOG("array %08x: %s, RAID%u of %u drives, %llu bytes, read only", array.id, m->getName(), array.vol[v].level, array.vol[v].disks, array.vol[v].bytes);
	}
	registerService();
	for (unsigned v = 0; v < array.volumes; v++) volume[v]->registerService();
	return true;
}

void AnathemaRAIDArray::leave(AnathemaRAIDMember *m)
{
	IOLockLock(gLock);
	AnathemaRAIDArray *a = m->joined;
	bool broken = false;
	if (!a) { IOLockUnlock(gLock); return; }
	m->joined = nullptr;
	a->retain();
	if (a->odd == m) a->odd = nullptr;
	else if (a->published) {                      // a drive was taken out: the array goes, and the others back to macOS
		m->retain();                                // for member[]
		broken = --a->count && a->state == UP;
		if (broken) a->refuse("another drive of its array was taken out");
	}
	else for (AnathemaRAIDMember *&x : a->member) if (x == m) { x = nullptr; a->count--; }
	if (!a->count && !a->odd) for (unsigned i = 0; i < gArrays->getCount(); i++) if (gArrays->getObject(i) == a) { gArrays->removeObject(i); break; }
	IOLockUnlock(gLock);
	if (broken) a->decideIn(20);
	a->release();
	m->release();
}

void AnathemaRAIDArray::handleClose(IOService *c, IOOptionBits)
{
	clients->removeObject(c);
	if (isInactive() && !clients->getCount()) for (unsigned i = 0; i < array.disks; i++) if (member[i] && member[i]->isInactive()) member[i]->letGo();
}

void AnathemaRAIDArray::free()
{
	for (AnathemaRAIDMember *&m : member) OSSafeReleaseNULL(m);
	for (IOMedia *&m : volume) OSSafeReleaseNULL(m);
	if (later) { thread_call_cancel(later); thread_call_free(later); }
	if (meta) IOFree(meta, imsm::META_MAX);
	OSSafeReleaseNULL(clients);
	IOStorage::free();
}

struct AnathemaRAIDArray::Request {
	IOStorageCompletion done;
	volatile SInt32 left, error;
	volatile SInt64 bytes;
};

// wanted: the length of this piece. A piece that is reported as good but came short (0 bytes from a drive that is being taken out, say) would
// leave a hole in the middle, and the sum below would then vouch for the wrong bytes: it is an error.
void AnathemaRAIDArray::part(void *target, void *wanted, IOReturn status, UInt64 done)
{
	Request *r = (Request *)target;
	if (status == kIOReturnSuccess && done != (UInt64)(uintptr_t)wanted) status = kIOReturnUnderrun;
	if (status != kIOReturnSuccess) OSCompareAndSwap(0, (UInt32)status, (volatile UInt32 *)&r->error);
	OSAddAtomic64((SInt64)done, &r->bytes);
	if (OSDecrementAtomic(&r->left) != 1) return;
	const IOReturn e = r->error;
	complete(&r->done, e, e ? 0 : (UInt64)r->bytes);
	IODelete(r, Request, 1);
}

void AnathemaRAIDArray::read(IOService *client, UInt64 at, IOMemoryDescriptor *buffer, IOStorageAttributes *attributes, IOStorageCompletion *completion)
{
	const uint64_t length = buffer->getLength();
	const imsm::Volume *v = nullptr;
	uint8_t disk;
	uint64_t where;
	for (unsigned i = 0; i < array.volumes; i++) if (volume[i] == client) v = &array.vol[i];
	if (!v || at > v->bytes || length > v->bytes - at) { complete(completion, kIOReturnBadArgument); return; }
	if (isInactive()) { complete(completion, kIOReturnNoMedia); return; }
	if (!length) { complete(completion, kIOReturnSuccess); return; }
	if (imsm::place(v, at, &disk, &where) >= length) {      // all on one drive
		member[disk]->media->read(member[disk], where, buffer, attributes, completion);
		return;
	}
	Request *r = IONew(Request, 1);
	if (!r) { complete(completion, kIOReturnNoMemory); return; }
	r->done = *completion;
	r->left = 1;                                // ours, given back at the end, so that it can't finish while pieces are still being sent
	r->error = 0;
	r->bytes = 0;
	IOStorageAttributes plain;
	bzero(&plain, sizeof plain);
	if (attributes) { plain.options = attributes->options; plain.priority = attributes->priority; }     // not bufattr: it belongs to the whole request
	for (uint64_t p = 0; p < length && !r->error; ) {
		uint64_t n = imsm::place(v, at + p, &disk, &where);
		if (n > length - p) n = length - p;
		IOMemoryDescriptor *b = IOSubMemoryDescriptor::withSubRange(buffer, p, n, buffer->getDirection());
		if (!b) { OSCompareAndSwap(0, (UInt32)kIOReturnNoMemory, (volatile UInt32 *)&r->error); break; }
		IOStorageCompletion c = { r, part, (void *)(uintptr_t)n };
		OSIncrementAtomic(&r->left);
		member[disk]->media->read(member[disk], where, b, &plain, &c);
		b->release();                               // the drive's request holds it as long as it needs it
		p += n;
	}
	part(r, nullptr, kIOReturnSuccess, 0);
}
