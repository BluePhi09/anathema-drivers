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
#include "../shared/rx_watch.h"
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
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
    bool enabled;       // the interface is up; the chip runs only while if_flags has IFF_RUNNING
    bool linkUp;
    bool cold;          // the chip may have lost its settings: up() resets it first
    bool lost;          // the log says that it does not work
    int lostAt;         // status list place whose report the chip says it wrote, a second ago
    unsigned unreported; // seconds in a row with a frame nobody reported
    unsigned unasked;   // seconds that found work without one interrupt since
    uint32_t idleIntrs; // interrupts in a row with nothing to do
    AnaTxWatch txWatch;
    AnaRxWatch rxWatch;
    AnaPCIBack back;
    enum msk_media linkMedia;
    int linkFdx;
    char modelName[48];

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    void updateLink();
    bool running() const { return (sc_if.if_flags & IFF_RUNNING) != 0; }
    bool up();
    void fault(const char *why);
    void recover();
    void second();
    void failed();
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
    if (queue && running()) queue->service(IOBasicOutputQueue::kServiceAsync);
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
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* report what eephy(4) resolved */
void AnathemaMSK::updateLink() {
    struct msk_mii *mii = &sc_if.sk_mii;
    bool up = running() && mii->mii_link && mii->mii_media_active != MSK_MEDIA_NONE;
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

/* ---- a chip that stopped answering, lost its power or tells nonsense (shared/net_card.h) */

/* Set the chip up. False: it does not take it and is stopped. */
bool AnathemaMSK::up() {
    bool reset = cold;
    cold = true;        /* until it runs: one that does not answer may have been without power by the time it does */
    if (!anaBegin(&sc.sk_card, 1500) || !msk_takes_writes(&sc)) return false;
    sc.sk_waitfails = 0;
    if (reset) {
        if (!mskc_reset(&sc)) return false;
        msk_reset(&sc_if);
        msk_led_on(&sc);
        if (sc_if.sk_mii.mii_phy >= 0) eephy_reset(&sc_if);
    }
    if (sc_if.sk_mii.mii_phy < 0) eephy_attach(&sc_if);
    if (!msk_init(&sc_if)) return false;
    cold = false;
    lostAt = -1;
    unreported = unasked = 0;
    idleIntrs = 0;
    return true;
}

void AnathemaMSK::fault(const char *why) {
    if (!sc.sk_card.pause) LOG("%s: chip reset", why);
    bool now = anaTrouble(&sc.sk_card);
    anaBegin(&sc.sk_card, 200);
    msk_stop(&sc_if, 0);
    cold = true;
    if (now) up();      /* if it fails, recover() tries again */
    updateLink();
    txDone();
}

void AnathemaMSK::failed() {
    if (!lost) LOG("the card %s, trying again now and then", anaAnswers(&sc.sk_card) ? "cannot be set up" : "no longer answers");
    lost = true;
}

/* once a second: is the card still there, and if it does not run, does it by now? */
void AnathemaMSK::recover() {
    bool takes = true;
    if (running()) {
        if (anaBegin(&sc.sk_card, 200)) {
            anaFine(&sc.sk_card);
            if (!sc.sk_card.pause) {
                sc.sk_waitsaid = false;
                if (lost) LOG("the card works again");
                lost = false;
            }
            return;
        }
        cold = true;    /* it may have been without power */
        msk_stop(&sc_if, 0);
        updateLink();
    } else if (!anaAgain(&sc.sk_card)) {
        return;
    } else if (!(takes = msk_takes_writes(&sc))) {      /* asked with four accesses, so it may be asked every few seconds */
    } else if (up()) {
        txDone();
        return;
    }
    if (takes) anaFailed(&sc.sk_card);
    else anaTrouble(&sc.sk_card);
    failed();
}

/* ---- interrupts and the timer, all on the work loop except the filter */

bool AnathemaMSK::interruptFilter(IOFilterInterruptEventSource *) {
    if (!running()) return false;
    return msk_intr_filter(&sc) != 0;   /* the ISSR2 read masks the chip's interrupt until msk_intr writes ICR */
}

void AnathemaMSK::interrupt(IOInterruptEventSource *src, int) {
    if (!running() || !anaBegin(&sc.sk_card, 200)) return;      /* gone: the next tick sees it too; msk_init lifts the mask */
    queued = queuedBytes = ierrors = 0;
    int served = msk_intr(&sc);
    if (queued) {
        netif->flushInputQueue();
        /* IONetworkingFamily on 27 no longer feeds the BSD input counters (netstat -I) itself */
        ifnet_stat_increment_in(netif->getIfnet(), queued, queuedBytes, ierrors);
    } else if (ierrors) {
        ifnet_stat_increment_in(netif->getIfnet(), 0, 0, ierrors);
    }
    if (sc.sk_wrong) { fault("a status report that cannot be"); return; }
    /* Work for the timer, second after second, and no interrupt in between: the chip has stopped asking. Everything would
     * still arrive, up to a second late. */
    if (src) unasked = 0;
    else if (served && ++unasked >= 3) { fault("interrupts do not come any more"); return; }
    /* A cause that never goes away calls us again at once, for ever, and a processor has nothing else to do. */
    if (served) idleIntrs = 0;
    else if (src && ++idleIntrs >= 200) fault("interrupts without end");
}

void AnathemaMSK::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    second();
    src->setTimeoutMS(1000);
}

void AnathemaMSK::second() {
    if (anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, running())) {
        LOG("the card lost its power, its settings are back");
        cold = true;
    }
    recover();
    if (!running()) return;
    msk_tick(&sc_if);
    if (sc.sk_waitfails >= MSK_DEAD_WAITS) { fault("the PHY does not answer"); return; }
    msk_fill_rx_tick(&sc_if);
    interrupt(NULL, 0);   /* anything a lost interrupt left behind, before the watchdog judges the ring */
    if (!running()) return;
    /* in place of OpenBSD's if_timer */
    /* a new ring begins with a descriptor that goes out together with the first frame: alone it is nothing to send */
    const struct msk_chain_data &c = sc_if.sk_cdata;
    bool none = c.sk_tx_prod == c.sk_tx_cons || (c.sk_tx_prod == 1 && c.sk_tx_cons == 0 && !c.sk_tx_busy[0]);
    if (txWatch.stalled(!none, c.sk_tx_cons, !linkUp)) {
        if (stats) stats->outputErrors++;
        fault("sending stands still");
        return;
    }
    int look = anaRxLook(&rxWatch, (uint32_t)sc.sk_status_idx, MSK_STATUS_RING_CNT,
        [this](uint32_t i) { return !msk_reported(&sc, (int)i); });
    if (look == kRxRestart) { fault("a status report is missing"); return; }
    /* all of them missing: the list looks idle, only the chip's own index tells */
    int at = msk_reports_lost(&sc) ? sc.sk_status_idx : -1;
    bool gone = at >= 0 && at == lostAt;
    lostAt = gone ? -1 : at;
    if (gone) { fault("status reports got lost"); return; }
    /* A frame is there before its report, for some microseconds. Longer, and all frames after it come one late. */
    if (msk_frame_waits(&sc_if) >= 0) {
        anaWait(&sc.sk_card, 900);
        if (msk_frame_waits(&sc_if) < 0) unreported = 0;
        else if (++unreported >= 2) { fault("a frame was never reported"); return; }
    } else {
        unreported = 0;
    }
    updateLink();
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
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    /* msk(4): the control/status registers in the memory BAR at 0x10 (SK_PCI_LOMEM) */
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map the register BAR"); goto fail; }

    sc.sk_dvname = "AnathemaMSK";
    sc.sk_bhandle = (bus_space_handle_t)map->getVirtualAddress();
    sc.sk_product = dev;
    sc.sk_card.alive = (volatile uint32_t *)(sc.sk_bhandle + (SK_CHIPVER & ~3u));      /* the chip's kind is never 0xff */
    lostAt = -1;
    unreported = unasked = 0;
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

    if (!anaBegin(&sc.sk_card, 3000)) { LOG("the card does not answer"); goto fail; }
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

    if (!msk_attach(&sc, &sc_if)) { LOG("the card cannot be set up"); goto fail; }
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
    enabled = false;
    if (sc.sk_card.alive && running()) msk_stop(&sc_if, 0);
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, ring.md != NULL, "AnathemaMSK");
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
    linkUp = lost = false;
    sc.sk_card.pause = sc.sk_card.next = 0;
    if (up()) {
        LOG("enabled");
    } else {            /* the interface is up all the same, and recover() keeps trying */
        anaFailed(&sc.sk_card);
        failed();
    }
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
    anaBegin(&sc.sk_card, 200);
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
    if (!running() || !linkUp || len == 0 || len > MSK_MAX_FRAME) {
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
 * do on resume: up() does it when cold is set.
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
        cold = true;        /* up() resets the controller, MAC and PHY; the card may not be awake yet */
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    asleep = state == 0;
    anaPCIBackForget(&back);     /* macOS keeps its own copy over the sleep, in the same place */
    return IOPMAckImplied;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaMSK::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaMSK::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, sc_if.sk_enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

/* msk_init_yukon() writes the address at each start; a running card gets it at once */
IOReturn AnathemaMSK::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(sc_if.sk_enaddr, addr->bytes, ETHER_ADDR_LEN);
    if (sc_if.if_flags & IFF_RUNNING) msk_set_lladdr(&sc_if);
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
    if (running() && anaBegin(&sc.sk_card, 200)) {
        msk_mediachg(&sc_if);
        updateLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaMSK::newVendorString() const { return OSString::withCString("Marvell"); }
const OSString *AnathemaMSK::newModelString() const { return OSString::withCString(modelName[0] ? modelName : "Yukon-2"); }
