/* AnathemaRGE: Anathema's driver for Realtek's RTL8125 2.5 gigabit family (RTL8125A, RTL8125B, RTL8125D) and the
 * RTL8126 5 gigabit chip, as an IOEthernetController. This file is the IOKit side, written for Anathema after
 * AnathemaGbE and the rtl8111 port's AnathemaRE.cpp (same structure); the chip is handled by the port of OpenBSD's
 * rge(4) in rge.cpp and rge_r26.cpp (ISC licence, see their headers).
 *
 * Design: one TX and one RX ring of 256 32-byte descriptors (16-byte ones on the RTL8126), each slot with a fixed
 * 2 KB DMA buffer that frames are copied through, so no mbuf is ever handed to the chip. Receive checksums are reported; transmit checksums are left
 * to the stack. No TSO, no jumbo frames, no hardware VLAN tagging, no wake-on-LAN.
 *
 * Revisions rge(4) does not know (the RTL8125CP, 0x708, and the 8125BP) make start() fail, so IOKit goes on to the
 * next driver that matches, Apple's AppleEthernetRL, which takes the 8125CP. */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOEthernetStats.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include "rge_var.h"

#define LOG(fmt, ...) IOLog("AnathemaRGE: " fmt "\n", ##__VA_ARGS__)

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

class AnathemaRGE : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaRGE)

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
    UInt32 outputPacket(mbuf_t m, void *param) override;

    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setHardwareAddress(const IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

    /* called from the rge(4) port through struct rge_softc */
    void input(const uint8_t *data, int len, int csum, int vtag);
    void txDone();
    void inputError() { if (stats) stats->inputErrors++; }
    void outputError(int collision) {
        if (!stats) return;
        if (collision) stats->collisions++;
        else stats->outputErrors++;
    }

private:
    struct rge_softc sc;
    IOPCIDevice *pci;
    IOMemoryMap *map;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    IOEthernetStats *etherStats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000, *medium2500,
        *medium5000;

    DmaBlock txRing, rxRing, txBuf, rxBuf, statsBlock;
    uint32_t queued;
    bool enabled;
    int linkSpeed;
    int linkFdx;

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    void updateLink();
    void updateStats();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaRGE, IOEthernetController)

/* ---- callbacks from the port */

static void rgeInput(void *ctx, const uint8_t *data, int len, int csum, int vtag) {
    ((AnathemaRGE *)ctx)->input(data, len, csum, vtag);
}
static void rgeTxDone(void *ctx) { ((AnathemaRGE *)ctx)->txDone(); }
static void rgeInputError(void *ctx) { ((AnathemaRGE *)ctx)->inputError(); }
static void rgeOutputError(void *ctx, int collision) { ((AnathemaRGE *)ctx)->outputError(collision); }
static uint32_t cfgRead32(void *ctx, int off) { return ((IOPCIDevice *)ctx)->extendedConfigRead32((IOByteCount)off); }
static void cfgWrite32(void *ctx, int off, uint32_t v) { ((IOPCIDevice *)ctx)->extendedConfigWrite32((IOByteCount)off, v); }

void AnathemaRGE::input(const uint8_t *data, int len, int csum, int vtag) {
    if (len < 14 || len > RGE_MAX_FRAME) {
        if (stats) stats->inputErrors++;
        return;
    }
    mbuf_t m = allocatePacket(len);
    if (!m || mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) != 0) {
        if (m) freePacket(m);
        if (stats) stats->inputErrors++;
        return;
    }
    /* IOKit's TCP/IP checksum flags cover IPv4 only */
    if (csum & RGE_RXCSUM_IP4) {
        UInt32 checked = kChecksumIP, good = (csum & RGE_RXCSUM_IP4_OK) ? kChecksumIP : 0;
        if (csum & RGE_RXCSUM_L4) {
            UInt32 l4 = (csum & RGE_RXCSUM_TCP) ? kChecksumTCP : kChecksumUDP;
            checked |= l4;
            if (csum & RGE_RXCSUM_L4_OK) good |= l4;
        }
        setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
    }
    netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
    queued++;
    if (stats) stats->inputPackets++;
}

void AnathemaRGE::txDone() {
    if (queue && enabled) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- helpers */

bool AnathemaRGE::allocDma(DmaBlock &b, size_t bytes) {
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

void AnathemaRGE::freeDma(DmaBlock &b) {
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* the link as the MAC reports it (rge_ifmedia_sts / rge_link_state) */
void AnathemaRGE::updateLink() {
    int fdx = 0, speed = enabled ? rge_link_speed(&sc, &fdx) : 0;
    if (speed == linkSpeed && (!speed || fdx == linkFdx)) return;
    linkSpeed = speed;
    linkFdx = fdx;
    if (!speed) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    const IONetworkMedium *m = speed == 5000 ? medium5000 : speed == 2500 ? medium2500 : speed == 1000 ? medium1000 :
                               speed == 100 ? (fdx ? medium100f : medium100h) : (fdx ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %d Mbit/s %s duplex", speed, fdx ? "full" : "half");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* the chip's tally counters, for the Ethernet-specific statistics */
void AnathemaRGE::updateStats() {
    if (!etherStats || rge_stats_read(&sc) != 0) return;
    const struct rge_stats *t = sc.rge_stats;
    etherStats->dot3StatsEntry.alignmentErrors = OSSwapLittleToHostInt16(t->rge_fae);
    etherStats->dot3StatsEntry.singleCollisionFrames = OSSwapLittleToHostInt32(t->rge_tx_1col);
    etherStats->dot3StatsEntry.multipleCollisionFrames = OSSwapLittleToHostInt32(t->rge_tx_mcol);
    etherStats->dot3StatsEntry.missedFrames = OSSwapLittleToHostInt16(t->rge_miss_pkt);
    etherStats->dot3TxExtraEntry.underruns = OSSwapLittleToHostInt16(t->rge_tx_undrn);
}

/* ---- interrupts and the timer, all on the work loop except the filter */

bool AnathemaRGE::interruptFilter(IOFilterInterruptEventSource *) {
    if (!sc.sc_running) return false;
    uint32_t status = RGE_READ_4(&sc, RGE_ISR);
    if (status == 0xffffffff || !(status & sc.rge_intrs)) return false;   /* gone, or a shared line not ours */
    RGE_WRITE_4(&sc, RGE_IMR, 0);                                         /* rge_intr turns it back on */
    return true;
}

void AnathemaRGE::interrupt(IOInterruptEventSource *, int) {
    if (!enabled) return;
    queued = 0;
    rge_intr(&sc);
    if (queued) netif->flushInputQueue();
    if (RGE_READ_4(&sc, RGE_ISR) & RGE_ISR_LINKCHG) {
        RGE_WRITE_4(&sc, RGE_ISR, RGE_ISR_LINKCHG);
    }
    updateLink();
}

void AnathemaRGE::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    rge_tick(&sc);
    /* OpenBSD's if_timer: the stack counts it down once a second and calls rge_watchdog at zero */
    if (sc.sc_timer > 0 && --sc.sc_timer == 0) {
        LOG("watchdog timeout");
        if (stats) stats->outputErrors++;
        rge_init(&sc);
    }
    updateLink();
    updateStats();
    src->setTimeoutMS(1000);
}

/* ---- IOKit glue */

bool AnathemaRGE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaRGE::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaRGE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaRGE::start(IOService *provider) {
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    if (pci->configRead16(kIOPCIConfigVendorID) != 0x10ec ||
        (pci->configRead16(kIOPCIConfigDeviceID) != 0x8125 && pci->configRead16(kIOPCIConfigDeviceID) != 0x8126))
        return false;

    /* rge(4) maps the 64-bit memory BAR at 0x18 first, else the 32-bit one at 0x14 */
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    if (!map) map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
    if (!map) { LOG("cannot map the register BAR"); return false; }
    sc.rge_regs = (volatile uint8_t *)map->getVirtualAddress();
    {
        uint32_t hwrev = RGE_READ_4(&sc, RGE_TXCFG) & RGE_TXCFG_HWREV;
        if (hwrev != 0x60900000 && hwrev != 0x64100000 && hwrev != 0x68800000 && hwrev != 0x68900000 &&
            hwrev != 0x64900000 && hwrev != 0x64a00000) {
            /* not one of the revisions rge(4) knows: leave it to the next driver (AppleEthernetRL) */
            LOG("revision 0x%08x is not one rge(4) handles, leaving the card", hwrev);
            return false;
        }
    }
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    pci->setBusMasterEnable(true);

    sc.sc_dev.dv_xname = "AnathemaRGE";
    sc.sc_ctx = this;
    sc.sc_input = rgeInput;
    sc.sc_txdone = rgeTxDone;
    sc.sc_ierror = rgeInputError;
    sc.sc_oerror = rgeOutputError;
    sc.sc_cfg_read32 = cfgRead32;
    sc.sc_cfg_write32 = cfgWrite32;
    sc.sc_cfg_ctx = pci;

    if (!allocDma(txRing, RGE_TX_CNT * sizeof(struct rge_tx_desc)) ||
        !allocDma(rxRing, RGE_RX_CNT * sizeof(struct rge_rx_desc)) ||
        !allocDma(txBuf, RGE_TX_CNT * RGE_BUF_SIZE) || !allocDma(rxBuf, RGE_RX_CNT * RGE_BUF_SIZE) ||
        !allocDma(statsBlock, 4096)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    sc.rge_tx_list = (struct rge_tx_desc *)txRing.va;
    sc.rge_tx_list_pa = txRing.pa;
    sc.rge_rx_list = (struct rge_rx_desc *)rxRing.va;
    sc.rge_rx_list_pa = rxRing.pa;
    sc.rge_tx_buf = txBuf.va;
    sc.rge_tx_buf_pa = txBuf.pa;
    sc.rge_rx_buf = rxBuf.va;
    sc.rge_rx_buf_pa = rxBuf.pa;
    sc.rge_stats = (struct rge_stats *)statsBlock.va;
    sc.rge_stats_pa = statsBlock.pa;

    {
        /* rge(4) takes MSI-X or MSI vector 0 when there is one */
        int index = 0, type = 0, msiIndex = -1;
        for (; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if (type & kIOInterruptTypePCIMessaged) { msiIndex = index; break; }
        if (msiIndex >= 0) sc.rge_flags |= RGE_FLAG_MSI;
        UInt8 pcie = 0;
        if (pci->findPCICapability(kIOPCICapabilityIDPCIExpress, &pcie)) sc.sc_pcie_off = pcie;
        irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaRGE::interrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaRGE::interruptFilter),
            provider, msiIndex >= 0 ? msiIndex : 0);
    }
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { LOG("cannot register the interrupt"); goto fail; }

    if (rge_attach(&sc) != 0) { LOG("chip init failed"); goto fail; }
    irq->enable();

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaRGE::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    {
        media = OSDictionary::withCapacity(8);
        if (!media) goto fail;
        struct { const IONetworkMedium **slot; IOMediumType type; uint64_t speed; } list[] = {
            {&mediumAuto, kIOMediumEthernetAuto, 0},
            {&medium10h, kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10000000},
            {&medium10f, kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000},
            {&medium100h, kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100000000},
            {&medium100f, kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000},
            {&medium1000, kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000},
            {&medium2500, kIOMediumEthernet2500BaseT | kIOMediumOptionFullDuplex, 2500000000ULL},
            {&medium5000, kIOMediumEthernet5000BaseT | kIOMediumOptionFullDuplex, 5000000000ULL},
        };
        for (auto &e : list) {
            if (e.slot == &medium5000 && !RGE_TYPE_R26(&sc)) continue;   /* 5GBASE-T: the RTL8126 only */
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
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (rev 0x%08x), %02x:%02x:%02x:%02x:%02x:%02x, %s", sc.rge_chipname, sc.rge_hwrev,
        sc.sc_enaddr[0], sc.sc_enaddr[1], sc.sc_enaddr[2], sc.sc_enaddr[3], sc.sc_enaddr[4], sc.sc_enaddr[5],
        (sc.rge_flags & RGE_FLAG_MSI) ? "MSI" : "legacy interrupt");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaRGE::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (sc.rge_regs && enabled) {
        enabled = false;
        rge_stop(&sc);
    }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaRGE::free() {
    freeDma(txRing);
    freeDma(rxRing);
    freeDma(txBuf);
    freeDma(rxBuf);
    freeDma(statsBlock);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaRGE::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    data = interface->getParameter(kIOEthernetStatsKey);
    if (data) etherStats = (IOEthernetStats *)data->getBuffer();
    return true;
}

IOReturn AnathemaRGE::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    linkSpeed = 0;
    if (rge_init(&sc) != 0) LOG("init failed");
    LOG("enabled");
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    updateLink();
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    enabled = false;
    rge_stop(&sc);
    linkSpeed = 0;
    setLinkStatus(kIONetworkLinkValid);
    LOG("disabled");
    return kIOReturnSuccess;
}

/* called by the gated output queue, so it is serialised with the interrupt handler on the work loop (rge_start) */
UInt32 AnathemaRGE::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !sc.sc_running || !linkSpeed || len == 0 || len > RGE_MAX_FRAME) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (rge_tx_free(&sc) < 2) {
        rge_txeof(&sc);
        if (rge_tx_free(&sc) < 2) return kIOReturnOutputStall;
    }
    int idx = sc.rge_txq_prodidx;
    if (mbuf_copydata(m, 0, len, sc.rge_tx_buf + (size_t)idx * RGE_BUF_SIZE) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);

    int used = rge_encap(&sc, idx, (int)len);
    sc.rge_txq_prodidx = (idx + used) % RGE_TX_CNT;
    sc.sc_timer = 5;
    rge_txstart(&sc);
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

IOReturn AnathemaRGE::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, sc.sc_enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(sc.sc_enaddr, addr->bytes, ETHER_ADDR_LEN);
    if (enabled) rge_init(&sc);   /* rge_init writes MAC0/MAC4 with the config registers unlocked */
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::setPromiscuousMode(bool active) {
    sc.sc_promisc = active;
    if (sc.sc_running) rge_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::setMulticastMode(bool active) {
    if (!active) { sc.sc_mcast_cnt = 0; sc.sc_allmulti = 0; }
    if (sc.sc_running) rge_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    sc.sc_allmulti = count > RGE_MAX_MCAST;
    sc.sc_mcast_cnt = sc.sc_allmulti ? 0 : count;
    for (UInt32 i = 0; i < sc.sc_mcast_cnt; i++) memcpy(sc.sc_mcast[i], addrs[i].bytes, ETHER_ADDR_LEN);
    if (sc.sc_running) rge_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = isOutput ? 0 : (kChecksumIP | kChecksumTCP | kChecksumUDP);
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        sc.sc_media = RGE_MEDIA_AUTO;
    } else {
        sc.sc_media = medium == medium5000 ? RGE_MEDIA_5000 : medium == medium2500 ? RGE_MEDIA_2500 :
                      medium == medium1000 ? RGE_MEDIA_1000 :
                      (medium == medium100h || medium == medium100f) ? RGE_MEDIA_100 : RGE_MEDIA_10;
        sc.sc_media_fdx = medium == medium5000 || medium == medium2500 || medium == medium1000 ||
                          medium == medium100f || medium == medium10f;
    }
    setSelectedMedium(medium);
    if (enabled) {
        rge_ifmedia_upd(&sc);
        updateLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaRGE::newVendorString() const { return OSString::withCString("Realtek"); }
const OSString *AnathemaRGE::newModelString() const {
    return OSString::withCString(sc.rge_chipname ? sc.rge_chipname : "RTL8125");
}
