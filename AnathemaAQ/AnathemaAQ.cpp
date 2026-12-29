/*
 * AnathemaAQ: a macOS driver for Aquantia (Marvell) Atlantic Ethernet controllers, AQC100/107/108/109/111/112 and
 * their S variants (AQ1), and the Atlantic 2 AQC113/113C/113CA/113CS/114CS/115C/116C (AQ2), ported from OpenBSD's
 * aq(4). This file is the IOKit side, written after OpenBSD's if_aq_pci.c (revision 1.42, below), whose firmware
 * reboot, MAC reset, firmware mailbox and AQ2 shared-buffer interface, hardware init, filter (and AQ2 action
 * resolver), ring setup, interrupt and link routines it follows; the functions carried over keep their OpenBSD names
 * in the comments above them. The register definitions are OpenBSD's (aq_regs.h). OpenBSD's file header and licence
 * notices follow.
 *
 * Differences from OpenBSD, to keep the first version simple:
 * - one transmit and one receive queue, no RSS; queue and link events share one interrupt (MSI-X vector 0, else MSI,
 *   else the legacy line); OpenBSD gives the link its own vector when it has more than one
 * - frames are copied through preallocated, physically contiguous 2 KB buffers instead of mapping mbufs for DMA (this
 *   platform has no IOMapper), so no frame is longer than 2 KB: no jumbo frames
 * - IPv4 header, TCP and UDP checksum offload both ways; no VLAN tag offload, TSO or LRO
 */
/* $OpenBSD: if_aq_pci.c,v 1.42 2026/12/09 10:35:15 kettenis Exp $ */
/*	$NetBSD: if_aq.c,v 1.27 2021/06/16 00:21:18 riastradh Exp $	*/

/*
 * Copyright (c) 2021 Jonathan Matthew <jonathan@d14n.org>
 * Copyright (c) 2021 Mike Larkin <mlarkin@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/**
 * aQuantia Corporation Network Driver
 * Copyright (C) 2014-2017 aQuantia Corporation. All rights reserved
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 *   (1) Redistributions of source code must retain the above
 *   copyright notice, this list of conditions and the following
 *   disclaimer.
 *
 *   (2) Redistributions in binary form must reproduce the above
 *   copyright notice, this list of conditions and the following
 *   disclaimer in the documentation and/or other materials provided
 *   with the distribution.
 *
 *   (3) The name of the author may not be used to endorse or promote
 *   products derived from this software without specific prior
 *   written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
 * OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 * GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 */

/*-
 * Copyright (c) 2020 Ryo Shimizu <ryo@nerv.org>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/pci_quiet.h"
#include "../shared/tx_watch.h"
#include "../shared/net_card.h"
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include "../shared/rx_watch.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include <net/ethernet.h>
#include <sys/errno.h>
#include <libkern/OSByteOrder.h>

extern "C" {
#include "aq_regs.h"
#include "../shared/anx_off.h"
}

#define LOG(fmt, ...) IOLog("AnathemaAQ: " fmt "\n", ##__VA_ARGS__)

/* OpenBSD's register access helpers (AQ_READ_REG and friends), on a mapped BAR */
#define AQ_READ_REG(sc, reg) (*(volatile uint32_t *)((sc)->regs + (reg)))
#define AQ_WRITE_REG(sc, reg, val) (*(volatile uint32_t *)((sc)->regs + (reg)) = (uint32_t)(val))
#define __LOWEST_SET_BIT(__mask) (((((uint32_t)__mask) - 1) & ((uint32_t)__mask)) ^ ((uint32_t)__mask))
#define __SHIFTIN(__x, __mask) ((__x) * __LOWEST_SET_BIT(__mask))
#define AQ_WRITE_REG_BIT(sc, reg, mask, val)                    \
	do {                                                    \
		uint32_t _v;                                    \
		_v = AQ_READ_REG((sc), (reg));                  \
		_v &= ~(mask);                                  \
		if ((val) != 0)                                 \
			_v |= __SHIFTIN((val), (mask));         \
		AQ_WRITE_REG((sc), (reg), _v);                  \
	} while (0)
#define AQ_READ64_REG(sc, reg) \
	((uint64_t)AQ_READ_REG(sc, reg) | (((uint64_t)AQ_READ_REG(sc, (reg) + 4)) << 32))
#define AQ_WRITE64_REG(sc, reg, val)                            \
	do {                                                    \
		AQ_WRITE_REG(sc, reg, (uint32_t)(val));         \
		AQ_WRITE_REG(sc, (reg) + 4, (uint32_t)((val) >> 32)); \
	} while (0)

/* OpenBSD's WAIT_FOR; it also ends when the card is gone or the call has used up its time (shared/net_card.h) */
#define aqWait(us) anaWait(&card, (us))
#define WAIT_FOR(expr, us, n, errp)                             \
	do {                                                    \
		bool _ok;                                       \
		for (unsigned _n = (n); !(_ok = (expr)) && _n != 0 && anaInTime(&card); --_n) \
			aqWait((us));                           \
		*(errp) = _ok ? 0 : ETIMEDOUT;                  \
	} while (0)
/* why it cannot be set up: said once, not at every try */
#define WHY(fmt, ...) do { if (!lost && !card.pause) LOG(fmt, ##__VA_ARGS__); } while (0)

/* How long the firmware may take to start (OpenBSD: 10 s, AQ2 20 s). start() waits that long; later, with the work loop
 * held, a try waits a moment, and the next second's try goes on waiting for the same start. */
enum { kFwMs = 10000, kFw2Ms = 20000, kStartMs = 25000, kIdleIntrs = 200 };
enum Boot { kBootNeeded, kBootAsked, kBooted };

#define FEATURES_MIPS		0x00000001
#define FEATURES_TPO2		0x00000002
#define FEATURES_RPF2		0x00000004
#define FEATURES_MPI_AQ		0x00000008
#define FEATURES_AQ1_REV_A0	0x01000000
#define FEATURES_AQ1_REV_B0	0x02000000
#define FEATURES_AQ1_REV_B1	0x04000000
#define FEATURES_AQ1_REV_B	(FEATURES_AQ1_REV_B0 | FEATURES_AQ1_REV_B1)
#define FEATURES_AQ2		0x10000000
#define FEATURES_AQ2_IFACE_A0	0x20000000
#define FEATURES_AQ2_IFACE_B0	0x40000000

/* OpenBSD's index of aq2_filter_art_set() entries */
#define AQ2_RPF_INDEX_L2_PROMISC_OFF	0
#define AQ2_RPF_INDEX_VLAN_PROMISC_OFF	1
#define AQ2_RPF_INDEX_PCP_TO_TC		56

enum aq_fw_bootloader_mode { FW_BOOT_MODE_UNKNOWN = 0, FW_BOOT_MODE_FLB, FW_BOOT_MODE_RBL_FLASH,
	FW_BOOT_MODE_RBL_HOST_BOOTLOAD };
enum aq_link_speed { AQ_LINK_NONE = 0, AQ_LINK_10M = 1 << 0, AQ_LINK_100M = 1 << 1, AQ_LINK_1G = 1 << 2,
	AQ_LINK_2G5 = 1 << 3, AQ_LINK_5G = 1 << 4, AQ_LINK_10G = 1 << 5 };
#define AQ_LINK_ALL (AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G | AQ_LINK_10G)
enum aq_link_fc { AQ_FC_NONE = 0, AQ_FC_RX = 1 << 0, AQ_FC_TX = 1 << 1, AQ_FC_ALL = AQ_FC_RX | AQ_FC_TX };

/* the start of the FW 2.x mailbox (OpenBSD's struct aq_fw2x_mailbox): the capabilities are at byte 132 */
#define AQ_FW2X_MBOX_CAPS 132

/* OpenBSD's aq_products[] */
struct AqProduct { uint16_t id; const char *name; uint32_t rates; bool aq2; };
static const AqProduct kProducts[] = {
	{0x00b1, "AQC100", AQ_LINK_ALL},
	{0x07b1, "AQC107", AQ_LINK_ALL},
	{0x08b1, "AQC108", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G},
	{0x09b1, "AQC109", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5},
	{0x11b1, "AQC111", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G},
	{0x12b1, "AQC112", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5},
	{0x80b1, "AQC100S", AQ_LINK_ALL},
	{0x87b1, "AQC107S", AQ_LINK_ALL},
	{0x88b1, "AQC108S", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G},
	{0x89b1, "AQC109S", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5},
	{0x91b1, "AQC111S", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G},
	{0x92b1, "AQC112S", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5},
	{0xd100, "AQC100 (D100)", AQ_LINK_ALL},
	{0xd107, "AQC107 (D107)", AQ_LINK_ALL},
	{0xd108, "AQC108 (D108)", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G},
	{0xd109, "AQC109 (D109)", AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5},
	{0x04c0, "AQC113", AQ_LINK_ALL | AQ_LINK_10M, true},
	{0x14c0, "AQC113C", AQ_LINK_ALL | AQ_LINK_10M, true},
	{0x34c0, "AQC113CA", AQ_LINK_ALL | AQ_LINK_10M, true},
	{0x94c0, "AQC113CS", AQ_LINK_ALL | AQ_LINK_10M, true},
	{0x93c0, "AQC114CS", AQ_LINK_10M | AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5 | AQ_LINK_5G, true},
	{0x12c0, "AQC115C", AQ_LINK_10M | AQ_LINK_100M | AQ_LINK_1G | AQ_LINK_2G5, true},
	{0x11c0, "AQC116C", AQ_LINK_10M | AQ_LINK_100M | AQ_LINK_1G, true},
};

/* ring sizes are multiples of 8 (the length field counts eights) */
enum { kNumTx = 512, kNumRx = 512, kBufSize = 2048, kMaxFrame = 1522, kTxWbEvery = 32, kTxWbLowFree = 64,
       kIrqVector = 0 };

struct DmaBlock {
	IOBufferMemoryDescriptor *md;
	IODMACommand *cmd;
	uint8_t *va;
	uint64_t pa;
};

struct aq_rx_desc_read { uint64_t buf_addr; uint64_t hdr_addr; } __attribute__((packed));
struct aq_rx_desc_wb {
	uint32_t type;
	uint32_t rss_hash;
	uint16_t status;
	uint16_t pkt_len;
	uint16_t next_desc_ptr;
	uint16_t vlan;
} __attribute__((packed));
union aq_rx_desc { struct aq_rx_desc_read read; struct aq_rx_desc_wb wb; };
struct aq_tx_desc { uint64_t buf_addr; uint32_t ctl1; uint32_t ctl2; } __attribute__((packed));

enum IntrMode { kIntrMSIX, kIntrMSI, kIntrLegacy };

class AnathemaAQ : public IOEthernetController {
	OSDeclareDefaultStructors(AnathemaAQ)

public:
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {     // the card is gone: IOKit calls stop() only once nobody holds the device open any more
		if (provider == pci && provider->isOpen(this)) provider->close(this);
		return IOEthernetController::didTerminate(provider, options, defer);
	}
	void detach(IOService *provider) override {     // unloaded by hand: the next load must find the card (shared/pci_again.h)
		IOEthernetController::detach(provider);
		anaPCIAgain(this, provider);
	}
	void free() override;

	bool createWorkLoop() override;
	IOWorkLoop *getWorkLoop() const override;
	IOOutputQueue *createOutputQueue() override;
	bool configureInterface(IONetworkInterface *netif) override;

	IOReturn enable(IONetworkInterface *netif) override;
	IOReturn disable(IONetworkInterface *netif) override;
	IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
	IOReturn setPowerState(unsigned long state, IOService *policyMaker) override;
	void systemWillShutdown(IOOptionBits specifier) override {
		anaNetShutdown(this, workLoop, specifier);
		IOEthernetController::systemWillShutdown(specifier);
	}
	bool asleep;
	void configureChip();
	AnaTxWatch txWatch;
	UInt32 outputPacket(mbuf_t m, void *param) override;

	UInt32 getFeatures() const override;
	IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
	IOReturn setHardwareAddress(const IOEthernetAddress *addr) override;
	IOReturn setPromiscuousMode(bool active) override;
	IOReturn setMulticastMode(bool active) override;
	IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
	IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) override;
	IOReturn selectMedium(const IONetworkMedium *medium) override;
	const OSString *newVendorString() const override;
	const OSString *newModelString() const override;

	volatile uint8_t *regs;     /* BAR0, for the AQ_*_REG macros */

private:
	IOPCIDevice *pci;
	IOMemoryMap *map;
	const AqProduct *product;

	/* OpenBSD softc state for the firmware interfaces */
	uint32_t fwVersion;
	uint32_t features;
	uint32_t mboxAddr;
	uint64_t fwCaps;
	bool rblEnabled, fastStart, fw2x, aq2;
	int artFilterBaseIndex;     /* AQ2: action resolver entries before this one belong to the firmware */
	uint8_t enaddr[ETHER_ADDR_LEN];

	IOWorkLoop *workLoop;
	IOFilterInterruptEventSource *irq;
	IOTimerEventSource *timer;
	IOEthernetInterface *netif;
	IOOutputQueue *queue;
	IONetworkStats *stats;
	OSDictionary *media;
	const IONetworkMedium *mediumAuto, *medium10, *medium100, *medium1000, *medium2500, *medium5000, *medium10000;
	uint32_t linkRequest;       /* AQ_LINK_* asked of the firmware */

	DmaBlock txRing, rxRing, txBuf, rxBuf;
	struct aq_tx_desc *tx;
	union aq_rx_desc *rx;
	uint32_t txProd, txCons, txSinceWb, rxNext;
	bool rxDropping;

	IOEthernetAddress mcList[AQ_HW_MAC_NUM];
	uint32_t mcCount;
	bool enabled, promisc, allMulti;    /* enabled: the interface is up; the card may be off all the same (running) */
	bool running, lost;
	AnaCard card;
	AnaPCIBack back;
	AnaRxWatch rxWatch, rxDry;
	Boot boot;
	uint64_t bootSince;         /* mach time the firmware was asked to start; given up after bootMs */
	uint32_t bootMs;
	uint32_t idleIntrs, probes;
	IntrMode intrMode;
	int intrIndex;

	bool linkActive;
	uint32_t linkSpeed;

	bool allocDma(DmaBlock &b, size_t bytes);
	void freeDma(DmaBlock &b);
	AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
	void chooseInterrupt();
	bool registerInterrupt(IOService *provider);

	int fwReboot();
	int macSoftReset(enum aq_fw_bootloader_mode *mode);
	int macSoftResetRbl(enum aq_fw_bootloader_mode *mode);
	int macSoftResetFlb();
	void globalSoftwareReset();
	int fwReadVersion();
	int fwVersionInit();
	int hwInitUcp();
	int fwDownloadDwords(uint32_t addr, uint32_t *p, uint32_t cnt);
	int hwReset();
	int getMacAddr();
	int aq2InterfaceBufferRead(uint32_t reg0, uint32_t *data0, uint32_t size0);
	int aq2FwReboot();
	int aq2FwWaitSharedAck();
	int aq2FwReset();
	int aq2GetMacAddr();
	int aq2FilterArtSet(uint32_t idx, uint32_t tag, uint32_t mask, uint32_t action);
	int hwInit(int irqmode);
	void hwInitTxPath();
	void hwInitRxPath();
	void hwQosSet();
	void setMacAddr(int index, const uint8_t *addr);
	void setLinkMode(uint32_t speed, uint32_t fc);
	uint32_t getLinkSpeed(uint32_t *fc);
	void txRingReset(bool start);
	void rxRingReset(bool start);
	void invalidateRxDescCache();
	void enableIntr(bool link, bool txrx);
	bool iff();
	void updateLinkStatus();
	void linkDown();
	bool up();
	void down();
	void bootAsked(uint32_t ms) { boot = kBootAsked; bootMs = ms; bootSince = mach_absolute_time(); }
	int bootLater(const char *what);
	bool takesWrites();
	bool hasRings() const;
	bool tryUp();
	void fault(const char *why, bool deep);
	void recover();
	void second();
	int irqMode() const { return intrMode == kIntrMSIX ? AQ_INTR_CTRL_IRQMODE_MSIX :
	    intrMode == kIntrMSI ? AQ_INTR_CTRL_IRQMODE_MSI : AQ_INTR_CTRL_IRQMODE_LEGACY; }

	uint32_t txFree() const { return (txCons + kNumTx - txProd - 1) % kNumTx; }
	uint32_t txeof();
	uint32_t rxeof();
	bool interruptFilter(IOFilterInterruptEventSource *src);
	void interrupt(IOInterruptEventSource *src, int count);
	void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaAQ, IOEthernetController)

/* the AQ_* macros take a softc: here it is the driver object */
#define SC this

/* ---- DMA memory: physically contiguous blocks, since there is no IOMapper on this platform */

bool AnathemaAQ::allocDma(DmaBlock &b, size_t bytes) {
	b.md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, bytes, 0xFFFFFFFFFFFFF000ULL);
	if (!b.md || b.md->prepare() != kIOReturnSuccess) return false;
	b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
	if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess) return false;
	UInt64 offset = 0;
	IODMACommand::Segment64 seg;
	UInt32 n = 1;
	if (b.cmd->gen64IOVMSegments(&offset, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < bytes) return false;
	b.va = (uint8_t *)b.md->getBytesNoCopy();
	b.pa = seg.fIOVMAddr;
	bzero(b.va, bytes);
	return true;
}

void AnathemaAQ::freeDma(DmaBlock &b) {
	if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
	if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
	if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
	b.va = NULL;
}

/* ---- firmware and reset, after OpenBSD */

/* it did not come within this call: EAGAIN while the firmware still has time */
int AnathemaAQ::bootLater(const char *what) {
	uint64_t ns = 0;

	if (boot == kBootAsked && !card.gone) {
		absolutetime_to_nanoseconds(mach_absolute_time() - bootSince, &ns);
		if (ns < bootMs * 1000000ull) return EAGAIN;
	}
	WHY("%s", what);
	return ETIMEDOUT;
}

/* aq1_fw_reboot */
int AnathemaAQ::fwReboot() {
	uint32_t ver, v = 0, boot_exit_code = 0;
	int i, error;
	enum aq_fw_bootloader_mode mode = FW_BOOT_MODE_UNKNOWN;

	if (boot == kBootAsked) goto asked;
	ver = AQ_READ_REG(SC, AQ_FW_VERSION_REG);

	for (i = 1000; i > 0; i--) {
		v = AQ_READ_REG(SC, FW_MPI_DAISY_CHAIN_STATUS_REG);
		boot_exit_code = AQ_READ_REG(SC, FW_BOOT_EXIT_CODE_REG);
		if (v != 0x06000000 || boot_exit_code != 0)
			break;
	}
	if (i <= 0) {
		WHY("F/W reset failed: neither RBL nor FLB started");
		return ETIMEDOUT;
	}
	rblEnabled = (boot_exit_code != 0);

	/* a firmware version of 0 means a cold start is in progress */
	if (fastStart && ver != 0) {
		if (fwReadVersion() == 0)
			goto faststart;
	}

asked:
	error = macSoftReset(&mode);
	if (error == EAGAIN) return error;
	if (error != 0) {
		WHY("MAC reset failed: %d", error);
		return error;
	}
	switch (mode) {
	case FW_BOOT_MODE_FLB:
	case FW_BOOT_MODE_RBL_FLASH:
		break;
	case FW_BOOT_MODE_UNKNOWN:
		WHY("F/W bootload error: unknown bootloader type");
		return ENOTSUP;
	case FW_BOOT_MODE_RBL_HOST_BOOTLOAD:
		WHY("RBL> F/W host bootload not implemented (a card without flash)");
		return ENOTSUP;
	}

faststart:
	error = fwReadVersion();
	if (error != 0)
		return error;
	error = fwVersionInit();
	if (error != 0)
		return error;
	return hwInitUcp();
}

/* aq1_mac_soft_reset_rbl */
int AnathemaAQ::macSoftResetRbl(enum aq_fw_bootloader_mode *mode) {
	uint16_t rbl_status = 0;

	if (boot != kBootAsked) {
		AQ_WRITE_REG(SC, AQ_FW_GLB_CTL2_REG, 0x40e1);
		AQ_WRITE_REG(SC, AQ_FW_GLB_CPU_SEM_REG(0), 1);
		AQ_WRITE_REG(SC, AQ_MBOXIF_POWER_GATING_CONTROL_REG, 0);

		/* MAC FW will reload PHY FW if 1E.1000.3 was cleaned */
		AQ_WRITE_REG(SC, FW_BOOT_EXIT_CODE_REG, RBL_STATUS_DEAD);

		globalSoftwareReset();

		AQ_WRITE_REG(SC, AQ_FW_GLB_CTL2_REG, 0x40e0);
		bootAsked(kFwMs);
	}

	/* wait for RBL to finish the boot process, up to 10 s */
	for (;;) {
		rbl_status = AQ_READ_REG(SC, FW_BOOT_EXIT_CODE_REG) & 0xffff;
		if (rbl_status != 0 && rbl_status != RBL_STATUS_DEAD)
			break;
		if (!anaInTime(&card)) return bootLater("RBL> RBL restart failed: timeout");
		aqWait(1000);
	}
	switch (rbl_status) {
	case RBL_STATUS_SUCCESS:
		if (mode != NULL)
			*mode = FW_BOOT_MODE_RBL_FLASH;
		break;
	case RBL_STATUS_HOST_BOOT:
		if (mode != NULL)
			*mode = FW_BOOT_MODE_RBL_HOST_BOOTLOAD;
		break;
	case RBL_STATUS_FAILURE:
	default:
		WHY("unknown RBL status 0x%x", rbl_status);
		return EBUSY;
	}
	return 0;
}

/* aq1_mac_soft_reset_flb */
int AnathemaAQ::macSoftResetFlb() {
	uint32_t v, flb_status = 0;
	int timo;

	if (boot == kBootAsked) goto asked;
	AQ_WRITE_REG(SC, AQ_FW_GLB_CTL2_REG, 0x40e1);
	/* let the hardware complete an SMBUS transaction before the global software reset */
	aqWait(50000);

	/* an interrupted SPI burst may survive the global reset: clean the interface up by hand first */
	AQ_WRITE_REG(SC, AQ_GLB_NVR_PROVISIONING2_REG, 0x00a0);
	AQ_WRITE_REG(SC, AQ_GLB_NVR_INTERFACE1_REG, 0x009f);
	AQ_WRITE_REG(SC, AQ_GLB_NVR_INTERFACE1_REG, 0x809f);
	aqWait(50000);

	v = AQ_READ_REG(SC, AQ_FW_SOFTRESET_REG);
	v &= ~AQ_FW_SOFTRESET_DIS;
	v |= AQ_FW_SOFTRESET_RESET;
	AQ_WRITE_REG(SC, AQ_FW_SOFTRESET_REG, v);

	/* kickstart */
	AQ_WRITE_REG(SC, AQ_FW_GLB_CTL2_REG, 0x80e0);
	AQ_WRITE_REG(SC, AQ_MBOXIF_POWER_GATING_CONTROL_REG, 0);
	if (!fastStart)
		AQ_WRITE_REG(SC, AQ_GLB_GENERAL_PROVISIONING9_REG, 1);

	/* an SPI burst interrupted by the MCP reset above completes by itself */
	aqWait(50000);

	/* MAC kickstart */
	if (!fastStart) {
		AQ_WRITE_REG(SC, AQ_FW_GLB_CTL2_REG, 0x180e0);
		for (timo = 0; timo < 1000 && anaInTime(&card); timo++) {
			flb_status = AQ_READ_REG(SC, FW_MPI_DAISY_CHAIN_STATUS_REG) & 0x10;
			if (flb_status != 0)
				break;
			aqWait(1000);
		}
		if (flb_status == 0) {
			WHY("FLB> MAC kickstart failed: timed out");
			return ETIMEDOUT;
		}
		/* F/W reset */
		AQ_WRITE_REG(SC, AQ_FW_GLB_CTL2_REG, 0x80e0);
		aqWait(50000);
		fastStart = true;
	}
	AQ_WRITE_REG(SC, AQ_FW_GLB_CPU_SEM_REG(0), 1);

	globalSoftwareReset();

	bootAsked(kFwMs);
asked:
	while (AQ_READ_REG(SC, AQ_FW_VERSION_REG) == 0) {
		if (!anaInTime(&card)) return bootLater("FLB> global soft reset failed");
		aqWait(10000);
	}
	return 0;
}

/* aq1_mac_soft_reset */
int AnathemaAQ::macSoftReset(enum aq_fw_bootloader_mode *mode) {
	if (rblEnabled)
		return macSoftResetRbl(mode);
	if (mode != NULL)
		*mode = FW_BOOT_MODE_FLB;
	return macSoftResetFlb();
}

/* aq1_global_software_reset */
void AnathemaAQ::globalSoftwareReset() {
	uint32_t v;

	AQ_WRITE_REG_BIT(SC, RX_SYSCONTROL_REG, RX_SYSCONTROL_RESET_DIS, 0);
	AQ_WRITE_REG_BIT(SC, TX_SYSCONTROL_REG, TX_SYSCONTROL_RESET_DIS, 0);
	AQ_WRITE_REG_BIT(SC, FW_MPI_RESETCTRL_REG, FW_MPI_RESETCTRL_RESET_DIS, 0);

	v = AQ_READ_REG(SC, AQ_FW_SOFTRESET_REG);
	v &= ~AQ_FW_SOFTRESET_DIS;
	v |= AQ_FW_SOFTRESET_RESET;
	AQ_WRITE_REG(SC, AQ_FW_SOFTRESET_REG, v);
}

/* aq1_fw_read_version */
int AnathemaAQ::fwReadVersion() {
	while (!anaSteady((volatile uint32_t *)(regs + AQ_FW_VERSION_REG), &fwVersion) || fwVersion == 0) {
		if (!anaInTime(&card)) return bootLater("no F/W version");
		aqWait(1000);
	}
	return 0;
}

/* aq1_fw_version_init */
int AnathemaAQ::fwVersionInit() {
	uint32_t major = fwVersion >> 24;

	if (major == 1) {
		fw2x = false;
	} else if (major == 2 || major == 3) {
		fw2x = true;
	} else {
		WHY("unsupported F/W version %u.%u.%u", major, (fwVersion >> 16) & 0xff, fwVersion & 0xffff);
		return ENOTSUP;
	}

	uint32_t hwrev;
	if (!anaSteady((volatile uint32_t *)(regs + AQ_HW_REVISION_REG), &hwrev)) return EIO;
	switch (hwrev & 0x0000000f) {
	case 0x01:
		features = FEATURES_AQ1_REV_A0 | FEATURES_MPI_AQ | FEATURES_MIPS;
		break;
	case 0x02:
		features = FEATURES_AQ1_REV_B0 | FEATURES_MPI_AQ | FEATURES_MIPS | FEATURES_TPO2 | FEATURES_RPF2;
		break;
	case 0x0A:
		features = FEATURES_AQ1_REV_B1 | FEATURES_MPI_AQ | FEATURES_MIPS | FEATURES_TPO2 | FEATURES_RPF2;
		break;
	default:
		WHY("unknown revision (0x%08x)", hwrev);
		return ENOTSUP;
	}
	return 0;
}

/* aq1_hw_init_ucp */
int AnathemaAQ::hwInitUcp() {
	int timo;

	if ((fwVersion >> 24) == 1) {
		if (AQ_READ_REG(SC, FW1X_MPI_INIT2_REG) == 0) {
			uint32_t data = (uint32_t)random();
			data &= 0xfefefefe;
			data |= 0x02020202;
			AQ_WRITE_REG(SC, FW1X_MPI_INIT2_REG, data);
		}
		AQ_WRITE_REG(SC, FW1X_MPI_INIT1_REG, 0);
	}
	for (timo = 100; timo > 0; timo--) {
		mboxAddr = AQ_READ_REG(SC, FW_MPI_MBOX_ADDR_REG);
		if (mboxAddr != 0)
			break;
		aqWait(1000);
	}
	if (fwVersion < 0x01050006) {
		WHY("wrong F/W version: 1.5.6 or later required, this is %u.%u.%u", fwVersion >> 24,
		    (fwVersion >> 16) & 0xff, fwVersion & 0xffff);
		return ENOTSUP;
	}
	if (mboxAddr == 0)
		WHY("NULL MBOX");
	return 0;
}

/* aq1_fw_downld_dwords */
int AnathemaAQ::fwDownloadDwords(uint32_t addr, uint32_t *p, uint32_t cnt) {
	uint32_t v;
	int error = 0;

	WAIT_FOR(AQ_READ_REG(SC, AQ_FW_SEM_RAM_REG) == 1, 1, 10000, &error);
	if (error != 0) {
		AQ_WRITE_REG(SC, AQ_FW_SEM_RAM_REG, 1);
		v = AQ_READ_REG(SC, AQ_FW_SEM_RAM_REG);
		if (v == 0) {
			WHY("fw download: semaphore timeout");
			return ETIMEDOUT;
		}
	}

	AQ_WRITE_REG(SC, AQ_FW_MBOX_ADDR_REG, addr);

	error = 0;
	for (; cnt > 0 && error == 0; cnt--) {
		/* execute mailbox interface */
		if (!anaSteady((volatile uint32_t *)(regs + AQ_FW_MBOX_CMD_REG), &v)) {
			error = EIO;
			break;
		}
		AQ_WRITE_REG(SC, AQ_FW_MBOX_CMD_REG, v | AQ_FW_MBOX_CMD_EXECUTE);
		if (features & FEATURES_AQ1_REV_B1) {
			WAIT_FOR(AQ_READ_REG(SC, AQ_FW_MBOX_ADDR_REG) != addr, 1, 1000, &error);
		} else {
			WAIT_FOR((AQ_READ_REG(SC, AQ_FW_MBOX_CMD_REG) & AQ_FW_MBOX_CMD_BUSY) == 0, 1, 1000, &error);
		}
		*p++ = AQ_READ_REG(SC, AQ_FW_MBOX_VAL_REG);
		addr += sizeof(uint32_t);
	}
	AQ_WRITE_REG(SC, AQ_FW_SEM_RAM_REG, 1);

	if (error != 0)
		WHY("fw download: %s", error == EIO ? "the command register reads differently every time" : "timeout");
	return error;
}

/* aq_hw_reset, then aq_fw2x_reset (or the FW 1.x stub) */
int AnathemaAQ::hwReset() {
	int error;

	/* disable irq */
	AQ_WRITE_REG_BIT(SC, AQ_INTR_CTRL_REG, AQ_INTR_CTRL_RESET_DIS, 0);
	/* apply */
	AQ_WRITE_REG_BIT(SC, AQ_INTR_CTRL_REG, AQ_INTR_CTRL_RESET_IRQ, 1);
	/* wait ack 10 times by 1ms */
	WAIT_FOR((AQ_READ_REG(SC, AQ_INTR_CTRL_REG) & AQ_INTR_CTRL_RESET_IRQ) == 0, 1000, 10, &error);
	if (error != 0) {
		WHY("IRQ reset failed: %d", error);
		return error;
	}

	if (aq2)
		return aq2FwReset();
	if (!fw2x)
		return 0;   /* aq_fw1x_reset: nothing to do */

	uint32_t caps[2] = { 0, 0 };
	error = fwDownloadDwords(mboxAddr + AQ_FW2X_MBOX_CAPS, caps, 2);
	if (error != 0) {
		WHY("fw2x> can't get F/W capabilities mask, error %d", error);
		return error;
	}
	fwCaps = caps[0] | ((uint64_t)caps[1] << 32);
	return 0;
}

/* aq1_get_mac_addr (or aq2_get_mac_addr, through OpenBSD's fw_ops) */
int AnathemaAQ::getMacAddr() {
	uint32_t mac_addr[2] = { 0, 0 };
	uint32_t efuse_shadow_addr;
	int err;

	if (aq2)
		return aq2GetMacAddr();

	if ((fwVersion >> 24) >= 2)
		efuse_shadow_addr = AQ_READ_REG(SC, FW2X_MPI_EFUSEADDR_REG);
	else
		efuse_shadow_addr = AQ_READ_REG(SC, FW1X_MPI_EFUSEADDR_REG);
	if (efuse_shadow_addr == 0) {
		WHY("cannot get efuse addr");
		return ENXIO;
	}
	err = fwDownloadDwords(efuse_shadow_addr + (40 * 4), mac_addr, 2);
	if (err != 0)
		return err;
	if (mac_addr[0] == 0 && mac_addr[1] == 0) {
		WHY("mac address not found");
		return ENXIO;
	}
	mac_addr[0] = OSSwapHostToBigInt32(mac_addr[0]);
	mac_addr[1] = OSSwapHostToBigInt32(mac_addr[1]);
	memcpy(enaddr, mac_addr, ETHER_ADDR_LEN);
	return 0;
}

/* ---- AQ2 (Atlantic 2) firmware interface, after OpenBSD */

/* aq2_interface_buffer_read: a consistent copy of firmware output, between two equal transaction counters */
int AnathemaAQ::aq2InterfaceBufferRead(uint32_t reg0, uint32_t *data0, uint32_t size0) {
	uint32_t tid0, tid1, reg, *data, size;
	int timo;

	for (timo = 1000; timo > 0 && anaInTime(&card); timo--) {
		tid0 = AQ_READ_REG(SC, AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_REG);
		if (((tid0 & AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_A) >> AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_A_S) !=
		    ((tid0 & AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_B) >> AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_B_S)) {
			aqWait(10);
			continue;
		}
		for (reg = reg0, data = data0, size = size0; size >= 4; reg += 4, data++, size -= 4)
			*data = AQ_READ_REG(SC, reg);
		tid1 = AQ_READ_REG(SC, AQ2_FW_INTERFACE_OUT_TRANSACTION_ID_REG);
		if (tid0 == tid1)
			return 0;
		aqWait(10);
	}
	WHY("interface buffer read timeout");
	return ETIMEDOUT;
}

/* aq2_fw_reboot; the waits (2 s for the boot to start, 20 s for the firmware) sleep in 1 ms steps */
int AnathemaAQ::aq2FwReboot() {
	uint32_t v;
	int timo, err;
	uint32_t filter_caps[3];

	aq2 = true;
	features = FEATURES_AQ2;

	if (boot != kBootAsked) {
		AQ_WRITE_REG(SC, AQ2_MCP_HOST_REQ_INT_CLR_REG, 1);
		AQ_WRITE_REG(SC, AQ2_MIF_BOOT_REG, 1);      /* reboot request */
		for (timo = 2000; timo > 0; timo--) {
			v = AQ_READ_REG(SC, AQ2_MIF_BOOT_REG);
			if (((v & AQ2_MIF_BOOT_BOOT_STARTED) && v != 0xffffffff) || !anaInTime(&card))
				break;
			aqWait(1000);
		}
		if (timo <= 0 || card.gone) {
			WHY("FW reboot timeout");
			return ETIMEDOUT;
		}
		bootAsked(kFw2Ms);
	}

	for (;;) {
		v = AQ_READ_REG(SC, AQ2_MIF_BOOT_REG);
		if (v != 0xffffffff && ((v & AQ2_MIF_BOOT_FW_INIT_FAILED) || (v & AQ2_MIF_BOOT_FW_INIT_COMP_SUCCESS)))
			break;
		v = AQ_READ_REG(SC, AQ2_MCP_HOST_REQ_INT_REG);
		if (v != 0xffffffff && (v & AQ2_MCP_HOST_REQ_INT_READY))
			break;
		if (!anaInTime(&card)) return bootLater("FW restart timeout");
		aqWait(1000);
	}

	v = AQ_READ_REG(SC, AQ2_MIF_BOOT_REG);
	if (v & AQ2_MIF_BOOT_FW_INIT_FAILED) {
		WHY("FW restart failed");
		return ETIMEDOUT;
	}

	v = AQ_READ_REG(SC, AQ2_MCP_HOST_REQ_INT_REG);
	if (v & AQ2_MCP_HOST_REQ_INT_READY) {
		WHY("firmware required (a card without flash: host-loaded firmware is not implemented, as in OpenBSD)");
		return ENXIO;
	}

	/* the AQ2 firmware version: the bit layout and its meaning differ from the AQ1's */
	err = aq2InterfaceBufferRead(AQ2_FW_INTERFACE_OUT_VERSION_BUNDLE_REG, &v, sizeof(v));
	if (err != 0)
		return err;
	fwVersion = (((v & AQ2_FW_INTERFACE_OUT_VERSION_MAJOR) >> AQ2_FW_INTERFACE_OUT_VERSION_MAJOR_S) << 24) |
	    (((v & AQ2_FW_INTERFACE_OUT_VERSION_MINOR) >> AQ2_FW_INTERFACE_OUT_VERSION_MINOR_S) << 16) |
	    (((v & AQ2_FW_INTERFACE_OUT_VERSION_BUILD) >> AQ2_FW_INTERFACE_OUT_VERSION_BUILD_S));

	err = aq2InterfaceBufferRead(AQ2_FW_INTERFACE_OUT_VERSION_IFACE_REG, &v, sizeof(v));
	if (err != 0)
		return err;
	switch (v & AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER) {
	case AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_A0:
		features |= FEATURES_AQ2_IFACE_A0;
		break;
	case AQ2_FW_INTERFACE_OUT_VERSION_IFACE_VER_B0:
		features |= FEATURES_AQ2_IFACE_B0;
		break;
	default:
		WHY("unknown firmware interface version 0x%08x", v);
		break;
	}

	err = aq2InterfaceBufferRead(AQ2_FW_INTERFACE_OUT_FILTER_CAPS_REG, filter_caps, sizeof(filter_caps));
	if (err != 0)
		return err;
	artFilterBaseIndex = ((filter_caps[2] & AQ2_FW_INTERFACE_OUT_FILTER_CAPS3_RESOLVER_BASE_INDEX) >>
	    AQ2_FW_INTERFACE_OUT_FILTER_CAPS3_RESOLVER_BASE_INDEX_SHIFT) * 8;
	return 0;
}

/* aq2_fw_wait_shared_ack: hand the input buffer over and wait until the firmware has taken it */
int AnathemaAQ::aq2FwWaitSharedAck() {
	int error;

	AQ_WRITE_REG(SC, AQ2_MIF_HOST_FINISHED_STATUS_WRITE_REG, AQ2_MIF_HOST_FINISHED_STATUS_ACK);
	WAIT_FOR((AQ_READ_REG(SC, AQ2_MIF_HOST_FINISHED_STATUS_READ_REG) & AQ2_MIF_HOST_FINISHED_STATUS_ACK) == 0,
	    1000, 1000, &error);
	return error;
}

/* aq2_fw_reset */
int AnathemaAQ::aq2FwReset() {
	uint32_t v;
	int error;

	AQ_WRITE_REG_BIT(SC, AQ2_FW_INTERFACE_IN_LINK_CONTROL_REG, AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE,
	    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE_ACTIVE);

	/* OpenBSD's MCLBYTES + an Ethernet header; this driver never takes more than its 2 KB buffers either */
	AQ_WRITE_REG(SC, AQ2_FW_INTERFACE_IN_MTU_REG, kBufSize + ETHER_HDR_LEN);

	v = AQ_READ_REG(SC, AQ2_FW_INTERFACE_IN_REQUEST_POLICY_REG);
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_MCAST_QUEUE_OR_TC;
	v &= ~AQ2_FW_INTERFACE_IN_REQUEST_POLICY_MCAST_RX_QUEUE_TC_INDEX;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_MCAST_ACCEPT;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_BCAST_QUEUE_OR_TC;
	/* OpenBSD 1.42 has "v &= ...BCAST_RX_QUEUE_TC_INDEX" here, without the ~, which also clears the multicast bits
	 * just set; the neighbouring lines show the intent, so the index is cleared as for multicast and promiscuous */
	v &= ~AQ2_FW_INTERFACE_IN_REQUEST_POLICY_BCAST_RX_QUEUE_TC_INDEX;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_BCAST_ACCEPT;
	v |= AQ2_FW_INTERFACE_IN_REQUEST_POLICY_PROMISC_QUEUE_OR_TC;
	v &= ~AQ2_FW_INTERFACE_IN_REQUEST_POLICY_PROMISC_RX_QUEUE_TX_INDEX;
	AQ_WRITE_REG(SC, AQ2_FW_INTERFACE_IN_REQUEST_POLICY_REG, v);

	error = aq2FwWaitSharedAck();
	if (error != 0)
		WHY("reset timed out");
	return error;
}

/* aq2_get_mac_addr: the firmware leaves the permanent address in the input buffer */
int AnathemaAQ::aq2GetMacAddr() {
	uint32_t mac_addr[2];

	mac_addr[0] = AQ_READ_REG(SC, AQ2_FW_INTERFACE_IN_MAC_ADDRESS_REG);
	mac_addr[1] = AQ_READ_REG(SC, AQ2_FW_INTERFACE_IN_MAC_ADDRESS_REG + 4);
	if (mac_addr[0] == 0 && mac_addr[1] == 0) {
		WHY("mac address not found");
		return ENXIO;
	}
	mac_addr[0] = OSSwapHostToLittleInt32(mac_addr[0]);
	mac_addr[1] = OSSwapHostToLittleInt32(mac_addr[1]);
	memcpy(enaddr, mac_addr, ETHER_ADDR_LEN);
	return 0;
}

/* aq2_filter_art_set: one action resolver entry, under the semaphore the firmware shares */
int AnathemaAQ::aq2FilterArtSet(uint32_t idx, uint32_t tag, uint32_t mask, uint32_t action) {
	int error;

	WAIT_FOR(AQ_READ_REG(SC, AQ2_ART_SEM_REG) == 1, 10, 1000, &error);
	if (error != 0) {
		WHY("AQ2_ART_SEM_REG timeout");
		return error;
	}
	idx += artFilterBaseIndex;
	AQ_WRITE_REG(SC, AQ2_RPF_ACT_ART_REQ_TAG_REG(idx), tag);
	AQ_WRITE_REG(SC, AQ2_RPF_ACT_ART_REQ_MASK_REG(idx), mask);
	AQ_WRITE_REG(SC, AQ2_RPF_ACT_ART_REQ_ACTION_REG(idx), action);
	AQ_WRITE_REG(SC, AQ2_ART_SEM_REG, 1);
	return 0;
}

/* aq_hw_init, for one queue pair on one interrupt (multivec 0) */
int AnathemaAQ::hwInit(int irqmode) {
	uint32_t v;

	if (!aq2) {
		/* force limit MRRS on RDM/TDM to 2K */
		v = AQ_READ_REG(SC, AQ_PCI_REG_CONTROL_6_REG);
		AQ_WRITE_REG(SC, AQ_PCI_REG_CONTROL_6_REG, (v & ~0x0707) | 0x0404);

		/* TX DMA total request limit: B0 cannot take more than (8K-MRRS) of incoming DMA data; 24 x 256 bytes */
		AQ_WRITE_REG(SC, AQ_HW_TX_DMA_TOTAL_REQ_LIMIT_REG, 24);
	} else {
		uint32_t fpgaver, speed;

		fpgaver = AQ_READ_REG(SC, AQ2_HW_FPGA_VERSION_REG);
		if (fpgaver < 0x01000000)
			speed = AQ2_LAUNCHTIME_CTRL_RATIO_SPEED_FULL;
		else if (fpgaver >= 0x01008502)
			speed = AQ2_LAUNCHTIME_CTRL_RATIO_SPEED_HALF;
		else
			speed = AQ2_LAUNCHTIME_CTRL_RATIO_SPEED_QUARTER;
		AQ_WRITE_REG_BIT(SC, AQ2_LAUNCHTIME_CTRL_REG, AQ2_LAUNCHTIME_CTRL_RATIO, speed);
	}

	hwInitTxPath();
	hwInitRxPath();

	setMacAddr(AQ_HW_MAC_OWN, enaddr);

	setLinkMode(AQ_LINK_NONE, AQ_FC_NONE);

	hwQosSet();

	if (aq2)
		AQ_WRITE_REG_BIT(SC, AQ2_RPF_NEW_CTRL_REG, AQ2_RPF_NEW_CTRL_ENABLE, 1);

	/* enable interrupt */
	AQ_WRITE_REG(SC, AQ_INTR_CTRL_REG, AQ_INTR_CTRL_RESET_DIS);
	AQ_WRITE_REG_BIT(SC, AQ_INTR_CTRL_REG, AQ_INTR_CTRL_MULTIVEC, 0);
	AQ_WRITE_REG_BIT(SC, AQ_INTR_CTRL_REG, AQ_INTR_CTRL_IRQMODE, irqmode);

	AQ_WRITE_REG(SC, AQ_INTR_AUTOMASK_REG, 0xffffffff);

	AQ_WRITE_REG(SC, AQ_GEN_INTR_MAP_REG(0),
	    ((AQ_B0_ERR_INT << 24) | (1U << 31)) | ((AQ_B0_ERR_INT << 16) | (1 << 23)));

	/* link interrupt: on the one vector, with the queue's (OpenBSD gives it its own) */
	AQ_WRITE_REG(SC, AQ_GEN_INTR_MAP_REG(3), (1 << 7) | kIrqVector);
	return 0;
}

/* aq_hw_init_tx_path */
void AnathemaAQ::hwInitTxPath() {
	/* Tx TC/RSS number config */
	AQ_WRITE_REG_BIT(SC, TPB_TX_BUF_REG, TPB_TX_BUF_TC_MODE_EN, 1);

	AQ_WRITE_REG_BIT(SC, THM_LSO_TCP_FLAG1_REG, THM_LSO_TCP_FLAG1_FIRST, 0x0ff6);
	AQ_WRITE_REG_BIT(SC, THM_LSO_TCP_FLAG1_REG, THM_LSO_TCP_FLAG1_MID, 0x0ff6);
	AQ_WRITE_REG_BIT(SC, THM_LSO_TCP_FLAG2_REG, THM_LSO_TCP_FLAG2_LAST, 0x0f7f);

	/* misc */
	AQ_WRITE_REG(SC, TX_TPO2_REG, (features & FEATURES_TPO2) ? TX_TPO2_EN : 0);
	AQ_WRITE_REG_BIT(SC, TDM_DCA_REG, TDM_DCA_EN, 0);
	AQ_WRITE_REG_BIT(SC, TDM_DCA_REG, TDM_DCA_MODE, 0);

	AQ_WRITE_REG_BIT(SC, TPB_TX_BUF_REG, TPB_TX_BUF_SCP_INS_EN, 1);

	if ((features & FEATURES_AQ1_REV_B) || aq2)
		AQ_WRITE_REG_BIT(SC, TPB_TX_BUF_REG, TPB_TX_BUF_CLK_GATE_EN, 0);
}

/* aq_hw_init_rx_path, for one queue (no RSS) */
void AnathemaAQ::hwInitRxPath() {
	int i;

	/* clear setting */
	AQ_WRITE_REG_BIT(SC, RPB_RPF_RX_REG, RPB_RPF_RX_TC_MODE, 0);
	AQ_WRITE_REG_BIT(SC, RPB_RPF_RX_REG, RPB_RPF_RX_FC_MODE, 0);

	if (aq2)
		AQ_WRITE_REG_BIT(SC, AQ2_RPF_REDIR2_REG, AQ2_RPF_REDIR2_HASHTYPE, AQ2_RPF_REDIR2_HASHTYPE_ALL);

	AQ_WRITE_REG(SC, RX_FLR_RSS_CONTROL1_REG, 0);

	if (!aq2) {
		for (i = 0; i < 32; i++)
			AQ_WRITE_REG_BIT(SC, RPF_ETHERTYPE_FILTER_REG(i), RPF_ETHERTYPE_FILTER_EN, 0);
	}

	/* L2 and multicast filters */
	for (i = 0; i < AQ_HW_MAC_NUM; i++) {
		AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(i), RPF_L2UC_MSW_EN, 0);
		AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(i), RPF_L2UC_MSW_ACTION, RPF_ACTION_HOST);
	}
	AQ_WRITE_REG(SC, RPF_MCAST_FILTER_MASK_REG, 0);
	AQ_WRITE_REG(SC, RPF_MCAST_FILTER_REG(0), 0x00010fff);

	/* VLAN filters */
	AQ_WRITE_REG_BIT(SC, RPF_VLAN_TPID_REG, RPF_VLAN_TPID_OUTER, 0x88a8);   /* ETHERTYPE_QINQ */
	AQ_WRITE_REG_BIT(SC, RPF_VLAN_TPID_REG, RPF_VLAN_TPID_INNER, 0x8100);   /* ETHERTYPE_VLAN */
	AQ_WRITE_REG_BIT(SC, RPF_VLAN_MODE_REG, RPF_VLAN_MODE_PROMISC, 1);

	if ((features & FEATURES_AQ1_REV_B) || aq2) {
		AQ_WRITE_REG_BIT(SC, RPF_VLAN_MODE_REG, RPF_VLAN_MODE_ACCEPT_UNTAGGED, 1);
		AQ_WRITE_REG_BIT(SC, RPF_VLAN_MODE_REG, RPF_VLAN_MODE_UNTAGGED_ACTION, RPF_ACTION_HOST);
	}

	if (aq2) {
		/* our address and broadcast get tag 1; the action resolver drops frames with neither that tag nor the
		 * all-multicast one and sends the rest to traffic class 0. OpenBSD also drops tagged frames that no VLAN filter
		 * took; nobody sets such filters here, so that rule stays off, or a VLAN would never receive anything */
		AQ_WRITE_REG_BIT(SC, AQ2_RPF_REC_TAB_ENABLE_REG, AQ2_RPF_REC_TAB_ENABLE_MASK, 0xffff);
		AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(0), RPF_L2UC_MSW_TAG, 1);
		AQ_WRITE_REG_BIT(SC, AQ2_RPF_L2BC_TAG_REG, AQ2_RPF_L2BC_TAG_MASK, 1);

		aq2FilterArtSet(AQ2_RPF_INDEX_L2_PROMISC_OFF, 0, AQ2_RPF_TAG_UC_MASK | AQ2_RPF_TAG_ALLMC_MASK,
		    AQ2_ART_ACTION_DROP);
		aq2FilterArtSet(AQ2_RPF_INDEX_VLAN_PROMISC_OFF, 0, AQ2_RPF_TAG_VLAN_MASK | AQ2_RPF_TAG_UNTAG_MASK,
		    AQ2_ART_ACTION_DISABLE);
		/* one queue: every priority to traffic class 0 (OpenBSD: i % nqueues) */
		for (i = 0; i < 8; i++)
			aq2FilterArtSet(AQ2_RPF_INDEX_PCP_TO_TC + i, (i << AQ2_RPF_TAG_PCP_SHIFT), AQ2_RPF_TAG_PCP_MASK,
			    AQ2_ART_ACTION_ASSIGN_TC(0));
	} else {
		if (features & FEATURES_RPF2)
			AQ_WRITE_REG(SC, RX_TCP_RSS_HASH_REG, RX_TCP_RSS_HASH_RPF2);
		else
			AQ_WRITE_REG(SC, RX_TCP_RSS_HASH_REG, 0);
		/* "we might want to figure out what this magic number does" (OpenBSD) */
		AQ_WRITE_REG_BIT(SC, RX_TCP_RSS_HASH_REG, RX_TCP_RSS_HASH_TYPE, 0x001e);
	}

	AQ_WRITE_REG_BIT(SC, RPF_L2BC_REG, RPF_L2BC_EN, 1);
	AQ_WRITE_REG_BIT(SC, RPF_L2BC_REG, RPF_L2BC_ACTION, RPF_ACTION_HOST);
	AQ_WRITE_REG_BIT(SC, RPF_L2BC_REG, RPF_L2BC_THRESHOLD, 0xffff);

	AQ_WRITE_REG_BIT(SC, RX_DMA_DCA_REG, RX_DMA_DCA_EN, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DCA_REG, RX_DMA_DCA_MODE, 0);
}

/* aq_hw_qos_set */
void AnathemaAQ::hwQosSet() {
	uint32_t tc = 0, buff_size;

	/* TPS descriptor rate init */
	AQ_WRITE_REG_BIT(SC, TPS_DESC_RATE_REG, TPS_DESC_RATE_TA_RST, 0);
	AQ_WRITE_REG_BIT(SC, TPS_DESC_RATE_REG, TPS_DESC_RATE_LIM, 0xa);

	/* TPS VM init */
	AQ_WRITE_REG_BIT(SC, TPS_DESC_VM_ARB_MODE_REG, TPS_DESC_VM_ARB_MODE, 0);

	/* TPS TC credits init */
	AQ_WRITE_REG_BIT(SC, TPS_DESC_TC_ARB_MODE_REG, TPS_DESC_TC_ARB_MODE, 0);
	AQ_WRITE_REG_BIT(SC, TPS_DATA_TC_ARB_MODE_REG, TPS_DATA_TC_ARB_MODE, 0);

	if (aq2) {
		AQ_WRITE_REG_BIT(SC, TPS_DATA_TCT_REG(tc), TPS2_DATA_TCT_CREDIT_MAX, 0xfff0);
		AQ_WRITE_REG_BIT(SC, TPS_DATA_TCT_REG(tc), TPS2_DATA_TCT_WEIGHT, 0x640);
	} else {
		AQ_WRITE_REG_BIT(SC, TPS_DATA_TCT_REG(tc), TPS_DATA_TCT_CREDIT_MAX, 0xfff);
		AQ_WRITE_REG_BIT(SC, TPS_DATA_TCT_REG(tc), TPS_DATA_TCT_WEIGHT, 0x64);
	}
	AQ_WRITE_REG_BIT(SC, TPS_DESC_TCT_REG(tc), TPS_DESC_TCT_CREDIT_MAX, 0x50);
	AQ_WRITE_REG_BIT(SC, TPS_DESC_TCT_REG(tc), TPS_DESC_TCT_WEIGHT, 0x1e);

	/* Tx buf size */
	buff_size = aq2 ? AQ2_HW_TXBUF_MAX : AQ_HW_TXBUF_MAX;
	AQ_WRITE_REG_BIT(SC, TPB_TXB_BUFSIZE_REG(tc), TPB_TXB_BUFSIZE, buff_size);
	AQ_WRITE_REG_BIT(SC, TPB_TXB_THRESH_REG(tc), TPB_TXB_THRESH_HI, (buff_size * (1024 / 32) * 66) / 100);
	AQ_WRITE_REG_BIT(SC, TPB_TXB_THRESH_REG(tc), TPB_TXB_THRESH_LO, (buff_size * (1024 / 32) * 50) / 100);

	/* QoS Rx buf size per TC */
	buff_size = aq2 ? AQ2_HW_RXBUF_MAX : AQ_HW_RXBUF_MAX;
	AQ_WRITE_REG_BIT(SC, RPB_RXB_BUFSIZE_REG(tc), RPB_RXB_BUFSIZE, buff_size);
	AQ_WRITE_REG_BIT(SC, RPB_RXB_XOFF_REG(tc), RPB_RXB_XOFF_EN, 0);
	AQ_WRITE_REG_BIT(SC, RPB_RXB_XOFF_REG(tc), RPB_RXB_XOFF_THRESH_HI, (buff_size * (1024 / 32) * 66) / 100);
	AQ_WRITE_REG_BIT(SC, RPB_RXB_XOFF_REG(tc), RPB_RXB_XOFF_THRESH_LO, (buff_size * (1024 / 32) * 50) / 100);

	/* QoS 802.1p priority -> TC mapping */
	for (int i = 0; i < 8; i++)
		AQ_WRITE_REG_BIT(SC, RPF_RPB_RX_TC_UPT_REG, RPF_RPB_RX_TC_UPT_MASK(i), 0);

	/* ring to TC mapping */
	if (aq2) {
		AQ_WRITE_REG_BIT(SC, TPB_TX_BUF_REG, TPB_TX_BUF_TC_Q_RAND_MAP_EN, 1);

		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(0), 0x00000000);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(1), 0x00000000);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(2), 0x01010101);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(3), 0x01010101);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(4), 0x02020202);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(5), 0x02020202);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(6), 0x03030303);
		AQ_WRITE_REG(SC, AQ2_TX_Q_TC_MAP_REG(7), 0x03030303);

		AQ_WRITE_REG(SC, AQ2_RX_Q_TC_MAP_REG(0), 0x00000000);
		AQ_WRITE_REG(SC, AQ2_RX_Q_TC_MAP_REG(1), 0x11111111);
		AQ_WRITE_REG(SC, AQ2_RX_Q_TC_MAP_REG(2), 0x22222222);
		AQ_WRITE_REG(SC, AQ2_RX_Q_TC_MAP_REG(3), 0x33333333);
	}
}

/* aq_set_mac_addr: filter index 0 is our own address, the rest are multicast addresses */
void AnathemaAQ::setMacAddr(int index, const uint8_t *addr) {
	uint32_t h, l;

	if (index >= AQ_HW_MAC_NUM)
		return;
	if (addr == NULL) {
		AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(index), RPF_L2UC_MSW_EN, 0);
		return;
	}
	h = (addr[0] << 8) | (addr[1]);
	l = ((uint32_t)addr[2] << 24) | (addr[3] << 16) | (addr[4] << 8) | (addr[5]);

	/* disable, set, and enable */
	AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(index), RPF_L2UC_MSW_EN, 0);
	AQ_WRITE_REG(SC, RPF_L2UC_LSW_REG(index), l);
	AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(index), RPF_L2UC_MSW_MACADDR_HI, h);
	AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(index), RPF_L2UC_MSW_ACTION, RPF_ACTION_HOST);
	if (aq2)
		AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(index), RPF_L2UC_MSW_TAG, 1);
	AQ_WRITE_REG_BIT(SC, RPF_L2UC_MSW_REG(index), RPF_L2UC_MSW_EN, 1);
}

/* aq2_fw_set_mode: rates, pause, and link up (mode active) or shut down for AQ_LINK_NONE */
static uint32_t aq2LinkOptions(uint32_t v, uint32_t speed, uint32_t fc) {
	v &= ~(AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10G | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N5G |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_5G | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N2G5 |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_2G5 | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G_HD | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M_HD |
	    AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M_HD);
	v &= ~AQ2_FW_INTERFACE_IN_LINK_OPTIONS_LINK_UP;

	if (speed & AQ_LINK_10G)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10G;
	if (speed & AQ_LINK_5G)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N5G | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_5G;
	if (speed & AQ_LINK_2G5)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_N2G5 | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_2G5;
	if (speed & AQ_LINK_1G)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_1G_HD;
	if (speed & AQ_LINK_100M)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_100M_HD;
	if (speed & AQ_LINK_10M)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_RATE_10M_HD;

	/* flow control */
	v &= ~(AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_TX | AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_RX);
	if (fc & AQ_FC_TX)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_TX;
	if (fc & AQ_FC_RX)
		v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_PAUSE_RX;
	return v;
}

/* aq_fw2x_set_mode with MPI_INIT, or aq2_fw_set_mode; FW 1.x: OpenBSD's aq_fw1x_set_mode does nothing either */
void AnathemaAQ::setLinkMode(uint32_t speed, uint32_t fc) {
	if (aq2) {
		uint32_t v = aq2LinkOptions(AQ_READ_REG(SC, AQ2_FW_INTERFACE_IN_LINK_OPTIONS_REG), speed, fc);

		if (speed == AQ_LINK_NONE) {
			AQ_WRITE_REG_BIT(SC, AQ2_FW_INTERFACE_IN_LINK_CONTROL_REG, AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE,
			    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE_SHUTDOWN);
		} else {
			AQ_WRITE_REG_BIT(SC, AQ2_FW_INTERFACE_IN_LINK_CONTROL_REG, AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE,
			    AQ2_FW_INTERFACE_IN_LINK_CONTROL_MODE_ACTIVE);
			v |= AQ2_FW_INTERFACE_IN_LINK_OPTIONS_LINK_UP;
		}
		AQ_WRITE_REG(SC, AQ2_FW_INTERFACE_IN_LINK_OPTIONS_REG, v);
		if (aq2FwWaitSharedAck() != 0)
			WHY("link mode: firmware did not take the request");
		return;
	}
	if (!fw2x)
		return;
	/* every bit of this word is an order to the firmware, one of them opens the eFuses: never write an odd read back */
	uint32_t lo, hi;
	if (!anaSteady((volatile uint32_t *)(regs + FW2X_MPI_CONTROL_REG), &lo) ||
	    !anaSteady((volatile uint32_t *)(regs + FW2X_MPI_CONTROL_REG + 4), &hi)) {
		WHY("link mode: the firmware's control register reads differently every time, left alone");
		return;
	}
	uint64_t mpi_ctrl = (uint64_t)hi << 32 | lo;

	mpi_ctrl &= ~FW2X_CTRL_RATE_MASK;
	if (speed & AQ_LINK_10G)
		mpi_ctrl |= FW2X_CTRL_RATE_10G;
	if (speed & AQ_LINK_5G)
		mpi_ctrl |= FW2X_CTRL_RATE_5G;
	if (speed & AQ_LINK_2G5)
		mpi_ctrl |= FW2X_CTRL_RATE_2G5;
	if (speed & AQ_LINK_1G)
		mpi_ctrl |= FW2X_CTRL_RATE_1G;
	if (speed & AQ_LINK_100M)
		mpi_ctrl |= FW2X_CTRL_RATE_100M;

	mpi_ctrl &= ~FW2X_CTRL_LINK_DROP;
	mpi_ctrl &= ~FW2X_CTRL_EEE_MASK;      /* EEE off, as OpenBSD's attach asks */

	mpi_ctrl &= ~(FW2X_CTRL_PAUSE | FW2X_CTRL_ASYMMETRIC_PAUSE);
	if (fc & AQ_FC_RX)
		mpi_ctrl |= FW2X_CTRL_PAUSE;
	if (fc & AQ_FC_TX)
		mpi_ctrl |= FW2X_CTRL_ASYMMETRIC_PAUSE;

	AQ_WRITE64_REG(SC, FW2X_MPI_CONTROL_REG, mpi_ctrl);
}

/* aq_fw2x_get_mode or aq2_fw_get_mode: the link speed in Mbit/s, 0 when down */
uint32_t AnathemaAQ::getLinkSpeed(uint32_t *fc) {
	const uint32_t kNoAnswer = 0xffffffff;      /* it reads differently every time, or all ones */
	if (aq2) {
		uint32_t v;
		if (!anaSteady((volatile uint32_t *)(regs + AQ2_FW_INTERFACE_OUT_LINK_STATUS_REG), &v)) return kNoAnswer;
		uint32_t speed;

		switch ((v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE) >> AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_S) {
		case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_10G:
			speed = 10000;
			break;
		case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_5G:
			speed = 5000;
			break;
		case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_2G5:
			speed = 2500;
			break;
		case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_1G:
			speed = 1000;
			break;
		case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_100M:
			speed = 100;
			break;
		case AQ2_FW_INTERFACE_OUT_LINK_STATUS_RATE_10M:
			speed = 10;
			break;
		default:
			speed = 0;
			break;
		}
		*fc = AQ_FC_NONE;
		if (v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_PAUSE_TX)
			*fc |= AQ_FC_TX;
		if (v & AQ2_FW_INTERFACE_OUT_LINK_STATUS_PAUSE_RX)
			*fc |= AQ_FC_RX;
		return speed;
	}
	if (!fw2x) {
		*fc = AQ_FC_NONE;
		return 0;
	}
	uint32_t lo, hi;
	if (!anaSteady((volatile uint32_t *)(regs + FW2X_MPI_STATE_REG), &lo) ||
	    !anaSteady((volatile uint32_t *)(regs + FW2X_MPI_STATE_REG + 4), &hi)) return kNoAnswer;
	uint64_t mpi_state = (uint64_t)hi << 32 | lo;
	uint32_t speed;

	if (mpi_state & FW2X_CTRL_RATE_10G)
		speed = 10000;
	else if (mpi_state & FW2X_CTRL_RATE_5G)
		speed = 5000;
	else if (mpi_state & FW2X_CTRL_RATE_2G5)
		speed = 2500;
	else if (mpi_state & FW2X_CTRL_RATE_1G)
		speed = 1000;
	else if (mpi_state & FW2X_CTRL_RATE_100M)
		speed = 100;
	else
		speed = 0;

	*fc = AQ_FC_NONE;
	if (mpi_state & FW2X_CTRL_PAUSE)
		*fc |= AQ_FC_RX;
	if (mpi_state & FW2X_CTRL_ASYMMETRIC_PAUSE)
		*fc |= AQ_FC_TX;
	return speed;
}

/* aq_txring_reset */
void AnathemaAQ::txRingReset(bool start) {
	txProd = txCons = txSinceWb = 0;
	AQ_WRITE_REG_BIT(SC, TX_DMA_DESC_REG(0), TX_DMA_DESC_EN, 0);
	if (!start)
		return;

	AQ_WRITE_REG(SC, TX_DMA_DESC_BASE_ADDRLSW_REG(0), (uint32_t)txRing.pa);
	AQ_WRITE_REG(SC, TX_DMA_DESC_BASE_ADDRMSW_REG(0), (uint32_t)(txRing.pa >> 32));
	/* the length field (bits 3.., in eights) is wider than OpenBSD's mask, which stops at 2040 descriptors */
	AQ_WRITE_REG(SC, TX_DMA_DESC_REG(0), (AQ_READ_REG(SC, TX_DMA_DESC_REG(0)) & ~0x1ff8u) | (kNumTx / 8) << 3);

	txProd = AQ_READ_REG(SC, TX_DMA_DESC_TAIL_PTR_REG(0)) % kNumTx;
	txCons = txProd;
	txWatch.start = txCons;         /* the chip keeps its place across a reset: not always 0, and no progress */
	AQ_WRITE_REG(SC, TX_DMA_DESC_WRWB_THRESH_REG(0), 0);

	AQ_WRITE_REG_BIT(SC, AQ_INTR_IRQ_MAP_TX_REG(0), AQ_INTR_IRQ_MAP_TX_IRQMAP(0), kIrqVector);
	AQ_WRITE_REG_BIT(SC, AQ_INTR_IRQ_MAP_TX_REG(0), AQ_INTR_IRQ_MAP_TX_EN(0), 1);

	AQ_WRITE_REG_BIT(SC, TX_DMA_DESC_REG(0), TX_DMA_DESC_EN, 1);

	AQ_WRITE_REG_BIT(SC, TDM_DCAD_REG(0), TDM_DCAD_CPUID, 0);
	AQ_WRITE_REG_BIT(SC, TDM_DCAD_REG(0), TDM_DCAD_CPUID_EN, 0);
}

/* aq_rxring_reset, and aq_rx_fill for fixed per-slot buffers */
void AnathemaAQ::rxRingReset(bool start) {
	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_REG(0), RX_DMA_DESC_EN, 0);
	if (!start)
		return;

	AQ_WRITE_REG(SC, RX_DMA_DESC_BASE_ADDRLSW_REG(0), (uint32_t)rxRing.pa);
	AQ_WRITE_REG(SC, RX_DMA_DESC_BASE_ADDRMSW_REG(0), (uint32_t)(rxRing.pa >> 32));
	AQ_WRITE_REG(SC, RX_DMA_DESC_REG(0), (AQ_READ_REG(SC, RX_DMA_DESC_REG(0)) & ~0x1ff8u) | (kNumRx / 8) << 3);

	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_BUFSIZE_REG(0), RX_DMA_DESC_BUFSIZE_DATA, kBufSize / 1024);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_BUFSIZE_REG(0), RX_DMA_DESC_BUFSIZE_HDR, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_REG(0), RX_DMA_DESC_HEADER_SPLIT, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_REG(0), RX_DMA_DESC_VLAN_STRIP, 0);   /* no VLAN tag offload */

	rxNext = (AQ_READ_REG(SC, RX_DMA_DESC_HEAD_PTR_REG(0)) & 0x1fff) % kNumRx;
	rxDropping = false;
	for (uint32_t i = 0; i < kNumRx; i++) {
		rx[i].read.buf_addr = rxBuf.pa + (uint64_t)i * kBufSize;
		rx[i].read.hdr_addr = 0;
	}
	__sync_synchronize();
	/* the hardware owns head..tail-1: every slot but one */
	AQ_WRITE_REG(SC, RX_DMA_DESC_TAIL_PTR_REG(0), (rxNext + kNumRx - 1) % kNumRx);

	AQ_WRITE_REG_BIT(SC, AQ_INTR_IRQ_MAP_RX_REG(0), AQ_INTR_IRQ_MAP_RX_IRQMAP(0), kIrqVector);
	AQ_WRITE_REG_BIT(SC, AQ_INTR_IRQ_MAP_RX_REG(0), AQ_INTR_IRQ_MAP_RX_EN(0), 1);

	AQ_WRITE_REG_BIT(SC, RX_DMA_DCAD_REG(0), RX_DMA_DCAD_CPUID, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DCAD_REG(0), RX_DMA_DCAD_DESC_EN, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DCAD_REG(0), RX_DMA_DCAD_HEADER_EN, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DCAD_REG(0), RX_DMA_DCAD_PAYLOAD_EN, 0);

}

/* aq_invalidate_rx_desc_cache */
void AnathemaAQ::invalidateRxDescCache() {
	uint32_t cache = AQ_READ_REG(SC, RX_DMA_DESC_CACHE_INIT_REG);
	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_CACHE_INIT_REG, RX_DMA_DESC_CACHE_INIT,
	    (cache & RX_DMA_DESC_CACHE_INIT) ^ RX_DMA_DESC_CACHE_INIT);
}

/* aq_enable_intr: everything is on one vector here, so link and queue enable the same bit */
void AnathemaAQ::enableIntr(bool link, bool txrx) {
	uint32_t imask = (link || txrx) ? (1u << kIrqVector) : 0;

	AQ_WRITE_REG(SC, AQ_INTR_MASK_CLR_REG, ~imask);
	AQ_WRITE_REG(SC, AQ_INTR_MASK_REG, imask);
	AQ_WRITE_REG(SC, AQ_INTR_STATUS_CLR_REG, 0xffffffff);
}

/* aq_iff */
bool AnathemaAQ::iff() {
	bool ok = true;
	if (aq2) {
		uint32_t action = promisc ? AQ2_ART_ACTION_DISABLE : AQ2_ART_ACTION_DROP;

		ok = aq2FilterArtSet(AQ2_RPF_INDEX_L2_PROMISC_OFF, 0, AQ2_RPF_TAG_UC_MASK | AQ2_RPF_TAG_ALLMC_MASK, action) == 0;
	}
	if (promisc) {
		AQ_WRITE_REG_BIT(SC, RPF_L2BC_REG, RPF_L2BC_PROMISC, 1);
	} else if (allMulti) {
		AQ_WRITE_REG_BIT(SC, RPF_L2BC_REG, RPF_L2BC_PROMISC, 0);
		AQ_WRITE_REG_BIT(SC, RPF_MCAST_FILTER_MASK_REG, RPF_MCAST_FILTER_MASK_ALLMULTI, 1);
		AQ_WRITE_REG_BIT(SC, RPF_MCAST_FILTER_REG(0), RPF_MCAST_FILTER_EN, 1);
	} else {
		int idx = AQ_HW_MAC_OWN + 1;

		AQ_WRITE_REG_BIT(SC, RPF_L2BC_REG, RPF_L2BC_PROMISC, 0);
		for (uint32_t i = 0; i < mcCount; i++)
			setMacAddr(idx++, mcList[i].bytes);
		for (; idx < AQ_HW_MAC_NUM; idx++)
			setMacAddr(idx, NULL);
		AQ_WRITE_REG_BIT(SC, RPF_MCAST_FILTER_MASK_REG, RPF_MCAST_FILTER_MASK_ALLMULTI, 0);
		AQ_WRITE_REG_BIT(SC, RPF_MCAST_FILTER_REG(0), RPF_MCAST_FILTER_EN, 0);
	}
	return ok;
}

/* aq_update_link_status */
void AnathemaAQ::updateLinkStatus() {
	uint32_t fc;
	uint32_t speed = getLinkSpeed(&fc);
	if (speed == 0xffffffff) return;
	bool up = speed != 0;

	if (up == linkActive && speed == linkSpeed)
		return;
	linkActive = up;
	linkSpeed = speed;
	if (up) {
		const IONetworkMedium *m = speed == 10000 ? medium10000 : speed == 5000 ? medium5000 :
		    speed == 2500 ? medium2500 : speed == 1000 ? medium1000 : speed == 100 ? medium100 : medium10;
		setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
		LOG("link up, %u Mbit/s full duplex%s", speed, fc ? ", flow control" : "");
		if (queue)
			queue->service(IOBasicOutputQueue::kServiceAsync);
	} else {
		setLinkStatus(kIONetworkLinkValid);
		LOG("link down");
	}
}

void AnathemaAQ::linkDown() {
	if (linkActive) LOG("link down");
	linkActive = false;
	linkSpeed = 0;
	setLinkStatus(kIONetworkLinkValid);
}

/* Does a write reach the chip? One that stands still answers reads with what it held before, often our own address already,
 * so something else first. */
bool AnathemaAQ::takesWrites() {
	uint32_t want = AQ_READ_REG(SC, RPF_L2UC_LSW_REG(AQ_HW_MAC_OWN)) ^ 0xffffffff;
	AQ_WRITE_REG(SC, RPF_L2UC_LSW_REG(AQ_HW_MAC_OWN), want);
	bool takes = AQ_READ_REG(SC, RPF_L2UC_LSW_REG(AQ_HW_MAC_OWN)) == want;
	AQ_WRITE_REG(SC, RPF_L2UC_LSW_REG(AQ_HW_MAC_OWN), ~want);
	return takes && AQ_READ_REG(SC, RPF_L2UC_LSW_REG(AQ_HW_MAC_OWN)) == ~want;
}

/* the chip holds our ring addresses: false after it lost its power */
bool AnathemaAQ::hasRings() const {
	return AQ_READ_REG(SC, TX_DMA_DESC_BASE_ADDRLSW_REG(0)) == (uint32_t)txRing.pa &&
	    AQ_READ_REG(SC, TX_DMA_DESC_BASE_ADDRMSW_REG(0)) == (uint32_t)(txRing.pa >> 32) &&
	    AQ_READ_REG(SC, RX_DMA_DESC_BASE_ADDRLSW_REG(0)) == (uint32_t)rxRing.pa &&
	    AQ_READ_REG(SC, RX_DMA_DESC_BASE_ADDRMSW_REG(0)) == (uint32_t)(rxRing.pa >> 32);
}

/* aq_up, for the one queue pair; false: the chip does not take it */
bool AnathemaAQ::up() {
	invalidateRxDescCache();
	txRingReset(true);
	rxRingReset(true);
	setMacAddr(AQ_HW_MAC_OWN, enaddr);
	if (!takesWrites() || !hasRings()) return false;
	anaPCIMaster(pci, true);   /* the chip was reset, or stopped by down(), and holds the addresses of both our rings */
	AQ_WRITE_REG_BIT(SC, RX_DMA_DESC_REG(0), RX_DMA_DESC_EN, 1);
	AQ_WRITE_REG_BIT(SC, TPO_HWCSUM_REG, TPO_HWCSUM_IP4CSUM_EN, 1);
	AQ_WRITE_REG_BIT(SC, TPO_HWCSUM_REG, TPO_HWCSUM_L4CSUM_EN, 1);
	AQ_WRITE_REG_BIT(SC, RPO_HWCSUM_REG, RPO_HWCSUM_IP4CSUM_EN, 1);
	AQ_WRITE_REG_BIT(SC, RPO_HWCSUM_REG, RPO_HWCSUM_L4CSUM_EN, 1);
	if (!iff() || !anaInTime(&card)) return false;
	running = true;
	idleIntrs = 0;
	rxWatch = rxDry = AnaRxWatch();
	enableIntr(true, true);
	AQ_WRITE_REG_BIT(SC, TPB_TX_BUF_REG, TPB_TX_BUF_EN, 1);
	AQ_WRITE_REG_BIT(SC, RPB_RPF_RX_REG, RPB_RPF_RX_BUF_EN, 1);
	updateLinkStatus();
	return true;
}

/* aq_down */
void AnathemaAQ::down() {
	running = false;
	enableIntr(false, false);
	AQ_WRITE_REG_BIT(SC, RPB_RPF_RX_REG, RPB_RPF_RX_BUF_EN, 0);
	txRingReset(false);
	rxRingReset(false);
	invalidateRxDescCache();
	IODelay(100);
	/* no reset here: it restarts the chip's firmware, which takes seconds and the link */
	anaPCIQuiet(pci);
}

/* the interface's half of start(): the chip from nothing where needed, firmware included, then the rings */
bool AnathemaAQ::tryUp() {
	if (running) return true;
	if (!anaBegin(&card, boot == kBootAsked ? 100 : 1500)) { boot = kBootNeeded; anaPCIQuiet(pci); return false; }
	if (boot == kBooted && !hasRings()) boot = kBootNeeded;
	if (boot != kBooted) {
		int error = product->aq2 ? aq2FwReboot() : fwReboot();
		if (error != 0) {
			if (error != EAGAIN) boot = kBootNeeded;
			return false;
		}
		boot = kBootNeeded;
		if (!anaBegin(&card, 2000) || hwReset() != 0 || hwInit(irqMode()) != 0) return false;
		configureChip();
		boot = kBooted;
	}
	if (up()) return true;
	down();
	boot = kBootNeeded;
	return false;
}

/* The running chip stands still or wrote nonsense: set it up again, at once the first time, with its firmware (deep) if that
 * did not help for a minute; then recover() tries again after pauses of a few seconds. */
void AnathemaAQ::fault(const char *why, bool deep) {
	if (!card.pause) LOG("%s: chip reset", why);
	if (deep || card.pause) boot = kBootNeeded;
	bool now = anaTrouble(&card);
	anaBegin(&card, 200);
	down();
	if (now) tryUp();
	if (!running) linkDown();
	else if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* once a second while the interface is up: is the card still there, and if it is off, does it come back? */
void AnathemaAQ::recover() {
	bool takes = true;

	if (running) {
		if (anaBegin(&card, 200)) {
			anaFine(&card);
			if (!card.pause) {
				if (lost) LOG("the card works again");
				lost = false;
			}
			if (!hasRings()) fault("the chip lost its settings", true);
			return;
		}
		boot = kBootNeeded;             /* it may have been without power */
		down();
		linkDown();
	} else {
		if (boot != kBootAsked) {
			if (!anaAgain(&card)) return;
			/* a few accesses instead of a whole start; now and then a start all the same */
			takes = takesWrites() || ++probes % 16 == 0;
		}
		if (takes && tryUp()) {
			if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
			return;
		}
		if (boot == kBootAsked) return;         /* the firmware is still starting */
	}
	if (takes) anaFailed(&card);
	else anaTrouble(&card);
	if (!lost) LOG("the card %s, trying again now and then", anaAnswers(&card) ? "cannot be set up" : "no longer answers");
	lost = true;
}

/* ---- data path */

/* aq_start, one frame at a time, copied into the slot's 2 KB buffer: called by the gated output queue, so it runs on
 * the work loop */
UInt32 AnathemaAQ::outputPacket(mbuf_t m, void *) {
	size_t len = mbuf_pkthdr_len(m);

	if (!running || !linkActive || len > kMaxFrame || len < 14) {
		freePacket(m);
		if (stats) stats->outputErrors++;
		return kIOReturnOutputDropped;
	}
	if (txFree() < 1) {
		txeof();
		if (txFree() < 1) return kIOReturnOutputStall;
	}

	uint32_t idx = txProd;
	uint8_t *frame = txBuf.va + idx * kBufSize;
	if (mbuf_copydata(m, 0, len, frame) != 0) {
		freePacket(m);
		if (stats) stats->outputErrors++;
		return kIOReturnOutputDropped;
	}
	UInt32 demand = 0;
	getChecksumDemand(m, kChecksumFamilyTCPIP, &demand);
	freePacket(m);

	uint32_t ctl1 = AQ_TXDESC_CTL1_TYPE_TXD | AQ_TXDESC_CTL1_CMD_FCS | AQ_TXDESC_CTL1_CMD_EOP |
	    ((uint32_t)len << AQ_TXDESC_CTL1_BLEN_SHIFT);
	if (demand & kChecksumIP)
		ctl1 |= AQ_TXDESC_CTL1_CMD_IP4CSUM;
	if (demand & (kChecksumTCP | kChecksumUDP))
		ctl1 |= AQ_TXDESC_CTL1_CMD_L4CSUM;
	/*
	 * Completions are read from the head pointer, so a write-back only matters for the interrupt it brings: ask for
	 * one on every kTxWbEvery-th frame and on every frame once the ring runs low (OpenBSD: every frame).
	 */
	if (++txSinceWb >= kTxWbEvery || txFree() < kTxWbLowFree) {
		ctl1 |= AQ_TXDESC_CTL1_CMD_WB;
		txSinceWb = 0;
	}

	struct aq_tx_desc *d = &tx[idx];
	d->buf_addr = txBuf.pa + (uint64_t)idx * kBufSize;
	d->ctl1 = ctl1;
	d->ctl2 = (uint32_t)len << AQ_TXDESC_CTL2_LEN_SHIFT;

	txProd = (idx + 1) % kNumTx;
	__sync_synchronize();
	AQ_WRITE_REG(SC, TX_DMA_DESC_TAIL_PTR_REG(0), txProd);
	if (stats) stats->outputPackets++;
	return kIOReturnOutputSuccess;
}

/* aq_txeof: the frames were copied out, so only the ring space is given back */
uint32_t AnathemaAQ::txeof() {
	uint32_t head = AQ_READ_REG(SC, TX_DMA_DESC_HEAD_PTR_REG(0)) & 0x1fff;
	uint32_t done = (head + kNumTx - txCons) % kNumTx;
	if (head >= kNumTx || done > (txProd + kNumTx - txCons) % kNumTx)
		return 0;       /* no place between what it sent and what we gave it: not an answer */
	txCons = head;
	return done;
}

/* aq_rxeof, with the frame copied out of its slot's buffer into a new mbuf */
uint32_t AnathemaAQ::rxeof() {
	uint32_t done = 0, queued = 0, bytes = 0, errs = 0;

	while (done < kNumRx - 1) {
		union aq_rx_desc *d = &rx[rxNext];
		uint16_t status = d->wb.status;
		if (!(status & AQ_RXDESC_STATUS_DD))
			break;
		__sync_synchronize();
		uint32_t type = d->wb.type;
		uint32_t len = d->wb.pkt_len;
		bool eop = (status & AQ_RXDESC_STATUS_EOP) != 0;
		const uint8_t *data = rxBuf.va + rxNext * kBufSize;

		if (rxDropping || !eop) {   /* a frame over several buffers is longer than we take */
			rxDropping = !eop;
			if (eop)
				errs++;
		} else if ((status & AQ_RXDESC_STATUS_MACERR) || (type & AQ_RXDESC_TYPE_DMA_ERR) ||
		    len < 14 || len > kBufSize) {
			errs++;
		} else {
			mbuf_t m = allocatePacket(len);
			if (m && mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) == 0) {
				UInt32 checked = 0, good = 0;
				if (type & AQ_RXDESC_TYPE_V4_SUM) {
					checked |= kChecksumIP;
					if (!(status & AQ_RXDESC_STATUS_V4_SUM_NG))
						good |= kChecksumIP;
				}
				/* the descriptor does not say TCP or UDP apart from the packet type; both are
				 * reported, as OpenBSD does */
				if (type & AQ_RXDESC_TYPE_L4_SUM) {
					checked |= kChecksumTCP | kChecksumUDP;
					if (status & AQ_RXDESC_STATUS_L4_SUM_OK)
						good |= kChecksumTCP | kChecksumUDP;
				}
				if (checked)
					setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
				netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
				queued++;
				bytes += len;
			} else {
				if (m) freePacket(m);
				errs++;
			}
		}
		/* the write-back overwrote the buffer address: give the descriptor back in read format */
		d->read.buf_addr = rxBuf.pa + (uint64_t)rxNext * kBufSize;
		d->read.hdr_addr = 0;
		rxNext = (rxNext + 1) % kNumRx;
		done++;
	}
	if (done) {
		__sync_synchronize();
		AQ_WRITE_REG(SC, RX_DMA_DESC_TAIL_PTR_REG(0), (rxNext + kNumRx - 1) % kNumRx);
	}
	if (queued)
		netif->flushInputQueue();
	if (stats) {
		stats->inputPackets += queued;
		stats->inputErrors += errs;
	}
	/* IONetworkingFamily on 27 leaves the BSD input counters at 0: count received frames there ourselves */
	if (queued || errs)
		ifnet_stat_increment_in(netif->getIfnet(), queued, bytes, errs);
	return done;
}

/* A message that announces nothing is turned away here, else a storm of them keeps the work loop busy. What the queues hold
 * is asked of our own memory: OpenBSD reads the status register only where all causes share one vector, as here. */
bool AnathemaAQ::interruptFilter(IOFilterInterruptEventSource *) {
	uint32_t status = AQ_READ_REG(SC, AQ_INTR_STATUS_REG);
	if (status == 0xffffffff) return false;
	if (intrMode != kIntrLegacy) {
		if (!running) return false;
		if (status || txProd != txCons || (((volatile union aq_rx_desc *)rx)[rxNext].wb.status & AQ_RXDESC_STATUS_DD)) return true;
		AQ_WRITE_REG(SC, AQ_INTR_MASK_REG, 1u << kIrqVector);   /* auto-mask took it out */
		return false;
	}
	if (status == 0)
		return false;  /* a shared line, not ours */
	AQ_WRITE_REG(SC, AQ_INTR_MASK_CLR_REG, 0xffffffff);
	return true;
}

/* aq_intr: queue and link on the one vector */
void AnathemaAQ::interrupt(IOInterruptEventSource *src, int) {
	if (!running || !anaBegin(&card, 200)) return;  /* gone: the next tick sees it too */
	uint32_t status = AQ_READ_REG(SC, AQ_INTR_STATUS_REG);
	AQ_WRITE_REG(SC, AQ_INTR_STATUS_CLR_REG, status | (1u << kIrqVector));
	uint32_t served = txeof();
	served += rxeof();
	if (served) {
		idleIntrs = 0;
	} else {
		updateLinkStatus();
		/* a cause that never goes away calls us again at once, for ever */
		if (src && ++idleIntrs >= kIdleIntrs) {
			idleIntrs = 0;
			fault("interrupts without end", false);
			return;
		}
	}
	if (queue && txFree() > 0)
		queue->service(IOBasicOutputQueue::kServiceAsync);
	/* auto-mask took the vector out: give it back (OpenBSD relies on the status clear above alone) */
	AQ_WRITE_REG(SC, AQ_INTR_MASK_REG, 1u << kIrqVector);
}

void AnathemaAQ::tick(IOTimerEventSource *src) {
	if (!enabled) return;
	second();
	src->setTimeoutMS(1000);
}

/* once a second: is the card there, link changes, and anything a lost interrupt left behind */
void AnathemaAQ::second() {
	if (anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, running)) {
		LOG("the card lost its power, its settings are back");
		boot = kBootNeeded;
	}
	recover();
	if (!running) return;
	idleIntrs = 0;
	updateLinkStatus();
	interrupt(NULL, 0);
	if (!running) return;
	/* pause frames are not negotiated (AQ_FC_NONE), so only a missing link may hold frames back */
	if (txWatch.stalled(txProd != txCons, txCons, !linkActive)) {
		if (stats) stats->outputErrors++;
		fault("nothing sent for seconds", true);
		return;
	}
	if (int look = anaRxLook(&rxWatch, rxNext, kNumRx,
	    [this](uint32_t i) { return !(((volatile union aq_rx_desc *)rx)[i].wb.status & AQ_RXDESC_STATUS_DD); })) {
		if (look == kRxRestart) { fault("receiving stands still", false); return; }
	}
	/* All reports lost: our ring looks idle for ever, but the chip has taken every buffer it was given and waits for more. */
	bool taken = (AQ_READ_REG(SC, RX_DMA_DESC_HEAD_PTR_REG(0)) & 0x1fff) == (rxNext + kNumRx - 1) % kNumRx;
	if (anaRxLook(&rxDry, rxNext, 1, [&](uint32_t) {
	    return !taken || (((volatile union aq_rx_desc *)rx)[rxNext].wb.status & AQ_RXDESC_STATUS_DD) != 0; }))
		fault("receive reports got lost", false);
}

/* ---- IOKit glue */

bool AnathemaAQ::createWorkLoop() {
	if (!workLoop) workLoop = IOWorkLoop::workLoop();
	return workLoop != NULL;
}

IOWorkLoop *AnathemaAQ::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaAQ::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/* MSI-X with one vector, else MSI, else the legacy line (OpenBSD tries them in the same order) */
void AnathemaAQ::chooseInterrupt() {
	intrMode = kIntrLegacy;
	intrIndex = 0;
	UInt32 want = 0;
	if (pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 1, 1) == kIOReturnSuccess)
		want = kIOInterruptTypePCIMessagedX;
	else if (pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess)
		want = kIOInterruptTypePCIMessaged;
	int type = 0;
	for (int index = 0; want && pci->getInterruptType(index, &type) == kIOReturnSuccess; index++) {
		if (type & (kIOInterruptTypePCIMessagedX | kIOInterruptTypePCIMessaged)) {
			intrIndex = index;
			intrMode = (type & kIOInterruptTypePCIMessagedX) ? kIntrMSIX : kIntrMSI;
			break;
		}
	}
}

/* After the chip's first reset: macOS lets the card transfer from here on, whatever we set before (shared/pci_quiet.h) */
bool AnathemaAQ::registerInterrupt(IOService *provider) {
	irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
	    OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaAQ::interrupt),
	    OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaAQ::interruptFilter),
	    provider, intrIndex);
	if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess)
		return false;
	irq->enable();
	anaPCIQuiet(pci);
	return true;
}

/* aq_attach */
bool AnathemaAQ::start(IOService *provider) {
	if (anxOff("aq")) return false;
	pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci) return false;
	pci->retain();   /* released in free() */
	uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
	product = NULL;
	for (const AqProduct &p : kProducts)
		if (p.id == dev) { product = &p; break; }
	if (!product) return false;
	if (!super::start(provider)) return false;   /* creates the work loop and output queue */
	if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

	if (pci->hasPCIPowerManagement(kPCIPMCD3Support)) pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
	anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
	anaKeepBack(pci);
	pci->setMemoryEnable(true);
	map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	if (!map) { LOG("cannot map BAR0"); goto fail; }
	regs = (volatile uint8_t *)map->getVirtualAddress();
	card.alive = (volatile uint32_t *)(regs + AQ_HW_REVISION_REG);
	if (!anaBegin(&card, kStartMs)) { LOG("the card does not answer"); goto fail; }

	if (!allocDma(txRing, kNumTx * sizeof(struct aq_tx_desc)) ||
	    !allocDma(rxRing, kNumRx * sizeof(union aq_rx_desc)) ||
	    !allocDma(txBuf, kNumTx * kBufSize) || !allocDma(rxBuf, kNumRx * kBufSize)) {
		LOG("cannot allocate DMA memory");
		goto fail;
	}
	tx = (struct aq_tx_desc *)txRing.va;
	rx = (union aq_rx_desc *)rxRing.va;

	chooseInterrupt();
	if ((product->aq2 ? aq2FwReboot() : fwReboot()) != 0) goto fail;
	if (hwReset() != 0) goto fail;
	if (getMacAddr() != 0) goto fail;
	if ((enaddr[0] & 1) || !(enaddr[0] | enaddr[1] | enaddr[2] | enaddr[3] | enaddr[4] | enaddr[5])) {
		LOG("no valid station address (%02x:%02x:%02x:%02x:%02x:%02x)", enaddr[0], enaddr[1], enaddr[2], enaddr[3], enaddr[4], enaddr[5]);
		goto fail;
	}
	if (hwInit(irqMode()) != 0) goto fail;
	if (!takesWrites()) { LOG("the card cannot be set up"); goto fail; }
	if (!registerInterrupt(provider)) { LOG("cannot register the interrupt"); goto fail; }

	timer = IOTimerEventSource::timerEventSource(this,
	    OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaAQ::tick));
	if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

	{
		media = OSDictionary::withCapacity(7);
		if (!media) goto fail;
		struct { const IONetworkMedium **slot; IOMediumType type; uint64_t speed; uint32_t rate; } list[] = {
			{&mediumAuto, kIOMediumEthernetAuto, 0, AQ_LINK_ALL},
			{&medium10, kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000, AQ_LINK_10M},
			{&medium100, kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000, AQ_LINK_100M},
			{&medium1000, kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000, AQ_LINK_1G},
			{&medium2500, kIOMediumEthernet2500BaseT | kIOMediumOptionFullDuplex, 2500000000ULL, AQ_LINK_2G5},
			{&medium5000, kIOMediumEthernet5000BaseT | kIOMediumOptionFullDuplex, 5000000000ULL, AQ_LINK_5G},
			{&medium10000, kIOMediumEthernet10GBaseT | kIOMediumOptionFullDuplex, 10000000000ULL, AQ_LINK_10G},
		};
		for (auto &e : list) {
			IONetworkMedium *m = IONetworkMedium::medium(e.type, e.speed);
			if (!m) goto fail;
			if (e.slot == &mediumAuto || (product->rates & e.rate)) {
				IONetworkMedium::addMedium(media, m);
				*e.slot = m;   /* a rate this chip isn't made for stays NULL, also when it reports one */
			}
			m->release();   /* the dictionary holds the ones offered */
		}
		if (!publishMediumDictionary(media)) { LOG("cannot publish the media"); goto fail; }
		setSelectedMedium(mediumAuto);
		setCurrentMedium(mediumAuto);
	}

	configureChip();
	boot = kBooted;
	txRingReset(true);          /* hasRings() asks for these addresses; both rings stay off */
	rxRingReset(true);
	AQ_WRITE_REG_BIT(SC, TX_DMA_DESC_REG(0), TX_DMA_DESC_EN, 0);

	queue = getOutputQueue();
	if (!queue) { LOG("cannot create the output queue"); goto fail; }
	if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
	setLinkStatus(kIONetworkLinkValid);
	netif->registerService();
	registerService();
	LOG("%s (1d6a:%04x rev %u), %s, F/W %u.%u.%u, MAC %02x:%02x:%02x:%02x:%02x:%02x, %s", product->name, dev,
	    pci->configRead8(kIOPCIConfigRevisionID),
	    aq2 ? ((features & FEATURES_AQ2_IFACE_B0) ? "Atlantic2 B0" : (features & FEATURES_AQ2_IFACE_A0) ?
	    "Atlantic2 A0" : "Atlantic2") :
	    (features & FEATURES_AQ1_REV_B1) ? "Atlantic B1" : (features & FEATURES_AQ1_REV_B0) ? "Atlantic B0" :
	    "Atlantic A0",
	    fwVersion >> 24, (fwVersion >> 16) & 0xff, fwVersion & 0xffff,
	    enaddr[0], enaddr[1], enaddr[2], enaddr[3], enaddr[4], enaddr[5],
	    intrMode == kIntrMSIX ? "MSI-X" : intrMode == kIntrMSI ? "MSI" : "legacy interrupt");
	return true;

fail:
	stop(provider);
	return false;
}

void AnathemaAQ::stop(IOService *provider) {
	if (netif) {
		detachInterface(netif, true);
		netif->release();
		netif = NULL;
	}
	enabled = false;
	if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
	if (regs) {
		anaBegin(&card, 200);
		if (running) down();
		enableIntr(false, false);
	}
	if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
	anaPCIQuiet(pci);
	anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaAQ");
	if (pci) pci->close(this);
	regs = NULL;
	super::stop(provider);
}

void AnathemaAQ::free() {
	freeDma(txRing);
	freeDma(rxRing);
	freeDma(txBuf);
	freeDma(rxBuf);
	OSSafeReleaseNULL(media);
	OSSafeReleaseNULL(map);
	OSSafeReleaseNULL(workLoop);
	OSSafeReleaseNULL(pci);
	super::free();
}

bool AnathemaAQ::configureInterface(IONetworkInterface *interface) {
	if (!super::configureInterface(interface)) return false;
	IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
	if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
	return true;
}

/* the rest of aq_attach that is chip state: interrupt moderation, link negotiation */
void AnathemaAQ::configureChip() {
	/* interrupt moderation, as OpenBSD's attach: up to 20k interrupts a second, in 2 us units */
	if (aq2) {
		AQ_WRITE_REG_BIT(SC, AQ2_TX_INTR_MODERATION_CTL_REG(0), AQ2_TX_INTR_MODERATION_CTL_MIN, 20);
		AQ_WRITE_REG_BIT(SC, AQ2_TX_INTR_MODERATION_CTL_REG(0), AQ2_TX_INTR_MODERATION_CTL_MAX, 200);
		AQ_WRITE_REG_BIT(SC, AQ2_TX_INTR_MODERATION_CTL_REG(0), AQ2_TX_INTR_MODERATION_CTL_EN, 1);
	} else {
		AQ_WRITE_REG_BIT(SC, TX_INTR_MODERATION_CTL_REG(0), TX_INTR_MODERATION_CTL_MIN, 20);
		AQ_WRITE_REG_BIT(SC, TX_INTR_MODERATION_CTL_REG(0), TX_INTR_MODERATION_CTL_MAX, 200);
		AQ_WRITE_REG_BIT(SC, TX_INTR_MODERATION_CTL_REG(0), TX_INTR_MODERATION_CTL_EN, 1);
	}
	AQ_WRITE_REG_BIT(SC, RX_INTR_MODERATION_CTL_REG(0), RX_INTR_MODERATION_CTL_MIN, 6);
	AQ_WRITE_REG_BIT(SC, RX_INTR_MODERATION_CTL_REG(0), RX_INTR_MODERATION_CTL_MAX, 60);
	AQ_WRITE_REG_BIT(SC, RX_INTR_MODERATION_CTL_REG(0), RX_INTR_MODERATION_CTL_EN, 1);
	AQ_WRITE_REG_BIT(SC, TX_DMA_INT_DESC_WRWB_EN_REG, TX_DMA_INT_DESC_WRWB_EN, 0);
	AQ_WRITE_REG_BIT(SC, TX_DMA_INT_DESC_WRWB_EN_REG, TX_DMA_INT_DESC_MODERATE_EN, 1);
	AQ_WRITE_REG_BIT(SC, RX_DMA_INT_DESC_WRWB_EN_REG, RX_DMA_INT_DESC_WRWB_EN, 0);
	AQ_WRITE_REG_BIT(SC, RX_DMA_INT_DESC_WRWB_EN_REG, RX_DMA_INT_DESC_MODERATE_EN, 1);

	/* the link is negotiated from attach on, as OpenBSD does (aq_set_linkmode(AQ_LINK_AUTO): 100M to 10G, so 10M
	 * only when asked for) */
	if (!linkRequest) linkRequest = product->rates & AQ_LINK_ALL;
	setLinkMode(linkRequest, AQ_FC_NONE);
	enableIntr(true, false);
}

IOReturn AnathemaAQ::enable(IONetworkInterface *) {
	if (enabled) return kIOReturnSuccess;
	enabled = true;
	lost = false;
	card.pause = card.next = 0;
	if (!tryUp() && boot != kBootAsked) {   /* the interface is up all the same, and recover() keeps trying */
		anaFailed(&card);
		LOG("the card %s, trying again now and then", anaAnswers(&card) ? "cannot be set up" : "no longer answers");
		lost = true;
	}
	queue->setCapacity(1024);
	queue->start();
	timer->setTimeoutMS(1000);
	return kIOReturnSuccess;
}

IOReturn AnathemaAQ::disable(IONetworkInterface *) {
	if (!enabled) return kIOReturnSuccess;
	enabled = false;
	queue->stop();
	queue->flush();
	queue->setCapacity(0);
	timer->cancelTimeout();
	anaBegin(&card, 200);
	if (running) down();
	linkDown();
	return kIOReturnSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again.
 * The chip's firmware and everything attach set up is gone as well: that part of attach runs again in enable(). No register
 * is touched here: stop() may run beside it when the card is pulled out.
 */
IOReturn AnathemaAQ::registerWithPolicyMaker(IOService *policyMaker) {
	static IOPMPowerState states[2] = {
		{kIOPMPowerStateVersion1, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
	};
	return policyMaker->registerPowerDriver(this, states, 2);
}

IOReturn AnathemaAQ::setPowerState(unsigned long state, IOService *) {
	if (state && asleep) {
		pci->setMemoryEnable(true);
		boot = kBootNeeded;
		LOG("awake");
	} else if (!state && !asleep) {
		LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
	}
	asleep = state == 0;
	anaPCIBackForget(&back);     /* macOS keeps its own copy over the sleep, in the same place */
	return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaAQ::getFeatures() const {
	return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaAQ::getHardwareAddress(IOEthernetAddress *addr) {
	memcpy(addr->bytes, enaddr, ETHER_ADDR_LEN);
	return kIOReturnSuccess;
}

IOReturn AnathemaAQ::setHardwareAddress(const IOEthernetAddress *addr) {
	memcpy(enaddr, addr->bytes, ETHER_ADDR_LEN);
	if (running) setMacAddr(AQ_HW_MAC_OWN, enaddr);
	return kIOReturnSuccess;
}

IOReturn AnathemaAQ::setPromiscuousMode(bool active) {
	promisc = active;
	if (running && anaBegin(&card, 300)) iff();
	return kIOReturnSuccess;
}

IOReturn AnathemaAQ::setMulticastMode(bool active) {
	if (!active) { mcCount = 0; allMulti = false; if (running && anaBegin(&card, 300)) iff(); }
	return kIOReturnSuccess;
}

IOReturn AnathemaAQ::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
	/* filter 0 is our own address */
	allMulti = count >= AQ_HW_MAC_NUM;
	mcCount = allMulti ? 0 : count;
	for (UInt32 i = 0; i < mcCount; i++) mcList[i] = addrs[i];
	if (running && anaBegin(&card, 300)) iff();
	return kIOReturnSuccess;
}

IOReturn AnathemaAQ::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
	if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
	*mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
	return kIOReturnSuccess;
}

/* aq_ifmedia_change */
IOReturn AnathemaAQ::selectMedium(const IONetworkMedium *medium) {
	if (!medium) medium = mediumAuto;
	linkRequest = medium == medium10000 ? AQ_LINK_10G : medium == medium5000 ? AQ_LINK_5G :
	    medium == medium2500 ? AQ_LINK_2G5 : medium == medium1000 ? AQ_LINK_1G :
	    medium == medium100 ? AQ_LINK_100M : medium == medium10 ? AQ_LINK_10M : product->rates & AQ_LINK_ALL;
	if (running && anaBegin(&card, 1000)) setLinkMode(linkRequest, AQ_FC_NONE);
	setSelectedMedium(medium);
	return kIOReturnSuccess;
}

const OSString *AnathemaAQ::newVendorString() const { return OSString::withCString("Aquantia"); }
const OSString *AnathemaAQ::newModelString() const {
	return OSString::withCString(product ? product->name : "Ethernet");
}
