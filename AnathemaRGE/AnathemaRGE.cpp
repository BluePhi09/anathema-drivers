/* AnathemaRGE: Anathema's driver for Realtek's RTL8125 2.5 gigabit family (RTL8125A, RTL8125B, RTL8125BP,
 * RTL8125D) and the
 * RTL8126 5 gigabit chip, as an IOEthernetController. This file is the IOKit side, written for Anathema after
 * AnathemaGbE and the rtl8111 port's AnathemaRE.cpp (same structure); the chip is handled by the port of OpenBSD's
 * rge(4) in rge.cpp and rge_r26.cpp (ISC licence, see their headers).
 *
 * Design: one TX ring of 256 and one RX ring of 1024 32-byte descriptors (16-byte ones on the RTL8126), each slot with a fixed
 * 2 KB DMA buffer that frames are copied through, so no mbuf is ever handed to the chip. Receive checksums are reported; transmit checksums are left
 * to the stack. No TSO, no jumbo frames, no hardware VLAN tagging, no wake-on-LAN.
 *
 * Revisions rge(4) does not know (the RTL8125CP, 0x708) make probe() fail, so IOKit goes on to the next driver that
 * matches, Apple's AppleEthernetRL. That one takes the 8125CP only: it refuses the 8125A, B, BP and D and the 8126
 * ("rl::start(270): err 0xe00002c7"), so without this driver those chips have no en0. */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/anx_off.h"
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include "../shared/pci_d3.h"
#include "../shared/rx_watch.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOEthernetStats.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <sys/random.h>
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
    IOService *probe(IOService *provider, SInt32 *score) override;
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

    IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    void systemWillShutdown(IOOptionBits specifier) override;

    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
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

    /* called from the rge(4) port through struct rge_softc */
    void input(const uint8_t *data, int len, int csum, int vtag);
    void busMaster(bool on) { anaPCIMaster(pci, on); }
    void txDone();
    void inputError() { inErrors++; }
    void outputError(int collision) {
        if (!stats) return;
        if (collision) stats->collisions++;
        else stats->outputErrors++;
    }

private:
    struct rge_softc sc;
    IOPCIDevice *pci;
    AnaPCIBack back;
    AnaRxWatch rxWatch;
    uint8_t bar;                        /* the one with the registers */
    IOMemoryMap *map;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOInterruptEventSource *kick;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    IOEthernetStats *etherStats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000, *medium2500,
        *medium5000;

    DmaBlock txRing, rxRing, txBuf, rxBuf, statsBlock;
    uint32_t queued, inBytes, inErrors;   /* of one pass over the chip */
    uint32_t txUnkicked;   /* frames in the ring the chip has not been told about */
    bool kickPending;
    bool enabled;
    bool touched;        /* rge_attach has written to the chip */
    bool attached;       /* the chip is set up: power changes before that have nothing to do */
    bool asleep;
    bool sleepsD3, shutdown;
    struct rge_lostintr lost;
    bool lossyLogged, noneLogged;
    uint32_t pollTicks;
    int linkSpeed;
    int linkFdx;
    struct rge_phystate phyState;
    uint32_t interrupts, linkUps, linkDowns, framesIn, framesOut, watchdogs, lostSeen;   /* since start, for the report */
    uint32_t stateTicks;
    uint32_t noLinkFor;   /* seconds since enable() without any link, stops at the first one */

    bool allocDma(DmaBlock &b, size_t bytes);
    bool allocPages(DmaBlock &b, uint64_t *pa, uint32_t pages);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    void serve();
    void restart(const char *why);
    void quiesce();
    void updateLink();
    void updateStats();
    void publishState(bool readPhy);
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void kickTx(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
    IOReturn powerGated(void *up, void *, void *, void *);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaRGE, IOEthernetController)

/* ---- callbacks from the port */

static void rgeInput(void *ctx, const uint8_t *data, int len, int csum, int vtag) {
    ((AnathemaRGE *)ctx)->input(data, len, csum, vtag);
}
static void rgeBusMaster(void *ctx, int on) { ((AnathemaRGE *)ctx)->busMaster(on != 0); }
static void rgeTxDone(void *ctx) { ((AnathemaRGE *)ctx)->txDone(); }
static void rgeInputError(void *ctx) { ((AnathemaRGE *)ctx)->inputError(); }
static void rgeOutputError(void *ctx, int collision) { ((AnathemaRGE *)ctx)->outputError(collision); }
static uint32_t cfgRead32(void *ctx, int off) { return ((IOPCIDevice *)ctx)->extendedConfigRead32((IOByteCount)off); }
static void cfgWrite32(void *ctx, int off, uint32_t v) { ((IOPCIDevice *)ctx)->extendedConfigWrite32((IOByteCount)off, v); }

static void rgeRandom(void *buf, unsigned len) { read_random(buf, len); }

/* out of D3, in case the firmware or Windows left the card there */
static void powerUp(IOPCIDevice *dev) {
    UInt8 pm = 0;
    if (dev->findPCICapability(kIOPCICapabilityIDPowerManagement, &pm) && rge_power_up(cfgRead32, cfgWrite32, dev, pm))
        LOG("the card was asleep (D3), woken");
}

void AnathemaRGE::input(const uint8_t *data, int len, int csum, int vtag) {
    if (len < 14 || len > RGE_MAX_FRAME) {
        inErrors++;
        return;
    }
    mbuf_t m = allocatePacket(len);
    if (!m || mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) != 0) {
        if (m) freePacket(m);
        inErrors++;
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
    inBytes += len;
}

/* serve the chip: hand up what it received and count it */
void AnathemaRGE::serve() {
    queued = inBytes = inErrors = 0;
    rge_intr(&sc);
    if (queued) netif->flushInputQueue();
    framesIn += queued;
    if (stats) { stats->inputPackets += queued; stats->inputErrors += inErrors; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0 (netstat -I showed no Ipkts), so feed them here;
     * output is counted by the stack itself */
    if (queued || inErrors) ifnet_stat_increment_in(netif->getIfnet(), queued, inBytes, inErrors);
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

/* pages that need not lie together: pa[] gets each one's address for the chip */
bool AnathemaRGE::allocPages(DmaBlock &b, uint64_t *pa, uint32_t pages) {
    b.md = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
        (vm_size_t)pages * 4096, 4096);
    if (!b.md || b.md->prepare() != kIOReturnSuccess) return false;
    b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 4096, IODMACommand::kMapped, 0, 4096);
    if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess) return false;
    for (uint32_t i = 0; i < pages; i++) {
        UInt64 offset = (UInt64)i * 4096;
        IODMACommand::Segment64 seg;
        UInt32 n = 1;
        if (b.cmd->gen64IOVMSegments(&offset, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < 4096 ||
            (seg.fIOVMAddr & 4095)) return false;
        pa[i] = seg.fIOVMAddr;
    }
    b.va = (uint8_t *)b.md->getBytesNoCopy();
    bzero(b.va, (size_t)pages * 4096);
    return true;
}

void AnathemaRGE::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* the link as the MAC reports it (rge_ifmedia_sts / rge_link_state) */
void AnathemaRGE::updateLink() {
    int fdx = 0, speed = enabled && sc.sc_running ? rge_link_speed(&sc, &fdx) : 0;
    if (speed == linkSpeed && (!speed || fdx == linkFdx)) return;
    linkSpeed = speed;
    linkFdx = fdx;
    if (!speed) {
        setLinkStatus(kIONetworkLinkValid);
        linkDowns++;
        LOG("link down");
        publishState(true);
        return;
    }
    const IONetworkMedium *m = speed == 5000 ? medium5000 : speed == 2500 ? medium2500 : speed == 1000 ? medium1000 :
                               speed == 100 ? (fdx ? medium100f : medium100h) : (fdx ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    linkUps++;
    LOG("link up, %d Mbit/s %s duplex", speed, fdx ? "full" : "half");
    publishState(true);
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* One line on the driver's registry entry with what a report needs when the boot lines are gone (try-driver.sh report,
 * ioreg -c AnathemaRGE). Runs on the work loop. The PHY is not read while there is a link, so not under traffic. */
void AnathemaRGE::publishState(bool readPhy) {
    char s[400];
    if (readPhy && enabled && !asleep && sc.sc_running) rge_phy_state(&sc, &phyState);
    snprintf(s, sizeof s, "link %d %s, ups %u, downs %u; in %u, out %u, missed by the chip %u, watchdog %u; interrupts %u, "
        "of the link %u, lost %u, polling %s; PHY %04x:%04x, microcode 0x%04x (found 0x%04x), status %04x/%04x, partner %04x/%04x",
        linkSpeed, !linkSpeed ? "none" : linkFdx ? "full" : "half", linkUps, linkDowns, framesIn, framesOut,
        sc.rge_stats ? OSSwapLittleToHostInt16(sc.rge_stats->rge_miss_pkt) : 0, watchdogs, interrupts, sc.sc_linkintrs,
        lostSeen, rge_polling(&lost) ? "yes" : "no", phyState.id >> 16, phyState.id & 0xffff, sc.rge_rcodenow,
        sc.rge_rcodefound < 0 ? 0 : sc.rge_rcodefound, phyState.physt, phyState.bmsr, phyState.partner, phyState.partner1g);
    setProperty("AnathemaRGE state", s);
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
    if (sc.rge_flags & RGE_FLAG_MSI) {                                    /* never shared: rge_intr reads the status */
        RGE_WRITE_4(&sc, RGE_IMR, 0);
        sc.sc_masked = 1;
        return true;
    }
    uint32_t status = RGE_READ_4(&sc, RGE_ISR);
    if (status == 0xffffffff || !(status & sc.rge_intrs)) return false;   /* gone, or a shared line not ours */
    RGE_WRITE_4(&sc, RGE_IMR, 0);                                         /* rge_intr turns it back on */
    sc.sc_masked = 1;
    return true;
}

void AnathemaRGE::interrupt(IOInterruptEventSource *, int) {
    if (!enabled || asleep) return;
    lost.seen++;
    interrupts++;
    serve();
    if (sc.sc_linkchg) {
        sc.sc_linkchg = 0;
        updateLink();
    }
}

/* rge_start rings the doorbell once for all the frames it takes off the queue. The output queue gives no sign of where a
 * run of frames ends, so a work-loop event rings it once the caller lets go of the work loop (AnathemaEM does the same),
 * and outputPacket every RGE_TX_KICK frames in a long run so the chip is never idle. */
#define RGE_TX_KICK 32
void AnathemaRGE::kickTx(IOInterruptEventSource *, int) {
    kickPending = false;
    if (!txUnkicked) return;
    txUnkicked = 0;
    if (enabled && !asleep && sc.sc_running) rge_txstart(&sc);
}

/* The chip stands still: one line with what it says of itself, then set it up again */
void AnathemaRGE::restart(const char *why) {
    if (!sc.sc_card.pause) LOG("%s: chip reset; tx prod %d cons %d, rx at %d (%08x), isr %08x imr %08x cmd %02x", why,
        sc.rge_txq_prodidx, sc.rge_txq_considx, sc.rge_rxq_considx, rge_rx_word(&sc, sc.rge_rxq_considx),
        RGE_READ_4(&sc, RGE_ISR), RGE_READ_4(&sc, RGE_IMR), RGE_READ_1(&sc, RGE_CMD));
    watchdogs++;
    if (stats) stats->outputErrors++;
    rge_fault(&sc);
    txUnkicked = 0;
    txDone();   /* the ring is empty now, and no interrupt will tell a stalled queue */
}

void AnathemaRGE::tick(IOTimerEventSource *src) {
    if (!enabled || asleep) return;
    if (anaPCIBack(&back, pci, bar, sc.sc_running)) LOG("the card lost its power, its settings are back");
    if (int r = rge_recover(&sc)) {
        if (r < 0) LOG("the card %s, trying again now and then", rge_gone(&sc) ? "no longer answers" : "cannot be set up");
        else if (r == 1) LOG("the card works again");
        else bzero(&lost, sizeof lost);
        txUnkicked = 0;
        txDone();
    }
    if (!sc.sc_running) {     /* nothing to serve, no register to ask */
        updateLink();
        src->setTimeoutMS(1000);
        return;
    }
    /* A board whose MSI never arrives would otherwise look like a dead network: serve the chip from here instead */
    if (rge_lost_intr(&sc, &lost)) {
        lostSeen++;
        serve();
        if (lost.missed == RGE_LOSTINTR_MAX) {
            if (!noneLogged) LOG("no %s arrives, polling the chip every 10 ms (slow; please report this board)",
                (sc.rge_flags & RGE_FLAG_MSI) ? "MSI" : "interrupt");
            noneLogged = true;
            lost.missed++;
        }
    }
    if (rge_polling(&lost) && !lossyLogged && lost.missed < RGE_LOSTINTR_MAX) {
        lossyLogged = true;
        LOG("some %s get lost, also looking at the chip every 10 ms (please report this board)",
            (sc.rge_flags & RGE_FLAG_MSI) ? "MSIs" : "interrupts");
    }
    if (rge_polling(&lost) && ++pollTicks % 100 != 0) {
        src->setTimeoutMS(10);
        return;
    }
    rge_tick(&sc);
    if (int look = anaRxLook(&rxWatch, sc.rge_rxq_considx, RGE_RX_CNT, [this](uint32_t i) { return rge_rx_word(&sc, i) & RGE_RDCMDSTS_OWN; })) {
        if (look == kRxServe) serve();
        else restart("receiving stands still");
    }
    /* OpenBSD's if_timer: the stack counts it down once a second and calls rge_watchdog at zero. Not without a link: the
     * frames wait for it then. */
    if (sc.sc_timer > 0 && linkSpeed == 0) sc.sc_timer = RGE_TX_TIMEOUT;
    if (sc.sc_timer > 0 && --sc.sc_timer == 0) {
        restart("nothing sent for a while");
    }
    updateLink();
    updateStats();
    if (noLinkFor < 1000) {
        if (linkSpeed) noLinkFor = 1000;
        else if (++noLinkFor == 10) {
            rge_phy_state(&sc, &phyState);
            LOG("no link for 10 s: PHY %04x:%04x, microcode 0x%04x (found 0x%04x), status 0x%04x/0x%04x, partner 0x%04x/0x%04x, "
                "%u link interrupts%s", phyState.id >> 16, phyState.id & 0xffff, sc.rge_rcodenow,
                sc.rge_rcodefound < 0 ? 0 : sc.rge_rcodefound, phyState.physt, phyState.bmsr, phyState.partner,
                phyState.partner1g, sc.sc_linkintrs,
                phyState.partner ? ": the other end answers" : ": nobody answers (cable?)");
        }
    }
    if (++stateTicks % 5 == 0) publishState(!linkSpeed);
    src->setTimeoutMS(rge_polling(&lost) ? 10 : 1000);
}

/* ---- IOKit glue */

bool AnathemaRGE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaRGE::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaRGE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/* Decide by the revision in TxConfig, before start(): the PCI id alone does not tell the chips apart. */
IOService *AnathemaRGE::probe(IOService *provider, SInt32 *score) {
    if (anxOff("rge")) return NULL;   /* here: the look at the revision below already touches the card */
    IOPCIDevice *dev = OSDynamicCast(IOPCIDevice, provider);
    if (!super::probe(provider, score) || !dev) return NULL;
    powerUp(dev);
    uint16_t cmd = dev->configRead16(kIOPCIConfigCommand);
    dev->setMemoryEnable(true);
    IOMemoryMap *m = dev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    if (!m) m = dev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
    uint32_t hwrev = 0;
    if (m) {
        hwrev = *(volatile uint32_t *)(m->getVirtualAddress() + RGE_TXCFG) & RGE_TXCFG_HWREV;
        m->release();
    }
    dev->configWrite16(kIOPCIConfigCommand, cmd);
    bool ours = m && rge_known(hwrev);
    LOG("%04x:%04x rev %02x, subsystem %04x:%04x, chip revision 0x%08x: %s", dev->configRead16(kIOPCIConfigVendorID),
        dev->configRead16(kIOPCIConfigDeviceID), dev->configRead8(kIOPCIConfigRevisionID),
        dev->configRead16(kIOPCIConfigSubSystemVendorID), dev->configRead16(kIOPCIConfigSubSystemID), hwrev,
        !m ? "cannot map the registers" : ours ? "supported" : "not one this driver knows, left to the next driver");
    /* on the card itself, so that ioreg tells it when the boot lines are gone, and for a chip this driver leaves alone */
    if (m) dev->setProperty("AnathemaRGE chip revision", hwrev, 32);
    return ours ? this : NULL;
}

bool AnathemaRGE::start(IOService *provider) {
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */

    /* rge(4) maps the 64-bit memory BAR at 0x18 first, else the 32-bit one at 0x14 */
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    bar = map ? kIOPCIConfigBaseAddress2 : kIOPCIConfigBaseAddress1;
    if (!map) map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
    if (!map) { LOG("cannot map the register BAR"); return false; }
    sc.rge_regs = (volatile uint8_t *)map->getVirtualAddress();
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    sleepsD3 = anaPCISleepD3(pci);
    /* bus mastering stays off until rge_attach has reset the chip: firmware or Windows may have left its receiver on
     * with ring addresses that now belong to somebody else */
    pci->setBusMasterEnable(false);
    anaKeepBack(pci);

    sc.sc_dev.dv_xname = "AnathemaRGE";
    sc.sc_ctx = this;
    sc.sc_input = rgeInput;
    sc.sc_txdone = rgeTxDone;
    sc.sc_busmaster = rgeBusMaster;
    sc.sc_ierror = rgeInputError;
    sc.sc_oerror = rgeOutputError;
    sc.sc_random = rgeRandom;
    sc.sc_cfg_read32 = cfgRead32;
    sc.sc_cfg_write32 = cfgWrite32;
    sc.sc_cfg_ctx = pci;

    if (!allocDma(txRing, RGE_TX_CNT * sizeof(struct rge_tx_desc)) ||
        !allocDma(rxRing, RGE_RX_CNT * sizeof(struct rge_rx_desc)) ||
        !allocDma(txBuf, RGE_TX_CNT * RGE_BUF_SIZE) || !allocPages(rxBuf, sc.rge_rx_page_pa, RGE_RX_PAGES) ||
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

        /* Reset and our ring addresses in BEFORE the interrupt: macOS 27.3 switches bus mastering on by itself for it */
        touched = true;
        if (rge_attach(&sc) != 0) { LOG("chip init failed"); goto fail; }
        attached = true;
        irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaRGE::interrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaRGE::interruptFilter),
            provider, msiIndex >= 0 ? msiIndex : 0);
    }
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { LOG("cannot register the interrupt"); goto fail; }

    irq->enable();
    busMaster(false);                   /* macOS switched it on; ours comes with rge_init */

    kick = IOInterruptEventSource::interruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaRGE::kickTx));
    if (!kick || workLoop->addEventSource(kick) != kIOReturnSuccess) { LOG("cannot create the doorbell source"); goto fail; }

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
    if (!queue) { LOG("cannot create the output queue"); goto fail; }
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

/* The card must not write to memory after this: receiver and transmitter off, FIFOs drained and the chip reset (rge_stop
 * waits for both), then bus mastering off, read back so that the write has arrived, and what the card still had on the bus
 * finished (Transactions Pending in the PCI Express device status). The rings and buffers may go only after it. */
void AnathemaRGE::quiesce() {
    if (sc.rge_regs && touched && !asleep) rge_stop(&sc);
    anaPCIQuiet(pci);
    uint16_t cmd = anaPCIRead16(pci, kIOPCIConfigCommand), st = 0;
    if (sc.sc_pcie_off)
        for (int i = 0; i < 100 && cmd != 0xffff && ((st = anaPCIRead16(pci, sc.sc_pcie_off + 0x0a)) & 0x20); i++) IOSleep(1);
    if (cmd != 0xffff && ((cmd & kIOPCICommandBusLead) || (st & 0x20)))
        LOG("the card is still using the bus (command 0x%04x, status 0x%04x)", cmd, st);
}

void AnathemaRGE::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (irq) irq->disable();
    enabled = attached = false;
    if (timer) timer->cancelTimeout();
    if (pci) quiesce();
    if (timer) { workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (kick) { workLoop->removeEventSource(kick); kick->release(); kick = NULL; }
    if (irq) { workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaRGE");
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

/* ---- sleep, wake and shutdown */

IOReturn AnathemaRGE::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* The chip loses its setup and microcode when the machine sleeps: stop it before, set it up again after. Without S3 it goes
 * to D3 with its PHY off (shared/pci_d3.h); rge_chipinit switches that on again. */
IOReturn AnathemaRGE::powerGated(void *up, void *, void *, void *) {
    anaPCIBackForget(&back);     /* macOS keeps its own copy over the sleep, in the same place */
    if (!attached || asleep == !up) return kIOReturnSuccess;
    if (!up) {
        quiesce();
        if (sleepsD3 && !shutdown) rge_phy_off(&sc);
        asleep = true;
        linkSpeed = 0;
        setLinkStatus(kIONetworkLinkValid);
        LOG("sleeping");
        return kIOReturnSuccess;
    }
    pci->setMemoryEnable(true);
    asleep = false;
    LOG("awake");
    if (enabled) {
        bzero(&lost, sizeof lost);
        rge_init(&sc);      /* a card that is not back yet: rge_recover, once a second */
        noLinkFor = 0;
        timer->setTimeoutMS(1000);
        updateLink();
    }
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::setPowerState(unsigned long state, IOService *) {
    if (workLoop && attached)
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaRGE::powerGated), this,
                            (void *)(uintptr_t)(state != 0));
    return kIOPMAckImplied;
}

/* Receive DMA left running would write into the next system's memory after a restart. */
void AnathemaRGE::systemWillShutdown(IOOptionBits specifier) {
    if (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart) {
        shutdown = true;    /* the PHY stays on: the next system may look for a link at once */
        setPowerState(0, this);
    }
    super::systemWillShutdown(specifier);
}

IOReturn AnathemaRGE::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    linkSpeed = 0;
    txUnkicked = 0;
    bzero(&lost, sizeof lost);
    rge_init(&sc);          /* if it fails: rge_recover, once a second */
    LOG("enabled");
    rge_phy_state(&sc, &phyState);
    LOG("PHY %04x:%04x, microcode 0x%04x (found 0x%04x)%s", phyState.id >> 16, phyState.id & 0xffff, sc.rge_rcodenow,
        sc.rge_rcodefound < 0 ? 0 : sc.rge_rcodefound, !sc.rge_rcodewant || sc.rge_rcodenow == sc.rge_rcodewant ? "" : ": the load did not take");
    noLinkFor = 0;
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
    if (!asleep) rge_stop(&sc);
    linkSpeed = 0;
    setLinkStatus(kIONetworkLinkValid);
    LOG("disabled");
    return kIOReturnSuccess;
}

/* called by the gated output queue, so it is serialised with the interrupt handler on the work loop (rge_start) */
UInt32 AnathemaRGE::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || asleep || !sc.sc_running || !linkSpeed || len == 0 || len > RGE_MAX_FRAME) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (rge_tx_free(&sc) < 2) {
        rge_txeof(&sc);
        if (rge_tx_free(&sc) < 2) {
            kickTx(NULL, 0);
            return kIOReturnOutputStall;
        }
    }
    int idx = sc.rge_txq_prodidx;
    if (mbuf_copydata(m, 0, len, sc.rge_tx_buf + (size_t)idx * RGE_BUF_SIZE) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);

    int used = rge_encap(&sc, idx, (int)len);
    framesOut++;
    sc.rge_txq_prodidx = (idx + used) % RGE_TX_CNT;
    if (++txUnkicked >= RGE_TX_KICK) {
        txUnkicked = 0;
        rge_txstart(&sc);
    } else if (!kickPending) {
        kickPending = true;
        kick->interruptOccurred(NULL, NULL, 0);
    }
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaRGE::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaRGE::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, sc.sc_enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaRGE::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(sc.sc_enaddr, addr->bytes, ETHER_ADDR_LEN);
    if (enabled && !asleep) rge_init(&sc);   /* rge_init writes MAC0/MAC4 with the config registers unlocked */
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
    if (enabled && !asleep) {
        rge_begin(&sc, 500);
        rge_ifmedia_upd(&sc);
        updateLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaRGE::newVendorString() const { return OSString::withCString("Realtek"); }
const OSString *AnathemaRGE::newModelString() const {
    return OSString::withCString(sc.rge_chipname ? sc.rge_chipname : "RTL8125");
}
