/* AnathemaIGC: a macOS driver for Intel's I225/I226 2.5 gigabit Ethernet controllers (igc), ported from OpenBSD's
 * igc(4). The hardware code (igc/) is OpenBSD's shared code, compiled as it is; this file is the IOKit side, written
 * after OpenBSD's if_igc.c (revision 1.33), whose attach, reset, init, ring setup, interrupt, link and filter routines
 * it follows. Functions carried over keep their OpenBSD names in the comments above them.
 *
 * $OpenBSD: if_igc.c,v 1.33 2026/12/07 20:13:43 jan Exp $
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2016 Nicole Graziano <nicole@nextbsd.org>
 * All rights reserved.
 * Copyright (c) 2021 Rubicon Communications, LLC (Netgate)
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Differences from OpenBSD, to keep the first version simple:
 * - one transmit and one receive queue, and one MSI-X vector for the queue pair and link events (OpenBSD: a vector
 *   per queue plus one for the link); MSI or a legacy line when MSI-X cannot be had
 * - frames are copied through preallocated, physically contiguous 2 KB buffers instead of mapping mbufs for DMA,
 *   so no frame is longer than 2 KB (no jumbo frames)
 * - no RSS, TSO, VLAN tag offload, EEE (left off, as OpenBSD's attach does), PTP or DMA coalescing
 * - IPv4 header, TCP and UDP checksum offload in both directions */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/anx_off.h"
#include "../shared/pci_quiet.h"
#include "../shared/tx_watch.h"
#include "../shared/net_card.h"
#include "../shared/irq_storm.h"
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include "../shared/pci_d3.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>

extern "C" {
#include "if_igc.h"
}

#define LOG(fmt, ...) IOLog("AnathemaIGC: " fmt "\n", ##__VA_ARGS__)
#define LOGNEW(fmt, ...) do { if (!card.pause) LOG(fmt, ##__VA_ARGS__); } while (0)   /* not again at every try */

enum { kNumTx = 256, kNumRx = 512, kBufSize = 2048, kMaxFrame = 1522, kTxDescPerPacket = 2,
       kTxRsEvery = 32, kTxRsLowFree = 64, kTxKickEvery = 32 };

struct DevId { uint16_t id; const char *name; };
static const DevId kDevices[] = {
    {0x15f2, "I225-LM"}, {0x15f3, "I225-V"}, {0x15f8, "I225-I"}, {0x15f7, "I220-V"}, {0x3100, "I225-K"},
    {0x3101, "I225-K2"}, {0x5502, "I225-LMvP"}, {0x0d9f, "I225-IT"}, {0x15fd, "I225 (blank NVM)"},
    {0x125b, "I226-LM"}, {0x125c, "I226-V"}, {0x125d, "I226-IT"}, {0x3102, "I226-K"}, {0x5503, "I226-LMvP"},
    {0x125e, "I221-V"}, {0x125f, "I226 (blank NVM)"},
};

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

enum IntrMode { kIntrMSIX, kIntrMSI, kIntrLegacy };

class AnathemaIGC : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaIGC)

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
    IOReturn sleepGated(void *stopping, void *, void *, void *);
    void systemWillShutdown(IOOptionBits specifier) override {
        anaNetShutdown(this, workLoop, specifier);
        IOEthernetController::systemWillShutdown(specifier);
    }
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

private:
    IOPCIDevice *pci;
    IOMemoryMap *map;
    struct igc_hw hw;
    const char *model;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOInterruptEventSource *kick;
    bool kickPending;
    AnaTxWatch txWatch;
    uint32_t txUnkicked;   /* frames on the ring since the last doorbell */
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000, *medium2500;

    DmaBlock txRing, rxRing, txBuf, rxBuf;
    union igc_adv_tx_desc *tx;
    union igc_adv_rx_desc *rx;
    int16_t txEop[kNumTx];   /* per first descriptor of a frame: its last descriptor, else -1 */
    bool txRs[kNumTx];       /* per first descriptor of a frame: its last descriptor asks for status (RS) */
    uint32_t txProd, txCons, txSinceRs, rxNext;
    bool rxDropping;

    uint8_t mta[ETHER_ADDR_LEN * MAX_NUM_MULTICAST_ADDRESSES];
    uint32_t mcCount;
    bool up;                 /* the interface is up; enabled: and the chip runs */
    bool sleepsD3, attached; /* attached: start() is through and stop() has not begun */
    bool inD3() const { return asleep && sleepsD3; }   /* no register answers */
    bool enabled, promisc, allMulti, asleep;
    AnaCard card;            /* is it there, how long may a call wait for it */
    struct AnaHole hole;
    struct AnaStorm storm;
    bool irqOff;             /* interrupts without end: ours is off, see rest() */
    uint16_t msiControl;
    uint32_t polls;          /* looks at the rings meanwhile */
    AnaPCIBack back;         /* its configuration space, for when it comes back without */
    IntrMode intrMode;
    int intrIndex;
    volatile uint32_t pendingIcr;

    bool linkActive;
    uint16_t linkSpeed, linkDuplex;

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    bool setupInterrupt(IOService *provider);

    void reset();
    void initTransmitUnit();
    void initReceiveUnit();
    void configureQueues();
    void enableIntr();
    void disableIntr();
    void iff();
    void updateLinkStatus();
    bool hwInit();
    void bringUp();
    bool holdsRings();
    uint32_t rxCtrl;           /* RCTL as set up, without the promiscuous bits */
    void hwStop();
    void irqOn(bool on);
    void rest(const char *why);

    uint32_t txFree() const { return (txCons + kNumTx - txProd - 1) % kNumTx; }
    bool txContext(const uint8_t *frame, size_t len, UInt32 demand, uint32_t *cmd, uint32_t *olinfo, uint32_t slot);
    void txeof();
    void kickTx(IOInterruptEventSource *src, int count);
    void rxeof();
    bool passedBy();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaIGC, IOEthernetController)

/* ---- DMA memory */

bool AnathemaIGC::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB, 128-byte aligned rings (IGC_DBA_ALIGN) come with page alignment */
    b.md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous, bytes, 0x00000000FFFFF000ULL);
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

void AnathemaIGC::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* ---- hardware setup, after OpenBSD */

/* igc_reset: flow control watermarks, global reset, shared-code init, DMA coalescing off */
void AnathemaIGC::reset() {
    uint32_t pba = IGC_PBA_34K;
    uint16_t rx_buffer_size = (pba & 0xffff) << 10;

    /* igc_get_hw_control */
    IGC_WRITE_REG(&hw, IGC_CTRL_EXT, IGC_READ_SET(&hw, IGC_CTRL_EXT) | IGC_CTRL_EXT_DRV_LOAD);

    hw.fc.high_water = rx_buffer_size - roundup2(hw.mac.max_frame_size, 1024);
    hw.fc.low_water = hw.fc.high_water - 16;
    hw.fc.requested_mode = igc_fc_full;
    hw.fc.pause_time = IGC_FC_PAUSE_TIME;
    hw.fc.send_xon = true;

    igc_reset_hw(&hw);
    IGC_WRITE_REG(&hw, IGC_WUC, 0);
    if (igc_init_hw(&hw) < 0) {
        LOGNEW("hardware initialisation failed");
        return;
    }
    /* igc_init_dmac with sc->dmac == 0 */
    IGC_WRITE_REG(&hw, IGC_DMACR, ~IGC_DMACR_DMAC_EN);

    IGC_WRITE_REG(&hw, IGC_VET, ETHERTYPE_VLAN);
    igc_get_phy_info(&hw);
    igc_check_for_link(&hw);
}

/* igc_initialize_transmit_unit, for queue 0 */
void AnathemaIGC::initTransmitUnit() {
    IGC_WRITE_REG(&hw, IGC_TDLEN(0), kNumTx * sizeof(union igc_adv_tx_desc));
    IGC_WRITE_REG(&hw, IGC_TDBAH(0), (uint32_t)(txRing.pa >> 32));
    IGC_WRITE_REG(&hw, IGC_TDBAL(0), (uint32_t)txRing.pa);
    IGC_WRITE_REG(&hw, IGC_TDT(0), 0);
    IGC_WRITE_REG(&hw, IGC_TDH(0), 0);
    txWatch.start = IGC_READ_REG(&hw, IGC_TDH(0));   /* 0, unless the chip is broken: then that is no progress either */

    uint32_t txdctl = 0;
    txdctl |= 0x1f;          /* PTHRESH */
    txdctl |= 1 << 8;        /* HTHRESH */
    txdctl |= 1 << 16;       /* WTHRESH */
    txdctl |= 1 << 22;       /* Reserved bit 22 must always be 1 */
    txdctl |= IGC_TXDCTL_GRAN;
    txdctl |= 1 << 25;       /* LWTHRESH */
    IGC_WRITE_REG(&hw, IGC_TXDCTL(0), txdctl);

    uint32_t tctl = IGC_READ_SET(&hw, IGC_TCTL);
    tctl &= ~IGC_TCTL_CT;
    tctl |= (IGC_TCTL_PSP | IGC_TCTL_RTLC | IGC_TCTL_EN | (IGC_COLLISION_THRESHOLD << IGC_CT_SHIFT));
    IGC_WRITE_REG(&hw, IGC_TCTL, tctl);
}

/* igc_initialize_receive_unit, for queue 0 and 2 KB buffers */
void AnathemaIGC::initReceiveUnit() {
    uint32_t rctl = IGC_READ_SET(&hw, IGC_RCTL);
    IGC_WRITE_REG(&hw, IGC_RCTL, rctl & ~IGC_RCTL_EN);

    rctl &= ~(3 << IGC_RCTL_MO_SHIFT);
    rctl |= IGC_RCTL_EN | IGC_RCTL_BAM | IGC_RCTL_LBM_NO | IGC_RCTL_RDMTS_HALF |
            (hw.mac.mc_filter_type << IGC_RCTL_MO_SHIFT);
    rctl &= ~IGC_RCTL_SBP;
    if (hw.mac.max_frame_size != ETHER_MAX_LEN) rctl |= IGC_RCTL_LPE;
    rctl |= IGC_RCTL_SECRC;

    IGC_WRITE_REG(&hw, IGC_ITR, DEFAULT_ITR);

    /* one queue: keep the packet checksum (PCSD clear) rather than the RSS hash in the descriptors */
    uint32_t rxcsum = IGC_READ_SET(&hw, IGC_RXCSUM);
    rxcsum &= ~IGC_RXCSUM_PCSD;
    rxcsum |= IGC_RXCSUM_IPOFL | IGC_RXCSUM_TUOFL;
    IGC_WRITE_REG(&hw, IGC_RXCSUM, rxcsum);

    uint32_t srrctl = (kBufSize + ((1 << IGC_SRRCTL_BSIZEPKT_SHIFT) - 1)) >> IGC_SRRCTL_BSIZEPKT_SHIFT;
    rctl |= IGC_RCTL_SZ_2048;

    IGC_WRITE_REG(&hw, IGC_RXDCTL(0), 0);
    srrctl |= IGC_SRRCTL_DESCTYPE_ADV_ONEBUF;
    IGC_WRITE_REG(&hw, IGC_RDLEN(0), kNumRx * sizeof(union igc_adv_rx_desc));
    IGC_WRITE_REG(&hw, IGC_RDBAH(0), (uint32_t)(rxRing.pa >> 32));
    IGC_WRITE_REG(&hw, IGC_RDBAL(0), (uint32_t)rxRing.pa);
    IGC_WRITE_REG(&hw, IGC_SRRCTL(0), srrctl);
    IGC_WRITE_REG(&hw, IGC_RDH(0), 0);
    IGC_WRITE_REG(&hw, IGC_RDT(0), 0);

    uint32_t rxdctl = IGC_READ_SET(&hw, IGC_RXDCTL(0));
    rxdctl |= IGC_RXDCTL_QUEUE_ENABLE;
    rxdctl &= 0xFFF00000;
    rxdctl |= IGC_RX_PTHRESH;
    rxdctl |= IGC_RX_HTHRESH << 8;
    rxdctl |= IGC_RX_WTHRESH << 16;
    IGC_WRITE_REG(&hw, IGC_RXDCTL(0), rxdctl);

    rctl &= ~(IGC_RCTL_VFE | IGC_RCTL_UPE | IGC_RCTL_MPE);
    IGC_WRITE_REG(&hw, IGC_RCTL, rctl);
    rxCtrl = rctl;
}

/* igc_configure_queues and igc_set_queues, with queue 0's Rx, Tx and the link cause all on vector 0 */
void AnathemaIGC::configureQueues() {
    if (intrMode != kIntrMSIX) {
        IGC_WRITE_REG(&hw, IGC_GPIE, 0);
        return;
    }
    IGC_WRITE_REG(&hw, IGC_GPIE, IGC_GPIE_MSIX_MODE | IGC_GPIE_EIAME | IGC_GPIE_PBA | IGC_GPIE_NSICR);

    uint32_t newitr = ((4000000 / MAX_INTS_PER_SEC) & 0x7FFC) | IGC_EITR_CNT_IGNR;
    uint32_t ivar = IGC_READ_REG_ARRAY(&hw, IGC_IVAR0, 0);
    ivar &= 0xFFFF0000;
    ivar |= (0 | IGC_IVAR_VALID);          /* Rx queue 0 */
    ivar |= (0 | IGC_IVAR_VALID) << 8;     /* Tx queue 0 */
    IGC_WRITE_REG_ARRAY(&hw, IGC_IVAR0, 0, ivar);
    IGC_WRITE_REG(&hw, IGC_EITR(0), newitr);

    IGC_WRITE_REG(&hw, IGC_IVAR_MISC, (0 | IGC_IVAR_VALID) << 8);
}

/* igc_enable_intr */
void AnathemaIGC::enableIntr() {
    if (intrMode == kIntrMSIX) {
        IGC_WRITE_REG(&hw, IGC_EIAC, 1);
        IGC_WRITE_REG(&hw, IGC_EIAM, 1);
        IGC_WRITE_REG(&hw, IGC_EIMS, 1);
        IGC_WRITE_REG(&hw, IGC_IMS, IGC_IMS_LSC);
    } else {
        IGC_WRITE_REG(&hw, IGC_IMS, IMS_ENABLE_MASK);
    }
    IGC_WRITE_FLUSH(&hw);
}

/* igc_disable_intr */
void AnathemaIGC::disableIntr() {
    IGC_WRITE_REG(&hw, IGC_EIMC, 0xffffffff);
    IGC_WRITE_REG(&hw, IGC_EIAC, 0);
    IGC_WRITE_REG(&hw, IGC_IMC, 0xffffffff);
    IGC_WRITE_FLUSH(&hw);
}

/* igc_iff */
void AnathemaIGC::iff() {
    uint32_t rctl = rxCtrl;   /* what we wrote, not what the card says: one wrong answer would stay in it for good */
    if (promisc || allMulti) {
        rctl |= IGC_RCTL_MPE;
        if (promisc) rctl |= IGC_RCTL_UPE;
    } else {
        igc_update_mc_addr_list(&hw, mta, mcCount);
    }
    IGC_WRITE_REG(&hw, IGC_RCTL, rctl);
}

/* igc_update_link_status */
void AnathemaIGC::updateLinkStatus() {
    if (hw.mac.get_link_status) igc_check_for_link(&hw);

    uint32_t status = IGC_READ_SET(&hw, IGC_STATUS);
    bool link = status != 0xFFFFFFFF && (status & IGC_STATUS_LU);
    if (link == linkActive) return;
    if (link) {
        igc_get_speed_and_duplex(&hw, &linkSpeed, &linkDuplex);
        linkActive = true;
        bool full = linkDuplex == FULL_DUPLEX;
        const IONetworkMedium *m = linkSpeed == 2500 ? medium2500 : linkSpeed == 1000 ? medium1000 :
                                   linkSpeed == 100 ? (full ? medium100f : medium100h) : (full ? medium10f : medium10h);
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)linkSpeed * 1000000);
        LOG("link up, %u Mbit/s %s duplex", linkSpeed, full ? "full" : "half");
        if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
    } else {
        linkActive = false;
        linkSpeed = linkDuplex = 0;
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
    }
}

/* igc_init, for one queue pair whose buffers are preallocated */
bool AnathemaIGC::hwInit() {
    if (!anaBegin(&card, 4000)) { enabled = false; return false; }
    hwStop();
    IGC_WRITE_REG(&hw, IGC_TDLEN(0), 0);
    if (holdsRings()) return false;   /* it takes nothing from us: old values, and we would build on them */

    /* the address may have been changed (setHardwareAddress) */
    igc_rar_set(&hw, hw.mac.addr, 0);

    reset();
    updateLinkStatus();
    IGC_WRITE_REG(&hw, IGC_VET, ETHERTYPE_VLAN);

    /* igc_setup_transmit_ring */
    bzero(txRing.va, kNumTx * sizeof(union igc_adv_tx_desc));
    for (uint32_t i = 0; i < kNumTx; i++) { txEop[i] = -1; txRs[i] = false; }
    txProd = txCons = txSinceRs = txUnkicked = 0;
    initTransmitUnit();

    /* igc_setup_receive_ring and igc_rxfill: every descriptor gets its own fixed buffer */
    for (uint32_t i = 0; i < kNumRx; i++) {
        rx[i].read.pkt_addr = rxBuf.pa + (uint64_t)i * kBufSize;
        rx[i].read.hdr_addr = 0;
    }
    rxNext = 0;
    rxDropping = false;
    initReceiveUnit();

    iff();
    igc_clear_hw_cntrs_base_generic(&hw);
    configureQueues();
    if (!holdsRings() || !anaInTime(&card)) return false;   /* went away, or stopped listening, on the way here */

    anaPCIMaster(pci, true);   /* the chip was reset and holds our ring addresses */

    /* clears any pending interrupt, then raises a link event so the link is looked at once */
    IGC_READ_REG(&hw, IGC_ICR);
    IGC_WRITE_REG(&hw, IGC_ICS, IGC_ICS_LSC);

    IGC_WRITE_REG(&hw, IGC_CTRL_EXT, IGC_READ_SET(&hw, IGC_CTRL_EXT) | IGC_CTRL_EXT_DRV_LOAD);
    igc_set_eee_i225(&hw, true, true, true);   /* eee_disable is set: this turns EEE off */

    __sync_synchronize();
    IGC_WRITE_REG(&hw, IGC_RDT(0), kNumRx - 1);

    enabled = true;
    irqOn(true);
    enableIntr();
    return true;
}

/* hwInit, and if the chip does not take it (gone, no power, not awake yet): tick() tries again, less and less often */
void AnathemaIGC::bringUp() {
    if (hwInit()) return;
    enabled = false;
    if (linkActive) { linkActive = false; setLinkStatus(kIONetworkLinkValid); }   /* whatever the chip says */
    if (anaFailed(&card)) LOG("the card %s, trying again now and then", card.gone ? "does not answer" : "does not start");
}

/* false: gone (all ones), or it lost its power and with it everything we told it */
bool AnathemaIGC::holdsRings() { return IGC_READ_REG(&hw, IGC_TDLEN(0)) == kNumTx * sizeof(union igc_adv_tx_desc); }

/* igc_stop */
void AnathemaIGC::hwStop() {
    enabled = false;
    disableIntr();
    igc_reset_hw(&hw);
    anaPCIQuiet(pci);
    IGC_WRITE_REG(&hw, IGC_WUC, 0);
    updateLinkStatus();
}

/* our interrupt: the wired line at IOKit, messages at the card's PCI side */
void AnathemaIGC::irqOn(bool on) {
    if (!irq || on != irqOff) return;
    irqOff = !on;
    if (intrMode != kIntrLegacy) anaPCIMute(pci, !on, &msiControl);
    else if (on) irq->enable();
    else irq->disable();
    if (on) anaStormFrom(&storm);
}

/* Interrupts without end: do without them for a while, tick() looks at the rings. A card that isn't running stays without
 * them until bringUp() starts it again. */
void AnathemaIGC::rest(const char *why) {
    irqOn(false);
    if (!enabled) return;
    anaRest(&card);
    if (card.lull == 1) LOG("%s, doing without it for now", why);
    polls = 0;
    timer->setTimeoutMS(ANA_POLL_MS);
}

/* ---- data path */

/* igc_tx_ctx_setup, for checksum offload only: returns true when a context descriptor went into slot */
bool AnathemaIGC::txContext(const uint8_t *frame, size_t len, UInt32 demand, uint32_t *cmd, uint32_t *olinfo,
                            uint32_t slot) {
    if (!(demand & (kChecksumIP | kChecksumTCP | kChecksumUDP))) return false;
    uint32_t maclen = 14;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    if (type == ETHERTYPE_VLAN && len >= 18) {
        maclen = 18;
        type = (uint16_t)(frame[16] << 8 | frame[17]);
    }
    if (type != 0x0800 || len < maclen + 20) return false;
    uint32_t iphlen = (frame[maclen] & 0x0f) * 4;
    uint8_t proto = frame[maclen + 9];
    if (iphlen < 20 || len < maclen + iphlen) return false;

    uint32_t vlan_macip_lens = (maclen << IGC_ADVTXD_MACLEN_SHIFT) | iphlen;
    uint32_t type_tucmd_mlhl = IGC_ADVTXD_DCMD_DEXT | IGC_ADVTXD_DTYP_CTXT | IGC_ADVTXD_TUCMD_IPV4;
    bool off = false;
    if (demand & kChecksumIP) {
        *olinfo |= IGC_TXD_POPTS_IXSM << 8;
        off = true;
    }
    if (proto == 6) {
        type_tucmd_mlhl |= IGC_ADVTXD_TUCMD_L4T_TCP;
        if (demand & kChecksumTCP) { *olinfo |= IGC_TXD_POPTS_TXSM << 8; off = true; }
    } else if (proto == 17) {
        type_tucmd_mlhl |= IGC_ADVTXD_TUCMD_L4T_UDP;
        if (demand & kChecksumUDP) { *olinfo |= IGC_TXD_POPTS_TXSM << 8; off = true; }
    }
    if (!off) return false;

    struct igc_adv_tx_context_desc *ctx = (struct igc_adv_tx_context_desc *)&tx[slot];
    ctx->vlan_macip_lens = vlan_macip_lens;
    ctx->type_tucmd_mlhl = type_tucmd_mlhl;
    ctx->seqnum_seed = 0;
    ctx->mss_l4len_idx = 0;
    (void)cmd;
    return true;
}

/* igc_start, one frame at a time: called by the gated output queue, so it runs on the work loop */
UInt32 AnathemaIGC::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !linkActive || len > kMaxFrame || len < 14) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (txFree() < kTxDescPerPacket) {
        txeof();
        if (txFree() < kTxDescPerPacket) return kIOReturnOutputStall;
    }

    uint32_t first = txProd, prod = txProd;
    uint8_t *frame = txBuf.va + prod * kBufSize;
    if (mbuf_copydata(m, 0, len, frame) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    UInt32 demand = 0;
    getChecksumDemand(m, kChecksumFamilyTCPIP, &demand);
    freePacket(m);

    uint32_t olinfo = (uint32_t)len << IGC_ADVTXD_PAYLEN_SHIFT;
    uint32_t cmd = IGC_ADVTXD_DCMD_IFCS | IGC_ADVTXD_DTYP_DATA | IGC_ADVTXD_DCMD_DEXT;
    if (txContext(frame, len, demand, &cmd, &olinfo, prod)) {
        /* the frame stays in the first slot's buffer; the context descriptor took that slot */
        prod = (prod + 1) % kNumTx;
    }

    /*
     * The frame is already copied out, so a finished descriptor only matters for ring space: ask for status (and so
     * a completion interrupt) on every kTxRsEvery-th frame, and on every frame once the ring runs low, which also
     * guarantees a completion interrupt to restart a stalled queue. OpenBSD sets RS on every frame.
     */
    uint32_t used = (prod - first + kNumTx) % kNumTx + 1;
    bool rs = ++txSinceRs >= kTxRsEvery || txFree() < kTxRsLowFree + used;
    if (rs) txSinceRs = 0;

    union igc_adv_tx_desc *d = &tx[prod];
    d->read.buffer_addr = txBuf.pa + (uint64_t)first * kBufSize;
    d->read.cmd_type_len = cmd | (uint32_t)len | IGC_ADVTXD_DCMD_EOP | (rs ? IGC_ADVTXD_DCMD_RS : 0);
    d->read.olinfo_status = olinfo;

    txRs[first] = rs;
    txEop[first] = (int16_t)prod;
    txProd = (prod + 1) % kNumTx;
    /*
     * The output queue gives no sign of where a run of frames ends, so the doorbell (TDT) is rung by a work-loop
     * event that runs once the caller lets go of the work loop, for all frames queued until then; every TDT write
     * is a trap to the hypervisor in a VM. A long run rings it every kTxKickEvery frames so the hardware is never idle.
     */
    if (++txUnkicked >= kTxKickEvery) {
        __sync_synchronize();
        IGC_WRITE_REG(&hw, IGC_TDT(0), txProd);
        txUnkicked = 0;
    } else if (!kickPending) {
        kickPending = true;
        kick->interruptOccurred(NULL, NULL, 0);
    }
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* on the work loop, after a run of frames from outputPacket */
void AnathemaIGC::kickTx(IOInterruptEventSource *, int) {
    kickPending = false;
    if (!enabled || !txUnkicked) return;
    __sync_synchronize();
    IGC_WRITE_REG(&hw, IGC_TDT(0), txProd);
    txUnkicked = 0;
}

/* igc_txeof, for status on some frames only: the hardware finishes descriptors in order, so a done RS frame means
 * every frame before it is done as well */
void AnathemaIGC::txeof() {
    uint32_t c = txCons, done = txCons;
    while (c != txProd) {
        int16_t last = txEop[c];
        if (last < 0) break;
        if (txRs[c]) {
            if (!(tx[last].wb.status & IGC_TXD_STAT_DD)) break;
            done = (uint32_t)(last + 1) % kNumTx;
        }
        c = (uint32_t)(last + 1) % kNumTx;
    }
    while (txCons != done) {
        int16_t last = txEop[txCons];
        txEop[txCons] = -1;
        txRs[txCons] = false;
        txCons = (uint32_t)(last + 1) % kNumTx;
    }
}

/* igc_rxeof and igc_rx_checksum */
void AnathemaIGC::rxeof() {
    uint32_t done = 0, last = 0, queued = 0, bytes = 0, errs = 0;
    while (done < kNumRx) {
        union igc_adv_rx_desc *d = &rx[rxNext];
        uint32_t staterr = d->wb.upper.status_error;
        if (!(staterr & IGC_RXD_STAT_DD)) break;
        __sync_synchronize();
        uint32_t len = d->wb.upper.length;
        bool eop = (staterr & IGC_RXD_STAT_EOP) != 0;
        const uint8_t *data = rxBuf.va + rxNext * kBufSize;

        if (rxDropping || !eop) {   /* a frame over several buffers is longer than we accept */
            rxDropping = !eop;
            errs++;
        } else if ((staterr & IGC_RXDEXT_STATERR_RXE) || len < 14 || len > kMaxFrame) {
            errs++;
        } else {
            mbuf_t m = allocatePacket(len);
            if (m && mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) == 0) {
                uint16_t status = (uint16_t)staterr;
                uint8_t errors = (uint8_t)(staterr >> 24);
                /* the hardware only reports IPv4 checksums the way IOKit means them here */
                if (!(status & IGC_RXD_STAT_IXSM) && data[12] == 0x08 && data[13] == 0x00) {
                    UInt32 checked = 0, good = 0;
                    if (status & IGC_RXD_STAT_IPCS) {
                        checked |= kChecksumIP;
                        if (!(errors & IGC_RXD_ERR_IPE)) good |= kChecksumIP;
                    }
                    if (status & (IGC_RXD_STAT_TCPCS | IGC_RXD_STAT_UDPCS)) {
                        UInt32 kind = (status & IGC_RXD_STAT_UDPCS) ? kChecksumUDP : kChecksumTCP;
                        checked |= kind;
                        if (!(errors & IGC_RXD_ERR_TCPE)) good |= kind;
                    }
                    if (checked) setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
                }
                netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
                queued++;
                bytes += len;
            } else {
                if (m) freePacket(m);
                errs++;
            }
        }
        /* the write-back overwrote the buffer address: give the descriptor back in read format */
        d->read.pkt_addr = rxBuf.pa + (uint64_t)rxNext * kBufSize;
        d->read.hdr_addr = 0;
        last = rxNext;
        rxNext = (rxNext + 1) % kNumRx;
        done++;
    }
    if (done) {
        __sync_synchronize();
        IGC_WRITE_REG(&hw, IGC_RDT(0), last);
    }
    if (queued) netif->flushInputQueue();
    if (stats) { stats->inputPackets += queued; stats->inputErrors += errs; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0 (netstat -I shows no Ipkts, for AnathemaGbE as
     * well), so count received frames there ourselves */
    if (queued || errs) ifnet_stat_increment_in(netif->getIfnet(), queued, bytes, errs);
}

/* the card has filled buffers behind the one we wait at, or has none left (its head at its tail) */
bool AnathemaIGC::passedBy() {
    bool ahead = IGC_READ_REG(&hw, IGC_RDH(0)) == IGC_READ_REG(&hw, IGC_RDT(0));
    for (uint32_t i = 0; i < kNumRx && !ahead; i++) ahead = (rx[i].wb.upper.status_error & IGC_RXD_STAT_DD) != 0;
    __sync_synchronize();
    uint32_t i = rxNext;
    return ahead && !(rx[i].wb.upper.status_error & IGC_RXD_STAT_DD);
}

bool AnathemaIGC::interruptFilter(IOFilterInterruptEventSource *) {
    if (inD3()) return false;   /* a neighbour on the same line, or a late message */
    if (intrMode == kIntrMSIX) { anaCame(&storm); return true; }   /* our own vector; EIAC already cleared its cause */
    uint32_t icr = IGC_READ_REG(&hw, IGC_ICR);   /* reading clears */
    if (icr == 0 || icr == 0xFFFFFFFF) return anaNotOurs(&card);
    if (intrMode == kIntrLegacy && !(icr & IGC_ICR_INT_ASSERTED)) return anaNotOurs(&card);   /* a shared line, not ours */
    anaCame(&storm);
    IGC_WRITE_REG(&hw, IGC_IMC, 0xFFFFFFFF);
    __sync_fetch_and_or(&pendingIcr, icr);
    return true;
}

/* igc_intr_queue and igc_intr_link, both on the one vector */
void AnathemaIGC::interrupt(IOInterruptEventSource *, int) {
    if (inD3()) return;
    uint32_t icr = __sync_fetch_and_and(&pendingIcr, 0);
    if (intrMode == kIntrMSIX) icr |= IGC_READ_REG(&hw, IGC_ICR);
    uint32_t tx = txCons, rxAt = rxNext;
    if (enabled) { txeof(); rxeof(); }
    if (anaLook(&card) | anaStorm(&storm, tx != txCons || rxAt != rxNext)) { rest("interrupts without end"); return; }
    if (!enabled) return;
    if (icr != 0xFFFFFFFF && (icr & IGC_ICR_LSC)) {
        anaBegin(&card, 2000);
        hw.mac.get_link_status = true;
        updateLinkStatus();
    }
    if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);
    if (intrMode == kIntrMSIX) {
        IGC_WRITE_REG(&hw, IGC_IMS, IGC_IMS_LSC);
        IGC_WRITE_REG(&hw, IGC_EIMS, 1);
    } else {
        IGC_WRITE_REG(&hw, IGC_IMS, IMS_ENABLE_MASK);
    }
}

/* once a second: link changes and anything a lost interrupt left behind (igc_watchdog's place) */
void AnathemaIGC::tick(IOTimerEventSource *src) {
    if (!up) return;
    if (inD3()) { src->setTimeoutMS(1000); return; }
    src->setTimeoutMS(card.rest ? ANA_POLL_MS : 1000);
    if (card.rest && ++polls % (1000 / ANA_POLL_MS)) {
        txeof();
        rxeof();
        if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);
        return;
    }
    if (anaRested(&card)) { irqOn(true); src->setTimeoutMS(1000); }
    anaBegin(&card, 2000);
    if (enabled && !holdsRings()) {
        if (anaFailed(&card)) LOG("the card %s", card.gone ? "does not answer any more" : "lost its settings, starting it again");
        enabled = false;
        if (linkActive) { linkActive = false; setLinkStatus(kIONetworkLinkValid); }
    }
    /* it was without power: its addresses are written back, and the next try is now */
    if (!asleep && anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, enabled && !irqOff)) card.next = 0;
    if (!enabled) {
        if (anaAgain(&card)) bringUp();
        return;
    }
    anaFine(&card);
    hw.mac.get_link_status = true;
    updateLinkStatus();
    /* As if its interrupt had come: a message that got lost leaves its cause latched and its vector masked, and then the
     * card never sends another. */
    if (intrMode == kIntrMSI) {
        uint32_t icr = IGC_READ_REG(&hw, IGC_ICR);
        if (icr != 0xFFFFFFFF) __sync_fetch_and_or(&pendingIcr, icr);
    }
    if (intrMode == kIntrLegacy) { txeof(); rxeof(); }
    else interrupt(irq, 0);
    if (anaHole(&hole, rxNext, passedBy())) {
        LOG("receive reports got lost at buffer %u: chip reset", rxNext);
        if (stats) stats->inputErrors++;
        bringUp();
    }
    /* What the chip itself has sent (TDH), not what it reported: only some frames ask for a report, so after a quiet moment
     * the ring holds frames that left long ago. If it is full of those, a report got lost. A transmitter that pause frames hold back is no reason for a reset. */
    uint32_t sent = IGC_READ_REG(&hw, IGC_TDH(0));
    if (txWatch.stalled(sent != txProd || txFree() < kTxDescPerPacket, sent, !linkActive || (IGC_READ_SET(&hw, IGC_STATUS) & IGC_STATUS_TXOFF))) {
        LOG("watchdog: nothing sent for %d s, head %u tail %u TDH %u TDT %u: chip reset", ANA_TX_TIMEOUT, txProd, txCons,
            IGC_READ_REG(&hw, IGC_TDH(0)), IGC_READ_REG(&hw, IGC_TDT(0)));
        if (stats) stats->outputErrors++;
        bringUp();
    }
    if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- IOKit glue */

bool AnathemaIGC::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaIGC::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaIGC::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/* MSI-X with one vector, else MSI, else the legacy line (OpenBSD's igc(4) takes MSI-X only) */
bool AnathemaIGC::setupInterrupt(IOService *provider) {
    intrMode = kIntrLegacy;
    intrIndex = 0;
    UInt32 want = 0;
    if (pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 1, 1) == kIOReturnSuccess) want = kIOInterruptTypePCIMessagedX;
    else if (pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess) want = kIOInterruptTypePCIMessaged;
    int type = 0;
    for (int index = 0; want && pci->getInterruptType(index, &type) == kIOReturnSuccess; index++) {
        if (type & (kIOInterruptTypePCIMessagedX | kIOInterruptTypePCIMessaged)) {
            intrIndex = index;
            intrMode = (type & kIOInterruptTypePCIMessagedX) ? kIntrMSIX : kIntrMSI;
            break;
        }
    }
    irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaIGC::interrupt),
        OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaIGC::interruptFilter),
        provider, intrIndex);
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) return false;
    irq->enable();
    anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */
    return true;
}

/* igc_attach */
bool AnathemaIGC::start(IOService *provider) {
    if (anxOff("igc")) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
    model = NULL;
    for (const DevId &d : kDevices)
        if (d.id == dev) { model = d.name; break; }
    if (!model) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    sleepsD3 = anaPCISleepD3(pci);
    anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map BAR0"); goto fail; }

    bzero(&hw, sizeof(hw));
    hw.hw_addr = (uint8_t *)map->getVirtualAddress();
    hw.back = this;
    hw.device_id = dev;
    hw.card = &card;
    card.alive = (volatile uint32_t *)(hw.hw_addr + IGC_STATUS);
    if (!anaBegin(&card, 5000)) { LOG("the card does not answer"); goto fail; }

    /* igc_identify_hardware, igc_setup_init_funcs */
    if (igc_set_mac_type(&hw) || igc_setup_init_funcs(&hw, true)) { LOG("setup of the shared code failed"); goto fail; }

    hw.mac.autoneg = DO_AUTO_NEG;
    hw.phy.autoneg_wait_to_complete = false;
    hw.phy.autoneg_advertised = AUTONEG_ADV_DEFAULT;
    if (hw.phy.media_type == igc_media_type_copper) hw.phy.mdix = AUTO_ALL_MODES;
    hw.mac.max_frame_size = ETHER_MAX_LEN;   /* no jumbo frames: the buffers are 2 KB */

    if (igc_check_reset_block(&hw)) LOG("PHY reset is blocked due to SOL/IDER session");
    hw.dev_spec._i225.eee_disable = true;
    igc_reset_hw(&hw);

    /* some PCIe parts fail the first check while the link sleeps: a second failure is real */
    if (igc_validate_nvm_checksum(&hw) < 0 && igc_validate_nvm_checksum(&hw) < 0) {
        LOG("the NVM checksum is not valid");
        goto fail;
    }
    if (igc_read_mac_addr(&hw) < 0) { LOG("NVM read error while reading the MAC address"); goto fail; }
    {
        const uint8_t *a = hw.mac.addr;
        if ((a[0] & 1) || !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5])) { LOG("invalid MAC address"); goto fail; }
    }

    if (!allocDma(txRing, kNumTx * sizeof(union igc_adv_tx_desc)) ||
        !allocDma(rxRing, kNumRx * sizeof(union igc_adv_rx_desc)) ||
        !allocDma(txBuf, kNumTx * kBufSize) || !allocDma(rxBuf, kNumRx * kBufSize)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    tx = (union igc_adv_tx_desc *)txRing.va;
    rx = (union igc_adv_rx_desc *)rxRing.va;

    if (!setupInterrupt(provider)) { LOG("cannot register the interrupt"); goto fail; }
    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaIGC::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }
    kick = IOInterruptEventSource::interruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaIGC::kickTx));
    if (!kick || workLoop->addEventSource(kick) != kIOReturnSuccess) { LOG("cannot create the doorbell source"); goto fail; }

    {
        media = OSDictionary::withCapacity(7);
        if (!media) goto fail;
        struct { const IONetworkMedium **slot; IOMediumType type; uint64_t speed; } list[] = {
            {&mediumAuto, kIOMediumEthernetAuto, 0},
            {&medium10h, kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10000000},
            {&medium10f, kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000},
            {&medium100h, kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100000000},
            {&medium100f, kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000},
            {&medium1000, kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000},
            {&medium2500, kIOMediumEthernet2500BaseT | kIOMediumOptionFullDuplex, 2500000000ULL},
        };
        for (auto &e : list) {
            IONetworkMedium *m = IONetworkMedium::medium(e.type, e.speed);
            if (!m) goto fail;
            IONetworkMedium::addMedium(media, m);
            *e.slot = m;   /* the dictionary holds the reference */
            m->release();
        }
        if (!publishMediumDictionary(media)) { LOG("cannot publish the media"); goto fail; }
        setSelectedMedium(mediumAuto);
        setCurrentMedium(mediumAuto);
    }

    reset();
    hw.mac.get_link_status = true;
    /* the driver can now take control from firmware (igc_get_hw_control, in reset()) */

    queue = getOutputQueue();
    if (!queue) { LOG("no output queue"); goto fail; }
    attached = true;
    if (!attachInterface((IONetworkInterface **)&netif, false)) { attached = false; LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (8086:%04x rev %u), MAC %02x:%02x:%02x:%02x:%02x:%02x, %s", model, dev,
        pci->configRead8(kIOPCIConfigRevisionID), hw.mac.addr[0], hw.mac.addr[1], hw.mac.addr[2], hw.mac.addr[3],
        hw.mac.addr[4], hw.mac.addr[5],
        intrMode == kIntrMSIX ? "MSI-X" : intrMode == kIntrMSI ? "MSI" : "legacy interrupt");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaIGC::stop(IOService *provider) {
    if (workLoop)   /* no sleepGated beside or after this */
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaIGC::sleepGated), this, this);
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    up = false;
    if (hw.hw_addr && enabled) { anaBegin(&card, 2000); hwStop(); }
    if (hw.hw_addr) {   /* igc_release_hw_control */
        IGC_WRITE_REG(&hw, IGC_CTRL_EXT, IGC_READ_SET(&hw, IGC_CTRL_EXT) & ~IGC_CTRL_EXT_DRV_LOAD);
    }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    irqOn(true);             /* the next driver finds the card's messages as we did */
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    if (kick) { workLoop->removeEventSource(kick); kick->release(); kick = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaIGC");
    if (pci) pci->close(this);
    hw.hw_addr = NULL;
    super::stop(provider);
}

void AnathemaIGC::free() {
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

bool AnathemaIGC::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaIGC::enable(IONetworkInterface *) {
    if (up) return kIOReturnSuccess;
    up = true;
    bringUp();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::disable(IONetworkInterface *) {
    if (!up) return kIOReturnSuccess;
    up = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    anaBegin(&card, 2000);
    hwStop();
    linkActive = false;
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the whole chip up from nothing. Without them it
 * does neither: the driver would go on with a chip that has forgotten its rings.
 */
IOReturn AnathemaIGC::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* before D3: the chip stopped, also if the family left the interface up; the tick starts it again after waking */
IOReturn AnathemaIGC::sleepGated(void *stopping, void *, void *, void *) {
    if (stopping) attached = false;
    if (!attached || !enabled) return kIOReturnSuccess;
    anaBegin(&card, 2000);
    hwStop();
    enabled = false;
    card.next = 0;
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::setPowerState(unsigned long state, IOService *) {
    anaPCIBackForget(&back);
    if (state && pci && asleep) {
        pci->setMemoryEnable(true);
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    if (!state && !asleep && sleepsD3 && attached)
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaIGC::sleepGated), this);
    asleep = state == 0;
    return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaIGC::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaIGC::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, hw.mac.addr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(hw.mac.addr, addr->bytes, ETHER_ADDR_LEN);
    if (!inD3()) igc_rar_set(&hw, hw.mac.addr, 0);
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::setPromiscuousMode(bool active) {
    promisc = active;
    if (enabled) iff();
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::setMulticastMode(bool active) {
    if (!active) { mcCount = 0; allMulti = false; if (enabled) iff(); }
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    allMulti = count > MAX_NUM_MULTICAST_ADDRESSES;
    mcCount = allMulti ? 0 : count;
    for (UInt32 i = 0; i < mcCount; i++) memcpy(&mta[i * ETHER_ADDR_LEN], addrs[i].bytes, ETHER_ADDR_LEN);
    if (enabled) iff();
    return kIOReturnSuccess;
}

IOReturn AnathemaIGC::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
    return kIOReturnSuccess;
}

/* igc_media_change: a fixed choice is still negotiated, with only that mode offered */
IOReturn AnathemaIGC::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    hw.mac.autoneg = DO_AUTO_NEG;
    hw.phy.autoneg_advertised = medium == medium2500 ? ADVERTISE_2500_FULL :
                                medium == medium1000 ? ADVERTISE_1000_FULL :
                                medium == medium100f ? ADVERTISE_100_FULL :
                                medium == medium100h ? ADVERTISE_100_HALF :
                                medium == medium10f ? ADVERTISE_10_FULL :
                                medium == medium10h ? ADVERTISE_10_HALF : AUTONEG_ADV_DEFAULT;
    setSelectedMedium(medium);
    if (up && !inD3()) bringUp();
    return kIOReturnSuccess;
}

const OSString *AnathemaIGC::newVendorString() const { return OSString::withCString("Intel"); }
const OSString *AnathemaIGC::newModelString() const { return OSString::withCString(model ? model : "Ethernet"); }
