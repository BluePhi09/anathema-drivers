/* AnathemaBGE: Anathema's driver for Broadcom's BCM57765 family of gigabit Ethernet controllers (BCM57761, 57762,
 * 57765, 57766, 57781, 57782, 57785, 57786; the BCM57762 is the chip in Thunderbolt Ethernet adapters), as an
 * IOEthernetController. This file is the IOKit side, written for Anathema after AnathemaRE; the chip is handled by
 * the port of OpenBSD's bge(4) and brgphy(4) in bge.cpp and brgphy.cpp (BSD licences, see their headers).
 *
 * Why not Apple's own AppleBCM5701Ethernet, which 27.3 ships and which matches these chips: it attaches, but its
 * start() fails to get a single device address for its DMA buffers ("MyAllocIOBuffer - failed to get physical
 * address"): it relies on an IOMapper (VT-d on Macs), and Anathema runs without one.
 *
 * Design: the standard receive ring (512 BDs), receive return ring (1024) and send ring (512) live in physically
 * contiguous blocks; every ring slot has a fixed 2 KB DMA buffer that frames are copied through, so no mbuf is
 * handed to the chip. Receive checksums are reported for IPv4 TCP/UDP; transmit checksums are left to the stack. No
 * TSO, no jumbo frames, no hardware VLAN tagging, no wake-on-LAN. MSI with tagged status, as bge(4) uses on these
 * chips. */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include "../shared/tx_watch.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include "bge_var.h"
#include "../shared/anx_off.h"
#include "../shared/dma_low.h"

#define LOG(fmt, ...) IOLog("AnathemaBGE: " fmt "\n", ##__VA_ARGS__)

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

/* frame buffers come in 64 KB blocks of 32 */
#define BUFS_PER_BLOCK  (65536 / BGE_BUF_SIZE)
#define RX_BLOCKS       (BGE_STD_RX_RING_CNT / BUFS_PER_BLOCK)
#define TX_BLOCKS       (BGE_TX_RING_CNT / BUFS_PER_BLOCK)

class AnathemaBGE : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaBGE)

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

    /* called from the bge(4) port through struct bge_softc */
    void input(const uint8_t *data, int len, int csum);
    void busMaster(bool on) { anaPCIMaster(pci, on); }
    void txDone();
    void updateLink();

private:
    struct bge_softc sc;
    IOPCIDevice *pci;
    AnaPCIBack back;
    IOMemoryMap *map;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    DmaBlock stdRing, retRing, txRing, statusBlock;
    DmaBlock rxBufs[RX_BLOCKS], txBufs[TX_BLOCKS];
    uint32_t queued, queuedBytes, lastErrors;
    bool enabled;
    bool linkUp;
    AnaTxWatch txWatch;
    bool paused();
    int linkMedia, linkFdx;

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaBGE, IOEthernetController)

/* the BCM57765-family PCI IDs bge(4) attaches to (OpenBSD if_bge.c bge_devices) */
static const uint16_t kDevices[] = { 0x16b0, 0x1682, 0x16b4, 0x1686, 0x16b1, 0x16b7, 0x16b5, 0x16b3 };

/* ---- callbacks from the port */

static void bgeInput(void *ctx, const uint8_t *data, int len, int csum) { ((AnathemaBGE *)ctx)->input(data, len, csum); }
static void bgeBusMaster(void *ctx, int on) { ((AnathemaBGE *)ctx)->busMaster(on != 0); }
static void bgeTxDone(void *ctx) { ((AnathemaBGE *)ctx)->txDone(); }
static void bgeLinkChg(void *ctx) { ((AnathemaBGE *)ctx)->updateLink(); }

uint32_t bge_pci_conf_read(void *tag, int reg) { return ((IOPCIDevice *)tag)->configRead32((UInt8)reg); }
void bge_pci_conf_write(void *tag, int reg, uint32_t val) { ((IOPCIDevice *)tag)->configWrite32((UInt8)reg, val); }

void AnathemaBGE::input(const uint8_t *data, int len, int csum) {
    if (len < 14 || len > BGE_MAX_FRAME + ETHER_VLAN_ENCAP_LEN) {
        sc.sc_ierrors++;
        return;
    }
    mbuf_t m = allocatePacket(len);
    if (!m || mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) != 0) {
        if (m) freePacket(m);
        sc.sc_ierrors++;
        return;
    }
    /* bge(4) reports IPv4 header and TCP/UDP results; a TCP/UDP checksum it does not vouch for is left unchecked */
    if (csum & BGE_RXCSUM_IP4) {
        UInt32 checked = kChecksumIP, good = (csum & BGE_RXCSUM_IP4_OK) ? kChecksumIP : 0;
        if (csum & BGE_RXCSUM_L4_OK) {
            UInt32 l4 = (csum & BGE_RXCSUM_TCP) ? kChecksumTCP : kChecksumUDP;
            checked |= l4;
            good |= l4;
        }
        setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
    }
    netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
    queued++;
    queuedBytes += len;
}

void AnathemaBGE::txDone() {
    if (queue && enabled) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- helpers */

bool AnathemaBGE::allocDma(DmaBlock &b, size_t bytes) {
    /* below 2 GiB: bge(4) gives these chips 32-bit DMA only, and Linux's tg3 keeps the 57766's descriptor memory
     * under 2^31 as a hardware workaround; every block here is kept there, for the whole family */
    b.md = anaDmaBelow(ANA_DMA_2G, bytes);
    if (!b.md || b.md->prepare() != kIOReturnSuccess) return false;
    b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
    if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess) return false;
    UInt64 offset = 0;
    IODMACommand::Segment64 seg;
    UInt32 n = 1;
    if (b.cmd->gen64IOVMSegments(&offset, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < bytes) return false;
    b.va = (uint8_t *)b.md->getBytesNoCopy();
    b.pa = seg.fIOVMAddr;
    if (!anaDmaIsBelow(ANA_DMA_2G, b.pa, bytes)) {
        LOG("DMA memory out of the chip's reach: 0x%llx", (unsigned long long)b.pa);
        return false;
    }
    bzero(b.va, bytes);
    return true;
}

void AnathemaBGE::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* report what bge(4)'s statchg concluded (BGE_STS_LINK) and what the PHY resolved */
void AnathemaBGE::updateLink() {
    bool up = enabled && BGE_STS_BIT(&sc, BGE_STS_LINK);
    if (up == linkUp && (!up || (sc.mii_media_active == linkMedia && sc.mii_fdx == linkFdx))) return;
    linkUp = up;
    linkMedia = sc.mii_media_active;
    linkFdx = sc.mii_fdx;
    if (!up) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    uint32_t speed = linkMedia == BGE_MEDIA_1000 ? 1000 : linkMedia == BGE_MEDIA_100 ? 100 : 10;
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
                               speed == 100 ? (linkFdx ? medium100f : medium100h) : (linkFdx ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex%s%s", speed, linkFdx ? "full" : "half", sc.mii_master ? ", master" : "",
        sc.bge_flowflags ? ", flow control" : "");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- interrupts and the timer, all on the work loop except the filter */

bool AnathemaBGE::interruptFilter(IOFilterInterruptEventSource *) {
    /* not sc_running: bge_init's COAL_NOW raises the first MSI before it is set, and in one-shot MSI mode the chip
     * sends no other until bge_intr has written the interrupt mailbox */
    if (!enabled) return false;
    /* ours if the status block moved or the chip says its interrupt is active, bge_intr's own test. For messages too: ones
     * that announce nothing woke the work loop each time, and an interrupt storm kept a processor busy. */
    struct bge_softc *s = &sc;
    bool news = (sc.bge_flags & BGE_TAGGED_STATUS) ? (sc.bge_status_block->bge_status_tag << 24) != sc.bge_lasttag
        : (sc.bge_status_block->bge_status & BGE_STATFLAG_UPDATED) != 0;
    return news || !(CSR_READ_4(s, BGE_PCI_PCISTATE) & BGE_PCISTATE_INTR_NOT_ACTIVE);
}

void AnathemaBGE::interrupt(IOInterruptEventSource *, int) {
    if (!enabled || !bge_begin(&sc, 200)) return;
    queued = queuedBytes = 0;
    bge_intr(&sc);
    if (queued) netif->flushInputQueue();
    uint32_t errs = sc.sc_ierrors - lastErrors;
    lastErrors = sc.sc_ierrors;
    if (stats) { stats->inputPackets += queued; stats->inputErrors += errs; }
    /* IONetworkingFamily on 27 does not feed the BSD input counters from inputPacket */
    if (queued || errs) ifnet_stat_increment_in(netif->getIfnet(), queued, queuedBytes, errs);
}

/* does the other side hold our transmitter with pause frames right now? */
bool AnathemaBGE::paused() {
    struct bge_softc *s = &sc;
    return (CSR_READ_4(s, BGE_RX_MODE) & BGE_RXMODE_FLOWCTL_ENABLE) && (CSR_READ_4(s, BGE_RX_STS) & BGE_RXSTAT_REMOTE_XOFFED);
}

void AnathemaBGE::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    if (anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, sc.sc_running)) LOG("the card lost its power, its settings are back");
    if (int r = bge_recover(&sc)) {
        if (r < 0) LOG("the card %s, trying again now and then", anaAnswers(&sc.sc_card) ? "cannot be set up" : "no longer answers");
        else if (r == 1) LOG("the card works again");
        txDone();
    }
    if (!sc.sc_running) {     /* nothing to serve, no register to ask */
        updateLink();
        src->setTimeoutMS(1000);
        return;
    }
    uint32_t coll = sc.sc_collisions;
    bge_tick(&sc);
    if (stats) stats->collisions += sc.sc_collisions - coll;
    /* anything a lost interrupt left behind, before the watchdog judges the ring. In one-shot mode the chip sends no other
     * MSI until bge_intr has written the mailbox: one lost, and nothing was received any more. */
    interrupt(NULL, 0);
    /* in place of OpenBSD's if_timer; a transmitter that pause frames hold back is no reason for a reset */
    if (txWatch.stalled(sc.bge_txcnt != 0, sc.bge_tx_saved_considx, !linkUp || paused())) {
        if (!sc.sc_card.pause) LOG("watchdog: nothing sent for %d s, tail %u head %u, %d frames: chip reset", ANA_TX_TIMEOUT, sc.bge_tx_prodidx,
            sc.bge_tx_saved_considx, sc.bge_txcnt);
        if (stats) stats->outputErrors++;
        bge_fault(&sc);
    }
    updateLink();
    src->setTimeoutMS(1000);
}

/* ---- IOKit glue */

bool AnathemaBGE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaBGE::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaBGE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaBGE::start(IOService *provider) {
    if (anxOff("bge")) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID), dev = pci->configRead16(kIOPCIConfigDeviceID);
    bool known = false;
    for (auto d : kDevices)
        if (vendor == 0x14e4 && d == dev) known = true;
    if (!known) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map the register BAR"); goto fail; }

    strlcpy(sc.bge_dev.dv_xname, "AnathemaBGE", sizeof(sc.bge_dev.dv_xname));
    sc.bge_bhandle = (bus_space_handle_t)map->getVirtualAddress();
    sc.bge_pa.pa_tag = pci;
    sc.sc_product = dev;
    sc.sc_ctx = this;
    sc.sc_input = bgeInput;
    sc.sc_txdone = bgeTxDone;
    sc.sc_busmaster = bgeBusMaster;
    sc.sc_linkchg = bgeLinkChg;

    if (!allocDma(stdRing, BGE_STD_RX_RING_CNT * sizeof(struct bge_rx_bd)) ||
        !allocDma(retRing, BGE_RETURN_RING_CNT * sizeof(struct bge_rx_bd)) ||
        !allocDma(txRing, BGE_TX_RING_CNT * sizeof(struct bge_tx_bd)) || !allocDma(statusBlock, 4096)) {
        LOG("cannot allocate the rings");
        goto fail;
    }
    for (int i = 0; i < RX_BLOCKS; i++) {
        if (!allocDma(rxBufs[i], 65536)) { LOG("cannot allocate receive buffers"); goto fail; }
        for (int j = 0; j < BUFS_PER_BLOCK; j++) {
            sc.bge_rx_buf[i * BUFS_PER_BLOCK + j] = rxBufs[i].va + j * BGE_BUF_SIZE;
            sc.bge_rx_buf_pa[i * BUFS_PER_BLOCK + j] = rxBufs[i].pa + j * BGE_BUF_SIZE;
        }
    }
    for (int i = 0; i < TX_BLOCKS; i++) {
        if (!allocDma(txBufs[i], 65536)) { LOG("cannot allocate send buffers"); goto fail; }
        for (int j = 0; j < BUFS_PER_BLOCK; j++) {
            sc.bge_tx_buf[i * BUFS_PER_BLOCK + j] = txBufs[i].va + j * BGE_BUF_SIZE;
            sc.bge_tx_buf_pa[i * BUFS_PER_BLOCK + j] = txBufs[i].pa + j * BGE_BUF_SIZE;
        }
    }
    sc.bge_rx_std_ring = (struct bge_rx_bd *)stdRing.va;
    sc.bge_rx_std_ring_pa = stdRing.pa;
    sc.bge_rx_return_ring = (struct bge_rx_bd *)retRing.va;
    sc.bge_rx_return_ring_pa = retRing.pa;
    sc.bge_tx_ring = (struct bge_tx_bd *)txRing.va;
    sc.bge_tx_ring_pa = txRing.pa;
    sc.bge_status_block = (struct bge_status_block *)statusBlock.va;
    sc.bge_status_block_pa = statusBlock.pa;

    {
        /* if_bge.c bge_attach: PCI Express settings, then MSI */
        UInt8 pcie = 0;
        if (pci->findPCICapability(kIOPCICapabilityIDPCIExpress, &pcie) && pcie) {
            sc.bge_expcap = pcie;
            uint32_t reg = pci->configRead32(pcie + 0x04);           /* PCI_PCIE_DCAP */
            sc.bge_mps = 128 << (reg & 0x7);
            sc.bge_expmrq = (13 - 8) << 12;                           /* (fls(4096) - 8) << 12 */
            reg = pci->configRead32(pcie + 0x10);                    /* PCI_PCIE_LCSR: ASPM off */
            pci->configWrite32(pcie + 0x10, reg & ~0x3u);
            sc.bge_flags |= BGE_PCIE;
        }
        int index = 0, type = 0, msiIndex = -1;
        for (; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if (type & kIOInterruptTypePCIMessaged) { msiIndex = index; break; }
        if (msiIndex >= 0) sc.bge_flags |= BGE_MSI;

        if (bge_attach_chip(&sc) != 0) { LOG("chip setup failed"); goto fail; }

        irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaBGE::interrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaBGE::interruptFilter),
            provider, msiIndex >= 0 ? msiIndex : 0);
    }
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { LOG("cannot register the interrupt"); goto fail; }
    irq->enable();
    anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaBGE::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    {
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

    queue = getOutputQueue();
    if (!queue) { LOG("cannot create the output queue"); goto fail; }
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (14e4:%04x, chip id 0x%08x), %s, %s, address %02x:%02x:%02x:%02x:%02x:%02x", bge_chipname(&sc), dev,
        sc.bge_chipid, (sc.bge_flags & BGE_PCIE) ? "PCIe" : "PCI", (sc.bge_flags & BGE_MSI) ? "MSI" : "legacy interrupt",
        sc.sc_enaddr[0], sc.sc_enaddr[1], sc.sc_enaddr[2], sc.sc_enaddr[3], sc.sc_enaddr[4], sc.sc_enaddr[5]);
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaBGE::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (sc.bge_bhandle && enabled) {
        enabled = false;
        sc.sc_up = 0;
        bge_stop(&sc, 0);
    }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, stdRing.md != NULL, "AnathemaBGE");
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaBGE::free() {
    freeDma(stdRing);
    freeDma(retRing);
    freeDma(txRing);
    freeDma(statusBlock);
    for (auto &b : rxBufs) freeDma(b);
    for (auto &b : txBufs) freeDma(b);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaBGE::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaBGE::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    linkUp = false;
    sc.sc_up = 1;
    bge_init(&sc);
    LOG("enabled (%s status)", (sc.bge_flags & BGE_TAGGED_STATUS) ? "tagged" : "untagged");
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    updateLink();
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    enabled = false;
    sc.sc_up = 0;
    bge_stop(&sc, 0);
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid);
    LOG("disabled");
    return kIOReturnSuccess;
}

/* called by the gated output queue, so it is serialised with the interrupt handler on the work loop (bge_start) */
UInt32 AnathemaBGE::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !sc.sc_running || !BGE_STS_BIT(&sc, BGE_STS_LINK) || len == 0 ||
        len > BGE_MAX_FRAME + ETHER_VLAN_ENCAP_LEN) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (!bge_tx_space(&sc, 0)) {
        bge_txeof(&sc);
        if (!bge_tx_space(&sc, 0)) return kIOReturnOutputStall;
    }
    unsigned int idx = sc.bge_tx_prodidx % BGE_TX_RING_CNT;
    if (sc.bge_tx_used[idx]) return kIOReturnOutputStall;
    if (mbuf_copydata(m, 0, len, sc.bge_tx_buf[idx]) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);

    int txinc = 0;
    if (bge_encap(&sc, (int)len, &txinc) != 0) {
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    bge_tx_commit(&sc, txinc);
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again.
 */
IOReturn AnathemaBGE::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

IOReturn AnathemaBGE::setPowerState(unsigned long state, IOService *) {
    if (state && asleep) {
        pci->setMemoryEnable(true);
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    asleep = state == 0;
    anaPCIBackForget(&back);     /* macOS keeps its own copy over the sleep, in the same place */
    return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaBGE::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaBGE::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, sc.sc_enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(sc.sc_enaddr, addr->bytes, ETHER_ADDR_LEN);
    if (sc.sc_running) bge_init(&sc);   /* bge_init loads BGE_MAC_ADDR1; if it fails, tick() tries again */
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::setPromiscuousMode(bool active) {
    sc.sc_promisc = active;
    if (sc.sc_running) bge_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::setMulticastMode(bool active) {
    if (!active) { sc.sc_mcast_cnt = 0; sc.sc_allmulti = 0; }
    if (sc.sc_running) bge_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    sc.sc_allmulti = count > BGE_MAX_MCAST;
    sc.sc_mcast_cnt = sc.sc_allmulti ? 0 : count;
    for (int i = 0; i < sc.sc_mcast_cnt; i++) memcpy(sc.sc_mcast[i], addrs[i].bytes, ETHER_ADDR_LEN);
    if (sc.sc_running) bge_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = isOutput ? 0 : (kChecksumIP | kChecksumTCP | kChecksumUDP);
    return kIOReturnSuccess;
}

IOReturn AnathemaBGE::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        sc.mii_media_sel = BGE_MEDIA_AUTO;
    } else {
        sc.mii_media_sel = medium == medium1000 ? BGE_MEDIA_1000 :
                           (medium == medium100h || medium == medium100f) ? BGE_MEDIA_100 : BGE_MEDIA_10;
        sc.mii_media_sel_fdx = medium == medium1000 || medium == medium100f || medium == medium10f;
    }
    setSelectedMedium(medium);
    if (sc.sc_running && bge_begin(&sc, 1000)) {
        bge_ifmedia_upd(&sc);
        updateLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaBGE::newVendorString() const { return OSString::withCString("Broadcom"); }
const OSString *AnathemaBGE::newModelString() const { return OSString::withCString(bge_chipname((struct bge_softc *)&sc)); }
