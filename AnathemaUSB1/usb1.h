// SPDX-License-Identifier: BSD-2-Clause
// Keyboards, mice and hubs on UHCI and OHCI controllers. Controller parts ported from OpenBSD's uhci.c 1.x and ohci.c 1.x
// (Copyright (c) 1998, 2004, 2005 The NetBSD Foundation, Inc., Lennart Augustsson; see uhcireg.h and ohcireg.h for the
// licence): start of the controllers, the tree of interrupt lists, port resets, how a list entry is taken out.
//
// One thread owns everything here, so there are no locks: Usb1::turn() is called again and again, waits only in
// hostSleep(), and every wait has an end in time. All memory the controller sees is one piece, given at the start.
// Whatever comes from the controller, from that memory or from a device is checked before it is used.
#pragma once
#include <stdint.h>
#include <string.h>
#include "uhcireg.h"
#include "ohcireg.h"

struct Host;
uint32_t hostRead(Host *, unsigned reg, unsigned width);
void hostWrite(Host *, unsigned reg, unsigned width, uint32_t v);
void hostSleep(Host *, unsigned ms);            // may come back earlier: an interrupt, a request, stop
uint64_t hostNow(Host *);                       // milliseconds
bool hostStopping(Host *);
void hostLog(Host *, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
bool hostBack(Host *);                          // the PCI function answers and is set up (again) for memory access

struct HidInfo {
	uint16_t vendor, product, release;
	uint8_t subclass, protocol, interface, country;
	uint32_t location;
	const char *name;
	const uint8_t *descriptor;
	unsigned descriptorBytes;
};
void *hostHidNew(Host *, const HidInfo *);      // NULL: macOS didn't take it
void hostHidReport(Host *, void *hid, const uint8_t *data, unsigned n);
void hostHidGone(Host *, void *hid);
struct OutReport { void *hid; uint8_t type, id, bytes; uint8_t data[64]; };     // type: 2 output (lights), 3 feature
bool hostNextOut(Host *, OutReport *);

#define USB1_POOL 32768                         // bytes, in one piece, below 4 GB, page aligned
enum { kPipes = 24, kDevs = 16, kHids = 16, kTree = 63, kCtlData = 4096, kPipeData = 64, kMaxReport = 256 };
enum { kUCtl = kTree, kULast, kULastTD, kUPipe, kUCtlTD = kUPipe + 3 * kPipes, kUnits = kUCtlTD + kCtlData / 8 + 4 };
enum { kErrTimeout = -1, kErrStall = -2, kErrIO = -3, kErrOdd = -4, kErrGone = -5, kErrNotTaken = -6 };        // NotTaken: macOS had no room for it

struct Unit { volatile uint32_t w[4]; uint32_t pad[4]; };       // a queue head, endpoint or transfer descriptor
struct Usb1Mem {
	uint32_t frames[1024];                  // UHCI's frame list; OHCI's HCCA is its first 256 bytes
	uint8_t ctl[kCtlData];                  // begins on a page: OHCI lets one transfer span two pages
	Unit u[kUnits];
	uint8_t setup[8];
	uint8_t data[kPipes][kPipeData];
};
static_assert(sizeof(Usb1Mem) <= USB1_POOL, "pool");

struct ReportSizes { uint8_t count; bool ids; struct { uint8_t id; uint16_t bytes; } r[32]; };

// Bytes of each input report, with the byte that names it. False: the descriptor is nonsense.
static inline bool reportSizes(const uint8_t *d, unsigned n, ReportSizes *s)
{
	uint32_t size = 0, count = 0, bits[32] = {};
	struct { uint32_t size, count; uint8_t id; } stack[4];
	unsigned depth = 0, cur = 0;
	uint8_t id = 0;
	memset(s, 0, sizeof(*s));
	s->count = 1;
	for (unsigned i = 0; i < n;) {
		uint8_t b = d[i++];
		if (b == 0xfe) { if (i >= n) return false; i += 2u + d[i]; continue; }
		unsigned len = (b & 3) == 3 ? 4 : b & 3;
		if (len > n - i) return false;
		uint32_t v = 0;
		for (unsigned k = 0; k < len; k++) v |= (uint32_t)d[i + k] << (8 * k);
		i += len;
		switch (b & 0xfc) {
		case 0x74: size = v; break;
		case 0x94: count = v; break;
		case 0xa4: if (depth == 4) return false; stack[depth].size = size; stack[depth].count = count; stack[depth++].id = id; break;
		case 0xb4: if (!depth) return false; size = stack[--depth].size; count = stack[depth].count; id = stack[depth].id; break;
		case 0x84: id = (uint8_t)v; if (!id) return false; s->ids = true; break;
		case 0x80:
			if (size > 32 || count > 8u * kMaxReport) return false;
			for (cur = 0; cur < s->count && s->r[cur].id != id; cur++) ;
			if (cur == s->count) {
				if (s->count == 32) return false;
				s->r[s->count++].id = id;
			}
			bits[cur] += size * count;
			if (bits[cur] > 8u * (kMaxReport - 1)) return false;
			break;
		}
	}
	for (cur = 0; cur < s->count; cur++) s->r[cur].bytes = bits[cur] ? (uint16_t)((bits[cur] + 7) / 8 + (s->ids ? 1 : 0)) : 0;
	return true;
}

struct Usb1 {
	struct Pipe {
		bool used, armed, isHub;
		uint8_t dev, ep, mps, node, toggle, which, errors;
		uint64_t retryAt, passed;
		void *hid;
		unsigned have;
		uint8_t asmbl[kMaxReport];
		uint8_t lastId; uint16_t lastBytes;
		ReportSizes sizes;
	};
	struct Dev {
		bool used, ls, hub;
		uint8_t parent, port, mps, depth, nports;       // parent: 0xff = the controller's own port
		uint16_t vendor, product;
		uint32_t path;
		uint32_t check;                         // hub: ports to look at
		uint8_t tries[16];
	};
	// a HID device whose controller sleeps or was reset: macOS keeps it if the same one comes back soon
	struct Parked { void *hid; uint32_t path, sum; uint16_t vendor, product; uint8_t interface; bool here; uint8_t pipe; OutReport kept[2]; bool due[2]; };        // kept: the last output and feature report, due: still to be sent

	Host *h;
	Usb1Mem *m;
	uint32_t pa;
	bool ohci, up, gone, asleep, clocked, saidOdd, again;
	uint64_t againAt;
	unsigned nports, broken;
	uint64_t recoverAt, parkedUntil, portsAt, upSince, frameAt;
	uint32_t frame;
	uint32_t rwc;
	struct { bool known; uint32_t a, b, ival, sof; } fw;     // the firmware's settings, read once: a wrong answer later must not stay
	Pipe pipe[kPipes];
	Dev dev[kDevs];
	Parked hids[kHids];
	uint8_t rootTries[16];
	uint8_t tdState[kUnits];                        // OHCI: 0 ours, 1 the controller's, 2 came back
	uint32_t reports, byClock, irqs, irqsSeen, odd, resets;

	void init(Host *host, void *mem, uint32_t phys, bool isOhci)
	{
		memset((void *)this, 0, sizeof(*this));
		h = host; m = (Usb1Mem *)mem; pa = phys; ohci = isOhci;
	}

	// ---- registers
	uint32_t r2(unsigned r) { return hostRead(h, r, 2); }
	uint32_t r4(unsigned r) { return hostRead(h, r, 4); }
	void w2(unsigned r, uint32_t v) { hostWrite(h, r, 2, v); }
	void w4(unsigned r, uint32_t v) { hostWrite(h, r, 4, v); }
	uint32_t upa(unsigned i) const { return pa + (uint32_t)__builtin_offsetof(Usb1Mem, u) + i * (uint32_t)sizeof(Unit); }
	uint32_t ctlpa() const { return pa + (uint32_t)__builtin_offsetof(Usb1Mem, ctl); }
	uint32_t setuppa() const { return pa + (uint32_t)__builtin_offsetof(Usb1Mem, setup); }
	uint32_t datapa(unsigned p) const { return pa + (uint32_t)__builtin_offsetof(Usb1Mem, data) + p * kPipeData; }
	static void order() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
	void set(unsigned i, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { Unit &x = m->u[i]; x.w[0] = a; x.w[1] = b; x.w[2] = c; x.w[3] = d; }

	// all ones never are a sensible answer of these: UHCI's command has reserved bits, OHCI's control too
	bool answers() { return ohci ? r4(OHCI_CONTROL) != 0xffffffff : r2(UHCI_CMD) != 0xffff; }
	// the same twice in a row, or all ones
	uint32_t steady(unsigned r, unsigned width)
	{
		uint32_t none = width == 1 ? 0xff : 0xffffffff, v = hostRead(h, r, width);
		for (int i = 0; i < 8; i++) {
			uint32_t w = hostRead(h, r, width);
			if (w == v && v != none) return v;
			v = w;
		}
		return none;
	}
	uint32_t frameNow() { return ohci ? r4(OHCI_FM_NUMBER) & 0xffff : r2(UHCI_FRNUM) & 0x7ff; }

	void fail(const char *why)
	{
		if (!up) return;
		up = false;
		gone = !answers();
		broken++;
		// one line for each trouble, not one for each try
		if (broken <= 1 || broken == 5) hostLog(h, "%s%s", gone ? "the controller does not answer any more" : why, broken == 5 ? ", one try every 5 seconds from now on" : ", set up anew");
		halt();
		park(8000);
		recoverAt = hostNow(h) + (broken >= 5 ? 5000 : 500u * broken);      // a try costs little, and somebody waits for his keyboard
	}

	// the controller has begun `n` more frames, so it no longer holds what was taken out of its lists
	bool framesPass(unsigned n)
	{
		uint32_t last = frameNow();
		for (uint64_t end = hostNow(h) + 30; n && hostNow(h) < end;) {
			hostSleep(h, 1);
			uint32_t f = frameNow();
			if (f != last) n--, last = f;
		}
		if (n) fail("the controller stands still");
		return !n;
	}

	void halt()
	{
		if (ohci) {
			w4(OHCI_INTERRUPT_DISABLE, OHCI_MIE | OHCI_ALL_INTRS);
			w4(OHCI_CONTROL, OHCI_HCFS_RESET | rwc);
			w4(OHCI_COMMAND_STATUS, OHCI_HCR);
		} else {
			w2(UHCI_INTR, 0);
			w2(UHCI_CMD, 0);
			for (int i = 0; i < 10 && !(r2(UHCI_STS) & UHCI_STS_HCH); i++) hostSleep(h, 1);
			w2(UHCI_CMD, UHCI_CMD_HCRESET);
		}
	}

	// One tree for both: 32 leaves, each leads over intervals of 16, 8, 4, 2 to 1 (ohci_init). Entry i belongs to level
	// log2(i + 1) from the root.
	void buildLists()
	{
		memset((void *)m, 0, sizeof(*m));
		memset(tdState, 0, sizeof(tdState));
		uint32_t q = UHCI_PTR_QH, t = UHCI_PTR_T;
		for (int i = 0; i < kTree; i++) {
			uint32_t up = i ? upa((i - 1) / 2) : 0;
			if (ohci) set(i, OHCI_ED_SKIP, 0, 0, up);
			else set(i, i ? up | q : upa(kUCtl) | q, t, 0, 0);
		}
		if (ohci) {
			set(kUCtl, OHCI_ED_SKIP, 0, 0, 0);
			for (int i = 0; i < 32; i++) m->frames[bitrev(i)] = upa(31 + i);
		} else {
			// the PIIX runs wild without an inactive transfer at the end (uhci_init)
			set(kUCtl, upa(kULast) | q, t, 0, 0);
			set(kULast, t, upa(kULastTD), 0, 0);
			set(kULastTD, t, 0, 0, 0);
			for (int i = 0; i < 1024; i++) m->frames[i] = upa(31 + bitrev(i & 31)) | q;
		}
		order();
	}
	static unsigned bitrev(unsigned i) { return (i & 1) << 4 | (i & 2) << 2 | (i & 4) | (i & 8) >> 2 | (i & 16) >> 4; }

	bool begin()
	{
		bool ok = answers() && (ohci ? beginOhci() : beginUhci());
		up = ok;
		if (!ok) { up = true; fail("the controller does not start"); return false; }
		memset(rootTries, 0, sizeof(rootTries));
		portsAt = 0;
		upSince = frameAt = hostNow(h);
		frame = frameNow();
		return true;
	}

	bool beginUhci()
	{
		if (!fw.known) fw.sof = steady(UHCI_SOF, 1);     // the firmware's tuning, lost in a reset
		if (fw.sof == 0xff || !fw.sof) fw.sof = 0x40;
		w2(UHCI_INTR, 0);
		w2(UHCI_CMD, UHCI_CMD_GRESET);
		sleepFull(50);
		w2(UHCI_CMD, 0);
		sleepFull(10);
		w2(UHCI_CMD, UHCI_CMD_HCRESET);
		int n = 0;
		while (r2(UHCI_CMD) & UHCI_CMD_HCRESET) if (n++ >= 100) return false; else hostSleep(h, 1);
		buildLists();
		hostWrite(h, UHCI_SOF, 1, fw.sof & UHCI_SOF_MASK);
		w2(UHCI_FRNUM, 0);
		w4(UHCI_FLBASEADDR, pa);
		w2(UHCI_STS, UHCI_STS_ALLINTRS);
		w2(UHCI_CMD, UHCI_CMD_MAXP | UHCI_CMD_CF | UHCI_CMD_RS);
		for (n = 0; r2(UHCI_STS) & UHCI_STS_HCH; n++) if (n >= 10) return false; else hostSleep(h, 1);
		w2(UHCI_INTR, UHCI_INTR_TOCRCIE | UHCI_INTR_IOCE | UHCI_INTR_SPIE);
		nports = 2;
		fw.known = r2(UHCI_CMD) != 0xffff;
		return fw.known;
	}

	bool beginOhci()
	{
		uint32_t ctl = r4(OHCI_CONTROL);
		if (ctl & OHCI_IR) {                            // the firmware's keyboard emulation: ask for the controller
			w4(OHCI_INTERRUPT_ENABLE, OHCI_MIE | OHCI_OC);
			w4(OHCI_COMMAND_STATUS, OHCI_OCR);
			for (int i = 0; i < 100 && (r4(OHCI_CONTROL) & OHCI_IR); i++) hostSleep(h, 1);
			ctl = r4(OHCI_CONTROL);
		}
		if (ctl == 0xffffffff) return false;
		if (!fw.known) {
			ctl = steady(OHCI_CONTROL, 4);
			fw.a = steady(OHCI_RH_DESCRIPTOR_A, 4);
			fw.b = steady(OHCI_RH_DESCRIPTOR_B, 4);
			fw.ival = OHCI_GET_IVAL(steady(OHCI_FM_INTERVAL, 4));
			if (ctl == 0xffffffff || fw.a == 0xffffffff || fw.b == 0xffffffff) return false;
			rwc = ctl & OHCI_RWC;
			if (fw.ival < 11900 || fw.ival > 12100) fw.ival = 11999;        // nobody set it, or nonsense
		}
		uint32_t a = fw.a, b = fw.b, ival = fw.ival;
		w4(OHCI_INTERRUPT_DISABLE, OHCI_MIE | OHCI_ALL_INTRS);
		w4(OHCI_CONTROL, OHCI_HCFS_RESET | rwc);
		sleepFull(50);
		buildLists();
		w4(OHCI_COMMAND_STATUS, OHCI_HCR);
		int n = 0;
		while (r4(OHCI_COMMAND_STATUS) & OHCI_HCR) if (n++ >= 10) return false; else hostSleep(h, 1);
		w4(OHCI_HCCA, pa);
		w4(OHCI_CONTROL_HEAD_ED, upa(kUCtl));
		w4(OHCI_CONTROL_CURRENT_ED, 0);
		w4(OHCI_BULK_HEAD_ED, 0);
		w4(OHCI_INTERRUPT_STATUS, OHCI_ALL_INTRS & ~OHCI_MIE);
		w4(OHCI_CONTROL, OHCI_PLE | OHCI_CLE | OHCI_RATIO_1_4 | OHCI_HCFS_OPERATIONAL | rwc);
		w4(OHCI_FM_INTERVAL, ((r4(OHCI_FM_INTERVAL) & OHCI_FIT) ^ OHCI_FIT) | OHCI_FSMPS(ival) | ival);
		w4(OHCI_PERIODIC_START, OHCI_PERIODIC(ival));
		w4(OHCI_RH_DESCRIPTOR_A, a | OHCI_NOCP);         // a chip fault needs this around the power switch (ohci_init)
		w4(OHCI_RH_STATUS, OHCI_LPSC);
		hostSleep(h, OHCI_ENABLE_POWER_DELAY);
		w4(OHCI_RH_DESCRIPTOR_A, a);
		w4(OHCI_RH_DESCRIPTOR_B, b);
		sleepFull(2 * OHCI_GET_POTPGT(a) + 5);           // half a second at the most
		nports = 0;
		for (int i = 0; i < 10 && !nports; i++) {        // the AMD756 says 0 ports at first
			hostSleep(h, OHCI_READ_DESC_DELAY);
			nports = OHCI_GET_NDP(r4(OHCI_RH_DESCRIPTOR_A));
		}
		if (!nports || nports > 15) return false;
		if ((r4(OHCI_CONTROL) & OHCI_HCFS_MASK) != OHCI_HCFS_OPERATIONAL) return false;
		w4(OHCI_INTERRUPT_ENABLE, OHCI_MIE | OHCI_WDH | OHCI_UE);
		fw.known = true;
		return true;
	}

	// a wait that has to last, whatever wakes the thread
	void sleepFull(unsigned ms)
	{
		uint64_t end = hostNow(h) + ms, now;
		while ((now = hostNow(h)) < end && !hostStopping(h)) {
			hostSleep(h, (unsigned)(end - now));
			if (up) service();
		}
	}

	// ---- the lists
	void doneQueue()
	{
		if (!ohci) return;
		uint32_t st = r4(OHCI_INTERRUPT_STATUS);
		if (st == 0xffffffff) return fail("the controller answered nothing");
		if (st & OHCI_UE) return fail("the controller reports an error it can't get over");
		if (st & OHCI_WDH) {
			volatile uint32_t *head = &m->frames[0x84 / 4];
			uint32_t v = *head & ~0xfu;
			*head = 0;
			order();
			w4(OHCI_INTERRUPT_STATUS, OHCI_WDH);
			for (unsigned n = 0; v; n++) {
				uint32_t i = (v - upa(0)) / sizeof(Unit);
				if (v < upa(0) || i >= kUnits || v != upa(i) || tdState[i] != 1 || n > kUnits) { odd++; return fail("the controller's list of finished transfers is damaged"); }
				tdState[i] = 2;
				v = m->u[i].w[2] & ~0xfu;
			}
		}
		w4(OHCI_INTERRUPT_ENABLE, OHCI_MIE);
	}

	unsigned link() const { return ohci ? 3 : 0; }          // the word that leads to the next queue head or endpoint

	void openPipe(Pipe &p, unsigned interval)
	{
		unsigned i = (unsigned)(&p - pipe), level = 0, first, best = 0, load = ~0u;
		while (level < 5 && (2u << level) <= interval) level++;
		first = (1u << level) - 1;
		for (unsigned n = first; n < 2 * first + 1; n++) {
			unsigned l = 0;
			for (auto &o : pipe) if (o.used && &o != &p && o.node == n) l++;
			if (l < load) load = l, best = n;
		}
		p.node = (uint8_t)best;
		unsigned u = kUPipe + 3 * i;
		Dev &d = dev[p.dev];
		uint32_t next = m->u[best].w[link()];
		if (ohci) {
			tdState[u + 1] = tdState[u + 2] = 0;
			set(u, (p.dev + 1u) | OHCI_ED_SET_EN(p.ep) | OHCI_ED_DIR_IN | (d.ls ? OHCI_ED_SPEED : 0) | OHCI_ED_SET_MAXP((uint32_t)p.mps), upa(u + 1), upa(u + 1), next);
		} else set(u, next, UHCI_PTR_T, 0, 0);
		p.which = 0;
		p.used = true;
		order();
		m->u[best].w[link()] = upa(u) | (ohci ? 0 : UHCI_PTR_QH);
	}

	void closePipe(Pipe &p)
	{
		if (!p.used) return;
		unsigned u = kUPipe + 3 * (unsigned)(&p - pipe), at = p.node;
		if (up) {
			if (ohci) m->u[u].w[0] = m->u[u].w[0] | OHCI_ED_SKIP; else m->u[u].w[1] = UHCI_PTR_T;
			// who points to it? our own list of pipes says so, never the memory the controller can write
			for (auto &o : pipe) {
				unsigned ou = kUPipe + 3 * (unsigned)(&o - pipe);
				if (o.used && &o != &p && o.node == p.node && (m->u[ou].w[link()] & ~0xfu) == upa(u)) at = ou;
			}
			m->u[at].w[link()] = m->u[u].w[link()];
			order();
			framesPass(2);
			if (up) doneQueue();
			if (up) tdState[u + 1] = tdState[u + 2] = 0;
		}
		p.used = p.armed = false;
	}

	void arm(Pipe &p)
	{
		unsigned i = (unsigned)(&p - pipe), u = kUPipe + 3 * i, t = u + 1 + p.which;
		Dev &d = dev[p.dev];
		if (ohci) {
			unsigned o = u + 1 + !p.which;
			if (tdState[t] == 1 || tdState[o] == 1) return;
			set(t, OHCI_TD_IN | OHCI_TD_NOCC | OHCI_TD_R | OHCI_TD_SET_DI(0) | OHCI_TD_TOGGLE_CARRY, datapa(i), upa(o), datapa(i) + p.mps - 1);
			tdState[t] = 1;
			order();
			m->u[u].w[1] = upa(o);          // the tail: from here on it is the controller's
			if (m->u[u].w[2] & OHCI_HALTED) m->u[u].w[2] = m->u[u].w[2] & ~(uint32_t)OHCI_HALTED;    // it stopped here after an error
			p.which ^= 1;
		} else {
			set(t, UHCI_PTR_T, UHCI_TD_ACTIVE | UHCI_TD_SET_ERRCNT(3) | UHCI_TD_IOC | (d.ls ? UHCI_TD_LS : 0),
			    UHCI_TD_IN(p.mps, p.ep, p.dev + 1u, p.toggle), datapa(i));
			order();
			m->u[u].w[1] = upa(t);
		}
		p.armed = true;
		p.passed = 0;
	}

	// bytes received, or an error, or kWaiting
	enum { kWaiting = -100 };
	int finished(Pipe &p)
	{
		unsigned i = (unsigned)(&p - pipe), u = kUPipe + 3 * i;
		if (ohci) {
			unsigned t = u + 1 + !p.which;
			if (tdState[t] == 1) {
				// passed over and never reported: the report was lost, and the entry can't be used again before a reset
				if ((m->u[u].w[2] & ~0xfu) == upa(t)) p.passed = 0;
				else if (!p.passed) p.passed = hostNow(h);
				else if (hostNow(h) - p.passed > 1000) fail("a finished transfer was never reported");
				return kWaiting;
			}
			tdState[t] = 0;
			uint32_t cc = OHCI_TD_GET_CC(m->u[t].w[0]), cbp = m->u[t].w[1];
			if (cc == OHCI_CC_STALL) return kErrStall;
			if (cc != OHCI_CC_NO_ERROR) return kErrIO;
			if (!cbp) return p.mps;
			if (cbp < datapa(i) || cbp - datapa(i) > p.mps) return kErrOdd;
			return (int)(cbp - datapa(i));
		}
		uint32_t s = m->u[u + 1].w[1];
		if (s & UHCI_TD_ACTIVE) {
			if ((m->u[u].w[1] & ~0xfu) != upa(u + 1)) fail("a list in memory is damaged");
			return kWaiting;
		}
		if (s & UHCI_TD_ERROR) return s & (UHCI_TD_CRCTO | UHCI_TD_BABBLE | UHCI_TD_DBUFFER | UHCI_TD_BITSTUFF) ? kErrIO : kErrStall;
		unsigned n = (s + 1) & 0x7ff;
		if (n > p.mps) return kErrOdd;
		p.toggle ^= 1;
		return (int)n;
	}

	// Setup, data, status. Bytes of data, or an error. `d` may be a device that has no address yet.
	int control(uint8_t addr, bool ls, uint8_t mps, uint8_t type, uint8_t req, uint16_t val, uint16_t idx, void *data, unsigned len, unsigned ms = 1000)
	{
		if (!up) return kErrGone;
		if (len > kCtlData) return kErrOdd;
		bool in = type & 0x80;
		uint8_t s[8] = { type, req, (uint8_t)val, (uint8_t)(val >> 8), (uint8_t)idx, (uint8_t)(idx >> 8), (uint8_t)len, (uint8_t)(len >> 8) };
		memcpy(m->setup, s, 8);
		if (in) memset(m->ctl, 0, len); else if (len) memcpy(m->ctl, data, len);
		int r = ohci ? controlOhci(addr, ls, mps, in, len, ms) : controlUhci(addr, ls, mps, in, len, ms);
		if (r > (int)len) r = kErrOdd;
		if (r > 0 && in) memcpy(data, m->ctl, (unsigned)r);
		return r;
	}

	int controlUhci(uint8_t addr, bool ls, uint8_t mps, bool in, unsigned len, unsigned ms)
	{
		unsigned n = kUCtlTD, first = n, dt = 1;
		uint32_t st = UHCI_TD_ACTIVE | UHCI_TD_SET_ERRCNT(3) | (ls ? UHCI_TD_LS : 0);
		set(n, upa(n + 1), st, UHCI_TD_SETUP(8, 0, addr), setuppa());
		n++;
		for (unsigned o = 0; o < len; o += mps, n++, dt ^= 1) {
			unsigned l = len - o < mps ? len - o : mps;
			set(n, upa(n + 1), st | (in ? UHCI_TD_SPD : 0), in ? UHCI_TD_IN(l, 0, addr, dt) : UHCI_TD_OUT(l, 0, addr, dt), ctlpa() + o);
		}
		unsigned last = n;
		bool sin = !(in && len);
		set(last, UHCI_PTR_T, st | UHCI_TD_IOC, sin ? UHCI_TD_IN(0, 0, addr, 1) : UHCI_TD_OUT(0, 0, addr, 1), 0);
		order();
		m->u[kUCtl].w[1] = upa(first);
		uint64_t end = hostNow(h) + ms;
		unsigned at = first, got = 0;
		int r = kErrTimeout;
		while (up && r == kErrTimeout) {
			uint32_t v = m->u[at].w[1];
			if (v & UHCI_TD_ACTIVE) {
				if (hostNow(h) >= end || hostStopping(h)) break;
				hostSleep(h, 1);
				service();
				continue;
			}
			unsigned want, l = (v + 1) & 0x7ff;
			if (at == first) want = 8;
			else if (at == last) want = 0;
			else want = len - (at - first - 1) * mps < mps ? len - (at - first - 1) * mps : mps;
			if (v & UHCI_TD_ERROR) r = v & (UHCI_TD_CRCTO | UHCI_TD_BABBLE | UHCI_TD_DBUFFER | UHCI_TD_BITSTUFF) ? kErrIO : kErrStall;
			else if (l > want) r = kErrOdd;
			else if (at == last) r = (int)got;
			else {
				if (at != first) got += l;
				if (at != first && l < want) {          // the device had less: go on with the status
					at = last;
					m->u[kUCtl].w[1] = upa(last);
				} else at++;
			}
		}
		if (!up) return kErrGone;
		m->u[kUCtl].w[1] = UHCI_PTR_T;
		order();
		if (r < 0 && !framesPass(2)) return kErrGone;
		return r;
	}

	int controlOhci(uint8_t addr, bool ls, uint8_t mps, bool in, unsigned len, unsigned ms)
	{
		unsigned n = kUCtlTD, first = n;
		set(n, OHCI_TD_SETUP | OHCI_TD_NOCC | OHCI_TD_TOGGLE_0, setuppa(), upa(n + 1), setuppa() + 7);
		n++;
		if (len) {
			set(n, (in ? OHCI_TD_IN : OHCI_TD_OUT) | OHCI_TD_NOCC | OHCI_TD_R | OHCI_TD_TOGGLE_1, ctlpa(), upa(n + 1), ctlpa() + len - 1);
			n++;
		}
		unsigned last = n, tail = n + 1;
		set(last, (in && len ? OHCI_TD_OUT : OHCI_TD_IN) | OHCI_TD_NOCC | OHCI_TD_TOGGLE_1, 0, upa(tail), 0);
		set(tail, 0, 0, 0, 0);
		for (unsigned i = first; i <= last; i++) tdState[i] = 1;
		m->u[kUCtl].w[2] = upa(first);
		m->u[kUCtl].w[1] = upa(tail);
		order();
		m->u[kUCtl].w[0] = addr | OHCI_ED_SET_MAXP((uint32_t)mps) | (ls ? OHCI_ED_SPEED : 0);
		order();
		w4(OHCI_COMMAND_STATUS, OHCI_CLF);
		uint64_t end = hostNow(h) + ms;
		int r = kErrTimeout;
		while (up && r == kErrTimeout) {
			for (unsigned i = first; i <= last && r == kErrTimeout; i++) {
				if (tdState[i] != 2) break;
				uint32_t cc = OHCI_TD_GET_CC(m->u[i].w[0]);
				if (cc == OHCI_CC_STALL) r = kErrStall;
				else if (cc != OHCI_CC_NO_ERROR) r = kErrIO;
				else if (i == last) {
					uint32_t cbp = len ? m->u[first + 1].w[1] : 0;
					r = !cbp ? (int)len : cbp < ctlpa() || cbp - ctlpa() > len ? kErrOdd : (int)(cbp - ctlpa());
				}
			}
			if (r != kErrTimeout || hostNow(h) >= end || hostStopping(h)) break;
			hostSleep(h, 1);
			service();
		}
		if (!up) return kErrGone;
		m->u[kUCtl].w[0] = OHCI_ED_SKIP;
		order();
		if (r < 0) {
			if (!framesPass(2)) return kErrGone;
			doneQueue();
			if (!up) return kErrGone;
		}
		m->u[kUCtl].w[2] = m->u[kUCtl].w[1] = 0;
		for (unsigned i = first; i <= last; i++) tdState[i] = 0;
		return r;
	}

	// ---- reports. Called from every wait, so keys keep coming while another device is being set up. Starts no transfer
	// on the control list and never waits.
	void service()
	{
		if (!up) return;
		bool irq = irqs != irqsSeen;
		irqsSeen = irqs;
		doneQueue();
		uint64_t now = hostNow(h);
		for (auto &p : pipe) {
			if (!up) return;
			if (!p.used) continue;
			if (!p.armed) {
				if (p.errors < 20 && now >= p.retryAt) arm(p);
				continue;
			}
			int n = finished(p);
			if (n == kWaiting) continue;
			p.armed = false;
			if (!irq && !clocked && ++byClock >= 5) {
				clocked = true;
				hostLog(h, "no interrupts arrive: looking by the clock");
			}
			if (irq) byClock = 0;
			if (n < 0) {
				p.have = 0;
				if (p.errors < 255) p.errors++;
				if (n == kErrOdd) odd++;
				// a pulled device ends its last transfer with an error; a stalled one needs a word first (mend)
				p.retryAt = n == kErrStall ? ~0ULL : now + 20u * p.errors;
				continue;
			}
			p.errors = 0;
			if (p.isHub) {
				uint32_t bits = 0;
				memcpy(&bits, m->data[&p - pipe], n > 4 ? 4u : (unsigned)n);
				dev[p.dev].check |= bits;
				p.retryAt = now + 50;           // until the change is cleared a hub says the same again and again
			} else packet(p, m->data[&p - pipe], (unsigned)n);
			if (up && p.used && now >= p.retryAt) arm(p);
		}
	}

	void packet(Pipe &p, const uint8_t *d, unsigned n)
	{
		if (n > kMaxReport - p.have) { p.have = 0; odd++; return; }
		memcpy(p.asmbl + p.have, d, n);
		p.have += n;
		if (!p.have) return;
		unsigned want = 0;
		for (unsigned i = 0; i < p.sizes.count; i++)
			if (p.sizes.r[i].id == (p.sizes.ids ? p.asmbl[0] : 0)) want = p.sizes.r[i].bytes;
		if (!want) { if (n < p.mps) p.have = 0; odd++; return; }        // a report nobody announced
		if (p.have < want && n == p.mps) return;
		unsigned len = p.have < want ? p.have : want;
		p.have = 0;
		p.lastId = p.asmbl[0]; p.lastBytes = (uint16_t)len;
		reports++;
		if (p.hid) hostHidReport(h, p.hid, p.asmbl, len);
	}

	// a key that is down when its keyboard goes silent would repeat for ever
	void letGo(Pipe &p)
	{
		if (!p.hid || !p.lastBytes) return;
		uint8_t zero[kMaxReport] = {};
		if (p.sizes.ids) zero[0] = p.lastId;
		hostHidReport(h, p.hid, zero, p.lastBytes);
		p.lastBytes = 0;
	}

	#include "usb1_dev.h"
};
