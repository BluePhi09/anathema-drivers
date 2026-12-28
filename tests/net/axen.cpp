// SPDX-License-Identifier: MIT
// AnathemaAXEN (USB) against a chip made up here, with a clock of its own: what the driver does when the adapter does
// not answer, stalls, talks nonsense, loses its power or is pulled. axen.py builds and runs it.
#include "fakekit.h"
#include <deque>
#include <functional>
#include <stdarg.h>
#include <string>
#include <unistd.h>
#include <vector>
enum { kIOReturnNotResponding = 201, kIOReturnUnderrun, kIOReturnAborted, kUSBHostReturnPipeStalled, kIOReturnNotOpen, kIOReturnNotPermitted };
typedef int IOSimpleLock; inline IOSimpleLock *IOSimpleLockAlloc() { return fakeFail() ? NULL : new IOSimpleLock(0); } inline void IOSimpleLockFree(IOSimpleLock *l) { delete l; }
static void bug(const char *f, ...);
inline void IOSimpleLockLock(IOSimpleLock *l) { if ((*l)++) bug("a lock taken twice"); } inline void IOSimpleLockUnlock(IOSimpleLock *l) { (*l)--; }
namespace StandardUSB {
struct DeviceRequest { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; };
struct Descriptor { uint8_t bLength, bDescriptorType; };
struct DeviceDescriptor { uint16_t idVendor, idProduct, bcdDevice; };
struct ConfigurationDescriptor { int x; }; struct InterfaceDescriptor { int x; };
struct EndpointDescriptor { uint8_t bEndpointAddress, bmAttributes; uint16_t wMaxPacketSize; };
static EndpointDescriptor eps[3] = {{0x81, 3, 8}, {0x82, 2, 1024}, {0x03, 2, 1024}};
static const EndpointDescriptor *getNextEndpointDescriptor(const ConfigurationDescriptor *, const InterfaceDescriptor *, const Descriptor *d) { auto *e = d ? (const EndpointDescriptor *)d + 1 : eps; return e < eps + 3 ? e : NULL; }
}
enum { kDeviceRequestDirectionOut = 0, kDeviceRequestDirectionIn = 0x80, kDeviceRequestTypeStandard = 0, kDeviceRequestTypeVendor = 0x40, kDeviceRequestRecipientDevice = 0, kDeviceRequestRecipientEndpoint = 2, kDeviceRequestClearFeature = 1 };
typedef void (*IOUSBHostCompletionAction)(void *, void *, IOReturn, uint32_t);
struct IOUSBHostCompletion { void *owner; IOUSBHostCompletionAction action; void *parameter; };
struct IOUSBHostIOSource : OSObject { enum { kAbortAsynchronous, kAbortSynchronous }; };

static uint64_t now = 1000000000ull; static int bugs, logged, failAt, asked; static bool verbose, detached; static std::string what;
static void bug(const char *f, ...) { bugs++; va_list a; va_start(a, f); printf("FAIL  %s: ", what.c_str()); vprintf(f, a); printf("\n"); va_end(a); }
#define CHECK(x, ...) do { if (!(x)) bug(__VA_ARGS__); } while (0)

// ---- the chip
struct Adapter {
	uint8_t reg[256]; uint16_t phy[32]; bool link = true;
	bool silent = false, gone = false, off = false; int slow = 0, odd = 0; bool haltIn = false, haltOut = false, haltIntr = false, deafOut = false, noClear = false, wedge = false, flood = false;   // haltX: every transfer there fails
	int requests = 0, armed = 0;
	void reset() { memset(reg, 0, sizeof(reg)); memset(phy, 0, sizeof(phy)); reg[2] = 4; const uint8_t mac[6] = {2, 0, 0, 1, 2, 3}; memcpy(reg + 0x10, mac, 6); }
	bool rxOn() { return !off && (reg[0x0b] & 0x80); }
	void get(int req, int val, int idx, uint8_t *p, int n) {
		if (req == 1) for (int i = 0; i < n; i++) p[i] = reg[(val + i) & 255];
		else if (req == 2) { uint16_t v = idx == 1 ? (link ? 0x796d : 0x7949) : idx == 0x11 ? (link ? 0xa400 : 0) : phy[idx & 31]; memcpy(p, &v, 2); }
		else memset(p, 0xff, n);
		if (odd == 1) memset(p, 0xff, n); if (odd == 2) memset(p, 0, n); if (odd == 3) for (int i = 0; i < n; i++) p[i] = rand();
	}
	void put(int req, int val, int idx, uint8_t *p, int n) { if (req == 1) for (int i = 0; i < n; i++) reg[(val + i) & 255] = p[i]; else if (req == 2) memcpy(&phy[idx & 31], p, 2); }
} chip;

// ---- the bus
static void pump();
static void pass(uint64_t ns) { uint64_t end = now + ns; while (now < end) { now += end - now < 100000 ? end - now : 100000; pump(); } }
struct IOUSBHostPipe : IOUSBHostIOSource {
	uint8_t address; bool halted = false, chipHalted = false; struct Io { IOMemoryDescriptor *md; uint32_t len; IOUSBHostCompletion *c; uint64_t due, late; }; std::deque<Io> q;
	IOReturn io(IOMemoryDescriptor *md, uint32_t len, IOUSBHostCompletion *c, uint32_t ms = 0) {
		if (chip.gone) return kIOReturnNoDevice; if (halted) return kUSBHostReturnPipeStalled; if (fakeFail()) return kIOReturnNoMemory;
		chip.armed++; q.push_back({md, len, c, now + 50000, ms ? now + ms * 1000000ull : ~0ull}); return 0; }
	void end(IOReturn r, uint32_t n) { Io i = q.front(); q.pop_front(); i.c->action(i.c->owner, i.c->parameter, r, n); }
	bool stuck = false;		// seen in macOS with QEMU's adapter: after a fault and an abort the pipe takes transfers and never completes one, until it is cleared
	IOReturn abort(IOOptionBits, IOReturn r, IOService * = NULL) { stuck |= chip.wedge && q.size(); for (size_t n = q.size(); n--; ) end(r, 0); return 0; }
	// what IOUSBHostPipe.h promises: aborts what is pending; with a request it asks the chip too, and the kernel's own request waits five seconds
	IOReturn clearStall(bool ask) {
		abort(0, kIOReturnAborted); if (chip.gone) return kIOReturnNoDevice; halted = stuck = false; if (!ask) return 0;
		chip.requests++; if (chip.silent || chip.slow > 5000) { pass(5000000000ull); return kIOReturnTimeout; } pass(chip.slow ? chip.slow * 1000000ull : 100000);
		if (chip.odd == 4 || chip.noClear) return kUSBHostReturnPipeStalled; chipHalted = false; return 0; }
	void fail(IOReturn r) { halted = true; if (r == kUSBHostReturnPipeStalled && !chip.noClear) chipHalted = true; end(r, 0); }
};
static IOUSBHostPipe *pipes[3]; static std::deque<std::vector<uint8_t>> toHost; static std::vector<std::vector<uint8_t>> up, wire; static std::deque<mbuf_t> waiting; static bool serviceAsked;
static uint16_t revision = 0x100;	// 0x300: AX88772D
struct IOUSBHostDevice : IOService { StandardUSB::DeviceDescriptor d{0x0b95, 0x1790, revision}; const StandardUSB::DeviceDescriptor *getDeviceDescriptor() { return &d; } };
struct IOUSBHostInterface : IOService {
	IOUSBHostDevice dev; bool isopen = false; IOUSBHostDevice *getDevice() { return &dev; } bool open(IOService *) { return isopen = true; } void close(IOService *) override { isopen = false; }
	const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() { static StandardUSB::ConfigurationDescriptor c; return &c; } const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() { static StandardUSB::InterfaceDescriptor c; return &c; }
	IOUSBHostPipe *copyPipe(uint8_t a) { if (fakeFail()) return NULL; for (int i = 0; i < 3; i++) if (StandardUSB::eps[i].bEndpointAddress == a) { pipes[i] = new IOUSBHostPipe; pipes[i]->address = a; pipes[i]->retain(); return pipes[i]; } return NULL; }
	IOReturn deviceRequest(StandardUSB::DeviceRequest &r, void *p, uint32_t &n, uint32_t ms) {
		chip.requests++; n = 0; if (!isopen) return kIOReturnNotOpen; if (chip.gone) return kIOReturnNoDevice;
		if (!(r.bmRequestType & 0x60) && r.bRequest == kDeviceRequestClearFeature) return kIOReturnNotPermitted;	// 0xe00002e2: macOS keeps this one to itself, clearStall(true) sends it
		if (chip.silent || chip.slow > (int)ms) { pass(ms * 1000000ull); return kIOReturnTimeout; }
		pass(chip.slow ? chip.slow * 1000000ull : 100000);
		if (chip.odd == 4) return kUSBHostReturnPipeStalled;
		if (r.bmRequestType & 0x80) chip.get(r.bRequest, r.wValue, r.wIndex, (uint8_t *)p, r.wLength); else chip.put(r.bRequest, r.wValue, r.wIndex, (uint8_t *)p, r.wLength);
		n = r.wLength; return 0; }
};
static uint64_t lastIntr;
static void pump() {
	auto *intr = pipes[0], *in = pipes[1], *out = pipes[2]; if (!in || !out) return;
	for (auto *p : pipes) if (p && chip.gone) while (p->q.size()) { p->halted = true; p->end(kIOReturnNoDevice, 0); }
	if (chip.gone) return;
	if (intr && intr->q.size() && !intr->stuck && now - lastIntr > 100000000) { lastIntr = now; if (chip.haltIntr || intr->chipHalted) intr->fail(kUSBHostReturnPipeStalled); else if (!chip.silent) { uint32_t w[2] = {chip.link ? 1u << 16 : 0, 0}; memcpy(intr->q.front().md->va, w, 8); intr->end(0, 8); } }
	if (in->q.size() && !in->stuck) {
		if (chip.haltIn || in->chipHalted) in->fail(kUSBHostReturnPipeStalled);
		else if (chip.flood) { memset(in->q.front().md->va, 0, 64); in->end(0, 0); }
		else if (toHost.size() && !chip.silent) { auto f = toHost.front(); toHost.pop_front(); if (chip.rxOn()) {
			auto *b = (uint8_t *)in->q.front().md->va; uint32_t len = f.size() + 6, off = (len + 7) & ~7u, h = len << 16 | 1 << 11, t = off << 16 | 1; b[0] = b[1] = 0xee; memcpy(b + 2, &f[0], f.size()); memset(b + 2 + f.size(), 0, 4); memcpy(b + off, &h, 4); memcpy(b + off + 4, &t, 4); in->end(0, off + 8); } }
	}
	while (out->q.size()) {
		auto &i = out->q.front();
		if (chip.haltOut || out->chipHalted) out->fail(kUSBHostReturnPipeStalled);
		else if (chip.silent || chip.deafOut) { if (now < i.late) break; out->end(kIOReturnTimeout, 0); }
		else { auto *b = (uint8_t *)i.md->va; uint32_t n; memcpy(&n, b, 4); if (n + 8 > i.len) bug("a frame longer than its transfer"); else if (!chip.off) wire.emplace_back(b + 8, b + 8 + n); out->end(0, i.len); }
	}
}

// ---- the kernel
int fakeFail(void) { return ++asked == failAt; }
void IOSleep(unsigned ms) { pass(ms * 1000000ull); } void IODelay(unsigned us) { pass(us * 1000ull); }
uint64_t mach_absolute_time(void) { return now; } void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void IOLog(const char *f, ...) { logged++; if (!verbose) return; va_list a; va_start(a, f); printf("      [%8.3f] ", now / 1e9); vprintf(f, a); va_end(a); }
void *IOMalloc(size_t n) { return fakeFail() ? NULL : malloc(n); } void IOFree(void *p, size_t) { free(p); }
int PE_parse_boot_argn(const char *, void *, int) { return 0; } int sysctlbyname(const char *, void *, size_t *, void *, size_t) { return ENOENT; }
struct fake_mbuf { std::vector<uint8_t> d; };
size_t mbuf_pkthdr_len(mbuf_t m) { return m->d.size(); }
int mbuf_copydata(mbuf_t m, size_t o, size_t n, void *out) { if (o + n > m->d.size()) return 1; memcpy(out, &m->d[o], n); return 0; }
int mbuf_copyback(mbuf_t m, size_t o, size_t n, const void *in, int) { if (o + n > m->d.size()) m->d.resize(o + n); memcpy(&m->d[o], in, n); return 0; }
uint32_t fakeDemand(mbuf_t) { return 0; } void fakeResult(mbuf_t, uint32_t) {}
static OSBoolean yes, no; OSBoolean *const kOSBooleanTrue = &yes, *const kOSBooleanFalse = &no; void *kernel_task;
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::make(uint64_t n, uint64_t) { if (fakeFail()) return NULL; auto *m = new IOBufferMemoryDescriptor; m->va = calloc(1, n); m->len = n; return m; }
void IOBufferMemoryDescriptor::free() { ::free(va); delete this; }
static IOTimerEventSource *timer; IOReturn IOTimerEventSource::setTimeoutMS(UInt32 ms) { due = now + ms * 1000000ull; if (timer != this) { retain(); timer = this; } return 0; } IOReturn IOTimerEventSource::setTimeoutUS(UInt32) { return 1; }
void macosRegistersInterrupt(IOService *) {} void IOFilterInterruptEventSource::enable() {}
static IOEthernetController *dut; static IOEthernetInterface *netif;
bool IOEthernetController::attachInterface(IONetworkInterface **i, bool) { if (fakeFail()) return false; netif = new IOEthernetInterface; netif->retain(); *i = netif; if (!configureInterface(netif)) return false; return true; }
mbuf_t IOEthernetController::allocatePacket(UInt32 n) { if (fakeFail()) return NULL; auto *m = new fake_mbuf; m->d.resize(n); return m; }
void IOEthernetController::freePacket(mbuf_t m, IOOptionBits) { delete m; }
UInt32 IONetworkInterface::inputPacket(mbuf_t m, UInt32, IOOptionBits, void *) { if (refs < 2) bug("a frame handed to an interface that is gone"); up.push_back(m->d); delete m; return 1; }
UInt32 IOOutputQueue::flush() { UInt32 n = waiting.size(); for (auto *m : waiting) delete m; waiting.clear(); return n; }
bool IOOutputQueue::service(IOOptionBits) { stalled = false; serviceAsked = true; return true; } UInt32 IOBasicOutputQueue::getSize() const { return waiting.size(); }

// ---- the tests
static uint64_t longest; static IOUSBHostInterface *usb;
template <class F> static uint64_t took(F f) { uint64_t t = now; f(); t = (now - t) / 1000000; if (t > longest) longest = t; return t; }
static void drain() { while (dut->fq && dut->fq->running && !dut->fq->stalled && waiting.size()) { auto *m = waiting.front(); UInt32 r = dut->outputPacket(m, NULL); if (r == kIOReturnOutputStall) { dut->fq->stalled = true; break; } waiting.pop_front(); } serviceAsked = false; }
static void go(uint64_t ms) { uint64_t end = now + ms * 1000000; while (now < end) { pass(100000); if (serviceAsked) drain(); if (timer && timer->due && now >= timer->due && timer->added) { timer->due = 0; took([] { timer->act(timer->owner, timer); }); } } }
static std::vector<uint8_t> frame(int n) { static int k; std::vector<uint8_t> f(n); for (auto &b : f) b = rand(); f[0] = 2; f[12] = 8; f[13] = 6; f[20] = k++; return f; }
static void send(int n) { auto *m = new fake_mbuf; m->d = frame(n); waiting.push_back(m); drain(); }
static bool moves() { auto a = frame(300); up.clear(); wire.clear(); toHost.clear(); toHost.push_back(a); send(1008); go(5); return up.size() == 1 && up[0] == a && wire.size() == 1 && wire[0].size() == 1008; }
static int works(int within) { for (int s = 0; s <= within; s++) { if (moves()) return s; go(1000); } return -1; }
static void leave() {   // as IOKit does: first the interface's users, then stop()
	if (!dut) return; dut->willTerminate(usb, 0); bool d = false; dut->didTerminate(usb, 0, &d); took([] { dut->stop(usb); });
	CHECK(!timer || !timer->added || !timer->due, "the timer is still set after stop"); int r = chip.requests; for (auto *p : pipes) if (p) CHECK(p->q.empty(), "transfers left after stop"); pass(3000000000ull); CHECK(r == chip.requests, "requests after stop"); }
static void clean() { if (timer) timer->release(); timer = NULL; if (dut) dut->release(); dut = NULL; if (netif) netif->release(); netif = NULL; for (auto *&p : pipes) { if (p) p->release(); p = NULL; } for (auto *m : waiting) delete m; waiting.clear(); toHost.clear(); up.clear(); wire.clear(); }
static bool begin(const char *name, bool enable = true) {
	clean(); what = name; chip = Adapter(); chip.reset(); failAt = 0; logged = 0; longest = 0; if (verbose) printf("-- %s\n", name);
	usb = new IOUSBHostInterface; dut = fakeDriver(); dut->init(); if (!dut->start(usb)) return false; if (!enable) return true;
	took([] { CHECK(dut->enable(netif) == 0, "enable fails"); }); int s = works(4); CHECK(s >= 0, "no frame moves in the first place"); logged = 0; longest = 0; return s >= 0; }
static void after(int within, unsigned limit, int lines) { int s = works(within); CHECK(s >= 0, "no frame moves any more, %d s after the trouble", within); CHECK(longest <= limit, "one call took %lu ms", (unsigned long)longest); CHECK(logged <= lines, "%d log lines", logged); if (verbose) printf("   back after %d s, longest call %lu ms, %d lines\n", s, (unsigned long)longest, logged); leave(); }

int main(int c, char **v) {
	verbose = c > 1; const unsigned kLimit = 3100;
	begin("plain"); after(0, 200, 1);
	chip = Adapter();
	{ clean(); what = "no answer at start"; chip.reset(); chip.silent = true; usb = new IOUSBHostInterface; dut = fakeDriver(); dut->init(); logged = 0; bool r = true; uint64_t t = took([&] { r = dut->start(usb); }); CHECK(!r, "starts without an address"); CHECK(t <= 2500, "start took %lu ms", (unsigned long)t); CHECK(logged <= 6, "%d log lines", logged); }
	if (begin("no answer when enabled", false)) { chip.silent = true; took([] { dut->enable(netif); }); go(20000); chip.silent = false; after(70, kLimit, 10); }
	if (begin("no answer for a while")) { chip.silent = true; for (int i = 0; i < 30; i++) { send(100); go(1000); if (i == 9) took([] { dut->setPromiscuousMode(true); }); } chip.silent = false; after(70, kLimit, 10); }
	if (begin("slow answers")) { chip.slow = 300; go(20000); chip.slow = 0; after(70, kLimit, 10); }
	if (begin("slow answers when enabled", false)) { chip.slow = 300; took([] { dut->enable(netif); }); go(10000); chip.slow = 0; after(70, kLimit, 10); }
	for (int e = 0; e < 3; e++) for (int s : {1, 10000}) { static char n[64]; snprintf(n, sizeof(n), "endpoint %s stalls for %d ms", e == 0 ? "in" : e == 1 ? "out" : "interrupt", s); if (!begin(n)) continue; bool &h = e == 0 ? chip.haltIn : e == 1 ? chip.haltOut : chip.haltIntr; h = true; send(100); go(s < 200 && e == 2 ? 200 : s); h = false; after(s == 1 ? 1 : 6, kLimit, 10); }
	for (int s : {1, 3000, 20000}) { what = "everything stalls for " + std::to_string(s) + " ms"; if (!begin(what.c_str())) continue; chip.odd = 4; chip.haltIn = chip.haltOut = chip.haltIntr = true; send(100); go(s); chip.odd = 0; chip.haltIn = chip.haltOut = chip.haltIntr = false; after(s < 10000 ? 10 : 20, kLimit, 10); }
	// QEMU's adapter answers the clear-halt request itself with a stall, for good, though its endpoints work again
	for (int e = 0; e < 3; e++) { static const char *k[] = {"in", "out", "in and out"}; what = std::string("clear-halt refused by the chip, endpoint ") + k[e]; if (!begin(what.c_str())) continue;
		chip.noClear = true; if (e != 1) chip.haltIn = true; if (e) chip.haltOut = true; send(100); go(6000); chip.haltIn = chip.haltOut = false; after(10, kLimit, 10); chip.noClear = false; }
	if (begin("silent, then the aborted pipes stay stuck")) { chip.silent = chip.wedge = true; go(20000); chip.silent = false; after(20, kLimit, 10); chip.wedge = false; }
	for (int sec : {40, 90}) { what = "silent for " + std::to_string(sec) + " s, back soon after"; if (!begin(what.c_str())) continue; chip.silent = true; go(sec * 1000); chip.silent = false; after(12, kLimit, 10); }
	if (begin("silent with a halted endpoint")) { chip.haltIn = true; go(5); chip.haltIn = false; chip.silent = true; for (int i = 0; i < 12; i++) { send(100); go(1000); } chip.silent = false; after(12, kLimit, 10); }
	for (int o = 1; o <= 4; o++) { static const char *k[] = {"", "ones", "zero", "random", "refused"}; what = std::string("odd values: ") + k[o]; if (!begin(what.c_str())) continue; chip.odd = o; go(20000); chip.odd = 0; after(70, kLimit, 15); }
	if (begin("one odd value")) { UInt32 l = dut->link; int n = 0; for (int i = 0; i < 40; i++) { chip.odd = 1 + i % 3; go(3); chip.odd = 0; go(997); n += dut->link != l; } CHECK(!n, "the link went down %d times", n); after(1, kLimit, 4); }
	if (begin("chip lost its settings")) { chip.reset(); after(5, kLimit, 6); }
	if (begin("sending stands still")) { chip.deafOut = true; for (int i = 0; i < 40; i++) send(100); go(8000); chip.deafOut = false; after(6, kLimit, 8); }
	if (begin("empty transfers without end")) { chip.flood = true; int a = chip.armed; go(5000); a = (chip.armed - a) / 5; CHECK(a < 3000, "%d transfers a second", a); chip.flood = false; after(2, kLimit, 4); }
	if (begin("pulled")) { chip.gone = true; go(3000); CHECK(longest <= 600, "one call took %lu ms", (unsigned long)longest); CHECK(logged <= 6, "%d log lines", logged); leave(); }
	if (begin("unloaded while frames come")) { for (int i = 0; i < 2000; i++) toHost.push_back(frame(100)); go(1); leave(); }
	if (begin("sleep")) { dut->setPowerState(0, dut); for (auto *p : pipes) CHECK(p->q.empty(), "transfers left in the sleep"); int r = chip.requests; go(5000); CHECK(r == chip.requests, "%d requests in the sleep", chip.requests - r); chip.reset(); dut->setPowerState(1, dut); after(6, kLimit, 6); }
	if (begin("down and up")) { for (int i = 0; i < 3; i++) { took([] { dut->disable(netif); }); go(100); took([] { dut->enable(netif); }); } after(4, kLimit, 12); }
	if (begin("another address")) { IOEthernetAddress m = {{2, 0xaa, 0xbb, 0xcc, 0xdd, 1}}; for (int i = 0; i < 2; i++) { CHECK(dut->setHardwareAddress(&m) == kIOReturnSuccess, "refused"); CHECK(!memcmp(chip.reg + 0x10, m.bytes, 6), "the chip has another one"); }
		dut->disable(netif); dut->enable(netif); CHECK(!memcmp(chip.reg + 0x10, m.bytes, 6), "lost by down and up"); dut->disable(netif); m.bytes[5] = 9; dut->setHardwareAddress(&m); dut->enable(netif); CHECK(!memcmp(chip.reg + 0x10, m.bytes, 6), "asked while down"); }
	if (begin("frames with a tag")) { CHECK(dut->getFeatures() & kIONetworkFeatureSoftwareVlan, "macOS isn't told"); auto a = frame(1518); a[12] = 0x81; a[13] = 0; up.clear(); wire.clear(); toHost.push_back(a); send(1518); go(5); CHECK(up.size() == 1 && up[0] == a && wire.size() == 1 && wire[0].size() == 1518, "1518 bytes don't pass whole"); }
	for (int r : {0x100, 0x200, 0x300}) { revision = r; IONetworkMedium::offers = 0; what = "speeds of revision " + std::to_string(r >> 8); if (!begin(what.c_str(), false)) continue; dut->enable(netif); go(3000); bool gig = false;	// a choice that offers the other end nothing leaves no link
		for (unsigned i = 0; i < IONetworkMedium::offers; i++) { auto *m = IONetworkMedium::offered[i]; gig |= m->speed == 1000000000; dut->selectMedium(m); dut->link = 0; CHECK((chip.phy[4] & 0x1e0) || (r != 0x300 && chip.phy[9] & 0x200), "%llu Mbit/s offers the other end nothing", (unsigned long long)m->speed / 1000000); }
		CHECK(gig == (r != 0x300), "1000 Mbit/s %s", gig ? "offered" : "missing"); dut->selectMedium(IONetworkMedium::offered[0]); }
	revision = 0x100;
	int n = 0; for (;; n++) { clean(); what = "no memory, request " + std::to_string(n + 1); chip = Adapter(); chip.reset(); usb = new IOUSBHostInterface; dut = fakeDriver(); if (!dut) break; dut->init(); asked = 0; failAt = n + 1; bool ok = dut->start(usb); if (ok) { dut->enable(netif); go(3000); if (asked < failAt) break; failAt = 0; int s = works(6); CHECK(s >= 0, "no frame moves any more"); leave(); } if (n > 300) break; }
	printf("%s  axen: %d memory requests, %d faults\n", bugs ? "FAIL" : "ok", n, bugs); fflush(stdout); _exit(bugs != 0);
}
