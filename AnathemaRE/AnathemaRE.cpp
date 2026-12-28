/* AnathemaRE: Anathema's driver for Realtek's RTL8111/8168 family (and the RTL8169/810x parts OpenBSD's re(4) drives),
 * as an IOEthernetController. This file is the IOKit side, written for Anathema after AnathemaGbE; the chip is handled
 * by the port of OpenBSD's re(4) in re.cpp, re_pci.cpp and rgephy.cpp (BSD licences, see their headers).
 *
 * Design: one TX and one RX ring of 256 16-byte descriptors, each slot with a fixed 2 KB DMA buffer that frames are
 * copied through (as AnathemaGbE does), so no mbuf is ever handed to the chip. Receive checksums are reported for IPv4;
 * transmit checksums are left to the stack (re(4) computes full-size frames' checksums in software on these chips
 * anyway). No TSO, no jumbo frames, no hardware VLAN tagging, no wake-on-LAN. */
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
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
#include <net/kpi_interface.h>
#include "re_var.h"
#include "../shared/dma_low.h"

#define LOG(fmt, ...) IOLog("AnathemaRE: " fmt "\n", ##__VA_ARGS__)

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

class AnathemaRE : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaRE)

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

    void systemWillShutdown(IOOptionBits specifier) override;
    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
    IOReturn setPowerState(unsigned long state, IOService *policyMaker) override;
    bool asleep, sleepsD3, attached;    /* attached: the chip is set up and stop() has not begun */
    IOReturn sleepGated(void *stopping, void *, void *, void *);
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

    /* called from the re(4) port through struct rl_softc */
    void input(const uint8_t *data, int len, int csum);
    void busMaster(bool on);
    void txDone();
    void inputError() { inErrors++; }
    void outputError(int collision) {
        if (!stats) return;
        if (collision) stats->collisions++;
        else stats->outputErrors++;
    }

private:
    struct rl_softc sc;
    IOPCIDevice *pci;
    AnaPCIBack back;
    AnaRxWatch rxWatch;
    uint8_t bar;                        /* the one with the registers */
    IOMemoryMap *map;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOInterruptEventSource *kick;
    bool kickPending;
    uint32_t txUnkicked;   /* frames on the ring since the last doorbell */
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    IOEthernetStats *etherStats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    DmaBlock txRing, rxRing, txBuf, rxBuf, statsBlock;
    uint8_t *rxAsm;
    uint32_t queued, inBytes, inErrors;   /* this interrupt's input, for the BSD counters */
    bool enabled;
    bool linkUp;
    enum re_media linkMedia;
    int linkFdx;

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    void updateLink();
    void updateStats();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
    void kickTx(IOInterruptEventSource *src, int count);

    /* the net under the interrupts and the chip */
    uint32_t irqSeen, irqLast, irqLost, irqLossy, pollTicks;
    uint32_t framesIn, framesInLast, framesOut, rxStuckTicks, stateTicks;
    uint16_t missed, missedLast;
    bool irqRecheck;
    uint32_t irqAsked, irqRefused, irqRefusedIsr;   /* the filter's own account: did a lost interrupt reach it? */
    void serve();
    bool lostInterrupt(bool confirm);
    void resetChip(const char *why);
    void publishState();
};

/* Each lost interrupt counts kLossyCost, each quiet second takes one back; at kLossyMax the chip is also polled */
enum { kLossyCost = 16, kLossyMax = 64, kPollMS = 10, kRxStuckTicks = 3 };

enum { kTxKickEvery = 32 };

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaRE, IOEthernetController)

/* the PCI IDs re(4) attaches to (OpenBSD if_re_pci.c), with the RTL8139C+ left out */
static const struct { uint16_t vendor, device; } kDevices[] = {
    {0x1259, 0xc107}, {0x1186, 0x4300}, {0x1186, 0x4302}, {0x10ec, 0x2502}, {0x10ec, 0x2600}, {0x10ec, 0x8136},
    {0x10ec, 0x8168}, {0x10ec, 0x8161}, {0x10ec, 0x8169}, {0x10ec, 0x8167}, {0x0357, 0x000a}, {0x16ec, 0x0116},
};

/* ---- callbacks from the port */

static void reInput(void *ctx, const uint8_t *data, int len, int csum) { ((AnathemaRE *)ctx)->input(data, len, csum); }
static void reTxDone(void *ctx) { ((AnathemaRE *)ctx)->txDone(); }
static void reBusMaster(void *ctx, int on) { ((AnathemaRE *)ctx)->busMaster(on != 0); }
static void reInputError(void *ctx) { ((AnathemaRE *)ctx)->inputError(); }
static void reOutputError(void *ctx, int collision) { ((AnathemaRE *)ctx)->outputError(collision); }
static uint16_t cfgRead16(void *ctx, int off) { return ((IOPCIDevice *)ctx)->configRead16((UInt8)off); }
static void cfgWrite16(void *ctx, int off, uint16_t v) { ((IOPCIDevice *)ctx)->configWrite16((UInt8)off, v); }

void AnathemaRE::busMaster(bool on) {
    pci->setBusMasterEnable(on);
    (void)pci->configRead16(kIOPCIConfigCommand);      /* the write has reached the card once this is answered */
}

void AnathemaRE::input(const uint8_t *data, int len, int csum) {
    if (len < 14 || len > RE_MAX_FRAME) {
        inErrors++;
        return;
    }
    mbuf_t m = allocatePacket(len);
    if (!m || mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) != 0) {
        if (m) freePacket(m);
        inErrors++;
        return;
    }
    /* only IPv4's flags mean what IOKit's TCPIP family expects */
    if (csum & RE_RXCSUM_IP4) {
        UInt32 checked = kChecksumIP, good = (csum & RE_RXCSUM_IP4_OK) ? kChecksumIP : 0;
        if (csum & RE_RXCSUM_TCP) {
            checked |= kChecksumTCP;
            if (csum & RE_RXCSUM_TCP_OK) good |= kChecksumTCP;
        } else if (csum & RE_RXCSUM_UDP) {
            checked |= kChecksumUDP;
            if (csum & RE_RXCSUM_UDP_OK) good |= kChecksumUDP;
        }
        setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
    }
    netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
    queued++;
    inBytes += len;
}

void AnathemaRE::txDone() {
    if (queue && enabled) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- helpers */

bool AnathemaRE::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB: re(4) gives 64-bit DMA only to PCIe parts, and a PCI 8169 must work too */
    b.md = anaDmaBelow(ANA_DMA_4G, bytes);
    if (!b.md || b.md->prepare() != kIOReturnSuccess) return false;
    b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
    if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess) return false;
    UInt64 offset = 0;
    IODMACommand::Segment64 seg;
    UInt32 n = 1;
    if (b.cmd->gen64IOVMSegments(&offset, &seg, &n) != kIOReturnSuccess || n != 1 || seg.fLength < bytes) return false;
    b.va = (uint8_t *)b.md->getBytesNoCopy();
    b.pa = seg.fIOVMAddr;
    if (!anaDmaIsBelow(ANA_DMA_4G, b.pa, bytes)) {
        LOG("DMA memory out of the chip's reach: 0x%llx", (unsigned long long)b.pa);
        return false;
    }
    bzero(b.va, bytes);
    return true;
}

void AnathemaRE::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* report what re(4)'s statchg concluded (RL_FLAG_LINK) and what the PHY resolved */
void AnathemaRE::updateLink() {
    bool up = enabled && (sc.rl_flags & RL_FLAG_LINK) && sc.mii_active;
    if (up == linkUp && (!up || (sc.mii_media_active == linkMedia && sc.mii_fdx == linkFdx))) return;
    linkUp = up;
    linkMedia = sc.mii_media_active;
    linkFdx = sc.mii_fdx;
    if (!up) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    uint32_t speed = linkMedia == RE_MEDIA_1000 ? 1000 : linkMedia == RE_MEDIA_100 ? 100 : 10;
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
                               speed == 100 ? (linkFdx ? medium100f : medium100h) : (linkFdx ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex%s", speed, linkFdx ? "full" : "half", sc.mii_master ? ", master" : "");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* the chip's tally counters (DTCCR dump), for the Ethernet-specific statistics */
void AnathemaRE::updateStats() {
    if (re_stats_read(&sc) != 0) return;
    const struct re_stats *t = sc.rl_stats;
    missed = OSSwapLittleToHostInt16(t->re_miss_pkt);
    if (!etherStats) return;
    etherStats->dot3StatsEntry.alignmentErrors = OSSwapLittleToHostInt16(t->re_fae);
    etherStats->dot3StatsEntry.singleCollisionFrames = OSSwapLittleToHostInt32(t->re_tx_1col);
    etherStats->dot3StatsEntry.multipleCollisionFrames = OSSwapLittleToHostInt32(t->re_tx_mcol);
    etherStats->dot3StatsEntry.missedFrames = OSSwapLittleToHostInt16(t->re_miss_pkt);
    etherStats->dot3TxExtraEntry.underruns = OSSwapLittleToHostInt16(t->re_tx_undrn);
}

/* ---- interrupts and the timer, all on the work loop except the filter */

/* on the work loop, after a run of frames from outputPacket */
void AnathemaRE::kickTx(IOInterruptEventSource *, int) {
    kickPending = false;
    if (!enabled || !sc.sc_running || !txUnkicked) return;
    re_txstart(&sc);
    txUnkicked = 0;
}

bool AnathemaRE::interruptFilter(IOFilterInterruptEventSource *) {
    irqAsked++;
    uint16_t status = sc.sc_running ? CSR_READ_2(&sc, RL_ISR) : 0xffff;
    if (status == 0xffff || !(status & sc.rl_intrs)) {   /* gone, or a shared line that is not ours */
        irqRefused++;
        irqRefusedIsr = status;
        return false;
    }
    CSR_WRITE_2(&sc, RL_IMR, 0);                                      /* re_intr turns it back on */
    return true;
}

void AnathemaRE::interrupt(IOInterruptEventSource *, int) {
    if (!enabled) return;
    irqSeen++;
    serve();
}

void AnathemaRE::serve() {
    queued = inBytes = inErrors = 0;
    re_intr(&sc);
    framesIn += queued;
    if (queued) netif->flushInputQueue();
    if (stats) { stats->inputPackets += queued; stats->inputErrors += inErrors; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0 (netstat -I showed no Ipkts), so feed them here;
     * output is counted by the stack itself */
    if (queued || inErrors) ifnet_stat_increment_in(netif->getIfnet(), queued, inBytes, inErrors);
}

/* Did the chip finish something without an interrupt arriving? One lost message used to stop receiving for good, while
 * frames still went out, so nothing else noticed. An interrupt that is only on its way is not lost: the first look asks
 * for a second one kPollMS later. */
bool AnathemaRE::lostInterrupt(bool confirm) {
    bool quiet = irqSeen == irqLast;
    irqLast = irqSeen;
    if (!quiet || !re_unserved(&sc)) {
        irqRecheck = false;
        return false;
    }
    if (confirm && !irqRecheck) {
        irqRecheck = true;
        return false;
    }
    irqRecheck = false;
    return true;
}

/* A chip that stands still: one line with what it says of itself, then start it anew, and the output queue too */
void AnathemaRE::resetChip(const char *why) {
    unsigned int c = sc.rl_txq_considx;
    if (!sc.sc_card.pause) LOG("%s: chip reset; tx prod %u cons %u (cmdstat %08x), %u since the doorbell%s, rx at %u (cmdstat %08x), isr %04x "
        "imr %04x cmd %02x poll %02x txcfg %08x rxcfg %08x timer %08x/%08x phy %02x", why, sc.rl_txq_prodidx, c,
        OSSwapLittleToHostInt32(sc.rl_tx_list[sc.rl_txq_descidx[c]].rl_cmdstat), txUnkicked, kickPending ? " (pending)" : "",
        sc.rl_rx_considx, OSSwapLittleToHostInt32(sc.rl_rx_list[sc.rl_rx_considx].rl_cmdstat), CSR_READ_2(&sc, RL_ISR),
        CSR_READ_2(&sc, RL_IMR), CSR_READ_1(&sc, RL_COMMAND), CSR_READ_1(&sc, sc.rl_txstart), CSR_READ_4(&sc, RL_TXCFG),
        CSR_READ_4(&sc, RL_RXCFG), CSR_READ_4(&sc, RL_TIMERCNT), CSR_READ_4(&sc, RL_TIMERINT_8169),
        CSR_READ_1(&sc, RL_GMEDIASTAT));
    sc.sc_resets++;
    if (stats) stats->outputErrors++;
    re_fault(&sc);
    txUnkicked = 0;
    rxStuckTicks = 0;
    updateLink();   /* the link is being negotiated again: say so, even if it is back before the next tick */
    txDone();       /* the ring is empty now, and no interrupt will tell a stalled queue */
}

/* one line for reports, when the boot's log is gone: ioreg -rc AnathemaRE -d 1 */
void AnathemaRE::publishState() {
    char s[200];
    snprintf(s, sizeof s, "in %u, out %u, missed by the chip %u, resets %u, interrupts %u, lost %u, polling %s", framesIn,
        framesOut, missed, sc.sc_resets, irqSeen, irqLost, irqLossy >= kLossyMax ? "yes" : "no");
    setProperty("AnathemaRE state", s);
}

void AnathemaRE::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    if (asleep && sleepsD3) { src->setTimeoutMS(1000); return; }     /* in D3 it answers nothing */
    if (anaPCIBack(&back, pci, bar, sc.sc_running)) LOG("the card lost its power, its settings are back");
    if (int r = re_recover(&sc)) {
        if (r < 0) LOG("the card %s, trying again now and then", re_gone(&sc) ? "no longer answers" : "cannot be set up");
        else if (r == 1) LOG("the card works again");
        txUnkicked = 0;
        irqRecheck = false;
        txDone();
    }
    if (!sc.sc_running) {     /* nothing to serve, no register to ask */
        updateLink();
        src->setTimeoutMS(1000);
        return;
    }
    bool polling = irqLossy >= kLossyMax;
    if (lostInterrupt(!polling)) {
        if (!polling) {
            LOG("lost interrupt %u, isr %04x imr %04x timer %08x/%08x (%u came, %u refused, the last with isr %04x, %u handled): "
                "served by the clock", irqLost + 1, CSR_READ_2(&sc, RL_ISR), CSR_READ_2(&sc, RL_IMR), CSR_READ_4(&sc, RL_TIMERCNT),
                CSR_READ_4(&sc, RL_TIMERINT_8169), irqAsked, irqRefused, irqRefusedIsr, irqSeen);
            irqLossy += kLossyCost;
            if (irqLossy >= kLossyMax)
                LOG("interrupts keep getting lost, looking at the chip every %d ms from now on (please report this board)", kPollMS);
        }
        irqLost++;
        serve();
    } else if (irqRecheck) {
        src->setTimeoutMS(kPollMS);
        return;
    } else if (irqLossy && !polling) {
        irqLossy--;
    }
    if (polling && ++pollTicks % (1000 / kPollMS)) {
        src->setTimeoutMS(kPollMS);
        return;
    }
    re_tick(&sc);
    /* OpenBSD's if_timer: the stack counts it down once a second and calls re_watchdog at zero */
    if (sc.sc_timer > 0 && --sc.sc_timer == 0) resetChip("nothing sent for 5 s");
    if (int look = anaRxLook(&rxWatch, sc.rl_rx_considx, sc.rl_rx_desc_cnt,
            [this](uint32_t i) { return ((volatile struct rl_desc *)sc.rl_rx_list)[i].rl_cmdstat & OSSwapHostToLittleInt32(RL_RDESC_STAT_OWN); })) {
        if (look == kRxServe) serve();
        else resetChip("receiving stands still");
    }
    updateLink();
    updateStats();
    /* the receiver has no timer in re(4): it stands still when the chip counts frames it had no place for, second after
     * second, and hands us none although the ring has room (lostInterrupt() has looked) */
    rxStuckTicks = linkUp && missed != missedLast && framesIn == framesInLast ? rxStuckTicks + 1 : 0;
    missedLast = missed;
    framesInLast = framesIn;
    if (rxStuckTicks >= kRxStuckTicks) resetChip("nothing received, only missed frames");
    if (++stateTicks % 5 == 0) publishState();
    src->setTimeoutMS(irqLossy >= kLossyMax ? kPollMS : 1000);
}

/* ---- IOKit glue */

bool AnathemaRE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaRE::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaRE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaRE::start(IOService *provider) {
    if (anxOff("re")) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID), dev = pci->configRead16(kIOPCIConfigDeviceID);
    bool known = false;
    for (auto &d : kDevices)
        if (d.vendor == vendor && d.device == dev) known = true;
    if (!known) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    sleepsD3 = anaPCISleepD3(pci);
    pci->setBusMasterEnable(false);     /* on in re_init, once the chip has our ring addresses */
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    /* re(4): the 64-bit memory BAR at 0x18 first, else the 32-bit one at 0x14 */
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
    bar = map ? kIOPCIConfigBaseAddress2 : kIOPCIConfigBaseAddress1;
    if (!map) map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
    if (!map) { LOG("cannot map the register BAR"); goto fail; }

    sc.sc_name = "AnathemaRE";
    sc.rl_regs = (volatile uint8_t *)map->getVirtualAddress();
    sc.sc_product = dev;
    sc.sc_ctx = this;
    sc.sc_input = reInput;
    sc.sc_txdone = reTxDone;
    sc.sc_busmaster = reBusMaster;
    sc.sc_ierror = reInputError;
    sc.sc_oerror = reOutputError;

    if (!allocDma(txRing, 4096) || !allocDma(rxRing, 8192) || !allocDma(txBuf, RE_TX_DESC_CNT * RE_BUF_SIZE) ||
        !allocDma(rxBuf, RE_RX_DESC_CNT * RE_BUF_SIZE) || !allocDma(statsBlock, 4096)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    rxAsm = (uint8_t *)IOMalloc(RL_RDESC_STAT_GFRAGLEN + 1);
    if (!rxAsm) goto fail;
    sc.rl_tx_list = (struct rl_desc *)txRing.va;
    sc.rl_tx_list_pa = txRing.pa;
    sc.rl_rx_list = (struct rl_desc *)rxRing.va;
    sc.rl_rx_list_pa = rxRing.pa;
    sc.rl_txpad_pa = rxRing.pa + 4096;   /* zeroed, as re(4) puts its pad after the RX list */
    sc.rl_tx_buf = txBuf.va;
    sc.rl_tx_buf_pa = txBuf.pa;
    sc.rl_rx_buf = rxBuf.va;
    sc.rl_rx_buf_pa = rxBuf.pa;
    sc.rl_stats = (struct re_stats *)statsBlock.va;
    sc.rl_stats_pa = statsBlock.pa;
    sc.rl_rxasm = rxAsm;

    {
        int index = 0, type = 0, msiIndex = -1;
        for (; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if (type & kIOInterruptTypePCIMessaged) { msiIndex = index; break; }
        UInt8 pcie = 0;
        if (!pci->findPCICapability(kIOPCICapabilityIDPCIExpress, &pcie)) pcie = 0;
        re_pci_setup(&sc, msiIndex >= 0, pcie, cfgRead16, cfgWrite16, pci);
        /*
         * The chip's first reset comes BEFORE its interrupt: macOS 27.3 switches bus mastering on by itself while a driver
         * registers a message interrupt, and a chip that still has the last owner's ring addresses reads and writes there.
         */
        if (re_gone(&sc)) { LOG("the card does not answer"); goto fail; }
        if (re_attach(&sc) != 0) goto fail;
        irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaRE::interrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaRE::interruptFilter),
            provider, msiIndex >= 0 ? msiIndex : 0);
    }
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { LOG("cannot register the interrupt"); goto fail; }
    irq->enable();
    busMaster(false);                   /* macOS switched it on for the interrupt; ours comes with re_init */

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaRE::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }
    kick = IOInterruptEventSource::interruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaRE::kickTx));
    if (!kick || workLoop->addEventSource(kick) != kIOReturnSuccess) { LOG("cannot create the doorbell source"); goto fail; }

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
            if (e.slot == &medium1000 && (sc.rl_flags & RL_FLAG_FASTETHER)) continue;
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

    attached = true;
    queue = getOutputQueue();
    if (!queue) { LOG("cannot create the output queue"); goto fail; }
    if (!attachInterface((IONetworkInterface **)&netif, false)) { attached = false; LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (%04x:%04x), %s, %s", sc.rl_chipname ? sc.rl_chipname : "unknown chip", vendor, dev,
        (sc.rl_flags & RL_FLAG_PCIE) ? "PCIe" : "PCI", (sc.rl_flags & RL_FLAG_MSI) ? "MSI" : "legacy interrupt");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaRE::stop(IOService *provider) {
    if (workLoop)   /* no sleepGated beside or after this */
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaRE::sleepGated), this, this);
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (sc.rl_regs && enabled) {
        enabled = false;
        sc.sc_up = 0;
        re_stop(&sc);
    }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    if (kick) { workLoop->removeEventSource(kick); kick->release(); kick = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaRE");
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaRE::free() {
    freeDma(txRing);
    freeDma(rxRing);
    freeDma(txBuf);
    freeDma(rxBuf);
    freeDma(statsBlock);
    if (rxAsm) { IOFree(rxAsm, RL_RDESC_STAT_GFRAGLEN + 1); rxAsm = NULL; }
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaRE::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    data = interface->getParameter(kIOEthernetStatsKey);
    if (data) etherStats = (IOEthernetStats *)data->getBuffer();
    return true;
}

static IOReturn reShutdown(OSObject *, void *arg0, void *, void *, void *) {
    struct rl_softc *s = (struct rl_softc *)arg0;
    s->sc_up = 0;
    re_stop(s);
    return kIOReturnSuccess;
}

/* stop() isn't called for these: a receive ring left on would write into the memory of whatever starts next */
void AnathemaRE::systemWillShutdown(IOOptionBits specifier) {
    if ((specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart) && enabled && workLoop) {
        workLoop->runAction(reShutdown, this, &sc);
        LOG("chip stopped, bus mastering off");
    }
    super::systemWillShutdown(specifier);
}

IOReturn AnathemaRE::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    linkUp = false;
    sc.sc_up = 1;
    re_init(&sc);
    LOG("enabled (%s interrupt moderation)", sc.rl_imtype == RL_IMTYPE_SIM ? "timer" : "no");
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    updateLink();
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    enabled = false;
    sc.sc_up = 0;
    re_stop(&sc);
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid);
    LOG("disabled");
    return kIOReturnSuccess;
}

/* called by the gated output queue, so it is serialised with the interrupt handler on the work loop (re_start) */
UInt32 AnathemaRE::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !sc.sc_running || !(sc.rl_flags & RL_FLAG_LINK) || len == 0 || len > RE_MAX_FRAME) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (re_tx_free(&sc) < sc.rl_tx_ndescs + 2) {
        re_txeof(&sc);
        if (re_tx_free(&sc) < sc.rl_tx_ndescs + 2) return kIOReturnOutputStall;
    }
    unsigned int idx = sc.rl_txq_prodidx;
    if (mbuf_copydata(m, 0, len, sc.rl_tx_buf + (size_t)idx * RE_BUF_SIZE) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);

    int used = re_encap(&sc, idx, (int)len, 0);
    sc.rl_txq_prodidx = (idx + used) % sc.rl_tx_desc_cnt;
    framesOut++;
    /*
     * The output queue gives no sign of where a run of frames ends, so the doorbell (TxPoll) is rung by a work-loop
     * event that runs once the caller lets go of the work loop, for all frames queued until then; every doorbell is
     * a trap to the hypervisor in a VM. A long run rings it every kTxKickEvery frames so the chip is never idle.
     */
    if (++txUnkicked >= kTxKickEvery) {
        re_txstart(&sc);
        txUnkicked = 0;
    } else if (!kickPending) {
        kickPending = true;
        kick->interruptOccurred(NULL, NULL, 0);
    }
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the rings and the chip up again. Without S3 the chip
 * keeps its power and goes to D3 (shared/pci_d3.h).
 */
IOReturn AnathemaRE::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* before D3: the chip stopped, also if the family left the interface up, and the PHY off, which would go on holding a link */
IOReturn AnathemaRE::sleepGated(void *stopping, void *, void *, void *) {
    if (stopping) attached = false;
    if (!attached) return kIOReturnSuccess;
    if (enabled) re_stop(&sc);      /* set up again by re_recover */
    re_phy_off(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::setPowerState(unsigned long state, IOService *) {
    if (!state && !asleep && sleepsD3 && workLoop && attached)
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaRE::sleepGated), this);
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
UInt32 AnathemaRE::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaRE::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, sc.sc_enaddr, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(sc.sc_enaddr, addr->bytes, ETHER_ADDR_LEN);
    if (enabled && !(asleep && sleepsD3)) {
        re_init(&sc);   /* writes IDR0-5 with the config registers unlocked */
        updateLink();
        txDone();       /* the old ring's frames are gone, and with them the interrupt a stalled queue waits for */
    }
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::setPromiscuousMode(bool active) {
    sc.sc_promisc = active;
    if (sc.sc_running) re_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::setMulticastMode(bool active) {
    if (!active) { sc.sc_mcast_cnt = 0; sc.sc_allmulti = 0; }
    if (sc.sc_running) re_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    sc.sc_allmulti = count > RE_MAX_MCAST;
    sc.sc_mcast_cnt = sc.sc_allmulti ? 0 : count;
    for (UInt32 i = 0; i < sc.sc_mcast_cnt; i++) memcpy(sc.sc_mcast[i], addrs[i].bytes, ETHER_ADDR_LEN);
    if (sc.sc_running) re_iff(&sc);
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = isOutput ? 0 : (kChecksumIP | kChecksumTCP | kChecksumUDP);
    return kIOReturnSuccess;
}

IOReturn AnathemaRE::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        sc.mii_media_sel = RE_MEDIA_AUTO;
    } else {
        sc.mii_media_sel = medium == medium1000 ? RE_MEDIA_1000 :
                           (medium == medium100h || medium == medium100f) ? RE_MEDIA_100 : RE_MEDIA_10;
        sc.mii_media_sel_fdx = medium == medium1000 || medium == medium100f || medium == medium10f;
    }
    setSelectedMedium(medium);
    if (enabled && !(asleep && sleepsD3)) {
        re_begin(&sc, 500);
        rgephy_service(&sc, MII_MEDIACHG);
        updateLink();
    }
    return kIOReturnSuccess;
}

const OSString *AnathemaRE::newVendorString() const { return OSString::withCString("Realtek"); }
const OSString *AnathemaRE::newModelString() const {
    return OSString::withCString(sc.rl_chipname ? sc.rl_chipname : "Ethernet");
}
