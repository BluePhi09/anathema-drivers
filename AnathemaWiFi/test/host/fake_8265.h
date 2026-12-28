/*
 * fake_8265.h: a strict host model of an Intel Wireless 8265 (8086:24fd, 8000 family) for driver tests: registers,
 * firmware load, legacy RX ring, TX queues, host commands, an NVM, a tiny access point (open, or WPA2-PSK when an Ap
 * has a passphrase) and the card's CCMP (fake_wpa2.h). Written from OpenBSD's iwm(4) and net80211 (ISC/BSD) only. Every
 * rule a driver breaks is counted in `violations` and printed.
 *
 * Needs this in kit.h (the model has to turn a DMA address back into host memory):
 *	#include <map>
 *
 * Use: make a Fake8265, give it the firmware sections (init[], rt[], in file order, separators included), point onIrq at
 * the driver's interrupt, and let the driver run. The constructor installs kitOnSleep.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include "kit.h"
#include "fake_wpa2.h"
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>


namespace f8265reg {
/* CSR */
enum : uint32_t {
	HW_IF_CONFIG = 0x000, INT_COALESCING = 0x004, INT_PERIODIC = 0x005, INT = 0x008, INT_MASK = 0x00c,
	FH_INT_STATUS = 0x010, RESET = 0x020, GP_CNTRL = 0x024, HW_REV = 0x028, GIO_REG = 0x03c, GP1 = 0x054,
	GP1_SET = 0x058, GP1_CLR = 0x05c, GP2 = 0x060, MBOX_SET = 0x088, LED = 0x094, HW_RF_ID = 0x09c,
	DRAM_INT_TBL = 0x0a0, MAC_SHADOW = 0x0a8, GIO_CHICKEN = 0x100, HW_REV_WA = 0x22c, HPET_MEM = 0x240,
	LINK_PWR = 0x250,
	/* HBUS */
	MEM_RADDR = 0x40c, MEM_WADDR = 0x410, MEM_WDAT = 0x418, MEM_RDAT = 0x41c, PRPH_WADDR = 0x444,
	PRPH_RADDR = 0x448, PRPH_WDAT = 0x44c, PRPH_RDAT = 0x450, HBUS_WRPTR = 0x460,
	/* FH */
	TFDIB = 0x1900, FH_KW = 0x197c, SRVC_SRAM = 0x19c8, CBBC0 = 0x19d0, UCODE_LOAD_STATUS = 0x1af0, CBBC20 = 0x1b20,
	RSCSR_STTS = 0x1bc0, RSCSR_BASE = 0x1bc4, RSCSR_WPTR = 0x1bc8, RSCSR_RDPTR = 0x1bcc, CBBC16 = 0x1bf0,
	RCSR_CONFIG = 0x1c00, RCSR_WPTR = 0x1c08, RCSR_FLUSH = 0x1c10, RSSR_STATUS = 0x1c44, TCSR = 0x1d00,
	TX_CHICKEN = 0x1e98, TSSR_STATUS = 0x1eb0,
};
/* bits */
enum : uint32_t {
	NIC_READY = 0x00400000, PREPARE = 0x08000000,
	CLOCK_READY = 1, INIT_DONE = 4, MAC_ACCESS = 8, RFKILL_WAKE_L1A = 0x04000000, RF_ON = 0x08000000,
	SW_RESET = 0x80, MASTER_DISABLED = 0x100, STOP_MASTER = 0x200,
	INT_ALIVE = 1, INT_SW_RX = 1 << 3, INT_RF_KILL = 1 << 7, INT_SW_ERR = 1 << 25, INT_FH_TX = 1 << 27,
	INT_HW_ERR = 1 << 29, INT_FH_RX = 1u << 31,
};
/* PRPH, as the low 20 bits the window takes */
enum : uint32_t {
	RELEASE_CPU_RESET = 0x0300c, RELEASE_CPU_BIT = 0x01000000, LMPM_CHICK = 0x01ff8, SCD = 0x02c00,
	SCD_SRAM_BASE = SCD, SCD_DRAM_BASE = SCD + 0x8, SCD_TXFACT = SCD + 0x10, SCD_EN_CTRL = SCD + 0x254, SB1 = 0x01e30, SB2 = 0x01e34,
	APMG_CLK_EN = 0x03004, APMG_CLK_DIS = 0x03008, APMG_PS = 0x0300c, APMG_PCIDEV = 0x03010, APMG_RTC_INT = 0x0301c, OSC_CLK = 0x04068,
	WFPM_CTRL = 0x03030, WFMP_MAC0 = 0x03080, WFMP_MAC1 = 0x03084, HPM_DEBUG = 0x03440, WPROT_9000 = 0x04ce0,
	UREG_CHICK = 0x05c00, RFH_FIRST = 0x08000, RFH_END = 0x0a000, AUX_MISC = 0x200b0,
};
/* commands: group << 8 | opcode; the long group (1) is the same command as group 0 */
enum : uint32_t {
	ALIVE = 0x01, REPLY_ERROR = 0x02, INIT_COMPLETE = 0x04, PHY_CONTEXT = 0x08, SCAN_CFG = 0x0c, SCAN_REQ = 0x0d,
	SCAN_ABORT = 0x0e, LSCAN = 0x51, LSCAN_ABORT = 0x52, LSCAN_COMPLETE = 0x6d, SOC_CFG = 0x0201, SCAN_COMPLETE = 0x0f, ADD_STA_KEY = 0x17, ADD_STA = 0x18, REMOVE_STA = 0x19, TX_CMD = 0x1c,
	SCD_QUEUE_CFG = 0x1d, TXPATH_FLUSH = 0x1e, MAC_CONTEXT = 0x28, TIME_EVENT = 0x29, TIME_EVENT_NOTIF = 0x2a,
	BINDING = 0x2b, TIME_QUOTA = 0x2c, LQ_CMD = 0x4e, PAGING = 0x4f, PHY_CFG = 0x6a, PHY_DB_NOTIF = 0x6b,
	PHY_DB = 0x6c, POWER_TABLE = 0x77, THERMAL_BACKOFF = 0x7e, NVM_ACCESS = 0x88, TX_ANT = 0x98, BT_CONFIG = 0x9b,
	MAC_PM_POWER = 0xa9, RX_PHY = 0xc0, RX_MPDU = 0xc1, MCC_UPDATE = 0xc8, MCAST_FILTER = 0xd0, SF_CFG = 0xd1,
	BEACON_FILTER = 0xd2, LTR_CONFIG = 0xee,
	TEMP_THS = 0x0404, DQA_ENABLE = 0x0500,
};
enum : uint32_t { SEP_CPU = 0xffffcccc, SEP_PAGING = 0xaaaabbbb, ALIVE_OK = 0xcafe, FRAME_INVALID = 0x55550000 };
}

struct Fake8265 {
	struct Sect { uint32_t addr; const uint8_t *data; uint32_t len; };
	struct Ap { std::string ssid; uint8_t bssid[6]; uint8_t channel; int rssi; std::string passphrase = {}; };  /* empty: open */
	/* what apSend sends: good, a wrong MIC, the last packet number again, unprotected, a key index nobody has */
	enum ApTx { Good, BadMic, Replay, Plain, NoKey };

	/* ---- what the test gives ---- */
	std::vector<Sect> init, rt;             /* firmware sections in file order, with the two separators */
	void (*onIrq)() = nullptr;
	IOPCIDevice *bus = nullptr;            /* set: without bus mastering no DMA and no message, as on a real bus */
	std::function<void(const uint8_t *, uint32_t)> onFrame;  /* every frame the driver sends, as it is on the air */
	/* a WPA2 AP's view of a protected data frame it could decrypt: header (Protected bit cleared) and payload */
	std::function<void(const uint8_t *, uint32_t)> onPlain;
	bool autoAp = true;                     /* answer probe, authentication and association by itself */
	std::vector<Ap> aps = { { "anathema", { 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x06 }, 6, -45 },
		{ "anathema", { 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x24 }, 36, -60 } };

	/* ---- what the firmware file's capability bits say; the test's fake file must say the same ---- */
	uint32_t nScanChannels = 40;            /* IWM_UCODE_TLV_N_SCAN_CHANNELS; 40 is iwm's default */
	bool bindingCdb = false;                /* CAPA 39: the 28-byte binding */
	int bcDwords = -1;                      /* byte count table unit: 1 dwords, 0 bytes, -1 either */
	bool keyApiV2 = false;                  /* API 29 (TKIP_MIC_KEYS): the 76 byte ADD_STA_KEY; the 8265's -36 file hasn't got it: 64 */

	/* ---- knobs ---- */
	int failChunk = 0;                      /* the n-th firmware chunk (from 1) never finishes */
	uint32_t goneReads = 0xffffffff;        /* 0: a window nobody answers for, on some hosts */
	bool noAlive = false, cardGone = false, badRxLen = false, needPrepare = false, requireInit = true;
	int muteCmd = -1;                       /* group << 8 | opcode that gets no answer */
	bool packPackets = true;                /* several packets in one receive buffer */
	uint32_t hwRev = 0x230, auxMisc = 0;
	/* ---- the 7000 family (7260, 3160, 7265, 7265D), from iwm(4)'s branches for it ---- */
	bool fam7000 = false;
	bool osc = false;                       /* 7260 and 3160: the oscillator and the interrupt mode have to be set */
	bool lar7 = false;                      /* the 7265D's firmware: silent without a country, heat limits of its own (its capability bits) */
	std::vector<uint32_t> landFlags;        /* what the country allows, in the order of the NVM's 39; empty: the same as the NVM */
	int landClaims = -1;                    /* the answer names so many channels, whatever is in it */
	uint16_t land = 0; int lands = 0, heatLimits = 0;       /* the country it was given; how often that and the limits came */
	uint8_t landSource = 0;
	size_t aliveLen = 68;                   /* ALIVE notice, version 1: 44 bytes, 2: 64, 3: 68; else: a form nobody knows */
	uint32_t aliveStatus = f8265reg::ALIVE_OK;
	bool scdRegister = true;                /* the scheduler's memory is in its register as well as in ALIVE */
	int macAssocs = 0, noClock = 0;         /* MAC contexts that say "associated", and those without the time of a beacon */
	bool associated = false;                /* scans have to go back to the access point's channel in between */
	bool noScanEnd = false, lateScanEnd = false, deafScan = false;  /* a stopped scan: no notice, or a late one; a scan that never ends */
	uint32_t scanOut = 0; bool scanPassive = false; std::string scanSsid; std::vector<uint8_t> scanned; uint8_t scanChans = 0;     /* the last scan as asked for */
	bool asleep = false;                    /* the MAC clock doesn't come, whoever asks for it */
	int nCmds = 0;                          /* kicks of the command queue */
	int cmdsHeld = 0;                       /* commands that ran with the MAC held awake from the kick to the answer */
	uint8_t mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
	std::map<uint16_t, std::vector<uint8_t>> nvm;
	bool groupInCard = true;                /* GUESS: the card uses a group key that was given to it (iwm never gives it one) */
	bool badMicPlain = false;               /* GUESS: a frame whose MIC is wrong comes decrypted all the same, DEC_DONE without MIC_OK */
	bool rxKeepMic = true;                  /* GUESS: after decryption the MIC stays (iwm: some firmware strips it) */

	/* ---- what happened ---- */
	int violations = 0, chunks = 0, alives = 0, scans = 0, txFrames = 0, initsDone = 0;
	std::vector<std::string> complaints;
	std::vector<uint32_t> cmdLog, unknown;

	/* ---- WPA2 ---- */
	fw2::Authenticator wpa;                 /* the AP's side of the handshakes: switches, counters, state */
	int assocStatus = -1;                   /* status code of the last association response of a WPA2 AP */
	std::string assocRefusal;               /* why it was not 0 */
	int refuseKeys = 0;                     /* 1: the group keys, 2: the pairwise ones */
	int keyInstalls = 0, keyRemovals = 0;   /* ADD_STA_KEY commands */
	int hwEncrypted = 0, hwDecrypted = 0;   /* frames the card's CCMP did */
	int apDecrypted = 0, apDeauthsHeard = 0;

	Fake8265()
	{
		self() = this;
		kitOnSleep = [] { if (self()) self()->step(); };
		makeNvm();
		hardReset();
		wpa.send = [this](const fw2::Bytes &e, bool protect) { apData(0x888e, e.data(), e.size(), false, protect ? Good : Plain); };
		wpa.later = [this](uint64_t us, std::function<void()> fn) { after(us, std::move(fn)); };
		wpa.deauth = [this](int reason) { apDeauth(reason); };
	}
	~Fake8265() { if (self() == this) { self() = nullptr; kitOnSleep = nullptr; } }
	static Fake8265 *&self() { static Fake8265 *p = nullptr; return p; }

	void violate(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
	{
		char b[256]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
		violations++; complaints.push_back(b); fprintf(stderr, "fake8265: VIOLATION: %s\n", b);
	}

	/* ---- outside events ---- */
	void setRfKill(bool on) { if (on != rfKill) { rfKill = on; intStatus |= f8265reg::INT_RF_KILL; step(); } }
	void raiseFwError() { dead = true; intStatus |= f8265reg::INT_SW_ERR; step(); }

	/* a received frame; status is the word behind it (CRC and overrun good by default). With a WPA2 AP and the default
	 * status, a protected data frame goes through the card's CCMP first. */
	void deliver(const uint8_t *f, uint32_t len, int rssi, uint8_t channel, uint32_t status = 3)
	{
		Bytes plain;
		if (status == 3 && rxCrypto(f, len, plain, status)) { f = plain.data(); len = (uint32_t)plain.size(); }
		std::vector<uint8_t> phy(68, 0), mpdu(4 + len + 4, 0);
		w16(&phy[0], 0x0100);                              /* cfg_phy_cnt 1 */
		w32(&phy[4], (uint32_t)(kitNs / 1000));
		w16(&phy[20], channel <= 14 ? 1 : 0);
		w16(&phy[22], channel);
		uint32_t e = (uint32_t)(-rssi) & 0xff;
		w32(&phy[28], e | e << 8);                         /* non_cfg_phy[1]: energy of antennas A and B */
		w32(&phy[56], channel <= 14 ? 0x420a : 0x410d);    /* 1 Mbit CCK or 6 Mbit OFDM, antenna A */
		w16(&phy[60], len);
		w16(&mpdu[0], len);
		memcpy(&mpdu[4], f, len);
		w32(&mpdu[4 + len], status);
		rxq.push_back({ packet(0, f8265reg::RX_PHY, 0x80, 0, phy), packet(0, f8265reg::RX_MPDU, 0x80, 0, mpdu) });
	}
	/* a data frame of the WPA2 AP to the station (or to all), under the PTK or the GTK; false: there is no such key */
	bool apSend(uint16_t ethertype, const uint8_t *payload, uint32_t len, bool group = false, ApTx how = Good)
	{
		bool ok = apData(ethertype, payload, len, group, how);
		step();
		return ok;
	}
	/* the group key handshake; false while there is no finished 4-way handshake or one of these is going on */
	bool rekeyGroup() { bool ok = wpa.rekeyGroup(); step(); return ok; }

	/* any other notification, for a test */
	void notify(uint32_t id, const std::vector<uint8_t> &d) { rxq.push_back({ packet(id >> 8, id, 0x80, 0, d) }); }

	/* ---- time ---- */
	void step()
	{
		if (inStep || cardGone) return;
		inStep = true;
		for (size_t i = 0; i < events.size();) {
			if (events[i].first <= kitNs) {
				auto fn = std::move(events[i].second);
				events.erase(events.begin() + i);
				fn();
				i = 0;
			} else {
				i++;
			}
		}
		if (!dead) pumpRx();
		pumpIct();
		inStep = false;
		if (onIrq && !inIrq && !kitSpin && (intStatus & intMask) && (!bus || bus->master())) {
			inIrq = true; onIrq(); inIrq = false;
		}
	}

	/* ---- registers ---- */
	uint32_t read(uint32_t r)
	{
		using namespace f8265reg;
		step();
		if (cardGone) return goneReads;
		if (r >= 0x400 && !accessOk(r, false)) return 0x5a5a5a5a;
		switch (r) {
		case HW_IF_CONFIG: return (csr[r] & ~NIC_READY) | (nicReady ? (uint32_t)NIC_READY : 0);
		case INT: intReads++; return intStatus;
		case INT_MASK: return intMask;
		case FH_INT_STATUS: return fhInt;
		case RESET: return csr[r] | (csr[r] & STOP_MASTER ? (uint32_t)MASTER_DISABLED : 0);
		case GP_CNTRL: return (csr[r] & (INIT_DONE | MAC_ACCESS)) | (clockReady() ? (uint32_t)CLOCK_READY : 0) |
				(rfKill ? 0 : (uint32_t)RF_ON);
		case HW_REV: return hwRev;
		case GIO_REG: case GP1: case GP2: case MBOX_SET: case LED: case DRAM_INT_TBL: case MAC_SHADOW: case GIO_CHICKEN:
		case HW_REV_WA: case HPET_MEM: case LINK_PWR: case INT_COALESCING: return csr[r];
		case HW_RF_ID: violate("CSR_HW_RF_ID read: the 8000 family has no radio id register"); return 0;
		case MEM_RDAT: { uint32_t v = sram[memR]; memR += 4; return v; }
		case PRPH_RDAT: return prphRead(prphR);
		case MEM_RADDR: case MEM_WADDR: case PRPH_RADDR: case PRPH_WADDR: return 0;
		case UCODE_LOAD_STATUS: if (fam7000) violate("UCODE_LOAD_STATUS read: the 7000 family has none"); return loadStatus;
		case RSSR_STATUS: return fh[RCSR_CONFIG] >> 31 ? 0 : 0x01000000;
		case TSSR_STATUS: return 0xffff0000;
		}
		if (r >= 0x1000 && r < 0x2000) return fh[r];
		violate("read of register 0x%x, which this model has no such thing", r);
		return 0;
	}

	void write(uint32_t r, uint32_t v)
	{
		using namespace f8265reg;
		step();
		if (cardGone) return;
		if (kitNs < resetUntil) { violate("write of 0x%x to 0x%x within 5 ms of a software reset", v, r); return; }
		if (r >= 0x2000 && r < 0x4000) { violate("MSI-X register 0x%x written", r); return; }
		if (r >= 0x1c80 && r < 0x1cc0) { violate("RFH register 0x%x written", r); return; }
		if (r >= 0x400 && !accessOk(r, true)) return;
		switch (r) {
		case HW_IF_CONFIG: hwIf(v); break;
		case INT: intStatus &= ~v; ictSent &= ~v; break;
		case INT_MASK: intMask = v; break;
		case FH_INT_STATUS: fhInt &= ~v; break;
		case RESET:
			if ((v & SW_RESET) && fam7000 && (prph[APMG_CLK_EN] & 0x200)) violate("software reset with the DMA clock on");
			if (!v && fam7000 && fwState != 2) { releaseCpu7000(); break; }
			if (v & SW_RESET) { hardReset(); resetUntil = kitNs + 5000000; } else csr[r] = v;
			break;
		case GP_CNTRL:
			if (v & RFKILL_WAKE_L1A) violate("RFKILL_WAKE_L1A_EN set: not on the 8000 family");
			if ((v & INIT_DONE) && !(csr[r] & INIT_DONE)) {
				if (!nicReady) violate("INIT_DONE set before the NIC_READY handshake");
				initAt = kitNs;
			}
			if (cmdOpen && cmdHeld && !(v & MAC_ACCESS)) { cmdHeld = false; violate("the MAC let go while a command is under way"); }
			csr[r] = v;
			break;
		case GP1_SET: csr[GP1] |= v; break;
		case GP1_CLR: csr[GP1] &= ~v; break;
		case DRAM_INT_TBL: csr[r] = v; ictIdx = 0; ictSent = 0; break;
		case INT_COALESCING: case GIO_REG: case GP1: case GP2: case MBOX_SET: case LED: case MAC_SHADOW:
		case GIO_CHICKEN: case HW_REV_WA: case HPET_MEM: case LINK_PWR: csr[r] = v; break;
		case MEM_RADDR: memR = v; break;
		case MEM_WADDR: memW = v; break;
		case MEM_WDAT: sram[memW] = v; memW += 4; break;
		case PRPH_RADDR: prphR = prphAddr(v); break;
		case PRPH_WADDR: prphW = prphAddr(v); break;
		case PRPH_WDAT: prphWrite(prphW, v); break;
		case HBUS_WRPTR: kick(v >> 8 & 0x1f, v & 0xff); break;
		case UCODE_LOAD_STATUS: loadStatusWrite(v); break;
		case RSCSR_WPTR:
			if (v & 7) violate("RX write pointer %u is not a multiple of 8", v);
			else if (v >= rbCount()) violate("RX write pointer %u past the ring", v);
			else rbWptr = v;
			break;
		case RCSR_CONFIG:
			if (v >> 31) {
				if (!fh[RSCSR_BASE] || !fh[RSCSR_STTS]) violate("RX DMA enabled without ring and status addresses");
				if ((v >> 16 & 3) != 0) violate("RX buffer size is not 4K");
				if (!(v & 0x1000)) violate("RX config 0x%x sends no interrupt to the host", v);
				rbHead = 0; rbWptr = 0;
			}
			fh[r] = v;
			break;
		default:
			if (r >= TCSR && r < TCSR + 0x20 * 10) { fh[r] = v; if (r == TCSR + 0x20 * 9) serviceChannel(v); break; }
			if (r >= 0x1000 && r < 0x2000) { fh[r] = v; break; }
			violate("write of 0x%x to register 0x%x, which this model has no such thing", v, r);
		}
	}

	void write8(uint32_t r, uint8_t v)
	{
		step();
		if (cardGone) return;
		if (r != f8265reg::INT_COALESCING && r != f8265reg::INT_PERIODIC) { violate("byte write to register 0x%x", r); return; }
		csr[r] = v;
	}

private:
	struct Queue { bool enabled = false; uint32_t rd = 0, wr = 0; };
	typedef std::vector<uint8_t> Bytes;

	/* registers and device state: all cleared by a software reset (NIC_READY stays) */
	std::map<uint32_t, uint32_t> csr, fh, prph, sram;
	uint32_t intReads = 0, intStatus = 0, intMask = 0, fhInt = 0, memR = 0, memW = 0, prphR = 0, prphW = 0;
	bool nicReady = false, prepared = false, rfKill = false, dead = false, inStep = false, inIrq = false;
	uint64_t resetUntil = 0, initAt = 0, preparedAt = 0;
	uint32_t ictIdx = 0, ictSent = 0;
	std::deque<std::pair<uint64_t, std::function<void()>>> events;
	int oscBefore = 0, oscAfter = 0; uint64_t dmaClockAt = 0; bool rfkillCleared = false;
	bool cmdHeld = false, cmdOpen = false;  /* 7000: a command is under way, and since its kick the MAC access stood */
	/* RX */
	uint32_t rbHead = 0, rbWptr = 0;
	std::deque<std::vector<Bytes>> rxq;
	/* TX */
	Queue q[31];
	/* firmware load: 0 idle, 1 loading, 2 running */
	int fwState = 0, image = 0, cpu = 1, secInCpu = 0;
	size_t pos = 0;
	uint32_t off = 0, loadStatus = 0;
	bool cpuReleased = false, secDone = false, chunkBusy = false;
	bool initRan = false;                   /* kept over resets */
	/* firmware state */
	bool pagingDone = false, scanCfg = false, scanning = false, bound = false;
	bool phyUp[3] = {}, macUp[4] = {}, sta[16] = {};
	uint8_t phyChan[3] = {};
	int boundPhy = 0; uint32_t quota = 0;   /* without a share of the air no data goes out */
	size_t phyDbGot = 0;
	uint32_t teUid = 0, scanUid = 0;
	/* keys in the card, by key offset */
	struct Key { bool used = false, group = false; uint8_t sta = 0, id = 0, k[16] = {}; };
	Key keys[16];                           /* GUESS: 16 offsets; iwm only ever uses offset 0 */
	uint8_t staAddr[16][6] = {};
	const Ap *wpaAp = nullptr;              /* the WPA2 AP the station is associated with */

	static void w16(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; }
	static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
	static uint32_t r16(const uint8_t *p) { return p[0] | p[1] << 8; }
	static uint32_t r32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

	uint8_t *dma(uint64_t pa, size_t len, const char *what)
	{
		if (bus && !bus->master()) { violate("DMA %s: bus mastering is off", what); return nullptr; }
		uint8_t *p = kitDma(pa, len);
		if (!p) violate("DMA %s: 0x%llx+%zu is not inside a live block", what, (unsigned long long)pa, len);
		return p;
	}

	void after(uint64_t us, std::function<void()> fn) { events.push_back({ kitNs + us * 1000, std::move(fn) }); }

	void hardReset()
	{
		csr.clear(); fh.clear(); prph.clear(); sram.clear(); events.clear(); rxq.clear();
		intStatus = intMask = fhInt = 0; initAt = 0; ictIdx = ictSent = 0; rbHead = rbWptr = 0; dead = false;
		for (auto &x : q) x = Queue();
		fwState = 0; cpu = 1; secInCpu = 0; pos = 0; off = 0; loadStatus = 0; cpuReleased = secDone = chunkBusy = false;
		pagingDone = scanCfg = scanning = bound = false; phyDbGot = 0;
		land = 0; heatLimits = 0; oscBefore = oscAfter = 0; dmaClockAt = 0; rfkillCleared = false; cmdHeld = cmdOpen = false;
		memset(phyUp, 0, sizeof phyUp); memset(macUp, 0, sizeof macUp); memset(sta, 0, sizeof sta);
		for (auto &k : keys) k = Key();
		memset(staAddr, 0, sizeof staAddr);
		wpaAp = nullptr; wpa.reset();           /* the timers went with the events */
	}

	bool clockReady() { return !asleep && (csr[f8265reg::GP_CNTRL] & f8265reg::INIT_DONE) && kitNs >= initAt + 20000; }

	/* PRPH, SRAM and FH need the MAC kept awake; iwm kicks queues and the RX write pointer without it */
	bool accessOk(uint32_t r, bool wr)
	{
		using namespace f8265reg;
		if (r == HBUS_WRPTR || r == RSCSR_WPTR) {
			if (!clockReady()) { violate("register 0x%x used with the MAC clock off", r); return false; }
			return true;
		}
		if (!(csr[GP_CNTRL] & MAC_ACCESS) || !clockReady()) {
			violate("%s of 0x%x without MAC_ACCESS_REQ granted", wr ? "write" : "read", r);
			return false;
		}
		return true;
	}

	void hwIf(uint32_t v)
	{
		using namespace f8265reg;
		if ((v & PREPARE) && !prepared) { prepared = true; preparedAt = kitNs; }
		if ((v & NIC_READY) && (!needPrepare || (prepared && kitNs >= preparedAt + 1000000))) nicReady = true;
		csr[HW_IF_CONFIG] = v & ~NIC_READY;
	}

	uint32_t prphAddr(uint32_t v)
	{
		if ((v >> 24) != 3) violate("PRPH address 0x%x without the 3 << 24 byte-enable bits", v);
		return v & 0xfffff;
	}

	/* what the 7000 has and has not; the oscillator wants two reads before its bit is set and two after */
	void only8000(uint32_t a, const char *how)
	{
		using namespace f8265reg;
		if (a == WFPM_CTRL || a == AUX_MISC || a == WFMP_MAC0 || a == WFMP_MAC1 || a == SB1 || a == SB2)
			violate("PRPH register 0x%x %s: the 7000 family has no such thing", a, how);
	}
	void ready7000(const char *for_)
	{
		using namespace f8265reg;
		if (osc && !(oscBefore >= 2 && (prph[OSC_CLK] & 8) && oscAfter >= 2)) violate("%s: the oscillator isn't set as the 7260 wants it (%d reads, 0x%x, %d reads)", for_, oscBefore, prph[OSC_CLK], oscAfter);
		if (!(prph[APMG_CLK_EN] & 0x200) || kitNs < dmaClockAt + 20000) violate("%s: the DMA clock isn't on for 20 us", for_);
		if (!(prph[APMG_PCIDEV] & 0x800)) violate("%s: L1 isn't off", for_);
		if (!rfkillCleared) violate("%s: the RF-kill bit of APMG_RTC_INT_STT isn't cleared", for_);
		if ((prph[APMG_PS] & 0x03400000) != 0x00400000) violate("%s: APMG_PS_CTRL 0x%x", for_, prph[APMG_PS]);
		if ((csr[INT_COALESCING] >> 31) != (osc ? 1u : 0u)) violate("%s: INT_COALESCING 0x%x", for_, csr[INT_COALESCING]);
		if ((csr[HW_IF_CONFIG] & 0xf) != (hwRev & 0xf)) violate("%s: step and dash in HW_IF_CONFIG 0x%x, revision 0x%x", for_, csr[HW_IF_CONFIG], hwRev);
		if (!(csr[GIO_CHICKEN] & 0x20000000)) violate("%s: the L0S exit timer isn't off", for_);
	}
	uint32_t prphRead(uint32_t a)
	{
		using namespace f8265reg;
		if (fam7000) {
			only8000(a, "read");
			if (a == OSC_CLK) { if (prph[a] & 8) oscAfter++; else oscBefore++; if (!osc) violate("the 7265's oscillator touched"); }
			if (a == SCD_SRAM_BASE && !scdRegister) return 0;
			if (a >= 0x3000 && a < 0x3100) return prph[a];
		}
		if (a >= RFH_FIRST && a < RFH_END) { violate("RFH PRPH register 0x%x read", a); return 0; }
		if (a == HPM_DEBUG || a == WPROT_9000) violate("9000 persistence register 0x%x read", a);
		if (a == SCD_SRAM_BASE) return 0x800000;
		if (a == AUX_MISC) return auxMisc;
		if (a == WFMP_MAC0) return (uint32_t)mac[0] << 24 | mac[1] << 16 | mac[2] << 8 | mac[3];
		if (a == WFMP_MAC1) return mac[4] << 8 | mac[5];
		return prph[a];
	}

	void prphWrite(uint32_t a, uint32_t v)
	{
		using namespace f8265reg;
		if (fam7000) {
			only8000(a, "written");
			if (a == OSC_CLK && !osc) violate("the 7265's oscillator touched");
			if (a >= 0x3000 && a < 0x3100) {
				if (a == APMG_CLK_EN) { if (v & 0x200) { prph[a] |= 0x200; dmaClockAt = kitNs; } }
				else if (a == APMG_CLK_DIS) {
					for (int c = 0; c < 8; c++) if (fh[TCSR + 0x20 * c] >> 31) violate("DMA clock off with TX channel %d on", c);
					if (rxOn()) violate("DMA clock off with RX DMA on");
					prph[APMG_CLK_EN] &= ~v;
				}
				else if (a == APMG_RTC_INT) { if (v == 0x10000000) rfkillCleared = true; }
				else if (a == APMG_PS || a == APMG_PCIDEV) prph[a] = v;
				else violate("APMG register 0x%x written", a);
				return;
			}
		}
		if (a >= RFH_FIRST && a < RFH_END) { violate("RFH PRPH register 0x%x written", a); return; }
		if (a == HPM_DEBUG || a == WPROT_9000) { violate("9000 persistence register 0x%x written", a); return; }
		if (a == UREG_CHICK) { violate("UREG_CHICK written: only for MSI-X capable families"); return; }
		if (a >= 0x3000 && a < 0x3100 && a != RELEASE_CPU_RESET && a != WFPM_CTRL /* iwm_attach */) violate("APMG register 0x%x written: 7000 family only", a);
		if (a == RELEASE_CPU_RESET && (v & RELEASE_CPU_BIT)) cpuReleased = true;
		prph[a] = v;
	}

	/* ---- firmware load ---- */
	void serviceChannel(uint32_t v)
	{
		using namespace f8265reg;
		if (!(v >> 31)) return;
		uint32_t dst = fh[SRVC_SRAM], c0 = fh[TFDIB + 72], c1 = fh[TFDIB + 76], len = c1 & 0x0fffffff;
		if (v != 0x80100000) violate("service channel config 0x%x, not enable | host interrupt at end", v);
		if (fh[TCSR + 0x128] != (1u << 20 | 1u << 12 | 3)) violate("service channel buffer status 0x%x", fh[TCSR + 0x128]);
		if (chunkBusy) { violate("firmware chunk started while one is in flight"); return; }
		if (fwState == 2) { violate("firmware chunk while firmware runs (no reset)"); return; }
		if (fam7000) ready7000("firmware chunk");
		else if (!cpuReleased) violate("firmware chunk before RELEASE_CPU_RESET");
		bool ext = dst >= 0x40000 && dst <= 0x57fff;
		if (ext != (bool)(prph[LMPM_CHICK] & 1)) violate("chunk at 0x%x with the extended address bit %d", dst, !ext);
		if (!len || len > 0x20000) { violate("firmware chunk of %u bytes", len); return; }
		const uint8_t *d = dma(c0 | (uint64_t)(c1 >> 28) << 32, len, "firmware chunk");
		if (!d) return;
		if (fwState == 0) {
			auto matches = [&](const std::vector<Sect> &l) {
				return !l.empty() && l[0].addr == dst && len <= l[0].len && !memcmp(l[0].data, d, len);
			};
			bool mi = matches(init), mr = matches(rt);
			if (!mi && !mr) { violate("first chunk (0x%x, %u) starts neither image", dst, len); return; }
			image = mi && !(mr && initRan) ? 1 : 2;
			if (image == 2 && requireInit && !initRan) violate("runtime image loaded before the INIT image ran");
			fwState = 1;
		}
		const std::vector<Sect> &l = image == 1 ? init : rt;
		if (secDone) violate("next section started before UCODE_LOAD_STATUS reported the last one");
		if (pos >= l.size() || l[pos].addr == SEP_CPU || l[pos].addr == SEP_PAGING) { violate("chunk 0x%x after CPU%d's last section", dst, cpu); return; }
		const Sect &s = l[pos];
		if (dst != s.addr + off || len > s.len - off) { violate("chunk 0x%x+%u, expected 0x%x+%u", dst, len, s.addr + off, s.len - off); return; }
		if (memcmp(s.data + off, d, len)) violate("chunk at 0x%x has the wrong contents", dst);
		if (++chunks == failChunk) return;
		chunkBusy = true;
		uint32_t slen = s.len;
		after(20, [this, len, slen] {
			chunkBusy = false;
			off += len;
			if (off == slen) { off = 0; pos++; secInCpu++; secDone = !fam7000; }
			fhInt |= 2;
			intStatus |= INT_FH_TX;
		});
	}

	/* iwm_load_firmware_7000: interrupts on, then 0 into CSR_RESET starts the CPU */
	void releaseCpu7000()
	{
		const std::vector<Sect> &l = image == 2 ? rt : init;
		if (fwState != 1 || chunkBusy || off || pos >= l.size() || l[pos].addr != f8265reg::SEP_CPU) { violate("CPU started with the image not complete (state %d, section %zu)", fwState, pos); return; }
		if (!(intMask & f8265reg::INT_ALIVE)) violate("CPU started with the ALIVE interrupt off");
		after(200, [this] { if (fwState == 1) startFirmware(); });
	}

	void loadStatusWrite(uint32_t v)
	{
		using namespace f8265reg;
		if (fam7000) { violate("UCODE_LOAD_STATUS written: the 7000 family has none"); return; }
		const std::vector<Sect> &l = image == 2 ? rt : init;
		int shift = cpu == 1 ? 0 : 16;
		uint32_t all = cpu == 1 ? 0xffff : 0xffffffff;
		if (fwState != 1) { violate("UCODE_LOAD_STATUS 0x%x written with no load going on", v); return; }
		if (v == all) {
			bool atEnd = pos >= l.size() || l[pos].addr == (cpu == 1 ? SEP_CPU : SEP_PAGING);
			if (!atEnd || off) violate("CPU%d closed with sections missing (at section %zu of %zu)", cpu, pos, l.size());
			loadStatus = v;
			secDone = false;
			if (cpu == 1) { cpu = 2; secInCpu = 0; pos++; return; }
			if (atEnd && !off) after(200, [this] { startFirmware(); });
			return;
		}
		uint32_t want = loadStatus | ((1u << secInCpu) - 1) << shift;
		if (!secDone || v != want) violate("UCODE_LOAD_STATUS 0x%x, expected 0x%x", v, want);
		secDone = false;
		loadStatus = v;
	}

	bool rxOn() { return fh[f8265reg::RCSR_CONFIG] >> 31; }

	void startFirmware()
	{
		using namespace f8265reg;
		fwState = 2;
		if (!rxOn()) violate("firmware started with RX DMA not set up");
		if (noAlive) return;
		Bytes a(68, 0);                                     /* iwm_alive_resp_v3 */
		w16(&a[0], aliveStatus);
		w16(&a[2], rfKill ? 1 : 0);
		w32(&a[20], 0x800100);                              /* error table */
		w32(&a[24], 0x800200);                              /* log table */
		w32(&a[40], 0x800000);                              /* scd_base_ptr */
		w32(&a[60], 0x800300);                              /* umac error table */
		if (fam7000) {
			if (aliveLen == 68) { w32(&a[4], 1); w32(&a[8], 17); }
			else { a[4] = 1; a[5] = 17; w32(&a[60], 0); if (aliveLen == 64) w32(&a[56], 0x800300); }
			a.resize(aliveLen);
		}
		notify(ALIVE, a);
		intStatus |= INT_ALIVE;
		alives++;
	}

	/* ---- RX ---- */
	uint32_t rbCount() { uint32_t log = fh[f8265reg::RCSR_CONFIG] >> 20 & 0xf; return rxOn() ? 1u << log : 256; }

	static Bytes packet(uint32_t group, uint32_t op, uint32_t qid, uint32_t idx, const Bytes &d)
	{
		Bytes p(8 + d.size());
		w32(&p[0], 4 + (uint32_t)d.size());
		p[4] = op; p[5] = group; p[6] = idx; p[7] = qid;
		if (!d.empty()) memcpy(&p[8], d.data(), d.size());
		return p;
	}

	void pumpRx()
	{
		using namespace f8265reg;
		while (!rxq.empty() && rxOn() && rbHead != rbWptr) {
			uint8_t *desc = dma((uint64_t)fh[RSCSR_BASE] << 8, rbCount() * 4, "RX descriptors");
			uint8_t *stat = dma((uint64_t)fh[RSCSR_STTS] << 4, 12, "RX status");
			if (!desc || !stat) { rxq.clear(); return; }
			uint8_t *rb = dma((uint64_t)r32(desc + rbHead * 4) << 8, 4096, "RX buffer");
			if (!rb) { rxq.clear(); return; }
			memset(rb, 0, 4096);
			size_t o = 0;
			while (!rxq.empty()) {
				size_t need = 0;
				for (auto &p : rxq.front()) need += (p.size() + 63) & ~63u;
				if (o + need > 4096) break;
				for (auto &p : rxq.front()) {
					memcpy(rb + o, p.data(), p.size());
					if (badRxLen) { w32(rb + o, 0x3fff); badRxLen = false; }
					o += (p.size() + 63) & ~63u;
				}
				rxq.pop_front();
				if (!packPackets) break;
			}
			if (!o) { violate("a packet too big for one RX buffer"); rxq.pop_front(); continue; }
			if (o + 8 <= 4096) w32(rb + o, FRAME_INVALID);
			rbHead = (rbHead + 1) % rbCount();
			w16(stat, rbHead);                                  /* closed_rb_num */
			fhInt |= 1 << 16;
			intStatus |= INT_FH_RX;
		}
	}

	void pumpIct()
	{
		uint32_t reg = csr[f8265reg::DRAM_INT_TBL], cause = intStatus & intMask & ~ictSent;
		if (!(reg >> 31) || !cause) return;
		uint8_t *t = dma((uint64_t)(reg & 0x07ffffff) << 12, 4096, "interrupt table");
		if (!t) return;
		uint32_t v = (cause & 0xff) | (cause >> 16 & 0xff00);
		w32(t + ictIdx * 4, r32(t + ictIdx * 4) | v);
		ictIdx = (ictIdx + 1) % 1024;
		ictSent |= cause;
	}

	/* ---- TX queues ---- */
	uint32_t cbbc(uint32_t n)
	{
		using namespace f8265reg;
		return fh[n < 16 ? CBBC0 + 4 * n : n < 20 ? CBBC16 + 4 * (n - 16) : CBBC20 + 4 * (n - 20)];
	}

	void kick(uint32_t n, uint32_t wr)
	{
		using namespace f8265reg;
		if (n >= 31) { violate("write pointer for queue %u", n); return; }
		Queue &x = q[n];
		uint32_t stts = prph[SCD + 0x10c + n * 4];
		if (n == 0 && (stts >> 3 & 1) && (prph[SCD_EN_CTRL] & 1)) x.enabled = true;
		if (!x.enabled) { x.rd = x.wr = wr; return; }
		if (n == 0 && fam7000) {
			if (!sram[0x800000 + 0x600 + 4]) violate("the command queue's context isn't in the scheduler's memory");
			if (prph[APMG_PCIDEV] & 0x800) violate("a command with L1 still off");
			nCmds++; cmdOpen = true; cmdHeld = csr[GP_CNTRL] & MAC_ACCESS;
			if (!cmdHeld) violate("a command kicked without the MAC held awake");
		}
		x.wr = wr;
		after(20, [this, n] { runQueue(n); });
	}

	void runQueue(uint32_t n)
	{
		using namespace f8265reg;
		while (q[n].rd != q[n].wr && !dead) {
			uint32_t i = q[n].rd;
			q[n].rd = (i + 1) & 0xff;
			if (fwState != 2) { violate("queue %u kicked with no firmware running", n); return; }
			if (!cbbc(n) || !prph[SCD_DRAM_BASE] || !prph[SCD_TXFACT] || !fh[FH_KW]) {
				violate("queue %u used before CBBC, SCD DRAM base, TXFACT and keep-warm are set", n);
				return;
			}
			for (int c = 0; c < 8; c++)
				if (!(fh[TCSR + 0x20 * c] >> 31)) { violate("queue %u used with TX DMA channel %d off", n, c); return; }
			uint8_t *tfd = dma(((uint64_t)cbbc(n) << 8) + i * 128, 128, "TFD");
			uint8_t *bc = dma(((uint64_t)prph[SCD_DRAM_BASE] << 10) + n * 640, 640, "byte count table");
			if (!tfd || !bc) return;
			uint32_t tbs = tfd[3] & 0x1f, tb0 = 0;
			uint64_t tb0Pa = 0;
			Bytes b;
			if (!tbs || tbs > 20) { violate("queue %u slot %u has %u TBs", n, i, tbs); continue; }
			for (uint32_t t = 0; t < tbs; t++) {
				const uint8_t *e = tfd + 4 + t * 6;
				uint64_t pa = r32(e) | (uint64_t)(r16(e + 4) & 0xf) << 32;
				uint32_t len = r16(e + 4) >> 4;
				const uint8_t *p = dma(pa, len, "TB");
				if (!p) return;
				if (!t) { tb0 = len; tb0Pa = pa; }
				b.insert(b.end(), p, p + len);
			}
			uint32_t ent = r16(bc + i * 2);
			if (!ent) violate("queue %u slot %u has no byte count entry", n, i);
			if (i < 64 && r16(bc + (256 + i) * 2) != ent) violate("queue %u slot %u: byte count not duplicated at 256+idx", n, i);
			if (b.size() < 4) { violate("queue %u: %zu byte command", n, b.size()); continue; }
			if (n == 0) command(b, i);
			else txFrame(n, i, b, tb0, tb0Pa, ent);
		}
	}

	void answer(uint32_t group, uint32_t op, uint32_t idx, const Bytes &d)
	{
		if (cmdOpen && cmdHeld) cmdsHeld++;
		cmdOpen = false;
		rxq.push_back({ packet(group, op, 0, idx, d) });
	}

	bool chanOk(uint32_t c)
	{
		return (c >= 1 && c <= 14) || (c >= 36 && c <= 64 && !(c % 4)) || (c >= 100 && c <= 144 && !(c % 4)) ||
		       (c >= 149 && c <= 165 && c % 4 == 1);
	}

	bool want(const char *what, size_t len, size_t exp)
	{
		if (len != exp) violate("%s is %zu bytes, this firmware takes %zu", what, len, exp);
		return len == exp;
	}

	/* a context action against what exists: 1 add, 2 modify, 3 remove */
	void action(const char *what, uint32_t a, bool &up)
	{
		if (a == 1) { if (up) violate("%s added twice", what); up = true; }
		else if (a == 2 || a == 3) { if (!up) violate("%s %s before it was added", what, a == 2 ? "modified" : "removed"); if (a == 3) up = false; }
		else violate("%s action %u", what, a);
	}

	static Bytes phyDbSection(int i)
	{
		uint32_t type = i == 0 ? 1 : i == 1 ? 2 : i < 11 ? 4 : 5, group = i < 2 ? 0 : (i - 2) % 9;
		uint32_t len = type == 1 ? 16 : type == 2 ? 32 : type == 4 ? 16 : 8;
		Bytes d(4 + len, (uint8_t)(0x40 + i));
		w16(&d[0], type); w16(&d[2], len);
		if (type >= 4) { w16(&d[4], group); w16(&d[6], 0); }
		if (type == 5) { w16(&d[8], group == 8 ? 63 : 6 * group + 5); w16(&d[10], 0); }
		return d;
	}

	void command(const Bytes &b, uint32_t idx)
	{
		using namespace f8265reg;
		uint32_t group = b[1], op = b[0], hdr = group ? 8 : 4;
		if (b[2] != idx || b[3] != 0) violate("command header says queue %u slot %u, it is in queue 0 slot %u", b[3], b[2], idx);
		if (b.size() < hdr) { violate("short command"); return; }
		const uint8_t *d = b.data() + hdr;
		size_t len = b.size() - hdr;
		if (group && r16(&b[4]) != len) violate("command 0x%x wide header length %u, %zu bytes follow", op, r16(&b[4]), len);
		uint32_t id = group == 1 ? op : group << 8 | op;
		cmdLog.push_back(id);
		if ((int)id == muteCmd) { cmdOpen = false; return; }     /* the driver gives up on it by and by */
		if (fwState == 2 && image == 2 && !pagingDone && id != PAGING) {
			for (auto &s : rt)
				if (s.addr == SEP_PAGING) { violate("command 0x%x before the paging command", id); pagingDone = true; }
		}
		Bytes rsp(4, 0);
		bool isRt = image == 2;
		if (fam7000 && (id == SCAN_CFG || id == SCAN_REQ || id == SCAN_ABORT || id == SOC_CFG || (!lar7 && (id == MCC_UPDATE || id == TEMP_THS)) || id == PAGING))
			violate("command 0x%x: this firmware has none", id);
		switch (id) {
		case DQA_ENABLE: if (want("DQA_ENABLE", len, 4) && r32(d) != 0) violate("DQA command queue %u", r32(d)); break;
		case PHY_CFG:
			want("PHY_CONFIGURATION", len, 12);
			if (!isRt) {
				after(500, [this] {
					for (int i = 0; i < 20; i++) notify(PHY_DB_NOTIF, phyDbSection(i));
					notify(INIT_COMPLETE, Bytes(4, 0));
					initRan = true; initsDone++;
				});
			} else if (phyDbGot != 20) {
				violate("PHY_CONFIGURATION after %zu of 20 PHY DB sections", phyDbGot);
			}
			break;
		case PHY_DB: {
			if (!isRt) violate("PHY_DB sent to the INIT image");
			if (phyDbGot >= 20) { violate("more PHY DB sections than the INIT image gave"); break; }
			Bytes e = phyDbSection((int)phyDbGot++);
			if (len != e.size() || memcmp(d, e.data(), len)) violate("PHY DB section %zu is not what the INIT image gave", phyDbGot - 1);
			break;
		}
		case TX_ANT: want("TX_ANT_CONFIGURATION", len, 4); break;
		case SF_CFG: want("SF_CFG", len, 92); break;
		case BT_CONFIG: want("BT_CONFIG", len, 8); break;
		case LTR_CONFIG: want("LTR_CONFIG", len, 32); break;
		case TEMP_THS: want("TEMP_REPORTING_THRESHOLDS", len, 20); heatLimits++; break;
		case THERMAL_BACKOFF: want("THERMAL_BACKOFF", len, 4); break;
		case POWER_TABLE: want("POWER_TABLE", len, 4); break;
		case MAC_PM_POWER: want("MAC_PM_POWER_TABLE", len, 40); break;
		case BEACON_FILTER: want("BEACON_FILTERING", len, 44); break;
		case MCAST_FILTER: if (len >= 12) want("MCAST_FILTER", len, 12 + ((d[2] * 6 + 3) & ~3)); else want("MCAST_FILTER", len, 12); break;
		case NVM_ACCESS: {
			if (!want("NVM_ACCESS", len, 8)) break;
			uint32_t type = r16(d + 2), o = r16(d + 4), n = r16(d + 6);
			if (d[0] != 0) violate("NVM write");
			if (n > 2048) violate("NVM read of %u bytes; one receive buffer holds 2048", n);
			Bytes &s = nvm[type];
			uint32_t got = o < s.size() ? (uint32_t)s.size() - o : 0;
			if (got > n) got = n;
			if (got > 2048) got = 2048;
			rsp.assign(8 + got, 0);
			w16(&rsp[0], o); w16(&rsp[2], got); w16(&rsp[4], type); w16(&rsp[6], s.empty() || o > s.size() ? 1 : 0);
			if (got) memcpy(&rsp[8], &s[o], got);
			break;
		}
		case PAGING: paging(d, len); break;
		case SCD_QUEUE_CFG: {
			if (!want("SCD_QUEUE_CFG", len, 12)) break;
			uint32_t n = d[3];
			if (n == 0 || n >= 31) { violate("SCD_QUEUE_CFG for queue %u", n); break; }
			if (d[4]) {
				if (!cbbc(n)) violate("queue %u enabled with no TFD ring address", n);
				if ((r16(d + 8) & 0xff) != q[n].rd) violate("queue %u: ssn %u but write pointer %u", n, r16(d + 8), q[n].rd);
			}
			q[n].enabled = d[4];
			rsp = { d[0], d[1], d[2], d[3] };
			break;
		}
		case ADD_STA: {
			if (!want("ADD_STA", len, fam7000 ? 44 : 48)) break;
			uint32_t s = d[16];
			if (s >= 16) { violate("station %u", s); break; }
			if (d[0]) { if (!sta[s]) violate("station %u modified before it was added", s); }
			else { if (sta[s]) violate("station %u added twice", s); }
			uint32_t mid = r32(d + 4) & 0xff;
			if (mid < 4 && !macUp[mid]) violate("station %u added on MAC %u, which does not exist", s, mid);
			if (fam7000 ? d[35] != 0 : s == 1 && d[35] != 4) violate("aux station type %u", d[35]);
			if (!d[0]) { memcpy(staAddr[s], d + 8, 6); dropKeys(s); }
			sta[s] = true;
			w32(&rsp[0], 1);
			break;
		}
		case REMOVE_STA:
			if (want("REMOVE_STA", len, 4)) { if (d[0] >= 16 || !sta[d[0]]) violate("removing station %u", d[0]); else { sta[d[0]] = false; dropKeys(d[0]); } }
			w32(&rsp[0], 1);
			break;
		case ADD_STA_KEY:
			if (refuseKeys & (r16(d + 2) & 1 << 14 ? 1 : 2) && !(r16(d + 2) & 1 << 11)) { w32(&rsp[0], 2); break; }
			addStaKey(d, len);
			w32(&rsp[0], 1);
			break;
		case PHY_CONTEXT: {
			if (!want("PHY_CONTEXT", len, 36)) break;
			uint32_t i = r32(d) & 0xff, band = d[16], ch = d[17];
			if (i >= 3) { violate("PHY context %u", i); break; }
			action("PHY context", r32(d + 4), phyUp[i]);
			if (!chanOk(ch) || band != (ch <= 14 ? 1u : 0u)) violate("PHY context channel %u band %u", ch, band);
			phyChan[i] = ch;
			break;
		}
		case MAC_CONTEXT: {
			if (!want("MAC_CONTEXT", len, 148)) break;
			uint32_t i = r32(d) & 0xff;
			if (i >= 4) { violate("MAC context %u", i); break; }
			action("MAC context", r32(d + 4), macUp[i]);
			if (r32(d + 4) != 3 && memcmp(d + 16, mac, 6)) violate("MAC context has not the card's address");
			if (r32(d + 4) != 3 && r32(d + 100)) { macAssocs++; if (!r32(d + 104) || !r32(d + 140)) noClock++; }
			break;
		}
		case BINDING: {
			if (!want("BINDING_CONTEXT", len, bindingCdb ? 28 : 24)) break;
			uint32_t i = r32(d) & 0xff, a = r32(d + 4), m = r32(d + 8) & 0xff;
			if (i >= 3 || !phyUp[i]) violate("binding on PHY context %u, which does not exist", i);
			if (a != 3 && (m >= 4 || !macUp[m])) violate("binding of MAC %u, which does not exist", m);
			action("binding", a, bound);
			if (i < 3) boundPhy = i;
			break;
		}
		case TIME_QUOTA:
			if (want(fam7000 ? "TIME_QUOTA (without low latency)" : "TIME_QUOTA (with low latency)", len, fam7000 ? 48 : 64)) {
				if (r32(d + 4) && !bound) violate("time quota with no binding");
				if ((r32(d) & 0xff) != boundPhy) violate("time quota for binding %u, not %u", r32(d) & 0xff, boundPhy);
				for (size_t e = len / 4; e < len; e += len / 4) if (r32(d + e) != 0xffffffff) violate("time quota for a binding 0x%x that does not exist", r32(d + e));
				quota = r32(d + 4);
			}
			break;
		case TIME_EVENT: {
			if (!want("TIME_EVENT", len, 36)) break;
			uint32_t mid = r32(d) & 0xff, a = r32(d + 4), dur = r32(d + 28), uid = ++teUid;
			if (mid >= 4 || !macUp[mid]) violate("time event for MAC %u, which does not exist", mid);
			rsp.assign(16, 0);
			w32(&rsp[4], r32(d + 8)); w32(&rsp[8], uid); w32(&rsp[12], r32(d));
			if (a == 1) {
				uint32_t idc = r32(d);
				auto ev = [this, uid, idc](uint32_t what) {
					Bytes e(24, 0);
					w32(&e[8], uid); w32(&e[12], idc); w32(&e[16], what); w32(&e[20], 1);
					notify(TIME_EVENT_NOTIF, e);
				};
				after(100, [ev] { ev(1); });
				after((uint64_t)dur * 1024 + 100, [ev] { ev(2); });
			}
			break;
		}
		case LQ_CMD: if (want("LQ_CMD", len, 88) && d[0] >= 16) violate("LQ_CMD for station %u", d[0]); break;
		case TXPATH_FLUSH: want("TXPATH_FLUSH", len, 8); break;
		case MCC_UPDATE: {
			if (!want("MCC_UPDATE", len, 28)) break;
			if (fam7000) {
				if (!isRt) violate("a country for the INIT image");
				land = r16(d); landSource = d[2]; lands++;
				rsp.assign(16 + 4 * 39, 0);
				w16(&rsp[4], land); w32(&rsp[12], landClaims < 0 ? 39 : (uint32_t)landClaims);
				for (size_t i = 0; i < 39; i++) w32(&rsp[16 + 4 * i], landFlags.empty() ? r16(&nvm[1][0x40 + 2 * i]) : landFlags[i]);
				break;
			}
			rsp.assign(16 + 4 * 51, 0);                 /* resp v3 */
			w16(&rsp[4], r16(d)); w32(&rsp[12], 51);
			for (int i = 0; i < 51; i++) w32(&rsp[16 + 4 * i], r16(&nvm[3][2 * i]));
			break;
		}
		case LSCAN: if (fam7000) lscan(d, len); else violate("the old scan command"); break;
		case LSCAN_ABORT:
			want("SCAN_OFFLOAD_ABORT", len, 0);
			w32(&rsp[0], scanning ? 1 : 2);
			if (scanning) { scanning = false; if (!noScanEnd) after(lateScanEnd ? 400000 : 100, [this] { scanComplete(2); }); }
			break;
		case SCAN_CFG:
			want("SCAN_CFG", len, 36 + nScanChannels);
			if (!sta[1]) violate("scan configuration before the aux station");
			scanCfg = true;
			break;
		case SCAN_REQ: scan(d, len); break;
		case SCAN_ABORT:
			want("SCAN_ABORT", len, 8);
			if (scanning) { scanning = false; after(100, [this] { scanComplete(2); }); }
			break;
		default:
			unknown.push_back(id);
			Bytes e(20, 0);                             /* iwm_error_resp */
			e[4] = op; w16(&e[6], idx);
			answer(0, REPLY_ERROR, idx, e);
			return;
		}
		answer(group, op, idx, rsp);
	}

	/* iwm_set_key / iwm_set_key_v1 / iwm_delete_key: struct iwm_add_sta_key_cmd (76) or _v1 (64), the same first 52 bytes */
	void addStaKey(const uint8_t *d, size_t len)
	{
		if (!want(keyApiV2 ? "ADD_STA_KEY (v2)" : "ADD_STA_KEY (v1)", len, keyApiV2 ? 76 : 64)) return;
		uint32_t s = d[0], off = d[1], f = r16(d + 2), id = f >> 8 & 3;
		if (s >= 16 || !sta[s]) { violate("key for station %u, which does not exist", s); return; }
		if (off >= 16) { violate("key offset %u", off); return; }
		if (!(f & 1 << 3)) violate("key flags 0x%x without WEP_KEY_MAP", f);
		Key &k = keys[off];
		if (f & 1 << 11) {                                  /* IWM_STA_KEY_NOT_VALID */
			if (f & 7) violate("removing a key with encryption type %u, not NO_ENC", f & 7);
			if (!k.used || k.sta != s || k.id != id) violate("removing key %u of station %u at offset %u, which holds no such key", id, s, off);
			else { k = Key(); keyRemovals++; }
			return;
		}
		bool group = f & 1 << 14;
		if ((f & 7) != 2) { violate("key flags 0x%x: not CCM", f); return; }
		if (f & ~0x430fu) violate("key flags 0x%x: MFP, 13 byte WEP or unknown bits", f);
		if (!group && id) violate("pairwise key with key index %u", id);
		if (group && !id) violate("group key with key index 0");
		if (k.used && (k.sta != s || k.group != group))
			violate("key offset %u written over the %s key of station %u", off, k.group ? "group" : "pairwise", k.sta);
		for (auto &o : keys)
			if (o.used && o.sta == s && o.group == group && o.id == id) o = Key();
		k.used = true; k.group = group; k.sta = s; k.id = id;
		memcpy(k.k, d + 4, 16);
		keyInstalls++;
	}
	void dropKeys(uint32_t s)
	{
		for (auto &k : keys)
			if (k.used && k.sta == s) k = Key();
	}
	const Key *findKey(uint32_t s, bool group, int id)
	{
		for (auto &k : keys)
			if (k.used && k.sta == s && k.group == group && k.id == id) return &k;
		return nullptr;
	}
	bool wpaOn()
	{
		for (auto &a : aps)
			if (!a.passphrase.empty()) return true;
		return false;
	}

	/*
	 * RX decryption (iwm_rx_hwdecrypt, iwm_ccmp_decap, the 8000 family's status word behind the frame). Decrypted: the
	 * header stays with its Protected bit, the CCMP header stays, the body is plain, the MIC stays (rxKeepMic). No key or
	 * bad MIC: the frame as it was. The card does not check packet numbers: the host does.
	 */
	bool rxCrypto(const uint8_t *f, uint32_t len, Bytes &out, uint32_t &status)
	{
		if (!wpaOn() || len < 24 || (f[0] & 0x0c) != 0x08 || !(f[1] & 0x40)) return false;
		size_t h = fw2::dataHdrLen(f);
		if (len < h + 16 || !(f[h + 3] & 0x20)) return false;
		status |= 2 << 8;                                   /* SEC_CCM_ENC; GUESS: also with no key */
		uint32_t s = 0;
		while (s < 16 && !(sta[s] && !memcmp(staAddr[s], f + 10, 6))) s++;
		if (s == 16) return false;
		status |= 1 << 2;                                   /* SRC_STA_FOUND */
		bool group = f[4] & 1;
		if (!group && memcmp(f + 4, mac, 6)) return false;
		const Key *k = findKey(s, group, f[h + 3] >> 6);
		if (!k || (group && !groupInCard)) return false;
		status |= 1 << 3 | 1 << 4;                          /* KEY_VALID, KEY_PARAM_OK */
		if (!fw2::ccmpOpen(k->k, f, len, out)) {
			if (!badMicPlain) return false;             /* GUESS: a bad MIC has neither DEC_DONE nor MIC_OK */
			Bytes g(f, f + len);
			g.back() ^= 1;                              /* apSend's fault taken back, to have the text */
			if (!fw2::ccmpOpen(k->k, g.data(), len, out)) return false;
			status |= 1 << 11;
			return true;
		}
		status |= 1 << 6 | 1 << 11;                         /* MIC_OK, DEC_DONE */
		if (rxKeepMic) out.insert(out.end(), f + len - 8, f + len);
		hwDecrypted++;
		return true;
	}

	void paging(const uint8_t *d, size_t len)
	{
		using namespace f8265reg;
		if (!want("FW_PAGING_BLOCK", len, 144)) return;
		uint32_t flags = r32(d), bsize = r32(d + 4), blocks = r32(d + 8), last = flags & 0xff;
		const std::vector<Sect> &l = image == 2 ? rt : init;
		size_t s = 0;
		while (s < l.size() && l[s].addr != SEP_PAGING) s++;
		if (s + 2 >= l.size()) { violate("paging command for an image with no paging sections"); return; }
		if ((flags & ~0xffu) != 0x300) violate("paging flags 0x%x", flags);
		if (bsize != 15) violate("paging block size exponent %u", bsize);
		if (!blocks || blocks > 32 || !last || last > 8) { violate("paging: %u blocks, %u pages in the last", blocks, last); return; }
		const Sect &css = l[s + 1], &pg = l[s + 2];
		const uint8_t *p = dma((uint64_t)r32(d + 12) << 12, 4096, "paging CSS");
		if (p && memcmp(p, css.data, css.len < 4096 ? css.len : 4096)) violate("paging CSS block has the wrong contents");
		size_t done = 0;
		for (uint32_t i = 1; i <= blocks; i++) {
			size_t size = i == blocks ? last * 4096 : 32768, n = pg.len - done < size ? pg.len - done : size;
			p = dma((uint64_t)r32(d + 12 + 4 * i) << 12, size, "paging block");
			if (p && memcmp(p, pg.data + done, n)) violate("paging block %u has the wrong contents", i);
			done += n;
		}
		if (done != pg.len) violate("paging blocks hold %zu of %u bytes", done, pg.len);
		pagingDone = true;
	}

	void scanComplete(uint8_t status)
	{
		if (fam7000) { Bytes o(12, 0); o[0] = scanChans; o[1] = status; notify(f8265reg::LSCAN_COMPLETE, o); return; }
		Bytes c(16, 0);
		w32(&c[0], scanUid); c[5] = 1; c[6] = status;
		notify(f8265reg::SCAN_COMPLETE, c);
	}

	/* UMAC scan request with adaptive dwell v1 (48 bytes), the channel list, then the v1 tail */
	void scan(const uint8_t *d, size_t len)
	{
		using namespace f8265reg;
		if (!want("SCAN_REQ_UMAC (adaptive dwell v1)", len, 48 + 8 * (size_t)nScanChannels + 1220)) return;
		if (!scanCfg) violate("scan before SCAN_CFG");
		if (scanning) { violate("scan while one is running"); return; }
		if (!(r16(d + 12) & 1 << 13)) violate("scan without the adaptive dwell flag");
		uint32_t count = d[45];
		if (!count || count > nScanChannels) { violate("scan of %u channels", count); return; }
		if (d[48 + 8 * nScanChannels + 2] == 0) violate("scan schedule with no iteration");
		std::vector<uint8_t> chans;
		for (uint32_t i = 0; i < count; i++) {
			uint8_t c = d[48 + 8 * i + 4];
			if (!chanOk(c)) violate("scan of channel %u", c);
			chans.push_back(c);
		}
		scanning = true; scans++; scanUid = r32(d + 4);
		after(2000, [this, chans] {
			if (!scanning) return;
			for (auto &a : aps)
				for (auto c : chans)
					if (c == a.channel) { beacon(a, false); break; }
		});
		after(5000, [this] { if (scanning) { scanning = false; scanComplete(1); } });
	}

	/* the 7000's: iwm_scan_req_lmac, the channels, the probe request behind room for all of them */
	void lscan(const uint8_t *d, size_t len)
	{
		using namespace f8265reg;
		if (!want("SCAN_OFFLOAD_REQUEST", len, 764 + 12 * (size_t)nScanChannels + 528)) return;
		if (image != 2) violate("scan by the INIT image");
		if (!sta[1]) violate("scan before the aux station");
		if (lar7 && (!land || !heatLimits)) violate("scan without a country or heat limits");
		if (scanning) { violate("scan while one is running"); return; }
		uint32_t n = d[4], fl = r32(d + 12), out = r32(d + 16), sus = r32(d + 20);
		if (!n || n > nScanChannels) { violate("scan of %u channels", n); return; }
		if (d[5] != 10 || d[6] != 110 || d[7] != 44 || d[8] != 90) violate("scan dwell times %u %u %u %u", d[5], d[6], d[7], d[8]);
		if (!(r16(d + 10) & 1) || !(r16(d + 10) >> 1 & 7)) violate("scan without receive chains, 0x%x", r16(d + 10));
		if ((fl & 0x89) != 0x89 || !(fl & 2) == !(fl & 4)) violate("scan flags 0x%x", fl);
		if (out != sus || (associated ? !out : out)) violate("scan leaves the channel for %u, stays %u", out, sus);
		if (r32(d + 28) != 0x44) violate("scan filter 0x%x", r32(d + 28));
		for (int b = 0; b < 2; b++) {
			const uint8_t *t = d + 32 + 12 * b;
			uint32_t rate = r32(t + 4);
			if (r32(t) != 0x3000 || t[8] != 1 || !(rate & 0xc000) || (rate & 0xff) != (b ? 13u : 10u) || !(rate & 0x200) != !!b)
				violate("scan probe %d: flags 0x%x rate 0x%x station %u", b, r32(t), rate, t[8]);
		}
		if (d[56] || d[57] > 32 || (fl & 2 && d[57])) violate("scan name: element %u, %u bytes, flags 0x%x", d[56], d[57], fl);
		if (r32(d + 736) != 2 || r32(d + 740) != 1 || d[750] != 1 || d[751] != 1) violate("scan plan");
		if (r16(d + 758) != 1 || r16(d + 762) != 1) violate("scan options");
		scanned.clear(); scanChans = (uint8_t)n;
		for (uint32_t i = 0; i < n; i++) {
			const uint8_t *c = d + 764 + 12 * i;
			if (!chanOk(r16(c + 4)) || r16(c + 6) != 1 || r32(c + 8)) violate("scan of channel %u, %u times", r16(c + 4), r16(c + 6));
			if (r32(c) != (1u << 28 | (fl & 2 ? 0 : 2))) violate("scan channel flags 0x%x", r32(c));
			scanned.push_back((uint8_t)r16(c + 4));
		}
		if (r32(d + 24) != (scanned[0] <= 14 ? 1u : 0u)) violate("scan band %u, first channel %u", r32(d + 24), scanned[0]);
		const uint8_t *p = d + 764 + 12 * nScanChannels;        /* four {offset, len}, then the frame */
		if (r16(p + 2) != 26 || p[16] != 0x40 || memcmp(p + 26, mac, 6)) violate("probe request: header %u bytes, type 0x%x", r16(p + 2), p[16]);
		scanOut = out; scanPassive = fl & 2; scanSsid.assign((const char *)d + 58, d[57]);
		scanning = true; scans++; uint32_t mine = ++scanNo;
		after(2000, [this, mine] {
			if (!scanning || mine != scanNo) return;
			for (auto &a : aps) for (auto c : scanned) if (c == a.channel) { beacon(a, false); break; }
		});
		if (!deafScan) after(5000, [this, mine] { if (scanning && mine == scanNo) { scanning = false; scanComplete(1); } });
	}
	uint32_t scanNo = 0;

	/* ---- the access point ---- */
	Bytes mgmt(const Ap &a, uint8_t fc0, const uint8_t *da)
	{
		Bytes f(24, 0);
		f[0] = fc0;
		memcpy(&f[4], da, 6); memcpy(&f[10], a.bssid, 6); memcpy(&f[16], a.bssid, 6);
		return f;
	}
	static void ie(Bytes &f, uint8_t id, const void *d, size_t n)
	{
		f.push_back(id); f.push_back(n);
		f.insert(f.end(), (const uint8_t *)d, (const uint8_t *)d + n);
	}
	static void rates(Bytes &f, uint8_t ch)
	{
		static const uint8_t g[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
		static const uint8_t a[] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
		ie(f, 1, ch <= 14 ? g : a, 8);
	}
	void beacon(const Ap &a, bool probe, const uint8_t *to = nullptr)
	{
		static const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 }, tim[4] = { 0, 1, 0, 0 };
		Bytes f = mgmt(a, probe ? 0x50 : 0x80, to ? to : all);
		f.resize(36, 0);
		uint64_t ts = kitNs / 1000;
		memcpy(&f[24], &ts, 8);
		f[32] = 100; f[34] = a.passphrase.empty() ? 1 : 0x11;   /* interval, capability: ESS, privacy */
		ie(f, 0, a.ssid.data(), a.ssid.size());
		rates(f, a.channel);
		ie(f, 3, &a.channel, 1);
		if (!probe) ie(f, 5, tim, 4);
		if (!a.passphrase.empty()) { Bytes r = fw2::Authenticator::apRsne(); f.insert(f.end(), r.begin(), r.end()); }
		deliver(f.data(), f.size(), a.rssi, a.channel);
	}

	void apHears(const Bytes &f)
	{
		if (f.size() < 24 || !bound) return;
		if ((f[0] & 0x0c) == 0x08) { apHearsData(f); return; }
		if (f[0] & 0x0c) return;
		for (auto &a : aps) {
			if (phyChan[boundPhy] != a.channel) continue;
			const uint8_t *sa = &f[10];
			if ((f[0] >> 4) == 4) { beacon(a, true, sa); continue; }
			if (memcmp(&f[4], a.bssid, 6)) continue;
			bool locked = !a.passphrase.empty();
			if (locked && (f[0] == 0xa0 || f[0] == 0xc0)) { apDeauthsHeard++; wpaAp = nullptr; wpa.reset(); }
			if (f[0] == 0xb0 && f.size() >= 30) {
				if (locked) { wpaAp = nullptr; wpa.reset(); }
				Bytes r = mgmt(a, 0xb0, sa);
				uint8_t body[6] = { f[24], f[25], 2, 0, 0, 0 };
				r.insert(r.end(), body, body + 6);
				deliver(r.data(), r.size(), a.rssi, a.channel);
			} else if (f[0] == 0x00 || f[0] == 0x20) {
				Bytes r = mgmt(a, f[0] + 0x10, sa);
				uint8_t body[6] = { 1, 0, 0, 0, 1, 0xc0 };
				Bytes rsn;
				if (locked) {
					for (size_t o = f[0] ? 34 : 28; o + 2 <= f.size() && o + 2 + f[o + 1] <= f.size(); o += 2 + f[o + 1])
						if (f[o] == 48) rsn.assign(f.begin() + o, f.begin() + o + 2 + f[o + 1]);
					assocRefusal.clear();
					assocStatus = fw2::Authenticator::checkRsne(rsn, assocRefusal);
					body[0] = 0x11; body[2] = assocStatus;
					wpaAp = nullptr; wpa.reset();
				}
				r.insert(r.end(), body, body + 6);
				rates(r, a.channel);
				deliver(r.data(), r.size(), a.rssi, a.channel);
				if (locked && !assocStatus) {
					wpaAp = &a;
					Bytes who(sa, sa + 6);
					const Ap *ap = &a;
					after(1000, [this, ap, who, rsn] {
						if (wpaAp == ap) wpa.start(ap->passphrase, ap->ssid, ap->bssid, who.data(), rsn);
					});
				}
			}
		}
	}

	/* a data frame from the station to the WPA2 AP */
	void apHearsData(const Bytes &f)
	{
		if (!wpaAp || phyChan[boundPhy] != wpaAp->channel) return;
		if ((f[1] & 3) != 1 || memcmp(&f[4], wpaAp->bssid, 6) || memcmp(&f[10], wpa.spa, 6)) return;
		if (f[0] & 0x40) return;                            /* null data: never protected */
		size_t h = fw2::dataHdrLen(f.data());
		static const uint8_t snap[6] = { 0xaa, 0xaa, 3, 0, 0, 0 };
		auto isEapol = [&](const Bytes &p, size_t o) {
			return p.size() >= o + 8 && !memcmp(&p[o], snap, 6) && p[o + 6] == 0x88 && p[o + 7] == 0x8e;
		};
		if (!(f[1] & 0x40)) {
			if (!isEapol(f, h)) { violate("unprotected data frame to a WPA2 AP"); return; }
			/* message 4 may be said again in the clear; nothing else may once the handshake is over */
			bool msg4 = f.size() >= h + 8 + fw2::K_DATA && (f[h + 8 + fw2::K_INFO] << 8 & 0x0300) == 0x0300 &&
			            (f[h + 8 + fw2::K_INFO + 1] & 0x08);
			if (wpa.state == fw2::Authenticator::Done && !msg4) violate("unprotected EAPOL frame after the handshake");
			wpa.rx(f.data() + h + 8, f.size() - h - 8);
			return;
		}
		if (!wpa.ptkValid) { violate("protected frame before there is a PTK"); return; }
		if (f.size() < h + 16 || !(f[h + 3] & 0x20)) { violate("protected frame without a CCMP header"); return; }
		if (f[h + 3] >> 6) violate("unicast frame with key index %u", f[h + 3] >> 6);
		Bytes p;
		if (!fw2::ccmpOpen(wpa.tk(), f.data(), f.size(), p)) { violate("protected frame does not decrypt with the PTK"); return; }
		uint64_t pn = fw2::ccmpPn(&f[h]);
		if (pn <= wpa.rxPn) {
			violate("packet number %llu after %llu: repeated, or started again by installing the key again",
				(unsigned long long)pn, (unsigned long long)wpa.rxPn);
		}
		wpa.rxPn = pn;                                      /* from here on again, so that one restart is one complaint */
		apDecrypted++;
		p.erase(p.begin() + h, p.begin() + h + 8);
		p[1] &= ~0x40;
		if (onPlain) onPlain(p.data(), (uint32_t)p.size());
		if (isEapol(p, h)) wpa.rx(p.data() + h + 8, p.size() - h - 8);
	}

	bool apData(uint16_t type, const uint8_t *payload, size_t len, bool group, ApTx how)
	{
		if (!wpaAp) return false;
		bool protect = how != Plain;
		if (protect && !group && !wpa.ptkValid) return false;
		static const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 };
		Bytes f = mgmt(*wpaAp, 0x08, group ? all : wpa.spa);
		f[1] = protect ? 0x42 : 0x02;                       /* from the DS */
		size_t h = f.size();
		if (protect) {
			uint64_t &last = group ? wpa.gtkTxPn : wpa.txPn;
			uint64_t pn = how == Replay ? last : ++last;
			f.resize(h + 8);
			fw2::ccmpHeader(&f[h], pn, how == NoKey ? 3 : group ? wpa.gtkId : 0);
		}
		uint8_t llc[8] = { 0xaa, 0xaa, 3, 0, 0, 0, (uint8_t)(type >> 8), (uint8_t)type };
		f.insert(f.end(), llc, llc + 8);
		f.insert(f.end(), payload, payload + len);
		if (protect) f = fw2::ccmpSeal(group ? wpa.gtk : wpa.tk(), f.data(), f.size());
		if (how == BadMic) f.back() ^= 1;
		deliver(f.data(), f.size(), wpaAp->rssi, wpaAp->channel);
		return true;
	}

	void apDeauth(int reason)
	{
		if (!wpaAp) return;
		Bytes f = mgmt(*wpaAp, 0xc0, wpa.spa);
		f.push_back(reason); f.push_back(0);
		deliver(f.data(), f.size(), wpaAp->rssi, wpaAp->channel);
		wpaAp = nullptr;
	}

	/* TX_CMD's sec_ctl (iwm_tx): CCM means the host has put the CCMP header in and the card encrypts and adds the MIC */
	bool cardEncrypt(const uint8_t *t, uint32_t s, Bytes &f, size_t hl)
	{
		if (t[17] != 2) { violate("TX_CMD sec_ctl 0x%x", t[17]); return false; }
		if ((f[0] & 0x0c) != 0x08 || !(f[1] & 0x40)) { violate("CCM asked for a frame that is not protected data"); return false; }
		if (f.size() < hl + 8 || !(f[hl + 3] & 0x20)) { violate("CCM asked for a frame without the host's CCMP header"); return false; }
		const Key *k = s < 16 ? findKey(s, false, f[hl + 3] >> 6) : nullptr;
		if (!k) { violate("CCM asked for station %u, which has no pairwise key %u", s, f[hl + 3] >> 6); return false; }
		if (memcmp(t + 20, k->k, 16)) violate("the key in TX_CMD is not the one installed with ADD_STA_KEY");
		f = fw2::ccmpSeal(t + 20, f.data(), f.size());      /* GUESS: the card takes the TX_CMD's copy of the key */
		hwEncrypted++;
		return true;
	}

	void txFrame(uint32_t n, uint32_t i, const Bytes &b, uint32_t tb0, uint64_t tb0Pa, uint32_t bc)
	{
		using namespace f8265reg;
		if (b[0] != TX_CMD || b[1]) { violate("command 0x%x on data queue %u", b[0], n); return; }
		if (b[2] != i || b[3] != n) violate("TX header says queue %u slot %u, it is in queue %u slot %u", b[3], b[2], n, i);
		if (b.size() < 4 + 56 + 10) { violate("TX command of %zu bytes", b.size()); return; }
		const uint8_t *t = &b[4], *h = t + 56;
		uint32_t len = r16(t), flags = r32(t + 4), s = t[16];
		bool ctl = (h[0] & 0x0c) == 0x04, qos = (h[0] & 0x8c) == 0x88, four = (h[1] & 3) == 3;
		uint32_t hl = ctl ? ((h[0] & 0xf0) == 0xd0 || (h[0] & 0xf0) == 0xc0 ? 10 : 16) : 24 + (four ? 6 : 0) + (qos ? 2 : 0);
		uint32_t pad = (4 - (hl & 3)) & 3;
		if (pad && (!(flags & 1 << 20) || !(r16(t + 2) & 1 << 13))) violate("%u byte 802.11 header without MH_PAD and the offload pad bit", hl);
		if (b.size() < 4 + 56 + hl + pad) { violate("TX command shorter than its 802.11 header"); return; }
		if (tb0 < 16) violate("first TB of a TX command is %u bytes", tb0);
		/* the scratch area: four bytes of command header, eight into the TX command */
		uint64_t scratch = r32(t + 44) | (uint64_t)t[48] << 32;
		if (scratch != tb0Pa + 12) violate("TX dram_lsb/msb_ptr does not point at the scratch area");
		if (s >= 16 || !sta[s]) violate("frame for station %u, which does not exist", s);
		if (!bound) violate("frame sent with no binding");
		if (lar7 && !land) violate("frame sent without a country");
		Bytes f(h, h + hl);
		f.insert(f.end(), b.begin() + 4 + 56 + hl + pad, b.end());
		bool ccm = t[17] == 2;
		/* header, the host's CCMP header if any, payload: no MIC (iwm_tx, struct iwm_tx_cmd) */
		if (f.size() != len) violate("TX_CMD length %u, frame is %zu bytes", len, f.size());
		uint32_t got = bc & 0xfff, bytes = len + 8 + (ccm ? 8 : 0);
		bool okB = got >= bytes && got <= bytes + (ccm ? 8 : 0), okD = got >= (bytes + 3) / 4 && got <= (bytes + (ccm ? 11 : 3)) / 4;
		if (!(bcDwords == 1 ? okD : bcDwords == 0 ? okB : okB || okD)) violate("byte count entry %u for a %u byte frame", got, len);
		if ((bc >> 12) != s) violate("byte count entry names station %u, TX_CMD station %u", bc >> 12, s);
		txFrames++;
		if ((h[0] & 0x0c) == 0x08 && !quota) violate("data frame without a time quota");
		bool drop = t[17] && !cardEncrypt(t, s, f, hl);    /* GUESS: such a frame does not get on the air */
		if ((int)TX_CMD != muteCmd) {
			Bytes r(44, 0);                             /* iwm_tx_resp and the SCD's next index */
			r[0] = 1; w32(&r[4], r32(t + 12)); w16(&r[36], 1); w32(&r[40], (i + 1) & 0xff);
			rxq.push_back({ packet(0, TX_CMD, n, i, r) });
		}
		if (drop) return;
		if (onFrame) onFrame(f.data(), f.size());
		if (autoAp) apHears(f);
	}

	/* ---- NVM of the extended (8000) kind ---- */
	/* hardware and software section, nothing else: version, radio, SKU, 39 channels, the address with its bytes in pairs */
	void makeNvm7000()
	{
		nvm.clear();
		Bytes &hw = nvm[0] = Bytes(256, 0), &sw = nvm[1] = Bytes(256, 0);
		for (int i = 0; i < 6; i++) hw[0x2a + (i ^ 1)] = mac[i];
		w16(&sw[0], 0x0e01); w16(&sw[2], 0x3300); w16(&sw[4], 0x0f);
		for (int i = 0; i < 39; i++) w16(&sw[0x40 + 2 * i], i < 13 ? 0x0b : i < 14 ? 0 : i < 18 ? 0x09 : i < 34 ? 0x11 : 0x09);
	}
	void makeNvm()
	{
		auto sec = [&](uint16_t n, size_t bytes, uint8_t fill) -> Bytes & { nvm[n] = Bytes(bytes, fill); return nvm[n]; };
		sec(10, 256, 0);                                    /* HW */
		Bytes &sw = sec(1, 64, 0);
		w16(&sw[0], 0x0e40);                                /* version: LAR word at 0x507 */
		w16(&sw[6], 1);                                     /* one MAC address */
		Bytes &reg = sec(3, 0x508 * 2, 0);
		static const uint8_t ch[51] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 36, 40, 44, 48, 52, 56, 60, 64,
			68, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153,
			157, 161, 165, 169, 173, 177, 181 };
		for (int i = 0; i < 51; i++) {
			uint32_t f = ch[i] <= 13 ? 0x0b : ch[i] >= 36 && ch[i] <= 48 ? 0x09 : ch[i] >= 52 && ch[i] <= 64 ? 0x11 : 0;
			w16(&reg[2 * i], f);
		}
		w16(&reg[0x507 * 2], 7);                            /* LAR on */
		sec(4, 64, 0xc4);                                   /* calibration */
		sec(5, 64, 0xc5);                                   /* production */
		Bytes &sku = sec(12, 32, 0);
		w32(&sku[0], 0x33000000);                           /* antennas A and B both ways */
		w32(&sku[4], 0x0f);                                 /* 2.4, 5, 11n, 11ac */
		Bytes &ovr = sec(11, 16, 0);
		memcpy(&ovr[2], mac, 6);
	}
};

inline uint32_t kitRegRead(uint32_t r) { return Fake8265::self()->read(r); }
inline void kitRegWrite(uint32_t r, uint32_t v) { Fake8265::self()->write(r, v); }
inline void kitRegWrite8(uint32_t r, uint8_t v) { Fake8265::self()->write8(r, v); }
