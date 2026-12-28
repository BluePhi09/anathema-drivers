/* AnathemaGbE: Anathema's own Ethernet driver for Intel's PCH-integrated gigabit LAN (I217/I218 on Lynx Point,
 * I219 on Sunrise/Cannon Point) and the 82540EM / 82574L (QEMU e1000 / e1000e). Written against Intel's public datasheets; the
 * PCH hardware workarounds follow the errata that Intel's open Linux driver documents (no code taken from it).
 *
 * Design: legacy descriptors, one TX and one RX ring, frames copied through preallocated contiguous DMA buffers
 * (no mbuf segment walking). The PHY is left as the firmware set it up and only autonegotiation is restarted, so the
 * driver never has to replay the PHY configuration stored in the platform flash. No TX checksum offload, no TSO, no
 * jumbo frames, no flow control. Over a system sleep the whole chip is set up again; no Wake on LAN. */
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
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include "../shared/pci_d3.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>

#define LOG(fmt, ...) IOLog("AnathemaGbE: " fmt "\n", ##__VA_ARGS__)

#define HW_DELAY(us) anaWait(card, us)            /* ends when the card is gone or the call has used up its time */
#define HW_SLEEP(ms) anaWait(card, 1000 * (ms))
#define HW_LOG(...) do { if (!card->pause) LOG(__VA_ARGS__); } while (0)   /* once, not at every try */
#include "hardware.h"

struct DevId { uint16_t id; Mac mac; const char *name; };
static const DevId kDevices[] = {
    {0x100e, kMac82540, "82540EM"},
    {0x10d3, kMac82574, "82574L"}, {0x10f6, kMac82574, "82574LA"},
    {0x153a, kMacLPT, "I217-LM"}, {0x153b, kMacLPT, "I217-V"}, {0x155a, kMacLPT, "I218-LM"}, {0x1559, kMacLPT, "I218-V"},
    {0x15a0, kMacLPT, "I218-LM"}, {0x15a1, kMacLPT, "I218-V"}, {0x15a2, kMacLPT, "I218-LM"}, {0x15a3, kMacLPT, "I218-V"},
    {0x156f, kMacSPT, "I219-LM"}, {0x1570, kMacSPT, "I219-V"}, {0x15b7, kMacSPT, "I219-LM"}, {0x15b8, kMacSPT, "I219-V"},
    {0x15b9, kMacSPT, "I219-LM"}, {0x15d6, kMacSPT, "I219-V"}, {0x15d7, kMacSPT, "I219-LM"}, {0x15d8, kMacSPT, "I219-V"},
    {0x15e3, kMacSPT, "I219-LM"},
    {0x15bb, kMacCNP, "I219-LM"}, {0x15bc, kMacCNP, "I219-V"}, {0x15bd, kMacCNP, "I219-LM"}, {0x15be, kMacCNP, "I219-V"},
    {0x15df, kMacCNP, "I219-LM"}, {0x15e0, kMacCNP, "I219-V"}, {0x15e1, kMacCNP, "I219-LM"}, {0x15e2, kMacCNP, "I219-V"},
    {0x0d4c, kMacCNP, "I219-LM"}, {0x0d4d, kMacCNP, "I219-V"}, {0x0d4e, kMacCNP, "I219-LM"}, {0x0d4f, kMacCNP, "I219-V"},
    {0x0d53, kMacCNP, "I219-LM"}, {0x0d55, kMacCNP, "I219-V"},
};

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

class AnathemaGbE : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaGbE)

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

private:
    IOPCIDevice *pci;
    IOMemoryMap *map;
    GbeHardware hw;
    const char *model;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    DmaBlock txRing, rxRing, txBuf, rxBuf;
    TxDesc *tx;
    RxDesc *rx;
    uint32_t txHead, txTail, rxNext;
    bool rxDropping;

    IOEthernetAddress macAddr;
    uint32_t mta[128];
    uint32_t mtaRegs;
    uint16_t advertise, advertise1000;
    volatile uint32_t pendingCause;
    /* the I219 may need transfers until its reset is done: on from start() to stop() or shutdown, see AnathemaEM */
    bool keepsMaster() const { return hw.mac == kMacSPT || hw.mac == kMacCNP; }
    bool up;                 /* the interface is up; enabled: and the chip runs */
    bool sleepsD3, attached; /* attached: start() is through and stop() has not begun */
    bool inD3() const { return asleep && sleepsD3; }   /* no register answers */
    bool enabled, promisc, allMulti, msi, asleep, irqOff;
    AnaCard card;            /* is it there, how long may a call wait for it */
    AnaPCIBack back;         /* its configuration space, for when it comes back without */
    bool linkUp;
    AnaTxWatch txWatch;
    AnaHole hole;
    uint32_t linkSpeed;
    bool linkFull;

    uint32_t rr(uint32_t r) const { return hw.rr(r); }
    void wr(uint32_t r, uint32_t v) { hw.wr(r, v); }
    void flush() { hw.flush(); }

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */

    bool phyId(uint32_t *id);
    void kmrnWrite(uint32_t off, uint16_t val);
    uint16_t kmrnRead(uint32_t off);

    void toggleLanPhyPc();
    void unforceSmbus();
    void exitUlp();
    void makePhyAccessible();
    void configurePch();
    void clearLowPower();
    void setK1(bool on);
    void writeFilters();
    void initRings();
    bool startHardware();
    void bringUp();
    void cardLost();
    /* does it take what we write? The interrupt mask is the one register that can be tried at any time */
    bool listens() {
        wr(R_IMC, 0xFFFFFFFF);
        bool off = !(rr(R_IMS) & INT_ENABLE_MASK);
        wr(R_IMS, INT_ENABLE_MASK);
        return off && (rr(R_IMS) & INT_ENABLE_MASK) == INT_ENABLE_MASK;
    }
    void irqOn(bool on) { if (!msi && irq && on == irqOff) { irqOff = !on; if (on) irq->enable(); else irq->disable(); } }
    bool holdsRings() { return rr(R_TDLEN) == kNumTx * sizeof(TxDesc); }   /* false: gone, or it lost its power */
    void stopHardware();

    void checkLink();
    void reclaimTx();
    uint32_t txFree() const { return (txHead + kNumTx - txTail - 1) % kNumTx; }
    void receive();
    bool passedBy();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaGbE, IOEthernetController)

/* ---- helpers */

bool AnathemaGbE::allocDma(DmaBlock &b, size_t bytes) {
    /* below 4 GiB so a mis-set high address register can never matter */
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

void AnathemaGbE::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* ---- PHY access. On the PCH parts the management engine shares the MDIO bus, so software takes SWFLAG first. */

bool AnathemaGbE::phyId(uint32_t *id) {
    uint16_t a = 0, b = 0;
    if (!hw.phyRead(MII_PHYID1, &a) || !hw.phyRead(MII_PHYID2, &b) || a == 0 || a == 0xFFFF) return false;
    *id = ((uint32_t)a << 16) | b;
    return true;
}

void AnathemaGbE::kmrnWrite(uint32_t off, uint16_t val) {
    wr(R_KUMCTRLSTA, (off << KUM_OFFSET_SHIFT) | val);
    flush();
    hw.delay(2);
}

uint16_t AnathemaGbE::kmrnRead(uint32_t off) {
    wr(R_KUMCTRLSTA, (off << KUM_OFFSET_SHIFT) | KUM_REN);
    flush();
    hw.delay(2);
    return (uint16_t)rr(R_KUMCTRLSTA);
}

/* power cycle the PCH PHY through the LANPHYPC pin */
void AnathemaGbE::toggleLanPhyPc() {
    uint32_t v = rr(R_FEXTNVM3);
    wr(R_FEXTNVM3, (v & ~FEXTNVM3_PHY_CFG_CNT_MASK) | FEXTNVM3_PHY_CFG_CNT_50MS);
    uint32_t ctrl = rr(R_CTRL);
    wr(R_CTRL, (ctrl | CTRL_LANPHYPC_OVR) & ~CTRL_LANPHYPC_VAL);
    flush();
    hw.delay(10);
    wr(R_CTRL, ctrl & ~CTRL_LANPHYPC_OVR);
    flush();
    if (!hw.poll(R_CTRL_EXT, CTRL_EXT_LPCD, CTRL_EXT_LPCD, 100)) if (!card.pause) LOG("PHY power cycle did not report done");
    hw.sleep(30);
}

/* put the PHY <-> MAC link back on PCIe (it falls back to SMBus when the link is powered down). Caller holds SWFLAG */
void AnathemaGbE::unforceSmbus() {
    uint16_t v;
    wr(R_CTRL_EXT, rr(R_CTRL_EXT) | CTRL_EXT_FORCE_SMBUS);   /* reach the PHY over SMBus to clear its own bit */
    flush();
    hw.sleep(50);
    if (hw.phyRead(HV_SMB_CTRL, &v)) hw.phyWrite(HV_SMB_CTRL, v & ~HV_SMB_FORCE);
    wr(R_CTRL_EXT, rr(R_CTRL_EXT) & ~CTRL_EXT_FORCE_SMBUS);
    flush();
}

/* Lynx Point LP and newer put an idle PHY into Ultra Low Power, where it ignores MDIO. I217-LM/V and I218-LM/V
 * (0x153a, 0x153b, 0x155a, 0x1559) have no ULP. With a management engine, ask it to wake the PHY; otherwise do it. */
void AnathemaGbE::exitUlp() {
    uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
    if (dev == 0x153a || dev == 0x153b || dev == 0x155a || dev == 0x1559) return;

    if (rr(R_FWSM) & FWSM_FW_VALID) {
        wr(R_H2ME, (rr(R_H2ME) & ~H2ME_ULP) | H2ME_ENFORCE);
        if (!hw.poll(R_FWSM, FWSM_ULP_CFG_DONE, 0, 300)) if (!card.pause) LOG("ME did not leave ULP");
        wr(R_H2ME, rr(R_H2ME) & ~H2ME_ENFORCE);
        return;
    }
    if (!hw.acquireSwflag()) return;
    toggleLanPhyPc();
    unforceSmbus();
    uint16_t v;
    if (hw.phyRead(HV_PM_CTRL, &v)) hw.phyWrite(HV_PM_CTRL, v | HV_PM_CTRL_K1_ENABLE);
    if (hw.phyRead(I218_ULP_CONFIG1, &v)) {
        v &= ~(ULP_IND | ULP_STICKY | ULP_RESET_TO_SMBUS | ULP_WOL_HOST | ULP_INBAND_EXIT | ULP_EN_ULP_LANPHYPC |
               ULP_DIS_CLR_STICKY | ULP_DIS_SMB_PERST);
        hw.phyWrite(I218_ULP_CONFIG1, v);
        hw.phyWrite(I218_ULP_CONFIG1, v | ULP_START);   /* commit */
    }
    wr(R_FEXTNVM7, rr(R_FEXTNVM7) & ~FEXTNVM7_DIS_SMB_PERST);
    hw.releaseSwflag();
}

/* the firmware normally leaves the PHY reachable; recover if it did not */
void AnathemaGbE::makePhyAccessible() {
    uint32_t id;
    if (!hw.acquireSwflag()) return;
    bool ok = phyId(&id);
    if (!ok && !(rr(R_FWSM) & FWSM_FW_VALID)) {   /* with an ME present, power cycling the PHY is the ME's job */
        toggleLanPhyPc();
        ok = phyId(&id);
    }
    if (!ok) {
        unforceSmbus();
        ok = phyId(&id);
    }
    hw.releaseSwflag();
    if (!ok && !card.pause) LOG("PHY does not answer on MDIO (FWSM 0x%08x CTRL_EXT 0x%08x)", rr(R_FWSM), rr(R_CTRL_EXT));
}

void AnathemaGbE::configurePch() {
    wr(R_CTRL_EXT, rr(R_CTRL_EXT) | CTRL_EXT_BIT22);
    wr(R_TXDCTL0, rr(R_TXDCTL0) | TXDCTL_BIT22);
    wr(R_TXDCTL1, rr(R_TXDCTL1) | TXDCTL_BIT22);
    wr(R_TARC0, rr(R_TARC0) | (1u << 23) | (1u << 24) | (1u << 26) | (1u << 27));
    uint32_t tarc1 = rr(R_TARC1) | (1u << 24) | (1u << 26) | (1u << 30);
    wr(R_TARC1, tarc1 & ~(1u << 28));   /* TCTL.MULR is set */
    /* IPv6 extension header parsing and NFS filtering can hang the receive unit (errata) */
    wr(R_RFCTL, rr(R_RFCTL) | RFCTL_NFSW_DIS | RFCTL_NFSR_DIS | RFCTL_IPV6_EX_DIS | RFCTL_NEW_IPV6_EXT_DIS);
    /* packet buffer ECC */
    wr(R_PBECCSTS, rr(R_PBECCSTS) | PBECCSTS_ECC_EN);
    wr(R_CTRL, rr(R_CTRL) | CTRL_MEHE);
    if (hw.mac == kMacSPT) {   /* Sunrise Point transmit hang: allow two outstanding requests, not three */
        wr(R_IOSFPC, rr(R_IOSFPC) | IOSFPC_SPT_HANG_FIX);
        wr(R_TARC0, (rr(R_TARC0) & ~TARC0_CB_MULTIQ_MASK) | TARC0_CB_MULTIQ_2REQ);
        wr(R_FEXTNVM11, rr(R_FEXTNVM11) | FEXTNVM11_DIS_MULR_FIX);
    }
    /* longest Kumeran in-band timeouts */
    kmrnWrite(KUM_TIMEOUTS, 0xFFFF);
    kmrnWrite(KUM_INBAND_PARAM, kmrnRead(KUM_INBAND_PARAM) | 0x3F);
}

/* LPLU and "gigabit disable" are set by firmware for sleep states: clear them so we negotiate full speed */
void AnathemaGbE::clearLowPower() {
    wr(R_PHY_CTRL, rr(R_PHY_CTRL) &
       ~(PHY_CTRL_D0A_LPLU | PHY_CTRL_NOND0A_LPLU | PHY_CTRL_NOND0A_GBE_DIS | PHY_CTRL_GBE_DIS));
    uint16_t v;
    if (!hw.acquireSwflag()) return;
    if (hw.phyRead(HV_OEM_BITS, &v)) {
        v &= ~(HV_OEM_LPLU | HV_OEM_GBE_DIS);
        if (rr(R_FWSM) & FWSM_RSPCIPHY) v |= HV_OEM_RESTART_AN;   /* only when the ME is not blocking PHY resets */
        hw.phyWrite(HV_OEM_BITS, v);
        hw.sleep(10);
    }
    hw.releaseSwflag();
}

/* K1 is the Kumeran link's power saving state. On Lynx Point it drops packets at gigabit, so keep it off there.
 * The new setting is latched by briefly forcing the MAC speed. Caller holds SWFLAG. */
void AnathemaGbE::setK1(bool on) {
    uint16_t v = kmrnRead(KUM_K1_CONFIG);
    kmrnWrite(KUM_K1_CONFIG, on ? (v | KUM_K1_ENABLE) : (v & ~KUM_K1_ENABLE));
    hw.delay(20);
    uint32_t ctrl = rr(R_CTRL), ext = rr(R_CTRL_EXT);
    wr(R_CTRL, (ctrl & ~CTRL_SPD_MASK) | CTRL_FRCSPD);
    wr(R_CTRL_EXT, ext | CTRL_EXT_SPD_BYPS);
    flush();
    hw.delay(20);
    wr(R_CTRL, ctrl);
    wr(R_CTRL_EXT, ext);
    flush();
    hw.delay(20);
}

void AnathemaGbE::writeFilters() {
    if (inD3()) return;     /* bringUp() calls it again */
    hw.writeFilters(mta, mtaRegs, promisc, allMulti, enabled);
}

/* ---- rings */

void AnathemaGbE::initRings() {
    for (uint32_t i = 0; i < kNumRx; i++) {
        rx[i].addr = rxBuf.pa + i * kBufSize;
        rx[i].length = 0;
        rx[i].csum = 0;
        rx[i].status = 0;
        rx[i].errors = 0;
        rx[i].special = 0;
    }
    bzero(txRing.va, kRingBytes);
    txHead = txTail = rxNext = 0;
    rxDropping = false;
}

bool AnathemaGbE::startHardware() {
    hw.resetMac();
    wr(R_TDLEN, 0);                        /* the 82540's reset leaves it (QEMU's e1000 at least) */
    if (holdsRings()) return false;       /* it takes nothing from us */
    if (hw.mac != kMac82540) wr(R_CTRL_EXT, rr(R_CTRL_EXT) | CTRL_EXT_DRV_LOAD);
    if (hw.isPch()) {
        exitUlp();
        makePhyAccessible();
        configurePch();
        clearLowPower();
    }
    hw.writeRar0(macAddr.bytes);
    for (uint32_t r = R_CRCERRS; r < R_STATS_END; r += 4) (void)rr(r);   /* clear on read */

    initRings();
    hw.programRings(txRing.pa, rxRing.pa);
    if (!holdsRings() || !anaInTime(&card)) return false;   /* went away, or stopped listening, on the way here */
    anaPCIMaster(pci, true);   /* the chip was reset and holds our ring addresses */

    enabled = true;
    writeFilters();
    wr(R_RDT, kNumRx - 1);

    linkUp = false;
    hw.setupLink(advertise, advertise1000);
    return true;
}

/* set the chip up; if it does not take it (gone, no power, not awake yet) tick() tries again, less and less often */
void AnathemaGbE::bringUp() {
    if (anaBegin(&card, 2500) && startHardware()) {
        irqOn(true);
        wr(R_IMS, INT_ENABLE_MASK);
        flush();
        checkLink();
        return;
    }
    enabled = false;
    irqOn(false);
    if (linkUp) { linkUp = false; setLinkStatus(kIONetworkLinkValid); }   /* whatever the chip says */
    if (anaFailed(&card)) LOG("the card %s, trying again now and then", card.gone ? "does not answer" : "does not start");
}

void AnathemaGbE::stopHardware() {
    enabled = false;
    hw.disableInterrupts();
    hw.resetMac();
    if (!keepsMaster()) anaPCIQuiet(pci);
    if (hw.mac != kMac82540) wr(R_CTRL_EXT, rr(R_CTRL_EXT) & ~CTRL_EXT_DRV_LOAD);
    linkUp = false;
}

/* ---- link */

void AnathemaGbE::checkLink() {
    uint32_t status = rr(R_STATUS);
    bool link = status != 0xFFFFFFFF && (status & STATUS_LU);
    uint32_t speed = (status & STATUS_SPEED_MASK) >= STATUS_SPEED_1000 ? 1000 :
                     (status & STATUS_SPEED_MASK) == STATUS_SPEED_100 ? 100 : 10;
    bool full = (status & STATUS_FD) != 0;
    if (link == linkUp && (!link || (speed == linkSpeed && full == linkFull))) return;
    linkUp = link;
    linkSpeed = speed;
    linkFull = full;

    if (!link) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    if (hw.isPch() && hw.acquireSwflag()) {
        setK1(!(hw.mac == kMacLPT && speed == 1000));
        hw.releaseSwflag();
    }
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
                               speed == 100 ? (full ? medium100f : medium100h) : (full ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex", speed, full ? "full" : "half");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- data path */

void AnathemaGbE::reclaimTx() {
    while (txHead != txTail && (tx[txHead].status & TXS_DD)) {
        tx[txHead].status = 0;
        txHead = (txHead + 1) % kNumTx;
    }
}

/* called by the gated output queue, so it is serialised with the interrupt handler on the work loop */
UInt32 AnathemaGbE::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !linkUp || len > kMaxFrame || len == 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (txFree() == 0) {
        reclaimTx();
        if (txFree() == 0) return kIOReturnOutputStall;
    }
    uint32_t i = txTail;
    if (mbuf_copydata(m, 0, len, txBuf.va + i * kBufSize) != 0) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);

    hw.submit(tx, txTail, txBuf.pa + i * kBufSize, (uint16_t)len);
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

void AnathemaGbE::receive() {
    uint32_t done = 0, last = 0, queued = 0;
    while (done < kNumRx && (rx[rxNext].status & RXS_DD)) {
        __sync_synchronize();
        RxDesc &d = rx[rxNext];
        uint8_t status = d.status, errors = d.errors;
        uint32_t len = d.length;
        const uint8_t *data = rxBuf.va + rxNext * kBufSize;

        bool eop = (status & RXS_EOP) != 0;
        if (rxDropping || !eop) {   /* a frame spread over several buffers is bigger than we accept */
            rxDropping = !eop;
        } else if ((errors & RXE_FRAME) || len < 14 || len > kMaxFrame) {
            if (stats) stats->inputErrors++;
        } else {
            mbuf_t m = allocatePacket(len);
            if (m && mbuf_copyback(m, 0, len, data, MBUF_DONTWAIT) == 0) {
                /* the checksum flags are only trusted for IPv4, where they mean what IOKit expects */
                if (!(status & RXS_IXSM) && data[12] == 0x08 && data[13] == 0x00) {
                    UInt32 checked = 0, good = 0;
                    if (status & RXS_IPCS) {
                        checked |= kChecksumIP;
                        if (!(errors & RXE_IPE)) good |= kChecksumIP;
                    }
                    if (status & RXS_TCPCS) {
                        UInt32 kind = data[23] == 17 ? kChecksumUDP : kChecksumTCP;
                        checked |= kind;
                        if (!(errors & RXE_TCPE)) good |= kind;
                    }
                    if (checked) setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
                }
                netif->inputPacket(m, len, IONetworkInterface::kInputOptionQueuePacket);
                queued++;
                if (stats) stats->inputPackets++;
            } else {
                if (m) freePacket(m);
                if (stats) stats->inputErrors++;
            }
        }
        d.status = 0;
        last = rxNext;
        rxNext = (rxNext + 1) % kNumRx;
        done++;
    }
    if (done) {
        __sync_synchronize();
        wr(R_RDT, last);
    }
    if (queued) netif->flushInputQueue();
}

/* the card has filled buffers behind the one we wait at, or has none left (its head at its tail) */
bool AnathemaGbE::passedBy() {
    bool ahead = rr(R_RDH) == rr(R_RDT);
    for (uint32_t i = 0; i < kNumRx && !ahead; i++) ahead = (rx[i].status & RXS_DD) != 0;
    __sync_synchronize();
    return ahead && !(rx[rxNext].status & RXS_DD);
}

bool AnathemaGbE::interruptFilter(IOFilterInterruptEventSource *) {
    if (inD3()) return false;   /* a neighbour on the same line, or a late message */
    uint32_t icr = hw.claimInterrupt(msi);
    if (!icr) return !msi && anaNotOurs(&card);
    __sync_fetch_and_or(&pendingCause, icr);
    return true;
}

void AnathemaGbE::interrupt(IOInterruptEventSource *, int) {
    if (inD3()) return;
    uint32_t cause = __sync_fetch_and_and(&pendingCause, 0), rx = rxNext, tx = txHead;
    if (anaLook(&card) && !(enabled && holdsRings() && listens())) { cardLost(); return; }
    if (!enabled) return;
    receive();
    reclaimTx();
    if (!msi && anaIdle(&card, rx != rxNext || tx != txHead)) { cardLost(); return; }
    if (cause & (INT_LSC | INT_RXSEQ)) { anaBegin(&card, 2000); checkLink(); }
    if (queue && txFree() > 0) queue->service(IOBasicOutputQueue::kServiceAsync);
    wr(R_IMS, INT_ENABLE_MASK);
}

/* a once-a-second backstop for link changes and anything a lost interrupt left behind */
/* it is gone, forgot what we told it, or holds its interrupt line for nothing: off until tick() has started it again */
void AnathemaGbE::cardLost() {
    irqOn(false);
    if (!enabled) return;
    enabled = false;
    if (anaFailed(&card)) LOG("the card %s", !anaAnswers(&card) ? "does not answer any more" :
        holdsRings() ? "interrupts for nothing, starting it again" : "lost its settings, starting it again");
    if (linkUp) { linkUp = false; setLinkStatus(kIONetworkLinkValid); }
}

void AnathemaGbE::tick(IOTimerEventSource *src) {
    if (!up) return;
    if (inD3()) { src->setTimeoutMS(1000); return; }
    src->setTimeoutMS(1000);
    anaBegin(&card, 2000);
    if (enabled && !holdsRings()) cardLost();
    /* it was without power: its addresses are written back, and the next try is now */
    if (!asleep && anaPCIBack(&back, pci, kIOPCIConfigBaseAddress0, enabled)) card.next = 0;
    if (!enabled) {
        if (anaAgain(&card)) bringUp();
        return;
    }
    anaFine(&card);
    checkLink();
    receive();
    reclaimTx();
    if (anaHole(&hole, rxNext, passedBy())) {
        LOG("receive reports got lost at buffer %u: chip reset", rxNext);
        if (stats) stats->inputErrors++;
        stopHardware();
        bringUp();
    }
    /* a transmitter that pause frames hold back is no reason for a reset */
    if (txWatch.stalled(txHead != txTail, txHead, !linkUp || (rr(R_STATUS) & STATUS_TXOFF))) {
        LOG("watchdog: nothing sent for %d s, head %u tail %u TDH %u TDT %u: chip reset", ANA_TX_TIMEOUT, txTail, txHead,
            rr(R_TDH), rr(R_TDT));
        if (stats) stats->outputErrors++;
        stopHardware();
        bringUp();
    }
    if (queue && txFree() > 0) queue->service(IOBasicOutputQueue::kServiceAsync);
    if (enabled) wr(R_IMS, INT_ENABLE_MASK);
}

/* ---- IOKit glue */

bool AnathemaGbE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaGbE::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaGbE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaGbE::start(IOService *provider) {
    if (anxOff("gbe")) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
    model = NULL;
    for (const DevId &d : kDevices)
        if (d.id == dev) { hw.mac = d.mac; model = d.name; break; }
    if (!model) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    sleepsD3 = anaPCISleepD3(pci);
    if (keepsMaster()) pci->setBusMasterEnable(true);
    else {
        anaPCIQuiet(pci);   /* on again once the chip is reset and has our ring addresses */
        anaKeepBack(pci);
    }
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map BAR0"); goto fail; }
    hw.regs = (volatile uint8_t *)map->getVirtualAddress();
    hw.card = &card;
    card.alive = (volatile uint32_t *)(hw.regs + R_STATUS);
    if (!anaBegin(&card, 5000)) { LOG("the card does not answer"); goto fail; }

    mtaRegs = hw.isPch() ? 32 : 128;
    advertise = ANAR_10HD | ANAR_10FD | ANAR_100HD | ANAR_100FD;
    advertise1000 = GTCR_1000FD;

    if (!allocDma(txRing, kRingBytes) || !allocDma(rxRing, kRingBytes) ||
        !allocDma(txBuf, kNumTx * kBufSize) || !allocDma(rxBuf, kNumRx * kBufSize)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    tx = (TxDesc *)txRing.va;
    rx = (RxDesc *)rxRing.va;

    hw.resetMac();
    if (!hw.readMac(macAddr.bytes)) { LOG("no valid MAC address"); goto fail; }
    hw.writeRar0(macAddr.bytes);

    {
        int index = 0, type = 0, msiIndex = -1;
        for (; pci->getInterruptType(index, &type) == kIOReturnSuccess; index++)
            if (type & kIOInterruptTypePCIMessaged) { msiIndex = index; break; }
        msi = msiIndex >= 0;
        irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
            OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaGbE::interrupt),
            OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaGbE::interruptFilter),
            provider, msi ? msiIndex : 0);
    }
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) { LOG("cannot register the interrupt"); goto fail; }
    irq->enable();
    irqOff = false;
    if (!keepsMaster()) anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */
    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaGbE::tick));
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
    if (!queue) { LOG("no output queue"); goto fail; }
    attached = true;
    if (!attachInterface((IONetworkInterface **)&netif, false)) { attached = false; LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (8086:%04x), MAC %02x:%02x:%02x:%02x:%02x:%02x, %s", model, dev, macAddr.bytes[0], macAddr.bytes[1],
        macAddr.bytes[2], macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5], msi ? "MSI" : "legacy interrupt");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaGbE::stop(IOService *provider) {
    if (workLoop)   /* no sleepGated beside or after this */
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaGbE::sleepGated), this, this);
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    up = false;
    if (hw.regs && enabled) { anaBegin(&card, 2000); stopHardware(); }
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, txRing.md != NULL, "AnathemaGbE");
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaGbE::free() {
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

bool AnathemaGbE::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaGbE::enable(IONetworkInterface *) {
    if (up) return kIOReturnSuccess;
    up = true;
    bringUp();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::disable(IONetworkInterface *) {
    if (!up) return kIOReturnSuccess;
    up = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    anaBegin(&card, 2000);
    stopHardware();
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/*
 * System sleep (S3) takes the chip's power. With power states registered the family calls disable() before that and
 * enable() after it, for an interface that is up, and enable() sets the whole chip up from nothing. Without them it
 * does neither: the driver would go on with a chip that has forgotten its rings.
 */
IOReturn AnathemaGbE::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* before D3: the chip stopped, also if the family left the interface up; the tick starts it again after waking */
IOReturn AnathemaGbE::sleepGated(void *stopping, void *, void *, void *) {
    if (stopping) attached = false;
    if (!attached || !enabled) return kIOReturnSuccess;
    anaBegin(&card, 2000);
    stopHardware();
    enabled = false;
    card.next = 0;
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::setPowerState(unsigned long state, IOService *) {
    anaPCIBackForget(&back);
    if (state && pci && asleep) {
        pci->setMemoryEnable(true);
        if (keepsMaster()) pci->setBusMasterEnable(true);
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    if (!state && !asleep && sleepsD3 && attached)
        workLoop->runAction(OSMemberFunctionCast(IOWorkLoop::Action, this, &AnathemaGbE::sleepGated), this);
    asleep = state == 0;
    return IOPMAckImplied;
}

IOReturn AnathemaGbE::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::setHardwareAddress(const IOEthernetAddress *addr) {
    macAddr = *addr;
    if (!inD3()) hw.writeRar0(macAddr.bytes);
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::setPromiscuousMode(bool active) {
    promisc = active;
    writeFilters();
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::setMulticastMode(bool active) {
    if (!active) { bzero(mta, sizeof(mta)); allMulti = false; writeFilters(); }
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    bzero(mta, sizeof(mta));
    allMulti = count > kMaxMulticast;
    /* the table is indexed by the top 10 (PCH, 32 registers) or 12 (discrete, 128) bits of the last two address bytes */
    uint32_t shift = mtaRegs == 32 ? 2 : 4;
    for (uint32_t i = 0; i < count && !allMulti; i++) {
        const uint8_t *a = addrs[i].bytes;
        uint32_t hash = ((a[4] >> (8 - shift)) | ((uint32_t)a[5] << shift)) & (mtaRegs * 32 - 1);
        mta[hash >> 5] |= 1u << (hash & 31);
    }
    writeFilters();
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = isOutput ? 0 : (kChecksumIP | kChecksumTCP | kChecksumUDP);
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        advertise = ANAR_10HD | ANAR_10FD | ANAR_100HD | ANAR_100FD;
        advertise1000 = GTCR_1000FD;
    } else {   /* a fixed choice is still negotiated, with only that mode offered */
        advertise = medium == medium10h ? ANAR_10HD : medium == medium10f ? ANAR_10FD :
                    medium == medium100h ? ANAR_100HD : medium == medium100f ? ANAR_100FD : 0;
        advertise1000 = medium == medium1000 ? GTCR_1000FD : 0;
    }
    setSelectedMedium(medium);
    if (enabled && anaBegin(&card, 2000)) hw.setupLink(advertise, advertise1000);
    return kIOReturnSuccess;
}

const OSString *AnathemaGbE::newVendorString() const { return OSString::withCString("Intel"); }
const OSString *AnathemaGbE::newModelString() const { return OSString::withCString(model ? model : "Ethernet"); }
