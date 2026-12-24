// SPDX-License-Identifier: MIT
// fw_file.h, the kernel's half: reading the files, keeping them, and having the card matched again.
#include "fw_file.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSString.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>

enum { kMaxPins = 64 };
static const uint8_t *volatile gData[kMaxPins];  // set once, after the check, never freed: drivers keep pointers into it
static volatile UInt32 gWanted[kMaxPins];        // asked for and not there
static uint8_t gSaid[kMaxPins];                  // what the waiting thread has logged about a file: 1 + the reason
static volatile UInt32 gWaiting;
static const char *gDriver;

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
	for (unsigned n = 0; n < count; n++) {
		int i = anx_fw_pin_index(names[n]);
		if (i < 0 || i >= kMaxPins) {
			IOLog("Anathema: firmware %s is not in this kext's table\n", names[n]);
			all = false;
		} else if (!gData[i]) {
			gWanted[i] = 1;
			all = false;
		}
	}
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
		__sync_synchronize();
		gData[pin] = buf;
		gWanted[pin] = 0;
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

static void publish(IOService *nub)
{
	OSArray *a = OSArray::withCapacity(4);
	for (int i = 0; a && i < kMaxPins && anx_fw_pins[i].name; i++) {
		OSString *s = gWanted[i] ? OSString::withCString(anx_fw_pins[i].name) : nullptr;
		if (s) {
			a->setObject(s);
			s->release();
		}
	}
	if (a && a->getCount())
		nub->setProperty("AnathemaFirmwareMissing", a);
	else
		nub->removeProperty("AnathemaFirmwareMissing");
	OSSafeReleaseNULL(a);
}

static void waiter(void *arg, wait_result_t)
{
	IOService *nub = (IOService *)arg;
	publish(nub);
	for (uint32_t t = 0; !nub->isInactive();) {
		// before the root volume is there a path lookup in the kernel has nothing to start from
		vnode_t root = vfs_rootvnode();
		bool missing = !root;
		if (root) {
			vnode_put(root);
			for (int i = 0; i < kMaxPins && anx_fw_pins[i].name; i++)
				if (gWanted[i] && !load(i))
					missing = true;
			publish(nub);
		}
		if (!missing) {
			LOG("complete, starting the card");
			OSCompareAndSwap(1, 0, &gWaiting);
			nub->registerService();
			break;
		}
		// the Data volume comes within the first minutes; later only the companion app can bring a file
		uint32_t s = t < 180 ? 2 : 15;
		IOSleep(s * 1000);
		if (t < 180)
			t += s;
	}
	if (nub->isInactive())
		OSCompareAndSwap(1, 0, &gWaiting);
	nub->release();
	thread_terminate(current_thread());
}

bool anxFwAwait(IOService *nub, const char *driver)
{
	bool any = false;
	for (int i = 0; i < kMaxPins && anx_fw_pins[i].name; i++)
		any |= gWanted[i] != 0;
	if (!any || !nub || !OSCompareAndSwap(0, 1, &gWaiting))
		return false;
	gDriver = driver;
	nub->retain();
	thread_t t;
	if (kernel_thread_start(waiter, nub, &t) != KERN_SUCCESS) {
		nub->release();
		OSCompareAndSwap(1, 0, &gWaiting);
		return false;
	}
	thread_deallocate(t);
	return true;
}
