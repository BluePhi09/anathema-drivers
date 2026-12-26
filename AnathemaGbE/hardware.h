/* BAR0 and descriptor operations shared by the kext and the freestanding QEMU test.
 * The includer provides LOG, and IODelay and IOSleep or, for waits that end when the card is gone (card), HW_DELAY and
 * HW_SLEEP, and HW_LOG. */
#pragma once
#include "regs.h"
#ifndef HW_DELAY
#define HW_DELAY(us) IODelay(us)
#define HW_SLEEP(ms) IOSleep(ms)
#define HW_LOG LOG
#endif

enum { kNumTx = 256, kNumRx = 256, kBufSize = 2048, kRingBytes = 4096, kMaxFrame = 1522, kMaxMulticast = 64 };

enum Mac { kMac82540, kMac82574, kMacLPT, kMacSPT, kMacCNP };

struct GbeHardware {
    volatile uint8_t *regs;
    Mac mac;
    struct AnaCard *card;

    bool isPch() const { return mac != kMac82540 && mac != kMac82574; }
    uint32_t rr(uint32_t r) const { return *(volatile uint32_t *)(regs + r); }
    void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }
    void flush() { (void)rr(R_STATUS); }
    void delay(uint32_t us) { HW_DELAY(us); }
    void sleep(uint32_t ms) { HW_SLEEP(ms); }

    bool poll(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms) {
        for (uint32_t i = 0; i <= ms * 10; i++) {
            if ((rr(reg) & mask) == want) return true;
            HW_DELAY(100);
        }
        return false;
    }

    bool acquireSwflag() {
        if (!poll(R_EXTCNF_CTRL, EXTCNF_SWFLAG, 0, 100)) { HW_LOG("SWFLAG stuck held"); return false; }
        wr(R_EXTCNF_CTRL, rr(R_EXTCNF_CTRL) | EXTCNF_SWFLAG);
        if (!poll(R_EXTCNF_CTRL, EXTCNF_SWFLAG, EXTCNF_SWFLAG, 1000)) {
            releaseSwflag();
            HW_LOG("could not take SWFLAG (FWSM 0x%08x)", rr(R_FWSM));
            return false;
        }
        return true;
    }

    void releaseSwflag() { wr(R_EXTCNF_CTRL, rr(R_EXTCNF_CTRL) & ~EXTCNF_SWFLAG); }

    bool mdicRead(uint32_t addr, uint32_t reg, uint16_t *val) {
        wr(R_MDIC, (reg << MDIC_REG_SHIFT) | (addr << MDIC_PHY_SHIFT) | MDIC_OP_READ);
        uint32_t v = 0;
        for (int i = 0; i < 640; i++) {
            HW_DELAY(50);
            v = rr(R_MDIC);
            if (v & MDIC_READY) break;
        }
        if (isPch()) HW_DELAY(100);   /* back-to-back MDIC cycles can corrupt the Kumeran in-band link */
        if (!(v & MDIC_READY) || (v & MDIC_ERROR)) return false;
        *val = v & MDIC_DATA_MASK;
        return true;
    }

    bool mdicWrite(uint32_t addr, uint32_t reg, uint16_t val) {
        wr(R_MDIC, val | (reg << MDIC_REG_SHIFT) | (addr << MDIC_PHY_SHIFT) | MDIC_OP_WRITE);
        uint32_t v = 0;
        for (int i = 0; i < 640; i++) {
            HW_DELAY(50);
            v = rr(R_MDIC);
            if (v & MDIC_READY) break;
        }
        if (isPch()) HW_DELAY(100);
        return (v & MDIC_READY) && !(v & MDIC_ERROR);
    }

    /* reg is PHY_REG(page, offset). Both discrete controllers use page 0 here. */
    bool phyRead(uint32_t reg, uint16_t *val) {
        uint32_t page = PHY_PAGE(reg), off = PHY_OFF(reg), addr = 1;
        if (isPch()) {
            addr = page >= HV_PAGE_BASE_HI ? HV_PHY_ADDR_HI : HV_PHY_ADDR;
            if (page == HV_PAGE_BASE_HI) page = 0;
            if (off > 0xF && !mdicWrite(HV_PHY_ADDR_HI, HV_PAGE_SELECT, (uint16_t)(page << HV_PAGE_SHIFT))) return false;
        }
        return mdicRead(addr, off, val);
    }

    bool phyWrite(uint32_t reg, uint16_t val) {
        uint32_t page = PHY_PAGE(reg), off = PHY_OFF(reg), addr = 1;
        if (isPch()) {
            addr = page >= HV_PAGE_BASE_HI ? HV_PHY_ADDR_HI : HV_PHY_ADDR;
            if (page == HV_PAGE_BASE_HI) page = 0;
            if (off > 0xF && !mdicWrite(HV_PHY_ADDR_HI, HV_PAGE_SELECT, (uint16_t)(page << HV_PAGE_SHIFT))) return false;
        }
        return mdicWrite(addr, off, val);
    }

    void disableInterrupts() {
        wr(R_IMC, 0xFFFFFFFF);
        flush();
        (void)rr(R_ICR);
    }

    void resetMac() {
        disableInterrupts();
        wr(R_RCTL, 0);
        wr(R_TCTL, TCTL_PSP);
        flush();
        HW_SLEEP(10);

        if (mac == kMac82540) {
            /* Conventional PCI has no PCIe master-disable handshake, SWFLAG or EECD.AUTO_RD.
             * Keep CTRL a single 32-bit write and allow time for the automatic EEPROM reload. */
            wr(R_CTRL, rr(R_CTRL) | CTRL_RST);
            HW_SLEEP(20);
            disableInterrupts();
            return;
        }
        wr(R_CTRL, rr(R_CTRL) | CTRL_GIO_MASTER_DIS);
        if (!poll(R_STATUS, STATUS_GIO_MASTER_EN, 0, 100)) HW_LOG("PCIe master did not go idle");

        bool flag = acquireSwflag();
        wr(R_CTRL, rr(R_CTRL) | CTRL_RST);   /* MAC only: the PHY keeps the firmware's configuration */
        HW_SLEEP(20);                         /* the PCH parts must not be touched while the reset runs */
        if (flag && (rr(R_EXTCNF_CTRL) & EXTCNF_SWFLAG)) releaseSwflag();
        if (mac == kMac82574 && !poll(R_EECD, R_EECD_AUTO_RD, R_EECD_AUTO_RD, 200)) HW_LOG("EEPROM auto read did not finish");

        disableInterrupts();
    }

    void setupLink(uint16_t advertise, uint16_t advertise1000) {
        wr(R_CTRL, (rr(R_CTRL) | CTRL_SLU) & ~(CTRL_FRCSPD | CTRL_FRCDPX));
        if (mac != kMac82540 && !acquireSwflag()) return;
        phyWrite(MII_ANAR, advertise | ANAR_SEL_8023);   /* no PAUSE: flow control stays off */
        phyWrite(MII_GTCR, advertise1000);
        if (!phyWrite(MII_BMCR, BMCR_ANENABLE | BMCR_ANRESTART)) HW_LOG("could not restart autonegotiation");
        if (mac != kMac82540) releaseSwflag();
    }

    /* the hardware loads receive address 0 from the NVM at reset */
    bool readMac(uint8_t *out) {
        uint32_t lo = rr(R_RAL0), hi = rr(R_RAH0);
        uint8_t a[6] = {(uint8_t)lo, (uint8_t)(lo >> 8), (uint8_t)(lo >> 16), (uint8_t)(lo >> 24),
                        (uint8_t)hi, (uint8_t)(hi >> 8)};
        bool valid = (hi & RAH_AV) && !(a[0] & 1) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]);
        if (!valid && !isPch()) {
            const uint32_t shift = mac == kMac82540 ? EERD_82540_ADDR_SHIFT : EERD_ADDR_SHIFT;
            const uint32_t done = mac == kMac82540 ? EERD_82540_DONE : EERD_DONE;
            for (uint32_t i = 0; i < 3; i++) {
                wr(R_EERD, (i << shift) | EERD_START);
                if (!poll(R_EERD, done, done, 10)) return false;
                uint16_t w = (uint16_t)(rr(R_EERD) >> EERD_DATA_SHIFT);
                a[i * 2] = (uint8_t)w;
                a[i * 2 + 1] = (uint8_t)(w >> 8);
            }
            valid = !(a[0] & 1) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]);
        }
        if (!valid) return false;
        for (unsigned i = 0; i < 6; i++) out[i] = a[i];
        return true;
    }

    void writeRar0(const uint8_t *a) {
        wr(R_RAL0, a[0] | (a[1] << 8) | (a[2] << 16) | ((uint32_t)a[3] << 24));
        flush();
        wr(R_RAH0, a[4] | (a[5] << 8) | RAH_AV);
        flush();
    }

    void writeFilters(const uint32_t *mta, uint32_t mtaRegs, bool promisc, bool allMulti, bool enabled) {
        for (uint32_t i = 0; i < mtaRegs; i++) wr(R_MTA + i * 4, mta[i]);
        uint32_t rctl = RCTL_BAM | RCTL_SZ_2048 | RCTL_SECRC | RCTL_RDMTS_HALF;
        if (promisc) rctl |= RCTL_UPE | RCTL_MPE;
        if (allMulti) rctl |= RCTL_MPE;
        if (enabled) rctl |= RCTL_EN;
        wr(R_RCTL, rctl);
        flush();
    }

    void programRings(uint64_t txBase, uint64_t rxBase) {
        __sync_synchronize();

        wr(R_TDBAL, (uint32_t)txBase);
        wr(R_TDBAH, (uint32_t)(txBase >> 32));
        wr(R_TDLEN, kNumTx * sizeof(TxDesc));
        wr(R_TDH, 0);
        wr(R_TDT, 0);
        wr(R_TIDV, 0);
        wr(R_TADV, 0);
        /* write each descriptor back as soon as it is sent */
        wr(R_TXDCTL0, (rr(R_TXDCTL0) & ~(TXDCTL_WTHRESH_MASK | TXDCTL_PTHRESH_MASK)) | TXDCTL_GRAN | (1u << 16) | 31 |
                      (isPch() ? TXDCTL_BIT22 : 0));
        wr(R_TIPG, 8 | (8 << 10) | (6 << 20));   /* IEEE 802.3 copper inter-packet gap */
        uint32_t tctl = TCTL_EN | TCTL_PSP | TCTL_RTLC | (15 << TCTL_CT_SHIFT) | (63 << TCTL_COLD_SHIFT);
        if (mac != kMac82540) tctl |= TCTL_MULR;   /* reserved on 82540 */
        wr(R_TCTL, tctl);

        wr(R_RCTL, 0);
        wr(R_RDBAL, (uint32_t)rxBase);
        wr(R_RDBAH, (uint32_t)(rxBase >> 32));
        wr(R_RDLEN, kNumRx * sizeof(RxDesc));
        wr(R_RDH, 0);
        wr(R_RDT, 0);
        wr(R_RDTR, 0);
        wr(R_RADV, 0);
        wr(R_ITR, 488);   /* about 8000 interrupts per second at most */
        wr(R_RXCSUM, rr(R_RXCSUM) | RXCSUM_IPOFL | RXCSUM_TUOFL);
    }

    void submit(TxDesc *tx, uint32_t &txTail, uint64_t addr, uint16_t len) {
        uint32_t i = txTail;
        tx[i].addr = addr;
        tx[i].length = len;
        tx[i].cso = 0;
        tx[i].css = 0;
        tx[i].special = 0;
        tx[i].status = 0;
        tx[i].cmd = TXC_EOP | TXC_IFCS | TXC_RS;
        txTail = (i + 1) % kNumTx;
        __sync_synchronize();
        wr(R_TDT, txTail);
    }

    uint32_t claimInterrupt(bool msi) {
        /* A shared IRQ can arrive while our work loop has interrupts masked. Leave
         * latched causes alone then. Reading ICR can acknowledge them. */
        uint32_t mask = msi ? 0xFFFFFFFFu : (rr(R_IMS) & INT_ENABLE_MASK);
        if (!mask) return 0;
        uint32_t icr = rr(R_ICR);   /* reading clears */
        if (icr == 0xFFFFFFFF || !(icr & mask)) return 0;
        /* 82540 has no INT_ASSERTED. QEMU's 82574 can set it even for masked causes. */
        if (!msi && mac != kMac82540 && !(icr & ICR_INT_ASSERTED)) return 0;
        wr(R_IMC, 0xFFFFFFFF);
        return icr;
    }
};
