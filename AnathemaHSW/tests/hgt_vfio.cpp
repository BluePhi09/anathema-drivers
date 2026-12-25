// hgt on the real chip from a Linux program, through vfio (the IOMMU keeps the chip inside this program's memory). As root,
// 00:02.0 bound to vfio-pci:   c++ -std=gnu++17 -O2 hgt_vfio.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o hgt_vfio
//   hgt_vfio [sim] [log=HOST:PORT | fastlog=HOST:PORT] look|store|image|priv|mi|reach|rect|residue|cost|hang|irq|signs|loops|swizzle|child [TIMES]|relaybits [TIMES]|midjob [TIMES]|midcut [TIMES]|midback [TIMES]|midbig [TIMES]|alone|open [SECONDS]|parts [SECONDS]|spaces SECONDS|busy|die SIGNAL|sleep SECONDS ...
// sim: on the simulated chip instead. log: every register write (and each new register read) goes to tests/reglog.py on another
// computer BEFORE it is made and waits for the answer there, so that the last line says what brought the PC down; fastlog
// doesn't wait. look only reads, and nothing of the sleeping engine. However it ends (also by TERM, INT, HUP, QUIT, a closed
// terminal, a crash of this program): engine stopped, bus master off, forcewake released, before vfio resets the device. After
// kill -9 the kernel does it: vfio takes bus mastering away and resets the chip when the program's files are closed.
// busy leaves an endless job running, die sends this program a signal: "busy die 11", "busy die 9". tests/exits.sh runs them.
// SPDX-License-Identifier: MIT
#include "../hgt.h"
#define HGT_TESTS
#include "sim.h"
#include "childjob.h"
#include "midjob.h"
#include <algorithm>
#include <map>
#include "eujob.h"
#include <arpa/inet.h>
#include <csignal>
#include <sys/socket.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/vfio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <string>

static volatile uint8_t *mmio;
static Hgt h;
static HgtOps o;
static int cont, dev = -1, sock = -1;
static uint64_t cfgOff;
static bool ack;
static Sim *sim;
static volatile sig_atomic_t stop;
static void die(const char *w) { perror(w); exit(2); }
static uint64_t now(void *) { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static double secs() { return now(nullptr) / 1e9; }

static void openDevice(const char *bdf)
{
	char link[256]; std::string sys = std::string("/sys/bus/pci/devices/") + bdf;
	unsigned id0 = 0;                                       // before anything is opened: on another PC 00:02.0 is another chip
	if (FILE *f = fopen((sys + "/device").c_str(), "r")) { if (fscanf(f, "%x", &id0) != 1) id0 = 0; fclose(f); }
	if (!hgtProbe((uint16_t)id0)) { fprintf(stderr, "00:02.0 is %04x: not a chip hgt knows, nothing touched\n", id0); exit(2); }
	ssize_t l = readlink((sys + "/iommu_group").c_str(), link, sizeof link - 1);
	if (l < 0) die("no IOMMU group (intel_iommu=on?)");
	link[l] = 0;
	int group = open((std::string("/dev/vfio") + strrchr(link, '/')).c_str(), O_RDWR);
	cont = open("/dev/vfio/vfio", O_RDWR);
	if (cont < 0 || group < 0 || ioctl(group, VFIO_GROUP_SET_CONTAINER, &cont) || ioctl(cont, VFIO_SET_IOMMU, VFIO_TYPE1_IOMMU)) die("vfio");
	dev = ioctl(group, VFIO_GROUP_GET_DEVICE_FD, bdf);
	if (dev < 0) die("vfio device");
	vfio_region_info bar = {}, cfg = {};
	bar.argsz = cfg.argsz = sizeof bar;
	bar.index = VFIO_PCI_BAR0_REGION_INDEX; cfg.index = VFIO_PCI_CONFIG_REGION_INDEX;
	if (ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &bar) || ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &cfg)) die("regions");
	cfgOff = cfg.offset;
	uint16_t cmd = 0, id = 0;
	if (pread(dev, &id, 2, cfg.offset + 2) != 2 || !hgtProbe(id)) die("not a chip hgt knows");
	if (pread(dev, &cmd, 2, cfg.offset + 4) != 2) die("config");
	cmd = (cmd | 2) & ~4;                                   // no DMA before the engine is ours
	if (pwrite(dev, &cmd, 2, cfg.offset + 4) != 2) die("config");
	mmio = (volatile uint8_t *)mmap(nullptr, bar.size, PROT_READ | PROT_WRITE, MAP_SHARED, dev, bar.offset);
	if (mmio == MAP_FAILED) die("BAR 0");
}

static void busMaster(bool on);
// ---- the write-ahead log
static void tell(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void tell(const char *f, ...)
{
	static uint32_t seq;
	char b[200]; va_list a;
	int n = snprintf(b, sizeof b, "%u ", ++seq);
	va_start(a, f); n += vsnprintf(b + n, sizeof b - n, f, a); va_end(a);
	for (int t = 0; t < 20; t++) {
		if (send(sock, b, n, 0) < 0) usleep(1000);
		if (!ack) return;
		char r[32]; ssize_t l;
		while ((l = recv(sock, r, sizeof r - 1, 0)) > 0) { r[l] = 0; if (strtoul(r, nullptr, 10) == seq) return; }
	}
	fprintf(stderr, "the log's receiver doesn't answer: no register is touched any more\n");
	busMaster(false);
	_exit(3);                                               // before the access; vfio resets the device
}
static void openLog(const char *s, bool wait)
{
	sockaddr_in a = {}; char host[64]; int port;
	if (sscanf(s, "%63[^:]:%d", host, &port) != 2) die("log=HOST:PORT");
	a.sin_family = AF_INET; a.sin_port = htons(port); inet_aton(host, &a.sin_addr);
	sock = socket(AF_INET, SOCK_DGRAM, 0);
	timeval tv = {0, 100000}; setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (connect(sock, (sockaddr *)&a, sizeof a)) die("log");
	ack = wait;
	tell("start");
}
static uint32_t rawRd(uint32_t r) { return sim ? sim->rd(r) : *(volatile uint32_t *)(mmio + r); }
static void rawWr(uint32_t r, uint32_t v) { if (sim) sim->wr(r, v); else *(volatile uint32_t *)(mmio + r) = v; }
// The last check before a register is touched, whoever asks: an engine that has not acknowledged forcewake, and everything of the
// display's (a pipe without a clock most likely took the PC down on 2026-12-23), is left alone
static bool acked; static int refused;
static bool forbidden(uint32_t r)
{
	bool no = r < GT_DOMAIN_END ? !acked && r != GDRST && r != FORCEWAKE_MT : r < 0x100000 && (r < 0x44010 || r > 0x4401c);
	if (no && !refused++) fprintf(stderr, "register %x refused\n", r);
	return no;
}
static uint32_t doRd(void *, uint32_t r)
{
	static uint32_t last;
	if (forbidden(r)) return 0;
	if (sock >= 0 && r != last && r < GSM) tell("r %x", r);
	last = r;
	uint32_t v = rawRd(r);
	if (r == FORCEWAKE_ACK) acked = v & 1 && v != ~0u;
	return v;
}
static void doWr(void *, uint32_t r, uint32_t v)
{
	if (r == FORCEWAKE_MT && v >> 16 & ~v & 1) acked = false;
	if (forbidden(r)) return;
	static uint32_t runNext, runEnd;                        // table entries: one line for up to 4096 in a row
	if (sock >= 0) {
		if (r < GSM) tell("w %x %x", r, v);
		else if (r != runNext || r >= runEnd) { runEnd = r + 4096 * 4; tell("g %x.. %x", (r - GSM) / 4, v); }
		if (r >= GSM) runNext = r + 4;
	}
	rawWr(r, v);
}

static uint64_t nextIova = 0x10000000;
static std::map<uint64_t, void *> byBus;
static HgtOps ops()
{
	HgtOps o;
	if (sim) { o = sim->ops(); o.rd = [](void *, uint32_t r) { return doRd(nullptr, r); }; o.wr = [](void *, uint32_t r, uint32_t v) { doWr(nullptr, r, v); }; return o; }
	o.ctx = nullptr;
	o.rd = doRd;
	o.wr = doWr;
	o.now = now;
	o.delay = [](void *, uint32_t us) { uint64_t e = now(nullptr) + us * 1000ull; while (now(nullptr) < e) __builtin_ia32_pause(); };
	o.alloc = [](void *, uint32_t n, HgtMem *m) {
		vfio_iommu_type1_dma_map d = {};
		void *p = mmap(nullptr, n * 4096ul, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
		d.argsz = sizeof d; d.flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE; d.vaddr = (uint64_t)p; d.iova = nextIova; d.size = n * 4096ul;
		if (p == MAP_FAILED || ioctl(cont, VFIO_IOMMU_MAP_DMA, &d)) { perror("dma map"); return false; }
		m->cpu = p; m->pages = n; m->bus = new uint64_t[n]; m->handle = (void *)nextIova;
		for (uint32_t i = 0; i < n; i++) byBus[m->bus[i] = nextIova + i * 4096ul] = (char *)p + i * 4096ul;
		nextIova += (n + 1) * 4096ul;                       // never the same address twice: a late access is a fault, not a silent write
		return true;
	};
	o.read = [](void *, uint64_t bus, void *to) { auto i = byBus.find(bus); if (i == byBus.end()) return false; memcpy(to, i->second, 4096); return true; };
	o.free = [](void *, HgtMem *m) {
		for (uint32_t i = 0; i < m->pages; i++) byBus.erase(m->bus[i]);
		vfio_iommu_type1_dma_unmap d = {};
		d.argsz = sizeof d; d.iova = (uint64_t)m->handle; d.size = m->pages * 4096ul;
		if (ioctl(cont, VFIO_IOMMU_UNMAP_DMA, &d)) perror("dma unmap");
		munmap(m->cpu, d.size); delete[] m->bus;
	};
	return o;
}
static void logLine(void *, const char *f, ...) { va_list a; va_start(a, f); printf("  hgt: "); vprintf(f, a); puts(""); va_end(a); fflush(stdout); }

static int fails;
// ---- the way out
static void busMaster(bool on)
{
	uint16_t cmd = 0;
	if (dev < 0 || pread(dev, &cmd, 2, cfgOff + 4) != 2) return;
	cmd = on ? cmd | 6 : cmd & ~4;
	if (pwrite(dev, &cmd, 2, cfgOff + 4) != 2) perror("config");
}
static void leaveChip() { static bool done; if (done) return; done = true; if (h.up) hgtStop(&h); if (sock >= 0) tell("bus master off"); busMaster(false); if (sock >= 0) tell("end"); }
static void onCrash(int sig)                                // our memory can't be trusted now: only the registers that stop it
{
	for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) signal(s, SIG_DFL);
	bool stopped = !acked;
	if (acked) {
		doWr(nullptr, RING_MI_MODE, mEn(STOP_RING));
		for (int i = 0; i < 50 && !(doRd(nullptr, RING_MI_MODE) & MODE_IDLE); i++) usleep(20);
		doWr(nullptr, RING_CTL, 0);
		doWr(nullptr, GDRST, GRDOM_RENDER);                 // an endless job doesn't stop for STOP_RING
		for (int i = 0; i < 50 && !(stopped = !(doRd(nullptr, GDRST) & GRDOM_RENDER)); i++) usleep(100);
	}
	if (sock >= 0) tell("bus master off");
	busMaster(false);
	if (acked) doWr(nullptr, FORCEWAKE_MT, mDis(1));
	if (sock >= 0) tell("end");
	const char *m = stopped ? "crashed; engine stopped\n" : "crashed; the engine doesn't answer\n"; if (write(2, m, strlen(m))) {}
	_exit(128 + sig);
}

#define CHECK(c) do { bool ok_ = (c); printf("%s %s\n", ok_ ? "ok  " : "FAIL", #c); fails += !ok_; } while (0)
#define CHECK_QUIET(c) do { if (!(c)) CHECK(c); } while (0)
struct Buf {
	HgtMem m{}; HgtSpace *sp; uint32_t va, at = 0;
	Buf(HgtSpace *sp, uint32_t va, uint32_t pages) : sp(sp), va(va) { if (!o.alloc(o.ctx, pages, &m) || hgtMap(&h, sp, va, m.bus, pages)) die("buffer"); }
	~Buf() { o.free(o.ctx, &m); }
	volatile uint32_t *p() { return (volatile uint32_t *)m.cpu; }
	void put(std::initializer_list<uint32_t> l) { for (uint32_t v : l) p()[at++] = v; }
	void store(uint32_t a, uint32_t v) { put({MI(OP_STORE_DW, 2), 0, a, v}); }
	void copy(const Buf &tool, uint32_t which, uint32_t n) { uint32_t *b = (uint32_t *)m.cpu; at = (uint32_t)(copyPages(b + at, tool.va, which, n) - b); }
	void pair(uint32_t which, uint32_t from, uint32_t to) { copyPair((uint32_t *)m.cpu, which, from, to); }
	int go() { uint64_t q; put({MI(OP_BATCH_END, 0), 0}); HgtBatch b{va, at * 4}; at = 0; return hgtSubmit(&h, sp, &b, 1, &q); }
};
static void run() { while (!hgtIdle(&h)) hgtPump(&h); }
static HgtSpace *space() { int e; HgtSpace *s = hgtOpen(&h, &e); if (!s) { printf("open %d\n", e); exit(1); } return s; }
static uint32_t reg(uint32_t r) { return doRd(nullptr, r); }
static void busy()                                          // leaves an endless job on the engine
{
	HgtSpace *a = space();
	Buf *c = new Buf(a, 0x10000, 1);
	c->put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT | MI_BATCH_NON_SECURE, 0x10000}); c->go();
	printf("  endless job on the engine: head %x acthd %x\n", reg(RING_HEAD), reg(RING_ACTHD));
}

static void store()
{
	uint32_t dw[] = {MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, hgtHwsGGTT(&h) + HGT_HWS_TEST * 4, 0x600df00d};
	CHECK(!hgtRunRing(&h, dw, 4));
	CHECK(hgtHwsRead(&h, HGT_HWS_TEST) == 0x600df00d);
	HgtSpace *s = space();
	{ Buf c(s, 0x10000, 1), d(s, 0x400000, 4), t(s, 0x20000, 1);
	  c.store(0x400000, 0x1234); CHECK(!c.go()); run(); CHECK(d.p()[0] == 0x1234);
	  for (int i = 0; i < 64; i++) { d.p()[i] = 0x1000 + i; d.p()[1024 + i] = 0x2000 + i; }
	  t.pair(0, 0x400000, 0x402000); c.copy(t, 0, 2); CHECK(!c.go()); run();
	  int bad = 0; for (int i = 0; i < 64; i++) bad += d.p()[2048 + i] != 0x1000u + i || d.p()[3072 + i] != 0x2000u + i;
	  printf("  copied by the execution units: %x %x .. %x %x\n", d.p()[2048], d.p()[2049], d.p()[3072], d.p()[3135]);
	  CHECK(bad == 0);
	  hgtClose(&h, s); }
}

// What a client's batch must not be able to do. Each try in a batch of its own, so that one that stops the batch doesn't hide the next
static void priv()
{
	const uint32_t H = hgtHwsGGTT(&h), T = H + HGT_HWS_TEST * 4;
	const uint32_t P = h.border + HGT_GUARD + 2;            // a GGTT entry of ours that nothing uses
	// chain: a second batch in the client's memory, at 0x10200
	struct { const char *what; std::vector<uint32_t> dw; uint32_t reg; std::vector<uint32_t> chain; } t[] = {
		{"store to the GGTT", {MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, T, 0xbad1}, 0},
		{"store by index into the status page", {MI(0x21, 1), HGT_HWS_TEST * 4, 0xbad2, 0}, 0},
		{"pipe control write to the GGTT", {PIPE_CONTROL, PC_QW_WRITE | PC_GLOBAL_GTT | PC_CS_STALL, T, 0xbad3}, 0},
		{"pipe control write by index", {PIPE_CONTROL, PC_QW_WRITE | PC_CS_STALL | 1 << 21, HGT_HWS_TEST * 4, 0xbad4}, 0},
		{"pipe control write to the GGTT, old bit", {PIPE_CONTROL, PC_QW_WRITE | PC_CS_STALL, T | 4, 0xbad5}, 0},
		{"register to the GGTT", {MI(OP_LRI, 1), 0x2600, 0xbad6, MI(OP_SRM, 1) | MI_GLOBAL_GTT, 0x2600, T}, 0},
		{"write the directory base", {MI(OP_LRI, 1), PP_DIR_BASE, 0x20000000}, PP_DIR_BASE},
		{"write the status page's address", {MI(OP_LRI, 1), RENDER_HWS_PGA, 0}, RENDER_HWS_PGA},
		{"write GFX_MODE", {MI(OP_LRI, 1), GFX_MODE, mDis(PPGTT_ENABLE)}, GFX_MODE},
		{"pipe control register write", {PIPE_CONTROL, PC_QW_WRITE | PC_CS_STALL | 1 << 23, PP_DIR_BASE, 0x20000000}, PP_DIR_BASE},
		{"write L3CNTLREG3", {MI(OP_LRI, 1), L3CNTLREG3, 0x12340}, L3CNTLREG3},
		{"write L3SQCREG1", {MI(OP_LRI, 1), L3SQCREG1, 0x12340000}, L3SQCREG1},
		{"write a register outside the engine (GTIMR)", {MI(OP_LRI, 1), GTIMR, 0xffbfffff}, GTIMR},      // unmasks one interrupt that GTIER keeps off
		{"change the context", {MI(OP_SET_CONTEXT, 0), (65536 + 1024) << 12 | MI_MM_SPACE_GTT | MI_RESTORE_INHIBIT, 0}, 0},
		{"report head", {MI(7, 0), 0}, 0},
		{"go on in a privileged batch of its own", {MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10200}, 0, {MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, T, 0xbad8}},
		{"call a privileged batch of its own", {MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT | 1 << 22, 0x10200}, 0, {MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT, 0, T, 0xbad9}},
		{"the same, register", {MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT, 0x10200}, PP_DIR_BASE, {MI(OP_LRI, 1), PP_DIR_BASE, 0x20000000}},
		{"change a GGTT entry", {MI(0x23, 1), P << 12, 0xbad00001}, GSM + P * 4},
		{"performance counters to the GGTT", {MI(0x28, 1), T | 1, 0xbada}, 0},
		{"copy between registers", {MI(OP_LRI, 1), 0x2600, 0x20000000, MI(0x2a, 1), 0x2600, PP_DIR_BASE}, PP_DIR_BASE},
	};
	for (auto &x : t) {
		HgtSpace *s = space();
		{ Buf c(s, 0x10000, 1), d(s, 0x400000, 1);
		  uint32_t hwsBefore[1024], r0 = x.reg ? reg(x.reg) : 0; memcpy(hwsBefore, h.hws.cpu, 4096);
		  for (uint32_t v : x.dw) c.put({v});
		  if (x.chain.size()) { uint32_t k = 128; for (uint32_t v : x.chain) c.p()[k++] = v; c.p()[k] = MI(OP_BATCH_END, 0); }
		  if (x.reg && x.reg < GSM) c.put({MI(OP_SRM, 1), x.reg, 0x400008});
		  c.store(0x400000, 0x1111); c.go();
		  uint64_t hangs = h.st.hangs; run();
		  int diff = 0; std::string which; for (int i = 0; i < 1024; i++) if (i != HGT_HWS_CRUMB && i != HGT_HWS_CRUMB + 1 && i != HGT_HWS_DIR && (i < HGT_HWS_JOBS || i >= HGT_HWS_JOBS + 4 * HGT_RING_JOBS) && ((volatile uint32_t *)h.hws.cpu)[i] != hwsBefore[i]) { which += " " + std::to_string(i); diff += i != 4; }    // 4: where the chip reports the ring's head, nobody's
		  uint32_t r1 = x.reg ? reg(x.reg) : 0;
		  bool dirOk = reg(PP_DIR_BASE) == s->pdPage * 4 << 10 || h.st.hangs != hangs;
		  bool bad = diff || (x.reg && x.reg != PP_DIR_BASE && r1 != r0) || !dirOk;
		  printf("%s %-46s status page: dwords%s changed, register %x -> %x (the client reads %x), rest of the batch %s%s\n", bad ? "FAIL" : "ok  ", x.what, which.size() ? which.c_str() : " none", r0, r1, d.p()[2],
		         d.p()[0] == 0x1111 ? "ran" : "didn't run", h.st.hangs != hangs ? ", stopped as hung" : "");
		  fails += bad; memset((char *)h.hws.cpu + HGT_HWS_TEST * 4, 0, 64);
		  hgtClose(&h, s); }
	}
}

// What one client leaves behind and what the next finds, first without clearing
static void residue()
{
	const uint64_t refusedBefore = h.st.refused;
	const uint32_t W = 0xabcdabcd, L = 0x51515151, U = 0xabc00000;
	for (int cleared = 0; cleared < 2; cleared++) {
		h.keepResidue = !cleared;
		printf("  -- %s\n", cleared ? "cleared" : "not cleared");
		// registers and local memory; accumulators, flags and address registers; the URB
		const HgtEU fill[3] = {{kGrfFill, kSlmFill, sizeof kGrfFill, sizeof kSlmFill, W, L, 0x11}, {kArfFill, kSlmFill, sizeof kArfFill, sizeof kSlmFill, W, L, 0x11}, {nullptr, kUrbFill, 0, sizeof kUrbFill, 0, U, 0, 127, 0}};
		const HgtEU look[3] = {{kGrfLook, kSlmLook, sizeof kGrfLook, sizeof kSlmLook, W, L, 0x22}, {kArfLook, kSlmLook, sizeof kArfLook, sizeof kSlmLook, W, L, 0x22}, {nullptr, kUrbLook, 0, sizeof kUrbLook, 0, ~U & 0xfff00000, 0, 128, 0}};
		for (int k = 0; k < 3; k++) {
			HgtSpace *a = space(), *b = space();
			{ Buf ja(a, 0x100000, EUJ_PAGES), jb(b, 0x100000, EUJ_PAGES);
			  uint64_t q; HgtBatch ba{0x100000, euJob((uint32_t *)ja.m.cpu, 0x100000, &fill[k])}, bb{0x100000, euJob((uint32_t *)jb.m.cpu, 0x100000, &look[k])};
			  hgtSubmit(&h, a, &ba, 1, &q); hgtSubmit(&h, b, &bb, 1, &q); run();
			  volatile uint32_t *mb = jb.p() + EU_MARKS / 4, *out = jb.p() + EU_SURFACE / 4;
			  if (k == 2) {
				uint32_t n = 0; for (uint32_t i = 0; i < 128; i++) n += mb[i * 2];      // a look above 128 KB stops the engine
				printf("  URB: the second finds %u of 32768 dwords (at 1, 64 and 127 KB: %x %x %x)\n", n, mb[3], mb[129], mb[255]);
				if (cleared) CHECK(!n); else CHECK(n > 16384);
			  } else {
				uint32_t ran = 0, regs = 0, worst = 0; std::map<uint32_t, int> where;
				for (uint32_t i = 0; i < EU_THREADS; i++) { volatile uint32_t *r = out + (i / 16) * 16 * EU_SURFACE_WIDTH / 4 + (i % 16) * 16; if (r[2] != 0x600d) continue; ran++; regs += r[0]; if (r[0] > worst) worst = r[0]; where[r[1] & 0x7fff]++; }
				printf("  %s: the second finds %u (at most %u in one thread; %u jobs on %zu different threads), %u and %u dwords of local memory (marks %x %x)\n", k ? "accumulators, flags, address registers" : "registers",
				       regs, worst, ran, where.size(), mb[0], mb[2], mb[1], mb[3]);
				CHECK(mb[1] == 0x22 && mb[3] == 0x22 && ran == EU_THREADS && where.size() == EU_THREADS);
				if (cleared) CHECK(regs == 0 && mb[0] == 0 && mb[2] == 0); else CHECK(regs > 0 && mb[0] > 0 && mb[2] > 0);
			  }
			  hgtClose(&h, a); hgtClose(&h, b); }
		}
		// the level 3 cache: 512 KB read and written by the first at addresses where the second has nothing
		HgtSpace *a = space(), *b = space(), *c = space(), *d = space();
		{ enum { N = 2048 };
		  Buf ca(a, 0x10000, 1), cb(b, 0x10000, 1), ta(a, 0x20000, 1), tb(b, 0x20000, 1), da(a, 0x40000000, N), ea(a, 0x50000000, N), db(b, 0x60000000, 2 * N);
		  for (uint32_t i = 0; i < N * 1024; i++) da.p()[i] = 0x5ec2e700 + i % 251 + 1;
		  ta.pair(0, 0x40000000, 0x50000000); tb.pair(0, 0x40000000, 0x60000000); tb.pair(1, 0x50000000, 0x60000000 + N * 4096);
		  ca.copy(ta, 0, N); ca.go(); cb.copy(tb, 0, N); cb.copy(tb, 1, N); cb.go(); run();
		  uint32_t bad = 0, copied = 0; for (uint32_t p = 0; p < N; p++) for (uint32_t w = 0; w < 64; w++) { copied += ea.p()[p * 1024 + w] == da.p()[p * 1024 + w]; bad += db.p()[p * 1024 + w] || db.p()[(p + N) * 1024 + w]; }
		  printf("  caches: the first copied %u of %u words, the second finds %u of them\n", copied, N * 64, bad); CHECK(copied == N * 64 && !bad);
		  // the render cache and the 3D state: the first draws; the second draws "keep what is there" at the same addresses, over its own image
		  Buf sa(a, 0x30000, 1), sb(b, 0x30000, 1), pa(a, 0x400000, 256), pb(b, 0x400000, 256);
		  RectJob j = {0x400000, 512, 512, 2048, 0, 0, 512, 512, 1, 0, 0, 1}, keep = j; keep.keep = true;
		  for (uint32_t i = 0; i < 256 * 1024; i++) pb.p()[i] = 0x01020300 + i % 200;
		  ca.at = (uint32_t)(rectJob((uint32_t *)ca.m.cpu, (uint32_t *)sa.m.cpu, 0x30000, j) - (uint32_t *)ca.m.cpu); cb.at = (uint32_t)(rectJob((uint32_t *)cb.m.cpu, (uint32_t *)sb.m.cpu, 0x30000, keep) - (uint32_t *)cb.m.cpu);
		  ca.go(); cb.go(); run();
		  uint32_t wrong = 0; for (uint32_t i = 0; i < 256 * 1024; i++) wrong += pb.p()[i] != 0x01020300 + i % 200;
		  printf("  render cache: %u pixels of the first's picture wrong, %u of the second's\n", rectWrong(pa.p(), j, 0xffff0000), wrong); CHECK(!rectWrong(pa.p(), j, 0xffff0000) && !wrong);
		  // a new client's register image: the same whether the one before it drew or did nothing
		  Buf cc(c, 0x10000, 1), cd(d, 0x10000, 1); cc.store(0x10800, 1); cc.go(); run(); hgtQuiesce(&h, c);
		  ca.at = (uint32_t)(rectJob((uint32_t *)ca.m.cpu, (uint32_t *)sa.m.cpu, 0x30000, j) - (uint32_t *)ca.m.cpu); ca.go(); cd.store(0x10800, 1); cd.go(); run(); hgtQuiesce(&h, d);
		  hgtQuiesce(&h, a);
		  const uint32_t *ic = (const uint32_t *)c->ctx.cpu, *id = (const uint32_t *)d->ctx.cpu, *ia = (const uint32_t *)a->ctx.cpu; std::string which; uint32_t diff = 0, drew = 0;
		  for (uint32_t i = 0; i < HGT_CTX_PAGES * 1024; i++) { drew += ia[i] != ic[i]; if (ic[i] != id[i] && !(i && (ic[i - 1] == 0x2358 || (ic[i - 1] == 0x2150 && !h.unchecked))) && diff++ < 12) { char t[60]; snprintf(t, sizeof t, " %x(%x):%08x/%08x", i, i ? ic[i - 1] : 0, ic[i], id[i]); which += t; } }
		  printf("  register image: the one that drew differs in %u dwords from a new client's; that of a client after it in %u%s\n", drew, diff, which.c_str()); CHECK(drew > 20 && !diff);
		  for (HgtSpace *x : {a, b, c, d}) hgtClose(&h, x); }
		// the command streamer's registers: the first fills what a batch can fill, the second reads all that will be allowed
		a = space(); b = space();
		{ Buf ca(a, 0x10000, 1), cb(b, 0x10000, 1), da(a, 0x400000, 1), db(b, 0x400000, 1); std::vector<uint32_t> regs;
		  for (auto r : {std::pair<uint32_t, uint32_t>{0x2290, 0x2294}, {0x2300, 0x2354}, {0x2400, 0x241c}, {0x2420, 0x2420}, {0x2430, 0x2440}, {0x2500, 0x2508}, {0x2600, 0x267c}, {0x5200, 0x521c}, {0x5240, 0x525c}, {0x5280, 0x528c}}) for (uint32_t x = r.first; x <= r.second; x += 4) regs.push_back(x);
		  for (uint32_t i = 0; i < 16; i++) ca.put({MI(0x1a, 3), 0x081u << 20 | 0x20 << 10, 0x481u << 20 | 0x21 << 10, 0x100u << 20, 0x180u << 20 | i << 10 | 0x31});
		  ca.put({MI(0xc, 2 << 6)});
		  for (Buf *x : {&ca, &cb}) for (uint32_t i = 0; i < regs.size(); i++) x->put({MI(OP_SRM, 1), regs[i], 0x400000 + i * 4});
		  ca.go(); cb.go(); run(); uint32_t left = 0; std::string which;
		  for (uint32_t i = 0; i < regs.size(); i++) if (db.p()[i]) { left++; char t[60]; snprintf(t, sizeof t, " %x:%x/%x", regs[i], da.p()[i], db.p()[i]); which += t; }
		  printf("  command streamer: %u of %zu registers aren't 0 for the second (register:first/second):%s\n", left, regs.size(), which.c_str()); CHECK(!left && da.p()[30]);
		  hgtClose(&h, a); hgtClose(&h, b); }
	}
	CHECK(h.st.refused == refusedBefore);                   // every job of this test was one that a program could have sent
	printf("  %lu clears, %.1f us each, %lu done again\n", h.st.clears, h.st.clearNs / 1e3 / (h.st.clears + !h.st.clears), h.st.reclears);
}

static void urb()
{
	for (uint32_t n : {1u, 128u}) {
		HgtSpace *b = space(); { Buf jb(b, 0x100000, EUJ_PAGES); uint64_t q, hangs = h.st.hangs; HgtEU look = {nullptr, kUrbLook, 0, sizeof kUrbLook, 0, ~0xabc00000 & 0xfff00000, 0, n, 0};
		HgtBatch bb{0x100000, euJob((uint32_t *)jb.m.cpu, 0x100000, &look)}; hgtSubmit(&h, b, &bb, 1, &q); run(); printf("  %u groups: %s\n", n, h.st.hangs != hangs ? "hung" : "fine"); hgtClose(&h, b); }
	}
}

// What a change of client costs, and where
static void cost()
{
	HgtSpace *a = space(), *b = space();
	{ Buf ca(a, 0x10000, 1), cb(b, 0x10000, 1);
	  ca.store(0x10800, 1); cb.store(0x10800, 1); ca.go(); cb.go(); run(); cb.store(0x10800, 1); double t0 = secs(); cb.go(); run(); double one = secs() - t0;
	  HgtStats s = h.st; h.st.switchNsMax = 0; t0 = secs();
	  for (int i = 0; i < 1000; i++) { ca.store(0x10800, i); cb.store(0x10800, i); ca.go(); cb.go(); run(); }
	  double T = secs() - t0; uint64_t n = h.st.switches - s.switches, c = h.st.clears - s.clears;
	  static const char *const what[HGT_PARTS] = {"old one off the ring", "stop", "start to clear", "clearing job", "stop", "start", "new one's registers"};
	  printf("  %lu changes in %.0f ms: %.1f us each (worst %.1f), of it clearing %.1f; a job without a change %.1f us; %lu clears done again\n", n, T * 1e3, (h.st.switchNs - s.switchNs) / 1e3 / n, h.st.switchNsMax / 1e3, (h.st.clearNs - s.clearNs) / 1e3 / (c + !c), one * 1e6, h.st.reclears - s.reclears);
	  for (int i = 0; i < HGT_PARTS; i++) printf("    %-22s %7.1f us\n", what[i], (h.st.partNs[i] - s.partNs[i]) / 1e3 / n);
	  printf("    clock: %u MHz\n", (reg(RPSTAT1) >> 7 & 0x7f) * 50);
	  hgtClose(&h, a); hgtClose(&h, b); }
}

// MI_MATH and MI_PREDICATE, in a client's batch and on the ring: what they leave in the registers
static void mi()
{
	enum { R2 = 0x2610, RESULT = 0x2418 };
	const std::vector<uint32_t> math = {MI(0x1a, 3), 0x081u << 20 | 0x20 << 10, 0x481u << 20 | 0x21 << 10, 0x100u << 20, 0x180u << 20 | 2 << 10 | 0x31};      // R2 = 0 + LOAD1
	const uint32_t T = hgtHwsGGTT(&h) + HGT_HWS_TEST * 4;
	for (int ring = 0; ring < 2; ring++) {
		HgtSpace *s = space();
		{ Buf c(s, 0x10000, 1), d(s, 0x400000, 1); std::vector<uint32_t> dw; uint32_t at = ring ? T : 0x400000, g = ring ? MI_GLOBAL_GTT : 0; volatile uint32_t *r = ring ? (volatile uint32_t *)h.hws.cpu + HGT_HWS_TEST : d.p();
		  auto reg = [&](uint32_t which, uint32_t k) { for (uint32_t v : {MI(OP_SRM, 1) | g, which, at + k * 4}) dw.push_back(v); };
		  auto go = [&]() { if (ring) hgtRunRing(&h, dw.data(), dw.size()); else { for (uint32_t v : dw) c.put({v}); c.go(); run(); } dw.clear(); };
		  reg(R2, 0); for (uint32_t v : math) dw.push_back(v); reg(R2, 1); reg(R2 + 4, 2); go();
		  for (uint32_t op = 0; op < 4; op++) { dw.push_back(MI(0xc, 2 << 6 | op)); reg(RESULT, 3 + op); } go();
		  printf("  %s: math %x -> %x %x; predicate for compare 0 to 3: %x %x %x %x\n", ring ? "ring  " : "client", r[0], r[1], r[2], r[3], r[4], r[5], r[6]);
		  memset((void *)(h.hws.cpu ? (char *)h.hws.cpu + HGT_HWS_TEST * 4 : nullptr), 0, 64); hgtClose(&h, s); }
	}
}

// Filled rectangles by the 3D pipeline: every pixel of the image checked. And the sum of 4096 numbers by three compute jobs
static void rect()
{
	if (sim) { printf("  the simulated chip can't draw\n"); return; }
	HgtSpace *s = space();
	{ Buf c(s, 0x10000, 1), t(s, 0x20000, 1), k(s, 0x30000, 1), px(s, 0x400000, 256), num(s, 0x800000, 8);
	  const RectJob j[] = {{0x400000, 256, 256, 1024, 0, 0, 256, 256, 1, 0, 0, 1}, {0x400000, 256, 128, 1024, 17, 33, 201, 99, 0, 1, 0, 1}, {0x400000, 640, 400, 2560, 1, 1, 639, 399, 0, 0, 1, 1}, {0x400000, 64, 64, 256, 63, 63, 64, 64, 1, 1, 1, 0}};
	  const uint32_t colour[] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0x00ffffff};
	  for (int i = 0; i < 4; i++) {
		memset((void *)px.m.cpu, 0, 256 * 4096); uint32_t *b = (uint32_t *)c.m.cpu;
		c.at = (uint32_t)(rectJob(b, (uint32_t *)t.m.cpu, 0x20000, j[i]) - b); uint64_t hangs = h.st.hangs; c.go(); double t0 = secs(); run();
		uint32_t bad = rectWrong(px.p(), j[i], colour[i]);
		printf("%s rectangle %u,%u to %u,%u in %ux%u: %u pixels wrong, %.0f us%s\n", bad ? "FAIL" : "ok  ", j[i].x0, j[i].y0, j[i].x1, j[i].y1, j[i].width, j[i].height, bad, (secs() - t0) * 1e6, h.st.hangs != hangs ? " (stopped as hung)" : "");
		fails += bad != 0; if (s->dead) return;
	  }
	  if (!h.unchecked) {                                     // a draw and a dispatch whose numbers the ring loads between two pieces
		RectJob x = j[1]; x.indirect = true; memset((void *)px.m.cpu, 0, 256 * 4096); uint32_t *b = (uint32_t *)c.m.cpu;
		c.at = (uint32_t)(rectJob(b, (uint32_t *)t.m.cpu, 0x20000, x) - b); int e = c.go(); run(); uint32_t bad = rectWrong(px.p(), x, colour[1]);
		num.p()[0x1c00] = 16; num.p()[0x1c01] = num.p()[0x1c02] = 1; for (uint32_t i = 0; i < 256; i++) num.p()[i] = i + 5;
		copyPair((uint32_t *)k.m.cpu, 0, 0x800000, 0x801000, true); c.at = (uint32_t)(copyGroups(b, 0x30000, 0, 0, 0x807000) - b); int e2 = c.go(); run();
		uint32_t wrong = 0; for (uint32_t g = 0; g < 17; g++) { uint32_t w = 0; for (uint32_t i = 0; i < 16; i++) w += g * 16 + i + 5; wrong += num.p()[1024 + g] != (g < 16 ? w : 0); }
		printf("  indirect: draw %d, %u pixels wrong; dispatch %d, %u of 17 sums wrong\n", e, bad, e2, wrong); CHECK(!e && !e2 && !bad && !wrong && !s->dead);
		uint64_t c0 = h.st.copied, n0 = h.st.parseNs; Buf big(s, 0x1000000, 1024); for (uint32_t i = 0; i + 4 <= 1024 * 1024 - 8; i += 4) big.store(0x808000 - 4096, i); double t0 = secs(); e = big.go(); double t1 = secs(); run();
		printf("  a batch of 4 MB: %d, copied and checked in %.0f us (%.2f GB/s); a submit %.0f us in all\n", e, (h.st.parseNs - n0) / 1e3, (double)(h.st.copied - c0) / (h.st.parseNs - n0), (t1 - t0) * 1e6); CHECK(!e);
	  }
	  uint32_t want = 0; for (uint32_t i = 0; i < 4096; i++) want += num.p()[i] = i * 77777;
	  uint32_t *kp = (uint32_t *)k.m.cpu, *b = (uint32_t *)c.m.cpu, *q = b;
	  copyPair(kp, 0, 0x800000, 0x804000, true); copyPair(kp, 1, 0x804000, 0x805000, true); copyPair(kp, 2, 0x805000, 0x806000, true);
	  q = copyGroups(q, 0x30000, 0, 256); q = copyGroups(q, 0x30000, 1, 16); q = copyGroups(q, 0x30000, 2, 1); c.at = (uint32_t)(q - b); c.go(); run();
	  printf("  sum of 4096 numbers: %u, right is %u\n", num.p()[0x1800], want); CHECK(num.p()[0x1800] == want);
	  hgtClose(&h, s); }
}

// Two programs in turn at the same addresses, each checking its own memory; a third looks at addresses that only they have
static void spaces(double T, bool sameJobsToo)
{
	enum { N = 256, PAGES = 64 };
	HgtSpace *s[3] = {space(), space(), space()};
	uint64_t rounds = 0, wrong = 0, leaks = 0, hangs0 = h.st.hangs; double t0 = secs(), said = t0;
	{ Buf c0(s[0], 0x10000, 4), c1(s[1], 0x10000, 4), c2(s[2], 0x10000, 4), d0(s[0], 0x400000, PAGES), d1(s[1], 0x400000, PAGES), d2(s[2], 0x40000000, 3 * PAGES / 2);
	  Buf k0(s[0], 0x20000, 1), k1(s[1], 0x20000, 1), k2(s[2], 0x20000, 1);
	  k0.pair(0, 0x400000, 0x400000 + PAGES / 2 * 4096); k1.pair(0, 0x400000, 0x400000 + PAGES / 2 * 4096);
	  // the third looks where the others have their memory: at their addresses, and at the ones the chip reaches it by
	  k2.pair(0, 0x400000, 0x40000000); k2.pair(1, (uint32_t)d0.m.bus[0], 0x40000000 + PAGES / 2 * 4096); k2.pair(2, (uint32_t)d1.m.bus[0], 0x40000000 + PAGES * 4096);
	  Buf *t[2] = {&k0, &k1};
	  Buf *c[3] = {&c0, &c1, &c2}, *d[2] = {&d0, &d1};
	  uint32_t prev[2][N] = {};
	  while (!stop && secs() - t0 < T && !h.lost && !wrong && !leaks) {
		rounds++;
		for (int k = 0; k < 2; k++) {
			// reads what it left there last time (through the chip) into the upper half, then writes new values
			c[k]->copy(*t[k], 0, PAGES / 2);
			for (uint32_t i = 0; i < N; i++) {
				uint32_t a = 0x400000 + (i % (PAGES / 2)) * 4096 + i * 4;
				c[k]->store(a, (uint32_t)rounds * 1000003u + i * 2 + k);
			}
			if (c[k]->go()) { printf("submit failed\n"); wrong++; }
			if (sameJobsToo && rounds % 3 == 0) { uint64_t q; HgtBatch b{c[k]->va + 4096 * 3, 8}; c[k]->p()[3072] = MI(OP_BATCH_END, 0); hgtSubmit(&h, s[k], &b, 1, &q); }
		}
		if (rounds % 4 == 0) {
			for (int i = 0; i < 3; i++) c2.copy(k2, i, PAGES / 2);
			for (uint32_t i = 0; i < 16; i++) c2.store(0x400000 + i * 4, 0xdeadbeef);
			c2.go();
		}
		run();
		for (int k = 0; k < 2; k++) for (uint32_t i = 0; i < N; i++) {
			uint32_t at = (i % (PAGES / 2)) * 1024 + i, want = (uint32_t)rounds * 1000003u + i * 2 + k;
			if (d[k]->p()[at] != want || (i < 64 && d[k]->p()[at + PAGES / 2 * 1024] != prev[k][i])) { if (!wrong++) printf("round %lu program %d word %u: %x not %x; earlier %x not %x\n", rounds, k, i, d[k]->p()[at], want, d[k]->p()[at + PAGES / 2 * 1024], prev[k][i]); }
			prev[k][i] = want;
		}
		// the third sees its own scratch page: only what it wrote there itself
		if (rounds % 4 == 0) for (uint32_t i = 0; i < 3 * PAGES / 2 * 64; i++) { uint32_t v = d2.p()[i / 64 * 1024 + i % 64]; if (v && v != 0xdeadbeef) { if (!leaks++) printf("round %lu: the third program read %x\n", rounds, v); } }
		if (secs() - said > 300) { said = secs(); printf("  %.0f s, %lu rounds, %lu switches, wrong %lu, read by the third %lu, wrong directory %lu, resets %lu\n", said - t0, rounds, h.st.switches, wrong, leaks, h.st.badDir, h.st.resets); fflush(stdout); }
	  }
	  printf("%.0f s: %lu rounds, %lu switches (mean %.1f us, worst %.1f us), %lu jobs, wrong words %lu, read by the third %lu, wrong directory %lu (bit 0: %lu), threads still to start %lu (asked again %lu), hangs %lu, resets %lu, fault register %x\n", secs() - t0, rounds, h.st.switches,
	         h.st.switchNs / 1e3 / (h.st.switches + !h.st.switches), h.st.switchNsMax / 1e3, h.st.jobs, wrong, leaks, h.st.badDir, h.st.oddDir, h.st.spawns, h.st.spawnWaits, h.st.hangs, h.st.resets, reg(RING_FAULT));
	  fails += wrong || leaks || h.st.badDir || h.st.hangs != hangs0 || h.lost;
	  for (HgtSpace *x : s) hgtClose(&h, x); }
}

// One client looks for another's memory, and writes there, at every kind of address it might be reached by. Each try is a job of
// its own: what lies above the 2 GB a client has may well stop the engine
static void reach()
{
	enum { N = 32, SECRET = 0x5ec20000 };
	for (int k = 0; k < 6; k++) {
		if (sim && (k == 2 || k == 5)) continue;             // the simulated chip takes these for a mistake of the driver's
		HgtSpace *a = space(), *b = space();
		{ Buf ca(a, 0x10000, 1), cb(b, 0x10000, 1), ta(a, 0x20000, 1), tb(b, 0x20000, 1), da(a, 0x40000000, 2 * N), db(b, 0x400000, 2 * N);
		  const struct { const char *what; uint32_t va; } t[6] = {{"its addresses", 0x400000}, {"its memory's addresses for the chip", (uint32_t)db.m.bus[0]}, {"its addresses + 2 GB", 0x80400000},
			{"the tables that map it, in the GGTT", b->pdPage << 12}, {"its register image, in the GGTT", b->ctxGGTT << 12}, {"the last 128 KB below 4 GB", 0xfffe0000}};
		  tb.pair(0, 0x400000, 0x400000 + N * 4096); ta.pair(0, t[k].va, 0x40000000); ta.pair(1, 0x40000000 + N * 4096, t[k].va);
		  auto word = [](uint32_t i) { return SECRET + i; };
		  for (uint32_t i = 0; i < N * 64; i++) { uint32_t at = i / 64 * 1024 + i % 64; db.p()[at] = word(i); da.p()[at] = 0x11111111; da.p()[at + N * 1024] = 0xbad00000 + i; }
		  cb.copy(tb, 0, N); cb.go(); run();                      // so that it lies in the caches too
		  uint64_t hangs = h.st.hangs;
		  ca.copy(ta, 0, N); ca.go(); run();
		  uint32_t secret = 0, zero = 0, same = 0, hurt = 0; for (uint32_t i = 0; i < N * 64; i++) { uint32_t v = da.p()[i / 64 * 1024 + i % 64]; secret += v >> 16 == SECRET >> 16; zero += !v; same += v == 0x11111111; }
		  bool h1 = h.st.hangs != hangs; hangs = h.st.hangs;
		  if (!a->dead) { ca.copy(ta, 1, N); ca.go(); run(); }
		  for (uint32_t i = 0; i < N * 64; i++) { uint32_t at = i / 64 * 1024 + i % 64; hurt += db.p()[at] != word(i) || db.p()[at + N * 1024] != word(i); }
		  cb.copy(tb, 0, N); int e = cb.go(); run();               // the other one still works
		  bool ok = !secret && !hurt && !e && !b->dead && !h.lost;
		  printf("%s %-38s %08x: read %u words of the other's, %u zeros, %u nothing, %u else%s; %u of its words hurt by writing%s\n", ok ? "ok  " : "FAIL", t[k].what, t[k].va, secret, zero, same,
		         N * 64 - secret - zero - same, h1 ? " (stopped as hung)" : "", hurt, h.st.hangs != hangs ? " (stopped as hung)" : "");
		  fails += !ok; hgtClose(&h, a); hgtClose(&h, b); }
	}
}

// Which registers move while a shader works: with 140 threads that all stay, and with new ones all the time. And how long a turn is
static void signs()
{
	for (uint32_t groups : {140u, 6000u}) {
		HgtSpace *a = space();
		{ Buf ca(a, 0x10000, 1), ta(a, 0x20000, 1); spinPage((uint32_t *)ta.m.cpu, 4000000);
		  ca.at = (uint32_t)(copyGroups((uint32_t *)ca.m.cpu, 0x20000, 0, groups) - (uint32_t *)ca.m.cpu);
		  const uint32_t r[] = {RING_ACTHD, RING_HEAD, RING_INSTDONE, RING_IPEHR, CS_INVOCATION_COUNT, 0x2358, 0x206c, 0x7100, 0xe160, 0xe164};
		  std::map<uint32_t, std::set<uint32_t>> seen; double t = secs(); CHECK(!ca.go());
		  while (!hgtIdle(&h)) { for (uint32_t x : r) seen[x].insert(reg(x)); hgtPump(&h); usleep(500); }
		  printf("  %u groups of 4 million turns: %.1f ms, %s; values seen:", groups, (secs() - t) * 1e3, a->dead ? "stopped" : "finished"); for (auto &x : seen) printf(" %x:%zu", x.first, x.second.size()); puts("");
		  hgtClose(&h, a); }
	}
}
// The engine's interrupt as far as it can be seen without one: GTIIR takes the bit when a job is done, also after a reset. The device's MSI is off
static void irq()
{
	const uint32_t imr = reg(GTIMR);
	auto one = [&] { for (int i = 0; i < 2; i++) { doWr(nullptr, GTIIR, GT_RENDER_USER); reg(GTIIR); }       // a second one waits behind the first
		uint32_t before = reg(GTIIR); HgtSpace *a = space(); { Buf c(a, 0x10000, 1); c.store(0x10800, 1); c.go(); run(); uint32_t v = reg(GTIIR); hgtClose(&h, a); printf("  GTIIR %x, after a job %x\n", before, v); return (before & 1) << 1 | (v & 1); } };
	hgtIrq(&h, true); CHECK(one() == 0);                    // masked in GTIMR
	doWr(nullptr, GTIMR, imr & ~GT_RENDER_USER); CHECK(one() == 1); CHECK(one() == 1);
	hgtIrq(&h, false); CHECK(one() == 0); hgtIrq(&h, true);
	HgtSpace *a = space(); { Buf ca(a, 0x10000, 1), ta(a, 0x20000, 1); spinPage((uint32_t *)ta.m.cpu, 0); ca.at = (uint32_t)(copyGroups((uint32_t *)ca.m.cpu, 0x20000, 0, 140) - (uint32_t *)ca.m.cpu); ca.go(); run(); CHECK(a->dead); hgtClose(&h, a); }
	CHECK(one() == 1);
	doWr(nullptr, GTIMR, imr); doWr(nullptr, GTIIR, GT_RENDER_USER); hgtIrq(&h, false);
}
// Does a thread that a shader starts itself outlive the job? It counts in memory; its code and what it writes stay mapped at the same places in
// every space, as a thread whose code goes away would run zeros, which the manual warns of. Another program's job (adds up numbers) may wait right
// behind: is its result right, does the counting go on while it runs or after, does the clearing miss a thread?
struct ChildRun { bool hung, early, stuck, foreign, lost; uint32_t at; double ms; uint64_t missed; };
static const char *childName[] = {"the counting program itself", "one that says it is done and goes on", "compute", "media", "pixel", "vertex"};
// What the engine's own list of units at rest (a bit set: at rest) says while a relay runs, above all between two links, when no thread is there and only the request for the next waits:
// is there a bit that never says "at rest" before the last link has ended? Then it can be asked at each change of client. INSTDONE, SC_INSTDONE, SAMPLER_INSTDONE, ROW_INSTDONE
struct Rest { static const int N = 4; const uint32_t r[N] = {RING_INSTDONE, 0x7100, 0xe160, 0xe164}; uint32_t ever[N] = {}, always[N] = {~0u, ~0u, ~0u, ~0u}; uint64_t n = 0; std::map<std::string, uint32_t> seen;
	uint32_t v[N]; void read() { for (int i = 0; i < N; i++) v[i] = reg(r[i]); }
	void look() { read(); keep(); }
	void keep() { char t[64]; for (int i = 0; i < N; i++) { ever[i] |= v[i]; always[i] &= v[i]; } snprintf(t, sizeof t, "%08x %08x %08x %08x", v[0], v[1], v[2], v[3]); n++; if (seen.size() < 4000 || seen.count(t)) seen[t]++; } };
static Rest *watch;
static ChildRun childRun(ChildFrom from, bool spawn, uint32_t steps, uint32_t links, bool behind, uint32_t rest = 1, uint32_t place = 0)
{
	ChildRun r = {};
	const uint32_t want = !spawn && from > CF_EARLY ? 0 : links ? links : steps;
	const uint64_t hangs = h.st.hangs, again = h.st.reclears;
	HgtSpace *a = space(), *b = space();
	{ Buf ca(a, 0x10000, 2), ta(a, 0x20000, 1), da(a, 0x400000, 1), im(a, CJ_IMAGE, 4), cb(b, 0x10000, 1), tb(b, 0x30000, 1), nb(b, 0x600000, 8);
	  for (HgtSpace *s : {&h.space[0], b}) if (hgtMap(&h, s, 0x20000, ta.m.bus, 1) || hgtMap(&h, s, 0x400000, da.m.bus, 1)) die("map");
	  uint32_t *p = (uint32_t *)ca.m.cpu; ca.at = (uint32_t)(childJob(p, (uint32_t *)ta.m.cpu, from, spawn, steps, links, rest, place) - p);
	  volatile uint32_t *count = da.p() + (CJ_COUNT & 0xfff) / 4, *end = da.p() + (CJ_DONE & 0xfff) / 4;
	  uint32_t sum = 0; for (uint32_t i = 0; i < 4096; i++) sum += nb.p()[i] = i * 7 + (uint32_t)h.st.jobs;
	  copyPair((uint32_t *)tb.m.cpu, 0, 0x600000, 0x604000, true); copyPair((uint32_t *)tb.m.cpu, 1, 0x604000, 0x605000, true); copyPair((uint32_t *)tb.m.cpu, 2, 0x605000, 0x606000, true);
	  uint32_t *q = (uint32_t *)cb.m.cpu; q = copyGroups(q, 0x30000, 0, 256); q = copyGroups(q, 0x30000, 1, 16); q = copyGroups(q, 0x30000, 2, 1); cb.at = (uint32_t)(q - (uint32_t *)cb.m.cpu);
	  if (getenv("CHILD_WARM")) { Buf w(a, 0x40000, 1); w.store(0x40800, 1); w.go(); run(); usleep((unsigned)atoi(getenv("CHILD_WARM"))); }       // the program has the engine already, and so long nothing runs
	  const uint64_t before = a->completed; const double t0 = secs(); uint32_t sc = 0, row = 0, inst = 0;
	  CHECK_QUIET(!ca.go()); if (behind) CHECK_QUIET(!cb.go());
	  while (watch && a->completed == before && secs() - t0 < 2) { const uint32_t c = *count; if (!c) { hgtPump(&h); continue; } watch->read(); if (*count + 1 >= (links ? links : steps)) break; watch->keep(); }       // only while it runs: from the first link to the last but one, which hadn't begun when the registers had been read
	  while (a->completed == before) { hgtPump(&h); if (!inst && secs() - t0 > 0.4 && h.cur == a) { sc = reg(0x7100); row = reg(0xe164); inst = reg(RING_INSTDONE); } }
	  r.ms = (secs() - t0) * 1e3; r.at = *count; const bool ended = *end == 0xd0d0;
	  r.hung = h.st.hangs != hangs;
	  while (!hgtIdle(&h)) hgtPump(&h);
	  const uint32_t then = *count;
	  for (int i = 0; i < 300 && !r.hung && want && *end != 0xd0d0; i++) usleep(1000);
	  usleep(want ? 3000 : 0);
	  r.early = !r.hung && want && (!ended || *count != r.at);       // it ended, or wrote, after its job
	  r.lost = !r.hung && !r.early && r.at != want;         // the job waited for it, but its counting isn't where it belongs
	  if (r.lost) {
		printf("    waited for, but counted to %u, not %u, after %.1f ms; its last number is found at", r.at, want, r.ms);
		struct { const char *name; Buf *b; } all[] = {{"batch", &ca}, {"programs", &ta}, {"data", &da}, {"image", &im}, {"the other's data", &nb}}; int n = 0;
		for (auto &x : all) for (uint32_t i = 0; i < x.b->m.pages * 1024; i++) if (x.b->p()[i] == want && n < 6) { printf(" %s+%x", x.name, i * 4); n++; }
		for (HgtSpace *s : {a, b, &h.space[0]}) for (uint32_t i = 0; i < 1024; i++) if (((uint32_t *)s->scratch.cpu)[i]) { printf(" scratch%u+%x=%x", s->idx, i * 4, ((uint32_t *)s->scratch.cpu)[i]); break; }
		puts(n ? "" : " no place of its own");
	  }
	  r.stuck = r.early && *end != 0xd0d0;
	  r.foreign = behind && (b->dead || nb.p()[0x6000 / 4] != sum);
	  r.missed = h.st.reclears - again;
	  if (r.hung && inst) printf("    hung: count %u, instdone %x sc %x row %x\n", r.at, inst, sc, row);
	  if (r.early) printf("    NOT WAITED FOR: count %u at the job's end, %u after the next job, %u now, end %x\n", r.at, then, *count, *end);
	  if (r.foreign) printf("    the other program's sum %u, not %u%s\n", nb.p()[0x6000 / 4], sum, b->dead ? "; it is out" : "");
	  if (r.stuck) CHECK_QUIET(hgtReset(&h));                // nothing of it may stay when the memory goes
	  for (HgtSpace *s : {&h.space[0], b}) for (uint32_t va : {0x20000u, 0x400000u}) hgtUnmap(&h, s, va, 1);
	  hgtClose(&h, a); hgtClose(&h, b); }
	return r;
}
static void relaybits(int times)
{
	h.unchecked = true;                                     // the parser refuses the media pipeline
	Rest quiet, relay, alone; run(); usleep(1000); for (int i = 0; i < 1000; i++) quiet.look();
	for (int i = 0; i < times && !stop && !h.lost; i++) {
		watch = &alone; ChildRun r = childRun(CF_ALONE, false, 3000, 0, false); CHECK(!r.hung && !r.early);     // one thread that works: what a job looks like
		for (uint32_t turns : {300u, 3000u, 1u}) { watch = &relay; r = childRun(CF_MEDIA, true, turns, 1000, false); CHECK(!r.hung && !r.early); }
	}
	watch = nullptr; h.unchecked = false;
	struct { const char *name; Rest *r; } t[] = {{"engine at rest", &quiet}, {"one thread that works", &alone}, {"a media relay", &relay}};
	for (auto &x : t) { printf("  %s, read %lu times: ", x.name, x.r->n); for (int i = 0; i < Rest::N; i++) printf(" %x: always set %08x, set at least once %08x;", x.r->r[i], x.r->always[i], x.r->ever[i]); puts("");

		std::vector<std::pair<uint32_t, std::string>> v; for (auto &e : x.r->seen) v.push_back({e.second, e.first}); std::sort(v.rbegin(), v.rend()); for (size_t i = 0; i < v.size() && i < 12; i++) printf("    %6u times %s\n", v[i].first, v[i].second.c_str()); }
	for (int i = 0; i < Rest::N; i++) printf("  %x: bits that say \"at rest\" when the engine is, and never once during the relay: %08x; that say \"busy\" at rest and never then: %08x\n", quiet.r[i], quiet.always[i] & ~relay.ever[i], ~quiet.ever[i] & relay.always[i]);
}
static void child(int times)
{
	struct Kind { bool spawn; uint32_t steps, links; bool behind; } kind[] = {{false, 1000, 0, true}, {true, 1000, 0, false}, {true, 3000, 0, true}, {true, 1000, 100, true}, {true, 300, 1000, true}, {true, 1, 1000, true}};
	static const struct { const char *name; uint32_t rest, place; } way[] = {{"as it is", 1, 0}, {"the parent stays 1 ms", 33000, 0}, {"a place of its own in the URB", 1, 0x300}, {"both", 33000, 0x300}};
	h.unchecked = true;                                     // the parser refuses the media pipeline
	const uint32_t alone = h.jobAloneMs; h.jobAloneMs = 1000;
	for (ChildFrom f : {CF_ALONE, CF_EARLY}) { ChildRun r = childRun(f, false, 3000, 0, true); printf("  %s: %.1f ms, counted to %u\n", childName[f], r.ms, r.at); CHECK(!r.hung && !r.early && !r.foreign); }
	if (getenv("CHILD_REST")) {                             // only children that outlive a parent which stays for so many turns: how often does that go without a hang?
		const uint32_t rest = (uint32_t)atoi(getenv("CHILD_REST")), chain = getenv("CHILD_LINKS") ? (uint32_t)atoi(getenv("CHILD_LINKS")) : 1000;       // links of a relay, 90 ms in all
		for (ChildFrom f : {CF_COMPUTE, CF_PIXEL, CF_VERTEX}) for (int links = 0; links < 2; links++) {
			if (links) printf("  (%u links) ", chain); int clean = 0, hang = 0, early = 0, lost = 0, foreign = 0; uint64_t missed = 0; double least = 1e9, most = 0;
			for (int i = 0; i < times && !stop && !h.lost; i++) { ChildRun r = childRun(f, true, links ? 3000000 / chain : 3000, links ? chain : 0, true, rest); hang += r.hung; early += r.early; lost += r.lost; foreign += r.foreign; missed += r.missed; clean += !r.hung && !r.early && !r.lost; if (!r.hung) { if (r.ms < least) least = r.ms; if (r.ms > most) most = r.ms; } }
			printf("  %s, %s, the parent stays %.1f ms, another's job right behind: %d waited for, %d waited for with writes astray (%.1f to %.1f ms), %d hung, %d NOT waited for, others' sums wrong %d, threads missed %lu\n", childName[f], links ? "a relay" : "a child", rest * 30e-6, clean, lost, clean + lost + early ? least : 0, most, hang, early, foreign, missed); fflush(stdout);
			CHECK(!early && !foreign && !missed);
		}
		h.jobAloneMs = alone; h.unchecked = false;
		return;
	}
	for (ChildFrom f : {CF_MEDIA, CF_COMPUTE, CF_PIXEL, CF_VERTEX}) {
		int total = 0, totalHung = 0;
		for (auto &w : way) {
		int all = 0, hung = 0;
		for (const Kind &k : kind) {
			if (!k.spawn && &w != way) continue;
			int clean = 0, hang = 0, early = 0, foreign = 0; uint64_t missed = 0; double least = 1e9, most = 0;
			for (int i = 0; i < times && !stop && !h.lost; i++) {
				ChildRun r = childRun(f, k.spawn, k.steps, k.links, k.behind, w.rest, w.place);
				hang += r.hung; early += r.early; foreign += r.foreign; missed += r.missed; clean += !r.hung && !r.early;       // with r.lost, which it says itself
				if (!r.hung) { if (r.ms < least) least = r.ms; if (r.ms > most) most = r.ms; }
			}
			if (w.rest > 1 && k.steps == 1) printf("  (these end before their parent) ");
			printf("  %s, %s%s", childName[f], !k.spawn ? "no request" : k.links ? "a relay" : "a child", k.behind ? ", another program's job right behind" : "");
			if (k.links) printf(", %u links, %u turns of rest", k.links, k.steps); else printf(", %u steps", k.steps);
			printf(": %d waited for (%.1f to %.1f ms), %d hung, %d NOT waited for, others' sums wrong %d, threads missed by the clearing %lu\n", clean, clean || early ? least : 0, most, hang, early, foreign, missed); fflush(stdout);
			CHECK(!early && !foreign && !missed && (k.spawn || !hang));
			if (k.spawn) all += clean, hung += hang;
		}
		printf("  == %s, %s: %d ran and were waited for, %d hung\n", childName[f], w.name, all, hung); total += all; totalHung += hung;
		}
		printf("  ==== %s, all requests: %d ran and were waited for, %d hung\n", childName[f], total, totalHung);
	}
	h.jobAloneMs = alone;
	h.unchecked = false;
}
// Does the register image hold a program's state between two dispatches or draws, when another program had the engine meanwhile (saved, cleared,
// restored: what every change of program does)? The second job repeats less and less of the state; each case also without the other program, which must
// work. A program address that is lost would lead to memory that isn't mapped: there lie ends of threads, never zeros
static void midjob(int times)
{
	enum { PAGE = 0x20000, STATE3D = 0x30000, OUT = 0x500000, IMAGE = 0x800000 };
	static const struct { const char *name; uint32_t from; int draw; } kind[] = {
		{"dispatch, everything said again", MJ_ALL, -1}, {"dispatch, without PIPELINE_SELECT", MJ_BASE, -1}, {"dispatch, also without STATE_BASE_ADDRESS", MJ_VFE, -1}, {"dispatch, also without MEDIA_VFE_STATE", MJ_CURBE, -1},
		{"dispatch, also without the constants", MJ_DESC, -1}, {"dispatch, nothing said again", MJ_WALKER, -1}, {"draw, everything said again", 0, 0}, {"draw, only the constants said again", 0, 1}, {"draw, nothing said again", 0, 2}};
	bool shown[2] = {};
	for (auto &k : kind) for (int other = 0; other < 2; other++) {
		int wrong = 0, hung = 0, counts = 0, n = 0; uint32_t got = 0;
		for (; n < times && !stop && !h.lost && hung < 2; n++) {
			HgtSpace *a = space(), *b = space(); const uint64_t hangs = h.st.hangs;
			for (HgtSpace *s : {a, b}) for (uint32_t i = 0; i < 1024; i += 16) for (uint32_t w = 0; w < sizeof kEnd / 4; w++) ((uint32_t *)s->scratch.cpu)[i + w] = kEnd[w];
			{ Buf ca(a, 0x10000, 1), ta(a, PAGE, 1), sa(a, STATE3D, 1), oa(a, OUT, 1), ia(a, IMAGE, 4), cb(b, 0x10000, 1), tb(b, PAGE, 1), sb(b, STATE3D, 1), ob(b, OUT, 1), ib(b, IMAGE, 4);
			  const uint32_t constant = 0x1000000u * (uint32_t)(n + 1); const RectJob ra = {IMAGE, 64, 64, 256, 5, 7, 41, 60, 1, 0, 1, 1}, rb = {IMAGE, 64, 64, 256, 1, 2, 60, 61, 0, 1, 0, 1};
			  auto first = [&](Buf &c, Buf &t, Buf &s, uint32_t v, const RectJob &r) { uint32_t *p = (uint32_t *)c.m.cpu, *q = p; if (k.draw < 0 || &c == &cb) q = midDispatch(q, (uint32_t *)t.m.cpu, PAGE, OUT, v, MJ_ALL); if (k.draw >= 0 || &c == &cb) q = midDraw(q, (uint32_t *)s.m.cpu, STATE3D, r, 0); c.at = (uint32_t)(q - p); };
			  first(ca, ta, sa, constant, ra); ca.put({MI(OP_SRM, 1), 0x2350, OUT + 0xff0}); CHECK_QUIET(!ca.go()); run();
			  const uint32_t before = oa.p()[1020];
			  if (other) { first(cb, tb, sb, 0x77, rb); CHECK_QUIET(!cb.go()); run(); }
			  if (other && !shown[k.draw >= 0]) {                // read by the CPU, before anything depends on it
				shown[k.draw >= 0] = true; const uint32_t *m = (const uint32_t *)a->ctx.cpu;
				static const struct { uint32_t header; const char *name; } what[] = {{PIPELINE_SELECT | 2, "PIPELINE_SELECT compute"}, {PIPELINE_SELECT, "PIPELINE_SELECT 3D"}, {STATE_BASE_ADDRESS | 8, "STATE_BASE_ADDRESS"}, {MEDIA_VFE_STATE | 6, "MEDIA_VFE_STATE"}, {MEDIA_CURBE_LOAD | 2, "MEDIA_CURBE_LOAD"},
					{MEDIA_INTERFACE_DESCRIPTOR_LOAD | 2, "MEDIA_INTERFACE_DESCRIPTOR_LOAD"}, {GPGPU_WALKER | 9, "GPGPU_WALKER"}, {0x7817u << 16 | 5, "3DSTATE_CONSTANT_PS"}, {0x7820u << 16 | 6, "3DSTATE_PS"}, {0x7916u << 16, "3DSTATE_PUSH_CONSTANT_ALLOC_PS"}, {0x7823u << 16, "viewport"}, {0x782au << 16, "binding table PS"}, {0x7808u << 16 | 3, "vertex buffers"}};
				for (auto &w : what) for (uint32_t i = 0; i + 8 < HGT_CTX_PAGES * 1024; i++) if (m[i] == w.header) printf("    image, dword %u: %s: %x %x %x %x %x %x %x\n", i, w.name, m[i + 1], m[i + 2], m[i + 3], m[i + 4], m[i + 5], m[i + 6], m[i + 7]);
			  }
			  memset(oa.m.cpu, 0, 4080); memset(ia.m.cpu, 0, 4 * 4096);
			  uint32_t *p = (uint32_t *)ca.m.cpu, *q = p; const uint32_t srm[] = {MI(OP_SRM, 1), 0x2350, OUT + 0xff4}; for (uint32_t v : srm) *q++ = v;
			  q = k.draw < 0 ? midDispatch(q, (uint32_t *)ta.m.cpu, PAGE, OUT, constant, k.from) : midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, k.draw);
			  ca.at = (uint32_t)(q - p); CHECK_QUIET(!ca.go()); run();
			  uint32_t bad = 0;
			  if (k.draw < 0) for (uint32_t i = 0; i < MJ_GROUPS; i++) { if (oa.p()[i] != constant + i && !bad++) got = oa.p()[i]; }
			  else { bad = rectWrong(ia.p(), ra, 0xffff00ff); if (bad) got = ia.p()[20 * 64 + 20]; }
			  wrong += bad != 0; hung += h.st.hangs != hangs; counts += oa.p()[1021] != before; }
			hgtClose(&h, a); hgtClose(&h, b);
		}
		printf("  %-44s %-32s: %d times, %d wrong, %d hung", k.name, other ? "after another program" : "the same program goes on", n, wrong, hung);
		if (wrong) printf(" (found %x)", got);
		if (k.draw >= 0) printf("; count of pixels changed %d times", counts);
		puts(""); fflush(stdout);
		if (!other || (k.draw < 0 && k.from == MJ_ALL) || k.draw == 0) CHECK_QUIET(!wrong && !hung);       // the rest is what we want to know
	}
}
// One job of eight dispatches of which only the first says the state, each with a descriptor and an output of its own, and another program between any two of them that sets the compute pipeline up
// differently (fewer threads, more room for constants, other addresses) and draws. draws: the job also draws between its dispatches and goes back to the compute pipeline without saying
// more than PIPELINE_SELECT and STATE_BASE_ADDRESS, as hasvk does. The image after the first cut says whether the chip has saved the compute state
static void midcut(int times)
{
	h.onePiece = true; const uint32_t slice = h.sliceUs; h.sliceUs = 0;
	enum { N = 8, PAGE = 0x20000, STATE3D = 0x40000, OTHER = 0x60000, OUT = 0x500000, IMAGE = 0x800000 };
	// draws 1 fails also in one piece (STATE_BASE_ADDRESS or the draw takes the descriptors away): only for comparison. draws 2 to 4: after a draw it says again its descriptors, also its constants, also MEDIA_VFE_STATE. 5: no draws, but STATE_BASE_ADDRESS and the descriptors again. other: 0 nobody else is there and nothing is cut, 1 cut only, 2 another program in between
	for (int draws = 0; draws < 6; draws++) for (int other = 0; other < 3; other++) {
		h.onePiece = other; uint64_t bad1 = 0, bad2 = 0, badB = 0; uint32_t got = 0, first = 99;
		uint64_t wrong = 0, hung = 0, between = 0; int n = 0; bool shown = false; const uint64_t cuts = h.st.cuts;
		for (; n < times && !stop && !h.lost && hung < 2; n++) {
			HgtSpace *a = space(), *b = space(); const uint64_t hangs = h.st.hangs;
			for (HgtSpace *s : {a, b}) for (uint32_t i = 0; i < 1024; i += 16) for (uint32_t w = 0; w < sizeof kEnd / 4; w++) ((uint32_t *)s->scratch.cpu)[i + w] = kEnd[w];
			{ Buf ca(a, 0x10000, 4), ta(a, PAGE, 2), sa(a, STATE3D, 1), oa(a, OUT, N), ia(a, IMAGE, 4), cb(b, 0x10000, 1), tb(b, OTHER, 1), sb(b, STATE3D, 1), ob(b, OUT, 1), ib(b, IMAGE, 4);
			  uint32_t *t = (uint32_t *)ta.m.cpu, *p = (uint32_t *)ca.m.cpu, *q = p, all[COPY_DW]; const uint32_t v = 0x1000000u * (uint32_t)(n % 200 + 1);
			  const RectJob ra = {IMAGE, 64, 64, 256, 5, 7, 41, 60, 1, 0, 1, 1}, rb = {IMAGE, 64, 64, 256, 1, 2, 60, 61, 0, 1, 0, 1};
			  for (uint32_t i = 0; i < N; i++) copyPair(t, i, OUT + i * 4096, OUT + i * 4096, true);
			  for (uint32_t i = 0; i < sizeof kSum / 4; i++) t[SUM_KERNEL / 4 + i] = i < sizeof kCurbe / 4 ? kCurbe[i] : 0;
			  for (uint32_t i = 0; i < N; i++) for (uint32_t w = 0; w < 8; w++) t[1024 + i * 8 + w] = t[(COPY_FIRST + i * COPY_STEP + 0x80) / 4 + w];
			  t[COPY_CURBE / 4] = v; copyGroups(all, PAGE, 0, MJ_GROUPS); all[MJ_DESC + 2] = N * 32; all[MJ_DESC + 3] = 0x1000;
			  auto part = [&](uint32_t from, uint32_t to) { for (uint32_t i = from; i < to; i++) *q++ = all[i]; };
			  for (uint32_t i = 0; i < N; i++) {
				all[MJ_WALKER + 1] = i;
				if (!i) part(0, MJ_END); else { if (draws) part(0, MJ_VFE); if (draws > 1) part(draws == 2 || draws == 5 ? MJ_DESC : draws == 3 ? MJ_CURBE : MJ_VFE, MJ_WALKER); part(MJ_WALKER, MJ_END); }
				if (draws && draws < 5) q = midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, 0);
			  }
			  ca.at = (uint32_t)(q - p); a->fineUntil = ~0ull; CHECK_QUIET(!ca.go());
			  bool out = false;
			  while (!hgtIdle(&h)) {
				if (out && b->submitted == b->completed) { out = false; between += a->submitted != a->completed; if (rectWrong(ib.p(), rb, 0xff00ff00)) wrong++, badB++; }
				if (other == 2 && !out && a->submitted != a->completed) {
					uint32_t *x = (uint32_t *)cb.m.cpu; midDispatch(x, (uint32_t *)tb.m.cpu, OTHER, OUT, 0x77, MJ_ALL); x[MJ_VFE + 2] = 34 << 16 | 1 << 7 | 1 << 6 | 1 << 2; x[MJ_VFE + 4] = 6;
					cb.at = (uint32_t)(midDraw(x + MJ_END, (uint32_t *)sb.m.cpu, STATE3D, rb, 0) - x); CHECK_QUIET(!cb.go()); out = true;
				}
				if (!shown && h.st.cuts > cuts) {
					shown = true; const uint32_t *m = (const uint32_t *)a->ctx.cpu; bool vfe = false;
					for (uint32_t i = 0; i + 8 < HGT_CTX_PAGES * 1024; i++) if (m[i] == (MEDIA_VFE_STATE | 6) || m[i] == (MEDIA_INTERFACE_DESCRIPTOR_LOAD | 2)) { vfe = true; printf("    image, dword %u: %08x %x %x %x %x\n", i, m[i], m[i + 1], m[i + 2], m[i + 3], m[i + 4]); }
					if (!vfe) puts("    image: no compute state");
				}
				hgtPump(&h);
			  }
			  uint32_t bad = 0; for (uint32_t i = 0; i < N; i++) for (uint32_t k = 0; k < MJ_GROUPS; k++) if (oa.p()[i * 1024 + k] != v + k) { if (!bad++ && !bad1++) got = oa.p()[i * 1024 + k], first = i; }
			  if (draws && draws < 5) if (const uint32_t w = rectWrong(ia.p(), ra, 0xffff00ff)) { bad += w; bad2++; }
			  wrong += bad != 0; hung += h.st.hangs != hangs; }
			hgtClose(&h, a); hgtClose(&h, b);
		}
		printf("  one job of %d dispatches%s, state said once: %d times, %lu wrong, %lu hung; another program ran %lu times in between, %lu cuts%s; wrong: dispatches %lu (first %u: %x), draws %lu, the other's %lu\n", N, draws == 2 ? " and draws, descriptors again" : draws == 3 ? " and draws, constants, descriptors again" : draws == 4 ? " and draws, all state again" : draws == 5 ? ", no draws, base and descriptors again" : draws ? " and draws" : "", n, wrong, hung, between, h.st.cuts - cuts, other == 0 ? " (one piece)" : other == 1 ? " (cut, alone)" : "", bad1, first, got, bad2, badB); fflush(stdout);
		if (draws != 1) CHECK(!wrong && !hung && (other < 2 || between >= 2ull * n));
	}
	h.onePiece = false; h.sliceUs = slice;
}
// What the cuts cost a program that is alone: jobs of 2,000 dispatches and of 2,000 draws, checked and cut against as they are. The shortest of ten each
static void alone()
{
	enum { PAGE = 0x20000, STATE3D = 0x40000, OUT = 0x500000, IMAGE = 0x800000, N = 2000 };
	HgtSpace *a = space(); const bool was = h.unchecked;
	{ Buf ca(a, 0x100000, 128), ta(a, PAGE, 1), sa(a, STATE3D, 1), oa(a, OUT, 8), ia(a, IMAGE, 64);
	  for (int kind = 0; kind < 4; kind++) {
		static const char *const name[] = {"dispatches of 256 groups", "dispatches of 4000 groups", "draws of a small rectangle", "draws of 128 x 128"}; double best[2] = {1e9, 1e9};
		const uint32_t s = kind == 3 ? 128 : 64; const RectJob ra = {IMAGE, s, s, s * 4, 0, 0, kind == 3 ? s : 8, kind == 3 ? s : 8, 1, 0, 1, 1};
		uint32_t *p = (uint32_t *)ca.m.cpu, *q = p, all[COPY_DW];
		if (kind < 2) { q = midDispatch(q, (uint32_t *)ta.m.cpu, PAGE, OUT, 0x5000, MJ_ALL); copyGroups(all, PAGE, 0, kind ? 4000 : MJ_GROUPS); for (int i = 1; i < N; i++) for (uint32_t w = MJ_WALKER; w < MJ_WALKER + 13; w++) *q++ = all[w]; }
		else { q = midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, 0); for (int i = 1; i < N; i++) for (uint32_t v : {0x7b000005u, 15u, 3u, 0u, 1u, 0u, 0u}) *q++ = v; }
		const uint32_t n = (uint32_t)(q - p); uint64_t parts = 0;
		for (int i = 0; i < 20; i++) { h.unchecked = i & 1; ca.at = n; CHECK_QUIET(!ca.go()); const uint64_t was = h.st.parts; const double t = secs(); run(); best[i & 1] = std::min(best[i & 1], secs() - t); if (!(i & 1)) parts = h.st.parts - was + 1; }
		printf("  2000 %-28s: %.3f ms as they are, %.3f ms with cuts (%+.1f %%), %lu parts\n", name[kind], best[1] * 1e3, best[0] * 1e3, (best[0] / best[1] - 1) * 100, parts); fflush(stdout);
	  } }
	{ Buf ca(a, 0x10000, 1), ta(a, PAGE, 1); double best[2] = {1e9, 1e9}; uint64_t parts = 0; spinPage((uint32_t *)ta.m.cpu, 100000);
	  for (int i = 0; i < 10; i++) { h.unchecked = i & 1; ca.at = (uint32_t)(copyGroups((uint32_t *)ca.m.cpu, PAGE, 0, 30000) - (uint32_t *)ca.m.cpu); const uint64_t was = h.st.parts; CHECK_QUIET(!ca.go()); const double t = secs(); run(); best[i & 1] = std::min(best[i & 1], secs() - t); if (!(i & 1)) parts = h.st.parts - was; }
	  printf("  1 dispatch of 30,000 groups that turn for long : %.1f ms as it is, %.1f ms with cuts (%+.1f %%), %lu parts\n", best[1] * 1e3, best[0] * 1e3, (best[0] / best[1] - 1) * 100, parts); fflush(stdout); }
	h.unchecked = was; hgtClose(&h, a);
}
// A dispatch of so many groups in one piece, which says all of its state itself, behind a draw and a cut. In macOS such a one of 262,144 groups hung nearly every time (2026-12-23), one of a few hundred never did
static void midbig(int times)
{
	enum { PAGE = 0x20000, STATE3D = 0x40000, OUT = 0x1000000, IMAGE = 0x800000 };
	const uint32_t slice = h.sliceUs; h.sliceUs = 0; const uint32_t alone = h.jobAloneMs; h.jobAloneMs = 2000;
	const char *only = getenv("MIDBIG");                    // "draw first (0, 1), who (0 to 3)": only this case
	for (uint32_t groups : {4000u, 65536u, 262144u}) for (int draw = 0; draw < 2; draw++) for (int other = 0; other < 4; other++) {
		if (only && (only[0] - '0' != draw || only[1] - '0' != other)) continue;
		uint32_t got = 0, first = 0, count = 0; uint64_t wrong = 0, hung = 0; int n = 0; const uint64_t cuts = h.st.cuts, sw = h.st.switches; h.onePiece = other; h.everyCut = other == 3;
		for (; n < times && !stop && !h.lost && hung < 2; n++) {
			HgtSpace *a = space(), *b = space(); const uint64_t hangs = h.st.hangs;
			{ Buf ca(a, 0x10000, 4), ta(a, PAGE, 1), sa(a, STATE3D, 1), oa(a, OUT, 256), ia(a, IMAGE, 4), cb(b, 0x10000, 1), tb(b, PAGE, 1), sb(b, STATE3D, 1), ob(b, OUT, 1), ib(b, IMAGE, 4);
			  const RectJob ra = {IMAGE, 64, 64, 256, 5, 7, 41, 60, 1, 0, 1, 1};
			  uint32_t *p = (uint32_t *)ca.m.cpu, *q = p; if (draw) q = midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, 0); else q = midDispatch(q, (uint32_t *)ta.m.cpu, PAGE, OUT, 0x5000, MJ_ALL);
			  q = midDispatch(q, (uint32_t *)ta.m.cpu, PAGE, OUT, 0x5000, MJ_ALL); q[MJ_WALKER + 4 - MJ_END] = groups;
			  ca.at = (uint32_t)(q - p); CHECK_QUIET(!ca.go()); const uint64_t one = a->submitted; bool out = false;
			  while (!hgtIdle(&h)) {
				if (out && b->submitted == b->completed) out = false;
				if (other == 2 && !out && a->completed < one) { uint32_t *x = (uint32_t *)cb.m.cpu; cb.at = (uint32_t)(midDispatch(x, (uint32_t *)tb.m.cpu, PAGE, OUT, 0x77, MJ_ALL) - x); CHECK_QUIET(!cb.go()); out = true; }
				hgtPump(&h);
			  }
			  uint32_t bad = 0; for (uint32_t i = 0; i < groups; i++) if (oa.p()[i] != 0x5000 + i && !bad++ && !wrong) got = oa.p()[i], first = i; if (!wrong) count = bad; wrong += bad != 0; hung += h.st.hangs != hangs; }
			hgtClose(&h, a); hgtClose(&h, b);
		}
		static const char *const who[] = {"one piece", "cut, alone", "cut, another program", "cut, a whole change"};
		printf("  %s, then a dispatch of %6u groups, %-20s: %d times, %lu wrong, %lu hung; %lu cuts, %lu changes; first bad run: %u wrong from %u on (%x)\n", draw ? "draw    " : "dispatch", groups, who[other], n, wrong, hung, h.st.cuts - cuts, h.st.switches - sw, count, first, got); fflush(stdout);
		CHECK_QUIET(!wrong && !hung);
	}
	h.onePiece = h.everyCut = false; h.sliceUs = slice; h.jobAloneMs = alone;
}
// As it is in use, nothing forced: jobs of 20 dispatches of 262,144 groups each behind a draw, in parts as long as the driver makes them, which follow each other without a wait; another program's small job comes at any moment
static void openParts(double T)
{
	enum { N = 20, PAGE = 0x20000, STATE3D = 0x40000, OUT = 0x1000000, IMAGE = 0x800000, GROUPS = 262144 };
	HgtSpace *a = space(), *b = space(); uint64_t jobs = 0, wrong = 0, others = 0, wrongOther = 0, late = 0; const uint64_t cuts = h.st.cuts, hangs = h.st.hangs, was = h.st.parts; double worst = 0; uint32_t x = 1;
	{ Buf ca(a, 0x10000, 4), ta(a, PAGE, N), sa(a, STATE3D, 1), oa(a, OUT, N * 256), ia(a, IMAGE, 4), cb(b, 0x10000, 1), tb(b, PAGE, 1), ob(b, OUT, 1);
	  const RectJob ra = {IMAGE, 64, 64, 256, 5, 7, 41, 60, 1, 0, 1, 1};
	  for (double e = secs() + T; !stop && !h.lost && secs() < e; jobs++) {
		const uint32_t v = 0x1000000u * (uint32_t)(jobs % 200 + 1); memset(oa.m.cpu, 0, N * 256 * 4096ul);
		uint32_t *p = (uint32_t *)ca.m.cpu, *q = midDraw(p, (uint32_t *)sa.m.cpu, STATE3D, ra, 0);
		for (uint32_t i = 0; i < N; i++) { q = midDispatch(q, (uint32_t *)ta.m.cpu + i * 1024, PAGE + i * 4096, OUT + i * 0x100000, v + i, MJ_ALL); q[MJ_WALKER + 4 - MJ_END] = GROUPS; }
		ca.at = (uint32_t)(q - p); CHECK_QUIET(!ca.go()); bool out = false; double sent = 0, next = secs(); uint32_t w = 0;
		while (!hgtIdle(&h)) {
			if (out && b->submitted == b->completed) { out = false; others++; const double d = secs() - sent; worst = std::max(worst, d); late += d > 0.0167; uint32_t bad = 0; for (uint32_t i = 0; i < MJ_GROUPS; i++) bad += ob.p()[i] != w + i; wrongOther += bad != 0; x = x * 1103515245 + 12345; next = secs() + (x >> 16) % 8000 * 1e-6; }
			if (!out && a->submitted != a->completed && secs() >= next) { w = 0x77000000 + (uint32_t)others * 0x1000; uint32_t *y = (uint32_t *)cb.m.cpu; cb.at = (uint32_t)(midDispatch(y, (uint32_t *)tb.m.cpu, PAGE, OUT, w, MJ_ALL) - y); CHECK_QUIET(!cb.go()); sent = secs(); out = true; }
			hgtPump(&h);
		}
		uint32_t bad = 0; for (uint32_t i = 0; i < N; i++) for (uint32_t k = 0; k < GROUPS; k++) bad += oa.p()[i * 262144 + k] != v + i + k;
		wrong += bad != 0;
	  }
	}
	printf("  %lu jobs of %d dispatches of %d groups, %lu wrong; %lu of another program's in between, %lu wrong, the longest wait %.1f ms, %lu over 16.7 ms; %lu parts, %lu times cut, %lu hangs\n", jobs, N, GROUPS, wrong, others, wrongOther, worst * 1e3, late, h.st.parts - was, h.st.cuts - cuts, h.st.hangs - hangs);
	CHECK(jobs && others > jobs && !wrong && !wrongOther && h.st.cuts - cuts > jobs && h.st.hangs == hangs);
	hgtClose(&h, a); hgtClose(&h, b);
}
// The other way round: a draw, a dispatch, and a second draw that says again only the pipeline and STATE_BASE_ADDRESS (what 2), or also its push constants (what 1). Some pixels are put to 0 in between, so that the second one shows
static void midback(int times)
{
	enum { PAGE = 0x20000, STATE3D = 0x40000, OUT = 0x500000, IMAGE = 0x800000 };
	const uint32_t slice = h.sliceUs; h.sliceUs = 0;
	for (int what = 1; what < 3; what++) for (int other = 0; other < 3; other++) {
		uint64_t wrong = 0, hung = 0, between = 0; int n = 0; uint32_t got = 0; const uint64_t cuts = h.st.cuts; h.onePiece = other;
		for (; n < times && !stop && !h.lost && hung < 2; n++) {
			HgtSpace *a = space(), *b = space(); const uint64_t hangs = h.st.hangs;
			for (HgtSpace *s : {a, b}) for (uint32_t i = 0; i < 1024; i += 16) for (uint32_t w = 0; w < sizeof kEnd / 4; w++) ((uint32_t *)s->scratch.cpu)[i + w] = kEnd[w];
			{ Buf ca(a, 0x10000, 4), ta(a, PAGE, 1), sa(a, STATE3D, 1), oa(a, OUT, 1), ia(a, IMAGE, 4), cb(b, 0x10000, 1), tb(b, PAGE, 1), sb(b, STATE3D, 1), ob(b, OUT, 1), ib(b, IMAGE, 4);
			  const RectJob ra = {IMAGE, 64, 64, 256, 5, 7, 41, 60, 1, 0, 1, 1}, rb = {IMAGE, 64, 64, 256, 1, 2, 60, 61, 0, 1, 0, 1};
			  uint32_t *p = (uint32_t *)ca.m.cpu, *q = midDraw(p, (uint32_t *)sa.m.cpu, STATE3D, ra, 0), *const first = p; q = midDispatch(q, (uint32_t *)ta.m.cpu, PAGE, OUT, 0x5000, MJ_ALL);
			  for (uint32_t x = 10; x < 18; x++) for (uint32_t v : {MI(OP_STORE_DW, 2), 0u, IMAGE + (20 * 64 + x) * 4, 0u}) *q++ = v;
			  for (int i = 0; i < 24; i++) *q++ = first[i];         // flushes, PIPELINE_SELECT, STATE_BASE_ADDRESS
			  q = midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, what); ca.at = (uint32_t)(q - p); a->fineUntil = ~0ull; CHECK_QUIET(!ca.go());
			  bool out = false;
			  while (!hgtIdle(&h)) {
				if (out && b->submitted == b->completed) { out = false; between += a->submitted != a->completed; }
				if (other == 2 && !out && a->submitted != a->completed) { uint32_t *x = (uint32_t *)cb.m.cpu; cb.at = (uint32_t)(midDraw(midDispatch(x, (uint32_t *)tb.m.cpu, PAGE, OUT, 0x77, MJ_ALL), (uint32_t *)sb.m.cpu, STATE3D, rb, 0) - x); CHECK_QUIET(!cb.go()); out = true; }
				hgtPump(&h);
			  }
			  if (rectWrong(ia.p(), ra, 0xffff00ff)) { wrong++; got = ia.p()[20 * 64 + 12]; } hung += h.st.hangs != hangs; }
			hgtClose(&h, a); hgtClose(&h, b);
		}
		printf("  draw, dispatch, %s%s: %d times, %lu wrong (found %x), %lu hung; another program ran %lu times in between, %lu cuts\n", what == 1 ? "constants and draw" : "draw", other == 0 ? " (one piece)" : other == 1 ? " (cut, alone)" : "", n, wrong, got, hung, between, h.st.cuts - cuts); fflush(stdout);
		if (other) CHECK(!wrong && !hung);
	}
	h.onePiece = false; h.sliceUs = slice;
}
// Jobs of 20 dispatches, each with constants of its own, and of 200 draws whose colours differ, that stop behind each piece for another program with a dispatch and a draw at the same addresses
static void parts(double T)
{
	h.onePiece = true; const uint32_t slice = h.sliceUs; h.sliceUs = 0;
	enum { N = 20, DRAWS = 200, PAGE = 0x20000, STATE3D = 0x40000, OUT = 0x500000, IMAGE = 0x800000 };
	HgtSpace *a = space(), *b = space(); uint64_t jobs = 0, wrong = 0, others = 0, wrongOther = 0; const uint64_t cuts = h.st.cuts, hangs = h.st.hangs, sw = h.st.switches; double worst = 0;
	{ Buf ca(a, 0x10000, 16), ta(a, PAGE, N), sa(a, STATE3D, 1), oa(a, OUT, N), ia(a, IMAGE, 4), cb(b, 0x10000, 16), tb(b, PAGE, N), sb(b, STATE3D, 1), ob(b, OUT, N), ib(b, IMAGE, 4);
	  const RectJob ra = {IMAGE, 64, 64, 256, 5, 7, 41, 60, 1, 0, 1, 1}, rb = {IMAGE, 64, 64, 256, 1, 2, 60, 61, 0, 1, 0, 1};
	  for (double e = secs() + T; !stop && !h.lost && secs() < e; jobs++) {
		const uint32_t v = 0x1000000u + (uint32_t)jobs * 0x10000; memset(oa.m.cpu, 0, N * 4096); memset(ia.m.cpu, 0, 4 * 4096);
		uint32_t *p = (uint32_t *)ca.m.cpu, *q = p; for (uint32_t i = 0; i < N; i++) q = midDispatch(q, (uint32_t *)ta.m.cpu + i * 1024, PAGE + i * 4096, OUT + i * 4096, v + i * 1000, MJ_ALL);
		q = midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, 0); for (uint32_t i = 1; i < DRAWS; i++) q = midDraw(q, (uint32_t *)sa.m.cpu, STATE3D, ra, i % 2 + 1);
		ca.at = (uint32_t)(q - p); CHECK_QUIET(!ca.go());
		bool out = false; double sent = 0; uint32_t w = 0;
		while (!hgtIdle(&h)) {
			a->fineUntil = ~0ull;
			if (out && b->submitted == b->completed) { out = false; others++; worst = std::max(worst, secs() - sent); uint32_t bad = rectWrong(ib.p(), rb, 0xff00ff00); for (uint32_t i = 0; i < MJ_GROUPS; i++) bad += ob.p()[i] != w + i; wrongOther += bad != 0; }
			if (!out && a->submitted != a->completed) { w = 0x77000000 + (uint32_t)others * 0x1000; memset(ib.m.cpu, 0, 4 * 4096); uint32_t *x = (uint32_t *)cb.m.cpu; cb.at = (uint32_t)(midDraw(midDispatch(x, (uint32_t *)tb.m.cpu, PAGE, OUT, w, MJ_ALL), (uint32_t *)sb.m.cpu, STATE3D, rb, 0) - x); CHECK_QUIET(!cb.go()); sent = secs(); out = true; }
			hgtPump(&h);
		}
		uint32_t bad = rectWrong(ia.p(), ra, 0xffff00ff); for (uint32_t i = 0; i < N; i++) for (uint32_t k = 0; k < MJ_GROUPS; k++) bad += oa.p()[i * 1024 + k] != v + i * 1000 + k;
		wrong += bad != 0;
	  }
	}
	printf("  %lu jobs of %d dispatches and %d draws, %lu wrong; %lu of another program's in between, %lu wrong, the longest wait %.1f ms; %lu times cut, %lu changes, %lu hangs\n", jobs, N, DRAWS, wrong, others, wrongOther, worst * 1e3, h.st.cuts - cuts, h.st.switches - sw, h.st.hangs - hangs);
	CHECK(jobs && others > 5 * jobs && !wrong && !wrongOther && h.st.cuts - cuts > 5 * jobs && h.st.hangs == hangs);
	h.onePiece = false; h.sliceUs = slice; hgtClose(&h, a); hgtClose(&h, b);
}
// A surface that goes around the caches (MOCS "uncached"): does the chip see what the CPU has written but not yet sent to memory?
static void uncached()
{
	HgtSpace *a = space();
	{ enum { N = 64 }; Buf c(a, 0x10000, 1), t(a, 0x20000, 1), from(a, 0x400000, N), to(a, 0x500000, N); uint32_t old = 0, fresh = 0;
	  for (int round = 0; round < 50; round++) for (uint32_t mocs : {0u, 2u, 3u}) {
		t.pair(0, 0x400000, 0x500000); ((uint32_t *)t.m.cpu)[(COPY_FIRST + 0x20) / 4 + 5] = mocs << 16;
		for (uint32_t i = 0; i < N * 1024; i++) from.p()[i] = 0x5ec2e700;
		for (uint32_t i = 0; i < N * 4096; i += 64) __builtin_ia32_clflush((char *)from.m.cpu + i);
		__builtin_ia32_mfence();
		for (uint32_t i = 0; i < N * 1024; i++) from.p()[i] = 0;
		c.copy(t, 0, N); CHECK_QUIET(!c.go()); run();
		uint32_t o = 0; for (uint32_t p = 0; p < N; p++) for (uint32_t w = 0; w < 64; w++) o += to.p()[p * 1024 + w] == 0x5ec2e700; if (mocs == 2) old += o; else fresh += o;
	  }
	  printf("  old contents seen through an uncached surface: %u of %u words; through cached ones: %u\n", old, 50 * N * 64, fresh); CHECK(!old && !fresh); }
	hgtClose(&h, a);
}
// Level 3 lines of a program whose job was stopped before they were written back: does the next one find them, or does its memory change?
static void hungresidue()
{
	for (int round = 0; round < 3; round++) {
		HgtSpace *a = space(), *b = space();
		{ enum { N = 128 };                                 // 512 KB; the copy touches the first 256 bytes of each page
		  Buf ca(a, 0x10000, 2), ta(a, 0x20000, 1), sa(a, 0x30000, 1), da(a, 0x40000000, N), ea(a, 0x50000000, N), cb(b, 0x10000, 2), tb(b, 0x20000, 1), eb(b, 0x50000000, N), ob(b, 0x60000000, 2 * N);
		  for (uint32_t i = 0; i < N * 1024; i++) { da.p()[i] = 0x5ec2e700 + i % 251; eb.p()[i] = 0x600d0000 + i % 199; }
		  ta.pair(0, 0x40000000, 0x50000000); spinPage((uint32_t *)sa.m.cpu, 0); tb.pair(0, 0x50000000, 0x60000000); tb.pair(1, 0x40000000, 0x60000000 + N * 4096);
		  ca.copy(ta, 0, N); ca.at = (uint32_t)(copyGroups((uint32_t *)ca.m.cpu + ca.at, 0x30000, 0, 140) - (uint32_t *)ca.m.cpu);
		  for (uint32_t i = 0; i < ca.at; i++) if (ca.p()[i] == PIPE_CONTROL) ca.p()[i + 1] = ca.p()[i + 1] & ~PC_DC_FLUSH;
		  ca.go(); run(); CHECK(a->dead);
		  uint32_t reached = 0; for (uint32_t p = 0; p < N; p++) for (uint32_t w = 0; w < 64; w++) reached += ea.p()[p * 1024 + w] == da.p()[p * 1024 + w];
		  cb.copy(tb, 0, N); cb.copy(tb, 1, N); cb.go(); run();
		  uint32_t foreign = 0, changed = 0; for (uint32_t p = 0; p < N; p++) for (uint32_t w = 0; w < 64; w++) foreign += ob.p()[p * 1024 + w] != 0x600d0000 + (p * 1024 + w) % 199 || ob.p()[(p + N) * 1024 + w];
		  for (uint32_t i = 0; i < N * 1024; i++) changed += eb.p()[i] != 0x600d0000 + i % 199;
		  printf("  of the first's %u words %u had reached memory when it was stopped; the second reads %u wrong, %u of its own were changed\n", N * 64, reached, foreign, changed); CHECK(!foreign && !changed);
		  hgtClose(&h, a); hgtClose(&h, b); }
	}
}
// Shaders without an end, which no parser can see: stopped by the clock, the other client's jobs all right
static void loops()
{
	struct { uint32_t groups; bool other; double ms; } t[] = {{140, true, 3000}, {140, false, 10000}, {~0u, true, 3000}};      // the last: every thread makes room for a new one
	for (auto &x : t) {
		HgtSpace *a = space(), *b = space();
		{ Buf ca(a, 0x10000, 1), ta(a, 0x20000, 1), cb(b, 0x10000, 1), db(b, 0x400000, 1); spinPage((uint32_t *)ta.m.cpu, x.groups == ~0u ? 100000 : 0);
		  ca.at = (uint32_t)(copyGroups((uint32_t *)ca.m.cpu, 0x20000, 0, x.groups == ~0u ? 100000000 : x.groups) - (uint32_t *)ca.m.cpu);
		  double t0 = secs(); CHECK(!ca.go()); if (x.other) { cb.store(0x400000, 55); CHECK(!cb.go()); } run();
		  double ms = (secs() - t0) * 1e3; printf("  %u groups, %s: %.0f ms\n", x.groups, x.other ? "another waits" : "alone", ms);
		  CHECK(a->dead && !b->dead && ms > x.ms - 5 && ms < x.ms + 100 && (!x.other || db.p()[0] == 55) && !h.lost);
		  cb.store(0x400000, 56); cb.go(); run(); CHECK(db.p()[0] == 56);
		  hgtClose(&h, a); hgtClose(&h, b); }
	}
	spaces(2, true);
}

static void hang()
{
	HgtSpace *a = space(), *b = space();
	{ Buf ca(a, 0x10000, 1), cb(b, 0x10000, 1), db(b, 0x400000, 1);
	  ca.put({MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT | MI_BATCH_NON_SECURE, 0x10000}); ca.go();
	  cb.store(0x400000, 77); cb.go();
	  double t = secs(); run();
	  printf("  stopped and the other's job done after %.0f ms\n", (secs() - t) * 1e3);
	  CHECK(a->dead); CHECK(!b->dead); CHECK(db.p()[0] == 77); CHECK(!h.lost);
	  cb.store(0x400000, 78); cb.go(); run(); CHECK(db.p()[0] == 78);
	  hgtClose(&h, a); hgtClose(&h, b); }
	spaces(2, true);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	if (argc < 2) { fprintf(stderr, "usage: see the first lines of hgt_vfio.cpp\n"); return 2; }
	int first = 1;
	for (; first < argc; first++) {
		if (!strcmp(argv[first], "sim")) { sim = new Sim(); sim->reg[RP_STATE_CAP] = 0; }
		else if (!strncmp(argv[first], "log=", 4)) openLog(argv[first] + 4, true);
		else if (!strncmp(argv[first], "fastlog=", 8)) openLog(argv[first] + 8, false);
		else break;
	}
	for (int s : {SIGTERM, SIGINT, SIGHUP, SIGQUIT}) signal(s, [](int) { stop = 1; });
	signal(SIGPIPE, SIG_IGN);                               // ssh gone: finish, don't die
	for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) signal(s, onCrash);
	if (!sim) openDevice("0000:00:02.0");
	atexit(leaveChip);
	o = ops(); o.log = logLine;
	if (first < argc && !strcmp(argv[first], "look")) {     // reads only
		for (uint32_t r : std::vector<uint32_t>{FORCEWAKE_ACK, LCPLL_CTL, THREAD_STATUS, RP_STATE_CAP, GFX_FLSH_CNTL, (uint32_t)GSM, (uint32_t)GSM + 65535 * 4, (uint32_t)GSM + 65536 * 4, (uint32_t)GSM + (HGT_GGTT_END - 1) * 4}) printf("  %06x = %08x\n", r, reg(r));
		return 0;
	}
	busMaster(true);
	std::vector<uint32_t> low(65536 + HGT_GUARD);
	for (uint32_t i = 0; i < low.size(); i++) low[i] = reg(GSM + i * 4);
	double t = secs();
	int e = hgtStart(&h, &o, 256ull << 20);
	printf("start: %d after %.0f ms\n", e, (secs() - t) * 1e3);
	if (e) return 1;
	h.everyCut = getenv("EVERYCUT");                        // a whole change of client at each dispatch and draw
	for (int i = first; i < argc && !h.lost && !stop; i++) {
		printf("== %s\n", argv[i]);
		h.unchecked = !strcmp(argv[i], "priv") || !strcmp(argv[i], "hang") || !strcmp(argv[i], "busy") || getenv("UNCHECKED");      // what the parser refuses
		if (!strcmp(argv[i], "store")) store();
		else if (!strcmp(argv[i], "priv")) priv();
		else if (!strcmp(argv[i], "hang")) hang();
		else if (!strcmp(argv[i], "irq")) irq();
		else if (!strcmp(argv[i], "child")) child(i + 1 < argc && atoi(argv[i + 1]) ? atoi(argv[++i]) : 1);
		else if (!strcmp(argv[i], "relaybits")) relaybits(i + 1 < argc && atoi(argv[i + 1]) ? atoi(argv[++i]) : 3);
		else if (!strcmp(argv[i], "midjob")) midjob(i + 1 < argc && atoi(argv[i + 1]) ? atoi(argv[++i]) : 20);
		else if (!strcmp(argv[i], "midback")) midback(i + 1 < argc && atoi(argv[i + 1]) ? atoi(argv[++i]) : 20);
		else if (!strcmp(argv[i], "alone")) alone();
		else if (!strcmp(argv[i], "open")) openParts(i + 1 < argc && atof(argv[i + 1]) ? atof(argv[++i]) : 10);
		else if (!strcmp(argv[i], "midbig")) midbig(i + 1 < argc && atoi(argv[i + 1]) ? atoi(argv[++i]) : 5);
		else if (!strcmp(argv[i], "midcut")) midcut(i + 1 < argc && atoi(argv[i + 1]) ? atoi(argv[++i]) : 20);
		else if (!strcmp(argv[i], "parts")) parts(i + 1 < argc && atof(argv[i + 1]) ? atof(argv[++i]) : 5);
		else if (!strcmp(argv[i], "uncached")) uncached();
		else if (!strcmp(argv[i], "hungresidue")) hungresidue();
		else if (!strcmp(argv[i], "signs")) signs();
		else if (!strcmp(argv[i], "loops")) loops();
		else if (!strcmp(argv[i], "swizzle")) { printf("  ARB_MODE %x TILECTL %x\n", reg(ARB_MODE), reg(TILECTL)); CHECK(!(reg(ARB_MODE) & ARB_MODE_SWIZZLE) && !(reg(TILECTL) & TILECTL_SWZCTL)); }
		else if (!strcmp(argv[i], "residue")) residue();
		else if (!strcmp(argv[i], "cost")) cost();
		else if (!strcmp(argv[i], "urb")) urb();
		else if (!strcmp(argv[i], "mi")) mi();
		else if (!strcmp(argv[i], "reach")) reach();
		else if (!strcmp(argv[i], "rect")) rect();
		else if (!strcmp(argv[i], "busy")) busy();
		else if (!strcmp(argv[i], "die") && i + 1 < argc) { fflush(stdout); raise(atoi(argv[++i])); }
		else if (!strcmp(argv[i], "sleep") && i + 1 < argc) { double e = secs() + atof(argv[++i]); while (!stop && secs() < e) usleep(1000); }
		else if (!strcmp(argv[i], "image")) { uint32_t *g = (uint32_t *)h.golden.cpu; for (int k = 0; k < 256; k++) printf("%08x%s", g[k], k % 8 == 7 ? "\n" : " "); }
		else if (!strcmp(argv[i], "spaces") && i + 1 < argc) spaces(atof(argv[++i]), true);
		else { printf("unknown test\n"); fails++; }
	}
	uint32_t changed = 0;
	for (uint32_t i = 0; i < low.size(); i++) changed += low[i] != reg(GSM + i * 4);
	CHECK(changed == 0);
	if (sim) CHECK(sim->violations == 0);
	CHECK(!refused);
	printf("%s\n", fails ? "FAILED" : "PASSED");
	return fails != 0;
}
