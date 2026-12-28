// SPDX-License-Identifier: MIT
// Made-up UHCI and OHCI controllers that walk the lists in memory as the specifications say, with made-up devices behind
// them. Time stands still but for hostSleep(): each millisecond is one frame. Strict: a wrong address ends the test.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <deque>
#include <string>
#include <vector>
#include <map>
#include "../usb1.h"
typedef std::vector<uint8_t> Bytes;
#define DIE(...) do { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fflush(stdout); abort(); } while (0)
#define CHECK(c) do { if (!(c)) DIE("%s", #c); } while (0)

enum { ACK = 0, NAK = -1, STALL = -2, NONE = -3, BABBLE = -4 };
struct FakeDev {
	std::string kind;
	bool ls = false, enabled = false, plugged = true;
	uint8_t addr = 0, newAddr = 0, config = 0, led = 0xff, mps0 = 8;
	uint16_t vid = 0x1234, pid = 1;
	Bytes dev, conf, rep, hubd, text;
	std::deque<Bytes> in;                           // reports waiting
	uint8_t tog = 0, epmps = 8;
	Bytes setup, answer; size_t at = 0; bool stall0 = false, stallIn = false, answered = false;
	int resets = 0, mute = 0, setups = 0;           // mute: 1 nothing at all, 2 control only, 3 reports only
	bool endless = false, garbage = false, stallSetIdle = true;
	FakeDev *kid[16] = {}; uint16_t pst[16] = {}, pch[16] = {}; int presetEnd[16] = {};
	unsigned hubPorts = 0;
	int now = 0;

	static FakeDev *make(const std::string &k, bool slow)
	{
		FakeDev *d = new FakeDev; d->kind = k; d->ls = slow;
		d->pid = k == "kbd" ? 1 : k == "mouse" ? 2 : k == "hub" ? 3 : k == "stick" ? 4 : 5;
		static const uint8_t kbd[] = { 5,1,9,6,0xa1,1,5,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,0x95,1,0x75,8,0x81,1,
			0x95,5,0x75,1,5,8,0x19,1,0x29,5,0x91,2,0x95,1,0x75,3,0x91,1,0x95,6,0x75,8,0x15,0,0x25,0x65,5,7,0x19,0,0x29,0x65,0x81,0,0xc0 };
		static const uint8_t mouse[] = { 5,1,9,2,0xa1,1,0x85,3,9,1,0xa1,0,5,9,0x19,1,0x29,5,0x15,0,0x25,1,0x95,5,0x75,1,0x81,2,0x95,1,0x75,3,0x81,1,
			5,1,9,0x30,9,0x31,0x16,1,0x80,0x26,0xff,0x7f,0x75,16,0x95,4,0x81,6,0xc0,0xc0 };        // id 3, 10 bytes: two packets
		if (k == "kbd") d->rep = Bytes(kbd, kbd + sizeof(kbd)); else d->rep = Bytes(mouse, mouse + sizeof(mouse));
		if (k == "hub") { d->hubPorts = 4; d->ls = false; d->hubd = { 9, 0x29, 4, 0, 0, 10, 0, 0, 0xff }; d->epmps = 1; }
		d->build();
		return d;
	}
	void build()
	{
		uint8_t cls = kind == "hub" ? 9 : 0;
		dev = { 18, 1, 0x10, 1, cls, 0, 0, mps0, (uint8_t)vid, (uint8_t)(vid >> 8), (uint8_t)pid, (uint8_t)(pid >> 8), 0, 1, 0, 1, 0, 1 };
		uint8_t ic = kind == "hub" ? 9 : kind == "stick" ? 8 : 3;
		conf = { 9, 2, 0, 0, 1, 1, 0, 0xa0, 50, 9, 4, 0, 0, 1, ic, 1, (uint8_t)(kind == "kbd" ? 1 : 2), 0 };
		if (ic == 3) for (uint8_t b : { 9, 0x21, 0x10, 1, 0, 1, 0x22, (int)(rep.size() & 0xff), (int)(rep.size() >> 8) }) conf.push_back(b);
		for (uint8_t b : { 7, 5, 0x81, ic == 8 ? 2 : 3, (int)epmps, 0, 10 }) conf.push_back(b);
		conf[2] = (uint8_t)conf.size();
	}
	void reset() { addr = newAddr = config = 0; if (led != 0xff) led = 0; tog = 0; resets++; setup.clear(); stall0 = stallIn = false; for (auto &p : pst) p &= 0x100; for (auto *k : kid) if (k) k->enabled = false; }
	void plug(unsigned p, FakeDev *k) { kid[p] = k; k->enabled = false; if (pst[p] & 0x100) { pst[p] |= 1 | (k->ls ? 0x200 : 0); pch[p] |= 1; } }
	void unplug(unsigned p) { kid[p] = NULL; if (pst[p] & 1) pch[p] |= 1; pst[p] &= 0x100; }
	FakeDev *find(uint8_t a)
	{
		if (!enabled) return NULL;
		if (addr == a) return this;
		for (unsigned i = 1; i <= hubPorts; i++) if (kid[i] && (pst[i] & 2) && config) if (FakeDev *f = kid[i]->find(a)) return f;
		return NULL;
	}
	void tick(int t)
	{
		now = t;
		for (unsigned i = 1; i <= hubPorts; i++) {
			if (presetEnd[i] && t >= presetEnd[i]) { presetEnd[i] = 0; pst[i] &= ~0x10; if (kid[i]) { pst[i] |= 2; kid[i]->enabled = true; kid[i]->reset(); } pch[i] |= 0x10; }
			if (kid[i]) kid[i]->tick(t);
		}
	}
	void request()
	{
		uint8_t t = setup[0], r = setup[1]; unsigned v = setup[2] | setup[3] << 8, i = setup[4] | setup[5] << 8, len = setup[6] | setup[7] << 8;
		answer.clear(); at = 0; stall0 = false; answered = false;
		if (t == 0x80 && r == 6) { if (v >> 8 == 1) answer = dev; else if (v >> 8 == 2) answer = conf; else if (v >> 8 == 3 && (v & 255) == 1 && text.size()) answer = text; else stall0 = true; }
		else if (t == 0x81 && r == 6 && v == 0x2200 && kind != "hub") answer = rep;
		else if (t == 0 && r == 5) newAddr = (uint8_t)v;
		else if (t == 0 && r == 9) { config = (uint8_t)v; tog = 0; }
		else if (t == 0x21 && r == 0x0a) stall0 = stallSetIdle;
		else if (t == 0x21 && r == 0x0b) ;
		else if (t == 0x21 && r == 9) ;
		else if (t == 2 && r == 1 && i == 0x81) { stallIn = false; tog = 0; }
		else if (kind == "hub" && t == 0xa0 && r == 6) answer = hubd;
		else if (kind == "hub" && t == 0xa3 && r == 0 && i && i <= hubPorts) answer = { (uint8_t)pst[i], (uint8_t)(pst[i] >> 8), (uint8_t)pch[i], (uint8_t)(pch[i] >> 8) };
		else if (kind == "hub" && t == 0x23 && r == 3 && i && i <= hubPorts) {
			if (v == 8) { pst[i] |= 0x100; if (kid[i]) { pst[i] |= 1 | (kid[i]->ls ? 0x200 : 0); pch[i] |= 1; } }
			else if (v == 4) { pst[i] |= 0x10; presetEnd[i] = now + 15; } else stall0 = true;
		} else if (kind == "hub" && t == 0x23 && r == 1 && i && i <= hubPorts) {
			if (v == 1) { pst[i] &= ~2; if (kid[i]) kid[i]->enabled = false; } else if (v >= 16) pch[i] &= ~(1 << (v - 16)); else stall0 = true;
		} else stall0 = true;
		if (garbage) { answer.resize(len); for (auto &b : answer) b = (uint8_t)rand(); stall0 = false; }
		if (endless) { while (answer.size() && answer.size() < len) answer.push_back(answer[answer.size() % 7]); }
		if (answer.size() > len) answer.resize(len);
	}
	int setupPkt(const uint8_t *d) { if (mute == 1 || mute == 2) return NONE; setups++; setup.assign(d, d + 8); request(); return ACK; }
	Bytes outData;
	int out(const uint8_t *d, unsigned n)
	{
		if (mute == 1 || mute == 2) return NONE;
		if (stall0) return STALL;
		outData.assign(d, d + n);
		if (n && setup.size() && setup[1] == 9 && setup[0] == 0x21) led = d[0];
		return ACK;
	}
	int inPkt(uint8_t ep, unsigned max, uint8_t *d, uint8_t *toggle)
	{
		if (mute == 1 || (mute == 2 && !ep) || (mute == 3 && ep)) return NONE;
		if (!ep) {
			if (stall0) return STALL;
			if (setup.empty()) return NONE;
			unsigned n = (unsigned)(answer.size() - at) < mps0 ? (unsigned)(answer.size() - at) : mps0;
			if (n > max) return BABBLE;
			memcpy(d, answer.data() + at, n); at += n;
			if (answer.empty()) { if (newAddr) addr = newAddr, newAddr = 0; }
			return (int)n;
		}
		if (ep != 1 || !config) return NONE;
		if (stallIn) return STALL;
		if (kind == "hub") {
			uint8_t c = 0; for (unsigned i = 1; i <= hubPorts; i++) if (pch[i]) c |= (uint8_t)(1 << i);
			if (!c) return NAK;
			*toggle = tog; d[0] = c; tog ^= 1; return 1;
		}
		if (in.empty()) return NAK;
		Bytes &b = in.front();
		unsigned n = b.size() < epmps ? (unsigned)b.size() : epmps;
		if (n > max) return BABBLE;
		memcpy(d, b.data(), n); *toggle = tog; tog ^= 1;
		b.erase(b.begin(), b.begin() + n);
		if (b.empty()) in.pop_front();
		return (int)n;
	}
};

struct FakeHid { std::string name; uint16_t release = 0; Bytes rep; std::vector<Bytes> got; bool alive = true; uint16_t vid, pid; uint32_t loc; };
struct Host {
	bool ohci; unsigned nports;
	alignas(4096) uint8_t pool[USB1_POOL];
	uint32_t pa = 0x01000000;
	uint64_t now = 1000; unsigned ops = 0;
	bool stop = false, quietLog = true, noIrq = false, stuckIrq = false, back = true;
	uint64_t stopAt = ~0ull;
	std::vector<std::string> logs; std::vector<FakeHid *> hids; std::deque<OutReport> outs;
	Usb1 *u = NULL;
	FakeDev *port[16] = {}; uint32_t ps[16] = {}; int resetEnd[16] = {};
	// UHCI
	uint16_t cmd = 0, sts = 0x20, intr = 0, frnum = 0; uint32_t flba = 0; uint8_t sof = 0x43;
	// OHCI
	std::map<unsigned, uint32_t> r; uint32_t done = 0; bool smm = false; int smmStuck = 0;
	// faults: 1 all ones, 2 zero, 3 one read in `chance` nonsense, 4 nothing runs (the chip stands still)
	uint64_t running = 0; unsigned lastLen = 0;
	int fault = 0; unsigned chance = 50; bool hurtMem = false, loose = false;       // loose: after the first fault wrong addresses are no longer the driver's
	 unsigned loseDone = 0; bool dma = true;
	long frames = 0;

	Host(bool o) : ohci(o), nports(o ? 3 : 2)
	{
		memset(pool, 0xa5, sizeof(pool));
		r[OHCI_REVISION] = 0x10; r[OHCI_FM_INTERVAL] = 0x2edf; r[OHCI_RH_DESCRIPTOR_A] = nports | 10u << 24; r[OHCI_CONTROL] = 0;
	}
	void *mem(uint32_t a, unsigned n) { if (a < pa || a - pa > USB1_POOL - n) { if (loose) return NULL; DIE("controller sent to %#x, %u bytes", a, n); } return pool + (a - pa); }
	uint32_t *unit(uint32_t a) { if (a & 15) { if (loose) return NULL; DIE("crooked address %#x", a); } return (uint32_t *)mem(a, 16); }
	FakeDev *find(uint8_t a, bool ls) { for (unsigned i = 1; i <= nports; i++) if (port[i]) if (FakeDev *d = port[i]->find(a)) { if (d->ls != ls && !loose) DIE("wrong speed for %s", d->kind.c_str()); return d; } return NULL; }

	void plug(unsigned p, FakeDev *d) { port[p] = d; d->enabled = false; if (ohci) ps[p] = (ps[p] & 0x100) | 1 | (d->ls ? 0x200 : 0) | 1 << 16; else ps[p] = 3 | (d->ls ? 0x100 : 0); }
	void unplug(unsigned p) { if (port[p]) port[p]->enabled = false; port[p] = NULL; if (ohci) ps[p] = (ps[p] & 0x100) | 1 << 16; else ps[p] = 2 | (ps[p] & 4 ? 8 : 0); }

	// one packet; ACK n, or a negative answer
	int packet(int pid, uint8_t a, uint8_t ep, bool ls, uint8_t *buf, unsigned n, uint8_t *tog)
	{
		FakeDev *d = find(a, ls);
		if (!d) return NONE;
		if (pid == 0) return n == 8 ? d->setupPkt(buf) : NONE;
		if (pid == 1) return d->out(buf, n);
		if (!ep) { uint8_t t = 0; int x = d->inPkt(0, n, buf, &t); return x; }
		return d->inPkt(ep, n, buf, tog);
	}

	void frameUhci()
	{
		if (!(cmd & 1)) return;
		frnum = (frnum + 1) & 0x7ff;
		uint32_t *fl = (uint32_t *)mem(flba + 4u * (frnum & 1023), 4);
		if (!fl) return;
		uint32_t p = *fl; unsigned steps = 0;
		while (!(p & 1)) {
			if (++steps > 400) { if (loose) return; DIE("UHCI list without an end"); }
			if (!(p & 2)) { if (loose) return; DIE("a transfer where a queue belongs"); }
			uint32_t *q = unit(p & ~15u); if (!q) return;
			unsigned n = 0;
			while (!(q[1] & 1) && !(q[1] & 2) && n++ < 20) {
				uint32_t *t = unit(q[1] & ~15u); if (!t) return;
				if (!(t[1] & UHCI_TD_ACTIVE)) break;
				uint32_t tok = t[2]; unsigned pid = tok & 0xff, len = ((tok >> 21) + 1) & 0x7ff; uint8_t tog = (tok >> 19) & 1, dt = tog;
				if (len > 64) { if (loose) return; DIE("packet of %u bytes", len); }
				uint8_t *b = len ? (uint8_t *)mem(t[3], len) : pool; if (!b) return;
				uint8_t tmp[64]; memcpy(tmp, b, len);
				int x = packet(pid == 0x2d ? 0 : pid == 0xe1 ? 1 : 2, (tok >> 8) & 127, (tok >> 15) & 15, t[1] & UHCI_TD_LS, tmp, len, &dt);
				if (x == NAK) break;
				if (x < 0) {
					t[1] = (t[1] & ~UHCI_TD_ACTIVE) | (x == STALL ? UHCI_TD_STALLED : x == BABBLE ? UHCI_TD_BABBLE | UHCI_TD_STALLED : UHCI_TD_CRCTO | UHCI_TD_STALLED);
					sts |= 2; break;
				}
				if (((tok >> 15) & 15) && dt != tog) { if (!loose) DIE("toggle"); break; }
				unsigned got = pid == 0x69 ? (unsigned)x : len;
				if (pid == 0x69) memcpy(b, tmp, got);
				t[1] = (t[1] & ~(UHCI_TD_ACTIVE | 0x7ffu)) | ((got - 1) & 0x7ff);
				if (t[1] & UHCI_TD_IOC) sts |= 1;
				if ((t[1] & UHCI_TD_SPD) && got < len) { sts |= 1; break; }
				q[1] = t[0];
			}
			p = q[0];
		}
	}

	void edOhci(uint32_t a)
	{
		uint32_t *e = unit(a); if (!e) return;
		if ((e[0] & OHCI_ED_SKIP) || (e[2] & 1)) return;
		for (int n = 0; n < 8 && (e[2] & ~15u) != (e[1] & ~15u); n++) {
			uint32_t ta = e[2] & ~15u, *t = unit(ta); if (!t) return;
			unsigned dp = (t[0] >> 19) & 3, mps = (e[0] >> 16) & 0x7ff;
			uint32_t cbp = t[1], be = t[3]; unsigned left = cbp ? ((cbp ^ be) & 0xfffff000 ? 4096 - (cbp & 4095) + (be & 4095) + 1 : be - cbp + 1) : 0;
			unsigned len = left < mps ? left : mps;
			if (!loose && !((e[0] >> 7) & 15) && dp && t[3] && cbp && lastLen < left) DIE("room for %u bytes, %u were asked for", left, lastLen);
			if (!loose && !((e[0] >> 7) & 15) && !dp && len == 8) lastLen = pool[cbp - pa + 6] | pool[cbp - pa + 7] << 8;
			if (len > 64) { if (loose) return; DIE("packet of %u bytes", len); }
			uint8_t *b = len ? (uint8_t *)mem(cbp, len) : pool; if (!b) return;
			uint8_t tmp[64] = {}; memcpy(tmp, b, len);
			uint8_t want = (t[0] & (2u << 24)) ? (t[0] >> 24) & 1 : (e[2] >> 1) & 1, dt = want;
			int x = packet(dp == 0 ? 0 : dp == 1 ? 1 : 2, e[0] & 127, (e[0] >> 7) & 15, e[0] & OHCI_ED_SPEED, tmp, len ? len : 0, &dt);
			if (x == NAK) return;
			unsigned cc = 0; bool fin = false;
			if (x < 0) cc = x == STALL ? 4 : x == BABBLE ? 8 : 5;
			else {
				if (((e[0] >> 7) & 15) && dt != want) { if (!loose) DIE("toggle"); return; }
				unsigned got = dp == 2 ? (unsigned)x : len;
				if (dp == 2) memcpy(b, tmp, got);
				e[2] = (e[2] & ~2u) | (uint32_t)(!want) << 1;
				if (got == left) { t[1] = 0; fin = true; }
				else {
					uint32_t nx = cbp + got; if (((cbp ^ nx) & 0xfffff000)) nx = (be & 0xfffff000) | (nx & 4095);
					t[1] = nx;
					if (got < len) { fin = true; if (!(t[0] & (1u << 18))) cc = 9; }
				}
				if (!fin) { t[0] = (t[0] & ~(3u << 24)) | (uint32_t)(2 | !want) << 24; continue; }
			}
			t[0] = (t[0] & 0x0fffffff) | cc << 28;
			e[2] = (t[2] & ~15u) | (e[2] & 2) | (cc ? 1 : 0);
			if (loseDone) { loseDone--; return; }
			t[2] = done; done = ta;
			if (cc) return;
		}
	}
	void frameOhci()
	{
		if ((r[OHCI_CONTROL] & 0xc0) != 0x80) return;
		r[OHCI_FM_NUMBER] = (r[OHCI_FM_NUMBER] + 1) & 0xffff;
		uint32_t *h = (uint32_t *)mem(r[OHCI_HCCA], 256); if (!h) return;
		h[0x80 / 4] = r[OHCI_FM_NUMBER];
		uint32_t p = r[OHCI_CONTROL] & OHCI_PLE ? h[r[OHCI_FM_NUMBER] & 31] : 0; unsigned n = 0;
		while (p) {
			if (++n > 400) { if (loose) return; DIE("OHCI list without an end"); }
			uint32_t *e = unit(p); if (!e) return;
			edOhci(p); p = e[3];
		}
		if ((r[OHCI_CONTROL] & OHCI_CLE) && (r[OHCI_COMMAND_STATUS] & OHCI_CLF)) edOhci(r[OHCI_CONTROL_HEAD_ED]);
		if (done && !(r[OHCI_INTERRUPT_STATUS] & OHCI_WDH)) { h[0x84 / 4] = done; done = 0; r[OHCI_INTERRUPT_STATUS] |= OHCI_WDH; }
	}

	// a wrong word, but only where these controllers write: transfers' results, queues' places, the HCCA's end, data
	void hurt()
	{
		Usb1Mem *m = (Usb1Mem *)pool; int k = rand() % 8; uint32_t bad = rand() % 3 ? (uint32_t)rand() * 3 : 0;
		if (k == 0) { if (ohci) m->frames[32 + rand() % 2] = bad; return; }
		if (k == 1) { m->data[rand() % 3][rand() % 64] = (uint8_t)bad; m->ctl[rand() % 512] = (uint8_t)bad; return; }
		unsigned i = k < 6 ? kUPipe + (unsigned)rand() % 12 : rand() % 4 ? kUCtlTD + (unsigned)rand() % 10 : (unsigned)kUCtl;
		bool queue = i == kUCtl || (i < kUCtlTD && (i - kUPipe) % 3 == 0);
		volatile uint32_t &w = m->u[i].w[ohci ? (queue ? 2 : rand() % 3) : 1];
		w = rand() & 1 ? bad : w ^ 1u << rand() % 32;
	}

	void tick()
	{
		now++; frames++;
		loose |= hurtMem || fault;
		for (unsigned i = 1; i <= nports; i++) {
			if (port[i]) port[i]->tick((int)now);
			if (resetEnd[i] && now >= (uint64_t)resetEnd[i]) { resetEnd[i] = 0; ps[i] = (ps[i] & ~0x10u) | 1u << 20; if (port[i]) { ps[i] |= 2; port[i]->enabled = true; port[i]->reset(); } }
		}
		if (smm && (r[OHCI_COMMAND_STATUS] & OHCI_OCR) && !smmStuck) { r[OHCI_CONTROL] &= ~(uint32_t)OHCI_IR; r[OHCI_COMMAND_STATUS] &= ~(uint32_t)OHCI_OCR; smm = false; }
		if (hurtMem && rand() % 5 == 0) hurt();
		if (fault == 4 || fault == 1 || !dma) return;
		if (ohci) frameOhci(); else frameUhci();
		bool line = ohci ? r[OHCI_INTERRUPT_STATUS] & r[OHCI_INTERRUPT_ENABLE] & 0x7fffffff : (sts & 3) && intr;
		if (((line && !noIrq) || stuckIrq) && u) { u->irqs++; if (!ohci) sts &= ~3; }
	}

	uint32_t read(unsigned reg, unsigned w)
	{
		if (++ops > 200000000) DIE("no end");
		if (fault == 1) return w == 1 ? 0xff : w == 2 ? 0xffff : 0xffffffff;
		if (fault == 2) return 0;
		if (fault == 3 && !(rand() % (int)chance)) return rand() & 1 ? (uint32_t)rand() & (w == 2 ? 0xffff : 0xffffffff) : w == 2 ? 0xffff : 0xffffffff;
		if (!ohci) switch (reg) {
			case 0: return cmd; case 2: return sts | (cmd & 1 ? 0 : 0x20); case 4: return intr; case 6: return frnum; case 8: return flba; case 12: return sof;
			case 16: case 18: return (ps[(reg - 16) / 2 + 1]) | 0x80; default: DIE("read of %#x", reg); }
		if (reg >= 0x54 && reg < 0x54 + 4 * nports) return ps[(reg - 0x54) / 4 + 1];
		return r[reg];
	}
	void write(unsigned reg, unsigned w, uint32_t v)
	{
		if (fault == 1 || fault == 2) return;
		(void)w;
		if (!ohci) { switch (reg) {
			case 0: if (v & 6) { cmd = 0; flba = 0; frnum = 0; sof = 0x40; intr = 0; for (int i = 1; i < 3; i++) { ps[i] &= ~4u; if (port[i]) port[i]->enabled = false; } if (v & 4) cmd = 4; }
				else { if ((v & 1) && !(cmd & 1) && flba != pa) DIE("started without a list"); cmd = (uint16_t)v; } break;
			case 2: sts &= (uint16_t)~v; break; case 4: intr = (uint16_t)v; break; case 6: frnum = (uint16_t)v; break;
			case 8: if (v & 4095) DIE("frame list"); flba = v; break; case 12: sof = (uint8_t)v; break;
			case 16: case 18: { unsigned i = (reg - 16) / 2 + 1; uint32_t o = ps[i]; ps[i] &= ~(v & 0xau);
				if (v & 0x200) { ps[i] |= 0x200; ps[i] &= ~4u; if (port[i]) port[i]->enabled = false; }
				else if (o & 0x200) { ps[i] &= ~0x200u; if (port[i]) port[i]->reset(); }
				else if ((v & 4) && (ps[i] & 1)) { ps[i] |= 4; port[i]->enabled = true; } else if (!(v & 4)) { ps[i] &= ~4u; if (port[i]) port[i]->enabled = false; }
				break; }
			default: DIE("write of %#x", reg); } return; }
		if (reg >= 0x54 && reg < 0x54 + 4 * nports) { unsigned i = (reg - 0x54) / 4 + 1; ps[i] &= ~(v & 0x001f0000);
			if (v & 1) { ps[i] &= ~2u; if (port[i]) port[i]->enabled = false; } if ((v & 0x10) && (ps[i] & 1)) { ps[i] |= 0x10; resetEnd[i] = (int)now + 10; } return; }
		switch (reg) {
		case OHCI_COMMAND_STATUS: if (v & 1) { uint32_t a = r[OHCI_RH_DESCRIPTOR_A]; r.clear(); r[OHCI_RH_DESCRIPTOR_A] = a; r[OHCI_CONTROL] = 0xc0; r[OHCI_FM_INTERVAL] = 0x2edf; done = 0; } else r[reg] |= v; break;
		case OHCI_INTERRUPT_STATUS: r[reg] &= ~v; break;
		case OHCI_INTERRUPT_ENABLE: r[reg] |= v; break;
		case OHCI_INTERRUPT_DISABLE: r[OHCI_INTERRUPT_ENABLE] &= ~v; break;
		case OHCI_HCCA: if (v & 255) DIE("HCCA"); r[reg] = v; break;
		case OHCI_CONTROL: if ((v & 0xc0) == 0x80 && (r[OHCI_CONTROL] & 0xc0) != 0x80 && !fault && !hurtMem) { if (r[OHCI_HCCA] != pa) DIE("started without the HCCA"); running = now; }
			if ((v & 0xc0) == 0) for (unsigned i = 1; i <= nports; i++) { ps[i] &= ~2u; if (port[i]) port[i]->enabled = false; } r[reg] = v; break;
		default: r[reg] = v; }
	}
	FakeHid *hid(unsigned pid) { for (size_t i = hids.size(); i--;) if (hids[i]->alive && hids[i]->pid == pid) return hids[i]; return NULL; }
	unsigned alive() { unsigned n = 0; for (auto *h : hids) n += h->alive; return n; }
};

uint32_t hostRead(Host *h, unsigned reg, unsigned w) { return h->read(reg, w); }
void hostWrite(Host *h, unsigned reg, unsigned w, uint32_t v) { h->write(reg, w, v); }
void hostSleep(Host *h, unsigned ms) { for (unsigned i = 0; i < ms; i++) { h->tick(); if (h->now >= h->stopAt) h->stop = true; if (h->u && h->u->irqs != h->u->irqsSeen && h->u->up) return; } }
uint64_t hostNow(Host *h) { return h->now; }
bool hostStopping(Host *h) { return h->stop; }
bool hostBack(Host *h) { return h->back; }
void hostLog(Host *h, const char *f, ...) { char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof(b), f, a); va_end(a); h->logs.push_back(b); if (!h->quietLog) printf("   [%llu] %s\n", (unsigned long long)h->now, b); }
void *hostHidNew(Host *h, const HidInfo *i) { FakeHid *x = new FakeHid; x->rep.assign(i->descriptor, i->descriptor + i->descriptorBytes); x->vid = i->vendor; x->pid = i->product; x->loc = i->location; x->release = i->release; x->name = i->name ? i->name : ""; h->hids.push_back(x); return x; }
void hostHidReport(Host *h, void *p, const uint8_t *d, unsigned n) { FakeHid *x = (FakeHid *)p; (void)h; if (!x->alive) DIE("report to a dead device"); x->got.push_back(Bytes(d, d + n)); }
void hostHidGone(Host *h, void *p) { FakeHid *x = (FakeHid *)p; (void)h; if (!x->alive) DIE("ended twice"); x->alive = false; }
bool hostNextOut(Host *h, OutReport *o) { if (h->outs.empty()) return false; *o = h->outs.front(); h->outs.pop_front(); return true; }
