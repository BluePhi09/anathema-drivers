/* AnathemaMSK: Anathema's driver for Marvell's Yukon-2 gigabit Ethernet family (88E8057 Yukon Ultra 2, 88E8040 FE+,
 * 88E8053/8055/8056 EC/EC Ultra and the other parts OpenBSD's msk(4) drives), as an IOEthernetController. This file
 * is the IOKit side, written for Anathema after AnathemaGbE and AnathemaRE; the chip is handled by the port of
 * OpenBSD's msk(4) in msk.cpp and eephy.cpp (BSD licences, see their headers).
 *
 * Design: one RX and one async TX list-element ring of 256 entries and a 1024-entry status list; every ring slot
 * owns a fixed 2 KB DMA buffer that frames are copied through (as AnathemaGbE does), so no mbuf is ever handed to the
 * chip, and all DMA memory sits below 4 GiB. One port. No checksum offload, no TSO, no jumbo frames, no hardware VLAN
 * tagging, no wake-on-LAN (msk(4) offers none of them either). */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/pci_quiet.h"
#include "../shared/tx_watch.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <net/kpi_interface.h>
#include <sys/kpi_mbuf.h>
#include "msk_var.h"
#include "../shared/anx_off.h"

#undef printf
#define LOG(fmt, ...) IOLog("AnathemaMSK: " fmt "\n", ##__VA_ARGS__)

void msk_led_on(struct sk_softc *);

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

class AnathemaMSK : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaMSK)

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

    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

    /* called from the msk(4) port through struct sk_if_softc */
    void input(const uint8_t *data, int len);
    void busMaster(bool on) { anaPCIMaster(pci, on); }
    void txDone();
    void inputError() { if (stats) stats->inputErrors++; ierrors++; }

private:
    struct sk_softc sc;
    struct sk_if_softc sc_if;
    IOPCIDevice *pci;
    IOMemoryMap *map;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    DmaBlock ring, statusRing, txBuf, rxBuf;
    uint32_t queued, queuedBytes, ierrors;
    bool enabled;
    bool linkUp;
    AnaTxWatch txWatch;
    enum msk_media linkMedia;
    int linkFdx;
    char modelName[48];

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    void updateLink();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaMSK, IOEthernetController)

/* the Yukon-2 PCI IDs msk(4) attaches to (OpenBSD if_msk.c mskc_devices); the 88E8036/8053 get no MSI there */
static const struct { uint16_t vendor, device; bool nomsi; } kDevices[] = {
    {0x1186, 0x4001, false}, {0x1186, 0x4b02, false}, {0x1186, 0x4b03, false}, {0x1186, 0x4b00, false},
    {0x11ab, 0x4340, false}, {0x11ab, 0x4341, false}, {0x11ab, 0x4342, false}, {0x11ab, 0x4343, false},
    {0x11ab, 0x4344, false}, {0x11ab, 0x4345, false}, {0x11ab, 0x4346, false}, {0x11ab, 0x4347, false},
    {0x11ab, 0x4350, false}, {0x11ab, 0x4351, true},  {0x11ab, 0x4352, false}, {0x11ab, 0x4353, false},
    {0x11ab, 0x4354, false}, {0x11ab, 0x4355, false}, {0x11ab, 0x4356, false}, {0x11ab, 0x4357, false},
    {0x11ab, 0x435a, false}, {0x11ab, 0x4360, false}, {0x11ab, 0x4361, false}, {0x11ab, 0x4362, true},
    {0x11ab, 0x4363, false}, {0x11ab, 0x4364, false}, {0x11ab, 0x4365, false}, {0x11ab, 0x4366, false},
    {0x11ab, 0x4367, false}, {0x11ab, 0x4368, false}, {0x11ab, 0x4369, false}, {0x11ab, 0x436a, false},
    {0x11ab, 0x436b, false}, {0x11ab, 0x436c, false}, {0x11ab, 0x436d, false}, {0x11ab, 0x4370, false},
    {0x11ab, 0x4380, false}, {0x11ab, 0x4381, false}, {0x11ab, 0x4382, false}, {0x1148, 0x9e00, false},
    {0x1148, 0x9000, false},
};

/* ---- callbacks from the port */

static void mskInput(void *ctx, const uint8_t *data, int len) { ((AnathemaMSK *)ctx)->input(data, len); }
static void mskBusMaster(void *ctx, int on) { ((AnathemaMSK *)ctx)->busMaster(on != 0); }
static void mskTxDone(void *ctx) { ((AnathemaMSK *)ctx)->txDone(); }
static void mskInputError(void *ctx) { ((AnathemaMSK *)ctx)->inputError(); }

void AnathemaMSK::input(const uint8_t *data, int len) {
    mbuf_t m = allocatePacket(len);
    if (!m || mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) != 0) {
        if (m) freePacket(m);
        inputError();
        return;
    }
    netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
    queued++;
    queuedBytes += len;
    if (stats) stats->inputPackets++;
}

void AnathemaMSK::txDone() {
    if (queue && enabled) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- helpers */

bool AnathemaMSK::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB, so the high address msk(4) tracks with ADDR64 list elements never changes */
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

void AnathemaMSK::freeDma(DmaBlock &b) {
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* report what eephy(4) resolved */
void AnathemaMSK::updateLink() {
    struct msk_mii *mii = &sc_if.sk_mii;
    bool up = enabled && mii->mii_link && mii->mii_media_active != MSK_MEDIA_NONE;
    if (up == linkUp && (!up || (mii->mii_media_active == linkMedia && mii->mii_fdx == linkFdx))) return;
    linkUp = up;
    linkMedia = mii->mii_media_active;
    linkFdx = mii->mii_fdx;
    if (!up) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    uint32_t speed = linkMedia == MSK_MEDIA_1000 ? 1000 : linkMedia == MSK_MEDIA_100 ? 100 : 10;
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
                               speed == 100 ? (linkFdx ? medium100f : medium100h) : (linkFdx ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex%s", speed, linkFdx ? "full" : "half", mii->mii_master ? ", master" : "");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- interrupts and the timer, all on the work loop except the filter */

bool AnathemaMSK::interruptFilter(IOFilterInterruptEventSource *) {
    if (!enabled) return false;
    return msk_intr_filter(&sc) != 0;   /* the ISSR2 read masks the chip's interrupt until msk_intr writes ICR */
}

void AnathemaMSK::interrupt(IOInterruptEventSource *, int) {
    if (!enabled) {
        CSR_WRITE_4(&sc, SK_Y2_ICR, 2);
        return;
    }
    queued = queuedBytes = ierrors = 0;
    msk_intr(&sc);
    if (queued) {
        netif->flushInputQueue();
        /* IONetworkingFamily on 27 no longer feeds the BSD input counters (netstat -I) itself */
        ifnet_stat_increment_in(netif->getIfnet(), queued, queuedBytes, ierrors);
    } else if (ierrors) {
        ifnet_stat_increment_in(netif->getIfnet(), 0, 0, ierrors);
    }
}

void AnathemaMSK::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    msk_tick(&sc_if);
    msk_fill_rx_tick(&sc_if);
    interrupt(NULL, 0);   /* anything a lost interrupt left behind, before the watchdog judges the ring */
    /* in place of OpenBSD's if_timer */
    if (txWatch.stalled(sc_if.sk_cdata.sk_tx_prod != sc_if.sk_cdata.sk_tx_cons, sc_if.sk_cdata.sk_tx_cons, !linkUp)) {
        if (stats) stats->outputErrors++;
        msk_watchdog(&sc_if);
    }
    updateLink();
    src->setTimeoutMS(1000);
}

/* ---- IOKit glue */

bool AnathemaMSK::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaMSK::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaMSK::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaMSK::start(IOService *provider) {
    if (anxOff("msk")) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID), dev = pci->configRead16(kIOPCIConfigDeviceID);
    bool known = false, nomsi = false;
    for (auto &d : kDevices)
        if (d.vendor == vendor && d.device == dev) { known = true; nomsi = d.nomsi; }
    if (!known) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
    pci->setMemoryEnable(true);
    /* msk(4): the control/status registers in the memory BAR at 0x10 (SK_PCI_LOMEM) */
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map the register BAR"); goto fail; }

    sc.sk_dvname = "AnathemaMSK";
    sc.sk_bhandle = (bus_space_handle_t)map->getVirtualAddress();
    sc.sk_product = dev;
    sc_if.sk_dvname = "AnathemaMSK";
    sc_if.sk_ctx = this;
    sc_if.sk_input = mskInput;
    sc_if.sk_txdone = mskTxDone;
    sc_if.sk_busmaster = mskBusMaster;
    sc_if.sk_ierror = mskInputError;

    if (!allocDma(ring, sizeof(struct msk_ring_data)) ||
        !allocDma(statusRing, MSK_STATUS_RING_CNT * sizeof(uint64_t)) ||
        !allocDma(txBuf, (size_t)MSK_TX_RING_CNT * MSK_BUF_SIZE) ||
        !allocDma(rxBuf, (size_t)MSK_RX_RING_CNT * MSK_BUF_SIZE)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    sc.sk_status_ring = (uint64_t *)statusRing.va;
    sc.sk_status_pa = statusRing.pa;
    sc_if.sk_rdata = (struct msk_ring_data *)ring.va;
    sc_if.sk_ring_pa = ring.pa;
    sc_if.sk_tx_buf = txBuf.va;
    sc_if.sk_tx_buf_pa = txBuf.pa;
    sc_if.sk_rx_buf = rxBuf.va;
    sc_if.sk_rx_buf_pa = rxBuf.pa;

    if (mskc_attach(&sc) != 0) goto fail;
    if (sc.sk_macs > 1) LOG("dual-port card: only port A is used");

    {
        int index = 0, type = 0, msiIndex = -1;
        if (!nomsi) {
            for (; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
                if (type & kIOInterruptTypePCIMessaged) { msiIndex = index; break; }
        }
        irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaMSK::interrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaMSK::interruptFilter),
            provider, msiIndex >= 0 ? msiIndex : 0);
        if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { LOG("cannot register the interrupt"); goto fail; }
        LOG("%s%s%s (0x%x), %04x:%04x, %s", sc.sk_name, sc.sk_revstr ? " rev. " : "",
            sc.sk_revstr ? sc.sk_revstr : "", sc.sk_rev, vendor, dev, msiIndex >= 0 ? "MSI" : "legacy interrupt");
    }
    snprintf(modelName, sizeof(modelName), "%s", sc.sk_name);

    msk_attach(&sc, &sc_if);
    msk_led_on(&sc);
    irq->enable();
    anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaMSK::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    {
        bool gig = sc.sk_type != SK_YUKON_FE && sc.sk_type != SK_YUKON_FE_P;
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
            if (e.slot == &medium1000 && !gig) continue;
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
    LOG("address %02x:%02x:%02x:%02x:%02x:%02x, PHY %s", sc_if.sk_enaddr[0], sc_if.sk_enaddr[1], sc_if.sk_enaddr[2],
        sc_if.sk_enaddr[3], sc_if.sk_enaddr[4], sc_if.sk_enaddr[5],
        sc_if.sk_mii.mii_name ? sc_if.sk_mii.mii_name : "none");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaMSK::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (sc.sk_bhandle && enabled) {
        enabled = false;
        msk_stop(&sc_if, 0);
    }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaMSK::free() {
    freeDma(ring);
    freeDma(statusRing);
    freeDma(txBuf);
    freeDma(rxBuf);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaMSK::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaMSK::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    linkUp = false;
    msk_init(&sc_if);
    LOG("enabled");
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    updateLink();
    return kIOReturnSuccess;
}

IOReturn AnathemaMSK::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    enabled = false;
    msk_stop(&sc_if, 0);
    sc_if.if_flags &= ~IFF_UP;
    eephy_service(&sc_if, MII_DOWN);
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid);
    LOG("disabled");
    return kIOReturnSuccess;
}

/* called by the gated output queue, so it is serialised with the interrupt handler on the work loop (msk_start) */
UInt32 AnathemaMSK::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !(sc_if.if_flags & IFF_RUNNING) || !linkUp || len == 0 || len > MSK_MAX_FRAME) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    /* msk_start keeps SK_NTXSEG * 2 entries free; one frame here needs at most two */
    if (msk_tx_free(&sc_if) <= 4) return kIOReturnOutputStall;

    uint32_t prod = sc_if.sk_cdata.sk_tx_prod;
    unsigned int slot;
    unsigned int used = msk_encap(&sc_if, prod, (unsigned int)len, &slot);
    if (mbuf_copydata(m, 0, len, sc_if.sk_tx_buf + (size_t)slot * MSK_BUF_SIZE) != 0) {
        /* the list element is already written: send it as a runt the chip pads rather than unwind the ring */
        bzero(sc_if.sk_tx_buf + (size_t)slot * MSK_BUF_SIZE, len);
        if (stats) stats->outputErrors++;
    } else if (stats) {
        stats->outputPackets++;
    }
    freePacket(m);
    msk_txstart(&sc_if, (prod + used) % MSK_TX_RING_CNT);
    return kIOReturnOutputSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again.
 * The controller and the port's MAC and PHY each need their reset first, as OpenBSD's mskc_activate and msk_activate
 * do on resume.
 */
IOReturn AnathemaMSK::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

IOReturn AnathemaMSK::setPowerState(unsigned long state, IOService *) {
    if (state && asleep) {
        pci->setMemoryEnable(true);
        mskc_reset(&sc);
        msk_reset(&sc_if);
        msk_led_on(&sc);
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    asleep = state == 0;
    return IOPMAckImplied;
}

IOReturn AnathemaMSK::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, sc_if.sk_enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaMSK::setPromiscuousMode(bool active) {
    if (active) sc_if.if_flags |= IFF_PROMISC;
    else sc_if.if_flags &= ~IFF_PROMISC;
    if (sc_if.if_flags & IFF_RUNNING) msk_iff(&sc_if);
    return kIOReturnSuccess;
}

IOReturn AnathemaMSK::setMulticastMode(bool active) {
    if (!active) { sc_if.sk_mcast_cnt = 0; sc_if.if_flags &= ~IFF_ALLMULTI; }
    if (sc_if.if_flags & IFF_RUNNING) msk_iff(&sc_if);
    return kIOReturnSuccess;
}

IOReturn AnathemaMSK::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    if (count > MSK_MAX_MCAST) {
        sc_if.if_flags |= IFF_ALLMULTI;
        sc_if.sk_mcast_cnt = 0;
    } else {
        sc_if.if_flags &= ~IFF_ALLMULTI;
        sc_if.sk_mcast_cnt = count;
        for (UInt32 i = 0; i < count; i++) memcpy(sc_if.sk_mcast[i], addrs[i].bytes, ETHER_ADDR_LEN);
    }
    if (sc_if.if_flags & IFF_RUNNING) msk_iff(&sc_if);
    return kIOReturnSuccess;
}

IOReturn AnathemaMSK::selectMedium(const IONetworkMedium *medium) {
    struct msk_mii *mii = &sc_if.sk_mii;
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        mii->mii_media_sel = MSK_MEDIA_AUTO;
    } else {
        mii->mii_media_sel = medium == medium1000 ? MSK_MEDIA_1000 :
                             (medium == medium100h || medium == medium100f) ? MSK_MEDIA_100 : MSK_MEDIA_10;
        mii->mii_media_sel_fdx = medium == medium1000 || medium == medium100f || medium == medium10f;
    }
    setSelectedMedium(medium);
    if (enabled) {
        msk_mediachg(&sc_if);
        updateLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaMSK::newVendorString() const { return OSString::withCString("Marvell"); }
const OSString *AnathemaMSK::newModelString() const { return OSString::withCString(modelName[0] ? modelName : "Yukon-2"); }
