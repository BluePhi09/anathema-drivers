/* AnathemaIX: a macOS driver for Intel's 82599 (X520), X540 and X550 10 gigabit Ethernet controllers (ixgbe family), ported from
 * OpenBSD's ix(4). The hardware code (ix/) is OpenBSD's shared code, compiled as it is; this file is the IOKit side,
 * written after OpenBSD's if_ix.c (revision 1.231), whose attach, init, stop, ring setup, interrupt, link, filter and
 * media routines it follows. Functions carried over keep their OpenBSD names in the comments above them. The IOKit
 * structure follows AnathemaGbE and AnathemaIGC.
 *
 * $OpenBSD: if_ix.c,v 1.231 2026/12/07 20:13:43 jan Exp $
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2001-2013, Intel Corporation
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright notice,
 *     this list of conditions and the following disclaimer.
 *
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *
 *  3. Neither the name of the Intel Corporation nor the names of its
 *     contributors may be used to endorse or promote products derived from
 *     this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * Differences from OpenBSD, to keep the first version simple:
 * - one transmit and one receive queue (OpenBSD: up to one pair per CPU, with RSS), on MSI-X vector 0, and link and
 *   other causes on vector 1 as in OpenBSD; one vector for everything if only one can be had, then MSI, then the
 *   legacy line (OpenBSD: MSI-X or legacy)
 * - frames are copied through preallocated, physically contiguous 2 KB buffers instead of mapping mbufs for DMA,
 *   so no frame is longer than 2 KB (no jumbo frames; OpenBSD always enables 9216-byte frames)
 * - no RSS, TSO, LRO/RSC, VLAN tag offload, E610 admin queue or kstats
 * - IPv4 header, TCP and UDP checksum offload in both directions
 * - 82599 SFP+ modules (ixgbe_handle_mod/ixgbe_handle_msf) are set up when the interface comes up and when the SDP
 *   interrupts say a module came or the multispeed fiber needs a retry, on the work loop rather than in a task */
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
#include "../shared/irq_storm.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>

extern "C" {
#include "ixgbe.h"
#include "../shared/anx_off.h"
}

#define LOG(fmt, ...) IOLog("AnathemaIX: " fmt "\n", ##__VA_ARGS__)
#define LOGNEW(fmt, ...) do { if (!card.pause) LOG(fmt, ##__VA_ARGS__); } while (0)   /* not again at every try */

/* from OpenBSD's if_ix.h */
#define IXGBE_INTS_PER_SEC          8000
#define IXGBE_LINK_ITR              1000
#define IXGBE_FC_PAUSE              0xFFFF
#define MAX_NUM_MULTICAST_ADDRESSES 128

enum { kNumTx = 256, kNumRx = 512, kBufSize = 2048, kMaxFrame = 1522, kTxDescPerPacket = 2 };
enum { kQueueVector = 0, kLinkVector = 1 };

struct DevId { uint16_t id; const char *name; };
static const DevId kDevices[] = {
    {IXGBE_DEV_ID_82599_SFP, "82599ES SFP+ (X520)"}, {IXGBE_DEV_ID_82599EN_SFP, "82599EN SFP+ (X520)"},
    {IXGBE_DEV_ID_82599_SFP_SF2, "82599 SFP+"}, {IXGBE_DEV_ID_82599_T3_LOM, "82599 10GBASE-T (X520-T)"},
    {IXGBE_DEV_ID_82599_XAUI_LOM, "82599 XAUI"},
    {IXGBE_DEV_ID_X540T, "X540-T2"}, {IXGBE_DEV_ID_X540T1, "X540-T1"},
    {IXGBE_DEV_ID_X550T, "X550-T2"}, {IXGBE_DEV_ID_X550T1, "X550-T1"},
};

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

enum IntrMode { kIntrMSIX2, kIntrMSIX1, kIntrMSI, kIntrLegacy };

class AnathemaIX : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaIX)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {     // the card is gone: IOKit calls stop() only once nobody holds the device open any more
        if (provider == pci && provider->isOpen(this)) provider->close(this);
        return IOEthernetController::didTerminate(provider, options, defer);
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
    struct ixgbe_hw hw;
    const char *model;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq, *linkIrq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    /* the media offered: what each one runs at once up, and what selecting it advertises (0: everything) */
    struct MediumEntry { const IONetworkMedium *medium; ixgbe_link_speed speed, advertise; };
    enum { kMaxMedia = 16 };
    MediumEntry mediaList[kMaxMedia];
    int mediaCount;
    const IONetworkMedium *mediumAuto;
    uint64_t phyLayer;   /* sc->phy_layer */

    DmaBlock txRing, rxRing, txBuf, rxBuf;
    union ixgbe_adv_tx_desc *tx;
    union ixgbe_adv_rx_desc *rx;
    int16_t txEop[kNumTx];   /* per first descriptor of a frame: its last descriptor, else -1 */
    uint32_t txProd, txCons, rxNext;
    AnaTxWatch txWatch;
    bool rxDropping;

    uint8_t mta[IXGBE_ETH_LENGTH_OF_ADDRESS * MAX_NUM_MULTICAST_ADDRESSES];
    uint32_t mcCount;
    bool up;                 /* the interface is up; enabled: and the chip runs */
    bool lost;               /* it was without power: what start() did to the chip as a whole comes first */
    bool enabled, promisc, allMulti;
    AnaCard card;            /* is it there, how long may a call wait for it */
    struct AnaHole hole;
    struct AnaStorm storm;
    bool irqOff;             /* interrupts without end: ours is off, see rest() */
    uint16_t msiControl;
    uint32_t polls;          /* looks at the rings meanwhile */
    AnaPCIBack back;         /* its configuration space, for when it comes back without */
    IntrMode intrMode;
    volatile uint32_t pendingEicr;

    bool linkUp;
    ixgbe_link_speed linkSpeed;
    uint32_t maxFrameSize;   /* sc->max_frame_size */

    bool msix() const { return intrMode == kIntrMSIX2 || intrMode == kIntrMSIX1; }
    int linkVector() const { return intrMode == kIntrMSIX2 ? kLinkVector : kQueueVector; }

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    bool setupInterrupts(IOService *provider);
    void addMedia();
    void addMedium(IOMediumType type, ixgbe_link_speed speed, ixgbe_link_speed advertise);
    void handleMod();
    void handleMsf();

    void initTransmitUnits();
    void initReceiveUnits();
    void configGpie();
    void configDelayValues();
    void configIvars();
    void configLink();
    void enableIntr();
    void disableIntr();
    void enableQueue();
    void iff();
    void updateLinkStatus();
    bool hwInit();
    void bringUp();
    void wakeChip();
    bool holdsRings();
    uint32_t rxCtrl;           /* FCTRL as set up, without the promiscuous bits */
    void hwStop();
    void irqOn(bool on);
    void rest(const char *why);
    void linkCauses(uint32_t eicr);

    uint32_t txFree() const { return (txCons + kNumTx - txProd - 1) % kNumTx; }
    bool txContext(const uint8_t *frame, size_t len, UInt32 demand, uint32_t *olinfo, uint32_t slot);
    void txeof();
    void rxeof();
    bool passedBy();
    bool queueFilter(IOFilterInterruptEventSource *src);
    void queueInterrupt(IOInterruptEventSource *src, int count);
    bool linkFilter(IOFilterInterruptEventSource *src);
    void linkInterrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaIX, IOEthernetController)

/* PCI configuration space for the shared code (IXGBE_READ_PCIE_WORD): hw->back is the IOPCIDevice */
extern "C" uint16_t ixgbe_read_pci_cfg(struct ixgbe_hw *hw, uint32_t reg) {
    return ((IOPCIDevice *)hw->back)->configRead16((UInt8)reg);
}

extern "C" void ixgbe_write_pci_cfg(struct ixgbe_hw *hw, uint32_t reg, uint16_t value) {
    ((IOPCIDevice *)hw->back)->configWrite16((UInt8)reg, value);
}

/* ixgbe_mc_array_itr: feeds the shared code the addresses of mta[] one by one */
static uint8_t *mcArrayItr(struct ixgbe_hw *, uint8_t **update_ptr, uint32_t *vmdq) {
    uint8_t *addr = *update_ptr;
    *vmdq = 0;
    *update_ptr = addr + IXGBE_ETH_LENGTH_OF_ADDRESS;
    return addr;
}

/* ---- DMA memory */

bool AnathemaIX::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB, page aligned (the rings need 128 bytes) */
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

void AnathemaIX::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* ---- hardware setup, after OpenBSD */

/* ixgbe_initialize_transmit_units, for queue 0 */
void AnathemaIX::initTransmitUnits() {
    IXGBE_WRITE_REG(&hw, IXGBE_TDBAL(0), (uint32_t)txRing.pa);
    IXGBE_WRITE_REG(&hw, IXGBE_TDBAH(0), (uint32_t)(txRing.pa >> 32));
    IXGBE_WRITE_REG(&hw, IXGBE_TDLEN(0), kNumTx * sizeof(union ixgbe_adv_tx_desc));
    IXGBE_WRITE_REG(&hw, IXGBE_TDH(0), 0);
    IXGBE_WRITE_REG(&hw, IXGBE_TDT(0), 0);
    txWatch.start = IXGBE_READ_REG(&hw, IXGBE_TDH(0)); /* 0, unless the chip is broken: then that is no progress either */

    /* Disable Head Writeback */
    uint32_t txctrl = IXGBE_READ_REG(&hw, IXGBE_DCA_TXCTRL_82599(0));
    txctrl &= ~IXGBE_DCA_TXCTRL_DESC_WRO_EN;
    IXGBE_WRITE_REG(&hw, IXGBE_DCA_TXCTRL_82599(0), txctrl);

    uint32_t dmatxctl = IXGBE_READ_SET(&hw, IXGBE_DMATXCTL);
    dmatxctl |= IXGBE_DMATXCTL_TE;
    IXGBE_WRITE_REG(&hw, IXGBE_DMATXCTL, dmatxctl);
    /* Disable arbiter to set MTQC */
    uint32_t rttdcs = IXGBE_READ_SET(&hw, IXGBE_RTTDCS);
    rttdcs |= IXGBE_RTTDCS_ARBDIS;
    IXGBE_WRITE_REG(&hw, IXGBE_RTTDCS, rttdcs);
    IXGBE_WRITE_REG(&hw, IXGBE_MTQC, IXGBE_MTQC_64Q_1PB);
    rttdcs &= ~IXGBE_RTTDCS_ARBDIS;
    IXGBE_WRITE_REG(&hw, IXGBE_RTTDCS, rttdcs);

    /* Enable TCP/UDP padding when using TSO */
    IXGBE_WRITE_REG(&hw, IXGBE_HLREG0, IXGBE_READ_SET(&hw, IXGBE_HLREG0) | IXGBE_HLREG0_TXPADEN);
}

/* ixgbe_initialize_receive_units, for queue 0, 2 KB buffers and no RSS */
void AnathemaIX::initReceiveUnits() {
    /* Make sure receives are disabled while setting up the descriptor ring */
    ixgbe_disable_rx(&hw);

    /* Enable broadcasts */
    rxCtrl = (IXGBE_READ_SET(&hw, IXGBE_FCTRL) | IXGBE_FCTRL_BAM) & ~(IXGBE_FCTRL_MPE | IXGBE_FCTRL_UPE);
    IXGBE_WRITE_REG(&hw, IXGBE_FCTRL, rxCtrl);

    /* Always enable CRC stripping; no jumbo frames with 2 KB buffers (OpenBSD sets JUMBOEN) */
    uint32_t hlreg = IXGBE_READ_SET(&hw, IXGBE_HLREG0);
    hlreg &= ~IXGBE_HLREG0_JUMBOEN;
    hlreg |= IXGBE_HLREG0_RXCRCSTRP;
    IXGBE_WRITE_REG(&hw, IXGBE_HLREG0, hlreg);

    uint32_t bufsz = kBufSize >> IXGBE_SRRCTL_BSIZEPKT_SHIFT;
    IXGBE_WRITE_REG(&hw, IXGBE_RDBAL(0), (uint32_t)rxRing.pa);
    IXGBE_WRITE_REG(&hw, IXGBE_RDBAH(0), (uint32_t)(rxRing.pa >> 32));
    IXGBE_WRITE_REG(&hw, IXGBE_RDLEN(0), kNumRx * sizeof(union ixgbe_adv_rx_desc));
    IXGBE_WRITE_REG(&hw, IXGBE_SRRCTL(0), bufsz | IXGBE_SRRCTL_DESCTYPE_ADV_ONEBUF);
    IXGBE_WRITE_REG(&hw, IXGBE_RDH(0), 0);
    IXGBE_WRITE_REG(&hw, IXGBE_RDT(0), 0);

    uint32_t psrtype = IXGBE_PSRTYPE_TCPHDR | IXGBE_PSRTYPE_UDPHDR | IXGBE_PSRTYPE_IPV4HDR | IXGBE_PSRTYPE_IPV6HDR;
    IXGBE_WRITE_REG(&hw, IXGBE_PSRTYPE(0), psrtype);

    /* one queue: the descriptors carry the packet checksum (PCSD clear), not an RSS hash */
    uint32_t rxcsum = IXGBE_READ_SET(&hw, IXGBE_RXCSUM);
    rxcsum &= ~IXGBE_RXCSUM_PCSD;
    rxcsum |= IXGBE_RXCSUM_IPPCSE;
    IXGBE_WRITE_REG(&hw, IXGBE_RXCSUM, rxcsum);
    IXGBE_WRITE_REG(&hw, IXGBE_MRQC, 0);
}

/* ixgbe_config_gpie */
void AnathemaIX::configGpie() {
    uint32_t gpie = IXGBE_READ_SET(&hw, IXGBE_GPIE);
    if (hw.mac.type == ixgbe_mac_82599EB) {
        /* Add for Module detection */
        gpie |= IXGBE_SDP2_GPIEN;
        /* Media ready */
        gpie |= IXGBE_SDP1_GPIEN;
        /* Set LL interval to max to reduce the number of low latency interrupts */
        gpie |= 0xf << IXGBE_GPIE_LLI_DELAY_SHIFT;
    }
    if (hw.mac.type == ixgbe_mac_X540) {
        /* Thermal Failure Detection (X540) */
        gpie |= IXGBE_SDP0_GPIEN_X540;
        /* Set LL interval to max to reduce the number of low latency interrupts */
        gpie |= 0xf << IXGBE_GPIE_LLI_DELAY_SHIFT;
    }
    if (msix()) {
        /* Enable Enhanced MSIX mode */
        gpie |= IXGBE_GPIE_MSIX_MODE;
        gpie |= IXGBE_GPIE_EIAME | IXGBE_GPIE_PBA_SUPPORT | IXGBE_GPIE_OCD;
    }
    IXGBE_WRITE_REG(&hw, IXGBE_GPIE, gpie);
}

/* ixgbe_config_delay_values: flow control watermarks */
void AnathemaIX::configDelayValues() {
    uint32_t frame = maxFrameSize;
    bool x540 = hw.mac.type == ixgbe_mac_X540 || hw.mac.type == ixgbe_mac_X550;
    uint32_t size = IXGBE_BT2KB(x540 ? IXGBE_DV_X540(frame, frame) : IXGBE_DV(frame, frame));
    uint32_t rxpb = IXGBE_READ_REG(&hw, IXGBE_RXPBSIZE(0)) >> 10;
    hw.fc.high_water[0] = rxpb - size;
    hw.fc.low_water[0] = IXGBE_BT2KB(x540 ? IXGBE_LOW_DV_X540(frame) : IXGBE_LOW_DV(frame));
    hw.fc.requested_mode = ixgbe_fc_full;
    hw.fc.pause_time = IXGBE_FC_PAUSE;
    hw.fc.send_xon = TRUE;
}

/* ixgbe_set_ivar, for 82599 and later */
static void setIvar(struct ixgbe_hw *hw, uint8_t entry, uint8_t vector, int8_t type) {
    uint32_t ivar, index;
    vector |= IXGBE_IVAR_ALLOC_VAL;
    if (type == -1) {   /* MISC IVAR */
        index = (entry & 1) * 8;
        ivar = IXGBE_READ_REG(hw, IXGBE_IVAR_MISC);
        ivar &= ~((uint32_t)0xFF << index);
        ivar |= ((uint32_t)vector << index);
        IXGBE_WRITE_REG(hw, IXGBE_IVAR_MISC, ivar);
    } else {            /* RX/TX IVARS */
        index = (16 * (entry & 1)) + (8 * type);
        ivar = IXGBE_READ_REG(hw, IXGBE_IVAR(entry >> 1));
        ivar &= ~((uint32_t)0xFF << index);
        ivar |= ((uint32_t)vector << index);
        IXGBE_WRITE_REG(hw, IXGBE_IVAR(entry >> 1), ivar);
    }
}

/* ixgbe_configure_ivars (MSI-X) and the legacy/MSI settings of ixgbe_init */
void AnathemaIX::configIvars() {
    if (msix()) {
        uint32_t newitr = (4000000 / IXGBE_INTS_PER_SEC) & 0x0FF8;
        setIvar(&hw, 0, kQueueVector, 0);
        setIvar(&hw, 0, kQueueVector, 1);
        IXGBE_WRITE_REG(&hw, IXGBE_EITR(kQueueVector), newitr);
        /* For the Link interrupt */
        setIvar(&hw, 1, (uint8_t)linkVector(), -1);
        /* Set up auto-mask */
        IXGBE_WRITE_REG(&hw, IXGBE_EIAM_EX(0), 0xFFFFFFFF);
        IXGBE_WRITE_REG(&hw, IXGBE_EIAM_EX(1), 0xFFFFFFFF);
    } else {
        setIvar(&hw, 0, 0, 0);
        setIvar(&hw, 0, 0, 1);
        IXGBE_WRITE_REG(&hw, IXGBE_EIAM, IXGBE_EICS_RTX_QUEUE);
    }

    /* Setup interrupt moderation */
    uint32_t itr = ((4000000 / IXGBE_INTS_PER_SEC) & 0xff8) | IXGBE_EITR_LLI_MOD | IXGBE_EITR_CNT_WDIS;
    IXGBE_WRITE_REG(&hw, IXGBE_EITR(0), itr);
    if (intrMode == kIntrMSIX2) {
        /* Set moderation on the Link interrupt */
        IXGBE_WRITE_REG(&hw, IXGBE_EITR(kLinkVector), IXGBE_LINK_ITR);
    }
}

/* ixgbe_config_link */
void AnathemaIX::configLink() {
    ixgbe_link_speed autoneg = 0;
    bool negotiate = false, up = false;
    if (ixgbe_is_sfp(&hw)) {
        if (hw.phy.multispeed_fiber) {
            hw.mac.ops.setup_sfp(&hw);
            if (hw.mac.ops.enable_tx_laser) hw.mac.ops.enable_tx_laser(&hw);
            handleMsf();
        } else {
            handleMod();
        }
        return;
    }
    if (hw.mac.ops.check_link && hw.mac.ops.check_link(&hw, &autoneg, &up, FALSE)) return;
    linkUp = up;
    autoneg = hw.phy.autoneg_advertised;
    if (!autoneg && hw.mac.ops.get_link_capabilities &&
        hw.mac.ops.get_link_capabilities(&hw, &autoneg, &negotiate))
        return;
    if (hw.mac.ops.setup_link) hw.mac.ops.setup_link(&hw, autoneg, up);
}

/* ixgbe_enable_intr: the link and other causes; the queue vector is enabled by enableQueue() */
void AnathemaIX::enableIntr() {
    uint32_t mask = (IXGBE_EIMS_ENABLE_MASK & ~IXGBE_EIMS_RTX_QUEUE);
    mask |= IXGBE_EIMS_ECC;
    if (hw.mac.type == ixgbe_mac_82599EB) {
        /* Temperature sensor on some adapters */
        mask |= IXGBE_EIMS_GPI_SDP0;
        /* SFP+ (RX_LOS_N & MOD_ABS_N) */
        mask |= IXGBE_EIMS_GPI_SDP1;
        mask |= IXGBE_EIMS_GPI_SDP2;
    } else if (hw.mac.type == ixgbe_mac_X540) {
        /* Detect if Thermal Sensor is enabled */
        if (IXGBE_READ_REG(&hw, IXGBE_FWSM) & IXGBE_FWSM_TS_ENABLED) mask |= IXGBE_EIMS_TS;
    } else {
        /* MAC thermal sensor is automatically enabled */
        mask |= IXGBE_EIMS_TS;
    }
    IXGBE_WRITE_REG(&hw, IXGBE_EIMS, mask);

    /* With MSI-X we use auto clear */
    if (msix()) {
        mask = IXGBE_EIMS_ENABLE_MASK;
        /* Don't autoclear Link */
        mask &= ~IXGBE_EIMS_OTHER;
        mask &= ~IXGBE_EIMS_LSC;
        IXGBE_WRITE_REG(&hw, IXGBE_EIAC, mask);
    }
    IXGBE_WRITE_FLUSH(&hw);
}

/* ixgbe_disable_intr */
void AnathemaIX::disableIntr() {
    if (msix()) IXGBE_WRITE_REG(&hw, IXGBE_EIAC, 0);
    IXGBE_WRITE_REG(&hw, IXGBE_EIMC, 0xFFFF0000);
    IXGBE_WRITE_REG(&hw, IXGBE_EIMC_EX(0), ~0U);
    IXGBE_WRITE_REG(&hw, IXGBE_EIMC_EX(1), ~0U);
    IXGBE_WRITE_FLUSH(&hw);
}

/* ixgbe_enable_queue, for the one queue vector (bit 0 of EIMS_EX(0), which is also EIMS bit 0 without MSI-X) */
void AnathemaIX::enableQueue() {
    IXGBE_WRITE_REG(&hw, IXGBE_EIMS_EX(0), 1U << kQueueVector);
}

/* ixgbe_iff */
void AnathemaIX::iff() {
    uint32_t fctrl = rxCtrl;   /* what we wrote, not what the card says: one wrong answer would stay in it for good */
    if (promisc || allMulti) {
        fctrl |= IXGBE_FCTRL_MPE;
        if (promisc) fctrl |= IXGBE_FCTRL_UPE;
    } else {
        hw.mac.ops.update_mc_addr_list(&hw, mta, mcCount, mcArrayItr, TRUE);
    }
    IXGBE_WRITE_REG(&hw, IXGBE_FCTRL, fctrl);
}

/* ixgbe_update_link_status */
void AnathemaIX::updateLinkStatus() {
    ixgbe_link_speed speed = 0;
    bool up = false;
    ixgbe_check_link(&hw, &speed, &up, FALSE);
    if (up && IXGBE_READ_SET(&hw, IXGBE_STATUS) == 0xffffffff) up = false;   /* gone: all ones also say "link up" */
    if (up == linkUp && (!up || speed == linkSpeed)) return;
    linkUp = up;
    linkSpeed = up ? speed : 0;
    if (up) {
        const IONetworkMedium *m = NULL;
        uint64_t bps;
        switch (speed) {
        case IXGBE_LINK_SPEED_10GB_FULL: bps = 10000000000ULL; break;
        case IXGBE_LINK_SPEED_5GB_FULL: bps = 5000000000ULL; break;
        case IXGBE_LINK_SPEED_2_5GB_FULL: bps = 2500000000ULL; break;
        case IXGBE_LINK_SPEED_1GB_FULL: bps = 1000000000ULL; break;
        case IXGBE_LINK_SPEED_100_FULL: bps = 100000000ULL; break;
        default: bps = 0; break;
        }
        /* ixgbe_media_status: the medium of the attached PHY or module at this speed */
        for (int i = 0; i < mediaCount && !m; i++)
            if (mediaList[i].speed == speed) m = mediaList[i].medium;
        /* Update any Flow Control changes */
        hw.mac.ops.fc_enable(&hw);
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, bps);
        LOG("link up, %llu Mbit/s full duplex", bps / 1000000);
        if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
    } else {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
    }
}

/* ixgbe_init, for one queue pair whose buffers are preallocated */
bool AnathemaIX::hwInit() {
    if (!anaBegin(&card, 3500)) { enabled = false; return false; }
    if (lost) wakeChip();
    hwStop();
    IXGBE_WRITE_REG(&hw, IXGBE_TDLEN(0), 0);
    if (holdsRings() || !anaInTime(&card)) return false;   /* it takes nothing from us: old values, and we would build on them */

    /* reprogram the RAR[0] in case the address was changed (setHardwareAddress) */
    ixgbe_set_rar(&hw, 0, hw.mac.addr, 0, IXGBE_RAH_AV);
    hw.addr_ctrl.rar_used_count = 1;

    /* ixgbe_setup_transmit_ring */
    bzero(txRing.va, kNumTx * sizeof(union ixgbe_adv_tx_desc));
    for (uint32_t i = 0; i < kNumTx; i++) txEop[i] = -1;
    txProd = txCons = 0;

    ixgbe_init_hw(&hw);
    if (!anaInTime(&card)) return false;   /* the tables that follow are some thousand registers */
    initTransmitUnits();

    /* ixgbe_setup_receive_ring and ixgbe_rxfill: every descriptor gets its own fixed buffer */
    for (uint32_t i = 0; i < kNumRx; i++) {
        rx[i].read.pkt_addr = rxBuf.pa + (uint64_t)i * kBufSize;
        rx[i].read.hdr_addr = 0;
    }
    rxNext = 0;
    rxDropping = false;
    initReceiveUnits();

    configGpie();
    iff();

    /* Set MRU size */
    uint32_t mhadd = IXGBE_READ_SET(&hw, IXGBE_MHADD);
    mhadd &= ~IXGBE_MHADD_MFS_MASK;
    mhadd |= maxFrameSize << IXGBE_MHADD_MFS_SHIFT;
    IXGBE_WRITE_REG(&hw, IXGBE_MHADD, mhadd);

    /* Now enable the queues: WTHRESH 8 (burst write-back), PTHRESH 16, HTHRESH 1, as OpenBSD */
    uint32_t txdctl = IXGBE_READ_SET(&hw, IXGBE_TXDCTL(0));
    txdctl |= IXGBE_TXDCTL_ENABLE | (8 << 16) | (16 << 0) | (1 << 8);
    IXGBE_WRITE_REG(&hw, IXGBE_TXDCTL(0), txdctl);

    uint32_t rxdctl = IXGBE_READ_SET(&hw, IXGBE_RXDCTL(0));
    rxdctl |= IXGBE_RXDCTL_ENABLE;
    IXGBE_WRITE_REG(&hw, IXGBE_RXDCTL(0), rxdctl);
    for (int k = 0; k < 10; k++) {
        if (IXGBE_READ_SET(&hw, IXGBE_RXDCTL(0)) & IXGBE_RXDCTL_ENABLE) break;
        IOSleep(1);
    }
    IXGBE_WRITE_FLUSH(&hw);
    __sync_synchronize();
    if (!holdsRings() || !anaInTime(&card)) return false;   /* went away, or stopped listening, on the way here */
    anaPCIMaster(pci, true);   /* the chip was reset and holds our ring addresses */
    IXGBE_WRITE_REG(&hw, IXGBE_RDT(0), kNumRx - 1);

    /* Enable Receive engine */
    uint32_t rxctrl = IXGBE_READ_SET(&hw, IXGBE_RXCTRL);
    rxctrl |= IXGBE_RXCTRL_RXEN;
    hw.mac.ops.enable_rx_dma(&hw, rxctrl);

    configIvars();

    /* Check on any SFP devices that need to be kick-started */
    if (hw.phy.type == ixgbe_phy_none) {
        if (hw.phy.ops.identify(&hw) == IXGBE_ERR_SFP_NOT_SUPPORTED) {
            LOGNEW("unsupported SFP+ module type was detected");
            hwStop();
            return false;   /* another module may come */
        }
    }

    /* Enable power to the phy */
    if (hw.phy.ops.set_phy_power) hw.phy.ops.set_phy_power(&hw, TRUE);

    /* Config/Enable Link */
    configLink();

    /* Hardware Packet Buffer & Flow Control setup */
    configDelayValues();

    /* Initialize the FC settings */
    hw.mac.ops.start_hw(&hw);

    enabled = true;
    irqOn(true);
    enableIntr();
    enableQueue();
    updateLinkStatus();
    return true;
}

/* hwInit, and if the chip does not take it (gone, no power, not awake yet): tick() tries again, less and less often */
void AnathemaIX::bringUp() {
    if (hwInit()) return;
    enabled = false;
    if (linkUp) { linkUp = false; setLinkStatus(kIONetworkLinkValid); }   /* whatever the chip says */
    if (anaFailed(&card)) LOG("the card %s, trying again now and then", card.gone ? "does not answer" : "does not start");
}

/* false: gone (all ones), or it lost its power and with it everything we told it */
bool AnathemaIX::holdsRings() { return IXGBE_READ_REG(&hw, IXGBE_TDLEN(0)) == kNumTx * sizeof(union ixgbe_adv_tx_desc); }

/* after a time without power: what attach did to the chip as a whole, as in OpenBSD's ixgbe_activate on resume */
void AnathemaIX::wakeChip() {
    ixgbe_init_hw(&hw);
    if (hw.mac.ops.enable_tx_laser) hw.mac.ops.enable_tx_laser(&hw);
    if (hw.phy.ops.set_phy_power) hw.phy.ops.set_phy_power(&hw, TRUE);
    hw.mac.ops.get_bus_info(&hw);
    IXGBE_WRITE_REG(&hw, IXGBE_CTRL_EXT, IXGBE_READ_SET(&hw, IXGBE_CTRL_EXT) | IXGBE_CTRL_EXT_DRV_LOAD);
    lost = !anaInTime(&card);
}

/* ixgbe_stop */
void AnathemaIX::hwStop() {
    enabled = false;
    disableIntr();
    hw.mac.ops.reset_hw(&hw);
    hw.adapter_stopped = FALSE;
    hw.mac.ops.stop_adapter(&hw);
    anaPCIQuiet(pci);
    if (hw.mac.type == ixgbe_mac_82599EB) hw.mac.ops.stop_mac_link_on_d3(&hw);
    /* Turn off the laser */
    if (hw.mac.ops.disable_tx_laser) hw.mac.ops.disable_tx_laser(&hw);
    /* reprogram the RAR[0] in case user changed it. */
    ixgbe_set_rar(&hw, 0, hw.mac.addr, 0, IXGBE_RAH_AV);
    updateLinkStatus();
}

/* our interrupt: the wired line at IOKit, messages at the card's PCI side */
void AnathemaIX::irqOn(bool on) {
    if (!irq || on != irqOff) return;
    irqOff = !on;
    if (intrMode != kIntrLegacy) anaPCIMute(pci, !on, &msiControl);
    else if (on) irq->enable();
    else irq->disable();
    if (on) anaStormFrom(&storm);
}

/* Interrupts without end: do without them for a while, tick() looks at the rings. A card that isn't running stays without
 * them until bringUp() starts it again. */
void AnathemaIX::rest(const char *why) {
    irqOn(false);
    if (!enabled) return;
    anaRest(&card);
    if (card.lull == 1) LOG("%s, doing without it for now", why);
    polls = 0;
    timer->setTimeoutMS(ANA_POLL_MS);
}

/* ---- data path */

/* ixgbe_tx_ctx_setup and ixgbe_tx_offload, for IPv4 checksum offload only: returns true when a context descriptor
 * went into slot */
bool AnathemaIX::txContext(const uint8_t *frame, size_t len, UInt32 demand, uint32_t *olinfo, uint32_t slot) {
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

    uint32_t vlan_macip_lens = (maclen << IXGBE_ADVTXD_MACLEN_SHIFT) | iphlen;
    uint32_t type_tucmd_mlhl = IXGBE_ADVTXD_DCMD_DEXT | IXGBE_ADVTXD_DTYP_CTXT | IXGBE_ADVTXD_TUCMD_IPV4;
    bool off = false;
    if (demand & kChecksumIP) {
        *olinfo |= IXGBE_TXD_POPTS_IXSM << 8;
        off = true;
    }
    if (proto == 6) {
        type_tucmd_mlhl |= IXGBE_ADVTXD_TUCMD_L4T_TCP;
        if (demand & kChecksumTCP) { *olinfo |= IXGBE_TXD_POPTS_TXSM << 8; off = true; }
    } else if (proto == 17) {
        type_tucmd_mlhl |= IXGBE_ADVTXD_TUCMD_L4T_UDP;
        if (demand & kChecksumUDP) { *olinfo |= IXGBE_TXD_POPTS_TXSM << 8; off = true; }
    }
    if (!off) return false;

    struct ixgbe_adv_tx_context_desc *ctx = (struct ixgbe_adv_tx_context_desc *)&tx[slot];
    ctx->vlan_macip_lens = htole32(vlan_macip_lens);
    ctx->type_tucmd_mlhl = htole32(type_tucmd_mlhl);
    ctx->seqnum_seed = 0;
    ctx->mss_l4len_idx = 0;
    return true;
}

/* ixgbe_start and ixgbe_encap, one frame at a time: called by the gated output queue, so it runs on the work loop */
UInt32 AnathemaIX::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !linkUp || len > kMaxFrame || len < 14) {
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

    /* Indicate the whole packet as payload when not doing TSO */
    uint32_t olinfo = (uint32_t)len << IXGBE_ADVTXD_PAYLEN_SHIFT;
    uint32_t cmd = IXGBE_ADVTXD_DTYP_DATA | IXGBE_ADVTXD_DCMD_IFCS | IXGBE_ADVTXD_DCMD_DEXT;
    if (txContext(frame, len, demand, &olinfo, prod)) {
        /* the frame stays in the first slot's buffer; the context descriptor took that slot */
        prod = (prod + 1) % kNumTx;
    }

    union ixgbe_adv_tx_desc *d = &tx[prod];
    d->read.buffer_addr = htole64(txBuf.pa + (uint64_t)first * kBufSize);
    d->read.cmd_type_len = htole32(cmd | (uint32_t)len | IXGBE_TXD_CMD_EOP | IXGBE_TXD_CMD_RS);
    d->read.olinfo_status = htole32(olinfo);

    txEop[first] = (int16_t)prod;
    txProd = (prod + 1) % kNumTx;
    __sync_synchronize();
    IXGBE_WRITE_REG(&hw, IXGBE_TDT(0), txProd);
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* ixgbe_txeof */
void AnathemaIX::txeof() {
    while (txCons != txProd) {
        int16_t last = txEop[txCons];
        if (last < 0) break;
        if (!(letoh32(tx[last].wb.status) & IXGBE_TXD_STAT_DD)) break;
        txEop[txCons] = -1;
        txCons = (uint32_t)(last + 1) % kNumTx;
    }
}

/* ixgbe_rxeof and ixgbe_rx_offload */
void AnathemaIX::rxeof() {
    uint32_t done = 0, last = 0, queued = 0, bytes = 0, errs = 0;
    while (done < kNumRx) {
        union ixgbe_adv_rx_desc *d = &rx[rxNext];
        uint32_t staterr = letoh32(d->wb.upper.status_error);
        if (!(staterr & IXGBE_RXD_STAT_DD)) break;
        __sync_synchronize();
        uint32_t len = letoh16(d->wb.upper.length);
        bool eop = (staterr & IXGBE_RXD_STAT_EOP) != 0;
        const uint8_t *data = rxBuf.va + rxNext * kBufSize;

        if (rxDropping || !eop) {   /* a frame over several buffers is longer than we accept */
            rxDropping = !eop;
            errs++;
        } else if ((staterr & IXGBE_RXDADV_ERR_FRAME_ERR_MASK) || len < 14 || len > kMaxFrame) {
            errs++;
        } else {
            mbuf_t m = allocatePacket(len);
            if (m && mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) == 0) {
                uint16_t status = (uint16_t)staterr;
                uint8_t errors = (uint8_t)(staterr >> 24);
                /* IOKit's checksum results here mean IPv4 */
                if (data[12] == 0x08 && data[13] == 0x00) {
                    UInt32 checked = 0, good = 0;
                    if (status & IXGBE_RXD_STAT_IPCS) {
                        checked |= kChecksumIP;
                        if (!(errors & IXGBE_RXD_ERR_IPE)) good |= kChecksumIP;
                    }
                    if (status & IXGBE_RXD_STAT_L4CS) {
                        UInt32 kind = (status & IXGBE_RXD_STAT_UDPCS) ? kChecksumUDP : kChecksumTCP;
                        checked |= kind;
                        if (!(errors & IXGBE_RXD_ERR_TCPE)) good |= kind;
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
        d->read.pkt_addr = htole64(rxBuf.pa + (uint64_t)rxNext * kBufSize);
        d->read.hdr_addr = 0;
        last = rxNext;
        rxNext = (rxNext + 1) % kNumRx;
        done++;
    }
    if (done) {
        __sync_synchronize();
        IXGBE_WRITE_REG(&hw, IXGBE_RDT(0), last);
    }
    if (queued) netif->flushInputQueue();
    if (stats) { stats->inputPackets += queued; stats->inputErrors += errs; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0 (see AnathemaIGC), so count received frames */
    if (queued || errs) ifnet_stat_increment_in(netif->getIfnet(), queued, bytes, errs);
}

/* the card has filled buffers behind the one we wait at, or has none left (its head at its tail) */
bool AnathemaIX::passedBy() {
    bool ahead = IXGBE_READ_REG(&hw, IXGBE_RDH(0)) == IXGBE_READ_REG(&hw, IXGBE_RDT(0));
    for (uint32_t i = 0; i < kNumRx && !ahead; i++) ahead = (letoh32(rx[i].wb.upper.status_error) & IXGBE_RXD_STAT_DD) != 0;
    __sync_synchronize();
    uint32_t i = rxNext;
    return ahead && !(letoh32(rx[i].wb.upper.status_error) & IXGBE_RXD_STAT_DD);
}

/* ixgbe_intr's link and other-cause part (LSC, ECC, over-temperature) */
void AnathemaIX::linkCauses(uint32_t eicr) {
    if (!eicr || !anaBegin(&card, 2000)) return;   /* gone: all ones, and none of it means anything */
    if (eicr & IXGBE_EICR_LSC) {
        IXGBE_WRITE_REG(&hw, IXGBE_EIMC, IXGBE_EIMC_LSC);
        updateLinkStatus();
    }
    if (eicr & IXGBE_EICR_ECC) {
        LOG("CRITICAL: ECC ERROR!! Please Reboot!!");
        IXGBE_WRITE_REG(&hw, IXGBE_EICR, IXGBE_EICR_ECC);
    }
    if (eicr & IXGBE_EICR_TS) {
        LOG("CRITICAL: OVER TEMP!! PHY IS SHUT DOWN!!");
        IXGBE_WRITE_REG(&hw, IXGBE_EICR, IXGBE_EICR_TS);
    }
    /* Pluggable optics-related interrupt */
    if (ixgbe_is_sfp(&hw)) {
        uint32_t modMask, msfMask;
        if (hw.mac.type == ixgbe_mac_X540 || hw.mac.type == ixgbe_mac_X550) {
            modMask = IXGBE_EICR_GPI_SDP2_X540;
            msfMask = IXGBE_EICR_GPI_SDP1_X540;
        } else {
            modMask = IXGBE_EICR_GPI_SDP2;
            msfMask = IXGBE_EICR_GPI_SDP1;
        }
        if (eicr & modMask) {
            IXGBE_WRITE_REG(&hw, IXGBE_EICR, modMask);
            handleMod();
        } else if (hw.phy.media_type != ixgbe_media_type_copper && (eicr & msfMask)) {
            IXGBE_WRITE_REG(&hw, IXGBE_EICR, msfMask);
            handleMsf();
        }
    }
}

/* ixgbe_handle_mod: SFP module interrupts handler (and the module part of ixgbe_config_link) */
void AnathemaIX::handleMod() {
    if (hw.phy.ops.identify_sfp(&hw) == IXGBE_ERR_SFP_NOT_SUPPORTED) {
        LOG("unsupported SFP+ module type was detected");
        return;
    }
    if (hw.mac.ops.setup_sfp(&hw) == IXGBE_ERR_SFP_NOT_SUPPORTED) {
        LOG("setup failure - unsupported SFP+ module type");
        return;
    }
    handleMsf();
}

/* ixgbe_handle_msf: MSF (multispeed fiber) interrupts handler. The media are rebuilt only when another kind of
 * module came in (OpenBSD rebuilds them every time). */
void AnathemaIX::handleMsf() {
    ixgbe_link_speed autoneg = hw.phy.autoneg_advertised;
    bool negotiate = false;
    if (!autoneg && hw.mac.ops.get_link_capabilities &&
        hw.mac.ops.get_link_capabilities(&hw, &autoneg, &negotiate))
        return;
    if (hw.mac.ops.setup_link) hw.mac.ops.setup_link(&hw, autoneg, TRUE);

    if (media && hw.mac.ops.get_supported_physical_layer(&hw) != phyLayer) {
        addMedia();
        if (media && mediumAuto && publishMediumDictionary(media)) {
            setSelectedMedium(mediumAuto);
            setCurrentMedium(mediumAuto);
            hw.phy.autoneg_advertised = 0;
        }
    }
}

/* MSI-X: our own vector, its cause cleared as the message went out. MSI or legacy: read (and so clear) EICR. */
bool AnathemaIX::queueFilter(IOFilterInterruptEventSource *) {
    if (msix()) { anaCame(&storm); return true; }
    uint32_t eicr = IXGBE_READ_REG(&hw, IXGBE_EICR);
    if (eicr == 0 || eicr == 0xFFFFFFFF) return anaNotOurs(&card);   /* a shared line, not ours */
    anaCame(&storm);
    IXGBE_WRITE_REG(&hw, IXGBE_EIMC, 0xFFFFFFFF);
    __sync_fetch_and_or(&pendingEicr, eicr);
    return true;
}

/* ixgbe_queue_intr (and with one vector or no MSI-X, ixgbe_intr / ixgbe_legacy_intr too) */
void AnathemaIX::queueInterrupt(IOInterruptEventSource *, int) {
    uint32_t tx = txCons, rxAt = rxNext;
    if (enabled) { txeof(); rxeof(); }
    if (anaLook(&card) | anaStorm(&storm, tx != txCons || rxAt != rxNext)) { rest("interrupts without end"); return; }
    if (!enabled) return;
    if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);

    if (intrMode == kIntrMSIX1) {
        IXGBE_WRITE_REG(&hw, IXGBE_EIMC, IXGBE_EIMC_OTHER);
        uint32_t eicr = IXGBE_READ_REG(&hw, IXGBE_EICS) & ~IXGBE_EICR_RTX_QUEUE;
        if (eicr) IXGBE_WRITE_REG(&hw, IXGBE_EICR, eicr);
        linkCauses(eicr);
        enableIntr();
    } else if (!msix()) {
        linkCauses(__sync_fetch_and_and(&pendingEicr, 0));
        enableIntr();
    }
    enableQueue();
}

bool AnathemaIX::linkFilter(IOFilterInterruptEventSource *) { anaCame(&storm); return true; }

/* ixgbe_link_intr -> ixgbe_intr, MSI-X part */
void AnathemaIX::linkInterrupt(IOInterruptEventSource *src, int) {
    if (src && anaStorm(&storm, false)) { rest("interrupts without end"); return; }
    /* Pause other interrupts */
    IXGBE_WRITE_REG(&hw, IXGBE_EIMC, IXGBE_EIMC_OTHER);
    /* First get the cause; be sure the queue bits are not cleared; clear with a write */
    uint32_t eicr = IXGBE_READ_REG(&hw, IXGBE_EICS) & ~IXGBE_EICR_RTX_QUEUE;
    IXGBE_WRITE_REG(&hw, IXGBE_EICR, eicr);
    if (enabled) linkCauses(eicr);
    enableIntr();
}

/* once a second: link changes and anything a lost interrupt left behind (ixgbe_watchdog's place) */
void AnathemaIX::tick(IOTimerEventSource *src) {
    if (!up) return;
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
        lost = true;
        if (linkUp) { linkUp = false; setLinkStatus(kIONetworkLinkValid); }
    }
    /* it was without power: its addresses are written back, and the next try is now */
    if (!asleep && anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, enabled && !irqOff)) card.next = 0;
    if (!enabled) {
        if (anaAgain(&card)) bringUp();
        return;
    }
    anaFine(&card);
    updateLinkStatus();
    /* As if its interrupt had come: a message that got lost leaves its cause latched and its vector masked, and then the
     * card never sends another. */
    if (intrMode == kIntrMSI) queueFilter(irq);
    if (intrMode == kIntrMSIX2) linkInterrupt(NULL, 0);
    queueInterrupt(irq, 0);
    if (anaHole(&hole, rxNext, passedBy())) {
        LOG("receive reports got lost at buffer %u: chip reset", rxNext);
        if (stats) stats->inputErrors++;
        bringUp();
    }
    /* What the chip itself has sent (TDH), not what it reported: only some frames ask for a report, so after a quiet moment
     * the ring holds frames that left long ago. If it is full of those, a report got lost. A transmitter that pause frames hold back is no reason for a reset. */
    uint32_t sent = IXGBE_READ_REG(&hw, IXGBE_TDH(0));
    if (txWatch.stalled(sent != txProd || txFree() < kTxDescPerPacket, sent, !linkUp || (IXGBE_READ_REG(&hw, IXGBE_TFCS) & IXGBE_TFCS_TXOFF))) {
        LOG("watchdog: nothing sent for %d s, head %u tail %u TDH %u TDT %u: chip reset", ANA_TX_TIMEOUT, txProd, txCons,
            IXGBE_READ_REG(&hw, IXGBE_TDH(0)), IXGBE_READ_REG(&hw, IXGBE_TDT(0)));
        if (stats) stats->outputErrors++;
        bringUp();
    }
    if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- IOKit glue */

bool AnathemaIX::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaIX::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaIX::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/* ixgbe_allocate_msix / ixgbe_allocate_legacy: MSI-X with a queue vector and a link vector, else one MSI-X vector
 * for both, else MSI, else the legacy line */
bool AnathemaIX::setupInterrupts(IOService *provider) {
    intrMode = kIntrLegacy;
    UInt32 want = 0, nvec = 1;
    if (pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 2, 2) == kIOReturnSuccess) {
        want = kIOInterruptTypePCIMessagedX; nvec = 2;
    } else if (pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 1, 1) == kIOReturnSuccess) {
        want = kIOInterruptTypePCIMessagedX;
    } else if (pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess) {
        want = kIOInterruptTypePCIMessaged;
    }
    int index[2] = {0, -1}, found = 0, type = 0;
    for (int i = 0; want && found < (int)nvec && pci->getInterruptType(i, &type) == kIOReturnSuccess; i++)
        if (type & want) index[found++] = i;
    if (want == kIOInterruptTypePCIMessagedX && found >= 1) intrMode = found == 2 ? kIntrMSIX2 : kIntrMSIX1;
    else if (want == kIOInterruptTypePCIMessaged && found == 1) intrMode = kIntrMSI;
    else index[0] = 0;

    irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaIX::queueInterrupt),
        OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaIX::queueFilter),
        provider, index[0]);
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) return false;
    if (intrMode == kIntrMSIX2) {
        linkIrq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaIX::linkInterrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaIX::linkFilter),
            provider, index[1]);
        if (!linkIrq || workLoop->addEventSource(linkIrq) != kIOReturnSuccess) return false;
        linkIrq->enable();
    }
    irq->enable();
    anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */
    return true;
}

void AnathemaIX::addMedium(IOMediumType type, ixgbe_link_speed speed, ixgbe_link_speed advertise) {
    uint64_t bps = speed == IXGBE_LINK_SPEED_10GB_FULL ? 10000000000ULL : speed == IXGBE_LINK_SPEED_5GB_FULL ?
        5000000000ULL : speed == IXGBE_LINK_SPEED_2_5GB_FULL ? 2500000000ULL : speed == IXGBE_LINK_SPEED_1GB_FULL ?
        1000000000ULL : speed == IXGBE_LINK_SPEED_100_FULL ? 100000000ULL : 0;
    if (mediaCount == kMaxMedia) return;
    if (speed) type |= kIOMediumOptionFullDuplex;
    IONetworkMedium *m = IONetworkMedium::medium(type, bps);
    if (!m) return;
    IONetworkMedium::addMedium(media, m);
    mediaList[mediaCount++] = {m, speed, advertise};   /* the dictionary holds the reference */
    if (!speed) mediumAuto = m;
    m->release();
}

/* ixgbe_add_media_types. The X540/X550 copper PHYs keep the list this driver always offered them (a fixed choice
 * is still negotiated, with only that speed offered); the 82599's follow the physical layer of its PHY or SFP+
 * module, with ixgbe_media_change's advertisement for each. */
void AnathemaIX::addMedia() {
    const ixgbe_link_speed s100 = IXGBE_LINK_SPEED_100_FULL, s1g = IXGBE_LINK_SPEED_1GB_FULL,
        s2g5 = IXGBE_LINK_SPEED_2_5GB_FULL, s5g = IXGBE_LINK_SPEED_5GB_FULL, s10g = IXGBE_LINK_SPEED_10GB_FULL;
    OSSafeReleaseNULL(media);
    mediaCount = 0;
    mediumAuto = NULL;
    phyLayer = hw.mac.ops.get_supported_physical_layer(&hw);
    media = OSDictionary::withCapacity(kMaxMedia);
    if (!media) return;
    addMedium(kIOMediumEthernetAuto, 0, 0);
    if (hw.mac.type == ixgbe_mac_X540 || hw.mac.type == ixgbe_mac_X550) {
        bool nbaseT = hw.mac.type == ixgbe_mac_X550;
        addMedium(kIOMediumEthernet100BaseTX, s100, s100);
        addMedium(kIOMediumEthernet1000BaseT, s1g, s1g);
        if (nbaseT) addMedium(kIOMediumEthernet2500BaseT, s2g5, s2g5);
        if (nbaseT) addMedium(kIOMediumEthernet5000BaseT, s5g, s5g);
        addMedium(kIOMediumEthernet10GBaseT, s10g, s10g);
        return;
    }
    uint64_t layer = phyLayer;
    bool msf = hw.phy.multispeed_fiber;
    if (layer & IXGBE_PHYSICAL_LAYER_10GBASE_T) addMedium(kIOMediumEthernet10GBaseT, s10g, s100 | s1g | s10g);
    if (layer & IXGBE_PHYSICAL_LAYER_1000BASE_T) addMedium(kIOMediumEthernet1000BaseT, s1g, s100 | s1g);
    if (layer & IXGBE_PHYSICAL_LAYER_100BASE_TX) addMedium(kIOMediumEthernet100BaseTX, s100, s100);
    if (layer & (IXGBE_PHYSICAL_LAYER_SFP_PLUS_CU | IXGBE_PHYSICAL_LAYER_SFP_ACTIVE_DA))
        addMedium(IFM_ETHER | IFM_10G_CR1, s10g, s10g);   /* OpenBSD's IFM_10G_SFP_CU: twinax */
    if (layer & IXGBE_PHYSICAL_LAYER_10GBASE_LR) {
        addMedium(kIOMediumEthernet10GBaseLR, s10g, s1g | s10g);
        if (msf) addMedium(kIOMediumEthernet1000BaseLX, s1g, s1g);
    }
    if (layer & IXGBE_PHYSICAL_LAYER_10GBASE_SR) {
        addMedium(kIOMediumEthernet10GBaseSR, s10g, s1g | s10g);
        if (msf) addMedium(kIOMediumEthernet1000BaseSX, s1g, s1g);
    } else if (layer & IXGBE_PHYSICAL_LAYER_1000BASE_SX) {
        addMedium(kIOMediumEthernet1000BaseSX, s1g, s1g);
    }
    if (layer & IXGBE_PHYSICAL_LAYER_10GBASE_CX4) addMedium(kIOMediumEthernet10GBaseCX4, s10g, s1g | s10g);
    if (layer & IXGBE_PHYSICAL_LAYER_10GBASE_KR) addMedium(IFM_ETHER | IFM_10G_KR, s10g, s1g | s10g);
    if (layer & IXGBE_PHYSICAL_LAYER_10GBASE_KX4) addMedium(IFM_ETHER | IFM_10G_KX4, s10g, s1g | s10g);
    if (layer & IXGBE_PHYSICAL_LAYER_1000BASE_KX) addMedium(IFM_ETHER | IFM_1000_KX, s1g, s1g);
}

/* ixgbe_attach */
bool AnathemaIX::start(IOService *provider) {
    int32_t error;
    uint16_t csum;
    if (anxOff("ix")) return false;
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

    if (pci->hasPCIPowerManagement(kPCIPMCD3Support)) pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map BAR0"); goto fail; }

    /* ixgbe_identify_hardware */
    bzero(&hw, sizeof(hw));
    hw.hw_addr = (uint8_t *)map->getVirtualAddress();
    hw.back = pci;
    hw.card = &card;
    card.alive = (volatile uint32_t *)(hw.hw_addr + IXGBE_STATUS);
    if (!anaBegin(&card, 5000)) { LOG("the card does not answer"); goto fail; }
    hw.vendor_id = pci->configRead16(kIOPCIConfigVendorID);
    hw.device_id = dev;
    hw.revision_id = pci->configRead8(kIOPCIConfigRevisionID);
    hw.subsystem_vendor_id = pci->configRead16(kIOPCIConfigSubSystemVendorID);
    hw.subsystem_device_id = pci->configRead16(kIOPCIConfigSubSystemID);
    ixgbe_set_mac_type(&hw);
    hw.phy.smart_speed = ixgbe_smart_speed_on;

    /* Initialize the shared code */
    if (ixgbe_init_shared_code(&hw)) { LOG("unable to initialize the shared code"); goto fail; }

    /* Make sure we have a good EEPROM before we read from it */
    if (hw.eeprom.ops.validate_checksum(&hw, &csum) < 0) { LOG("the EEPROM checksum is not valid"); goto fail; }

    error = ixgbe_init_hw(&hw);
    if (error == IXGBE_ERR_SFP_NOT_SUPPORTED) {   /* the module's first byte can be wrong once (cut off while it was read, or not awake yet): read it again */
        IOSleep(100);
        hw.phy.type = ixgbe_phy_unknown;          /* else it is not looked at any more */
        error = ixgbe_init_hw(&hw);
    }
    if (error == IXGBE_ERR_EEPROM_VERSION) {
        LOG("this device is a pre-production adapter/LOM");
    } else if (error && error != IXGBE_ERR_SFP_NOT_PRESENT && error != IXGBE_ERR_SFP_NOT_SUPPORTED) {
        LOG("hardware initialization failure (%d)", error);
        goto fail;
    }
    {
        const uint8_t *a = hw.mac.addr;
        if ((a[0] & 1) || !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5])) { LOG("invalid MAC address"); goto fail; }
    }
    maxFrameSize = ETHER_MAX_LEN;     /* no jumbo frames: the buffers are 2 KB */

    if (!allocDma(txRing, kNumTx * sizeof(union ixgbe_adv_tx_desc)) ||
        !allocDma(rxRing, kNumRx * sizeof(union ixgbe_adv_rx_desc)) ||
        !allocDma(txBuf, kNumTx * kBufSize) || !allocDma(rxBuf, kNumRx * kBufSize)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    tx = (union ixgbe_adv_tx_desc *)txRing.va;
    rx = (union ixgbe_adv_rx_desc *)rxRing.va;

    /* the 82599's reset leaves the last owner's ring addresses in: ours first, then the interrupt (shared/pci_quiet.h) */
    IXGBE_WRITE_REG(&hw, IXGBE_TDBAL(0), (uint32_t)txRing.pa);
    IXGBE_WRITE_REG(&hw, IXGBE_TDBAH(0), (uint32_t)(txRing.pa >> 32));
    IXGBE_WRITE_REG(&hw, IXGBE_RDBAL(0), (uint32_t)rxRing.pa);
    IXGBE_WRITE_REG(&hw, IXGBE_RDBAH(0), (uint32_t)(rxRing.pa >> 32));
    if (!setupInterrupts(provider)) { LOG("cannot register the interrupts"); goto fail; }
    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaIX::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    /* Enable the optics for 82599 SFP+ fiber */
    if (hw.mac.ops.enable_tx_laser) hw.mac.ops.enable_tx_laser(&hw);

    /* Enable power to the phy */
    if (hw.phy.ops.set_phy_power) hw.phy.ops.set_phy_power(&hw, TRUE);

    addMedia();
    if (!media || !mediumAuto || !publishMediumDictionary(media)) { LOG("cannot publish the media"); goto fail; }
    setSelectedMedium(mediumAuto);
    setCurrentMedium(mediumAuto);

    /* Get the PCI-E bus info and determine LAN ID */
    hw.mac.ops.get_bus_info(&hw);

    /* let hardware know driver is loaded */
    IXGBE_WRITE_REG(&hw, IXGBE_CTRL_EXT, IXGBE_READ_SET(&hw, IXGBE_CTRL_EXT) | IXGBE_CTRL_EXT_DRV_LOAD);

    queue = getOutputQueue();
    if (!queue) { LOG("no output queue"); goto fail; }
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    if (ixgbe_is_sfp(&hw))
        LOG("SFP+ module: sfp type %d, phy type %d, %s", hw.phy.sfp_type, hw.phy.type,
            hw.phy.multispeed_fiber ? "dual rate 10G/1G" : "single rate");
    else if (hw.mac.type == ixgbe_mac_82599EB && hw.phy.media_type == ixgbe_media_type_fiber)
        LOG("SFP+ cage: no supported module (sfp type %d)", hw.phy.sfp_type);
    LOG("%s (8086:%04x rev %u), MAC %02x:%02x:%02x:%02x:%02x:%02x, PHY id %08x, %s", model, dev, hw.revision_id,
        hw.mac.addr[0], hw.mac.addr[1], hw.mac.addr[2], hw.mac.addr[3], hw.mac.addr[4], hw.mac.addr[5], hw.phy.id,
        intrMode == kIntrMSIX2 ? "MSI-X (queue and link vectors)" : intrMode == kIntrMSIX1 ? "MSI-X (one vector)" :
        intrMode == kIntrMSI ? "MSI" : "legacy interrupt");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaIX::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    up = false;
    if (hw.hw_addr && enabled) { anaBegin(&card, 2000); hwStop(); }
    if (hw.hw_addr) {   /* let hardware know driver is unloaded */
        IXGBE_WRITE_REG(&hw, IXGBE_CTRL_EXT, IXGBE_READ_SET(&hw, IXGBE_CTRL_EXT) & ~IXGBE_CTRL_EXT_DRV_LOAD);
    }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    irqOn(true);             /* the next driver finds the card's messages as we did */
    if (linkIrq) { linkIrq->disable(); workLoop->removeEventSource(linkIrq); linkIrq->release(); linkIrq = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaIX");
    if (pci) pci->close(this);
    hw.hw_addr = NULL;
    super::stop(provider);
}

void AnathemaIX::free() {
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

bool AnathemaIX::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaIX::enable(IONetworkInterface *) {
    if (up) return kIOReturnSuccess;
    up = true;
    bringUp();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaIX::disable(IONetworkInterface *) {
    if (!up) return kIOReturnSuccess;
    up = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    anaBegin(&card, 2000);
    hwStop();
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again.
 */
IOReturn AnathemaIX::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

IOReturn AnathemaIX::setPowerState(unsigned long state, IOService *) {
    anaPCIBackForget(&back);
    if (state && asleep) {
        pci->setMemoryEnable(true);
        lost = true;   /* hwInit wakes the chip: here stop() may run beside us, when the card is pulled out */
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    asleep = state == 0;
    return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaIX::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaIX::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, hw.mac.addr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaIX::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(hw.mac.addr, addr->bytes, ETHER_ADDR_LEN);
    ixgbe_set_rar(&hw, 0, hw.mac.addr, 0, IXGBE_RAH_AV);
    return kIOReturnSuccess;
}

IOReturn AnathemaIX::setPromiscuousMode(bool active) {
    promisc = active;
    if (enabled) iff();
    return kIOReturnSuccess;
}

IOReturn AnathemaIX::setMulticastMode(bool active) {
    if (!active) { mcCount = 0; allMulti = false; if (enabled) iff(); }
    return kIOReturnSuccess;
}

IOReturn AnathemaIX::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    allMulti = count > MAX_NUM_MULTICAST_ADDRESSES;
    mcCount = allMulti ? 0 : count;
    for (UInt32 i = 0; i < mcCount; i++)
        memcpy(&mta[i * IXGBE_ETH_LENGTH_OF_ADDRESS], addrs[i].bytes, IXGBE_ETH_LENGTH_OF_ADDRESS);
    if (enabled) iff();
    return kIOReturnSuccess;
}

IOReturn AnathemaIX::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
    return kIOReturnSuccess;
}

/* ixgbe_media_change: auto offers everything the PHY or module can do; another choice advertises what
 * mediaList says for it */
IOReturn AnathemaIX::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    ixgbe_link_speed speed = 0;
    for (int i = 0; i < mediaCount; i++)
        if (mediaList[i].medium == medium) speed = mediaList[i].advertise;
    if (hw.phy.media_type == ixgbe_media_type_backplane && speed) return kIOReturnUnsupported;
    hw.phy.autoneg_advertised = speed;   /* 0: configLink asks the PHY or module for its capabilities */
    setSelectedMedium(medium);
    if (enabled && anaBegin(&card, 2000)) {
        hw.mac.autotry_restart = TRUE;
        configLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaIX::newVendorString() const { return OSString::withCString("Intel"); }
const OSString *AnathemaIX::newModelString() const { return OSString::withCString(model ? model : "Ethernet"); }
