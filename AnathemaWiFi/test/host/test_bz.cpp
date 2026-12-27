/*
 * The Bz transport (BE200 "gl", BE201 "bz"): the driver's own source on a made-up chip that sees every register access.
 * Numbers here are written out, not taken from the driver's headers, or a wrong constant would agree with itself; they are
 * those of Linux's iwl-csr.h and iwl-prph.h (GPL-2.0 OR BSD-3-Clause). The chip proves the order and the places of what is
 * written and that every wait ends; it is no proof that a real card starts.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <stdint.h>
static uint32_t fakeRd(uint32_t r);
static void fakeWr(uint32_t r, uint32_t v);
static void fakeWr8(uint32_t r, uint8_t v);
#define ANX_IWL_FAKE_REGS
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"

static const iwl_pci_dev &kGl = *iwl_pci_lookup(0x272b), &kBz = *iwl_pci_lookup(0xa840);

enum Fault { NONE, GONE, NO_CLOCK, NO_MASTER, NO_BOOT, NO_ACK };
static struct Chip {
	IOPCIDevice *pci; uint32_t hwRev, cnv; Fault fault;
	uint32_t r[0x1000]; std::map<uint32_t, uint32_t> prph; uint32_t paddr;
	uint64_t resetUntil, macAt, masterAt, aliveAt, ackAt;
	int reads, boots, resets, masterStops, rxKicks, bad; bool stopSeen, running;
	const iwl_prph_scratch *ps; const iwl_context_info_v2 *ci; uint32_t sent, cmdRead; int code, codeBad;
	uint8_t cmd[8][320]; uint32_t cmdLen[8]; int nCmd;      /* commands taken */
	uint8_t answer[600]; uint32_t answerLen;                /* to the country */
	uint32_t txKick;
	uint16_t rbid;                          /* the buffer the ALIVE goes to */
} chip;
#define BAD(...) do { chip.bad++; printf("chip: " __VA_ARGS__); printf("\n"); } while (0)

static uint32_t &R(uint32_t r) { return chip.r[r / 4]; }
static bool awake() { return chip.macAt && kitNs >= chip.macAt; }

static bool switchOff;                                  /* the card says that its radio switch is off */
static void chipReset()
{
	/* the wake bit and the clock stay (nobody promises that a reset clears them): the stop has to */
	const uint32_t keep = R(0x24) & 1u << 6; const uint64_t clock = keep ? chip.macAt : 0;
	uint32_t strap[4] = { R(0x30), R(0x34), R(0x38), R(0x3c) };
	memset(chip.r, 0, sizeof chip.r);
	memcpy(&chip.r[0x30 / 4], strap, 16);
	R(0x24) = (switchOff ? 0 : 0x08000000) | keep; /* the radio switch is on */
	R(0x2804) = R(0x280c) = 0xffffffff;
	chip.prph.clear();
	chip.running = false;
	chip.macAt = clock; chip.masterAt = chip.aliveAt = chip.ackAt = 0;
}

static void powerLoss() { R(0x24) = 0; chipReset(); }

/* one packet to the driver: in the next free buffer, 4 bytes of completion, the count, the cause */
static void deliver(uint8_t cmd, uint8_t group, uint16_t seq, const void *body, uint32_t n)
{
	const uint32_t at = chip.sent % 512;
	const uint8_t *free = kitDma(chip.ps->ctrl_cfg.rbd_cfg.free_rbd_addr + 16 * at, 16);
	uint8_t *cd = kitDma(chip.ci->mcr_base_addr + 4 * at, 4), *head = kitDma(chip.ci->cr_head_idx_arr_base_addr, 2);
	if (!free || !cd || !head) { BAD("no receive ring"); return; }
	if (!chip.sent) memset(kitDma(chip.ci->mcr_base_addr, 2048), 0xdd, 2048);       /* what a reader of longer entries would trip over */
	uint64_t buf; memcpy(&chip.rbid, free, 2); memcpy(&buf, free + 8, 8);
	uint8_t *p = kitDma(buf, 4096);
	if (!p) { BAD("receive buffer %u is nowhere", at); return; }
	memset(p, 0, 256);
	uint32_t len = 4 + n; memcpy(p, &len, 4);
	p[4] = cmd; p[5] = group; memcpy(p + 6, &seq, 2); memcpy(p + 8, body, n);
	memcpy(cd, &chip.rbid, 2); cd[2] = cd[3] = 0;
	uint16_t count = ++chip.sent % 512; memcpy(head, &count, 2);
	R(0x2800) |= 1;                         /* FH: queue 0 */
}

/* the firmware takes one command: it is kept for the test and answered with what the test has put there */
static void takeCommands(uint32_t w)
{
	for (; chip.cmdRead != w % 128; chip.cmdRead = (chip.cmdRead + 1) % 128) {
		const uint8_t *t = kitDma(chip.ci->mtr_base_addr + 256 * chip.cmdRead, 12);     /* a TFD: count, then length and address */
		uint16_t len; uint64_t pa;
		if (!t || t[0] != 1) { BAD("command %u: no descriptor", chip.cmdRead); return; }
		memcpy(&len, t + 2, 2); memcpy(&pa, t + 4, 8);
		const uint8_t *c = kitDma(pa, len);
		if (!c || len < 8 || len > sizeof chip.cmd[0]) { BAD("command %u: %u bytes nowhere", chip.cmdRead, len); return; }
		if (chip.nCmd < 8) { memcpy(chip.cmd[chip.nCmd], c, len); chip.cmdLen[chip.nCmd++] = len; }
		uint16_t seq; memcpy(&seq, c + 2, 2);
		static const uint8_t none[4] = {};
		bool mcc = c[0] == 0xc8;
		deliver(c[0], c[1], seq, mcc ? chip.answer : none, mcc ? chip.answerLen : 0);
	}
}

/* ALIVE as the firmware sends it: a packet in the first free buffer, 4 bytes of completion, the count, the cause */
static void sendAlive()
{
	const uint8_t *ci = kitDma(R(0x118) | (uint64_t)R(0x11c) << 32, sizeof(iwl_context_info_v2));
	if (!ci) { BAD("the context information is nowhere"); return; }
	auto *c = (const iwl_context_info_v2 *)ci;
	auto *ps = (const iwl_prph_scratch *)kitDma(c->prph_scratch_base_addr, sizeof(iwl_prph_scratch));
	if (!ps || ps->ctrl_cfg.version.mac_id != (chip.hwRev & 0xffff)) BAD("wrong MAC id for the ROM: 0x%x", ps ? ps->ctrl_cfg.version.mac_id : 0);
	/* three packets, so that the second and the third entry of the completion ring count too */
	uint8_t alive[128] = { 0xfe, 0xca };    /* status OK */
	chip.ps = ps; chip.ci = c; chip.sent = 0; chip.cmdRead = 0;
	chip.code = 0; chip.codeBad = 0;
	for (size_t list : { offsetof(iwl_prph_scratch, lmac_img), offsetof(iwl_prph_scratch, umac_img), offsetof(iwl_prph_scratch, virtual_img) })
		for (int i = 0; i < 64; i++, chip.code++) {
			uint64_t pa; uint32_t w = 0; memcpy(&pa, (const uint8_t *)ps + list + 8 * i, 8);
			if (!pa) break;
			if (const uint8_t *at = kitDma(pa, 4)) memcpy(&w, at, 4);
			if (w != 0xc0de0000u + chip.code) chip.codeBad++;
		}
	deliver(1, 0, 0x8000, alive, sizeof alive);
	deliver(0xf7, 0, 0x8000, alive, 4);     /* two that nobody asked for */
	deliver(0xf7, 0, 0x8000, alive, 4);
	R(0x2808) |= 1;                          /* HW: ALIVE */
}

static void tick()
{
	if (chip.aliveAt && kitNs >= chip.aliveAt) { chip.aliveAt = 0; sendAlive(); }
	if (chip.ackAt && kitNs >= chip.ackAt) { chip.ackAt = 0; R(0x2808) |= 4; }
}

static uint32_t fakeRd(uint32_t r)
{
	chip.reads++;
	if (chip.fault == GONE) return 0xffffffff;
	if (kitNs < chip.resetUntil) return 0;
	tick();
	switch (r) {
	case 0x24:
		return (R(r) & ~(1u << 20 | 1u << 28 | 1u << 31)) | (awake() ? 1u << 20 : 0) |
		    (chip.masterAt && kitNs >= chip.masterAt ? 1u << 28 : 0);
	case 0x28: return chip.hwRev & (((chip.hwRev >> 4) & 0xfff) == 0x47 ? ~0u : ~0xfu);  /* only a card has its step here */
	case 0x9c: return 0x00112200;           /* FM, step C */
	case 0x450:
		if (!awake() || !(R(0x24) & 1u << 21)) { BAD("internal register 0x%x read, MAC access not asked for", chip.paddr); return 0xa5a5a5a5; }
		if (chip.paddr == 0xa200b0) return chip.cnv;
		if (chip.paddr == RFH_GEN_STATUS_AX210 + 0x300000) return 0x80000000 | RXF_DMA_IDLE;
		return chip.prph[chip.paddr];
	}
	return R(r);
}

static void fakeWr(uint32_t r, uint32_t v)
{
	if (chip.fault == GONE) return;
	if (kitNs < chip.resetUntil) { BAD("0x%x written during the reset", r); return; }
	tick();
	switch (r) {
	case 0x20: if (v) BAD("CSR_RESET is not this family's (0x%x)", v); return;
	case 0x24: {
		if (v & (1u << 2 | 1u << 3)) BAD("the older families' wake bits (0x%x)", v);
		uint32_t up = v & ~R(r);
		if (v & 1u << 31) {
			if (!(R(r) & 1u << 29) && chip.running) BAD("reset with the bus master running");
			if (R(r) & 1u << 21 && chip.running) BAD("reset with access to the MAC still asked for");
			chip.resets++; chipReset(); chip.resetUntil = kitNs + 10000000; return;
		}
		R(r) = v & ~(1u << 20 | 1u << 28);
		if (!(v & (1u << 6 | 1u << 21))) chip.macAt = 0;
		if (!chip.macAt && (v & 1u << 6) && chip.fault != NO_CLOCK) chip.macAt = kitNs + 1000000;
		if (up & 1u << 29) { chip.masterStops++; if (chip.fault != NO_MASTER) chip.masterAt = kitNs + 50000; }
		if (up & 1u << 7) {
			chip.boots++; chip.running = true;
			if (R(0x2c) != 0x01010101) BAD("started without the scratch word");
			if (!(R(0) & 2) || !R(0x118) || !R(0x120) || !R(0x128)) BAD("started without its context information or image loader");
			if (!chip.pci->master()) BAD("started without the bus");
			if (chip.fault != NO_BOOT) chip.aliveAt = kitNs + 5000000;
		}
		return;
	}
	case 0x444: chip.paddr = v & 0xffffff; return;
	case 0x448: chip.paddr = v & 0xffffff; return;
	case 0x44c:
		if (!awake() || !(R(0x24) & 1u << 21)) BAD("internal register 0x%x written, MAC access not asked for", chip.paddr);
		if (chip.paddr == 0xd05c44) BAD("the older families' start register");
		if (chip.paddr == 0xd05c04 && (v & 3)) BAD("the older families' stop doorbell");
		chip.prph[chip.paddr] = v; return;
	case 0x460:
		if (v >> 16 == 0) takeCommands(v & 0xffff);
		else if (v >> 16 < 512) chip.txKick = v;
		if (v >> 16 == 512) { chip.rxKicks++; if (v & 7) BAD("write index %u", v & 0xffff); }
		return;
	case 0x1c80: BAD("the older families' receive index"); return;
	case 0xd4: BAD("the ROM sets its LTR itself"); return;
	case 0x130: if (v == 3) { chip.stopSeen = true; if (chip.fault != NO_ACK) chip.ackAt = kitNs + 1000000; } return;
	case 0x2800: case 0x2808: R(r) &= ~v; return;             /* causes: writing clears */
	}
	R(r) = v;
}
static void fakeWr8(uint32_t r, uint8_t v) { if (chip.fault != GONE) memcpy((uint8_t *)chip.r + r, &v, 1); }

static IwlBackend *make(FakeClient *cl, const iwl_pci_dev &d, uint32_t hwRev, uint32_t cnv, Fault f = NONE)
{
	chip = {}; chip.hwRev = hwRev; chip.cnv = cnv; chip.fault = f;
	FakeCard c = { "", d.device, hwRev, 0x112200 };
	chip.pci = fakePci({ "", 0x2725, 0x420, 0x10d000 });
	chip.pci->configWrite16(kIOPCIConfigDeviceID, c.device);
	chipReset();
	R(0x30) = 0x02112233; R(0x34) = 0x4455;
	iwl_fw_file_name(&d, hwRev, c.rfId, fakeFwName, sizeof fakeFwName);
	auto *b = new IwlBackend((IOService *)chip.pci, chip.pci, cl, &d);
	if (b->attach()) return b;
	b->ctlRunning = false; delete b;
	return nullptr;
}
static void drop(IwlBackend *b) { b->quitting = true; b->ctlRunning = false; delete b; }
#define NEED(c, ...) KIT_CHECK(c, __VA_ARGS__)

static void irq(IwlBackend *b) { b->wl->gate++; b->interrupt(nullptr, 0); b->wl->gate--; }

/* one start until ALIVE, by hand: powerOn() goes on to ask the firmware things */
static bool start(IwlBackend *b)
{
	b->events = 0;
	if (!b->transInit()) return false;
	for (int i = 0; i < 100 && !(b->events & EV_ALIVE); i++) { IOSleep(1); irq(b); }
	return b->events & EV_ALIVE;
}
static uint64_t msOf(void (*f)(IwlBackend *), IwlBackend *b) { uint64_t t = kitNs; f(b); return (kitNs - t) / 1000000; }
static void stop(IwlBackend *b) { b->transStop(); }

static void whole(const char *name, const iwl_pci_dev &d, uint32_t hwRev, uint32_t cnv, const char *file)
{
	FakeClient cl;
	auto *b = make(&cl, d, hwRev, cnv);
	NEED(b, "%s: not taken: %s", name, kitLastLog);
	NEED(!strcmp(b->fwName, file), "%s: firmware %s, not %s", name, b->fwName, file);
	NEED(b->hwRev == hwRev, "%s: MAC 0x%x, not 0x%x", name, b->hwRev, hwRev);
	for (int i = 0; i < 3; i++) {
		chip.boots = chip.resets = chip.masterStops = chip.rxKicks = 0; chip.stopSeen = false;
		NEED(start(b), "%s: start %d: no ALIVE (boots %d, kicks %d, bad %d, buffer %u, GP 0x%x): %s", name, i, chip.boots, chip.rxKicks, chip.bad, chip.rbid, R(0x24), kitLastLog);
		NEED(b->rxRead == 3 && !strstr(kitLastLog, "buffer"), "%s: %u of 3 packets taken: %s", name, b->rxRead, kitLastLog);
		NEED(chip.boots == 1 && chip.resets == 1, "%s: %d starts, %d resets", name, chip.boots, chip.resets);
		NEED(chip.rxKicks >= 3, "%s: receive buffers offered %d times (start, ALIVE, after it)", name, chip.rxKicks);
		NEED(b->permMac[0] == 2 && b->permMac[3] == 0x33 && b->permMac[4] == 0x44 && b->permMac[5] == 0x55, "%s: address %02x:%02x:%02x:%02x:%02x:%02x (0x%x 0x%x)", name, b->permMac[0], b->permMac[1], b->permMac[2], b->permMac[3], b->permMac[4], b->permMac[5], R(0x30), R(0x34));
		b->watchErrors();
		NEED(!(R(0x280c) & (1u << 5 | 1u << 29 | 1u << 3)), "%s: errors stay masked (0x%x)", name, R(0x280c));
		R(0x2808) |= 1u << 25; b->events = 0; irq(b);
		NEED(!b->fwDead, "%s: bit 25 is no error here", name);
		uint64_t ms = msOf(stop, b);
		NEED(chip.stopSeen && chip.masterStops == 1 && chip.resets == 2, "%s: stop: told %d, master %d, resets %d", name, chip.stopSeen, chip.masterStops, chip.resets);
		NEED(!(R(0x24) & (1u << 6 | 1u << 21)) && !chip.pci->master() && ms < 100, "%s: after the stop 0x%x, %llu ms", name, R(0x24), (unsigned long long)ms);
		stop(b);                        /* twice does no harm */
	}
	/* the firmware's error */
	start(b); b->watchErrors(); R(0x2808) |= 1u << 5; b->events = 0; irq(b);
	NEED(b->fwDead && (b->events & EV_FW_ERROR), "%s: the firmware's error is not seen", name);
	stop(b);
	/* the power goes while it runs and comes back: nobody to tell of the stop, and the next start works */
	start(b); b->watchErrors(); chip.stopSeen = false; powerLoss();
	uint64_t ms = msOf(stop, b);
	NEED(!chip.stopSeen && ms < 100, "%s: a stop after a power loss: %llu ms", name, (unsigned long long)ms);
	NEED(start(b), "%s: no start after a power loss", name);
	/* gone while it runs */
	chip.fault = GONE;
	b->events = 0; irq(b);
	NEED(b->events & EV_FW_ERROR, "%s: gone, not noticed", name);
	b->fwDead = false;                      /* (and as if it had not been) */
	ms = msOf(stop, b);
	NEED(ms < 500, "%s: stop of a card that is gone: %llu ms", name, (unsigned long long)ms);
	NEED(!start(b), "%s: gone, but started", name);
	NEED(b->powerOn() != kWiFiOK && !chip.pci->master(), "%s: gone, but powered on", name);
	chip.fault = NONE; powerLoss(); chip.resetUntil = 0;
	NEED(start(b), "%s: back, but no start", name);
	/* no answer, each kind; everything is made-up time, a start may take 3 s of it and a stop half a second */
	for (Fault f : { NO_CLOCK, NO_MASTER, NO_BOOT, NO_ACK }) {
		stop(b); chip.fault = f; chip.boots = 0;
		uint64_t t = kitNs; bool on = start(b); uint64_t a = (kitNs - t) / 1000000;
		NEED(on == (f == NO_MASTER || f == NO_ACK), "%s, fault %d: started %d", name, f, on);
		ms = msOf(stop, b);
		NEED(a < 3000 && ms < 500 && !chip.pci->master(), "%s, fault %d: start %llu ms, stop %llu ms", name, f, (unsigned long long)a, (unsigned long long)ms);
		if (f == NO_CLOCK) NEED(!chip.boots, "%s: started without a clock", name);
		chip.fault = NONE; NEED(start(b), "%s: no start after fault %d", name, f);
	}
	stop(b);
	NEED(!chip.bad, "%s: %d complaints of the chip", name, chip.bad);
	drop(b);
	NEED(!kitDmaLive, "%s: %ld DMA blocks left", name, kitDmaLive);
	printf("%s: ok\n", name);
}

/* what goes over the queues once it runs, taken from memory as the card finds it */
static void commands(uint8_t phyVer, uint8_t mccVer)
{
	FakeClient cl;
	auto *b = make(&cl, kGl, 0x472, 0x910);
	NEED(b, "not taken: %s", kitLastLog);
	/* 80 sections (gl has 69, bz 71): each must stand in its list, at its place, with its own contents */
	static uint8_t code[80][64];
	b->fw.n_lmac = 20; b->fw.n_umac = 8; b->fw.n_paging = 52; b->fw.n_rt = 80;
	for (uint32_t i = 0; i < 80; i++) {
		uint32_t w = 0xc0de0000u + i; memcpy(code[i], &w, 4);
		b->fw.rt[i] = { 0x1000 * i, code[i], 64 };
	}
	/* command, group, version of the command, version of the answer */
	const uint8_t ver[8] = { 0x08, 1, phyVer, 99, 0xc8, 1, 1, mccVer };
	b->fw.cmd_ver = ver; b->fw.cmd_ver_len = sizeof ver;
	NEED(start(b) && chip.code == 80 && !chip.codeBad, "%d of 80 sections, %d wrong", chip.code, chip.codeBad);
	/* the firmware paged into them: the next start must find them fresh */
	*(uint32_t *)b->fwSec[70].va = 1;
	stop(b);
	NEED(start(b) && chip.code == 80 && !chip.codeBad, "second start: %d of 80 sections, %d wrong", chip.code, chip.codeBad);
	static IwlBackend *pump; pump = b;
	kitOnSleep = [] { if (!pump->wl->gate) irq(pump); };

	/* PHY_CONTEXT 5 is as long as 4, and its new word (320 MHz) has to be 0: 8 bytes of header, then id, action, channel,
	 * band and width, lmac, two words of receive chains or 320 MHz, DSP flags, side channel */
	struct { int action, channel, band; } want[3] = { { 1, 36, 0 }, { 2, 6, 1 }, { 3, 6, 1 } };
	for (int i = 0; i < 3; i++) {
		chip.nCmd = 0;
		if (i == 0) NEED(b->addPhyContext(36) == kWiFiOK, "PHY add");
		if (i == 1) NEED(b->movePhyContext(6) == kWiFiOK, "PHY move");
		if (i == 2) b->removePhyContext();
		uint32_t w[8]; memcpy(w, chip.cmd[0] + 8, 32);
		NEED(chip.nCmd >= 1 && chip.cmd[0][0] == 8 && chip.cmd[0][1] == 1 && chip.cmdLen[0] == 8 + 32, "PHY %d: command %02x.%02x, %u bytes",
		    i, chip.cmd[0][1], chip.cmd[0][0], chip.cmdLen[0]);
		NEED(w[1] == want[i].action && (i == 2 || (w[2] == want[i].channel && (w[3] & 0xff) == want[i].band)) && !w[5] && !w[6],
		    "PHY %d: action %u, channel %u, band %u, words 0x%x 0x%x", i, w[1], w[2], w[3] & 0xff, w[5], w[6]);
	}

	/* the transmit FIFO of each kind of traffic: 0 to 3 here, 1 to 4 on every card before */
	chip.nCmd = 0;
	b->mldLinkConfig(2, 0, true);
	for (int i = 0; i < 4; i++) {
		uint8_t m = chip.cmd[0][8 + offsetof(iwl_link_config_cmd, ac) + i * sizeof(iwl_link_ac_qos) + offsetof(iwl_link_ac_qos, fifos_mask)];
		NEED(m == 1u << i, "traffic %d: FIFO mask 0x%x", i, m);
	}

	/* the country's answer: right, then wrong in every way. The header: status, country, then as long as its version says */
	const uint32_t head = mccVer == 8 ? 24 : 20;
	uint32_t nvm[51]; for (int i = 0; i < 51; i++) nvm[i] = i < 11 ? 1 : 0;         /* the card's own list: 1 to 11 */
	b->skuFlags = 0; b->setChannelMap(nvm, 51); b->keepChannelMap();
	auto answer = [&](uint32_t claims, uint32_t there) {
		memset(chip.answer, 0, sizeof chip.answer);
		chip.answer[4] = 'E'; chip.answer[5] = 'D';
		memcpy(chip.answer + head - 4, &claims, 4);
		for (uint32_t i = 0; i < there; i++) chip.answer[head + 4 * i] = 1;
		chip.answerLen = head + 4 * there;
	};
	auto ask = [&] { kitLogs = 0; return b->updateCountry('D' << 8 | 'E', 1); };
	answer(51, 51);
	NEED(ask() == kWiFiOK && b->channelOk(36) && b->channelOk(13) && strstr(kitLastLog, "51 channels"), "a good answer: %s", kitLastLog);
	for (uint32_t all : { 110u, 115u, 140u }) {     /* what the BE200's firmware lists: 115, far more than the 51 we use */
		answer(all, all);
		NEED(ask() == kWiFiOK && b->channelOk(36) && b->channelOk(13), "an answer with %u channels refused: %s", all, kitLastLog);
	}
	struct { uint32_t claims, there; int cut; } wrong[] = { { 52, 51, 0 }, { 0xffffffff, 51, 0 }, { 0x40000033, 51, 0 }, { 0, 0, 0 }, { 0, 0, 5 }, { 1, 0, 0 } };
	for (auto &x : wrong) {
		answer(51, 51); ask();
		answer(x.claims, x.there); chip.answerLen -= x.cut;
		NEED(ask() != kWiFiOK, "%u channels of %u taken", x.there, x.claims);
		NEED(kitLogs == 1, "%u channels of %u: %d lines in the log", x.there, x.claims, kitLogs);
		NEED(b->channelOk(1) && b->channelOk(11) && !b->channelOk(12) && !b->channelOk(36), "%u channels of %u: not the card's own list", x.there, x.claims);
		NEED(!b->fwDead, "a wrong country stopped the card");
	}
	answer(51, 51);
	NEED(ask() == kWiFiOK && b->channelOk(36), "no good answer after the wrong ones");

	/* a data frame: the card takes the MAC header's length from the command (half of it, without cipher header; bit 13
	 * when it is padded), a wrong one stops the queue */
	b->dataQueue = 5; b->dataWrite = b->dataRead = 0; b->txClosed = false;
	uint32_t slot = 0;
	for (uint32_t hl : { 24u, 26u, 30u }) {
		uint8_t hdr[30] = { 0x88 }, body[50] = { 0xaa };
		NEED(b->sendFrame(hdr, hl, body, sizeof body, false, false, false) == kWiFiOK, "not sent");
		slot++;
		NEED(chip.txKick == (5u << 16 | slot), "queue pointer 0x%x", chip.txKick);
		uint8_t *t = b->dataTfd.va + 256 * (slot - 1); uint64_t pa; memcpy(&pa, t + 4, 8);
		const uint8_t *f = kitDma(pa, 120); uint32_t as; uint16_t len, bc;
		memcpy(&len, f + 4, 2); memcpy(&as, f + 8, 4); memcpy(&bc, b->dataBc.va + 2 * (slot - 1), 2);
		const uint32_t pad = hl % 4 ? 2 : 0;
		uint16_t piece; memcpy(&piece, t + 2, 2);
		NEED(piece == 4 + 28 + hl + pad + 50, "header of %u: %u bytes fetched, the end is missing or not ours", hl, piece);
		NEED(f[0] == 0x1c && len == hl + 50 && as == ((hl / 2) << 8 | (pad ? 1u << 13 : 0)), "header of %u: %u bytes, assist 0x%x", hl, len, as);
		NEED(f[4 + 28] == 0x88 && f[4 + 28 + hl + pad] == 0xaa && bc == hl + 50, "header of %u: at the wrong place, or byte count 0x%x", hl, bc);
	}
	kitOnSleep = nullptr;
	stop(b);
	NEED(!chip.bad, "%d complaints of the chip", chip.bad);
	drop(b);
	printf("commands, PHY_CONTEXT %u, country answer %u: ok\n", phyVer, mccVer);
}

/* the switch read "off" once, is on again, and no interrupt says so: the driver finds out by itself, once */
struct SwitchClient : FakeClient { int freed = 0; void wifiRadioBlocked(int why) override { freed += !why; } };
static IwlBackend *swB; static uint64_t swEnd;
static void loopFor(IwlBackend *b, unsigned seconds)     /* the control thread's loop, on the kit's clock */
{
	swB = b; swEnd = kitNs + seconds * 1000000000ull;
	kitOnSleep = [] { if (kitNs >= swEnd) swB->quitting = true; };
	b->ctlLoop();
	kitOnSleep = nullptr; b->quitting = false;
}
static void switchBack()
{
	SwitchClient c;
	IwlBackend *b = make(&c, kGl, 0x472, 0x910);
	NEED(b, "not taken");
	switchOff = true; R(0x24) &= ~0x08000000u;
	int r = b->powerOn();
	NEED(r == kWiFiErrRadioOff, "switched off, but powerOn says %d", r);
	loopFor(b, 10);
	NEED(!c.freed, "still off, but called free");
	switchOff = false; R(0x24) |= 0x08000000;
	loopFor(b, 10);
	NEED(c.freed == 1, "the switch is on again without an interrupt: said %d times in 10 s", c.freed);
	drop(b);
}

int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	kitQuiet = true;
	whole("BE200 (gl, step C)", kGl, 0x472, 0x910, "iwlwifi-gl-c0-fm-c0-92.ucode");
	whole("BE201 (bz, step B from the CNVi)", kBz, 0x461, 0x01000900, "iwlwifi-bz-b0-fm-c0-93.ucode");
	whole("BE201 (bz-u says A)", kBz, 0x461, 0x00000930, "iwlwifi-bz-b0-fm-c0-93.ucode");
	whole("BE201 (bz-w)", kBz, 0x4b1, 0x00000901, "iwlwifi-bz-b0-fm-c0-93.ucode");
	/* without the boot argument the card is left alone: no register read, one line; with it, taken */
	for (int arg = -1; arg < 2; arg++) {               /* none, anxwifi7=0, anxwifi7=1 */
		const bool on = arg == 1;
		FakeClient c2;
		IwlBackend *p = make(&c2, kGl, 0x472, 0x910);
		drop(p);
		chip.pci = fakePci({ "", 0x2725, 0x420, 0x10d000 });
		chip.pci->configWrite16(kIOPCIConfigDeviceID, 0x272b);
		iwl_fw_file_name(&kGl, 0x472, 0x112200, fakeFwName, sizeof fakeFwName);
		chipReset(); chip.reads = 0; kitLogs = 0; kitBootArg = arg >= 0 ? "anxwifi7" : nullptr; kitBootVal = on;
		auto *w = anxwifi_intel_create((IOService *)chip.pci, chip.pci, &c2);
		NEED(!!w == !!on, "anxwifi7=%d: %s: %s", arg, w ? "taken" : "not taken", kitLastLog);
		if (!on) NEED(!chip.reads && kitLogs == 1 && !chip.pci->master(), "left alone, but %d reads, %d lines", chip.reads, kitLogs);
		if (w) drop((IwlBackend *)w);
	}
	/* every id of the two: shared/tests/run.sh lets them be without a firmware list for this reason only */
	for (uint16_t id : { 0x272b, 0xa840, 0x7740, 0x4d40 })
		for (int arg = -1; arg < 1; arg++) {
			FakeClient c2;
			chip.pci = fakePci({ "", 0x2725, 0x420, 0x10d000 });
			chip.pci->configWrite16(kIOPCIConfigDeviceID, id);
			chipReset(); chip.reads = 0; kitBootArg = arg >= 0 ? "anxwifi7" : nullptr; kitBootVal = 0;
			auto *w = anxwifi_intel_create((IOService *)chip.pci, chip.pci, &c2);
			NEED(!w && !chip.reads && !chip.pci->master(), "8086:%04x without anxwifi7=1: %s, %d reads", id, w ? "taken" : "not taken", chip.reads);
			if (w) drop((IwlBackend *)w);
		}
	commands(5, 8);
	commands(4, 6);
	switchBack();
	FakeClient cl;
	NEED(!make(&cl, kGl, 0x472, 0x910, GONE), "a card that reads all ones was taken");
	NEED(!make(&cl, kBz, 0x461, 0x01000900, NO_CLOCK), "a card without a clock was taken");
	NEED(!kitDmaLive, "%ld DMA blocks left by cards not taken", kitDmaLive);
	return 0;
}
