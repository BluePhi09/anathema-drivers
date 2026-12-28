/* AnathemaEM: a macOS driver for Intel's gigabit Ethernet controllers, ported from OpenBSD's em(4): the I210, I211,
 * I350 and 82576, the chipset (PCH) LAN of the 82577/82578, 82579, I217, I218 and I219, the 82574L and the 82540EM.
 * The hardware code (em/if_em_hw.c) is OpenBSD's shared code, compiled as it is apart from the changes marked in it;
 * this file is the IOKit side, written after OpenBSD's if_em.c (revision 1.389), whose attach, hardware init,
 * transmit and receive unit setup, MSI-X queue mapping, interrupt, link, filter, ring flush and watchdog routines it
 * follows for em_82540, em_82574, em_82576, em_i350, em_i210 (which also covers the I211) and em_pchlan to
 * em_pch_ptp. Functions carried over keep their OpenBSD names in the comments above them.
 *
 * $OpenBSD: if_em.c,v 1.389 2026/12/07 20:13:43 jan Exp $
 *
 * Copyright (c) 2001-2003, Intel Corporation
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
 * - only copper parts are matched (the shared code also drives the rest of the em family, and the fibre/SerDes/SGMII
 *   variants of these)
 * - one transmit and one receive queue. On the I210, I350 and 82576 one MSI-X vector for the queue pair and link
 *   events (OpenBSD: a vector for the queue and one for the link, and only with em_enable_msix, which is off by
 *   default there); every other part takes MSI as OpenBSD does, or the legacy line
 * - frames are copied through preallocated, physically contiguous 2 KB buffers instead of mapping mbufs for DMA,
 *   so no frame is longer than 2 KB (no jumbo frames)
 * - status (RS) is asked for on every 32nd frame, on the last frame before the doorbell and when the ring runs low,
 *   not on every frame
 * - no TSO, VLAN tag offload or smart speed (which OpenBSD runs only for the IGP PHYs of the 82541/82547). Checksum
 *   offload: IPv4 header, TCP and UDP on the I210/I350/82576 (advanced context descriptors), TCP and UDP over IPv4 on
 *   the others (legacy context descriptors), received IPv4 checksums on all
 * - the link is also polled once a second, since nothing on macOS polls it the way ifconfig does on OpenBSD
 * - em_kstat_read's error and collision counters go into the IOEthernetStats of the interface */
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
#include <IOKit/network/IOEthernetStats.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>

extern "C" {
#include "if_em.h"
}

#define LOG(fmt, ...) IOLog("AnathemaEM: " fmt "\n", ##__VA_ARGS__)
#define LOGNEW(fmt, ...) do { if (!card.pause) LOG(fmt, ##__VA_ARGS__); } while (0)   /* not again at every try */

enum { kNumTx = 256, kNumRx = 512, kBufSize = 2048, kMaxFrame = 1522, kTxDescPerPacket = 2,
       kTxRsEvery = 32, kTxRsLowFree = 64, kTxKickEvery = 32 };

struct DevId { uint16_t id; const char *name; };
static const DevId kDevices[] = {
    /* em_i210 */
    {E1000_DEV_ID_I210_COPPER, "I210"}, {E1000_DEV_ID_I210_COPPER_OEM1, "I210 (OEM)"},
    {E1000_DEV_ID_I210_COPPER_IT, "I210-IT"}, {E1000_DEV_ID_I210_COPPER_FLASHLESS, "I210 (flashless)"},
    {E1000_DEV_ID_I211_COPPER, "I211"},
    /* em_i350, em_82576 */
    {E1000_DEV_ID_I350_COPPER, "I350"},
    {E1000_DEV_ID_82576, "82576"}, {E1000_DEV_ID_82576_QUAD_COPPER, "82576 (quad copper)"},
    {E1000_DEV_ID_82576_QUAD_CU_ET2, "82576 (quad copper ET2)"}, {E1000_DEV_ID_82576_NS, "82576NS"},
    /* em_82540, em_82545, em_82574 */
    {E1000_DEV_ID_82540EM, "82540EM"},
    {E1000_DEV_ID_82545EM_COPPER, "82545EM"},
    {E1000_DEV_ID_82574L, "82574L"}, {E1000_DEV_ID_82574LA, "82574LA"},
    /* em_pchlan (Ibex Peak), em_pch2lan (Cougar/Panther Point) */
    {E1000_DEV_ID_PCH_M_HV_LM, "82577LM"}, {E1000_DEV_ID_PCH_M_HV_LC, "82577LC"},
    {E1000_DEV_ID_PCH_D_HV_DM, "82578DM"}, {E1000_DEV_ID_PCH_D_HV_DC, "82578DC"},
    {E1000_DEV_ID_PCH2_LV_LM, "82579LM"}, {E1000_DEV_ID_PCH2_LV_V, "82579V"},
    /* em_pch_lpt (Lynx Point, Wildcat Point) */
    {E1000_DEV_ID_PCH_LPT_I217_LM, "I217-LM"}, {E1000_DEV_ID_PCH_LPT_I217_V, "I217-V"},
    {E1000_DEV_ID_PCH_LPTLP_I218_LM, "I218-LM"}, {E1000_DEV_ID_PCH_LPTLP_I218_V, "I218-V"},
    {E1000_DEV_ID_PCH_I218_LM2, "I218-LM"}, {E1000_DEV_ID_PCH_I218_V2, "I218-V"},
    {E1000_DEV_ID_PCH_I218_LM3, "I218-LM"}, {E1000_DEV_ID_PCH_I218_V3, "I218-V"},
    /* em_pch_spt (Sunrise Point, Lewisburg, and two Comet Point IDs the shared code counts here) */
    {E1000_DEV_ID_PCH_SPT_I219_LM, "I219-LM"}, {E1000_DEV_ID_PCH_SPT_I219_V, "I219-V"},
    {E1000_DEV_ID_PCH_SPT_I219_LM2, "I219-LM"}, {E1000_DEV_ID_PCH_SPT_I219_V2, "I219-V"},
    {E1000_DEV_ID_PCH_LBG_I219_LM3, "I219-LM"}, {E1000_DEV_ID_PCH_SPT_I219_LM4, "I219-LM"},
    {E1000_DEV_ID_PCH_SPT_I219_V4, "I219-V"}, {E1000_DEV_ID_PCH_SPT_I219_LM5, "I219-LM"},
    {E1000_DEV_ID_PCH_SPT_I219_V5, "I219-V"},
    {E1000_DEV_ID_PCH_CMP_I219_LM12, "I219-LM"}, {E1000_DEV_ID_PCH_CMP_I219_V12, "I219-V"},
    /* em_pch_cnp (Cannon Point, Ice Point, Comet Point) */
    {E1000_DEV_ID_PCH_CNP_I219_LM6, "I219-LM"}, {E1000_DEV_ID_PCH_CNP_I219_V6, "I219-V"},
    {E1000_DEV_ID_PCH_CNP_I219_LM7, "I219-LM"}, {E1000_DEV_ID_PCH_CNP_I219_V7, "I219-V"},
    {E1000_DEV_ID_PCH_ICP_I219_LM8, "I219-LM"}, {E1000_DEV_ID_PCH_ICP_I219_V8, "I219-V"},
    {E1000_DEV_ID_PCH_ICP_I219_LM9, "I219-LM"}, {E1000_DEV_ID_PCH_ICP_I219_V9, "I219-V"},
    {E1000_DEV_ID_PCH_CMP_I219_LM10, "I219-LM"}, {E1000_DEV_ID_PCH_CMP_I219_V10, "I219-V"},
    {E1000_DEV_ID_PCH_CMP_I219_LM11, "I219-LM"}, {E1000_DEV_ID_PCH_CMP_I219_V11, "I219-V"},
    /* em_pch_tgp (Tiger Point) */
    {E1000_DEV_ID_PCH_TGP_I219_LM13, "I219-LM"}, {E1000_DEV_ID_PCH_TGP_I219_V13, "I219-V"},
    {E1000_DEV_ID_PCH_TGP_I219_LM14, "I219-LM"}, {E1000_DEV_ID_PCH_TGP_I219_V14, "I219-V"},
    {E1000_DEV_ID_PCH_TGP_I219_LM15, "I219-LM"}, {E1000_DEV_ID_PCH_TGP_I219_V15, "I219-V"},
    /* em_pch_adp (Alder Point, Raptor Point) */
    {E1000_DEV_ID_PCH_ADP_I219_LM16, "I219-LM"}, {E1000_DEV_ID_PCH_ADP_I219_V16, "I219-V"},
    {E1000_DEV_ID_PCH_ADP_I219_LM17, "I219-LM"}, {E1000_DEV_ID_PCH_ADP_I219_V17, "I219-V"},
    {E1000_DEV_ID_PCH_RPL_I219_LM22, "I219-LM"}, {E1000_DEV_ID_PCH_RPL_I219_V22, "I219-V"},
    {E1000_DEV_ID_PCH_RPL_I219_LM23, "I219-LM"}, {E1000_DEV_ID_PCH_RPL_I219_V23, "I219-V"},
    /* em_pch_mtp (Meteor Point, Lunar Lake, Arrow Lake) */
    {E1000_DEV_ID_PCH_MTP_I219_LM18, "I219-LM"}, {E1000_DEV_ID_PCH_MTP_I219_V18, "I219-V"},
    {E1000_DEV_ID_PCH_MTP_I219_LM19, "I219-LM"}, {E1000_DEV_ID_PCH_MTP_I219_V19, "I219-V"},
    {E1000_DEV_ID_PCH_LNP_I219_LM20, "I219-LM"}, {E1000_DEV_ID_PCH_LNP_I219_V20, "I219-V"},
    {E1000_DEV_ID_PCH_LNP_I219_LM21, "I219-LM"}, {E1000_DEV_ID_PCH_LNP_I219_V21, "I219-V"},
    {E1000_DEV_ID_PCH_ARL_I219_LM24, "I219-LM"}, {E1000_DEV_ID_PCH_ARL_I219_V24, "I219-V"},
    /* em_pch_ptp (Panther Point, Wildcat Lake) */
    {E1000_DEV_ID_PCH_PTP_I219_LM25, "I219-LM"}, {E1000_DEV_ID_PCH_PTP_I219_V25, "I219-V"},
    {E1000_DEV_ID_PCH_WCL_I219_LM27, "I219-LM"}, {E1000_DEV_ID_PCH_WCL_I219_V27, "I219-V"},
};

/* the PHY semaphore of each LAN function (em_attach) */
static const uint16_t kSwfwPhy[4] = { E1000_SWFW_PHY0_SM, E1000_SWFW_PHY1_SM, E1000_SWFW_PHY2_SM, E1000_SWFW_PHY3_SM };

/* the 82575 family, whose queues have enable bits and whose interrupts can be MSI-X (if_em.c's per-chip lists) */
static bool igbFamily(em_mac_type t) {
    return t == em_82575 || t == em_82576 || t == em_82580 || t == em_i210 || t == em_i350;
}

/* em_encap and em_setup_interface: advanced transmit descriptors (em_tx_ctx_setup) from the 82575 up to the I210 */
static bool advancedTx(em_mac_type t) { return t >= em_82575 && t <= em_i210; }

/* PCI Express Link Control (OpenBSD's pcireg.h), for em_disable_aspm */
enum { kPcieLinkControl = 0x10, kPcieAspmL0s = 0x0001, kPcieAspmL1 = 0x0002 };

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

enum IntrMode { kIntrMSIX, kIntrMSI, kIntrLegacy };

/* em_transmit_checksum_setup's active_checksum_context */
enum { OFFLOAD_NONE, OFFLOAD_TCP_IP, OFFLOAD_UDP_IP };

class AnathemaEM : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaEM)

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
        if (pci && keepsMaster() && (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart)) anaPCIQuiet(pci);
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
    IOMemoryMap *map, *flashMap;
    struct em_softc sc;       /* the part of OpenBSD's softc the shared code reads: hw, the queue list */
    struct em_queue que0;
    struct em_osdep osdep;
    const char *model;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOInterruptEventSource *kick;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    IOEthernetStats *estats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    DmaBlock txRing, rxRing, txBuf, rxBuf;
    struct em_tx_desc *tx;
    struct em_rx_desc *rx;
    int16_t txEop[kNumTx];   /* per first descriptor of a frame: its last descriptor, else -1 */
    bool txRs[kNumTx];       /* per first descriptor of a frame: its last descriptor asks for status (RS) */
    uint32_t txProd, txCons, txSinceRs, txKicked, txLastFirst, rxNext;
    uint32_t txdCmd;         /* que->tx.sc_txd_cmd */
    int activeCsum;          /* que->tx.active_checksum_context */
    uint32_t activeIphlen;   /* the IP header length that context was made for */
    bool kickPending, rxDropping;
    uint8_t rxAsm[kBufSize];   /* a frame spread over several descriptors, gathered (que->rx.fmp) */
    uint32_t rxAsmLen;
    AnaTxWatch txWatch;      /* in place of ifp->if_timer */
    AnaCard card;            /* is it there, how long may a call wait for it */
    struct AnaHole hole;
    uint32_t oddDown;        /* seconds without a link since the card read nonsense */
    AnaPCIBack back;         /* its configuration space, for when it comes back without */

    uint8_t enaddr[ETHER_ADDR_LEN];   /* sc_ac.ac_enaddr: the address in use, maybe set by the user */
    uint8_t mta[ETHER_ADDR_LEN * MAX_NUM_MULTICAST_ADDRESSES];
    uint32_t mcCount;
    bool up;                 /* the interface is up; enabled: and the chip runs */
    bool sleepsD3, attached; /* attached: start() is through and stop() has not begun */
    bool inD3() const { return asleep && sleepsD3; }   /* no register answers */
    bool enabled, promisc, allMulti;
    bool msiAllowed;         /* em_attach's PCI_FLAGS_MSI_ENABLED */
    struct AnaStorm storm;
    bool irqOff;             /* a line that somebody holds, or messages without end: ours is off, see rest() */
    uint16_t msiControl;
    uint32_t polls;          /* looks at the rings while the line is off, see shared/net_card.h */
    bool legacyIrq;          /* sc->legacy_irq */
    IntrMode intrMode;
    int intrIndex;
    volatile uint32_t pendingIcr;
    uint32_t watchdogEvents;

    bool linkActive;
    uint16_t linkSpeed, linkDuplex;

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    void chooseInterrupt();
    bool registerInterrupt(IOService *provider);

    void legacyIrqQuirkSpt();
    void disableAspm();
    void flushTxRing();
    void flushRxRing();
    void flushDescRings();
    /*
     * The I219 (Sunrise Point and later) must be able to transfer until its reset is done: rings that aren't empty then
     * hang the MAC until a PCI reset. So it keeps bus mastering from start() on, as OpenBSD does, and loses it only in
     * stop(), at shutdown and at restart. The price: a receive ring the previous system left on writes until our reset.
     */
    bool keepsMaster() const { return sc.hw.mac_type >= em_pch_spt; }
    int hardwareInit();
    void initTransmitUnit();
    void initReceiveUnit();
    void setupQueuesMsix();
    void enableIntr();
    void disableIntr();
    void iff();
    void updateLinkStatus();
    void readCounters();
    bool holdsRings();
    uint32_t rxCtrl;           /* RCTL as set up, without the promiscuous bits */
    bool listens();
    void irqOn(bool on);
    void rest(const char *why);
    void cardLost();
    void watchdog();
    bool hwInit();
    void bringUp();
    void hwStop();

    uint32_t txFree() const { return (txCons + kNumTx - txProd - 1) % kNumTx; }
    bool txCtxSetup(const uint8_t *frame, size_t len, UInt32 demand, uint32_t *olinfo, uint32_t slot);
    uint32_t txChecksumSetup(const uint8_t *frame, size_t len, UInt32 demand, uint32_t slot, uint32_t *txdUpper,
                             uint32_t *txdLower);
    void kickTx(IOInterruptEventSource *src, int count);
    void txeof();
    void receiveChecksum(uint8_t status, uint8_t errors, const uint8_t *data, uint32_t len, mbuf_t m);
    void rxeof();
    bool passedBy();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaEM, IOEthernetController)

/* ---- what the shared code calls back into (if_em.c and if_em_soc.c in OpenBSD) */

static IOPCIDevice *pciOf(struct em_hw *hw) {
    return (IOPCIDevice *)((struct em_osdep *)hw->back)->dev;
}

/* em_write_pci_cfg */
extern "C" void em_write_pci_cfg(struct em_hw *hw, uint32_t reg, uint16_t *value) {
    pciOf(hw)->configWrite16((UInt8)reg, *value);
}

/* em_read_pci_cfg */
extern "C" void em_read_pci_cfg(struct em_hw *hw, uint32_t reg, uint16_t *value) {
    *value = pciOf(hw)->configRead16((UInt8)reg);
}

/* em_pci_set_mwi */
extern "C" void em_pci_set_mwi(struct em_hw *hw) {
    pciOf(hw)->configWrite16(kIOPCIConfigCommand, hw->pci_cmd_word | CMD_MEM_WRT_INVALIDATE);
}

/* em_pci_clear_mwi */
extern "C" void em_pci_clear_mwi(struct em_hw *hw) {
    pciOf(hw)->configWrite16(kIOPCIConfigCommand, hw->pci_cmd_word & ~CMD_MEM_WRT_INVALIDATE);
}

/* em_read_pcie_cap_reg: unsupported in OpenBSD too */
extern "C" int32_t em_read_pcie_cap_reg(struct em_hw *, uint32_t, uint16_t *) { return -E1000_NOT_IMPLEMENTED; }

/* the EP80579's GCU (if_em_soc.c): no such part is matched here */
extern "C" int gcu_miibus_readreg(struct em_hw *, int, int) { return 0; }
extern "C" void gcu_miibus_writereg(struct em_hw *, int, int, int) {}

/* ---- DMA memory */

bool AnathemaEM::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB; the rings' 128-byte alignment comes with page alignment. 27.3 has been seen to ignore the
     * physical mask for one-page contiguous buffers, so ask for two pages at least */
    size_t alloc = bytes < 2 * PAGE_SIZE ? 2 * PAGE_SIZE : bytes;
    b.md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous, alloc, 0x00000000FFFFF000ULL);
    if (!b.md || b.md->prepare() != kIOReturnSuccess) return false;
    b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
    if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess) return false;
    UInt64 offset = 0;
    IODMACommand::Segment64 seg;
    UInt32 n = 1;
    if (b.cmd->gen64IOVMSegments(&offset, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < alloc) return false;
    b.va = (uint8_t *)b.md->getBytesNoCopy();
    b.pa = seg.fIOVMAddr;
    if (b.pa + alloc > 0x100000000ULL) return false;
    bzero(b.va, alloc);
    return true;
}

void AnathemaEM::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* ---- hardware setup, after OpenBSD */

/* em_legacy_irq_quirk_spt: Sunrise Point and later need their side clock ungated for the legacy interrupt line */
void AnathemaEM::legacyIrqQuirkSpt() {
    struct em_hw *hw = &sc.hw;
    if (hw->mac_type < em_pch_spt || !legacyIrq) return;
    EM_WRITE_REG(hw, E1000_FEXTNVM7, EM_READ_SET(hw, E1000_FEXTNVM7) | E1000_FEXTNVM7_SIDE_CLK_UNGATE);
    EM_WRITE_REG(hw, E1000_FEXTNVM9, EM_READ_SET(hw, E1000_FEXTNVM9) |
                 E1000_FEXTNVM9_IOSFSB_CLKGATE_DIS | E1000_FEXTNVM9_IOSFSB_CLKREQ_DIS);
}

/* em_disable_aspm: the L0s and L1 link states off on the 82571 to 82574 */
void AnathemaEM::disableAspm() {
    struct em_hw *hw = &sc.hw;
    if (hw->mac_type < em_82571 || hw->mac_type > em_82574) return;
    UInt8 offset = 0;
    if (!pci->findPCICapability(kIOPCIPCIExpressCapability, &offset) || !offset) return;
    uint16_t val = pci->configRead16(offset + kPcieLinkControl);
    if (hw->mac_type == em_82571 || hw->mac_type == em_82572) val &= ~kPcieAspmL1;
    else val &= ~(kPcieAspmL0s | kPcieAspmL1);
    pci->configWrite16(offset + kPcieLinkControl, val);
}

/* em_flush_tx_ring: one dummy descriptor, whose data is the ring itself, empties the transmit ring */
void AnathemaEM::flushTxRing() {
    struct em_hw *hw = &sc.hw;
    EM_WRITE_REG(hw, E1000_TCTL, EM_READ_SET(hw, E1000_TCTL) | E1000_TCTL_EN);
    struct em_tx_desc *txd = &tx[txProd];
    txd->buffer_addr = txRing.pa;
    txd->lower.data = E1000_TXD_CMD_IFCS | 512;
    txd->upper.data = 0;
    __sync_synchronize();
    txProd = (txProd + 1) % kNumTx;
    EM_WRITE_REG(hw, E1000_TDT(0), txProd);
    __sync_synchronize();
    IODelay(250);
}

/* em_flush_rx_ring: thresholds that let the ring drain, then the receive unit off */
void AnathemaEM::flushRxRing() {
    struct em_hw *hw = &sc.hw;
    uint32_t rctl = EM_READ_SET(hw, E1000_RCTL);
    EM_WRITE_REG(hw, E1000_RCTL, rctl & ~E1000_RCTL_EN);
    E1000_WRITE_FLUSH(hw);
    IODelay(150);
    uint32_t rxdctl = EM_READ_SET(hw, E1000_RXDCTL(0));
    rxdctl &= 0xffffc000;   /* prefetch and host thresholds */
    rxdctl |= 0x1F | (1 << 8) | E1000_RXDCTL_THRESH_UNIT_DESC;
    EM_WRITE_REG(hw, E1000_RXDCTL(0), rxdctl);
    EM_WRITE_REG(hw, E1000_RCTL, rctl | E1000_RCTL_EN);
    E1000_WRITE_FLUSH(hw);
    IODelay(150);
    EM_WRITE_REG(hw, E1000_RCTL, rctl & ~E1000_RCTL_EN);
}

/* em_flush_desc_rings: on the I219 the rings must be empty before a reset, or the MAC hangs until a PCI reset */
void AnathemaEM::flushDescRings() {
    struct em_hw *hw = &sc.hw;
    EM_WRITE_REG(hw, E1000_FEXTNVM11, EM_READ_SET(hw, E1000_FEXTNVM11) | E1000_FEXTNVM11_DISABLE_MULR_FIX);
    uint32_t tdlen = EM_READ_REG(hw, E1000_TDLEN(0));
    uint16_t hangState = pci->configRead16(PCICFG_DESC_RING_STATUS);
    if (!(hangState & FLUSH_DESC_REQUIRED) || !tdlen) return;
    LOGNEW("flushing the descriptor rings before the reset");
    flushTxRing();
    hangState = pci->configRead16(PCICFG_DESC_RING_STATUS);
    if (hangState & FLUSH_DESC_REQUIRED) flushRxRing();
}

/* em_hardware_init: global reset, NVM check, flow control watermarks, shared-code init, link check */
int AnathemaEM::hardwareInit() {
    struct em_hw *hw = &sc.hw;

    if (hw->mac_type >= em_pch_spt) flushDescRings();
    em_reset_hw(hw);

    if (em_get_flash_presence_i210(hw) && em_validate_eeprom_checksum(hw) < 0) {
        /* some PCIe parts fail the first check while the link sleeps: a second failure is real */
        if (em_validate_eeprom_checksum(hw) < 0) {
            LOGNEW("the EEPROM checksum is not valid");
            return -1;
        }
    }
    uint32_t partNum = 0;
    if (em_get_flash_presence_i210(hw) && em_read_part_num(hw, &partNum) < 0) {
        LOG("EEPROM read error while reading the part number");
        return -1;
    }

    /* speed up time to link by disabling smart power down (OpenBSD's em_smart_pwr_down is FALSE) */
    if (hw->mac_type == em_82571 || hw->mac_type == em_82572 || igbFamily(hw->mac_type)) {
        uint16_t phyTmp = 0;
        em_read_phy_reg(hw, IGP02E1000_PHY_POWER_MGMT, &phyTmp);
        phyTmp &= ~IGP02E1000_PM_SPD;
        em_write_phy_reg(hw, IGP02E1000_PHY_POWER_MGMT, phyTmp);
    }

    legacyIrqQuirkSpt();

    uint16_t rxBufferSize = (uint16_t)((E1000_READ_REG(hw, PBA) & 0xffff) << 10);
    hw->fc_high_water = rxBufferSize - EM_ROUNDUP(hw->max_frame_size, 1024);
    hw->fc_low_water = hw->fc_high_water - 1500;
    hw->fc_pause_time = hw->mac_type == em_80003es2lan ? 0xFFFF : 1000;
    hw->fc_send_xon = TRUE;
    hw->fc = E1000_FC_FULL;

    disableAspm();

    int32_t ret = em_init_hw(&sc);
    if (ret != 0) {   /* E1000_DEFER_INIT is the EP80579's, not matched here */
        LOG("hardware initialisation failed: %d", ret);
        return -1;
    }
    em_check_for_link(hw);
    return 0;
}

/* em_initialize_transmit_unit, for queue 0 */
void AnathemaEM::initTransmitUnit() {
    struct em_hw *hw = &sc.hw;
    E1000_WRITE_REG(hw, TDLEN(0), kNumTx * sizeof(struct em_tx_desc));
    E1000_WRITE_REG(hw, TDBAH(0), (uint32_t)(txRing.pa >> 32));
    E1000_WRITE_REG(hw, TDBAL(0), (uint32_t)txRing.pa);
    E1000_WRITE_REG(hw, TDT(0), 0);
    E1000_WRITE_REG(hw, TDH(0), 0);
    txWatch.start = E1000_READ_REG(hw, TDH(0));     /* 0, unless the chip is broken: then that is no progress either */

    /* copper only (the fibre and 80003ES2LAN gaps are not needed) */
    uint32_t tipg = DEFAULT_82543_TIPG_IPGT_COPPER;
    tipg |= DEFAULT_82543_TIPG_IPGR1 << E1000_TIPG_IPGR1_SHIFT;
    tipg |= DEFAULT_82543_TIPG_IPGR2 << E1000_TIPG_IPGR2_SHIFT;
    E1000_WRITE_REG(hw, TIPG, tipg);
    E1000_WRITE_REG(hw, TIDV, EM_TIDV);
    if (hw->mac_type >= em_82540) E1000_WRITE_REG(hw, TADV, EM_TADV);

    txdCmd = E1000_TXD_CMD_IFCS;
    if (igbFamily(hw->mac_type)) {
        /* the 82575 and later need their Tx queue enabled and lack the IDE bit */
        E1000_WRITE_REG(hw, TXDCTL(0), E1000_READ_SET(hw, TXDCTL(0)) | E1000_TXDCTL_QUEUE_ENABLE);
    } else if (EM_TIDV > 0) {
        txdCmd |= E1000_TXD_CMD_IDE;
    }

    uint32_t tctl = E1000_TCTL_PSP | E1000_TCTL_EN | (E1000_COLLISION_THRESHOLD << E1000_CT_SHIFT);
    if (hw->mac_type >= em_82571) tctl |= E1000_TCTL_MULR;
    tctl |= (linkDuplex == FULL_DUPLEX ? E1000_FDX_COLLISION_DISTANCE : E1000_HDX_COLLISION_DISTANCE)
            << E1000_COLD_SHIFT;
    E1000_WRITE_REG(hw, TCTL, tctl);

    /* SPT Si errata workaround to avoid data corruption (I218/I219 specification update 1.5.4.5) */
    if (hw->mac_type == em_pch_spt) {
        EM_WRITE_REG(hw, E1000_IOSFPC, EM_READ_SET(hw, E1000_IOSFPC) | E1000_RCTL_RDMTS_HEX);
        uint32_t tarc0 = E1000_READ_SET(hw, TARC0);
        tarc0 &= ~E1000_TARC0_CB_MULTIQ_3_REQ;
        tarc0 |= E1000_TARC0_CB_MULTIQ_2_REQ;
        E1000_WRITE_REG(hw, TARC0, tarc0);
    }
}

/* em_initialize_receive_unit, for queue 0 and 2 KB buffers */
void AnathemaEM::initReceiveUnit() {
    struct em_hw *hw = &sc.hw;
    E1000_WRITE_REG(hw, RCTL, 0);
    E1000_WRITE_REG(hw, RDTR, EM_RDTR | E1000_RDT_FPDB);
    if (hw->mac_type >= em_82540) {
        if (EM_RDTR) E1000_WRITE_REG(hw, RADV, EM_RADV);
        E1000_WRITE_REG(hw, ITR, DEFAULT_ITR);
    }

    uint32_t rctl = E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_LBM_NO | E1000_RCTL_RDMTS_HALF |
                    (hw->mc_filter_type << E1000_RCTL_MO_SHIFT);
    if (hw->tbi_compatibility_on == TRUE) rctl |= E1000_RCTL_SBP;
    /* the I210 and I350 strip the CRC whether asked to or not, so ask for it (OpenBSD); the others keep it and
     * rxeof takes it off */
    if (hw->mac_type == em_i210 || hw->mac_type == em_i350) rctl |= E1000_RCTL_SECRC;
    rctl |= E1000_RCTL_SZ_2048;
    if (hw->max_frame_size != ETHER_MAX_LEN) rctl |= E1000_RCTL_LPE;

    if (hw->mac_type >= em_82543)
        E1000_WRITE_REG(hw, RXCSUM, E1000_READ_SET(hw, RXCSUM) | E1000_RXCSUM_IPOFL | E1000_RXCSUM_TUOFL);

    E1000_WRITE_REG(hw, RDLEN(0), kNumRx * sizeof(struct em_rx_desc));
    E1000_WRITE_REG(hw, RDBAH(0), (uint32_t)(rxRing.pa >> 32));
    E1000_WRITE_REG(hw, RDBAL(0), (uint32_t)rxRing.pa);
    if (igbFamily(hw->mac_type))   /* 82575/6 need to enable the RX queue */
        E1000_WRITE_REG(hw, RXDCTL(0), E1000_READ_SET(hw, RXDCTL(0)) | E1000_RXDCTL_QUEUE_ENABLE);

    E1000_WRITE_REG(hw, RCTL, rctl);
    rxCtrl = rctl;
    E1000_WRITE_REG(hw, RDH(0), 0);
    E1000_WRITE_REG(hw, RDT(0), 0);
}

/* em_setup_queues_msix for queue 0, with its Rx, Tx and the link cause all on vector 0 */
void AnathemaEM::setupQueuesMsix() {
    struct em_hw *hw = &sc.hw;
    if (intrMode != kIntrMSIX) return;
    E1000_WRITE_REG(hw, GPIE, E1000_GPIE_MSIX_MODE | E1000_GPIE_EIAME | E1000_GPIE_PBA | E1000_GPIE_NSICR);

    /* the 82580/I350/I210 (IVAR0 + (q >> 1)) and the 82576 (IVAR0 + (q & 7), queues 8-15 in the upper half) lay
     * IVAR out differently, but both put queue 0's Rx entry in byte 0 of IVAR0 and its Tx entry in byte 1 */
    uint32_t ivar = E1000_READ_REG_ARRAY(hw, IVAR0, 0);
    ivar &= 0xFFFF0000;
    ivar |= 0 | E1000_IVAR_VALID;          /* Rx queue 0 */
    ivar |= (0 | E1000_IVAR_VALID) << 8;   /* Tx queue 0 */
    E1000_WRITE_REG_ARRAY(hw, IVAR0, 0, ivar);
    E1000_WRITE_REG(hw, IVAR_MISC, (0 | E1000_IVAR_VALID) << 8);

    uint32_t newitr = ((4000000 / MAX_INTS_PER_SEC) & 0x7FFC) | E1000_EITR_CNT_IGNR;
    E1000_WRITE_REG(hw, EITR(0), newitr);
}

/* em_enable_intr */
void AnathemaEM::enableIntr() {
    struct em_hw *hw = &sc.hw;
    if (intrMode == kIntrMSIX) {
        E1000_WRITE_REG(hw, EIAC, 1);
        E1000_WRITE_REG(hw, EIAM, 1);
        E1000_WRITE_REG(hw, EIMS, 1);
        E1000_WRITE_REG(hw, IMS, E1000_IMS_LSC);
    } else {
        E1000_WRITE_REG(hw, IMS, IMS_ENABLE_MASK);
    }
    E1000_WRITE_FLUSH(hw);
}

/* em_disable_intr */
void AnathemaEM::disableIntr() {
    struct em_hw *hw = &sc.hw;
    if (intrMode == kIntrMSIX) {
        E1000_WRITE_REG(hw, EIMC, ~0u);
        E1000_WRITE_REG(hw, EIAC, 0);
    }
    E1000_WRITE_REG(hw, IMC, 0xffffffff);
    E1000_WRITE_FLUSH(hw);
}

/* em_iff */
void AnathemaEM::iff() {
    struct em_hw *hw = &sc.hw;
    uint32_t rctl = rxCtrl;   /* what we wrote, not what the card says: one wrong answer would stay in it for good */
    if (promisc || allMulti) {
        rctl |= E1000_RCTL_MPE;
        if (promisc) rctl |= E1000_RCTL_UPE;
    } else {
        em_mc_addr_list_update(hw, mta, mcCount, 0);
    }
    E1000_WRITE_REG(hw, RCTL, rctl);
}

/* em_update_link_status */
void AnathemaEM::updateLinkStatus() {
    struct em_hw *hw = &sc.hw;
    uint32_t status = E1000_READ_SET(hw, STATUS);
    bool up = status != 0xFFFFFFFF && (status & E1000_STATUS_LU);
    if (up == linkActive) return;
    if (up) {
        em_get_speed_and_duplex(hw, &linkSpeed, &linkDuplex);
        /* check if we may set SPEED_MODE bit on PCI-E */
        if (linkSpeed == SPEED_1000 && (hw->mac_type == em_82571 || hw->mac_type == em_82572 ||
            hw->mac_type == em_82575 || hw->mac_type == em_82576 || hw->mac_type == em_82580))
            E1000_WRITE_REG(hw, TARC0, E1000_READ_SET(hw, TARC0) | SPEED_MODE_BIT);
        linkActive = true;
        bool full = linkDuplex == FULL_DUPLEX;
        const IONetworkMedium *m = linkSpeed == SPEED_1000 ? medium1000 :
                                   linkSpeed == SPEED_100 ? (full ? medium100f : medium100h) :
                                   (full ? medium10f : medium10h);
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

/* em_kstat_read, for the counters IOKit has a place for; the hardware clears them when they are read */
void AnathemaEM::readCounters() {
    struct em_hw *hw = &sc.hw;
    uint32_t crc = E1000_READ_REG(hw, CRCERRS), mpc = E1000_READ_REG(hw, MPC), scc = E1000_READ_REG(hw, SCC);
    uint32_t ecol = E1000_READ_REG(hw, ECOL), mcc = E1000_READ_REG(hw, MCC), latecol = E1000_READ_REG(hw, LATECOL);
    uint32_t colc = E1000_READ_REG(hw, COLC), dc = E1000_READ_REG(hw, DC), rnbc = E1000_READ_REG(hw, RNBC);
    uint32_t ruc = E1000_READ_REG(hw, RUC), roc = E1000_READ_REG(hw, ROC);
    uint32_t algn = 0, rxerr = 0, tncrs = 0;
    if (hw->mac_type >= em_82543) {
        algn = E1000_READ_REG(hw, ALGNERRC);
        rxerr = E1000_READ_REG(hw, RXERRC);
        tncrs = E1000_READ_REG(hw, TNCRS);
    }
    if (stats) stats->collisions += colc;
    if (!estats) return;
    estats->dot3StatsEntry.fcsErrors += crc;
    estats->dot3StatsEntry.alignmentErrors += algn;
    estats->dot3StatsEntry.singleCollisionFrames += scc;
    estats->dot3StatsEntry.multipleCollisionFrames += mcc;
    estats->dot3StatsEntry.lateCollisions += latecol;
    estats->dot3StatsEntry.excessiveCollisions += ecol;
    estats->dot3StatsEntry.deferredTransmissions += dc;
    estats->dot3StatsEntry.carrierSenseErrors += tncrs;
    estats->dot3StatsEntry.frameTooLongs += roc;
    estats->dot3StatsEntry.missedFrames += mpc;
    estats->dot3RxExtraEntry.frameTooShorts += ruc;
    estats->dot3RxExtraEntry.phyErrors += rxerr;
    estats->dot3RxExtraEntry.resourceErrors += rnbc;
}

/* em_watchdog: the transmit unit made no progress for ANA_TX_TIMEOUT seconds */
void AnathemaEM::watchdog() {
    struct em_hw *hw = &sc.hw;
    LOG("watchdog: head %u tail %u TDH %u TDT %u", txProd, txCons, E1000_READ_REG(hw, TDH(0)),
        E1000_READ_REG(hw, TDT(0)));
    watchdogEvents++;
    if (estats) estats->dot3TxExtraEntry.resets++;
    bringUp();
}

/* em_init, for one queue pair whose buffers are preallocated */
bool AnathemaEM::hwInit() {
    struct em_hw *hw = &sc.hw;
    if (!anaBegin(&card, 4000)) { enabled = false; return false; }
    hwStop();
    E1000_WRITE_REG(hw, TDLEN(0), 0);
    if (holdsRings()) return false;   /* it takes nothing from us: old values, and we would build on them */

    /*
     * Packet Buffer Allocation (PBA): the receive part, the rest is for transmit. Devices before the 82547 have
     * 64K, of which 48K for Rx; the 82574 40K, half for Rx; the PCH parts 26K for Rx; the I210 34K for Rx; the
     * I350 and 82576 32K for Rx, 16K for Tx.
     */
    uint32_t pba;
    switch (hw->mac_type) {
    case em_82571: case em_82572: case em_82575: case em_82576: case em_82580: case em_80003es2lan: case em_i350:
        pba = E1000_PBA_32K;
        break;
    case em_i210:
        pba = E1000_PBA_34K;
        break;
    case em_82574:
        pba = E1000_PBA_20K;
        break;
    case em_pchlan: case em_pch2lan: case em_pch_lpt: case em_pch_spt: case em_pch_cnp: case em_pch_tgp:
    case em_pch_adp: case em_pch_mtp: case em_pch_ptp:
        pba = E1000_PBA_26K;
        break;
    default:   /* the 82540: no jumbo frames here, so the larger receive share */
        pba = hw->max_frame_size > EM_RXBUFFER_8192 ? E1000_PBA_40K : E1000_PBA_48K;
        break;
    }
    E1000_WRITE_REG(hw, PBA, pba);

    /* get the latest mac address, the user can use a LAA (setHardwareAddress) */
    memcpy(hw->mac_addr, enaddr, ETHER_ADDR_LEN);

    if (hardwareInit() != 0) {
        LOGNEW("unable to initialise the hardware");
        return false;
    }
    updateLinkStatus();
    E1000_WRITE_REG(hw, VET, ETHERTYPE_VLAN);

    /* em_setup_transmit_structures */
    bzero(txRing.va, kNumTx * sizeof(struct em_tx_desc));
    for (uint32_t i = 0; i < kNumTx; i++) { txEop[i] = -1; txRs[i] = false; }
    txProd = txCons = txSinceRs = txKicked = txLastFirst = 0;
    activeCsum = OFFLOAD_NONE;
    activeIphlen = 0;
    initTransmitUnit();

    /* em_setup_receive_structures and em_rxfill: every descriptor gets its own fixed buffer */
    bzero(rxRing.va, kNumRx * sizeof(struct em_rx_desc));
    for (uint32_t i = 0; i < kNumRx; i++) rx[i].buffer_addr = rxBuf.pa + (uint64_t)i * kBufSize;
    rxNext = 0;
    rxDropping = false;
    rxAsmLen = 0;
    initReceiveUnit();

    setupQueuesMsix();
    iff();
    em_clear_hw_cntrs(hw);
    if (!holdsRings() || !anaInTime(&card)) return false;   /* went away, or stopped listening, on the way here */

    anaPCIMaster(pci, true);   /* the chip was reset and holds our ring addresses */

    /* clears any pending interrupt, then raises a link event so the link is looked at once */
    E1000_READ_REG(hw, ICR);
    E1000_WRITE_REG(hw, ICS, E1000_ICS_LSC);

    __sync_synchronize();
    E1000_WRITE_REG(hw, RDT(0), kNumRx - 1);

    enabled = true;
    card.rest = 0;
    irqOn(true);
    enableIntr();

    /* don't reset the PHY next time init gets called */
    hw->phy_reset_disable = TRUE;
    return true;
}

/* hwInit, and if the chip does not take it (gone, no power, not awake yet): tick() tries again, less and less often */
void AnathemaEM::bringUp() {
    if (hwInit()) return;
    enabled = false;
    sc.hw.phy_reset_disable = FALSE;
    if (linkActive) { linkActive = false; setLinkStatus(kIONetworkLinkValid); }   /* whatever the chip says */
    if (anaFailed(&card)) LOG("the card %s, trying again now and then", card.gone ? "does not answer" : "does not start");
}

/* false: gone (all ones), or it lost its power and with it everything we told it */
bool AnathemaEM::holdsRings() {
    struct em_hw *hw = &sc.hw;
    return E1000_READ_REG(hw, TDLEN(0)) == kNumTx * sizeof(struct em_tx_desc);
}

/* does it take what we write? The interrupt mask is the one register that can be tried at any time */
bool AnathemaEM::listens() {
    struct em_hw *hw = &sc.hw;
    E1000_WRITE_REG(hw, IMC, 0xFFFFFFFF);
    bool off = !(E1000_READ_REG(hw, IMS) & IMS_ENABLE_MASK);
    E1000_WRITE_REG(hw, IMS, IMS_ENABLE_MASK);
    return off && (E1000_READ_REG(hw, IMS) & IMS_ENABLE_MASK) == IMS_ENABLE_MASK;
}

/* our interrupt: the wired line at IOKit, messages at the card's PCI side */
void AnathemaEM::irqOn(bool on) {
    if (!irq || on != irqOff) return;
    irqOff = !on;
    if (intrMode != kIntrLegacy) anaPCIMute(pci, !on, &msiControl);
    else if (on) irq->enable();
    else irq->disable();
    if (on) anaStormFrom(&storm);
}

/* Interrupts without end: do without them for a while, tick() looks at the rings. A card that isn't running stays without
 * them until tick() starts it again. */
void AnathemaEM::rest(const char *why) {
    irqOn(false);
    if (!enabled) return;
    anaRest(&card);
    if (card.lull == 1) LOG("%s, doing without it for now", why);
    polls = 0;
    timer->setTimeoutMS(ANA_POLL_MS);
}

/* It is gone, forgot our settings, or interrupts without end: leave it alone until tick() starts it again. */
void AnathemaEM::cardLost() {
    irqOn(false);
    if (!enabled) return;
    enabled = false;
    sc.hw.phy_reset_disable = FALSE;
    if (anaFailed(&card)) LOG("the card %s", !anaAnswers(&card) ? "does not answer any more" :
        holdsRings() ? "interrupts for nothing, starting it again" : "lost its settings, starting it again");
    if (linkActive) { linkActive = false; linkSpeed = linkDuplex = 0; setLinkStatus(kIONetworkLinkValid); }
}

/* em_stop */
void AnathemaEM::hwStop() {
    enabled = false;
    disableIntr();
    if (sc.hw.mac_type >= em_pch_spt) flushDescRings();
    em_reset_hw(&sc.hw);
    if (!keepsMaster()) anaPCIQuiet(pci);
    if (linkActive) {
        linkActive = false;
        linkSpeed = linkDuplex = 0;
        setLinkStatus(kIONetworkLinkValid);
    }
}

/* ---- data path */

/* em_tx_ctx_setup (advanced descriptors, the 82575 to the I210), for checksum offload only: returns true when a
 * context descriptor went into slot */
bool AnathemaEM::txCtxSetup(const uint8_t *frame, size_t len, UInt32 demand, uint32_t *olinfo, uint32_t slot) {
    if (!(demand & (kChecksumIP | kChecksumTCP | kChecksumUDP))) return false;
    uint32_t maclen = 14;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    if (type != 0x0800 || len < maclen + 20) return false;
    uint32_t iphlen = (frame[maclen] & 0x0f) * 4;
    uint8_t proto = frame[maclen + 9];
    if (iphlen < 20 || len < maclen + iphlen) return false;

    uint32_t vlan_macip_lens = (maclen << E1000_ADVTXD_MACLEN_SHIFT) | iphlen;
    uint32_t type_tucmd_mlhl = E1000_ADVTXD_DCMD_DEXT | E1000_ADVTXD_DTYP_CTXT | E1000_ADVTXD_TUCMD_IPV4;
    bool off = false;
    if (demand & kChecksumIP) {
        *olinfo |= E1000_TXD_POPTS_IXSM << 8;
        off = true;
    }
    if (proto == 6) {
        type_tucmd_mlhl |= E1000_ADVTXD_TUCMD_L4T_TCP;
        if (demand & kChecksumTCP) { *olinfo |= E1000_TXD_POPTS_TXSM << 8; off = true; }
    } else if (proto == 17) {
        type_tucmd_mlhl |= E1000_ADVTXD_TUCMD_L4T_UDP;
        if (demand & kChecksumUDP) { *olinfo |= E1000_TXD_POPTS_TXSM << 8; off = true; }
    }
    if (!off) return false;

    struct e1000_adv_tx_context_desc *ctx = (struct e1000_adv_tx_context_desc *)&tx[slot];
    ctx->vlan_macip_lens = vlan_macip_lens;
    ctx->type_tucmd_mlhl = type_tucmd_mlhl;
    ctx->u.seqnum_seed = 0;
    ctx->mss_l4len_idx = 0;
    return true;
}

/*
 * em_transmit_checksum_setup (legacy descriptors, the 82543 and later outside the 82575 family): TCP or UDP checksum
 * offload over IPv4. The context stays in the hardware, so a new one is written only when it changes; returns the
 * descriptors used (0 or 1). OpenBSD puts the TCP/UDP header at ETHER_HDR_LEN + sizeof(struct ip); this takes the
 * frame's own IP header length, and keeps it with the context, since macOS may send IP options.
 */
uint32_t AnathemaEM::txChecksumSetup(const uint8_t *frame, size_t len, UInt32 demand, uint32_t slot,
                                     uint32_t *txdUpper, uint32_t *txdLower) {
    *txdUpper = *txdLower = 0;
    if (!(demand & (kChecksumTCP | kChecksumUDP))) return 0;
    if (len < 14 + 20 || frame[12] != 0x08 || frame[13] != 0x00) return 0;
    uint32_t iphlen = (frame[14] & 0x0f) * 4;
    uint8_t proto = frame[14 + 9];
    if (iphlen < 20 || len < 14 + iphlen) return 0;

    int want;
    uint32_t sumOffset;
    if (proto == 6 && (demand & kChecksumTCP)) { want = OFFLOAD_TCP_IP; sumOffset = 16; }        /* th_sum */
    else if (proto == 17 && (demand & kChecksumUDP)) { want = OFFLOAD_UDP_IP; sumOffset = 6; }   /* uh_sum */
    else return 0;

    *txdUpper = E1000_TXD_POPTS_TXSM << 8;
    *txdLower = E1000_TXD_CMD_DEXT | E1000_TXD_DTYP_D;
    if (activeCsum == want && activeIphlen == iphlen) return 0;
    activeCsum = want;
    activeIphlen = iphlen;

    /* if we reach this point, the checksum offload context needs to be reset */
    struct em_context_desc *TXD = (struct em_context_desc *)&tx[slot];
    TXD->lower_setup.ip_fields.ipcss = 14;
    TXD->lower_setup.ip_fields.ipcso = 14 + 10;   /* ip_sum */
    TXD->lower_setup.ip_fields.ipcse = (uint16_t)(14 + iphlen - 1);
    TXD->upper_setup.tcp_fields.tucss = (uint8_t)(14 + iphlen);
    TXD->upper_setup.tcp_fields.tucse = 0;
    TXD->upper_setup.tcp_fields.tucso = (uint8_t)(14 + iphlen + sumOffset);
    TXD->tcp_seg_setup.data = 0;
    TXD->cmd_and_length = txdCmd | E1000_TXD_CMD_DEXT;
    return 1;
}

/* em_start and em_encap, one frame at a time: called by the gated output queue, so it runs on the work loop */
UInt32 AnathemaEM::outputPacket(mbuf_t m, void *) {
    struct em_hw *hw = &sc.hw;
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

    uint32_t upper, lower;
    if (advancedTx(hw->mac_type)) {
        /* advanced data descriptors; the payload length goes with them (em_tx_ctx_setup) */
        upper = (uint32_t)len << E1000_ADVTXD_PAYLEN_SHIFT;
        lower = E1000_TXD_CMD_IFCS | E1000_ADVTXD_DTYP_DATA | E1000_ADVTXD_DCMD_IFCS | E1000_ADVTXD_DCMD_DEXT;
        if (txCtxSetup(frame, len, demand, &upper, prod)) prod = (prod + 1) % kNumTx;
    } else {
        uint32_t txdUpper, txdLower;
        if (txChecksumSetup(frame, len, demand, prod, &txdUpper, &txdLower)) prod = (prod + 1) % kNumTx;
        upper = txdUpper;
        lower = txdCmd | txdLower;
    }
    /* the frame stays in the first slot's buffer even when a context descriptor took that slot */

    /*
     * The frame is already copied out, so a finished descriptor only matters for ring space: ask for status (and so
     * a completion interrupt) on every kTxRsEvery-th frame, on every frame once the ring runs low, and (kickTx) on
     * the last frame before each doorbell, so every frame handed to the hardware is reclaimed in the end. OpenBSD
     * sets RS on every frame.
     */
    uint32_t used = (prod - first + kNumTx) % kNumTx + 1;
    uint32_t next = (prod + 1) % kNumTx;
    bool doorbell = (next - txKicked + kNumTx) % kNumTx >= kTxKickEvery;
    bool rs = ++txSinceRs >= kTxRsEvery || txFree() < kTxRsLowFree + used || doorbell;
    if (rs) txSinceRs = 0;

    struct em_tx_desc *d = &tx[prod];
    d->buffer_addr = txBuf.pa + (uint64_t)first * kBufSize;
    d->lower.data = lower | (uint32_t)len | E1000_TXD_CMD_EOP | (rs ? E1000_TXD_CMD_RS : 0);
    d->upper.data = upper;

    txRs[first] = rs;
    txEop[first] = (int16_t)prod;
    txLastFirst = first;
    txProd = next;

    /*
     * em_start writes the tail (TDT) once for all the frames it takes off the queue. The output queue gives no sign
     * of where a run of frames ends, so the doorbell is rung by a work-loop event that runs once the caller lets go
     * of the work loop, for all frames queued until then (every TDT write is a trap to the hypervisor in a VM), and
     * every kTxKickEvery frames in a long run so the hardware is never idle.
     */
    if (doorbell) {
        __sync_synchronize();
        E1000_WRITE_REG(hw, TDT(0), txProd);
        txKicked = txProd;
    } else if (!kickPending) {
        kickPending = true;
        kick->interruptOccurred(NULL, NULL, 0);
    }
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* the end of em_start: the doorbell for the frames queued since the last one. The last of them asks for status, so
 * a run that ends below kTxRsEvery frames is still reclaimed (and em_watchdog never sees it as stuck) */
void AnathemaEM::kickTx(IOInterruptEventSource *, int) {
    kickPending = false;
    if (!enabled || txKicked == txProd) return;
    if (!txRs[txLastFirst] && txEop[txLastFirst] >= 0) {
        tx[txEop[txLastFirst]].lower.data |= E1000_TXD_CMD_RS;
        txRs[txLastFirst] = true;
        txSinceRs = 0;
    }
    __sync_synchronize();
    E1000_WRITE_REG(&sc.hw, TDT(0), txProd);
    txKicked = txProd;
}

/* em_txeof, for status on some frames only: the hardware finishes descriptors in order, so a done RS frame means
 * every frame before it is done as well */
void AnathemaEM::txeof() {
    uint32_t c = txCons, done = txCons;
    while (c != txKicked) {
        int16_t last = txEop[c];
        if (last < 0) break;
        if (txRs[c]) {
            if (!(tx[last].upper.fields.status & E1000_TXD_STAT_DD)) break;
            done = (uint32_t)(last + 1) % kNumTx;
        }
        c = (uint32_t)(last + 1) % kNumTx;
    }
    if (done == txCons) return;
    while (txCons != done) {
        int16_t last = txEop[txCons];
        txEop[txCons] = -1;
        txRs[txCons] = false;
        txCons = (uint32_t)(last + 1) % kNumTx;
    }
}

/* em_receive_checksum (82543 or newer), from the frame's last descriptor. The TCPCS bit stands for UDP too there;
 * IOKit wants to know which, so the IP header says. Only IPv4 results mean what IOKit expects here. */
void AnathemaEM::receiveChecksum(uint8_t status, uint8_t errors, const uint8_t *data, uint32_t len, mbuf_t m) {
    if (sc.hw.mac_type < em_82543 || (status & E1000_RXD_STAT_IXSM) || len < 14 + 20 || data[12] != 0x08 || data[13] != 0x00)
        return;
    UInt32 checked = 0, good = 0;
    if (status & E1000_RXD_STAT_IPCS) {
        checked |= kChecksumIP;
        if (!(errors & E1000_RXD_ERR_IPE)) good |= kChecksumIP;
    }
    uint8_t proto = data[14 + 9];
    if ((status & E1000_RXD_STAT_TCPCS) && (proto == 6 || proto == 17)) {
        UInt32 kind = proto == 17 ? kChecksumUDP : kChecksumTCP;
        checked |= kind;
        if (!(errors & E1000_RXD_ERR_TCPE)) good |= kind;
    }
    if (checked) setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
}

/*
 * em_rxeof, for the legacy receive descriptors OpenBSD uses on all of these parts. A frame normally fits one 2 KB
 * buffer and is copied straight out of it. One spread over several descriptors is gathered in rxAsm, as OpenBSD chains
 * the mbufs: the CRC (left on by all but the I210/I350) is taken off the last descriptor, and when that holds fewer
 * than 4 bytes the rest comes off the one before (prev_len_adj). QEMU's e1000e core does this with every frame when
 * CRC stripping is off: it puts the 4 CRC bytes in a descriptor of their own.
 */
void AnathemaEM::rxeof() {
    struct em_hw *hw = &sc.hw;
    uint32_t done = 0, last = 0, queued = 0, bytes = 0, errs = 0;
    /* the I210 and I350 have already stripped the CRC (RCTL.SECRC); the others leave it on */
    bool crcOn = hw->mac_type != em_i210 && hw->mac_type != em_i350;
    while (done < kNumRx) {
        struct em_rx_desc *d = &rx[rxNext];
        uint8_t status = d->status;
        if (!(status & E1000_RXD_STAT_DD)) break;
        __sync_synchronize();
        uint32_t descLen = d->length, len, prevLenAdj = 0;
        uint8_t errors = d->errors;
        bool eop = (status & E1000_RXD_STAT_EOP) != 0;
        const uint8_t *data = rxBuf.va + rxNext * kBufSize;

        if (eop && crcOn) {
            if (descLen < ETHER_CRC_LEN) { len = 0; prevLenAdj = ETHER_CRC_LEN - descLen; }
            else len = descLen - ETHER_CRC_LEN;
        } else {
            len = descLen;
        }
        /* TBI_ACCEPT is for the fibre 82543/82544 only: a frame error drops the frame */
        bool accept = !(errors & E1000_RXD_ERR_FRAME_ERR_MASK) && descLen <= kBufSize;

        if (accept && eop && rxAsmLen == 0 && !rxDropping) {
            /* the whole frame in this one buffer */
            if (len >= 14 && len <= kMaxFrame) {
                mbuf_t m = allocatePacket(len);
                if (m && mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) == 0) {
                    receiveChecksum(status, errors, data, len, m);
                    netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
                    queued++;
                    bytes += len;
                } else {
                    if (m) freePacket(m);
                    errs++;
                }
            } else {
                errs++;
            }
        } else if (accept && !rxDropping) {
            /* chain this fragment on (que->rx.fmp/lmp) */
            if (prevLenAdj > 0) rxAsmLen = rxAsmLen > prevLenAdj ? rxAsmLen - prevLenAdj : 0;
            if (rxAsmLen + len > sizeof(rxAsm)) {
                rxDropping = !eop;   /* longer than we accept: drop it up to its end */
                rxAsmLen = 0;
                errs++;
            } else {
                memcpy(rxAsm + rxAsmLen, data, len);
                rxAsmLen += len;
                if (eop) {
                    uint32_t flen = rxAsmLen;
                    rxAsmLen = 0;
                    mbuf_t m = flen >= 14 && flen <= kMaxFrame ? allocatePacket(flen) : NULL;
                    if (m && mbuf_copyback(m, 0, flen, rxAsm, MBUF_DONTWAIT) == 0) {
                        receiveChecksum(status, errors, rxAsm, flen, m);
                        netif->inputPacket(m, flen, IONetworkInterface::kInputOptionQueuePacket);
                        queued++;
                        bytes += flen;
                    } else {
                        if (m) freePacket(m);
                        errs++;
                    }
                }
            }
        } else {
            /* a frame error, or the rest of a frame already dropped (que->rx.dropped_pkts) */
            if (!rxDropping) errs++;
            rxDropping = !eop;
            rxAsmLen = 0;
        }

        /* give the descriptor back: same buffer, status cleared */
        d->buffer_addr = rxBuf.pa + (uint64_t)rxNext * kBufSize;
        d->length = 0;
        d->csum = 0;
        d->status = 0;
        d->errors = 0;
        d->special = 0;
        last = rxNext;
        rxNext = (rxNext + 1) % kNumRx;
        done++;
    }
    if (done) {
        __sync_synchronize();
        E1000_WRITE_REG(hw, RDT(0), last);
    }
    if (queued) netif->flushInputQueue();
    if (stats) { stats->inputPackets += queued; stats->inputErrors += errs; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0 (netstat -I shows no Ipkts), so count received
     * frames there ourselves */
    if (queued || errs) ifnet_stat_increment_in(netif->getIfnet(), queued, bytes, errs);
}

/* the card has filled buffers behind the one we wait at, or has none left (its head at its tail) */
bool AnathemaEM::passedBy() {
    bool ahead = E1000_READ_REG(&sc.hw, RDH(0)) == E1000_READ_REG(&sc.hw, RDT(0));
    for (uint32_t i = 0; i < kNumRx && !ahead; i++) ahead = (rx[i].status & E1000_RXD_STAT_DD) != 0;
    __sync_synchronize();
    uint32_t i = rxNext;
    return ahead && !(rx[i].status & E1000_RXD_STAT_DD);
}

/* the first half of em_intr, at interrupt time: whether the interrupt is ours. The rest runs on the work loop. */
bool AnathemaEM::interruptFilter(IOFilterInterruptEventSource *) {
    if (inD3()) return false;   /* a neighbour on the same line, or a late message */
    struct em_hw *hw = &sc.hw;
    if (intrMode == kIntrMSIX) { anaCame(&storm); return true; }   /* our own vector; EIAC already cleared its cause */
    /* a shared line can fire while the work loop has our causes masked: reading ICR then would throw away causes
     * latched in the meantime, so leave it alone */
    if (intrMode == kIntrLegacy && !(E1000_READ_REG(hw, IMS) & IMS_ENABLE_MASK)) return anaNotOurs(&card);
    uint32_t icr = E1000_READ_REG(hw, ICR);   /* reading clears */
    if (icr == 0xFFFFFFFF) return anaNotOurs(&card);
    uint32_t test = icr;
    if (hw->mac_type >= em_82571) test = icr & E1000_ICR_INT_ASSERTED;
    if (!test) return anaNotOurs(&card);
    anaCame(&storm);
    E1000_WRITE_REG(hw, IMC, 0xFFFFFFFF);
    __sync_fetch_and_or(&pendingIcr, icr);
    return true;
}

/* em_intr, em_queue_intr_msix and em_link_intr_msix, all on the one vector */
void AnathemaEM::interrupt(IOInterruptEventSource *, int) {
    if (inD3()) return;
    struct em_hw *hw = &sc.hw;
    uint32_t icr = __sync_fetch_and_and(&pendingIcr, 0);
    if (intrMode == kIntrMSIX) icr |= E1000_READ_REG(hw, ICR);
    if (anaLook(&card)) {
        if (!(enabled && holdsRings() && listens())) { cardLost(); return; }
        /* the card is fine */
        rest(intrMode == kIntrLegacy ? "its interrupt line is held" : "interrupts without end");
        return;
    }
    uint32_t tx = txCons, rxAt = rxNext;
    if (enabled) { txeof(); rxeof(); }
    bool worked = tx != txCons || rxAt != rxNext;
    if (intrMode != kIntrLegacy && anaStorm(&storm, worked)) { rest("interrupts without end"); return; }
    if (!enabled) return;
    if (intrMode == kIntrLegacy && anaIdle(&card, worked)) { cardLost(); return; }
    if (icr != 0xFFFFFFFF && (icr & (E1000_ICR_RXSEQ | E1000_ICR_LSC))) {
        anaBegin(&card, 2000);
        hw->get_link_status = 1;
        em_check_for_link(hw);
        updateLinkStatus();
    }
    if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);
    if (intrMode == kIntrMSIX) {
        E1000_WRITE_REG(hw, IMS, E1000_IMS_LSC);
        E1000_WRITE_REG(hw, EIMS, 1);
    } else {
        E1000_WRITE_REG(hw, IMS, IMS_ENABLE_MASK);
    }
}

/* em_local_timer and the ifnet watchdog, once a second; also link changes and anything a lost interrupt left
 * behind, since nothing on macOS polls the link the way ifconfig does on OpenBSD */
void AnathemaEM::tick(IOTimerEventSource *src) {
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
    if (enabled && !holdsRings()) cardLost();
    /* it was without power: its addresses are written back, and the next try is now */
    if (!asleep && anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, enabled && !irqOff)) card.next = 0;
    if (!enabled) {
        if (anaAgain(&card)) bringUp();
        return;
    }
    anaFine(&card);
    /* em_media_status's em_check_for_link; a link change without its interrupt is treated as a missed LSC. Forcing
     * the full check every second would rerun the PCH link workarounds (the 82578's sleeps 200 ms) each time. */
    if (((E1000_READ_SET(&sc.hw, STATUS) & E1000_STATUS_LU) != 0) != linkActive) sc.hw.get_link_status = 1;
    em_check_for_link(&sc.hw);
    updateLinkStatus();
    /* it read nonsense, and what we then told the PHY keeps the link down: start again, the PHY too */
    if (!card.odd || linkActive) oddDown = 0;
    else if (++oddDown >= 5) {
        LOG("no link after wrong answers: chip reset");
        card.odd = false;
        oddDown = 0;
        sc.hw.phy_reset_disable = FALSE;
        bringUp();
        return;
    }
    /* As if its interrupt had come: a message that got lost leaves its cause latched and its vector masked, and then the
     * card never sends another. */
    if (intrMode == kIntrMSI) {
        uint32_t icr = E1000_READ_REG(&sc.hw, ICR);
        if (icr != 0xFFFFFFFF) __sync_fetch_and_or(&pendingIcr, icr);
    }
    if (intrMode == kIntrLegacy) { txeof(); rxeof(); }
    else interrupt(irq, 0);
    readCounters();
    if (anaHole(&hole, rxNext, passedBy())) {
        LOG("receive reports got lost at buffer %u: chip reset", rxNext);
        if (stats) stats->inputErrors++;
        bringUp();
    }
    /* What the chip itself has sent (TDH), not what it reported: only some frames ask for a report, so after a quiet moment
     * the ring holds frames that left long ago. If it is full of those, a report got lost. A transmitter that pause frames hold back is no reason for a reset. */
    uint32_t sent = E1000_READ_REG(&sc.hw, TDH(0));
    if (txWatch.stalled(sent != txProd || txFree() < kTxDescPerPacket, sent, !linkActive || (E1000_READ_SET(&sc.hw, STATUS) & E1000_STATUS_TXOFF)))
        watchdog();
    if (queue && txFree() >= kTxDescPerPacket) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- IOKit glue */

bool AnathemaEM::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaEM::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaEM::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/*
 * em_allocate_msix with one vector on the I210, I350 and 82576, else em_allocate_legacy: MSI, else the legacy line.
 * MSI-X is asked for only where the driver programs it: the 82574 has MSI-X too, but with it enabled it reports
 * receive and transmit through IVAR-routed per-queue causes, so without MSI-X set up there frames arrive without an
 * interrupt (AnathemaGbE saw downloads stall that way). So the others ask for plain MSI and skip any MSI-X vector.
 */
void AnathemaEM::chooseInterrupt() {
    em_mac_type mac = sc.hw.mac_type;
    intrMode = kIntrLegacy;
    int index = 0, type = 0, legacyIndex = -1;
    if (mac == em_82576 || mac == em_82580 || mac == em_i350 || mac == em_i210) {
        if (pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 1, 1) == kIOReturnSuccess) {
            for (index = 0; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
                if (type & kIOInterruptTypePCIMessagedX) { intrMode = kIntrMSIX; break; }
        }
    }
    if (intrMode == kIntrLegacy && msiAllowed &&
        pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess) {
        for (index = 0; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if ((type & kIOInterruptTypePCIMessaged) && !(type & kIOInterruptTypePCIMessagedX)) { intrMode = kIntrMSI; break; }
    }
    if (intrMode == kIntrLegacy) {
        for (index = 0; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if (!(type & (kIOInterruptTypePCIMessaged | kIOInterruptTypePCIMessagedX))) { legacyIndex = index; break; }
        index = legacyIndex >= 0 ? legacyIndex : 0;
    }
    intrIndex = index;
    legacyIrq = intrMode == kIntrLegacy;
}

/* After the chip's first reset: macOS lets the card transfer from here on, whatever we set before (shared/pci_quiet.h) */
bool AnathemaEM::registerInterrupt(IOService *provider) {
    irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaEM::interrupt),
        OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaEM::interruptFilter),
        provider, intrIndex);
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) return false;
    irq->enable();
    if (!keepsMaster()) anaPCIQuiet(pci);
    return true;
}

/* em_attach */
bool AnathemaEM::start(IOService *provider) {
    if (anxOff("em")) return false;
    struct em_hw *hw = &sc.hw;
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
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map BAR0"); goto fail; }

    bzero(&sc, sizeof(sc));
    bzero(&osdep, sizeof(osdep));
    hw->card = &card;
    card.alive = (volatile uint32_t *)(map->getVirtualAddress() + E1000_STATUS);
    if (!anaBegin(&card, 5000)) { LOG("the card does not answer"); goto fail; }

    /* em_identify_hardware */
    hw->pci_cmd_word = pci->configRead16(kIOPCIConfigCommand);
    hw->vendor_id = pci->configRead16(kIOPCIConfigVendorID);
    hw->device_id = dev;
    hw->revision_id = pci->configRead8(kIOPCIConfigRevisionID);
    hw->subsystem_vendor_id = pci->configRead16(kIOPCIConfigSubSystemVendorID);
    hw->subsystem_id = pci->configRead16(kIOPCIConfigSubSystemID);
    if (em_set_mac_type(hw)) { LOG("unknown MAC type"); goto fail; }
    if (keepsMaster()) pci->setBusMasterEnable(true);
    else {
        anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
        anaKeepBack(pci);
    }
    if (hw->mac_type == em_pchlan) hw->revision_id = dev & 0x0f;
    switch (hw->mac_type) {
    case em_82540: case em_82545: case em_82574: case em_82576: case em_i350: case em_i210:
    case em_pchlan: case em_pch2lan: case em_pch_lpt: case em_pch_spt: case em_pch_cnp:
    case em_pch_tgp: case em_pch_adp: case em_pch_mtp: case em_pch_ptp:
        break;
    default:
        LOG("MAC type %d is not driven here", hw->mac_type);
        goto fail;
    }

    /* only use MSI on the newer PCIe parts, with the exception of 82571/82572 due to "Byte Enables 2 and 3 Are Not
     * Set" errata (and the conventional PCI parts before them) */
    msiAllowed = hw->mac_type > em_82572;

    /* em_attach's parameters */
    hw->autoneg = DO_AUTO_NEG;
    hw->wait_autoneg_complete = WAIT_FOR_AUTO_NEG_DEFAULT;
    hw->autoneg_advertised = AUTONEG_ADV_DEFAULT;
    hw->tbi_compatibility_en = TRUE;
    hw->phy_init_script = 1;
    hw->phy_reset_disable = FALSE;
    hw->master_slave = em_ms_hw_default;
    hw->report_tx_early = 1;

    /* em_allocate_pci_resources: the register BAR, the I/O BAR of the 82540's family, the flash of the chipset parts,
     * one queue, the interrupt */
    osdep.mem_bus_space_handle = (bus_space_handle_t)map->getVirtualAddress();
    osdep.em_memsize = map->getLength();
    switch (hw->mac_type) {
    case em_82544: case em_82540: case em_82545: case em_82546: case em_82541: case em_82541_rev_2: {
        /* figure out where our I/O BAR is: em_reset_hw issues the global reset through it on these parts */
        IODeviceMemory *io = NULL;
        for (UInt8 rid = kIOPCIConfigBaseAddress0; rid <= kIOPCIConfigBaseAddress5; rid += 4) {
            uint32_t val = pci->configRead32(rid);
            if (val & 1) { io = pci->getDeviceMemoryWithRegister(rid); break; }
            if ((val & 0x6) == 0x4) rid += 4;   /* skip the high half of a 64-bit memory BAR */
        }
        if (!io) { LOG("cannot find i/o space"); goto fail; }
        pci->setIOEnable(true);
        osdep.io_bus_space_tag = EM_BUS_IO;
        osdep.io_bus_space_handle = (bus_space_handle_t)io->getPhysicalAddress();
        osdep.em_iosize = io->getLength();
        hw->io_base = 0;
        break;
    }
    default:
        break;
    }
    if (hw->mac_type >= em_pch_spt) {
        /* Sunrise Point and later: the GbE flash registers are in BAR0 */
        osdep.flash_bus_space_handle = osdep.mem_bus_space_handle;
        osdep.em_flashoffset = 0xe000;
    } else if (IS_ICH8(hw->mac_type)) {
        /* before them, in a BAR of their own */
        flashMap = pci->mapDeviceMemoryWithRegister(EM_FLASH);
        if (!flashMap) { LOG("cannot map the flash BAR"); goto fail; }
        osdep.flash_bus_space_handle = (bus_space_handle_t)flashMap->getVirtualAddress();
        osdep.em_flashsize = flashMap->getLength();
    }
    osdep.dev = (struct device *)pci;
    hw->back = &osdep;
    que0.me = 0;
    sc.queues = &que0;
    sc.num_queues = 1;
    chooseInterrupt();   /* the reset code asks which kind it is (legacyIrq) */

    em_init_eeprom_params(hw);
    hw->max_frame_size = ETHER_MAX_LEN;   /* no jumbo frames: the buffers are 2 KB */
    hw->min_frame_size = ETHER_MIN_LEN + ETHER_CRC_LEN;
    em_get_bus_info(hw);

    if (!allocDma(txRing, kNumTx * sizeof(struct em_tx_desc)) ||
        !allocDma(rxRing, kNumRx * sizeof(struct em_rx_desc)) ||
        !allocDma(txBuf, kNumTx * kBufSize) || !allocDma(rxBuf, kNumRx * kBufSize)) {
        LOG("cannot allocate DMA memory below 4 GiB");
        goto fail;
    }
    tx = (struct em_tx_desc *)txRing.va;
    rx = (struct em_rx_desc *)rxRing.va;

    if (hardwareInit() != 0) { LOGNEW("unable to initialise the hardware"); goto fail; }
    if (!registerInterrupt(provider)) { LOG("cannot register the interrupt"); goto fail; }
    /* em_init_hw found the media type: only copper (and the internal PHY) is driven here */
    if (hw->media_type != em_media_type_copper) { LOG("not a copper port (media type %d)", hw->media_type); goto fail; }

    if (igbFamily(hw->mac_type) || hw->mac_type == em_80003es2lan) {
        uint32_t reg = E1000_READ_SET(hw, STATUS);
        hw->bus_func = (reg & E1000_STATUS_FUNC_MASK) >> E1000_STATUS_FUNC_SHIFT;
        hw->swfw = kSwfwPhy[hw->bus_func & 3];
    } else {
        hw->bus_func = 0;
    }

    /* copy the permanent MAC address out of the EEPROM, the iNVM or the platform flash's GbE region */
    if (em_read_mac_addr(hw) < 0) { LOG("EEPROM read error while reading the MAC address"); goto fail; }
    memcpy(enaddr, hw->mac_addr, ETHER_ADDR_LEN);
    if ((enaddr[0] & 1) || !(enaddr[0] | enaddr[1] | enaddr[2] | enaddr[3] | enaddr[4] | enaddr[5])) {
        LOG("invalid MAC address");
        goto fail;
    }

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaEM::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }
    kick = IOInterruptEventSource::interruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaEM::kickTx));
    if (!kick || workLoop->addEventSource(kick) != kIOReturnSuccess) { LOG("cannot create the doorbell source"); goto fail; }

    {
        /* em_setup_interface's media: every part here has a gigabit PHY (none is an IFE) */
        media = OSDictionary::withCapacity(6);
        if (!media) goto fail;
        struct { const IONetworkMedium **slot; IOMediumType type; uint64_t speed; } list[] = {
            {&mediumAuto, kIOMediumEthernetAuto, 0},
            {&medium10h, kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10000000},
            {&medium10f, kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000},
            {&medium100h, kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100000000},
            {&medium100f, kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000},
            {&medium1000, kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000},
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

    em_clear_hw_cntrs(hw);
    hw->get_link_status = 1;

    if (em_check_phy_reset_block(hw)) LOG("PHY reset is blocked due to SOL/IDER session");
    if (hw->mac_type == em_i210 || hw->mac_type == em_i350) {
        uint32_t manc = E1000_READ_SET(hw, MANC);
        if ((manc & E1000_MANC_RCV_TCO_EN) && (manc & E1000_MANC_EN_BMC2NET))
            LOG("warning - BMC is enabled on this interface");
    }

    queue = getOutputQueue();
    if (!queue) { LOG("no output queue"); goto fail; }
    attached = true;
    if (!attachInterface((IONetworkInterface **)&netif, false)) { attached = false; LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (8086:%04x rev %u), mac %d phy %d (id 0x%08x), %s, MAC %02x:%02x:%02x:%02x:%02x:%02x, %s", model, dev,
        hw->revision_id, hw->mac_type, hw->phy_type, hw->phy_id,
        hw->eeprom.type == em_eeprom_invm ? "iNVM" : hw->eeprom.type == em_eeprom_ich8 ? "platform flash" :
        hw->mac_type == em_i210 ? "flash NVM" : "EEPROM",
        enaddr[0], enaddr[1], enaddr[2], enaddr[3], enaddr[4], enaddr[5],
        intrMode == kIntrMSIX ? "MSI-X" : intrMode == kIntrMSI ? "MSI" : "legacy interrupt");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaEM::stop(IOService *provider) {
    if (workLoop)   /* no sleepGated beside or after this */
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaEM::sleepGated), this, this);
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    up = false;
    if (osdep.mem_bus_space_handle && enabled) { anaBegin(&card, 2000); hwStop(); }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    irqOn(true);             /* the next driver finds the card's messages as we did */
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    if (kick) { workLoop->removeEventSource(kick); kick->release(); kick = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaEM");
    if (pci) pci->close(this);
    osdep.mem_bus_space_handle = 0;
    super::stop(provider);
}

void AnathemaEM::free() {
    freeDma(txRing);
    freeDma(rxRing);
    freeDma(txBuf);
    freeDma(rxBuf);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(flashMap);
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaEM::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    data = interface->getParameter(kIOEthernetStatsKey);
    if (!data || !(estats = (IOEthernetStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaEM::enable(IONetworkInterface *) {
    if (up) return kIOReturnSuccess;
    up = true;
    bringUp();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaEM::disable(IONetworkInterface *) {
    if (!up) return kIOReturnSuccess;
    up = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    anaBegin(&card, 2000);
    hwStop();
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again.
 */
IOReturn AnathemaEM::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* before D3: the chip stopped, also if the family left the interface up; the tick starts it again after waking */
IOReturn AnathemaEM::sleepGated(void *stopping, void *, void *, void *) {
    if (stopping) attached = false;
    if (!attached || !enabled) return kIOReturnSuccess;
    anaBegin(&card, 2000);
    hwStop();
    enabled = false;
    card.next = 0;
    return kIOReturnSuccess;
}

IOReturn AnathemaEM::setPowerState(unsigned long state, IOService *) {
    anaPCIBackForget(&back);
    if (state && asleep) {
        pci->setMemoryEnable(true);
        if (keepsMaster()) pci->setBusMasterEnable(true);
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    if (!state && !asleep && sleepsD3 && attached)
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaEM::sleepGated), this);
    asleep = state == 0;
    return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaEM::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaEM::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaEM::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(enaddr, addr->bytes, ETHER_ADDR_LEN);
    memcpy(sc.hw.mac_addr, enaddr, ETHER_ADDR_LEN);
    if (!inD3()) em_rar_set(&sc.hw, sc.hw.mac_addr, 0);
    return kIOReturnSuccess;
}

IOReturn AnathemaEM::setPromiscuousMode(bool active) {
    promisc = active;
    if (enabled) iff();
    return kIOReturnSuccess;
}

IOReturn AnathemaEM::setMulticastMode(bool active) {
    if (!active) { mcCount = 0; allMulti = false; if (enabled) iff(); }
    return kIOReturnSuccess;
}

IOReturn AnathemaEM::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    allMulti = count > MAX_NUM_MULTICAST_ADDRESSES;
    mcCount = allMulti ? 0 : count;
    for (UInt32 i = 0; i < mcCount; i++) memcpy(&mta[i * ETHER_ADDR_LEN], addrs[i].bytes, ETHER_ADDR_LEN);
    if (enabled) iff();
    return kIOReturnSuccess;
}

/* em_setup_interface's checksum capabilities: TCP and UDP from the 82543 on, the IPv4 header too from the 82575 to
 * the I210; received IPv4 checksums are reported by all of them */
IOReturn AnathemaEM::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    em_mac_type mac = sc.hw.mac_type;
    if (isOutput && !advancedTx(mac)) *mask = mac >= em_82543 ? (kChecksumTCP | kChecksumUDP) : 0;
    else *mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
    return kIOReturnSuccess;
}

/* em_media_change */
IOReturn AnathemaEM::selectMedium(const IONetworkMedium *medium) {
    struct em_hw *hw = &sc.hw;
    if (!medium) medium = mediumAuto;
    anaBegin(&card, 2000);
    /* em_ioctl: check SOL/IDER usage */
    if (!inD3() && em_check_phy_reset_block(hw)) {
        LOG("media change is blocked due to SOL/IDER session");
        return kIOReturnBusy;
    }
    if (medium == medium1000) {
        hw->autoneg = DO_AUTO_NEG;
        hw->autoneg_advertised = ADVERTISE_1000_FULL;
    } else if (medium == medium100f || medium == medium100h || medium == medium10f || medium == medium10h) {
        hw->autoneg = FALSE;
        hw->autoneg_advertised = 0;
        hw->forced_speed_duplex = medium == medium100f ? em_100_full : medium == medium100h ? em_100_half :
                                  medium == medium10f ? em_10_full : em_10_half;
    } else {
        hw->autoneg = DO_AUTO_NEG;
        hw->autoneg_advertised = AUTONEG_ADV_DEFAULT;
    }
    /* as the speed/duplex settings may have changed we need to reset the PHY */
    hw->phy_reset_disable = FALSE;
    setSelectedMedium(medium);
    if (up && !inD3()) bringUp();
    return kIOReturnSuccess;
}

const OSString *AnathemaEM::newVendorString() const { return OSString::withCString("Intel"); }
const OSString *AnathemaEM::newModelString() const { return OSString::withCString(model ? model : "Ethernet"); }
