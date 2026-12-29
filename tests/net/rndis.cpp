// SPDX-License-Identifier: MIT
// AnathemaRNDIS (USB) against a phone made up here, with a clock of its own: what the driver does when the phone does
// not answer, stalls, talks nonsense, loses its power or is pulled. rndis.py builds and runs it. The bus is axen.cpp's.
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
struct ConfigurationDescriptor { int x; }; struct InterfaceDescriptor { uint8_t bInterfaceNumber, bInterfaceClass; };
struct EndpointDescriptor { uint8_t bEndpointAddress, bmAttributes; uint16_t wMaxPacketSize; };
static EndpointDescriptor eps[2] = {{0x82, 2, 512}, {0x03, 2, 512}};
static const EndpointDescriptor *getNextEndpointDescriptor(const ConfigurationDescriptor *, const InterfaceDescriptor *, const Descriptor *d) { auto *e = d ? (const EndpointDescriptor *)d + 1 : eps; return e < eps + 2 ? e : NULL; }
}
enum { kDeviceRequestDirectionOut = 0, kDeviceRequestDirectionIn = 0x80, kDeviceRequestTypeStandard = 0, kDeviceRequestTypeClass = 0x20, kDeviceRequestTypeVendor = 0x40, kDeviceRequestRecipientDevice = 0, kDeviceRequestRecipientInterface = 1, kDeviceRequestRecipientEndpoint = 2, kDeviceRequestClearFeature = 1 };
typedef void (*IOUSBHostCompletionAction)(void *, void *, IOReturn, uint32_t);
struct IOUSBHostCompletion { void *owner; IOUSBHostCompletionAction action; void *parameter; };
struct OSIterator : OSObject { std::vector<OSObject *> all; size_t at = 0; OSObject *getNextObject() { return at < all.size() ? all[at++] : NULL; } };
struct IOUSBHostIOSource : OSObject { enum { kAbortAsynchronous, kAbortSynchronous }; };

static uint64_t now = 1000000000ull; static int bugs, logged, failAt, asked; static bool verbose, detached; static std::string what;
static void bug(const char *f, ...) { bugs++; va_list a; va_start(a, f); printf("FAIL  %s: ", what.c_str()); vprintf(f, a); printf("\n"); va_end(a); }
#define CHECK(x, ...) do { if (!(x)) bug(__VA_ARGS__); } while (0)

// ---- the phone: the messages of [MS-RNDIS], strict about what the driver sends
static uint32_t le(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
struct Phone {
	bool link = true, up = false; uint32_t filter = 0; std::deque<std::vector<uint8_t>> answers; uint8_t mac[6] = {2, 0, 0, 1, 2, 3};
	bool silent = false, mute = false, gone = false; int slow = 0, odd = 0, late = 0, alive = 0; bool haltIn = false, haltOut = false, deafOut = false, noClear = false, wedge = false, flood = false, noFilter = false;   // haltX: every transfer there fails
	int requests = 0, armed = 0, kept = 0;
	void reset() { up = false; filter = 0; answers.clear(); }
	bool rxOn() { return up && filter; }
	void say(std::vector<uint32_t> w) { w[1] = w.size() * 4; std::vector<uint8_t> b(w.size() * 4); memcpy(&b[0], &w[0], b.size());
		if (odd >= 1 && odd <= 3) for (size_t i = 0; i < b.size(); i++) b[i] = odd == 1 ? 0xff : odd == 2 ? 0 : rand();
		if (odd == 5) for (size_t i = 12; i < b.size(); i++) b[i] = rand();		// a proper answer to the question with nonsense inside
		answers.push_back(b); }
	bool put(const uint8_t *p, unsigned n) {
		if (n < 12 || le(p, 4) != n) { bug("a message of %u bytes says it has %u", n, n >= 8 ? le(p, 4) : 0); return false; }
		uint32_t t = le(p, 0), id = le(p, 8); if (mute) return true;
		if (alive) { alive--; say({8, 0, 0x1234, 0}); answers.back().resize(12); }
		if (t == 2) { if (n != 24) bug("INITIALIZE of %u bytes", n); up = true; filter = 0; say({0x80000002, 0, id, 0, 1, 0, 1, 0, 1, 1580, 0, 0, 0}); return true; }
		if (t == 0x80000008) { if (id != 0x1234) bug("keepalive answered with id %x", id); kept++; return true; }
		if (t == 8) { say({0x80000008, 0, id, 0}); return true; }
		if (t != 4 && t != 5) { bug("message %x", t); return false; }
		if (!up) { say({t | 0x80000000, 0, id, 0xc0000001, 0, 0}); return true; }
		uint32_t oid = le(p, 12), len = le(p, 16), off = le(p, 20);
		if (t == 5) { if (oid != 0x1010e || len != 4 || off + 8 + len > n) bug("SET %x %u %u", oid, len, off); filter = le(p, off + 8); say({0x80000005, 0, id, 0}); return true; }
		uint32_t m[2] = {0, 0}; memcpy(m, mac, 6);
		if (oid == 0x1010101 || oid == 0x1010102) { say({0x80000004, 0, id, 0, 6, 16, m[0], m[1]}); return true; }
		if (oid == 0x10114) { say({0x80000004, 0, id, 0, 4, 16, link ? 0u : 1u}); return true; }
		if (oid == 0x1010e && !noFilter) { say({0x80000004, 0, id, 0, 4, 16, filter}); return true; }
		say({0x80000004, 0, id, 0xc00000bb, 0, 0}); return true; }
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
static IOUSBHostPipe *pipes[2]; static std::deque<std::vector<uint8_t>> toHost; static std::vector<std::vector<uint8_t>> up, wire; static std::deque<mbuf_t> waiting; static bool serviceAsked;
struct IOUSBHostDevice : IOService { std::vector<OSObject *> kids; OSIterator *getChildIterator(const void *) { if (fakeFail()) return NULL; auto *i = new OSIterator; i->all = kids; return i; } };
struct IOUSBHostInterface : IOService {
	IOUSBHostDevice *dev; StandardUSB::InterfaceDescriptor d; bool isopen = false; IOUSBHostDevice *getDevice() { return dev; } bool open(IOService *) { return isopen = true; } void close(IOService *) override { isopen = false; }
	const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() { static StandardUSB::ConfigurationDescriptor c; return &c; } const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() { return &d; } IOReturn selectAlternateSetting(int) { return 1; }
	IOUSBHostPipe *copyPipe(uint8_t a) { if (d.bInterfaceClass != 10) bug("a pipe of the wrong interface"); if (fakeFail()) return NULL; for (int i = 0; i < 2; i++) if (StandardUSB::eps[i].bEndpointAddress == a) { pipes[i] = new IOUSBHostPipe; pipes[i]->address = a; pipes[i]->retain(); return pipes[i]; } return NULL; }
	IOReturn deviceRequest(StandardUSB::DeviceRequest &r, void *p, uint32_t &n, uint32_t ms) {
		chip.requests++; n = 0; if (!isopen) return kIOReturnNotOpen; if (chip.gone) return kIOReturnNoDevice;
		if (chip.silent || chip.slow > (int)ms) { pass(ms * 1000000ull); return kIOReturnTimeout; }
		pass(chip.slow ? chip.slow * 1000000ull : 100000);
		if (chip.odd == 4) return kUSBHostReturnPipeStalled;
		if (r.wIndex != 0 || r.wValue || (r.bmRequestType & 0x7f) != 0x21) bug("request %02x to %u", r.bmRequestType, r.wIndex);
		if (!(r.bmRequestType & 0x80)) { if (r.bRequest) bug("request %u", r.bRequest); n = r.wLength; return chip.put((uint8_t *)p, r.wLength) ? 0 : kUSBHostReturnPipeStalled; }
		if (r.bRequest != 1) bug("request %u", r.bRequest);
		static int waited; if (chip.answers.empty() || waited < chip.late) { waited++; if (waited & 1) return kUSBHostReturnPipeStalled; *(uint8_t *)p = 0; n = 1; return kIOReturnUnderrun; }	// "nothing yet", said in both usual ways
		waited = 0; auto a = chip.answers.front(); chip.answers.pop_front(); n = a.size() < r.wLength ? a.size() : r.wLength; memcpy(p, &a[0], n); return 0; }
};
static IOUSBHostDevice *phone; static IOUSBHostInterface *dataIf;
static void pump() {
	auto *in = pipes[0], *out = pipes[1]; if (!in || !out) return;
	for (auto *p : pipes) if (p && chip.gone) while (p->q.size()) { p->halted = true; p->end(kIOReturnNoDevice, 0); }
	if (chip.gone) return;
	if (in->q.size() && !in->stuck) {
		if (chip.haltIn || in->chipHalted) in->fail(kUSBHostReturnPipeStalled);
		else if (chip.flood) { memset(in->q.front().md->va, 0, 64); in->end(0, 0); }
		else if (toHost.size() && !chip.silent) { auto f = toHost.front(); toHost.pop_front(); if (chip.rxOn()) {
			auto *b = (uint8_t *)in->q.front().md->va; uint32_t len = f.size(), h[11] = {1, 44 + len, 36, len}; memcpy(b, h, 44); memcpy(b + 44, &f[0], len); uint32_t n = 44 + len;
			if (chip.odd >= 1 && chip.odd <= 3) for (int i = 0; i < 44; i++) b[i] = chip.odd == 1 ? 0xff : chip.odd == 2 ? 0 : rand();
			if (toHost.size() && n < 8192) { f = toHost.front(); toHost.pop_front(); len = f.size(); uint32_t g[11] = {1, 44 + len, 36, len}; memcpy(b + n, g, 44); memcpy(b + n + 44, &f[0], len); n += 44 + len; }	// two messages in one transfer
			in->end(0, n); } }
	}
	while (out->q.size()) {
		auto &i = out->q.front();
		if (chip.haltOut || out->chipHalted) out->fail(kUSBHostReturnPipeStalled);
		else if (chip.silent || chip.deafOut) { if (now < i.late) break; out->end(kIOReturnTimeout, 0); }
		else { auto *b = (uint8_t *)i.md->va; if (i.len % 512 == 0) bug("a transfer of %u bytes has no end", i.len); if (le(b, 0) != 1 || le(b, 4) != i.len || le(b, 8) + 8 + le(b, 12) > i.len) bug("a frame longer than its transfer"); else if (chip.rxOn()) wire.emplace_back(b + 8 + le(b, 8), b + 8 + le(b, 8) + le(b, 12)); out->end(0, i.len); }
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
static void newUsb() { phone = new IOUSBHostDevice; usb = new IOUSBHostInterface; dataIf = new IOUSBHostInterface; usb->dev = dataIf->dev = phone; usb->d = {0, 0xe0}; dataIf->d = {1, 10}; phone->kids = {usb, dataIf}; }
static bool begin(const char *name, bool enable = true) {
	clean(); what = name; chip = Phone(); chip.reset(); failAt = 0; logged = 0; longest = 0; if (verbose) printf("-- %s\n", name);
	newUsb(); dut = fakeDriver(); dut->init(); if (!dut->start(usb)) return false; if (!enable) return true;
	took([] { CHECK(dut->enable(netif) == 0, "enable fails"); }); int s = works(4); CHECK(s >= 0, "no frame moves in the first place"); logged = 0; longest = 0; return s >= 0; }
static void after(int within, unsigned limit, int lines) { int s = works(within); CHECK(s >= 0, "no frame moves any more, %d s after the trouble", within); CHECK(longest <= limit, "one call took %lu ms", (unsigned long)longest); CHECK(logged <= lines, "%d log lines", logged); if (verbose) printf("   back after %d s, longest call %lu ms, %d lines\n", s, (unsigned long)longest, logged); leave(); }

int main(int c, char **v) {
	setvbuf(stdout, NULL, _IOLBF, 0); verbose = c > 1; const unsigned kLimit = 3100;
	begin("plain"); after(0, 200, 1);
	{ clean(); what = "no answer at start"; chip = Phone(); chip.silent = true; newUsb(); dut = fakeDriver(); dut->init(); logged = 0; bool r = true; uint64_t t = took([&] { r = dut->start(usb); }); CHECK(!r, "starts without an address"); CHECK(t <= 2500, "start took %lu ms", (unsigned long)t); CHECK(logged <= 6, "%d log lines", logged); }
	for (int m = 0; m < 2; m++) { clean(); what = m ? "the address is a group's" : "the address is zero"; chip = Phone(); memset(chip.mac, m ? 0xff : 0, 6); newUsb(); dut = fakeDriver(); dut->init(); CHECK(!dut->start(usb), "starts with it"); }
	if (begin("answers come late")) { chip.late = 6; go(5000); after(1, kLimit, 2); }
	if (begin("asked whether we live")) { chip.alive = 20; go(15000); CHECK(chip.kept >= 10, "%d answers", chip.kept); after(1, kLimit, 2); }
	if (begin("the filter cannot be read", false)) { chip.noFilter = true; took([] { dut->enable(netif); }); go(5000); after(1, kLimit, 4); }
	if (begin("link down and up")) { chip.link = false; go(3000); CHECK(!(dut->link & kIONetworkLinkActive), "macOS isn't told"); chip.link = true; after(3, kLimit, 4); }
	if (begin("no answer when enabled", false)) { chip.silent = true; took([] { dut->enable(netif); }); go(20000); chip.silent = false; after(12, kLimit, 10); }
	if (begin("no answer for a while")) { chip.silent = true; for (int i = 0; i < 30; i++) { send(100); go(1000); if (i == 9) took([] { dut->setPromiscuousMode(true); }); } chip.silent = false; after(12, kLimit, 10); }
	if (begin("takes messages, never answers")) { chip.mute = true; for (int i = 0; i < 30; i++) { send(100); go(1000); if (i == 9) took([] { dut->setPromiscuousMode(true); }); } chip.mute = false; after(12, kLimit, 10); }
	if (begin("slow answers")) { chip.slow = 300; go(20000); chip.slow = 0; after(12, kLimit, 10); }
	if (begin("slow answers when enabled", false)) { chip.slow = 300; took([] { dut->enable(netif); }); go(10000); chip.slow = 0; after(12, kLimit, 10); }
	for (int e = 0; e < 2; e++) for (int s : {1, 10000}) { static char n[64]; snprintf(n, sizeof(n), "endpoint %s stalls for %d ms", e ? "out" : "in", s); if (!begin(n)) continue; bool &h = e ? chip.haltOut : chip.haltIn; h = true; send(100); go(s); h = false; after(s == 1 ? 1 : 8, kLimit, 10); }
	for (int s : {1, 3000, 20000}) { what = "everything stalls for " + std::to_string(s) + " ms"; if (!begin(what.c_str())) continue; chip.odd = 4; chip.haltIn = chip.haltOut = true; send(100); go(s); chip.odd = 0; chip.haltIn = chip.haltOut = false; after(12, kLimit, 10); }
	for (int e = 0; e < 3; e++) { static const char *k[] = {"in", "out", "in and out"}; what = std::string("clear-halt refused by the phone, endpoint ") + k[e]; if (!begin(what.c_str())) continue;
		chip.noClear = true; if (e != 1) chip.haltIn = true; if (e) chip.haltOut = true; send(100); go(6000); chip.haltIn = chip.haltOut = false; after(10, kLimit, 10); chip.noClear = false; }
	if (begin("silent, then the aborted pipes stay stuck")) { chip.silent = chip.wedge = true; go(20000); chip.silent = false; after(12, kLimit, 10); chip.wedge = false; }
	if (begin("silent for 90 s, back soon after")) { chip.silent = true; go(90000); chip.silent = false; after(12, kLimit, 10); }
	if (begin("silent with a halted endpoint")) { chip.haltIn = true; go(5); chip.haltIn = false; chip.silent = true; for (int i = 0; i < 12; i++) { send(100); go(1000); } chip.silent = false; after(12, kLimit, 10); }
	for (int o = 1; o <= 5; o++) { static const char *k[] = {"", "ones", "zero", "random", "refused", "random inside"}; what = std::string("odd values: ") + k[o]; if (!begin(what.c_str())) continue; chip.odd = o; for (int i = 0; i < 20; i++) { toHost.push_back(frame(200)); go(1000); } chip.odd = 0; after(20, kLimit, 15); }
	if (begin("one odd value")) { UInt32 l = dut->link; int n = 0; for (int i = 0; i < 40; i++) { chip.odd = 1 + i % 5; go(3); chip.odd = 0; go(997); n += dut->link != l; } CHECK(!n, "the link went down %d times", n); after(1, kLimit, 4); }
	if (begin("phone lost its settings")) { chip.reset(); after(5, kLimit, 6); }
	if (begin("sending stands still")) { chip.deafOut = true; for (int i = 0; i < 40; i++) send(100); go(8000); chip.deafOut = false; after(8, kLimit, 8); }
	if (begin("empty transfers without end")) { chip.flood = true; int a = chip.armed; go(5000); a = (chip.armed - a) / 5; CHECK(a < 3000, "%d transfers a second", a); chip.flood = false; after(2, kLimit, 4); }
	if (begin("pulled")) { chip.gone = true; go(3000); CHECK(longest <= 600, "one call took %lu ms", (unsigned long)longest); CHECK(logged <= 6, "%d log lines", logged); leave(); }
	if (begin("unloaded while frames come")) { for (int i = 0; i < 2000; i++) toHost.push_back(frame(100)); go(1); leave(); }
	if (begin("sleep")) { dut->setPowerState(0, dut); for (auto *p : pipes) CHECK(p->q.empty(), "transfers left in the sleep"); int r = chip.requests; go(5000); CHECK(r == chip.requests, "%d requests in the sleep", chip.requests - r); chip.reset(); dut->setPowerState(1, dut); after(6, kLimit, 6); }
	if (begin("pulled in the sleep")) { dut->setPowerState(0, dut); chip.gone = true; dut->setPowerState(1, dut); go(3000); CHECK(longest <= 600, "one call took %lu ms", (unsigned long)longest); leave(); }
	if (begin("down and up")) { for (int i = 0; i < 3; i++) { took([] { dut->disable(netif); }); go(100); CHECK(!chip.filter, "the phone still sends"); took([] { dut->enable(netif); }); } after(4, kLimit, 12); }
	if (begin("every length")) { for (int n = 14; n <= 1514; n++) { auto a = frame(n < 21 ? 21 : n); wire.clear(); send(n < 21 ? 21 : n); go(1); CHECK(wire.size() == 1 && (int)wire[0].size() == (n < 21 ? 21 : n), "%d bytes", n); } leave(); }
	int n = 0; for (;; n++) { clean(); what = "no memory, request " + std::to_string(n + 1); chip = Phone(); newUsb(); dut = fakeDriver(); if (!dut) break; dut->init(); asked = 0; failAt = n + 1; bool ok = dut->start(usb); if (ok) { dut->enable(netif); go(3000); if (asked < failAt) break; failAt = 0; int s = works(6); CHECK(s >= 0, "no frame moves any more"); leave(); } if (n > 300) break; }
	printf("%s  rndis: %d memory requests, %d faults\n", bugs ? "FAIL" : "ok", n, bugs); fflush(stdout); _exit(bugs != 0);
}
