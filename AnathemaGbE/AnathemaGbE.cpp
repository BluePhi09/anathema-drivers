/* AnathemaGbE: Anathema's own Ethernet driver for Intel's PCH-integrated gigabit LAN (I217/I218 on Lynx Point,
 * I219 on Sunrise/Cannon Point) and the 82574L (QEMU's -device e1000e). Written against Intel's public datasheets; the
 * PCH hardware workarounds follow the errata that Intel's open Linux driver documents (no code taken from it).
 *
 * Design: legacy descriptors, one TX and one RX ring, frames copied through preallocated contiguous DMA buffers
 * (no mbuf segment walking). The PHY is left as the firmware set it up and only autonegotiation is restarted, so the
 * driver never has to replay the PHY configuration stored in the platform flash. No TX checksum offload, no TSO, no
 * jumbo frames, no flow control, no sleep/wake. */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include "regs.h"

#define LOG(fmt, ...) IOLog("AnathemaGbE: " fmt "\n", ##__VA_ARGS__)

enum { kNumTx = 256, kNumRx = 256, kBufSize = 2048, kRingBytes = 4096, kMaxFrame = 1522, kMaxMulticast = 64 };

enum Mac { kMac82574, kMacLPT, kMacSPT, kMacCNP };

struct DevId { uint16_t id; Mac mac; const char *name; };
static const DevId kDevices[] = {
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

private:
    IOPCIDevice *pci;
    IOMemoryMap *map;
    volatile uint8_t *regs;
    Mac mac;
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
    uint32_t phyAddr;
    volatile uint32_t pendingCause;
    bool enabled, promisc, allMulti, msi;
    bool linkUp;
    uint32_t linkSpeed;
    bool linkFull;

    bool isPch() const { return mac != kMac82574; }
    uint32_t rr(uint32_t r) const { return *(volatile uint32_t *)(regs + r); }
    void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }
    void flush() { (void)rr(R_STATUS); }

    bool poll(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms);
    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);

    bool acquireSwflag();
    void releaseSwflag();
    bool mdicRead(uint32_t addr, uint32_t reg, uint16_t *val);
    bool mdicWrite(uint32_t addr, uint32_t reg, uint16_t val);
    bool phyRead(uint32_t reg, uint16_t *val);
    bool phyWrite(uint32_t reg, uint16_t val);
    bool phyId(uint32_t *id);
    void kmrnWrite(uint32_t off, uint16_t val);
    uint16_t kmrnRead(uint32_t off);

    void disableInterrupts();
    void resetMac();
    void toggleLanPhyPc();
    void unforceSmbus();
    void exitUlp();
    void makePhyAccessible();
    void configurePch();
    void clearLowPower();
    void setupLink();
    void setK1(bool on);
    bool readMac();
    void writeRar0();
    void writeFilters();
    void initRings();
    void startHardware();
    void stopHardware();

    void checkLink();
    void reclaimTx();
    uint32_t txFree() const { return (txHead + kNumTx - txTail - 1) % kNumTx; }
    void receive();
    bool interruptFilter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaGbE, IOEthernetController)

/* ---- helpers */

bool AnathemaGbE::poll(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms) {
    for (uint32_t i = 0; i <= ms * 10; i++) {
        if ((rr(reg) & mask) == want) return true;
        IODelay(100);
    }
    return false;
}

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
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

/* ---- PHY access. On the PCH parts the management engine shares the MDIO bus, so software takes SWFLAG first. */

bool AnathemaGbE::acquireSwflag() {
    if (!poll(R_EXTCNF_CTRL, EXTCNF_SWFLAG, 0, 100)) { LOG("SWFLAG stuck held"); return false; }
    wr(R_EXTCNF_CTRL, rr(R_EXTCNF_CTRL) | EXTCNF_SWFLAG);
    if (!poll(R_EXTCNF_CTRL, EXTCNF_SWFLAG, EXTCNF_SWFLAG, 1000)) {
        releaseSwflag();
        LOG("could not take SWFLAG (FWSM 0x%08x)", rr(R_FWSM));
        return false;
    }
    return true;
}

void AnathemaGbE::releaseSwflag() { wr(R_EXTCNF_CTRL, rr(R_EXTCNF_CTRL) & ~EXTCNF_SWFLAG); }

bool AnathemaGbE::mdicRead(uint32_t addr, uint32_t reg, uint16_t *val) {
    wr(R_MDIC, (reg << MDIC_REG_SHIFT) | (addr << MDIC_PHY_SHIFT) | MDIC_OP_READ);
    uint32_t v = 0;
    for (int i = 0; i < 640; i++) {
        IODelay(50);
        v = rr(R_MDIC);
        if (v & MDIC_READY) break;
    }
    if (isPch()) IODelay(100);   /* back-to-back MDIC cycles can corrupt the Kumeran in-band link */
    if (!(v & MDIC_READY) || (v & MDIC_ERROR)) return false;
    *val = v & MDIC_DATA_MASK;
    return true;
}

bool AnathemaGbE::mdicWrite(uint32_t addr, uint32_t reg, uint16_t val) {
    wr(R_MDIC, val | (reg << MDIC_REG_SHIFT) | (addr << MDIC_PHY_SHIFT) | MDIC_OP_WRITE);
    uint32_t v = 0;
    for (int i = 0; i < 640; i++) {
        IODelay(50);
        v = rr(R_MDIC);
        if (v & MDIC_READY) break;
    }
    if (isPch()) IODelay(100);
    return (v & MDIC_READY) && !(v & MDIC_ERROR);
}

/* reg is PHY_REG(page, offset). The 82574's registers used here are all on page 0. */
bool AnathemaGbE::phyRead(uint32_t reg, uint16_t *val) {
    uint32_t page = PHY_PAGE(reg), off = PHY_OFF(reg), addr = phyAddr;
    if (isPch()) {
        addr = page >= HV_PAGE_BASE_HI ? HV_PHY_ADDR_HI : HV_PHY_ADDR;
        if (page == HV_PAGE_BASE_HI) page = 0;
        if (off > 0xF && !mdicWrite(HV_PHY_ADDR_HI, HV_PAGE_SELECT, (uint16_t)(page << HV_PAGE_SHIFT))) return false;
    }
    return mdicRead(addr, off, val);
}

bool AnathemaGbE::phyWrite(uint32_t reg, uint16_t val) {
    uint32_t page = PHY_PAGE(reg), off = PHY_OFF(reg), addr = phyAddr;
    if (isPch()) {
        addr = page >= HV_PAGE_BASE_HI ? HV_PHY_ADDR_HI : HV_PHY_ADDR;
        if (page == HV_PAGE_BASE_HI) page = 0;
        if (off > 0xF && !mdicWrite(HV_PHY_ADDR_HI, HV_PAGE_SELECT, (uint16_t)(page << HV_PAGE_SHIFT))) return false;
    }
    return mdicWrite(addr, off, val);
}

bool AnathemaGbE::phyId(uint32_t *id) {
    uint16_t a = 0, b = 0;
    if (!phyRead(MII_PHYID1, &a) || !phyRead(MII_PHYID2, &b) || a == 0 || a == 0xFFFF) return false;
    *id = ((uint32_t)a << 16) | b;
    return true;
}

void AnathemaGbE::kmrnWrite(uint32_t off, uint16_t val) {
    wr(R_KUMCTRLSTA, (off << KUM_OFFSET_SHIFT) | val);
    flush();
    IODelay(2);
}

uint16_t AnathemaGbE::kmrnRead(uint32_t off) {
    wr(R_KUMCTRLSTA, (off << KUM_OFFSET_SHIFT) | KUM_REN);
    flush();
    IODelay(2);
    return (uint16_t)rr(R_KUMCTRLSTA);
}

/* ---- reset and PCH quirks */

void AnathemaGbE::disableInterrupts() {
    wr(R_IMC, 0xFFFFFFFF);
    flush();
    (void)rr(R_ICR);
}

void AnathemaGbE::resetMac() {
    disableInterrupts();
    wr(R_RCTL, 0);
    wr(R_TCTL, TCTL_PSP);
    flush();
    IOSleep(10);

    wr(R_CTRL, rr(R_CTRL) | CTRL_GIO_MASTER_DIS);
    if (!poll(R_STATUS, STATUS_GIO_MASTER_EN, 0, 100)) LOG("PCIe master did not go idle");

    bool flag = acquireSwflag();
    wr(R_CTRL, rr(R_CTRL) | CTRL_RST);   /* MAC only: the PHY keeps the firmware's configuration */
    IOSleep(20);                         /* the PCH parts must not be touched while the reset runs */
    if (flag && (rr(R_EXTCNF_CTRL) & EXTCNF_SWFLAG)) releaseSwflag();
    if (!isPch() && !poll(R_EECD, R_EECD_AUTO_RD, R_EECD_AUTO_RD, 200)) LOG("EEPROM auto read did not finish");

    disableInterrupts();
}

/* power cycle the PCH PHY through the LANPHYPC pin */
void AnathemaGbE::toggleLanPhyPc() {
    uint32_t v = rr(R_FEXTNVM3);
    wr(R_FEXTNVM3, (v & ~FEXTNVM3_PHY_CFG_CNT_MASK) | FEXTNVM3_PHY_CFG_CNT_50MS);
    uint32_t ctrl = rr(R_CTRL);
    wr(R_CTRL, (ctrl | CTRL_LANPHYPC_OVR) & ~CTRL_LANPHYPC_VAL);
    flush();
    IODelay(10);
    wr(R_CTRL, ctrl & ~CTRL_LANPHYPC_OVR);
    flush();
    if (!poll(R_CTRL_EXT, CTRL_EXT_LPCD, CTRL_EXT_LPCD, 100)) LOG("PHY power cycle did not report done");
    IOSleep(30);
}

/* put the PHY <-> MAC link back on PCIe (it falls back to SMBus when the link is powered down). Caller holds SWFLAG */
void AnathemaGbE::unforceSmbus() {
    uint16_t v;
    wr(R_CTRL_EXT, rr(R_CTRL_EXT) | CTRL_EXT_FORCE_SMBUS);   /* reach the PHY over SMBus to clear its own bit */
    flush();
    IOSleep(50);
    if (phyRead(HV_SMB_CTRL, &v)) phyWrite(HV_SMB_CTRL, v & ~HV_SMB_FORCE);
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
        if (!poll(R_FWSM, FWSM_ULP_CFG_DONE, 0, 300)) LOG("ME did not leave ULP");
        wr(R_H2ME, rr(R_H2ME) & ~H2ME_ENFORCE);
        return;
    }
    if (!acquireSwflag()) return;
    toggleLanPhyPc();
    unforceSmbus();
    uint16_t v;
    if (phyRead(HV_PM_CTRL, &v)) phyWrite(HV_PM_CTRL, v | HV_PM_CTRL_K1_ENABLE);
    if (phyRead(I218_ULP_CONFIG1, &v)) {
        v &= ~(ULP_IND | ULP_STICKY | ULP_RESET_TO_SMBUS | ULP_WOL_HOST | ULP_INBAND_EXIT | ULP_EN_ULP_LANPHYPC |
               ULP_DIS_CLR_STICKY | ULP_DIS_SMB_PERST);
        phyWrite(I218_ULP_CONFIG1, v);
        phyWrite(I218_ULP_CONFIG1, v | ULP_START);   /* commit */
    }
    wr(R_FEXTNVM7, rr(R_FEXTNVM7) & ~FEXTNVM7_DIS_SMB_PERST);
    releaseSwflag();
}

/* the firmware normally leaves the PHY reachable; recover if it did not */
void AnathemaGbE::makePhyAccessible() {
    uint32_t id;
    if (!acquireSwflag()) return;
    bool ok = phyId(&id);
    if (!ok && !(rr(R_FWSM) & FWSM_FW_VALID)) {   /* with an ME present, power cycling the PHY is the ME's job */
        toggleLanPhyPc();
        ok = phyId(&id);
    }
    if (!ok) {
        unforceSmbus();
        ok = phyId(&id);
    }
    releaseSwflag();
    if (!ok) LOG("PHY does not answer on MDIO (FWSM 0x%08x CTRL_EXT 0x%08x)", rr(R_FWSM), rr(R_CTRL_EXT));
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
    if (mac == kMacSPT) {   /* Sunrise Point transmit hang: allow two outstanding requests, not three */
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
    if (!acquireSwflag()) return;
    if (phyRead(HV_OEM_BITS, &v)) {
        v &= ~(HV_OEM_LPLU | HV_OEM_GBE_DIS);
        if (rr(R_FWSM) & FWSM_RSPCIPHY) v |= HV_OEM_RESTART_AN;   /* only when the ME is not blocking PHY resets */
        phyWrite(HV_OEM_BITS, v);
        IOSleep(10);
    }
    releaseSwflag();
}

void AnathemaGbE::setupLink() {
    wr(R_CTRL, (rr(R_CTRL) | CTRL_SLU) & ~(CTRL_FRCSPD | CTRL_FRCDPX));
    if (!acquireSwflag()) return;
    phyWrite(MII_ANAR, advertise | ANAR_SEL_8023);   /* no PAUSE: flow control stays off */
    phyWrite(MII_GTCR, advertise1000);
    if (!phyWrite(MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART)) LOG("could not restart autonegotiation");
    releaseSwflag();
}

/* K1 is the Kumeran link's power saving state. On Lynx Point it drops packets at gigabit, so keep it off there.
 * The new setting is latched by briefly forcing the MAC speed. Caller holds SWFLAG. */
void AnathemaGbE::setK1(bool on) {
    uint16_t v = kmrnRead(KUM_K1_CONFIG);
    kmrnWrite(KUM_K1_CONFIG, on ? (v | KUM_K1_ENABLE) : (v & ~KUM_K1_ENABLE));
    IODelay(20);
    uint32_t ctrl = rr(R_CTRL), ext = rr(R_CTRL_EXT);
    wr(R_CTRL, (ctrl & ~CTRL_SPD_MASK) | CTRL_FRCSPD);
    wr(R_CTRL_EXT, ext | CTRL_EXT_SPD_BYPS);
    flush();
    IODelay(20);
    wr(R_CTRL, ctrl);
    wr(R_CTRL_EXT, ext);
    flush();
    IODelay(20);
}

/* the hardware loads receive address 0 from the NVM at reset */
bool AnathemaGbE::readMac() {
    uint32_t lo = rr(R_RAL0), hi = rr(R_RAH0);
    uint8_t a[6] = {(uint8_t)lo, (uint8_t)(lo >> 8), (uint8_t)(lo >> 16), (uint8_t)(lo >> 24),
                    (uint8_t)hi, (uint8_t)(hi >> 8)};
    bool valid = (hi & RAH_AV) && !(a[0] & 1) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]);
    if (!valid && !isPch()) {   /* 82574: read the EEPROM words directly */
        for (uint32_t i = 0; i < 3; i++) {
            wr(R_EERD, (i << EERD_ADDR_SHIFT) | EERD_START);
            if (!poll(R_EERD, EERD_DONE, EERD_DONE, 10)) return false;
            uint16_t w = (uint16_t)(rr(R_EERD) >> EERD_DATA_SHIFT);
            a[i * 2] = (uint8_t)w;
            a[i * 2 + 1] = (uint8_t)(w >> 8);
        }
        valid = !(a[0] & 1) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]);
    }
    if (!valid) return false;
    memcpy(macAddr.bytes, a, 6);
    return true;
}

void AnathemaGbE::writeRar0() {
    const uint8_t *a = macAddr.bytes;
    wr(R_RAL0, a[0] | (a[1] << 8) | (a[2] << 16) | ((uint32_t)a[3] << 24));
    flush();
    wr(R_RAH0, a[4] | (a[5] << 8) | RAH_AV);
    flush();
}

void AnathemaGbE::writeFilters() {
    for (uint32_t i = 0; i < mtaRegs; i++) wr(R_MTA + i * 4, mta[i]);
    uint32_t rctl = RCTL_BAM | RCTL_SZ_2048 | RCTL_SECRC | RCTL_RDMTS_HALF;
    if (promisc) rctl |= RCTL_UPE | RCTL_MPE;
    if (allMulti) rctl |= RCTL_MPE;
    if (enabled) rctl |= RCTL_EN;
    wr(R_RCTL, rctl);
    flush();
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

void AnathemaGbE::startHardware() {
    resetMac();
    wr(R_CTRL_EXT, rr(R_CTRL_EXT) | CTRL_EXT_DRV_LOAD);   /* tell the management engine a driver owns the port */
    if (isPch()) {
        exitUlp();
        makePhyAccessible();
        configurePch();
        clearLowPower();
    }
    writeRar0();
    for (uint32_t r = R_CRCERRS; r < R_STATS_END; r += 4) (void)rr(r);   /* clear on read */

    initRings();
    __sync_synchronize();

    wr(R_TDBAL, (uint32_t)txRing.pa);
    wr(R_TDBAH, (uint32_t)(txRing.pa >> 32));
    wr(R_TDLEN, kNumTx * sizeof(TxDesc));
    wr(R_TDH, 0);
    wr(R_TDT, 0);
    wr(R_TIDV, 0);
    wr(R_TADV, 0);
    /* write each descriptor back as soon as it is sent */
    wr(R_TXDCTL0, (rr(R_TXDCTL0) & ~(TXDCTL_WTHRESH_MASK | TXDCTL_PTHRESH_MASK)) | TXDCTL_GRAN | (1u << 16) | 31 |
                  (isPch() ? TXDCTL_BIT22 : 0));
    wr(R_TIPG, 8 | (8 << 10) | (6 << 20));   /* IEEE 802.3 copper inter-packet gap */
    wr(R_TCTL, TCTL_EN | TCTL_PSP | TCTL_RTLC | TCTL_MULR | (15 << TCTL_CT_SHIFT) | (63 << TCTL_COLD_SHIFT));

    wr(R_RCTL, 0);
    wr(R_RDBAL, (uint32_t)rxRing.pa);
    wr(R_RDBAH, (uint32_t)(rxRing.pa >> 32));
    wr(R_RDLEN, kNumRx * sizeof(RxDesc));
    wr(R_RDH, 0);
    wr(R_RDT, 0);
    wr(R_RDTR, 0);
    wr(R_RADV, 0);
    wr(R_ITR, 488);   /* about 8000 interrupts per second at most */
    wr(R_RXCSUM, rr(R_RXCSUM) | RXCSUM_IPOFL | RXCSUM_TUOFL);

    enabled = true;
    writeFilters();
    wr(R_RDT, kNumRx - 1);

    linkUp = false;
    setupLink();
}

void AnathemaGbE::stopHardware() {
    enabled = false;
    disableInterrupts();
    resetMac();
    wr(R_CTRL_EXT, rr(R_CTRL_EXT) & ~CTRL_EXT_DRV_LOAD);
    linkUp = false;
}

/* ---- link */

void AnathemaGbE::checkLink() {
    uint32_t status = rr(R_STATUS);
    bool up = (status & STATUS_LU) != 0;
    uint32_t speed = (status & STATUS_SPEED_MASK) >= STATUS_SPEED_1000 ? 1000 :
                     (status & STATUS_SPEED_MASK) == STATUS_SPEED_100 ? 100 : 10;
    bool full = (status & STATUS_FD) != 0;
    if (up == linkUp && (!up || (speed == linkSpeed && full == linkFull))) return;
    linkUp = up;
    linkSpeed = speed;
    linkFull = full;

    if (!up) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    if (isPch() && acquireSwflag()) {
        setK1(!(mac == kMacLPT && speed == 1000));
        releaseSwflag();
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

    tx[i].addr = txBuf.pa + i * kBufSize;
    tx[i].length = (uint16_t)len;
    tx[i].cso = 0;
    tx[i].css = 0;
    tx[i].special = 0;
    tx[i].status = 0;
    tx[i].cmd = TXC_EOP | TXC_IFCS | TXC_RS;
    txTail = (i + 1) % kNumTx;
    __sync_synchronize();
    wr(R_TDT, txTail);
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

bool AnathemaGbE::interruptFilter(IOFilterInterruptEventSource *) {
    uint32_t icr = rr(R_ICR);   /* reading clears */
    if (icr == 0 || icr == 0xFFFFFFFF) return false;
    if (!msi && !(icr & 0x80000000u)) return false;   /* shared line, not ours */
    wr(R_IMC, 0xFFFFFFFF);
    __sync_fetch_and_or(&pendingCause, icr);
    return true;
}

void AnathemaGbE::interrupt(IOInterruptEventSource *, int) {
    uint32_t cause = __sync_fetch_and_and(&pendingCause, 0);
    if (!enabled) return;
    receive();
    reclaimTx();
    if (cause & (INT_LSC | INT_RXSEQ)) checkLink();
    if (queue && txFree() > 0) queue->service(IOBasicOutputQueue::kServiceAsync);
    wr(R_IMS, INT_ENABLE_MASK);
}

/* a once-a-second backstop for link changes and anything a lost interrupt left behind */
void AnathemaGbE::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    checkLink();
    receive();
    reclaimTx();
    if (queue && txFree() > 0) queue->service(IOBasicOutputQueue::kServiceAsync);
    wr(R_IMS, INT_ENABLE_MASK);
    src->setTimeoutMS(1000);
}

/* ---- IOKit glue */

bool AnathemaGbE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaGbE::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaGbE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaGbE::start(IOService *provider) {
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    uint16_t dev = pci->configRead16(kIOPCIConfigDeviceID);
    model = NULL;
    for (const DevId &d : kDevices)
        if (d.id == dev) { mac = d.mac; model = d.name; break; }
    if (!model) return false;
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    if (pci->hasPCIPowerManagement(kPCIPMCD3Support)) pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    pci->setBusMasterEnable(true);
    pci->setMemoryEnable(true);
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map) { LOG("cannot map BAR0"); goto fail; }
    regs = (volatile uint8_t *)map->getVirtualAddress();

    mtaRegs = isPch() ? 32 : 128;
    phyAddr = 1;
    advertise = ANAR_10HD | ANAR_10FD | ANAR_100HD | ANAR_100FD;
    advertise1000 = GTCR_1000FD;

    if (!allocDma(txRing, kRingBytes) || !allocDma(rxRing, kRingBytes) ||
        !allocDma(txBuf, kNumTx * kBufSize) || !allocDma(rxBuf, kNumRx * kBufSize)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    tx = (TxDesc *)txRing.va;
    rx = (RxDesc *)rxRing.va;

    resetMac();
    if (!readMac()) { LOG("no valid MAC address"); goto fail; }
    writeRar0();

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
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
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
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (regs && enabled) stopHardware();
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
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
    if (enabled) return kIOReturnSuccess;
    startHardware();
    wr(R_IMS, INT_ENABLE_MASK);
    flush();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    checkLink();
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    stopHardware();
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaGbE::setHardwareAddress(const IOEthernetAddress *addr) {
    macAddr = *addr;
    writeRar0();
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
    /* the table is indexed by the top 10 (PCH, 32 registers) or 12 (82574, 128) bits of the last two address bytes */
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
    if (enabled) setupLink();
    return kIOReturnSuccess;
}

const OSString *AnathemaGbE::newVendorString() const { return OSString::withCString("Intel"); }
const OSString *AnathemaGbE::newModelString() const { return OSString::withCString(model ? model : "Ethernet"); }
