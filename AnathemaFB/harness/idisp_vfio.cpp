// SPDX-License-Identifier: MIT
// idisp on the real chip from a Linux program, without macOS.
//   c++ -std=gnu++17 -O2 -I.. idisp_vfio.cpp ../idisp.cpp ../idisp_edid.cpp ../idisp_gen9.cpp -o idisp_vfio
//   idisp_vfio read 0000:00:02.0              any driver may stay loaded: only reads registers (a write ends the program),
//                                             and compares what idisp would program for the running mode with what is there
//   idisp_vfio set 0000:00:02.0 [crc=FILE] [show=SECONDS] [WxH@HZ]...
//                                             device bound to vfio-pci: sets each mode (default: all), reads every register
//                                             back, checks the refresh rate, underruns, vblank interrupts, the pipe's
//                                             checksum (against FILE: i915's for the same picture), off and on; then shows
//                                             the picture for eyes. Ends with everything off
//   idisp_vfio cursor 0000:00:02.0 BEFORE AFTER [X Y]  the hardware cursor for 6 s with so many valid GGTT entries before
//                                             and behind its 4 pages and none elsewhere: the IOMMU's faults in the kernel
//                                             log say whether that is enough
//   idisp_vfio frozen 0000:00:02.0            the watchdog: a mode whose frame counter seems to stand still (reads of it are
//                                             faked, the clock runs: a pipe without a clock can hang the whole machine),
//                                             with and without a mode to go back to
//   idisp_vfio clock 0000:00:02.0 [TIMES]     Gen9: takes the display's own clock down and lets idisp start it from off, at every rate
//                                             the chip's fuse allows, each time with the monitor's first mode
//   idisp_vfio arm 0000:00:02.0               Gen9: would idisp turn this output off? Prints every register it looked at; only reads
//   idisp_vfio off 0000:00:02.0 [SECONDS] [TIMES]  Gen9: the firmware's picture off for so long and on again, then every register
//                                             against what it was. NO driver may be bound, also not vfio-pci (it resets the chip):
//                                             start Linux with module_blacklist=i915
//   trace as the first word                   every register access is printed BEFORE it is done, and waits for a byte on
//                                             standard input: whoever reads the output has the last access on record when the
//                                             machine hangs. "@W reg value", "@R reg" and "=value" after it, "@S step"
// The checksum registers and their use are from i915 (intel_pipe_crc.c, intel_pipe_crc_regs.h; MIT, notice in idisp.cpp).
#include "../idisp.h"
#include "testpic.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h>

static volatile uint8_t *mmio;
static bool readOnly;
static IDisp d;

[[noreturn]] static void die(const char *what) { fprintf(stderr, "%s: %s\n", what, strerror(errno)); exit(1); }
static bool trace, frozen;
static uint32_t frozenAt;
static std::map<uint32_t, uint32_t> seen;     // gen9Mode: every register read while listing
static bool listing;

// says what comes next and waits until that is recorded. Nobody there any more: no access either
static void before(const char *fmt, ...)
{
	if (!trace) return;
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
	char k;
	if (::read(0, &k, 1) != 1) _exit(3);
}

static uint32_t ioRd(void *, uint32_t r)
{
	before("@R %06x\n", r);
	uint32_t v = *(volatile uint32_t *)(mmio + r);
	if (trace) printf("=%08x\n", v);
	if (listing) seen[r] = v;
	if (frozen && r == 0x70040) return frozenAt;
	return v;
}
static void ioWr(void *, uint32_t r, uint32_t v)
{
	if (readOnly) { fprintf(stderr, "write of %08x to %06x in read mode\n", v, r); exit(1); }
	before("@W %06x %08x\n", r, v);
	*(volatile uint32_t *)(mmio + r) = v;
}
static void ioDelay(void *, uint32_t us) { usleep(us); }
static void __attribute__((format(printf, 2, 3))) ioLog(void *, const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	vprintf(f, ap);
	va_end(ap);
	puts("");
	fflush(stdout);
}

static int readMode(const std::string &sys)
{
	readOnly = true;
	int fd = open((sys + "/resource0").c_str(), O_RDONLY | O_SYNC);
	if (fd < 0) die("resource0");
	mmio = (volatile uint8_t *)mmap(nullptr, 0x200000, PROT_READ, MAP_SHARED, fd, 0);
	if (mmio == MAP_FAILED) die("mmap");
	d.io = IDIO{nullptr, ioRd, ioWr, ioDelay, ioLog};
	if (!idProbe(&d)) { puts("no pipe is running"); return 1; }
	const FBMode &m = d.fwMode;
	uint32_t hz = 0;
	bool run = idRunning(&d, &hz);
	printf("pipe %c, port %c, link %d: %ux%u, %u kHz, %u mHz by the frame counter, running %d, can set modes %d\n", 'A' + d.pipe,
	       'A' + d.ddi, d.link, m.hActive, m.vActive, m.pclkKHz, hz, run, idCanSetModes(&d));
	d.sink.hdmi = d.link == kIDHDMI;
	d.sink.maxTMDSkHz = 300000;
	IDState s;
	if (!idCompute(&d, m, IDSurface{d.fw.planeSurf, d.fw.planeStride}, &s)) { puts("idisp refuses the running mode"); return 1; }
	int bad = 0;
#define SAME(f) do { bool ok = s.f == d.fw.f; bad += !ok; printf("%-12s chip %08x  idisp %08x%s\n", #f, d.fw.f, s.f, ok ? "" : "  DIFFERENT"); } while (0)
	s.funcCtl |= 1u << 31;
	SAME(pll); SAME(clkSel); SAME(htotal); SAME(hblank); SAME(hsync); SAME(vtotal); SAME(vblank); SAME(vsync); SAME(pipesrc);
	SAME(mult); SAME(funcCtl); SAME(conf); SAME(bufCtl); SAME(trans[18]); SAME(trans[19]); SAME(planeCtl); SAME(planeStride);
	SAME(pfCtl); SAME(wmPipe); SAME(wmLP[0]); SAME(wmLP[1]); SAME(wmLP[2]); SAME(linetime); SAME(dipCtl);
	printf("%d of 24 different\n", bad);
	return bad != 0;
}

static volatile sig_atomic_t stop;
static void onSignal(int) { stop = 1; }

// ---- Gen9 off and on. What idGen9Arm looks at is the list of what must be back in the end
static int gen9Mode(const std::string &sys, bool off, int seconds, int times)
{
	readOnly = !off;
	if (off && access((sys + "/driver").c_str(), F_OK) == 0) { puts("a driver holds the graphics: nothing done"); return 2; }
	int fd = open((sys + "/resource0").c_str(), (off ? O_RDWR : O_RDONLY) | O_SYNC);
	if (fd < 0) die("resource0");
	mmio = (volatile uint8_t *)mmap(nullptr, 0x200000, off ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
	if (mmio == MAP_FAILED) die("mmap");
	d.io = IDIO{nullptr, ioRd, ioWr, ioDelay, ioLog};
	d.gen = kIDGen9;
	if (!idProbe(&d)) { puts("no pipe is running"); return 1; }
	uint32_t hz = 0;
	bool run = idRunning(&d, &hz);
	printf("pipe %c, port %c, link %d: %ux%u, %u mHz, running %d\n", 'A' + d.pipe, 'A' + d.ddi, d.link, d.fwMode.hActive, d.fwMode.vActive, hz, run);
	listing = true;
	bool armed = idGen9Arm(&d);
	listing = false;
	for (auto &e : seen) printf("reg %05x %08x\n", e.first, e.second);
	printf("armed %d\n", armed);
	if (!armed || !off) return !armed;
	int bad = 0;
	for (int i = 0; i < times && !stop; i++) {
		before("@S off %d\n", i + 1);
		if (!idSetPower(&d, false)) { puts("NOT OFF"); return 1; }
		printf("OFF %d\n", i + 1);
		for (int s = 0; s < seconds && !stop; s++) sleep(1);
		before("@S on %d\n", i + 1);
		bool on = false;
		for (int t = 0; t < 6 && !(on = idSetPower(&d, true)); t++) sleep(2);
		if (!on) { puts("STAYS DARK"); return 1; }
		run = idRunning(&d, &hz);
		int differ = 0;
		for (auto &e : seen) {
			uint32_t v = ioRd(nullptr, e.first);
			if (v == e.second) continue;
			differ++;
			printf("differs: %05x was %08x, is %08x\n", e.first, e.second, v);
		}
		printf("ON %d: running %d, %u mHz, %d of %zu registers differ\n", i + 1, run, hz, differ, seen.size());
		bad += !run || differ;
		sleep(2);
	}
	return bad != 0;
}

static void openDevice(const std::string &sys, const char *bdf, int *contOut)
{
	char link[256];
	ssize_t l = readlink((sys + "/iommu_group").c_str(), link, sizeof link - 1);
	if (l < 0) die("no IOMMU group (intel_iommu=on?)");
	link[l] = 0;
	int cont = open("/dev/vfio/vfio", O_RDWR), group = open((std::string("/dev/vfio") + strrchr(link, '/')).c_str(), O_RDWR);
	if (cont < 0 || group < 0) die("vfio");
	if (ioctl(group, VFIO_GROUP_SET_CONTAINER, &cont) || ioctl(cont, VFIO_SET_IOMMU, VFIO_TYPE1_IOMMU)) die("vfio container");
	int dev = ioctl(group, VFIO_GROUP_GET_DEVICE_FD, bdf);
	if (dev < 0) die("vfio device");
	vfio_region_info bar = {}, cfg = {};
	bar.argsz = cfg.argsz = sizeof bar;
	bar.index = VFIO_PCI_BAR0_REGION_INDEX;
	cfg.index = VFIO_PCI_CONFIG_REGION_INDEX;
	if (ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &bar) || ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &cfg)) die("regions");
	uint16_t cmd = 0;
	if (pread(dev, &cmd, 2, (off_t)cfg.offset + 4) != 2) die("config");
	cmd |= 6;                                     // memory, bus master
	if (pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4) != 2) die("config");
	mmio = (volatile uint8_t *)mmap(nullptr, bar.size, PROT_READ | PROT_WRITE, MAP_SHARED, dev, (off_t)bar.offset);
	if (mmio == MAP_FAILED) die("BAR 0");

	*contOut = cont;
}

// the pipe's checksum over one frame's pixels, once four frames in a row agree. 0: they don't
static uint32_t crc()
{
	const uint32_t P = (uint32_t)d.pipe * 0x1000, CTL = 0x60050 + P, RES = 0x60064 + P;
	if (!d.on || !idClockOn(&d)) return 0;
	ioWr(nullptr, CTL, 1u << 31 | (d.gen == kIDGen9 ? 4u << 28 : 2u << 29));      // source: behind the panel fitter; Gen9: where the planes meet
	(void)ioRd(nullptr, CTL);
	uint32_t last = 0, same = 0, frame = ioRd(nullptr, 0x70040 + P);
	for (int f = 0; f < 60 && same < 4; f++) {
		for (int t = 0; t < 500 && ioRd(nullptr, 0x70040 + P) == frame; t++) usleep(200);
		frame = ioRd(nullptr, 0x70040 + P);
		usleep(2000);
		uint32_t v = ioRd(nullptr, RES);
		same = v && v == last ? same + 1 : 0;
		last = v;
	}
	ioWr(nullptr, CTL, 0);
	return same >= 4 ? last : 0;
}

static uint32_t i915Crc(const char *file, const FBMode &m, int pic)
{
	FILE *f = file ? fopen(file, "r") : nullptr;
	char line[160];
	uint32_t w, h, ht, vt, clk, v, got = 0;
	int p;
	while (f && fgets(line, sizeof line, f))
		if (sscanf(line, "%u %ux%u %u %u pic%d %x", &clk, &w, &h, &ht, &vt, &p, &v) == 7 && w == m.hActive && h == m.vActive &&
		    p == pic && ht == (uint32_t)m.hActive + m.hBlank && vt == (uint32_t)m.vActive + m.vBlank) got = v;
	if (f) fclose(f);
	return got;
}

// what the chip holds against what was asked for
static int readBack(const IDState &s)
{
	if (!d.on || !idClockOn(&d)) { puts("  the output isn't running"); return 99; }
	const uint32_t T = (uint32_t)d.trans * 0x1000, P = (uint32_t)d.pipe * 0x1000, D = (uint32_t)d.ddi;
	struct Reg { const char *name; uint32_t reg, want, mask; };
	const Reg gen9[] = {
		{"LCPLL2", 0x46014, 1u << 31, ~0u}, {"DPLL_STATUS", 0x6C060, 0x101, 0x101}, {"CFGCR1", 0x6C040, s.pll, d.link < 2 ? ~0u : 0}, {"CFGCR2", 0x6C044, s.clkSel, d.link < 2 ? ~0u : 0},
		{"TRANS_CLK_SEL", 0x46140 + 4u * (uint32_t)d.trans, (D + 1) << 29, ~0u}, {"HTOTAL", 0x60000 + T, s.htotal, ~0u},
		{"HBLANK", 0x60004 + T, s.hblank, ~0u}, {"HSYNC", 0x60008 + T, s.hsync, ~0u}, {"VTOTAL", 0x6000C + T, s.vtotal, ~0u},
		{"VBLANK", 0x60010 + T, s.vblank, ~0u}, {"VSYNC", 0x60014 + T, s.vsync, ~0u}, {"PIPESRC", 0x6001C + P, s.pipesrc, ~0u},
		{"FUNC_CTL", 0x60400 + T, s.funcCtl | 1u << 31, ~0u}, {"CONF", 0x70008 + T, 3u << 30, ~0u}, {"BUF_CTL", 0x64000 + 0x100 * D, s.bufCtl | 1u << 31, ~1u},
		{"PLANE_CTL", 0x70180 + P, s.planeCtl, ~0u}, {"PLANE_STRIDE", 0x70188 + P, s.planeStride, ~0u}, {"PLANE_SURF", 0x7019C + P, s.planeSurf, ~0u},
		{"PLANE_LIVE", 0x701AC + P, s.planeSurf, ~0xfffu}, {"PS_CTRL", 0x68180 + P / 2, s.pfCtl, ~0u}, {"LINETIME", 0x45270 + 4u * (uint32_t)d.pipe, s.linetime, ~0u},
		{"DIP_CTL", 0x60200 + T, s.dipCtl, ~0u},
	};
	const Reg hsw[] = {
		{"PLL", 0x46040 + 0x20u * (uint32_t)d.wrpll, s.pll, ~0u}, {"PORT_CLK_SEL", 0x46100 + 4 * D, s.clkSel, ~0u},
		{"TRANS_CLK_SEL", 0x46140 + 4u * (uint32_t)d.trans, (D + 1) << 29, ~0u}, {"HTOTAL", 0x60000 + T, s.htotal, ~0u},
		{"HBLANK", 0x60004 + T, s.hblank, ~0u}, {"HSYNC", 0x60008 + T, s.hsync, ~0u}, {"VTOTAL", 0x6000C + T, s.vtotal, ~0u},
		{"VBLANK", 0x60010 + T, s.vblank, ~0u}, {"VSYNC", 0x60014 + T, s.vsync, ~0u}, {"PIPESRC", 0x6001C + P, s.pipesrc, ~0u},
		{"FUNC_CTL", 0x60400 + T, s.funcCtl | 1u << 31, ~0u}, {"CONF", 0x70008 + T, s.conf | 3u << 30, ~0u},
		{"BUF_CTL", 0x64000 + 0x100 * D, s.bufCtl | 1u << 31, ~1u}, {"BUF_TRANS", 0x64E48 + 0x60 * D, s.trans[18], ~0u},
		{"BUF_TRANS+1", 0x64E4C + 0x60 * D, s.trans[19], ~0u}, {"PLANE_CTL", 0x70180 + P, s.planeCtl, ~0u},
		{"PLANE_STRIDE", 0x70188 + P, s.planeStride, ~0u}, {"PLANE_SURF", 0x7019C + P, s.planeSurf, ~0u},
		{"PLANE_LIVE", 0x701AC + P, s.planeSurf, ~0xfffu}, {"PF_CTL", 0x68080 + P / 2, s.pfCtl, ~0u},
		{"WM_PIPE", d.pipe == 2 ? 0x45200u : 0x45100 + 4u * (uint32_t)d.pipe, s.wmPipe, ~0u}, {"WM_LP1", 0x45108, s.wmLP[0], ~0u},
		{"WM_LP2", 0x4510C, s.wmLP[1], ~0u}, {"WM_LP3", 0x45110, s.wmLP[2], ~0u}, {"LINETIME", 0x45270 + 4u * (uint32_t)d.pipe, s.linetime, ~0u},
		{"DIP_CTL", 0x60200 + T, s.dipCtl, ~0u},
	};
	const bool nine = d.gen == kIDGen9;
	int bad = 0;
	for (size_t i = 0; i < (nine ? sizeof gen9 : sizeof hsw) / sizeof(Reg); i++) {
		const Reg &e = nine ? gen9[i] : hsw[i];
		uint32_t v = ioRd(nullptr, e.reg);
		if ((v & e.mask) == (e.want & e.mask)) continue;
		printf("  %s: chip %08x, written %08x\n", e.name, v, e.want);
		bad++;
	}
	return bad;
}

// the pipe, the port and the PLLs are really off
static bool allOff(bool resting = false)           // resting: idSetPower(false). Gen9 then keeps its PLL locked and only takes the port's clock away
{
	bool off = true;
	for (uint32_t t = 0; t < 3; t++) off = off && !(ioRd(nullptr, 0x70008 + t * 0x1000) >> 30) && !(ioRd(nullptr, 0x60400 + t * 0x1000) >> 31);
	for (uint32_t p = 1; p <= 3; p++) off = off && !(ioRd(nullptr, 0x64000 + p * 0x100) >> 31);
	if (d.gen == kIDGen9) return off && (resting ? ioRd(nullptr, 0x6C05C) >> (15 + d.ddi) & 1 : !(ioRd(nullptr, 0x46014) >> 31));
	return off && !(ioRd(nullptr, 0x46040) >> 31) && !(ioRd(nullptr, 0x46060) >> 31);
}

const uint32_t GGTT = 0x8000000;
static uint8_t *fb;
static size_t bytes;
static IDGen gen;

static bool screen(int cont)                      // one screen for the largest mode, in the GGTT at 128 MB
{
	d = IDisp{};
	d.io = IDIO{nullptr, ioRd, ioWr, ioDelay, ioLog};
	d.gen = gen;
	bool warm = idProbe(&d);
	printf("%s\n", warm ? "an output is running" : "nothing is running: cold start");
	if (warm ? !idReadSink(&d) : !idColdStart(&d)) { puts("no monitor found"); return false; }
	d.cursor = true;
	FBMode m[FB_MAX_MODES];
	uint32_t n = idEdidModes(d.sink.edid, d.sink.edidLen, m, FB_MAX_MODES);
	for (uint32_t i = 0; i < n; i++) {
		size_t b = ((size_t)((m[i].hActive * 4 + 63) & ~63) * m[i].vActive + 4095) & ~(size_t)4095;
		if (b > bytes) bytes = b;
	}
	const uint64_t iova = 0x10000000;
	fb = (uint8_t *)mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
	vfio_iommu_type1_dma_map map = {};
	map.argsz = sizeof map;
	map.flags = VFIO_DMA_MAP_FLAG_READ;           // the chip only reads it
	map.vaddr = (uintptr_t)fb;
	map.iova = iova;
	map.size = bytes;
	if (fb == MAP_FAILED || ioctl(cont, VFIO_IOMMU_MAP_DMA, &map)) die("screen memory");
	const int pages = (int)(bytes / 4096), guard = 128;                    // the display engine reads over the ends
	for (int i = -guard; i < pages + guard; i++) {
		int p = i < 0 ? 0 : i < pages ? i : pages - 1;
		const uint32_t at = (uint32_t)((int)(GGTT / 4096) + i), pte = (uint32_t)(iova + (uint64_t)p * 4096) | 1;
		if (gen == kIDGen9) *(volatile uint64_t *)(mmio + 0x800000 + at * 8) = pte;
		else ioWr(nullptr, 0x200000 + at * 4, pte);
	}
	(void)ioRd(nullptr, gen == kIDGen9 ? 0x800000 + GGTT / 512 : 0x200000 + GGTT / 1024);
	ioWr(nullptr, 0x101008, 1);
	return true;
}

static void draw(int pic, const FBMode &m, uint32_t stride)
{
	for (uint32_t y = 0; y < m.vActive; y++)
		for (uint32_t x = 0; x < m.hActive; x++) {
			uint32_t c = testPixel(pic, x, y, m.hActive, m.vActive) & 0xffffff;
			memcpy(fb + (size_t)y * stride + x * 4, &c, 4);
		}
	for (size_t o = 0; o < bytes; o += 64) _mm_clflush(fb + o);
	_mm_mfence();
}

static bool underrun()
{
	if (gen != kIDGen9) return ioRd(nullptr, 0x44040) & 1u << (3 * d.pipe);
	const uint32_t P = (uint32_t)d.pipe * 0x10, was = ioRd(nullptr, 0x44408 + P);
	ioWr(nullptr, 0x44404 + P, 0x7fffffff);       // recorded from here on; no interrupt is enabled
	ioWr(nullptr, 0x44408 + P, 1u << 31);
	return was >> 31;
}

static int setModes(int cont, int n, char **want)
{
	const char *file = nullptr;
	unsigned show = 5, named = 0;
	for (int k = 0; k < n; k++) {
		if (!strncmp(want[k], "crc=", 4)) file = want[k] + 4;
		else if (!strncmp(want[k], "show=", 5)) show = (unsigned)atoi(want[k] + 5);
		else named++;
	}
	if (!screen(cont)) return 1;
	FBMode m[FB_MAX_MODES];
	uint32_t count = idEdidModes(d.sink.edid, d.sink.edidLen, m, FB_MAX_MODES);
	int bad = 0, tried = 0;
	for (uint32_t i = 0; i < count && !stop; i++) {
		char name[32];
		uint32_t hz = m[i].refreshMilliHz();
		snprintf(name, sizeof name, "%ux%u@%u", m[i].hActive, m[i].vActive, (hz + 500) / 1000);
		bool wanted = !named;
		for (int k = 0; k < n; k++) wanted = wanted || !strcmp(want[k], name);
		if (!wanted) continue;
		if (!idModeOK(&d, m[i])) { printf("%s: over the limits\n", name); continue; }
		uint32_t stride = (m[i].hActive * 4 + 63) & ~63u;
		tried++;
		before("@S mode %s\n", name);
		draw(1, m[i], stride);
		IDState s;
		if (!idCompute(&d, m[i], IDSurface{GGTT, stride}, &s) || !idSetMode(&d, &s)) { printf("%s: FAILED\n", name); bad++; continue; }
		int regs = readBack(s);
		uint32_t got = 0, vbl = 0, c1 = crc(), r1 = i915Crc(file, m[i], 1);
		idRunning(&d, &got);
		if (gen == kIDGen9) { underrun(); usleep(200000); }
		idIrqEnable(&d, true, true);              // the interrupt's status bits, polled: nothing takes the interrupt
		before("@S %s: 2000 polls of the interrupt, not listed\n", name);
		bool was = trace;
		trace = false;
		for (int t = 0; t < 2000; t++) { if (idIrq(&d) & kIDEvVblank) vbl++; usleep(1000); }
		trace = was;
		idIrqDisable(&d);
		bool under = d.underrun || underrun();
		idSetPower(&d, false);
		bool off = allOff(true);
		usleep(700000);
		bool on = idSetPower(&d, true) && idRunning(&d, nullptr);
		int regs2 = readBack(s);
		uint32_t c2 = crc();
		draw(0, m[i], stride);
		uint32_t c0 = crc(), r0 = i915Crc(file, m[i], 0);
		for (unsigned t = 0; t < show * 4 && !stop; t++) { before("@S %s: shown for %u/4 s\n", name, t); usleep(250000); }
		under = under || underrun();
		uint32_t dhz = got > hz ? got - hz : hz - got;
		bool ok = !regs && !regs2 && dhz < hz / 200 && !under && off && on && (vbl > 100 || gen == kIDGen9) && c1 && c1 == c2 && c0 && c0 != c1 &&
		          (!file || (c1 == r1 && c0 == r0));
		printf("%s: %s: registers %d and %d different, %u mHz (EDID %u), %u vblanks, underrun %d, off %d, on %d, "
		       "checksums %08x %08x %08x, i915 %08x %08x\n", name, ok ? "OK" : "BAD", regs, regs2, got, hz, vbl, under, off, on, c1, c2,
		       c0, r1, r0);
		bad += !ok;
	}
	before("@S all off\n");
	idAllOff(&d);
	printf("%d modes tried, %d bad%s, all off at the end %d\n", tried, bad, stop ? " (stopped)" : "", allOff());
	return bad || !tried || stop;
}

static int frozenMode(int cont)
{
	if (!screen(cont)) return 1;
	FBMode m[FB_MAX_MODES];
	uint32_t n = idEdidModes(d.sink.edid, d.sink.edidLen, m, FB_MAX_MODES);
	uint32_t stride = (m[0].hActive * 4 + 63) & ~63u, i = 0;
	while (i + 1 < n && m[i].hActive != 1024) i++;
	IDState good, other;
	draw(1, m[0], stride);
	if (!idCompute(&d, m[0], IDSurface{GGTT, stride}, &good) || !idCompute(&d, m[i], IDSurface{GGTT, 4096}, &other)) return 1;
	// nothing to go back to: the output must end off
	before("@S frozen counter, cold\n");
	frozen = true;
	bool set = idSetMode(&d, &other), off = allOff();
	frozen = false;
	printf("frozen counter, cold: %s, off %d\n", set ? "reported as set, BAD" : "refused", off);
	int bad = set || !off;
	// a good mode as the firmware's: it must come back by itself, with the same registers and picture. The counter runs
	// again as soon as the good mode's PLL is back
	if (!idSetMode(&d, &good)) { puts("the good mode doesn't come up"); idAllOff(&d); return 1; }
	uint32_t was = crc();
	d.fw = d.cur;
	d.fwMode = m[0];
	d.cold = false;
	before("@S frozen counter, with a mode before it\n");
	IDIO real = d.io;
	d.io.rd = [](void *c, uint32_t r) { frozen = r == 0x70040 && *(volatile uint32_t *)(mmio + 0x46040 + 0x20 * d.wrpll) != d.fw.pll; return ioRd(c, r); };
	set = idSetMode(&d, &other);
	d.io = real;
	frozen = false;
	int regs = readBack(good);
	uint32_t after = crc(), hz = 0;
	bool run = idRunning(&d, &hz);
	printf("frozen counter, with a mode before it: %s, running %d at %u mHz, %d registers different, checksums %08x %08x, underrun %d\n",
	       set ? "reported as set, BAD" : "refused", run, hz, regs, was, after, underrun());
	bad += set || !run || regs || !was || was != after || underrun();
	before("@S all off\n");
	idAllOff(&d);
	printf("watchdog: %s, all off at the end %d\n", bad ? "BAD" : "OK", allOff());
	return bad;
}

// Gen9: the display's own clock taken down in the order of Intel's Skylake PRM, vol. 12, "Un-initialize Sequence":
// well 2 and the ports', the data buffer, the PLL, well 1. Every register is printed, whatever the chip answers
static bool clockDown()
{
	auto until = [](uint32_t r, uint32_t mask, uint32_t want) {
		for (int t = 0; t < 100; t++) { if ((ioRd(nullptr, r) & mask) == want) return true; usleep(100); }
		return false;
	};
	idAllOff(&d);
	if (!allOff()) { puts("clock: something still runs, left as it is"); return false; }
	const uint32_t WELLS = 0x45404, DBUF = 0x45008, PLL = 0x46010;
	ioWr(nullptr, WELLS, ioRd(nullptr, WELLS) & ~(1u << 31 | 1u << 9 | 1u << 7 | 1u << 5 | 1u << 3));
	usleep(100);
	ioWr(nullptr, DBUF, ioRd(nullptr, DBUF) & ~(1u << 31));
	bool buf = until(DBUF, 1u << 30, 0);
	ioWr(nullptr, PLL, ioRd(nullptr, PLL) & ~(1u << 31));
	bool pll = until(PLL, 1u << 30, 0);
	printf("clock: down: PLL %08x, buffer %08x, wells %08x\n", ioRd(nullptr, PLL), ioRd(nullptr, DBUF), ioRd(nullptr, WELLS));
	ioWr(nullptr, WELLS, ioRd(nullptr, WELLS) & ~(1u << 29 | 1u << 1));
	usleep(1000);
	return buf && pll;
}

// Gen9: idisp starts the display clock from off, at each rate the chip's fuse allows, and sets the monitor's first mode with it
static int clockTest(int cont, int times)
{
	if (gen != kIDGen9) { puts("clock: Gen9 only"); return 2; }
	printf("clock: as the reset left it: PLL %08x, rate %08x, wells %08x, fuse %08x\n", ioRd(nullptr, 0x46010), ioRd(nullptr, 0x46000), ioRd(nullptr, 0x45404),
	       ioRd(nullptr, 0x51000));
	if (!screen(cont)) return 1;
	FBMode m[FB_MAX_MODES];
	if (!idEdidModes(d.sink.edid, d.sink.edidLen, m, FB_MAX_MODES)) return 1;
	const uint32_t stride = (m[0].hActive * 4 + 63) & ~63u, first = d.cdclkKHz, top[4] = {675000, 540000, 450000, 337500};
	draw(1, m[0], stride);
	int bad = 0, n = 0;
	for (int i = 0; i < times && !stop; i++)
		for (uint32_t want : {0u, 540000u, 450000u, 337500u}) {        // 0: as after a start, nothing seen before
			const uint32_t most = top[ioRd(nullptr, 0x51000) >> 23 & 3], due = want && want <= most ? want : most;
			if (stop) break;
			n++;
			before("@S clock down\n");
			if (!clockDown()) { puts("clock: NOT DOWN"); return 1; }
			d.cdclkSeen = want;
			before("@S clock up, %u asked\n", want);
			IDState s;
			bool up = idColdStart(&d), set = up && idCompute(&d, m[0], IDSurface{GGTT, stride}, &s) && idSetMode(&d, &s);
			uint32_t hz = 0;
			bool run = set && idRunning(&d, &hz);
			uint32_t pll = ioRd(nullptr, 0x46010), cd = ioRd(nullptr, 0x46000), sum = run ? crc() : 0;
			int regs = set ? readBack(s) : -1;
			bool under = run && underrun(), ok = run && sum && !regs && !under && pll >> 30 == 3 && d.cdclkKHz == due && ((cd & 0x7ff) + 2) * 500 == due;
			printf("clock: asked %u, due %u: %s: PLL %08x, rate %08x (%u kHz), %ux%u at %u mHz, checksum %08x, %d registers different, underrun %d\n", want, due,
			       ok ? "OK" : "BAD", pll, cd, d.cdclkKHz, m[0].hActive, m[0].vActive, hz, sum, regs, under);
			bad += !ok;
		}
	before("@S all off\n");
	idAllOff(&d);
	printf("clock: %d starts from off, %d bad, the firmware's rate was %u kHz, all off at the end %d\n", n, bad, first, allOff());
	return bad || !n || stop;
}

static double uptime()
{
	timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static int cursorTest(int cont, int before, int after, int x, int y)
{
	if (!screen(cont)) return 1;
	// everything the screen doesn't use leads nowhere: what an earlier run left valid would hide a fault
	for (uint32_t i = 0; i < 0x10000; i++) if (i < 0x8000 - 128 || i >= 0x8000 + bytes / 4096 + 128) ioWr(nullptr, 0x200000 + i * 4, 0xf0000001);
	FBMode m[FB_MAX_MODES];
	idEdidModes(d.sink.edid, d.sink.edidLen, m, FB_MAX_MODES);
	uint32_t stride = (m[0].hActive * 4 + 63) & ~63u;
	IDState s;
	draw(0, m[0], stride);
	if (!idCompute(&d, m[0], IDSurface{GGTT, stride}, &s) || !idSetMode(&d, &s)) return 1;
	const uint32_t base = 0xFF00000;             // its picture: the screen's first pages
	for (int i = -before; i < 4 + after; i++) ioWr(nullptr, 0x200000 + (uint32_t)((int)(base / 4096) + i) * 4, (uint32_t)(0x10000000 + (i & 3) * 4096) | 1);
	ioWr(nullptr, 0x101008, 1);
	uint32_t P = (uint32_t)d.pipe * 0x1000;
	printf("T0 %.2f\n", uptime());
	sleep(4);
	printf("T1 %.2f cursor on at %d,%d, %d valid entries before it, %d behind\n", uptime(), x, y, before, after);
	ioWr(nullptr, 0x70080 + P, 0x27);
	auto pos = [](int v) { return v < 0 ? 0x8000u | (uint32_t)-v : (uint32_t)v; };
	ioWr(nullptr, 0x70088 + P, pos(y) << 16 | pos(x));
	ioWr(nullptr, 0x70084 + P, base);
	sleep(6);
	printf("T2 %.2f cursor off, underrun %d\n", uptime(), underrun());
	idAllOff(&d);
	return 0;
}

int main(int c, char **v)
{
	if (c > 1 && !strcmp(v[1], "trace")) { trace = true; c--; v++; }
	bool read = c > 2 && !strcmp(v[1], "read"), set = c > 2 && !strcmp(v[1], "set"), ice = c > 2 && !strcmp(v[1], "frozen"),
	     cur = c > 4 && !strcmp(v[1], "cursor"), clk = c > 2 && !strcmp(v[1], "clock");
	if (c > 2 && (!strcmp(v[1], "arm") || !strcmp(v[1], "off"))) {
		setvbuf(stdout, nullptr, _IOLBF, 0);
		for (int s : {SIGINT, SIGTERM, SIGHUP}) signal(s, onSignal);      // the picture comes back first
		int sec = c > 3 ? atoi(v[3]) : 3, times = c > 4 ? atoi(v[4]) : 1;
		return gen9Mode(std::string("/sys/bus/pci/devices/") + v[2], v[1][0] == 'o', sec, times);
	}
	if (!read && !set && !ice && !cur && !clk) { fprintf(stderr, "usage: idisp_vfio [trace] read|set|frozen|clock BDF [crc=FILE] [show=S] [WxH@HZ]...\n       idisp_vfio [trace] arm|off BDF [SECONDS] [TIMES]\n"); return 2; }
	setvbuf(stdout, nullptr, _IOLBF, 0);
	std::string sys = std::string("/sys/bus/pci/devices/") + v[2];
	if (read) return readMode(sys);
	// ended early: the mode set in progress is finished, then everything goes off
	for (int s : {SIGINT, SIGTERM, SIGHUP, SIGALRM}) signal(s, onSignal);
	alarm(600);
	int cont;
	before("@S open the device (vfio resets it)\n");
	openDevice(sys, v[2], &cont);
	unsigned id = 0;
	if (FILE *f = fopen((sys + "/device").c_str(), "r")) { if (fscanf(f, "%x", &id) != 1) id = 0; fclose(f); }
	gen = id >> 8 == 0x19 || id >> 8 == 0x59 || id >> 8 == 0x3e || id >> 8 == 0x9b ? kIDGen9 : kIDHaswell;
	int rc = cur ? cursorTest(cont, atoi(v[3]), atoi(v[4]), c > 6 ? atoi(v[5]) : 300, c > 6 ? atoi(v[6]) : 300) : ice ? frozenMode(cont) : clk ? clockTest(cont, c > 3 ? atoi(v[3]) : 1) : setModes(cont, c - 3, v + 3);
	before("@S exit\n");
	return rc;
}
