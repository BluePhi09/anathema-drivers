// SPDX-License-Identifier: MIT
// fw_file.h, the kernel's half: reading the files, keeping them, and having the card matched again.
#include "fw_file.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/OSAtomic.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSString.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>

enum { kMaxPins = 192 };         // Bluetooth has over a hundred files

// a set of files, by their places in the table
struct Pins {
	uint64_t w[kMaxPins / 64];
	bool has(int i) const { return w[i / 64] >> (i % 64) & 1; }
	void add(int i) { w[i / 64] |= 1ull << (i % 64); }
	void add(const Pins &o) { for (unsigned k = 0; k < kMaxPins / 64; k++) w[k] |= o.w[k]; }
	bool none() const { for (uint64_t x : w) if (x) return false; return true; }
};

static const uint8_t *volatile gData[kMaxPins];  // set once, after the check, never freed: drivers keep pointers into it
static uint8_t gSaid[kMaxPins];                  // what the waiting thread has logged about a file: 1 + the reason
static const char *gDriver;
static const char kMissing[] = "AnathemaFirmwareMissing";

// What a card's start() found missing, until the same start() calls anxFwAwait(): by thread, because two cards (one on the
// board, one in a slot) start at the same time and each has to wait for its own files only.
struct Need {
	void *volatile by;
	Pins pins;
};
static Need gNeed[8];

static void noteNeed(const Pins &pins)
{
	void *me = current_thread();
	for (auto &n : gNeed)
		if (n.by == me) {
			n.pins.add(pins);
			return;
		}
	for (auto &n : gNeed)
		if (OSCompareAndSwapPtr(nullptr, me, &n.by)) {
			n.pins = pins;
			return;
		}
	IOLog("Anathema: firmware: too many cards ask at once\n");
}

static Pins takeNeed()
{
	void *me = current_thread();
	for (auto &n : gNeed)
		if (n.by == me) {
			Pins pins = n.pins;
			n.pins = Pins();
			__sync_synchronize();
			n.by = nullptr;
			return pins;
		}
	return Pins();
}

#define LOG(fmt, ...) IOLog("%s: firmware: " fmt "\n", gDriver, ##__VA_ARGS__)

bool anx_fw_get(const char *name, const uint8_t **data, size_t *len)
{
	int i = anx_fw_pin_index(name);
	if (i < 0 || i >= kMaxPins || !gData[i])
		return false;
	__sync_synchronize();
	*data = gData[i];
	*len = anx_fw_pins[i].size;
	return true;
}

bool anx_fw_need(const char *const *names, unsigned count)
{
	bool all = true;
	Pins missing = {};
	for (unsigned n = 0; n < count; n++) {
		int i = anx_fw_pin_index(names[n]);
		if (i < 0 || i >= kMaxPins) {
			IOLog("Anathema: firmware %s is not in this kext's table\n", names[n]);
			all = false;
		} else if (!gData[i]) {
			missing.add(i);
			all = false;
		}
	}
	if (!missing.none())
		noteNeed(missing);
	return all;
}

// exactly the bytes of the pin, or an errno. A longer file is not read to its end, only noticed.
static int readFile(int pin, uint8_t *buf)
{
	char path[160];
	uint8_t extra;
	const uint32_t want = anx_fw_pins[pin].size;
	snprintf(path, sizeof path, "%s%s", anx_fw_dir, anx_fw_pins[pin].name);
	vfs_context_t c = vfs_context_create(nullptr);
	if (!c)
		return ENOMEM;
	vnode_t v = nullptr;
	int e = vnode_open(path, FREAD, 0, 0, &v, c);
	if (e) {
		vfs_context_rele(c);
		return e;
	}
	if (vnode_vtype(v) != VREG)
		e = EFTYPE;
	uint32_t got = 0;
	while (!e && got <= want) {
		bool tail = got == want;        // one byte more must not be there
		uint32_t chunk = tail ? 1 : want - got > (1u << 20) ? 1u << 20 : want - got;
		uio_t u = uio_create(1, (off_t)got, UIO_SYSSPACE, UIO_READ);
		if (!u) {
			e = ENOMEM;
			break;
		}
		uio_addiov(u, CAST_USER_ADDR_T(tail ? &extra : buf + got), chunk);
		e = VNOP_READ(v, u, 0, c);
		uint32_t n = chunk - (uint32_t)uio_resid(u);
		uio_free(u);
		if (e)
			break;
		if (tail) {
			if (n)
				e = EFBIG;
			break;
		}
		if (!n)
			e = EFTYPE;             // shorter than it should be
		got += n;
	}
	vnode_close(v, FREAD, c);
	vfs_context_rele(c);
	return e;
}

// true: the file is in memory now
static bool load(int pin)
{
	const anx_fw_pin *p = &anx_fw_pins[pin];
	uint8_t *buf = (uint8_t *)IOMallocAligned(p->size, PAGE_SIZE);
	if (!buf)
		return false;
	int e = readFile(pin, buf);
	int bad = e ? 0 : anx_fw_check(pin, buf, p->size);
	if (!e && !bad) {
		// two cards may wait for the same file: the first copy stays
		if (!OSCompareAndSwapPtr(nullptr, buf, (void *volatile *)&gData[pin])) {
			IOFreeAligned(buf, p->size);
			return true;
		}
		LOG("%s read, SHA-256 as expected", p->name);
		return true;
	}
	IOFreeAligned(buf, p->size);
	uint8_t why = bad || e == EFBIG || e == EFTYPE ? 2 : 1;
	if (gSaid[pin] != why) {
		gSaid[pin] = why;
		if (why == 2)
			LOG("%s%s REFUSED: not the file this driver was made for", anx_fw_dir, p->name);
		else
			LOG("%s%s is not there (%d), waiting for it", anx_fw_dir, p->name, e);
	}
	return false;
}

// the names of those of `pins` that aren't in memory, as the card's property; false: all are there
static bool publish(IOService *nub, const Pins &pins)
{
	OSArray *a = OSArray::withCapacity(4);
	bool missing = false;
	for (int i = 0; i < kMaxPins && anx_fw_pins[i].name; i++) {
		if (!pins.has(i) || gData[i])
			continue;
		missing = true;
		OSString *s = a ? OSString::withCString(anx_fw_pins[i].name) : nullptr;
		if (s) {
			a->setObject(s);
			s->release();
		}
	}
	if (missing && a)
		nub->setProperty(kMissing, a);
	else
		nub->removeProperty(kMissing);
	OSSafeReleaseNULL(a);
	return missing;
}

struct Wait {
	IOService *nub;
	Pins pins;
	OSKextLoadTag kext;     // held: nothing else keeps the driver loaded while only this thread runs in it
	bool own;               // nub is an object of this kext and keeps it loaded: held only while the thread ends. macOS
	                        // does not even ask a driver to stop as long as its kext is held (26C62)
};

static void waiter(void *arg, wait_result_t)
{
	Wait w = *(Wait *)arg;
	IOFree(arg, sizeof w);
	for (uint32_t t = 0; !w.nub->isInactive();) {
		// before the root volume is there a path lookup in the kernel has nothing to start from
		vnode_t root = vfs_rootvnode();
		if (root) {
			vnode_put(root);
			for (int i = 0; i < kMaxPins && anx_fw_pins[i].name; i++)
				if (w.pins.has(i) && !gData[i])
					load(i);
			if (!publish(w.nub, w.pins)) {
				LOG("complete, starting the card");
				w.nub->registerService();
				break;
			}
		}
		// the Data volume comes within the first minutes; later only the companion app can bring a file
		uint32_t s = t < 180 ? 2 : 15;
		IOSleep(s * 1000);
		if (t < 180)
			t += s;
	}
	if (w.own)
		OSKextRetainKextWithLoadTag(w.kext);
	w.nub->release();
	OSKextReleaseKextWithLoadTag(w.kext);
	thread_terminate(current_thread());
}

bool anxFwAwait(IOService *nub, const char *driver, bool own)
{
	Pins pins = takeNeed();
	if (pins.none() || !nub)
		return false;
	gDriver = driver;
	OSObject *before = nub->copyProperty(kMissing);
	if (before) {           // this card started once more while its thread waits: that one goes on
		before->release();
		return true;
	}
	Wait *w = (Wait *)IOMalloc(sizeof *w);
	if (!w)
		return false;
	w->nub = nub;
	w->pins = pins;
	w->kext = OSKextGetCurrentLoadTag();
	w->own = own;
	nub->retain();
	if (!own)
		OSKextRetainKextWithLoadTag(w->kext);
	publish(nub, pins);
	thread_t t;
	if (kernel_thread_start(waiter, w, &t) != KERN_SUCCESS) {
		nub->removeProperty(kMissing);
		nub->release();
		if (!own)
			OSKextReleaseKextWithLoadTag(w->kext);
		IOFree(w, sizeof *w);
		return false;
	}
	thread_deallocate(t);
	return true;
}
