// SPDX-License-Identifier: MIT
// host test of AnathemaUSB2.cpp itself: memory below 4 GB that runs out, comes back, or lies too high; many threads. tests/run.sh
#include "fake_iokit.h"
#include "../AnathemaUSB2.cpp"
#include <thread>

static IOBufferMemoryDescriptor *makeCopy(IODMACommand *c, IODirection d, UInt64 n) { return copyBuffer(c, d, n); }
IOReturn applePrepare(IODMACommand *c, UInt64 o, UInt64 n, bool f, bool s) { return c->prepare(o, n, f, s); }
IOReturn appleComplete(IODMACommand *c, bool i, bool s) { return c->complete(i, s); }
IOReturn IODMACommand::synchronize(IOOptionBits o)
{
	assert(o == kForceDoubleBuffer);
	if (doubleBuffer) return 0;
	uint64_t a = off, b = n;
	IOReturn r = lowComplete(this, false, false);
	if (r) return r;
	doubleBuffer = true;
	return lowPrepare(this, a, b, false, true);
}

static int lines(const char *what) { int n = 0; for (auto &l : gLog) n += l.find(what) != std::string::npos; return n; }
static void drop() { for (auto &k : kept) OSSafeReleaseNULL(k.md); }
struct Cmd : IODMACommand {
	Cmd(uint64_t pa, uint64_t len, int addressBits) { bits = addressBits; IOMemoryDescriptor *m = new IOMemoryDescriptor; m->pa = pa; m->len = len; setMemoryDescriptor(m, false); m->release(); }
	~Cmd() { assert(!prepared && !copy); clearMemoryDescriptor(false); }
	// what the controller would get
	bool low() { IOMemoryDescriptor *m = const_cast<IOMemoryDescriptor *>(getIOMemoryDescriptor()); IOByteCount s; uint64_t p = m->getPhysicalSegment(0, &s); return p + s <= (1ULL << 32); }
};
static const uint64_t HIGH = 6ULL << 30;

static void enough()
{
	for (int bits : { 32, 64 }) for (uint64_t pa : { (uint64_t)1 << 30, HIGH }) {
		Cmd c(pa, 70000, bits); assert(lowPrepare(&c, 0, 0, true, true) == 0 && c.prepared == 1 && c.low()); assert((pa == HIGH) == (c.copy != NULL)); assert(lowComplete(&c, true, true) == 0);
	}
	assert(gLog.empty());
}
static void none()
{
	drop(); gNoMemory = 1; gLog.clear();
	for (int i = 0; i < 1000; i++) for (int bits : { 32, 64 }) {
		Cmd c(HIGH, 70000, bits); IOReturn r = lowPrepare(&c, 0, 0, true, true);
		assert(r != 0 && c.prepared == 0 && !c.copy);          // a clean failure: nothing for the controller, nothing to give back
	}
	assert(!IOBufferMemoryDescriptorLow::inTaskWithPhysicalMask(1, 0, 4096, 0xFFFFFFFF) && !AppleUSBHostDMABufferMemoryDescriptor::inTaskWithOptionsLo(1, 0, 4096, 1, 0, NULL));
	Cmd low(1 << 30, 70000, 32); assert(lowPrepare(&low, 0, 0, true, true) == 0 && !low.copy); lowComplete(&low, true, true);       // memory below the line needs no copy
	assert(gLog.size() == 2 && lines("transfer refused at copy") == 1 && lines("no 131072 bytes in a row below 4 GB") == 1);
	for (auto s : switching) assert(!s);
	gNoMemory = 0; Cmd c(HIGH, 70000, 64); assert(lowPrepare(&c, 0, 0, true, true) == 0 && c.low() && c.copy); lowComplete(&c, true, true);
}
static void keptHelps()          // memory that runs out later: what was kept still carries transfers
{
	drop(); assert(usb2_start(NULL, NULL) == KERN_SUCCESS); gNoMemory = 1;
	for (int i = 0; i < 100; i++) { Cmd c(HIGH, 1 << 20, 64); assert(lowPrepare(&c, 0, 0, true, true) == 0 && c.low()); lowComplete(&c, true, true); }
	gNoMemory = 0;
}
static void bigPieces()          // a camera's raw 720p pictures, three on their way at once, when the memory is in small pieces
{
	const uint64_t picture = 2150400;
	drop(); assert(usb2_start(NULL, NULL) == KERN_SUCCESS);
	IOBufferMemoryDescriptor *list = IOBufferMemoryDescriptorLow::inTaskWithPhysicalMask(1, 0, 4096, 0xFFFFFFFF); assert(list); list->release();   // Apple's driver starts
	gLargest = 1 << 20;
	for (int i = 0; i < 50; i++) {
		Cmd a(HIGH, picture, 64), b(HIGH, picture, 64), c(HIGH, picture, 64);
		for (Cmd *x : { &a, &b, &c }) assert(lowPrepare(x, 0, 0, true, true) == 0 && x->low() && x->copy);
		for (Cmd *x : { &a, &b, &c }) assert(lowComplete(x, true, true) == 0);
	}
	drop(); gLargest = picture + 0x10000;      // nothing put aside: no more than needed is asked for
	{ Cmd c(HIGH, picture, 64); assert(lowPrepare(&c, 0, 0, true, true) == 0 && c.low()); lowComplete(&c, true, true); }
	gLargest = ~0ULL;
}
static void high()
{
	drop(); gHighMemory = 1; gLog.clear(); int live = gLive;
	for (int i = 0; i < 100; i++) { Cmd c(HIGH, 9000, 64); assert(lowPrepare(&c, 0, 0, true, true) != 0 && !c.prepared); }
	assert(gLog.size() == 1 && lines("not below 4 GB") == 1 && gLive == live); gHighMemory = 0;
}
static void startWithout() { drop(); gNoMemory = 1; assert(usb2_start(NULL, NULL) == KERN_SUCCESS); gNoMemory = 0; assert(usb2_stop(NULL, NULL) != KERN_SUCCESS); }
static void switchedOff()        // anx_off=usb2: nothing is handed out and nothing kept, whatever the driver asks for; another driver's name changes nothing
{
	drop(); int live = gLive; gBootArg = "msk,usb2"; assert(usb2_start(NULL, NULL) == KERN_SUCCESS && off && gLive == live); gLog.clear();
	assert(!IOBufferMemoryDescriptorLow::inTaskWithPhysicalMask(1, 0, 4096, 0xFFFFFFFF) && !AppleUSBHostDMABufferMemoryDescriptor::inTaskWithOptionsLo(1, 0, 4096, 1, 0, NULL));
	{ Cmd c(HIGH, 70000, 64); assert(lowPrepare(&c, 0, 0, true, true) != 0 && !c.prepared); }
	assert(gLog.empty() && gLive == live);
	for (const char *other : { "", "usb", "usb22,msk" }) { gBootArg = other; assert(usb2_start(NULL, NULL) == KERN_SUCCESS && !off && gLive > live); drop(); }
	gBootArg = "";
}
static void threads()
{
	drop(); std::atomic<int> ok{0}, failed{0}; std::vector<std::thread> t;
	for (int k = 0; k < 8; k++) t.emplace_back([&, k] {
		unsigned r = k * 7919 + 1;
		for (int i = 0; i < 3000; i++) {
			r = r * 1103515245 + 12345; uint64_t n = 1 + (r >> 8) % 60000;
			if (k == 0 && i % 50 == 0) gNoMemory = !gNoMemory;
			Cmd c(HIGH, n, r & 64 ? 64 : 32);
			if (lowPrepare(&c, 0, 0, true, true)) { failed++; assert(!c.prepared); continue; }
			assert(c.low() && c.copy); char *b = (char *)c.copy->getBytesNoCopy();
			memset(b, k + 1, n); for (uint64_t j = 0; j < n; j += 97) assert(b[j] == k + 1);       // nobody else has this buffer
			lowComplete(&c, true, true); ok++;
		}
	});
	for (auto &x : t) x.join();
	gNoMemory = 0; printf("threads: %d transfers, %d refused without memory\n", ok.load(), failed.load()); assert(ok > 1000);
}
int main() { keptLock = IOLockAlloc(); enough(); none(); keptHelps(); bigPieces(); high(); startWithout(); switchedOff(); threads(); drop(); assert(gLive == 0); puts("AnathemaUSB2: all passed"); }
