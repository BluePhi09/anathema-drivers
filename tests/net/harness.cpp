// SPDX-License-Identifier: MIT
// One of our network drivers, its own source file compiled for Linux (fakekit.h), on a chip model in QEMU without a guest
// (-accel qtest). The register window is mapped without rights, so every access traps, is noted, and is made on the model;
// descriptors and buffers lie in memory shared with QEMU; time is QEMU's clock, moved on by us. run.py starts it.
//   usage: harness CHIP QTEST-SOCKET QMP-SOCKET NET-DIR RAM-FILE [--trace FILE] [SCENARIO...]
#include "fakekit.h"
#include <stdarg.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <net/if.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
// linux/virtio_net.h is not C++
struct virtio_net_hdr { uint8_t flags, gso_type; uint16_t hdr_len, gso_size, csum_start, csum_offset; };
enum { VIRTIO_NET_HDR_F_NEEDS_CSUM = 1, VIRTIO_NET_HDR_GSO_TCPV4 = 1, VIRTIO_NET_HDR_GSO_TCPV6 = 4 };
#include <execinfo.h>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct Range { uint32_t lo, hi; };
struct Chip {
	const char *name; uint16_t vendor;
	Range ring[3];                       // low and high halves of the addresses the chip transfers from and to
	uint32_t bell; uint32_t bellSize;    // the write that tells it about new frames
	uint32_t rst; uint32_t rstMask;      // the write that resets it
	uint32_t pause; uint32_t pauseMask;  // reads as "the other side told us to wait"
	bool keeps;                          // must be able to transfer until its reset is done: bus mastering on from start() to stop() or shutdown
	bool rstWhole;                       // the reset is a command: the whole value counts, not a bit
	bool offloads;                       // the scenarios offload and jumbo
	uint32_t holds[5];                   // settings that stay as the driver left them once the link is up (scenario flaky)
};
enum : uint32_t { BAR1 = 1u << 24 };     // a register in another window than the first
static const Chip chips[] = {
	{"e1000", 0x8086, {{0x3800, 0x3804}, {0x2800, 0x2804}}, 0x3818, 4, 0, 1u << 26, 8, 1u << 4, false, false, false, {0x400, 0x18}},
	{"i219", 0x8086, {{0x3800, 0x3804}, {0x2800, 0x2804}}, 0x3818, 4, 0, 1u << 26, 8, 1u << 4, true, false, false, {0x400, 0xf00, 0x18}},
	{"igb", 0x8086, {{0xe000, 0xe004}, {0xc000, 0xc004}}, 0x3818, 4, 0, 1u << 26, 8, 1u << 4},
	{"igc", 0x8086, {{0xe000, 0xe004}, {0xc000, 0xc004}}, 0x3818, 4, 0, 1u << 29, 8, 1u << 4, false, false, false, {0x400, 0x18}},
	{"ix", 0x8086, {{0x6000, 0x6004}, {0x1000, 0x1004}}, 0x6018, 4, 0, 1u << 26 | 1u << 3, 0xce00, 1, false, false, false, {0x4240, 0x5080, 0x4a80, 0x18}},
	{"aq", 0x1d6a, {{0x7c00, 0x7c04}, {0x5b00, 0x5b04}}, 0x7c10, 4, 0x7c08, 1u << 31, 0, 0},   // the ring switched on again: its reset differs per firmware
	{"bge", 0x14e4, {{0x3c3c, 0x3c38}, {0x2454, 0x2450}}, 0x304, 4, 0x6804, 1, 0x46c, 1},
	{"msk", 0x11ab, {{0x6d8, 0x6dc}, {0x458, 0x45c}}, 0x6e4, 2, 4, 1, 0, 0},
	{"alc", 0x1969, {{0x1580, 0x1544}, {0x1550, 0x1540}, {0x1568, 0x1540}}, 0x15f2, 2, 0x1400, 1, 0, 0},
	{"re", 0x10ec, {{0x20, 0x24}, {0xe4, 0xe8}}, 0x38, 1, 0x37, 0x10, 0, 0},
	{"rge", 0x10ec, {{0x20, 0x24}, {0xe4, 0xe8}}, 0x90, 2, 0x37, 0x10, 0, 0},
	{"vmx", 0x15ad, {{BAR1 | 0x10, BAR1 | 0x18}}, 0x600, 4, BAR1 | 0x20, 0xcafe0002, 0, 0, false, true, true},
};
static const Chip *chip;
static int qs = -1, qmp = -1, net = -1, bad, checks;
static uint8_t *ram; static const uint64_t ramSize = 256u << 20, msiPage = 0x8000, heapBase = 16u << 20;
static uint64_t now, heap = heapBase; static const uint32_t barPA = 0xc0000000u;
void clock_get_uptime(uint64_t *t) { *t = now; }
static FILE *trace; static std::string netDir;
static uint8_t *bar[6]; static uint64_t barLen[6]; static uint32_t barAt[6]; static unsigned regs = 9;   // regs: the window with the registers
static unsigned resets, bells, busOn, isrs, woken; static bool bellStuck, stuckForGood, pausedNow, verbose, irqMsi;
static std::map<uint64_t, uint64_t> live;     // our drivers' memory: address, length
static std::map<uint64_t, uint64_t> left;     // of it: kept by a driver that has left, its card didn't confirm its end (shared/pci_keep.h)
static bool mute;                            // the bridge no longer reaches the card's configuration space; the card itself goes on
static std::string phase = "start";

static void check(bool ok, const char *fmt, ...) {
	char b[300]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
	checks++; if (!ok) bad++;
	if (!ok || verbose) printf("%s  %s: %s\n", ok ? "ok  " : "FAIL", phase.c_str(), b);
	fflush(stdout);
}
static std::string line(int fd) { std::string s; char c; while (read(fd, &c, 1) == 1 && c != '\n') s += c; if (s.empty()) { printf("FAIL  QEMU went away\n"); _exit(3); } return s; }
static uint64_t qt(const char *fmt, ...) {
	char b[200]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof(b) - 1, fmt, a); va_end(a);
	b[n] = '\n'; if (write(qs, b, n + 1) != n + 1) _exit(3);
	for (;;) { std::string s = line(qs); if (s.compare(0, 2, "OK") == 0) return s.size() > 3 ? strtoull(s.c_str() + 3, 0, 0) : 0; if (s.compare(0, 3, "IRQ")) { printf("FAIL  qtest: %s\n", s.c_str()); _exit(3); } }
}
static void qmpDo(const char *cmd) { std::string s = std::string("{\"execute\":") + cmd + "}\n"; if (write(qmp, s.data(), s.size()) < 0) _exit(3); for (;;) { std::string r = line(qmp); if (r.find("\"return\"") != r.npos) return; if (r.find("\"error\"") != r.npos) { printf("FAIL  qmp %s\n", r.c_str()); _exit(3); } } }

// ---- registers
static const char rw[] = {'b', 'b', 'w', 'l', 'l', 'l', 'l', 'l', 'q'};
static uint64_t mrd(uint32_t pa, int size) { return qt("read%c 0x%x", rw[size], pa); }
static void mwr(uint32_t pa, uint64_t v, int size) { qt("write%c 0x%x 0x%llx", rw[size], pa, (unsigned long long)v); }
static uint32_t ccfg(unsigned off, int size) { qt("outl 0xcf8 0x%x", 0x80002000u | (off & 0xfc)); return (uint32_t)qt("in%c 0x%x", rw[size], 0xcfc + (off & 3)); }
static void ccfgw(unsigned off, uint32_t v, int size) { qt("outl 0xcf8 0x%x", 0x80002000u | (off & 0xfc)); qt("out%c 0x%x 0x%x", rw[size], 0xcfc + (off & 3), v); }
static bool master() { return ccfg(4, 2) & 4; }
static bool ours(uint64_t pa) { auto i = live.upper_bound(pa); return i != live.begin() && pa < std::prev(i)->first + std::prev(i)->second; }
static std::map<uint32_t, uint32_t> noted;   // what the driver last wrote to the registers that hold addresses
static void rule(const char *when, bool noneIsFine = false) {   // the one rule: may transfer only with our own addresses in
	if (chip->keeps) return;
	for (auto &r : chip->ring) if (r.lo) {
		auto at = [](uint32_t x) { return barAt[regs + (x >> 24)] + (x & 0xffffff); };
		uint64_t a = chip->rstWhole ? noted[r.lo] | (uint64_t)noted[r.hi] << 32 : mrd(at(r.lo), 4) | mrd(at(r.hi), 4) << 32;   // vmxnet3's can only be written
		if (noneIsFine && !a) continue;      // fresh from its reset: receiver and transmitter off, no address in
		check(ours(a), "bus mastering on (%s) while the ring at %#x points to %#llx, not our memory", when, r.lo, (unsigned long long)a);
	}
}
static std::map<uint32_t, unsigned> told;         // writes per register of the first window
static std::function<void()> atBell;   // a look at the ring before the chip gets it
static unsigned touched, regHits;
// faults (faults.h): what the card answers instead of the truth, and what our driver spends on it
enum Fault { kFine, kOnes, kFrozen, kStale, kRandom, kSome };   // frozen takes no writes either, stale does; some: one read in 50 is nonsense
static Fault fault; static unsigned faultAt; static void faultNow();
static uint64_t slept, spun, asked, logged, sinceSleep, askedThen, longest; static bool guards, stuckIrq;   // longest: microseconds on the processor without a pause
uint64_t mach_absolute_time(void) { return now + asked * 1000; } void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static uint32_t rnd() { static uint64_t x = 88172645463325252ull; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return (uint32_t)(x >> 16); }
static uint32_t oddValue(uint32_t truth) { switch (rnd() & 7) { case 0: case 1: return 0; case 2: return ~0u; case 3: return rnd(); case 4: return truth; case 5: return truth ^ (1u << (rnd() & 31)); case 6: return rnd() & 0xffff; default: return rnd() & 0xf; } }
static uint32_t mangle(uint32_t key, uint32_t truth, int size) {
	static std::map<uint32_t, uint32_t> kept; if (fault == kFine) { kept.clear(); return truth; }
	if (fault == kSome) { if (rnd() % 50) return truth; if (getenv("SOME")) printf("note  nonsense from %08x\n", key); }
	uint32_t v = fault == kOnes ? ~0u : fault == kRandom || fault == kSome ? oddValue(truth) : kept.emplace(key, truth).first->second; return size == 4 ? v : v & ((1u << (8 * size)) - 1); }
static uint64_t slowTill;             // the card's firmware (AQtion) is still starting: no version, no exit code, "started" but not "ready"
static bool slowFw(uint32_t off) { return slowTill && mach_absolute_time() < slowTill && (off == 0x18 || off == 0x388 || off == 0x3040 || off == 0xf00); }
static uint32_t lieAt, lieBits;       // bits a register always shows (commands.h)
static unsigned dear = 1;             // what a register access costs, in microseconds
static void access() { touched++; asked += dear; if (faultAt && !--faultAt) faultNow(); }
// touched: accesses of the driver to its card
static const char *bootArg;   // what anx_off= says at this start
int PE_parse_boot_argn(const char *name, void *value, int len) { if (!bootArg || strcmp(name, "anx_off")) return 0; strlcpy((char *)value, bootArg, len); return 1; }
static void noteCfg(unsigned off, uint32_t v, int size) {
	if (trace) fprintf(trace, "cfg %02x %d %x\n", off, size, v);
	if (off <= 4 && off + size > 4) { bool on = (v >> (8 * (4 - off))) & 4; if (on && !busOn) rule("switched on"); busOn = on; }
}
static bool seldom; static void storage(uint32_t off, int size, uint64_t v);   // seldom: 1 of 50 reads is nonsense, all else is fine
#include "nvm.h"
static void wasReset() { resets++; if (bellStuck && !stuckForGood) bellStuck = false; }
static void onWrite(unsigned b, uint32_t off, int size, uint64_t v) {
	access(); regHits++; if (fault != kFine && fault != kStale && fault != kSome) return;
	if (seldom && b == regs) storage(off, size, v);
	if (trace) fprintf(trace, "w%u %05x %d %llx\n", b, off, size, (unsigned long long)v);
	for (auto &r : chip->ring) for (uint32_t x : {r.lo, r.hi}) if (x && x == ((b - regs) << 24 | off)) noted[x] = (uint32_t)v;
	if (b == regs + (chip->rst >> 24) && off == (chip->rst & 0xffffff) && (chip->rstWhole ? v == chip->rstMask : (v & chip->rstMask) != 0)) wasReset();
	if (nvmWrite(b, off, size, v)) return;
	if (b == regs) {
		told[off]++;
		if (off == chip->bell) { bells++; if (atBell) atBell(); noted[off] = (uint32_t)v; if (bellStuck || pausedNow) return; }
	}
	mwr(barAt[b] + off, v, size);
}
static unsigned oddStart;              // the ring doesn't begin at 0 after a reset, and each time elsewhere: AQ's tail outlives it, Intel's head may on a broken chip
static uint32_t startReg() { return chip->vendor == 0x8086 ? chip->bell - 8 : !strcmp(chip->name, "aq") ? chip->bell : ~0u; }
static uint64_t onRead(unsigned b, uint32_t off, int size) {
	access(); regHits++;
	uint64_t v = fault == kOnes || (fault == kRandom && rnd() % 16) ? 0 : mrd(barAt[b] + off, size);
	if (nvmBadOf100 && nvmReg(b, off) && rnd() % 100 < nvmBadOf100) return rnd() & (size == 4 ? ~0u : size == 2 ? 0xffffu : 0xffu);
	if (nvmAt && nvmReg(b, off) && !--nvmAt) return size == 4 ? nvmOdd : off & 2 ? nvmOdd >> 16 : nvmOdd & 0xffff;
	if (b == regs && slowFw(off)) return off == 0x3040 ? 1u << 24 : 0;
	if (fault != kFine) return mangle(b << 24 | off, (uint32_t)v, size);
	if (b == regs && lieBits && off == lieAt) v |= lieBits;
	if (seldom && rnd() % 50 == 0) return oddValue((uint32_t)v) & (size >= 4 ? ~0u : (1u << (8 * size)) - 1);
	if (trace && getenv("READS")) fprintf(trace, "r%u %05x %d %llx\n", b, off, size, (unsigned long long)v);
	if (b == regs && pausedNow && chip->pauseMask && off == chip->pause) v |= chip->pauseMask;
	if (b == regs && oddStart && off == startReg()) return 5 + 9 * (resets - oddStart);
	return v;
}
static struct { bool write; unsigned bar; uint32_t off; int size; uint8_t *page; } step;
static bool port(mcontext_t &m) {         // inl and outl trap too: the chip's I/O ports, at the same faults as its registers
	uint8_t *p = (uint8_t *)m.gregs[REG_RIP]; uint32_t at = (uint16_t)m.gregs[REG_RDX]; if ((*p != 0xed && *p != 0xef) || at < 0xc000 || at >= 0xc600) return false;
	access(); regHits++; if (*p == 0xef) {
		static uint32_t reg; uint32_t v = (uint32_t)m.gregs[REG_RAX];   // Intel's 82540 is reset here: the register's number, then its value
		if (chip->vendor == 0x8086) { if (!(at & 63)) reg = v; else if ((at & 63) == 4 && reg == chip->rst && (v & chip->rstMask)) wasReset(); }
		if (fault == kFine || fault == kStale || fault == kSome) qt("outl 0x%x 0x%x", at, (uint32_t)m.gregs[REG_RAX]); }
	else m.gregs[REG_RAX] = mangle(0xf0000000u | at, (uint32_t)qt("inl 0x%x", at), 4);
	m.gregs[REG_RIP]++; return true;
}
static void segv(int, siginfo_t *si, void *u) {
	if (port(((ucontext_t *)u)->uc_mcontext)) return;
	auto *uc = (ucontext_t *)u; uint8_t *a = (uint8_t *)si->si_addr; unsigned b = 0;
	while (b < 6 && !(bar[b] && a >= bar[b] && a < bar[b] + barLen[b])) b++;
	if (b == 6) { printf("FAIL  %s: crash at %p, address %p\n", phase.c_str(), (void *)uc->uc_mcontext.gregs[REG_RIP], (void *)a); fflush(stdout); void *at[24]; backtrace_symbols_fd(at, backtrace(at, 24), 1); _exit(4); }
	uint8_t *p = (uint8_t *)uc->uc_mcontext.gregs[REG_RIP]; bool op16 = false, rexw = false; int size;
	for (;; p++) { if (*p == 0x66) op16 = true; else if (*p >= 0x40 && *p <= 0x4f) rexw = *p & 8; else if (*p != 0xf2 && *p != 0xf3 && *p != 0x2e && *p != 0x3e) break; }
	bool plain = false;
	if (*p == 0x0f) size = (p[1] == 0xb6 || p[1] == 0xbe) ? 1 : (p[1] == 0xb7 || p[1] == 0xbf) ? 2 : rexw ? 8 : op16 ? 2 : 4;
	else { size = !(*p & 1) ? 1 : rexw ? 8 : op16 ? 2 : 4; plain = *p == 0x88 || *p == 0x89 || *p == 0xc6 || *p == 0xc7; }
	step = {(uc->uc_mcontext.gregs[REG_ERR] & 2) != 0, b, (uint32_t)(a - bar[b]), size, (uint8_t *)((uintptr_t)a & ~4095ul)};
	mprotect(step.page, 4096, PROT_READ | PROT_WRITE);
	if (!step.write || !plain) { uint64_t v = onRead(b, step.off, size); memcpy(a, &v, size); }
	uc->uc_mcontext.gregs[REG_EFL] |= 0x100;
}
static void trap(int, siginfo_t *, void *u) {
	((ucontext_t *)u)->uc_mcontext.gregs[REG_EFL] &= ~0x100ll;
	uint64_t v = 0; memcpy(&v, bar[step.bar] + step.off, step.size); mprotect(step.page, 4096, PROT_NONE);
	if (step.write) onWrite(step.bar, step.off, step.size, v);
}

// ---- the fake kernel
void *kernel_task; static OSBoolean yes, no; OSBoolean *const kOSBooleanTrue = &yes, *const kOSBooleanFalse = &no;
static void clockStep(uint64_t ns) { if (!ns) return; qt("clock_step %llu", (unsigned long long)ns); now += ns; }
extern "C" {
static void stretch() { uint64_t n = spun - sinceSleep + asked - askedThen; if (n > longest) longest = n; }   // a register access is about a microsecond
void IOSleep(unsigned ms) { stretch(); sinceSleep = spun; askedThen = asked; slept += ms * 1000ull; clockStep(ms * 1000000ull); }
void IODelay(unsigned us) { spun += us; clockStep(us * 1000ull); }
void IOLog(const char *fmt, ...) { logged++; va_list a; va_start(a, fmt); if (verbose) { printf("      [%8.3f] ", now / 1e9); vprintf(fmt, a); } va_end(a); }
static unsigned failAt, failed;   // the failAt-th thing asked of the system from now on is refused
int fakeFail(void) { if (!failAt || --failAt) return 0; failed++; return 1; }
void *IOMalloc(size_t n) { return fakeFail() ? NULL : calloc(1, n); }
void IOFree(void *p, size_t) { free(p); }
#if !__GLIBC_PREREQ(2, 38)
size_t strlcpy(char *d, const char *s, size_t n) { return snprintf(d, n, "%s", s); }
#endif
struct fake_mbuf { std::vector<uint8_t> d; fake_mbuf *next = NULL; size_t max = 0; uint32_t tso = 0, mss = 0, demand = 0, good = 0; };
size_t mbuf_pkthdr_len(mbuf_t m) { return m->d.size(); }
int mbuf_copydata(mbuf_t m, size_t o, size_t n, void *out) { if (o + n > m->d.size()) return 1; memcpy(out, &m->d[o], n); return 0; }
int mbuf_copyback(mbuf_t m, size_t o, size_t n, const void *in, int) { if (o + n > m->d.size()) m->d.resize(o + n); memcpy(&m->d[o], in, n); return 0; }
int mbuf_allocpacket(int, size_t n, unsigned *, mbuf_t *m) { if (fakeFail()) return 12; fake_mbuf **p = m; do { *p = new fake_mbuf; (*p)->max = 4096; (*p)->d.resize(4096); p = &(*p)->next; n -= n < 4096 ? n : 4096; } while (n); return 0; }
mbuf_t mbuf_next(mbuf_t m) { return m->next; }
void *mbuf_data(mbuf_t m) { return &m->d[0]; }
size_t mbuf_maxlen(mbuf_t m) { return m->max; }
void mbuf_setlen(mbuf_t m, size_t n) { m->d.resize(n); }
void mbuf_pkthdr_setlen(mbuf_t m, size_t n) { size_t have = 0; for (mbuf_t x = m; x; x = x->next) have += x->d.size(); if (have != n) { printf("FAIL  a chain of %zu bytes says it has %zu\n", have, n); _exit(4); } }
int mbuf_get_tso_requested(mbuf_t m, mbuf_tso_request_flags_t *r, u_int32_t *mss) { *r = m->tso; *mss = m->mss; return 0; }
uint32_t fakeDemand(mbuf_t m) { return m->demand; }
void fakeResult(mbuf_t m, uint32_t good) { m->good = good; }
static int forwards;
int sysctlbyname(const char *name, void *out, size_t *, void *, size_t) { *(int *)out = !strcmp(name, "net.inet.ip.forwarding") && forwards; return 0; }
}
static const uint8_t POISON = 0xa7;
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::make(uint64_t n, uint64_t align) { if (fakeFail()) return NULL;
	auto *m = new IOBufferMemoryDescriptor; if (align < 4096) align = 4096;
	heap = (heap + align - 1) & ~(align - 1); m->pa = heap; m->len = n; m->va = ram + heap; heap += (n + 8191) & ~4095ull;   // a page between two
	if (heap > ramSize) { printf("FAIL  the test's memory is used up\n"); _exit(3); }
	if (guards) mprotect(m->va, (n + 4095) & ~4095ull, PROT_READ | PROT_WRITE), mprotect((uint8_t *)m->va + ((n + 4095) & ~4095ull), 4096, PROT_NONE);
	memset(m->va, 0, n); live[m->pa] = n; return m;
}
void IOBufferMemoryDescriptor::free() {
	check(!master() || left.count(pa), "memory at %#llx given back while the chip may still transfer", (unsigned long long)pa);
	live.erase(pa); left.erase(pa); memset(va, POISON, len); if (guards) mprotect(va, (len + 4095) & ~4095ull, PROT_NONE); delete this;
}
uint32_t IOPCIDevice::cfg(unsigned o, int s) { access(); if (mute) return ~0u; uint32_t v = ccfg(o, s); return fault == kOnes || fault == kRandom ? mangle(0xff000000u | o, v, s) : v; }
void IOPCIDevice::cfgw(unsigned o, uint32_t v, int s) { access(); if (mute || fault == kOnes || fault == kRandom) return; noteCfg(o, v, s); ccfgw(o, v, s); }
bool IOPCIDevice::setBusMasterEnable(bool on) { if (inactive) return false; uint32_t c = ccfg(4, 2); cfgw(4, on ? c | 4 : c & ~4u, 2); return c & 4; }
bool IOPCIDevice::setMemoryEnable(bool on) { if (inactive) return false; uint32_t c = ccfg(4, 2); if (((c >> 1) & 1) != on) cfgw(4, on ? c | 2 : c & ~2u, 2); return c & 2; }
UInt32 IOPCIDevice::findPCICapability(UInt8 id, UInt8 *off) { if (inactive) return 0; for (uint8_t p = ccfg(0x34, 1); p; p = ccfg(p + 1, 1)) if (ccfg(p, 1) == id) { if (off) *off = p; return ccfg(p, 4); } if (off) *off = 0; return 0; }
IOMemoryMap *IOPCIDevice::mapDeviceMemoryWithRegister(int reg, IOOptionBits) { if (fakeFail()) return NULL; int b = (reg - 0x10) / 4; if (!bar[b]) return NULL; auto *m = new IOMemoryMap; m->va = (uint64_t)bar[b]; m->len = barLen[b]; return m; }
bool IOPCIDevice::setIOEnable(bool on, bool) { if (inactive) return false; uint32_t c = ccfg(4, 2); if ((c & 1) != on) cfgw(4, on ? c | 1 : c & ~1u, 2); return c & 1; }
IODeviceMemory *IOPCIDevice::getDeviceMemoryWithRegister(int reg) { int b = (reg - 0x10) / 4; uint32_t v = ccfg(reg, 4); if (v & 1) { auto *m = new IODeviceMemory; m->pa = v & ~3u; m->len = 64; return m; }
	if (!bar[b]) return NULL; auto *m = new IODeviceMemory; m->len = barLen[b]; return m; }
IOReturn IOTimerEventSource::setTimeoutMS(UInt32 ms) { due = now + ms * 1000000ull + 1; return 0; }
IOReturn IOTimerEventSource::setTimeoutUS(UInt32 us) { due = now + us * 1000ull + 1; return 0; }
void IOFilterInterruptEventSource::enable() { enabled = true; }

// Seen in macOS 27.3 with AnathemaEM and AnathemaRE (command 0x2 before filterInterruptEventSource(), 0x406 after it): the system
// itself switches bus mastering on for a message interrupt, whatever the driver had set. The driver can only see to it that
// the chip was reset by then, and switch it off again.
void macosRegistersInterrupt(IOService *p) { if (!p || !irqMsi || fault == kOnes || fault == kRandom) return; /* a card that is gone hears nothing of it, as in cfgw() */ uint32_t c = ccfg(4, 2); if (trace) fprintf(trace, "== macOS registers the interrupt\n"); if (!(c & 4)) rule("by macOS, for the interrupt", true); ccfgw(4, c | 0x404, 2); busOn = true; }

static IOPCIDevice *nub; static IOEthernetController *drv; static IONetworkInterface *nif;
static std::deque<mbuf_t> waiting; static bool serviceAsked; static std::vector<std::vector<uint8_t>> wire, up; static std::vector<uint32_t> upGood;
mbuf_t IOEthernetController::allocatePacket(UInt32 n) { if (fakeFail()) return NULL; auto *m = new fake_mbuf; m->d.resize(n); return m; }
void IOEthernetController::freePacket(mbuf_t m, IOOptionBits) { delete m; }
bool IOEthernetController::attachInterface(IONetworkInterface **i, bool) { if (fakeFail()) return false; auto *n = new IOEthernetInterface; if (!configureInterface(n)) return false; *i = nif = n; return true; }
UInt32 IONetworkInterface::inputPacket(mbuf_t m, UInt32 n, IOOptionBits, void *) { if (n) m->d.resize(n); upGood.push_back(m->good); up.emplace_back(); size_t whole = 0; for (mbuf_t x = m; x; x = x->next) whole += x->d.size(); if (whole < 14 || whole > 65535 + 18) check(false, "a frame of %zu bytes handed up", whole);
	while (m) { mbuf_t x = m->next; up.back().insert(up.back().end(), m->d.begin(), m->d.end()); delete m; m = x; } return 1; }
UInt32 IOOutputQueue::flush() { unsigned n = waiting.size(); for (auto m : waiting) delete m; waiting.clear(); return n; }
bool IOOutputQueue::service(IOOptionBits) { stalled = false; serviceAsked = true; return true; }
UInt32 IOBasicOutputQueue::getSize() const { return waiting.size(); }
// ---- what one call into the driver may cost
struct Worst { uint64_t spun = 0, held = 0, asked = 0; };
static std::map<std::string, Worst> worst;
static const uint64_t kMaxSpin = 100000, kMaxHeld = 4500000;   // microseconds: spinning on a processor without a pause; holding the work loop, sleep included
template <class F> static auto timed(const char *what, F f) {
	struct Add { std::string w; uint64_t a, b, c; ~Add() {
		stretch(); auto &x = worst[w]; uint64_t s = longest, h = spun - a + (asked - c) + slept - b;
		if (s > x.spun) x.spun = s; if (h > x.held) x.held = h; if (asked - c > x.asked) x.asked = asked - c; } } add{what, spun, slept, asked};
	if (guards) alarm(240); sinceSleep = spun; askedThen = asked; longest = 0; return f();
}

static void drain() { serviceAsked = false; auto *q = drv->fq; while (q && q->running && !q->stalled && !waiting.empty()) { UInt32 r = timed("outputPacket", [] { return drv->outputPacket(waiting.front(), NULL); }); if (r == kIOReturnOutputStall) { q->stalled = true; break; } waiting.pop_front(); } }

static bool tap;                                  // on a tap device: each frame has a virtio_net_hdr in front, saying what is left to do or already checked
static std::vector<virtio_net_hdr> wireHdr;
static void pump() { static uint8_t b[70000]; ssize_t n; const size_t h = tap ? sizeof(virtio_net_hdr) : 0;
	while ((n = recv(net, b, sizeof(b), MSG_DONTWAIT)) > (ssize_t)h) { wire.emplace_back(b + h, b + n); if (tap) { wireHdr.emplace_back(); memcpy(&wireHdr.back(), b, h); } } }
static uint64_t filtered;                       // interrupts that reached a driver's filter
static bool messagesOpen() {                    // MSI on, and not masked where the card has a mask
	UInt8 at = 0; if (!nub->findPCICapability(kIOPCIMSICapability, &at)) return false; uint32_t c = ccfg(at + 2, 2);
	return (c & 1) && !((c & 0x100) && (ccfg(at + (c & 0x80 ? 16 : 12), 4) & 1));
}
static bool irqUp() {
	if (stuckIrq) return !irqMsi || messagesOpen();
	if (irqMsi) { volatile uint32_t *p = (volatile uint32_t *)(ram + msiPage); if (!*p) return false; *p = 0; return true; }
	uint32_t c = ccfg(4, 4); return (c & (1u << 19)) && !(c & 0x400);
}
static void sources(bool interrupts, bool timers) {
	if (!drv) return; auto *wl = drv->getWorkLoop(); if (!wl) return; bool irq = interrupts && irqUp(); if (irq) isrs++;
	for (unsigned i = 0; i < 16; i++) { auto *e = wl->src[i]; if (!e || !e->enabled) continue;
		if (auto *f = dynamic_cast<IOFilterInterruptEventSource *>(e)) { if (irq) filtered++; if (irq && f->filt(f->owner, f)) f->pending = true; if (f->pending) { f->pending = false; woken++; timed("interrupt", [&] { f->act(f->owner, f, 1); }); } }
		else if (auto *k = dynamic_cast<IOInterruptEventSource *>(e)) { if ((k->prov && irq) || k->pending) { k->pending = false; timed("interrupt", [&] { k->act(k->owner, k, 1); }); } }
		else if (auto *t = dynamic_cast<IOTimerEventSource *>(e)) { if (timers && t->due && t->due <= now) { t->due = 0; timed("timer", [&] { t->act(t->owner, t); }); } }
	}
}
static void go(unsigned ms, bool interrupts = true, bool timers = true) { while (ms--) { clockStep(1000000); pump(); sources(interrupts, timers); if (serviceAsked && timers) drain(); } }

static uint8_t mac[6]; static uint32_t serial;
static std::vector<uint8_t> frame(bool out, uint32_t n) {
	std::vector<uint8_t> f(60 + (n * 97) % 1450); static const uint8_t peer[6] = {2, 0, 0, 0, 0, 9};
	for (size_t i = 14; i < f.size(); i++) f[i] = (uint8_t)(i * 7 + n * 13 + out);
	memcpy(&f[0], out ? peer : mac, 6); memcpy(&f[6], out ? mac : peer, 6); f[12] = 0x88; f[13] = 0xb5; memcpy(&f[14], &n, 4); return f;
}
static void queueFrame(uint32_t n) { auto *m = new fake_mbuf; m->d = frame(true, n); waiting.push_back(m); drain(); }
static unsigned countGood(std::vector<std::vector<uint8_t>> &v, bool out, uint32_t from, uint32_t to) { unsigned k = 0; for (uint32_t n = from; n < to; n++) { auto f = frame(out, n); for (auto &g : v) if (g.size() >= f.size() && !memcmp(&g[0], &f[0], f.size())) { k++; break; } } return k; }
static bool linkWait(unsigned ms) { for (unsigned i = 0; i < ms; i += 50) { if (drv->link & kIONetworkLinkActive) return true; go(50); } return drv->link & kIONetworkLinkActive; }
static struct sockaddr_un peerAddr;
static void toCard(const std::vector<uint8_t> &f, virtio_net_hdr h = {}) {
	if (!tap) { if (sendto(net, &f[0], f.size(), MSG_DONTWAIT, (sockaddr *)&peerAddr, sizeof(peerAddr)) < 0 && f.size() > 2000) perror("sendto"); return; }
	std::vector<uint8_t> b(sizeof(h)); memcpy(&b[0], &h, sizeof(h)); b.insert(b.end(), f.begin(), f.end()); if (write(net, &b[0], b.size()) < 0) perror("write to the tap");
}
static void inject(uint32_t n) { toCard(frame(false, n)); }
static void traffic(const char *what, unsigned n = 60) {
	if (!linkWait(12000)) { check(false, "%s: no link", what); return; }
	go(1200); wire.clear(); up.clear(); uint32_t a = serial; serial += n;
	for (uint32_t i = a; i < serial; i++) { queueFrame(i); inject(i); go(3); usleep(300); }
	for (int i = 0; i < 40 && (countGood(wire, true, a, serial) < n || countGood(up, false, a, serial) < n); i++) { go(50); usleep(2000); }
	unsigned o = countGood(wire, true, a, serial), in = countGood(up, false, a, serial);
	check(o == n && in == n, "%s: %u of %u frames sent, %u of %u received", what, o, n, in, n);
}
// ---- segmentation and checksums: TCP and UDP frames as macOS hands them over, and what must come out on the wire
static uint32_t sum16(const uint8_t *p, size_t n, uint32_t s) { for (size_t i = 0; i < n; i++) s += i & 1 ? p[i] : p[i] << 8; while (s >> 16) s = (s & 0xffff) + (s >> 16); return s; }
struct L4 { bool v6, udp; unsigned vlan, opts, ext; size_t l3() const { return 14 + vlan; } size_t l4() const { return l3() + (v6 ? 40 : 20) + ext; } size_t data() const { return l4() + (udp ? 8 : 20 + opts); } };
static uint32_t pseudo(const L4 &k, const uint8_t *f, size_t n) { const uint8_t *ip = f + k.l3(); return sum16(ip + (k.v6 ? 8 : 12), k.v6 ? 32 : 8, (k.udp ? 17 : 6) + (uint32_t)(n - k.l4())); }
static std::vector<uint8_t> packet(const L4 &k, size_t payload, bool out, bool whole) {   // whole: with its checksum; else with the pseudo header's sum
	std::vector<uint8_t> f(k.data() + payload); size_t n = f.size(); for (size_t i = k.data(); i < n; i++) f[i] = (uint8_t)(i * 31 + (i >> 8) * 5 + 1);
	static const uint8_t peer[6] = {2, 0, 0, 0, 0, 9}; memcpy(&f[0], out ? peer : mac, 6); memcpy(&f[6], out ? mac : peer, 6);
	uint8_t *t = &f[12]; if (k.vlan) { t[0] = 0x81; t[1] = 0; t[2] = 0; t[3] = 5; t += 4; } t[0] = k.v6 ? 0x86 : 8; t[1] = k.v6 ? 0xdd : 0;
	uint8_t *ip = &f[k.l3()], *l4 = &f[k.l4()]; uint8_t proto = k.udp ? 17 : 6; size_t len = n - k.l3();
	if (k.v6) { ip[0] = 0x60; ip[4] = (len - 40) >> 8; ip[5] = len - 40; ip[6] = k.ext ? 60 : proto; ip[7] = 64; if (k.ext) { ip[40] = proto; ip[41] = k.ext / 8 - 1; ip[42] = 1; ip[43] = k.ext - 4; } ip[8] = ip[24] = 0xfd; ip[23] = 1; ip[39] = 2; }
	else { ip[0] = 0x45; ip[2] = len >> 8; ip[3] = len; ip[5] = 7; ip[8] = 64; ip[9] = proto; ip[12] = ip[16] = 10; ip[15] = 1; ip[19] = 2; uint32_t c = ~sum16(ip, 20, 0); ip[10] = c >> 8; ip[11] = c; }
	l4[0] = 0x12; l4[1] = 0x34; l4[2] = 0x56; l4[3] = 0x78; uint8_t *c;
	if (k.udp) { l4[4] = (n - k.l4()) >> 8; l4[5] = n - k.l4(); c = l4 + 6; } else { l4[7] = 100; l4[12] = (20 + k.opts) / 4 << 4; l4[13] = 0x18; l4[14] = 0xff; memset(l4 + 20, 1, k.opts); c = l4 + 16; }
	uint32_t s = pseudo(k, &f[0], n); if (whole) s = (uint16_t)~sum16(l4, n - k.l4(), s); c[0] = s >> 8; c[1] = s; return f;
}
static bool goodSums(const L4 &k, const std::vector<uint8_t> &f, size_t n) {
	const uint8_t *ip = &f[k.l3()]; return (k.v6 || sum16(ip, 20, 0) == 0xffff) && sum16(&f[k.l4()], n - k.l4(), pseudo(k, &f[0], n)) == 0xffff;
}
// vmxnet3 is told where the headers end and gets the pseudo header's sum, without the length if it is to cut the frame. QEMU
// makes that sum again and wouldn't notice a wrong one, and writes the finished sum into the driver's buffer: so look first at what the driver wrote (layout: FreeBSD's if_vmxreg.h).
static void lookAtDescriptor(const char *what, const L4 &k, const std::vector<uint8_t> &f, uint32_t first, bool cut, uint32_t mss) {
	auto at64 = [](uint64_t pa) { uint64_t v; memcpy(&v, ram + pa, 8); return v; };
	uint64_t ds = noted[BAR1 | 0x10], ring = at64(at64(ds + 40) + 16); const uint8_t *d = ram + ring + first * 16; uint32_t w2, w3; memcpy(&w2, d + 8, 4); memcpy(&w3, d + 12, 4);
	const uint8_t *b = ram + at64(ring + first * 16); size_t field = k.l4() + (k.udp ? 6 : 16); uint32_t sum = b[field] << 8 | b[field + 1], want = pseudo(k, &f[0], cut ? k.l4() : f.size());
	uint32_t hlen = w3 & 0x3ff, mode = w3 >> 10 & 3, pos = w2 >> 18; check(sum == want && mode == (cut ? 3 : 2) && hlen == (cut ? k.data() : k.l4()) && pos == (cut ? mss : field), "%s, %zu bytes: sum %04x of %04x, mode %u, headers %u, %u", what, f.size(), sum, want, mode, hlen, pos);
}
static void sendOffloaded(const char *what, const L4 &k, size_t payload, uint32_t mss) {
	auto f = packet(k, payload, true, false); wire.clear(); auto *m = new fake_mbuf; m->d = f; m->demand = k.v6 ? (k.udp ? 0x40 : 0x20) : (k.udp ? 4 : 2);
	if (mss) { m->tso = k.v6 ? MBUF_TSO_IPV6 : MBUF_TSO_IPV4; m->mss = mss; }
	atBell = [&] { lookAtDescriptor(what, k, f, noted[0x600], payload > mss && mss, mss); }; waiting.push_back(m); drain(); atBell = nullptr; size_t got = 0; unsigned parts = 0, wrong = 0;
	for (int i = 0; i < 40 && got < payload; i++) { go(5); usleep(1000); got = 0; for (auto &g : wire) if (g.size() > k.data() && g[k.l4()] == 0x12) got += (g[k.l3() + (k.v6 ? 4 : 2)] << 8 | g[k.l3() + (k.v6 ? 5 : 3)]) + (k.v6 ? 40 : 0) + k.l3() - k.data(); }
	size_t at = 0; for (auto &g : wire) { if (g.size() <= k.data() || g[k.l4()] != 0x12) continue; const uint8_t *ip = &g[k.l3()]; size_t n = k.l3() + (k.v6 ? 40 + (ip[4] << 8 | ip[5]) : (ip[2] << 8 | ip[3])), d = n - k.data(); parts++;
		uint32_t seq = k.udp ? 100 : g[k.l4() + 4] << 24 | g[k.l4() + 5] << 16 | g[k.l4() + 6] << 8 | g[k.l4() + 7];
		if (n > g.size() || !goodSums(k, g, n) || seq != 100 + at || at + d > payload || memcmp(&g[k.data()], &f[k.data() + at], d) || (mss && d > mss)) wrong++; at += d; }
	unsigned need = mss ? (payload + mss - 1) / mss : 1;
	check(got == payload && parts == need && !wrong, "%s, %zu bytes: %zu bytes in %u of %u packets, %u wrong", what, payload, got, parts, need, wrong);
}
static void receive(const char *what, const std::vector<uint8_t> &f, uint32_t good, virtio_net_hdr h = {}) {
	up.clear(); upGood.clear(); toCard(f, h); if (!h.flags) good = 0; /* QEMU looks at them only where the other side says so */ for (int i = 0; i < 40 && up.empty(); i++) { go(5); usleep(1000); }
	auto g = f; if (h.csum_start && !up.empty() && up[0].size() >= f.size()) memcpy(&g[h.csum_start + h.csum_offset], &up[0][h.csum_start + h.csum_offset], 2);   // QEMU completes the sum
	bool same = up.size() == 1 && up[0].size() >= g.size() && !memcmp(&up[0][0], &g[0], g.size()); check(same && upGood[0] == good, "%s: %zu frames, the first %zu of %zu bytes, %s, checksums found good %#x of %#x", what, up.size(), up.empty() ? 0 : up[0].size(), f.size(), same ? "whole" : "NOT WHOLE", same ? upGood[0] : 0, good);
}
static bool foreign(const char *what) {   // everything outside our drivers' memory is somebody else's
	uint64_t p = 1u << 20; for (;; ) { auto i = live.lower_bound(p); uint64_t end = i == live.end() ? heap : i->first; if (end < p) end = p;
		for (uint64_t x = p; x < end; x++) if (ram[x] != POISON && x >= heapBase) { bool stale = false; for (auto &l : live) if (x >= l.first && x < ((l.first + l.second + 4095) & ~4095ull)) stale = true; if (!stale) { check(false, "%s: the chip wrote into foreign memory at %#llx", what, (unsigned long long)x); return false; } }
		if (i == live.end()) break; p = i->first + ((i->second + 4095) & ~4095ull); }
	check(true, "%s: no foreign memory written", what); return true;
}

static void setupDevice(uint32_t command) { nvmId = (uint16_t)ccfg(2, 2);
	static const uint32_t bars[6] = {0x10, 0x14, 0x18, 0x1c, 0x20, 0x24}; uint32_t at = barPA;
	ccfgw(4, 0, 2);
	for (int b = 0; b < 6; b++) { ccfgw(bars[b], 0xffffffff, 4); uint32_t v = ccfg(bars[b], 4); if (!v) continue; if (v & 1) { ccfgw(bars[b], 0xc000 + b * 0x100, 4); continue; }
		uint64_t len = ~(v & ~15u) + 1u; at = (at + len - 1) & ~(uint32_t)(len - 1); ccfgw(bars[b], at, 4); barAt[b] = at; at += len; if (regs > b) regs = b;
		if (!bar[b]) { barLen[b] = len; bar[b] = (uint8_t *)mmap(NULL, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); } if ((v & 6) == 4) ccfgw(bars[++b], 0, 4); }
	uint8_t c = 0; nub->findPCICapability(5, &c);
	if (c) { bool w = ccfg(c + 2, 2) & 0x80; ccfgw(c + 4, msiPage, 4); if (w) ccfgw(c + 8, 0, 4); ccfgw(c + (w ? 12 : 8), 0x4141, 2); ccfgw(c + 2, (ccfg(c + 2, 2) & ~0x70) | 1, 2); irqMsi = true; }
	ccfgw(4, command, 2); busOn = (command & 4) != 0;
}
static bool up1() { nub->isopen = false; IONetworkMedium::offers = 0; drv = fakeDriver(); drv->init(); SInt32 s = 0; if (!drv->probe(nub, &s)) { check(false, "probe refused the chip"); return false; }
	bool ok = drv->start(nub); check(ok, "start()"); if (!ok) { drv->release(); drv = NULL; return false; }
	if (!chip->keeps) check(!master(), "after start(): bus mastering off"); drv->registerWithPolicyMaker(drv); IOEthernetAddress a; drv->getHardwareAddress(&a); memcpy(mac, a.bytes, 6); return true; }
static void enable() { check(drv->enable(nif) == kIOReturnSuccess, "enable()"); if (drv->fq) drv->fq->running = true; }
static void quiet(const char *what, bool last = false) { if (last || !chip->keeps) check(!master(), "%s: bus mastering off", what); }
// goneAway: IOKit's way for a card that is taken out: stop() comes only once nobody holds the device open any more
static void down(bool goneAway = false) { if (goneAway) { bool defer = false; drv->didTerminate(nub, 0, &defer); check(!nub->isopen, "the card is gone: the driver has closed it"); }
	drv->stop(nub); quiet("after stop()", true); drv->release(); drv = NULL; check(live.empty(), "stop() gave all memory back (%zu left)", live.size()); live.clear(); }

#include "faults.h"
#include "d3.h"
#include "commands.h"

int main(int argc, char **argv) {
	for (auto &c : chips) if (!strcmp(c.name, argv[1])) chip = &c;
	setvbuf(stdout, NULL, _IOLBF, 0); signal(SIGALRM, noEnd); verbose = getenv("V") != NULL; netDir = argv[4];
	auto conn = [](const char *p) { sockaddr_un a{}; a.sun_family = AF_UNIX; strlcpy(a.sun_path, p, sizeof(a.sun_path)); int s = socket(AF_UNIX, SOCK_STREAM, 0); for (int i = 0; i < 200; i++) { if (!connect(s, (sockaddr *)&a, sizeof(a))) return s; usleep(50000); } _exit(3); };
	qs = conn(argv[2]); qmp = conn(argv[3]); line(qmp); qmpDo("\"qmp_capabilities\"");
	tap = getenv("TAP") != NULL;
	if (tap) { net = socket(AF_PACKET, SOCK_RAW, htobe16(ETH_P_ALL)); sockaddr_ll a{}; a.sll_family = AF_PACKET; a.sll_protocol = htobe16(ETH_P_ALL); a.sll_ifindex = if_nametoindex("t0"); int one = 1;
		if (setsockopt(net, SOL_PACKET, PACKET_VNET_HDR, &one, sizeof(one)) || setsockopt(net, SOL_PACKET, PACKET_IGNORE_OUTGOING, &one, sizeof(one)) || bind(net, (sockaddr *)&a, sizeof(a))) { perror("FAIL  tap"); return 3; } }
	else net = socket(AF_UNIX, SOCK_DGRAM, 0); sockaddr_un me{}; me.sun_family = peerAddr.sun_family = AF_UNIX; snprintf(me.sun_path, sizeof(me.sun_path), "%s/us", argv[4]); snprintf(peerAddr.sun_path, sizeof(peerAddr.sun_path), "%s/qemu", argv[4]); if (!tap && bind(net, (sockaddr *)&me, sizeof(me))) return 3;
	int fd = open(argv[5], O_RDWR); ram = (uint8_t *)mmap(NULL, ramSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); memset(ram + heapBase, POISON, ramSize - heapBase);
	struct sigaction sa{}; sa.sa_flags = SA_SIGINFO | SA_NODEFER; sa.sa_sigaction = segv; sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sa.sa_sigaction = trap; sigaction(SIGTRAP, &sa, NULL);
	std::vector<std::string> want; for (int i = 6; i < argc; i++) if (!strcmp(argv[i], "--trace")) trace = fopen(argv[++i], "w"); else want.push_back(argv[i]);
	auto on = [&](const char *s) { phase = s; if (want.empty()) return true; for (auto &w : want) if (w == s) return true; return false; };
	nub = new IOPCIDevice; setupDevice(2);
	auto T = [&](const char *m) { if (trace) fprintf(trace, "== %s\n", m); };

	if (!trace && on("switched-off")) {   // anx_off: the card stays as it is
		bootArg = "nvidia," DRIVER; touched = 0; nub->isopen = false; drv = fakeDriver(); drv->init(); SInt32 s = 0; auto lines = logged;
		check(!drv->probe(nub, &s) || !drv->start(nub), "anx_off=%s: the driver refuses", bootArg); check(!touched && !nub->isopen, "anx_off=%s: the card is left alone (%u accesses)", bootArg, touched);
		check(logged - lines == 1, "anx_off=%s: one line in the log (%u)", bootArg, unsigned(logged - lines)); bootArg = "x" DRIVER "," DRIVER "x";   // the start below must not mind these
		check(drv->probe(nub, &s), "anx_off=%s: another driver's name", bootArg);
		drv->release(); drv = NULL; bootArg = NULL; }
	phase = "start"; T("start"); if (!up1()) return 1;
	T("enable"); enable(); T("run"); traffic("first traffic");
	if (trace && want.empty()) { T("disable"); drv->disable(nif); T("stop"); drv->stop(nub); fclose(trace); trace = NULL; printf("trace done, %d failed\n", bad); return 0; }
	if (on("short")) {   // ARP and TCP ACKs are shorter than Ethernet's 60 bytes: what fills them up must be zeroes, not the frame that lay in the buffer before
		linkWait(12000); for (int i = 0; i < 1100; i++) { auto *m = new fake_mbuf; m->d.assign(1500, 0xa5); memcpy(&m->d[0], &frame(true, 0)[0], 14); waiting.push_back(m); drain(); if (i % 16 == 15) { go(2); usleep(200); } }
		for (int i = 0; i < 100 && !waiting.empty(); i++) { drain(); go(20); usleep(500); } go(200); wire.clear(); unsigned sent = 0, came = 0, old = 0;
		for (size_t n = 14; n < 60; n++) { auto *m = new fake_mbuf; m->d = frame(true, 1); m->d.resize(n); if (n > 14) m->d[14] = (uint8_t)n; waiting.push_back(m); drain(); go(5); usleep(500); sent++; }
		for (int i = 0; i < 20 && wire.size() < sent; i++) { go(50); usleep(2000); }
		for (auto &w : wire) { size_t n = w.size() > 14 && w[14] ? w[14] : 14; came++; for (size_t i = n; i < w.size(); i++) if (w[i]) { old++; break; } }
		check(came >= sent - 1 && !old, "short: %u of %u short frames sent, %u with something else than zeroes behind them", came, sent, old); }
	if (on("down-up")) { drv->disable(nif); quiet("after disable()"); drv->disable(nif); quiet("after a second disable()"); enable(); traffic("after down, down, up"); }
	if (on("idle")) { drv->disable(nif); enable(); linkWait(12000); unsigned r = resets; go(70000); check(resets == r, "a minute after enable() without a frame to send is no fault (%u resets)", resets - r); r = resets; for (unsigned n : {1, 7, 33, 45, 90}) { traffic("a few frames", n); go(8000); } check(resets == r, "a quiet link is no fault (%u resets)", resets - r); }
	if (on("sleep")) { bool pm = drv->registerWithPolicyMaker(drv) == kIOReturnSuccess; check(pm, "the driver takes part in sleep");
		if (pm) { drv->disable(nif); drv->setPowerState(0, drv); } quiet("asleep"); uint32_t c = ccfg(4, 2); qmpDo("\"system_reset\""); usleep(100000); setupDevice(c);
		if (pm) { drv->setPowerState(1, drv); enable(); } traffic("after waking"); }
	if (on("sleep-down")) { drv->disable(nif); drv->setPowerState(0, drv); uint32_t c = ccfg(4, 2); qmpDo("\"system_reset\""); usleep(100000); setupDevice(c); drv->setPowerState(1, drv); quiet("awake with the interface down"); enable(); traffic("up after waking"); }
	if (on("d3")) sleepInD3();
	for (auto &c : commands) if (on(c.name)) { linkWait(12000); go(1200); c.run(); }
	auto keepQueueing = [&](unsigned ms) { for (unsigned i = 0; i < ms; i += 100) { if (waiting.size() < 600) queueFrame(serial++); go(100); } };
	if (on("stuck")) { unsigned r = resets; bellStuck = true; uint64_t t = now; while (now - t < 15000000000ull && resets == r) keepQueueing(100); double s = (now - t) / 1e9;
		check(resets > r && s >= 3 && s <= 8, "a transmitter that sends nothing is reset after %.1f s (%u resets)", s, resets - r); bellStuck = false; go(500); drv->fq->flush(); traffic("after the watchdog"); }
	// 25 s, not 21: since 7fbf0265 the second wait is 10 s, and MSK, AQ and ALC also need their link in between (measured: second reset after 21.1 to 22.7 s)
	if (on("stuck-again")) { stuckForGood = bellStuck = true; unsigned r = resets; keepQueueing(25000); unsigned n = resets - r; stuckForGood = bellStuck = false; check(n >= 2, "it tries again while the fault stays (%u resets in 25 s)", n); go(6000); drv->fq->flush(); traffic("after the fault went away"); }
	if (startReg() != ~0u && on("odd-start")) { stuckForGood = bellStuck = true; oddStart = resets ? resets : 1; unsigned n = 0; std::string at; uint64_t t = now, last = 0;
		for (int i = 0; i < 450; i++) { unsigned r = resets; keepQueueing(100); if (resets == r) continue; if (!last || now - last > 1000000000ull) { n++; at += " " + std::to_string((now - t) / 1000000000); } last = now; }   // a restart may reset the chip twice
		oddStart = 0; stuckForGood = bellStuck = false;
		check(n >= 2 && n <= 4, "resets that begin elsewhere and send nothing are no progress, the waits grow (%u in 45 s, after%s s)", n, at.c_str()); printf("note  odd-start: restarts after%s s\n", at.c_str()); go(1000); drv->disable(nif); enable(); traffic("after resets that began elsewhere"); }
	if (on("stuck-ends")) {   // the watchdog's waits grow (tx_watch.h), but only while its resets bring nothing
		auto untilReset = [&] { unsigned r = resets; uint64_t t = now; while (now - t < 60000000000ull && resets == r) keepQueueing(100); return (now - t) / 1e9; };
		go(62000);   // a calm minute: the card's own pause (net_card.h) is as short again as after its first fault
		bellStuck = true; untilReset(); linkWait(12000); wire.clear(); uint64_t h = now; while (now - h < 5000000000ull && wire.empty()) keepQueueing(100);   // until the first frame leaves: this one helped
		check(!wire.empty(), "frames leave after the reset"); printf("note  helped after %.1f s, %zu frames\n", (now - h) / 1e9, wire.size()); drv->fq->flush();
		bellStuck = true; double again = untilReset(); check(again <= 9, "after a reset that helped the next one comes after %.1f s, not later", again);   // 5 s and the link, up to 3 s and more (MSK 8.0x); a wait that has grown is 10 s and the link
		linkWait(12000); go(2000); drv->fq->flush(); traffic("after the second reset");
		stuckForGood = bellStuck = true; untilReset(); double second = untilReset(); linkWait(12000);
		for (int i = 0; i < 6000 && waiting.size() < 600; i++) queueFrame(serial++);   // the ring is full, new frames wait in the queue and ring no bell: only the watchdog can help
		bool full = !waiting.empty(); go(1000); stuckForGood = bellStuck = false;   // the fault ends early in the long wait
		// at most that one wait of 20 s and then the reset with its link, up to 5 s (MSK, AQ, ALC); the wait after it would be 40 s
		wire.clear(); uint64_t t = now; while (now - t < 60000000000ull && wire.empty()) keepQueueing(100); double dead = (now - t) / 1e9;
		printf("note  stuck-ends: again %.1f, second %.1f, dead %.1f s, ring %sfull\n", again, second, dead, full ? "" : "not ");
		check(!wire.empty() && dead <= 25, "the fault is over: frames leave %.1f s later, within the wait that had begun", dead); linkWait(12000); go(2000); drv->fq->flush(); traffic("after a long wait"); }
	if (on("paused") && chip->pauseMask) { unsigned r = resets; pausedNow = true; keepQueueing(12000); check(resets == r, "a paused link is no fault (%u resets)", resets - r); pausedNow = false; keepQueueing(200); go(7000); drv->fq->flush(); traffic("after the pause"); }
	if (on("cable")) { bellStuck = true; for (int i = 0; i < 3; i++) queueFrame(serial++);   // frames are left in the ring when the link goes
		qmpDo("\"set_link\",\"arguments\":{\"name\":\"n0\",\"up\":false}"); go(2500); check(!(drv->link & kIONetworkLinkActive), "a pulled cable is seen"); unsigned r = resets; keepQueueing(12000); check(resets - r <= (strcmp(chip->name, "re") ? 0 : 3), "no resets without a cable (%u)", resets - r);   // RE gives up its frames, at most every 4 s after earlier stalls (anaTrouble)
		bellStuck = false; qmpDo("\"set_link\",\"arguments\":{\"name\":\"n0\",\"up\":true}"); linkWait(12000); go(8000); drv->fq->flush(); traffic("cable in again"); }
	if (on("busy")) { unsigned r = resets; for (int k = 0; k < 4; k++) { for (int i = 0; i < 20; i++) queueFrame(serial++); go(8000, false, false); sources(false, true); go(20); } check(resets == r, "a host too busy to collect sent frames resets nothing (%u)", resets - r); drv->fq->flush(); traffic("after the load"); }
	if (on("lost-irq")) { unsigned r = resets; uint32_t a = serial; serial += 20; wire.clear(); up.clear();   // the second look, once a second, finds what no interrupt announced
		for (uint32_t i = a; i < serial; i++) { queueFrame(i); inject(i); go(3, false); usleep(300); } go(8000, false); unsigned o = countGood(wire, true, a, serial), in = countGood(up, false, a, serial);
		check(resets == r && o == 20 && in == 20, "no interrupt arrives: %u of 20 frames sent, %u received, %u resets", o, in, resets - r);
		if (irqMsi) *(volatile uint32_t *)(ram + msiPage) = 0; traffic("after lost interrupts"); }
	if (on("hole")) {      // what the card reported never arrived in memory, or arrives a second time
		auto lose = [&](unsigned n, bool twice) { std::vector<uint8_t> was(ram + heapBase, ram + heap);
			for (unsigned i = 0; i < n; i++) { inject(940000 + i); if (i % 16 == 15) usleep(1500); } usleep(20000);
			if (!twice) { memcpy(ram + heapBase, &was[0], was.size()); return; }
			std::vector<uint8_t> then(ram + heapBase, ram + heap); go(20, true, false); for (size_t i = 0; i < then.size(); i++) if (then[i] != was[i]) ram[heapBase + i] = then[i]; };
		struct { unsigned n; bool twice; const char *what; } kinds[] = {{1, false, "one report lost"}, {5000, false, "all reports lost"}, {3, true, "three reports twice"}};
		linkWait(12000); for (auto &k : kinds) { lose(k.n, k.twice); for (int i = 0; i < 4; i++) { go(700); inject(950000 + i); usleep(2000); } go(3000); traffic(k.what); }
	}
	if (on("lost-irq")) { linkWait(12000); go(1200); inject(960000); usleep(5000); if (irqMsi) *(volatile uint32_t *)(ram + msiPage) = 0; go(1200, false); unsigned n = isrs; for (int i = 0; i < 5; i++) { inject(960001 + i); usleep(3000); go(20, true, false); } check(isrs >= n + 3, "interrupts go on after one that was lost (%u for 5 frames)", isrs - n); }
	if (on("tx-hole")) {   // the frames leave, but what the card reports about them never arrives in memory
		auto lose = [&](unsigned n) { std::vector<uint8_t> was; atBell = [&] { was.assign(ram + heapBase, ram + heap); }; unsigned i = 0;
			for (; i < n && waiting.empty(); i++) { was.clear(); queueFrame(serial++); usleep(300); if (!was.empty()) memcpy(ram + heapBase, &was[0], was.size()); }
			atBell = nullptr; return i; };
		linkWait(12000);
		for (unsigned n : {1u, 100u, 20000u}) { go(1200); unsigned r = resets, sent = lose(n); bool full = !waiting.empty(); if (full != (n == 20000)) printf("note  tx-hole: %u frames, the ring is %sfull\n", sent, full ? "" : "not ");   // AQ and RGE never fill it
			for (int i = 0; i < 9; i++) go(1000); check(waiting.empty(), "%u reports lost: the frames that waited are sent 9 s later (%zu left, %u resets)", sent, waiting.size(), resets - r); traffic("after lost transmit reports"); }
	}
	if (on("large") && tap) {      // frames of 64 KB go down whole and come up whole
		static const L4 t4 = {false, false, 0, 12, 0}, t6 = {true, false, 0, 12, 0}; linkWait(12000);
		for (auto &k : {t4, t6}) for (size_t n : {3000, 20000, 65000}) {
			auto f = packet(k, n, true, false); wire.clear(); wireHdr.clear(); auto *m = new fake_mbuf; m->d = f; m->tso = k.v6 ? MBUF_TSO_IPV6 : MBUF_TSO_IPV4; m->mss = 1400; waiting.push_back(m); drain(); go(20); usleep(3000); go(5);
			bool one = wire.size() == 1 && wire[0].size() == f.size() && !memcmp(&wire[0][k.data()], &f[k.data()], n); auto h = one ? wireHdr[0] : virtio_net_hdr{};
			check(one && h.gso_size == 1400 && h.gso_type == (k.v6 ? VIRTIO_NET_HDR_GSO_TCPV6 : VIRTIO_NET_HDR_GSO_TCPV4) && h.csum_start == k.l4() && h.csum_offset == 16, "%zu bytes over IPv%d sent whole: %zu frames, segments of %u, type %u, sum from %u at %u", n, k.v6 ? 6 : 4, wire.size(), h.gso_size, h.gso_type, h.csum_start, h.csum_offset);
			h = {}; h.flags = VIRTIO_NET_HDR_F_NEEDS_CSUM; h.gso_type = k.v6 ? VIRTIO_NET_HDR_GSO_TCPV6 : VIRTIO_NET_HDR_GSO_TCPV4; h.hdr_len = k.data(); h.gso_size = 1400; h.csum_start = k.l4(); h.csum_offset = 16;
			receive(k.v6 ? "large TCP over IPv6" : "large TCP over IPv4", packet(k, n, false, false), k.v6 ? 0x20 : 3, h);
			drv->setPromiscuousMode(true); up.clear(); toCard(packet(k, n, false, false), h); go(30); usleep(3000); go(10); size_t longest = 0; for (auto &u : up) longest = std::max(longest, u.size());
			check(up.size() == (n + 1399) / 1400 && longest <= 1514, "in a bridge: %zu frames, the longest %zu", up.size(), longest); drv->setPromiscuousMode(false); go(1100); }
		for (auto &k : {t4, t6, L4{false, true}, L4{true, true}}) { virtio_net_hdr h = {}; h.flags = VIRTIO_NET_HDR_F_NEEDS_CSUM; h.csum_start = k.l4(); h.csum_offset = k.udp ? 6 : 16;
			receive(k.udp ? "UDP with its sum checked" : "TCP with its sum checked", packet(k, 1000, false, false), k.udp ? (k.v6 ? 0x40 : 5) : k.v6 ? 0x20 : 3, h); }
		traffic("after the large ones"); }
	if (on("offload") && chip->offloads && !tap) {
		static const L4 t4 = {}, t4o = {false, false, 0, 12, 0}, t6 = {true}, t6o = {true, false, 0, 12, 0}, u4 = {false, true}, u6 = {true, true}, v4 = {false, false, 4, 12, 0}, v6 = {true, false, 4, 12, 0}, e6 = {true, true, 0, 0, 8};
		linkWait(12000);
		for (size_t n : {1449, 2896, 4042, 4043, 30000, 65535 - 52}) { sendOffloaded("TCP over IPv4 to cut", t4o, n, 1448); sendOffloaded("TCP over IPv6 to cut", t6o, n - (n > 65000 ? 20 : 0), 1428); }
		sendOffloaded("TCP over IPv4 to cut, no options", t4, 9000, 1460); sendOffloaded("less than one segment", t4o, 1000, 1448); sendOffloaded("exactly one segment", t6o, 1428, 1428);
		for (int i = 0; i < 40; i++) sendOffloaded("once round the ring", t4o, 65000, 1448);
		sendOffloaded("VLAN and IPv4 to cut", v4, 20000, 1448); sendOffloaded("VLAN and IPv6 to cut", v6, 20000, 1428);
		for (size_t n : {1, 6, 7, 100, 1400}) { sendOffloaded("TCP over IPv4", t4o, n, 0); sendOffloaded("TCP over IPv6", t6, n, 0); sendOffloaded("UDP over IPv4", u4, n, 0); sendOffloaded("UDP over IPv6", u6, n, 0); sendOffloaded("VLAN, TCP over IPv4", v4, n, 0); sendOffloaded("IPv6 with an option header", e6, n, 0); }
		struct { const char *n; L4 k; uint32_t good; } in[] = {{"TCP over IPv4", t4o, 3}, {"TCP over IPv6", t6, 0x20}, {"UDP over IPv4", u4, 5}, {"UDP over IPv6", u6, 0x40}};
		for (auto &i : in) { auto f = packet(i.k, 1000, false, true); receive(i.n, f, i.good); f[500] ^= 1; receive((std::string(i.n) + ", damaged").c_str(), f, i.good & 1); }
		traffic("after the offloads"); }
	if (on("jumbo") && chip->offloads && !tap) {
		static const L4 t4 = {false, false, 0, 12, 0}; unsigned r = resets; check(drv->setMaxPacketSize(9018) == kIOReturnSuccess && resets > r, "MTU 9000"); traffic("with MTU 9000");
		for (size_t n : {1982, 1983, 6078, 6079, 8948}) { sendOffloaded("long TCP frame", t4, n, 0); receive("long TCP frame", packet(t4, n, false, true), 3); }
		unsigned t1 = told[0x800], t2 = told[0xa00];   // QEMU takes a returned buffer by its generation alone, the real device wants the index too
		for (int i = 0; i < 600; i++) receive("once round the ring", packet(t4, 8948, false, true), 3);
		check(told[0x800] - t1 >= 600 && told[0xa00] - t2 >= 600, "the device is told of returned buffers (%u and %u times)", told[0x800] - t1, told[0xa00] - t2);
		check(drv->setMaxPacketSize(20000) != kIOReturnSuccess, "MTU 19982 is refused"); drv->setMaxPacketSize(1518); traffic("MTU 1500 again"); }
	if (on("forwarding") && chip->offloads) { unsigned r = resets; forwards = 1; go(3000); check(resets > r, "large receive goes off when the system forwards"); traffic("while forwarding"); r = resets; forwards = 0; go(3000); check(resets > r, "and on again"); traffic("not forwarding"); }
	if (on("restart")) { unsigned r = resets; drv->systemWillShutdown(kIOMessageSystemWillRestart); quiet("told to restart", true); if (chip->keeps) check(resets > r, "told to restart: the chip is reset"); drv->systemWillShutdown(kIOMessageSystemWillRestart); live.clear(); memset(ram + heapBase, POISON, heap - heapBase);
		for (int i = 0; i < 8; i++) inject(900000 + i); go(100, false, false); usleep(20000); foreign("after the restart");
		if (!up1()) return 1; enable(); traffic("the next system"); }
	if (on("previous-owner") && !chip->keeps) {   // whoever had the card before us never stopped it, and its memory is somebody else's now
		drv->disable(nif); enable(); linkWait(12000); go(1500); live.clear(); memset(ram + heapBase, POISON, heap - heapBase); drv = NULL; waiting.clear();
		uint32_t c = ccfg(4, 2); ccfgw(4, c & ~4u, 2); busOn = 0; for (int i = 0; i < 4; i++) { inject(910000 + i); usleep(3000); }
		if (!up1()) return 1; for (int i = 0; i < 4; i++) { inject(920000 + i); usleep(3000); } go(5, false, false); foreign("while our driver starts"); quiet("started, not enabled"); enable(); foreign("while the interface comes up"); traffic("taken over"); }
	if (!trace && !want.empty()) for (auto &f : faults) if (on(f.name)) f.run();   // by name only: each may end the program
	if (on("stop")) { T("stop"); down(); for (int i = 0; i < 4; i++) { inject(930000 + i); usleep(3000); } clockStep(50000000); foreign("after stop()"); T("start again"); if (!up1()) return 1; T("enable again"); enable(); T("run again"); traffic("started again"); drv->disable(nif); down(true); }
	if (want.empty()) { phase = "taken-out"; takenOut(); phase = "unconfirmed"; unconfirmed(); }
	if (chip->vendor == 0x8086) printf("note  settings memory: %u reads, %u write or erase commands\n", nvmReads, nvmWrites);
	printf("%s: %d checks, %d failed, %u resets, %u interrupts\n", bad ? "FAILED" : "passed", checks, bad, resets, isrs); return bad ? 1 : 0;
}
